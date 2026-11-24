# CatOS 硬盘引导实现说明

`install` 面板安装完成后，目标硬盘可以直接启动 CatOS，不再依赖光盘或网络引导。
本文记录这套引导链的设计、磁盘布局和踩过的坑。

## 为什么不用 GRUB

最初尝试把 GRUB 2.06 装进硬盘（`stage1` = boot.img、`stage2` = core.img 放 MBR 后
的 1 MiB 空隙、FAT32 分区里放 kernel.bin + grub.cfg）。结果：

- GRUB 能从 MBR 启动到 normal shell，`insmod fat` 也成功；
- 但一读分区就固定失败：
  ```
  part 0: flag 0x80 type 0xc start 0x800 len 0x3f800
  Detecting fat... Read out of range: sector 0x0 (outside of partition)
  ```
- 排除过：BPB 全部字段（用 Python 逐条复现 GRUB 的 `grub_fat_mount` 检查，全通过）、
  `fat.mod` 版本（换成 ISO 里 Linux 版 mkrescue 生成的模块，无差异）、
  分区表 CHS 字段、IDE vs SATA、QEMU 磁盘容量（`info block` 确认 128 MiB 正常）、
  `boot.img` 的 stage1.5 LBA 字段。
- 也是用 GRUB 的 `memdisk`（`grub-mkimage -m memdisk.tar`）把内核内嵌进 core.img，
  `ls (memdisk)/` 能列出文件（`memdisk` + `tar` 模块都要显式加进去），但
  `multiboot (memdisk)/kernel.bin` 报 `premature end of file`——tar 里内核的 md5 与
  原文件一致，内核 multiboot header 的 `load_end - load_addr` 也正好等于文件大小，
  所以是 Windows 版 GRUB 的 LZMA memdisk 对 10 MiB 文件有截断问题。不压缩则 core.img
  变成 10 MiB，放不进 MBR 后的 1 MiB 空隙。

结论：在当前工具链（GNU 官方 `grub-2.06-for-windows.zip`）下 GRUB 硬盘引导走不通，
改为自己写两阶段 bootloader。相关脚本 `build/inject_grub.py` 仅作历史记录保留，
依赖的 `build/grub_tools/` 不入库。

## 现在的引导链

```
LBA 0            stage1.s   512 B   MBR：用 INT 13h AH=42h 读 LBA 1..4 到 0x7E00
LBA 1..4         stage2.s   2048 B  ATA PIO loader（32 位保护模式）
LBA 5..2047      ——                 1 MiB 空隙，未使用
LBA 2048..        FAT32 分区         由 fat_mkfs 建立
分区之后          kernel.bin          由 install 从内存拷入（见下）
```

- **stage1**（`boot/stage1.s`）：只做一件事——把 stage2 从 LBA 1 读到 `0x0000:0x7E00`
  然后跳过去。分区表和 `0xAA55` 保留，安装器只覆盖前 `0x1BE` 字节。
- **stage2**（`boot/stage2.s`）：开 A20、读 INT 15h AH=88h 的扩展内存大小，
  然后**一次性**进入 32 位保护模式，从此不再回实模式。用自己实现的 ATA PIO
  （`0x1F0`，`rep insw` 一条指令搬一个扇区）把内核读到 `0x01000000`。
- 加载完成后伪造一个最小 multiboot info（`0x9000`），`eax=0x2BADB002`、`ebx=0x9000`，
  跳到 **multiboot header 里的 `entry_addr`（`load_addr + 0x1C`）**。

### 关键点：入口不是 load_addr

内核镜像开头是 32 字节的 multiboot header（`0x1BADB002`…），真正的入口在
header 的 `entry_addr` 字段（偏移 `0x1C`）。跳到 `0x1000000` 本身是跳进了数据，
必然崩溃。stage2 现在是现读 header 里的入口地址，所以内核重新链接也不需要改
bootloader。

### 为什么必须在保护模式里读盘

第一阶段版本用「INT 13h 读一块 → 进保护模式搬一块 → 回实模式」的循环，结果
**第一次循环正常，第二次 `int 0x13` 就把整机复位**。串口探针定位到
`2rPCSXb1234o` 后复位——即第一块数据搬完后，下一次 BIOS 调用直接 triple fault。
原因是 SeaBIOS 的磁盘服务本身是 32 位 thunk，而我们换掉了 GDTR/IDTR，回来再调
它状态就坏了。所以最后改成完全不用 BIOS 读盘，只在进入保护模式前用一次
INT 15h AH=88h。

### 内核为什么要放分区之后

内核约 10 MiB。放在 FAT32 分区内部会被文件系统分配覆盖，放在 MBR 后的空隙又
放不下。`fat_mkfs()` 因此保留盘尾 `KERNEL_RESERVE_SECS`（24 MiB，`src/fat.c`）
不纳入 FAT32 卷，安装器把内核写到「分区起始 + BPB total32」处，正好落在预留区。

体积不足时（`part_sec <= 2 * KERNEL_RESERVE_SECS`）不做预留，此时 `boot_install()`
会因 `kernel_lba + ksecs > 磁盘扇区数` 而失败并报错，不会写坏盘。

## 安装器怎么用

`src/install.c` 的 `boot_install()`：

1. 读 MBR，取分区表第一项的起始 LBA；
2. 用**运行中的内核自己**的 multiboot header 算出镜像大小——内核在低内存恒等映射
   （`paging.c`），所以 `0x1000000` 处的 header 可以直接读，不需要在镜像里再存一份；
3. 写 stage1 到 MBR 前 `0x1BE` 字节，并把第一分区标成可引导（`0x80`）；
4. 写 stage2 到 LBA 1，把内核 LBA / 扇区数打到它 `0x600` / `0x604` 的参数区；
5. 把内核按每批 32 扇区写进预留区，最后回读校验首扇区的 `0x1BADB002`。

**顺序很重要**：`boot_install()` 必须在 `vol_tag_write()` 之前调用。资源标签写在
MBR 偏移 `0x1A0`，落在 stage1 覆盖的范围内；先写 stage1 再写标签，两者才能共存。

stage1/stage2 通过 `build/gen_bootblob.py` 转成 C 数组（`src/bootblob.inc`，
构建时生成、不入库），随内核一起编译进去。

## 手工注入（不跑安装器）

```sh
sh build.sh iso
python build/inject_hddboot.py build/disk.img build/kernel.bin \
       build/stage1.bin build/stage2.bin
```

不给第 5 个参数时，脚本按「分区起始 + BPB total32」自动算内核位置，与
`boot_install()` 一致。

## 已知限制

- **只支持 ATA 主通道（I/O 端口 `0x1F0`）**。QEMU `-drive if=ide` 和绝大多数
  BIOS 的 IDE 兼容模式都在这里；若某台机器把硬盘只暴露成原生 AHCI 而不提供
  legacy 端口，stage2 会停在 `ata_error`（串口输出 `A`）。
- **单扇区 PIO**，实测约 4800 扇区/秒（≈2.4 MiB/s），10 MiB 内核约 4 秒读完。
  想更快可改成一次发 `sector count = N` 的批量读，命令开销能降两个数量级。
- stage2 每 4096 扇区往 COM1 打一个 `.` 作为心跳，串口日志里那串点就是它。
- 内核必须是 multiboot 1 + AOUT kludge（`flags bit16`），且 `bss_end_addr` 等于
  `load_end_addr`（当前镜像满足；若将来出现真实 .bss，stage2 需要补清零）。

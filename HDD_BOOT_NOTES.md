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
LBA 1..4         stage2.s   2048 B  实模式加载器：INT13h 读 + INT15h AH=87h 搬移
LBA 5..2047      ——                 1 MiB 空隙，未使用
LBA 2048..        FAT32 分区         由 fat_mkfs 建立
分区之后          kernel.bin          由 install 从内存拷入（见下）
```

- **stage1**（`boot/stage1.s`）：只做一件事——把 stage2 从 LBA 1 读到 `0x0000:0x7E00`
  然后跳过去。分区表和 `0xAA55` 保留，安装器只覆盖前 `0x1BE` 字节。
- **stage2**（`boot/stage2.s`）：**全程实模式**。开 A20、读 INT 15h AH=88h 的扩展
  内存大小，然后循环：INT 13h AH=42h 读 120 扇区到 0x10000 的 bounce buffer，
  再用 INT 15h AH=87h（BIOS 块移动服务）把它搬到 `0x01000000`。全部读完后
  一次性进入保护模式，伪造 multiboot info（`0x9000`），`eax=0x2BADB002`、
  `ebx=0x9000`，跳到 **multiboot header 里的 `entry_addr`（`load_addr + 0x1C`）**。

### 为什么是 INT13h + INT15h 而不是自己驱动 ATA

两条路都实现并验证过，最终选 INT13h 是因为**通用性**：

- **ATA PIO 版本**（曾经跑通）：进保护模式后用 `0x1F0` 端口 + `rep insw` 读盘。
  实测约 4800 扇区/秒，10 MiB 内核 4 秒读完，比 INT13h 快。但它**只认 legacy
  IDE 端口**——纯 AHCI 的机器（VMware 的部分 SATA 配置就是）根本不暴露 `0x1F0`，
  会停在 `ata_error`。
- **INT13h + INT15h 版本**（当前采用）：只用 BIOS 服务，任何能启动的 x86 都能用。
  代价是慢一些（BIOS 逐扇区读 + 两次搬移）。

### 关键点：入口不是 load_addr

内核镜像开头是 32 字节的 multiboot header（`0x1BADB002`…），真正的入口在
header 的 `entry_addr` 字段（偏移 `0x1C`）。跳到 `0x1000000` 本身是跳进了数据，
必然崩溃。stage2 现在是现读 header 里的入口地址，所以内核重新链接也不需要改
bootloader。

### 三个必须记住的 BIOS 细节

1. **INT 13h AH=42h 单次最多 127 扇区**。写 128 会让 BIOS 越界，现象是第二次
   调用直接把机器复位。现在用 120。
2. **INT 15h AH=87h 的 `CX` 是字数（word），不是字节数**。传字节数会搬双倍长度、
   跑出 buffer 末尾。字节数 / 2 才对。
3. **INT 15h AH=87h 的 GDT 里偏移 `0x20`/`0x28` 是 BIOS 自己的 CS/SS 描述符**，
   必须填成有效的 flat 描述符；留成 null 会让 BIOS 切保护模式时 #GP → triple
   fault（现象：串口停在搬移前的最后一个探针，之后整机复位）。
4. **描述符是 8 字节**：`limit_lo(2) base_lo(2) base_mid(1) access(1)
   limit_hi+flags(1) base_hi(1)`。把 `limit_hi+flags` 写成 `.word` 会让整张
   GDT 错位一格，表就完全无效了。

另外，早期版本用「INT13h 读一块 → 进保护模式搬一块 → 回实模式」的循环，
**第一次正常，第二次 `int 0x13` 就 triple fault**——SeaBIOS 的磁盘服务本身是
32 位 thunk，换掉 GDTR/IDTR 后回来再调它状态已经坏了。这也是为什么现在要么
全程实模式（当前方案），要么全程保护模式（ATA 方案），不能来回切。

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

- **依赖 BIOS 的 INT 13h 扩展（EDD）**。1998 年以后的机器都有；纯 UEFI 无 CSM
  的机器没有实模式 BIOS，这套方案不适用（那种机器要另做 UEFI 引导）。
- **速度**：每批 120 扇区两次 BIOS 调用，10 MiB 内核约 8-10 秒。想更快可以
  在保护模式下自己驱动 ATA（见上面 ATA PIO 的说明），代价是牺牲 AHCI 兼容性。
- stage2 每 4096 扇区往 COM1 打一个 `.` 作为心跳，串口日志里那串点就是它；
  读盘失败时打 `E` 并停机。
- 内核必须是 multiboot 1 + AOUT kludge（`flags bit16`），且 `bss_end_addr` 等于
  `load_end_addr`（当前镜像满足；若将来出现真实 .bss，stage2 需要补清零）。
- multiboot info 放在 `0x9000`，**内核会很快复用它**。`kernel_main()` 在入口
  处把 `boot_loader_name` 复制到 `boot_loader_name_buf`，`cmd_about()` 之后
  才读得到；直接留到 shell 里读 `multiboot_info_ptr` 只会读到 0。

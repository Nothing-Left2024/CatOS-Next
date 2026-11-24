# SATA / SMP / 多分区 —— 实现与踩坑记录

本文件记录一次较大的功能批次：AHCI(SATA) 驱动、CPU 多核、硬盘多分区（并映射到 `/dev`）。

---

## 1. AHCI (SATA) 驱动

### 1.1 结构

| 文件 | 作用 |
|---|---|
| `src/pci.c` / `include/pci.h` | 公共 PCI 配置空间访问（从 `net.c` 里抽出来），`pci_find_class()`、`pci_bar()` |
| `src/ahci.c` / `include/ahci.h` | AHCI 控制器与端口驱动 |
| `src/block.c` / `include/block.h` | 块设备抽象：AHCI 优先，失败回退 legacy ATA |
| `src/ata.c` | 原有 PIO ATA，保留作为回退 |

上层（`fat.c`、`part.c`、`devfs.c`）只调用 `block_read/block_write/block_total_sectors`，
不再直接依赖某个控制器。

### 1.2 初始化流程

1. `pci_find_class(0x01, 0x06, 0x01)` 找 AHCI 控制器，置 `PCI_COMMAND` 的 MEM+MASTER。
2. 取 BAR5（ABAR），**必须 `paging_map_mmio()`**——内核页目录只映射 RAM，设备 BAR 不映射就会在
   第一次读寄存器时页错误。
3. `GHC.AE=1` → `GHC.RST=1` → 轮询 RST 清零 → 重新 `AE=1`。
4. 读 `PI`，对每个已实现端口读 `PxSSTS`/`PxSIG`，选第一个 `PxSIG==0x0101` 的端口；
   没有匹配时退回第一个 `PxSSTS.DET==3` 的端口。
5. 分配并清零 DMA 结构（都在内核堆，identity map 使 VA==PA）：
   - `PxCLB`：命令列表，**1 KiB 对齐**
   - `PxFB`：FIS 接收区，**256 B 对齐**
   - 每个 slot 一张 256 B 命令表，**256 B 对齐**
6. `PxCMD.ST=0` → 等 `CR=0` → 写 CLB/FB → `PxIS=0xFFFFFFFF` → `FRE=1` → 等 `FR=1` → `ST=1` → 等 `CR=1`。
7. `IDENTIFY DEVICE (0xEC)` 取真实容量，读 words 100..103（48 位 LBA 扇区数）。

### 1.3 命令结构（关键，容易写错）

命令头 32 字节：

| 偏移 | 字段 |
|---|---|
| 0 | `CFL`(0-4) / `A`(5) / **`W`(6)** / `P`(7) / `R`(8) / `B`(9) / `C`(10) / `PMP`(12-15) |
| 2 | `PRDTL` |
| 4 | `PRDBC`（HBA 回写） |
| 8 | `CTBA`（命令表物理地址） |
| 12 | `CTBAU` |

**FIS 不在命令头里**：命令表布局是 `CFIS(64B) @0`、`ACMD(16B) @0x40`、`PRDT @0x80`。
把 FIS 放进命令头会导致命令永远不完成或数据错乱。

PRD 的 `DBC` 是**字节数减一**，上限 22 位（4 MiB）——所以一次命令可以读 128 扇区（64 KiB），
不需要拆成多条命令。

### 1.4 踩过的坑

| 现象 | 根因 |
|---|---|
| `pi=0x80000000`，明明 6 个端口却报“端口 0 不存在” | 寄存器偏移整体错位：写成 `GHC=0x00/PI=0x04/VS=0x08/CAP=0x0C`，正确的是 `CAP=0x00/GHC=0x04/IS=0x08/PI=0x0C/VS=0x10` |
| `port_start` 一直失败 | `CMD_CR`/`CMD_FR` 写成 bit5/bit6，实际是 **bit15/bit14** |
| 端口起来了但读盘失败 | 命令表/FIS/PRD 全塞在 32 字节命令头里；FIS 与 PRDT 必须在命令表（CTBA） |
| 一读 FAT 就失败，报“No FAT32 volume” | `read_fat_region()` 一次读 128 扇区，驱动把上限错设成 16 扇区 |
| `smp` 里 `PxSIG=0xFFFFFFFF` 但 `SSTS.DET=3` | QEMU 的 ich9-ahci 在端口启动前不填 `PxSIG`，因此按 DET 兜底选择端口 |

---

## 2. CPU 多核（SMP）

### 2.1 设计取舍

内核里 `current`、进程表、kmalloc、VGA、键盘缓冲全是单线程全局状态，没有锁。
所以这一版做的是**最小可用 SMP**：BSP 继续跑整个系统，AP 只在自己的 idle 循环里累加计数，
不碰任何内核全局结构。这样可以先证明 AP 真的在跑内核代码，而不引入竞态。

### 2.2 启动流程

1. `CPUID.1:EDX[9]` 检查是否支持 APIC。
2. 读 `IA32_APIC_BASE`(MSR 0x1B)，取 LAPIC 物理地址并置 enable 位。
3. `paging_map_mmio(lapic, 4 KiB)`，写 `SVR=0x1FF` 打开 APIC。
4. 找 CPU：
   - 先扫 `0xF0000..0xFFFFF` 找 `_MP_`，再解析 `PCMP` 表得到 APIC ID 列表；
   - **MP 表少于 2 个 CPU 时按 APIC ID 0..7 探测**（QEMU 11 仍然提供 MP 表，但只列 BSP）。
5. 把 `boot/smp_tramp.s` 的 flat 镜像复制到 `0x8000`，并在固定偏移打补丁：
   `0xF0` 入口地址、`0xF4` 内核 PD、`0xF8` slot 计数器、`0xFC` AP 栈区顶部。
6. 对每个 AP：`INIT` → 等 10 ms → `SIPI(vector 8)` → 等 1 ms → 再 `SIPI`。
7. AP 在实模式启动 → 装 GDT → 置 PE → 32 位代码里用 `lock xadd` 原子领一个 slot →
   算出自己的 16 KiB 栈 → 载入内核 CR3 → `call smp_ap_entry(slot)`。

### 2.3 trampoline 的构建

`boot/smp_tramp.s` 以 `0x8000` 为基址链接（`boot/smp_tramp.ld`），`objcopy -O binary`
得到 288 字节 flat 镜像，再由 `boot/smp_tramp_blob.s` 用 `.incbin` 嵌进内核。
符号同时导出 `_smp_tramp_blob` 和 `smp_tramp_blob`——i386-pe 工具链给 C 符号加下划线。

### 2.4 验收

| 场景 | 结果 |
|---|---|
| `-smp 1` | `cpus detected: 1`，`APs online: 0` |
| `-smp 2` | `cpus detected: 2`，`APs online: 1`，ap0 ticks 数百万 |
| `-smp 4` | `cpus detected: 4`，`APs online: 3`，三核计数各数百万 |

`/dev/cpuinfo` 同样输出核数、在线 AP 数与每个 AP 的计数。

---

## 3. 硬盘多分区

### 3.1 实现

`src/part.c` 解析 MBR：

- 4 个主分区项（`0x1BE` 起，16 字节/项）
- 扩展分区（类型 `0x05/0x0F/0x85`）走 EBR 链，最多 16 层，逻辑分区起点相对**当前 EBR** 计算

结果表供两处使用：

1. `devfs` 把每个分区暴露成 `/dev/hda1`…`/dev/hdaN`；`cat` 显示类型、起始 LBA、扇区数、后端。
2. `fat_mount_at(lba)` 允许把 FAT32 驱动挂到任意分区的起始 LBA。

### 3.2 shell 命令

| 命令 | 作用 |
|---|---|
| `disk` | 块设备后端、总扇区、全部分区表 |
| `mount` | 挂载启动光盘到 `/cd`（原有行为） |
| `mount N` | 把 FAT32 卷切到 `/dev/hdaN`，并 `chdir /` |

切换前会 `fat_sync()` 刷脏 FAT，避免丢数据。

### 3.3 验收

```
catos:/home/user$ disk
block backend : ahci
total sectors : 8388608 (4096 MiB)
partitions    : 1
  /dev/hda1  type=0x0c  start=1  sectors=8388607  4194303 KiB

catos:/home/user$ mount 1
mounted /dev/hda1 (1046523 clusters)
catos:/$
```

AHCI 下 `touch` 建文件、`rm` 删文件均正常，说明 DMA 读、写、FAT 回写整条链路可用。

---

## 4. 测试方法

`build/qrun.py` 新增两个环境变量：

| 变量 | 作用 |
|---|---|
| `QRUN_EXTRA` | 追加任意 QEMU 参数（如 `-smp 4 -device ahci,id=ahci`） |
| `QRUN_DRIVE` | 替换默认 IDE 磁盘参数（例如把同一镜像挂到 `bus=ahci.0`） |

AHCI + 4 核实测：

```sh
QRUN_EXTRA="-smp 4 -device ahci,id=ahci" \
QRUN_DRIVE="-drive id=hd0,file=I:/Files/CatOS-grub/disk.vhdx,format=vhdx,if=none -device ide-hd,drive=hd0,bus=ahci.0" \
python build/qrun.py "disk; cpu; mount 1" 5
```

注意 `-device ahci` 必须排在 `ide-hd` **之前**，否则 QEMU 报 `Bus 'ahci.0' not found`。

---

## 5. 0.17：完整 SATA（每个端口一块盘）

AHCI 驱动从“只挑一个端口”改成**枚举所有实现的端口**，每个有 ATA 盘的端口都是独立的块设备：

- 每个端口有独立的命令表 / FIS / PRDT（都从堆分配、按 1 KiB / 256 B 对齐），
  独立 IDENTIFY 容量与签名；ATAPI（光驱，`PxSIG==0xEB14`）识别后跳过。
- 命令用 **READ/WRITE DMA EXT(0x25/0x35) + 完整 48 位 LBA**，单 PRD 最多 4 MiB；
  上层 LBA 目前是 32 位，48 位高字节显式写 0。
- 命令出错（TFD.ERR/BUSY 或超时）会**软复位端口并自动重试一次**。
- `ahci_rescan()` 重查每个端口的 `PxSSTS.DET`，可发现后插入的盘（轮询式热插拔）。

块层新增多盘 API：`block_disk_count / select_disk / cur_disk / disk_sectors /
disk_name / rescan`。启动盘恒为 0，`block_read/write` 等无参调用作用于当前盘，
上层（part/fat）无需改动。shell 的 `disk` 命令扩展为：

| 命令 | 行为 |
|---|---|
| `disk` | 列出所有盘（`*` 标当前）+ 当前盘 MBR 分区表 |
| `disk N` | 选盘 N、重读 MBR、重挂它的第一个 FAT32 卷 |
| `disk rescan` | 重新探测 SATA 端口 |

实测（QEMU `-device ahci` 挂两块盘）：

```
disks         : 2
  /dev/ahci0 *  4096 MiB
  /dev/ahci1    128 MiB
disk 1 -> selected /dev/ahci1, 无 MBR（空盘）
disk 0 -> selected /dev/ahci0, mounted hda1
```

## 6. 0.18：多控制器 / GPT / live RAM 盘 / hwinfo

### 6.1 多 AHCI 控制器

`ahci.c` 重构成「控制器表 + 端口池」：

```c
typedef struct { volatile uint32_t *abar; uint32_t pi;
                 uint16_t vendor, device; uint8_t bus, dev, fn, progif; } ahci_ctrl_t;
static ahci_ctrl_t ctrls[AHCI_MAX_CTRL];      /* 4 */
static ahci_port_t ports[AHCI_MAX_CTRL * AHCI_MAX_PORTS];
```

- 用新加的 `pci_find_class_nth()` 逐个取第 N 个 class 01:06 设备（不再只看第一个）。
- **不再过滤 prog-if**：只要求 `subclass=0x06`。板载 SATA 在 IDE 兼容模式（prog-if 0）
  或 legacy（0x80）时仍然暴露可用的 AHCI 引擎；是否真是 AHCI 由 ABAR 里的
  `CAP`/`VS` 判断（`0xFFFFFFFF`/0 视为无效 BAR，直接跳过，不影响后续控制器）。
- 每块盘记录 `ctrl/phys`，`disk` 与 `hwinfo` 显示成 `ctrl0/port0`；
  `AHCI_MAX_PORTS` 仍为 8（实现位图掩码到 8 位）。

### 6.2 COMRESET

冷盘或固件留下的未知链路状态会让 `PxSSTS.DET != 3`，旧代码直接放弃。现在先做一次
COMRESET 再判断：

```c
PW(p, PxSCTL, 0x301);   /* DET=1: COMRESET */
delay_us(2000);
PW(p, PxSCTL, 0x300);   /* DET=0: 让链路重新训练，轮询 DET==3 最多 ~400 ms */
```

同时把 `PxIE` 清零（纯轮询）、启动前清 `PxSERR`，避免上一次出错的中断/错误位干扰
IDENTIFY。QEMU/VMware 里 DET 一开始就是 3，这段是空转，不影响启动速度。

### 6.3 GPT

`part_init()` 先看 MBR 里有没有 0xEE（保护性 MBR）。有就调 `gpt_scan(1)`：
读 GPT 头（`EFI PART`），取 `PartitionEntryLBA/0x48`、`NumberOfPartitionEntries/0x50`、
`SizeOfPartitionEntry/0x54`，逐条读 128 字节项，把首/末 LBA 换算成我们的
`part_ent_t`：

| GPT 类型 GUID | 映射 type | 说明 |
|---|---|---|
| C12A7328-F81F-11D2-BA4B-00A0C93EC93B | 0x0C | EFI 系统分区（FAT） |
| EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 | 0x07 | Windows 基本数据（FAT/NTFS 候选） |
| 其他 | 0x83 | 只列出，不尝试挂载 |

主头读不出来时再试备份头（最后一个扇区）。`fs_init()` 改成**按顺序尝试每个 FAT 候选
分区**，所以「NTFS 在前、ESP 在后」的 Windows GPT 盘也能挂到 `/bin` 所在的卷。

### 6.4 live 模式（无盘）

`block_init()` 之后若一块盘都没有，`kernel.c` 依次尝试 16/8/4 MiB 的 RAM 盘：

```c
block_ramdisk_create(mb * 2048u);   /* 4 KiB 页 + LBA→页 间接，无需连续物理内存 */
fat_mkfs();                          /* 在 RAM 盘上写 MBR + FAT32 */
part_init();
```

`block.c` 的 RAM 后端只是 `lba>>3` 找页、`(lba&7)*512` 找偏移，读/写都走同一套
`block_read/write`，因此上面 FAT/CE/desktop 一行都不用改。shell 启动会打印
`storage: no disk found -> live session on a 16 MiB RAM disk`。

### 6.5 hwinfo

`src/hwinfo.c`（`hwinfo` / `hw`）：CPUID 厂商串、品牌串（0x80000002..4）、
family/model/stepping、特性位（SSE2/PAE…）、核数、multiboot 内存 + 页框/堆、
显示模式、RTC、bootloader、SATA 控制器与端口位图、每盘型号容量、分区表、
PCI 设备全表（识别到 class 01:08 会提示“NVMe 无驱动”）、网卡 MAC/IP。

### 6.6 验收

| 场景 | 结果 |
|---|---|
| 无 `-drive`（live） | `ram disk 16 MiB (live)`，26 个内置应用写入 RAM 盘，`desktop` 正常出现图标与 Start |
| `-device ahci` + 32 MiB 空盘 | `sata ctrl 0 : 8086:2922 pi=003f`，`/dev/ahci0 32 MiB ctrl0/port0 "QEMU HARDDISK"`，`format` 后 MBR+0x0C 分区、26 个应用落盘，重启自动挂载 |
| 两个 `-device ahci` 各挂一盘 | 2 个控制器、2 块盘（`ahci0 32 MiB ctrl0/p0`、`ahci1 16 MiB ctrl1/p0`） |
| GPT 镜像（ESP + Windows 基本数据） | `table: GPT`，`/dev/hda1 type=0x0c start=2048`、`/dev/hda2 type=0x07 start=10240` |
| `-drive if=ide`（PATA 回退） | `block backend : ata`，`/dev/ata0 16 MiB` |
| `-m 64` 内存 + live | 仍能分配 16 MiB RAM 盘并启动桌面 |

## 7. 0.18.1：`cd` 这类命令在 SATA 上「不兼容」的三个真因

排查结论：SATA 的读写在 FAT32 卷上是正常的（32 MiB / 1 GiB、MBR/GPT 均验证），
问题都在「卷有没有挂上、挂上后状态有没有同步」：

1. **空白新盘没人建卷**：IDE 的 `disk.vhdx` 是老卷，所以一切正常；新挂的 SATA 盘
   没有分区表 → `fs_init()` 挂不到东西 → 所有文件命令失效，`cd` 只报
   `no such directory`（因为 `fs_chdir` 在未挂载时返回 `FS_ERR_NOENT`）。
   现在 `shell_run()` 在 `fs_fs_ready()==0 && block_disk_count()>0 &&
   block_is_blank_disk()` 时自动 `fat_mkfs()+part_init()+fs_init()`，
   打印 `storage: blank disk -> FAT32 created automatically (/dev/ahci0p1)`。
   判据是 LBA0 没有 `0x55AA`：有分区表/有文件系统的盘绝不碰。
2. **`mount N` / `disk N` 没更新挂载状态**：这两条命令直接调 `fat_mount_at()`，
   但 `fs_ready` 只在 `fs_init()` 里置位。在「开机没挂上」的盘上手动 `mount 1`
   成功后，`cd` 仍然认为没有文件系统。新增 `fs_mount_done()` / `fs_unmount()`，
   `mount N`、`disk N`、`disk rescan` 现在都同步状态（`disk N` 切盘前先 unmount，
   避免拿旧卷的几何去读新盘）。
3. **错误信息全是 `no such directory`**：`fat_mount_at()` 改成每个失败点写
   `fat_last_error()`（`no boot record (blank volume?)` / `NTFS volume (only FAT32 is
   supported)` / `FAT16 volume (...)` / `exFAT (...)` / `unsupported sector size` /
   `FAT32 table too large to cache` / `cannot read the FAT table`），
   `cd`、`ls`、开机提示都把它显示出来；`fs_init()` 在多分区都失败时保留**具体的**
   那条（不再被 `fat_probe()` 的 `no FAT32 partition` 覆盖）。

顺带修掉的两个隐患：

- `/dev` 分区节点名原来写死 `hdaN`，而 `disk` 显示 `ahci0` → 两处对不上。
  现在 `part_dev_name()` 用 `block_disk_name()` 拼 `<disk>p<N>`：`ahci0p1` /
  `ata0p1` / `ram0p1`；`part_by_name()` 仍接受旧 `hdaN` 别名。
- `fs_cwd_index()` 返回 `uint16_t`（簇号 > 65535 会被截断），改为 `uint32_t`；
  `reboot` 前补 `fat_sync()`，不再丢缓存里的 FAT 扇区。

验收（QEMU，全部 headless 自动跑）：

| 场景 | 结果 |
|---|---|
| 64 MiB 全零 SATA 盘 | 自动建卷 → `catos:/home/user$`，`mkdir/cd/touch/ls` 全通 |
| 32 MiB 全零 PATA 盘 | 同上，`/dev/ata0p1` |
| NTFS 格式的分区（type 0x07） | `cd: no filesystem mounted - NTFS volume (only FAT32 is supported)` |
| FAT16 格式的分区（type 0x06） | `ls: no filesystem mounted - FAT16 volume (only FAT32 is supported)` |
| NTFS(p1)+FAT32(p2) 混合盘 | 开机挂 p2；`mount 1` 报 NTFS 原因；`mount 2` 重新挂上，`ls /` 正常 |
| 已格式化 32 MiB SATA 盘 | 直接挂载（`26 apps up-to-date`），桌面正常 |

## 8. 0.18.2：`format` 不再“假成功”，挂载变成惰性

用户现场：4096 MiB SATA 盘上 `format` 打印了成功（8 sectors/cluster + 顶层目录），
紧接着 `cd /dev` 却是 `cd: no filesystem mounted - unknown error`。

排查发现三层问题，都不在 FAT 读写本身：

1. **`format` 完全不检查写入**。`fat_mkfs()` 里 `block_write()` 的返回值全被丢弃，
   MBR/BPB/FAT 一个字节没写进去也照样打印 “formatted”。宿主机磁盘写满（VM 镜像无法增长）、
   磁盘只读（冻结快照）、驱动器实际容量小于 IDENTIFY 报告，都会走到这里。
   现在：所有写入走 `mwrite()`，失败即 `return mfail("write failed (read-only disk, or it is
   smaller than it reports)")`；写完 MBR/BPB 后**回读 DBR**、写完 FAT 后**回读 FAT 首扇区**
   （`0xFFFFFFF8/0x0FFFFFFF` 模式），不匹配就报
   `disk does not store what was written (read-only?)` / `FAT writes do not stick`。
   `format` 现在打印真实几何：`8 sectors/cluster, 1046523 clusters / volume @ LBA 1`。
2. **“unknown error” 是错误信息被覆盖**。`fs_init()` 会把 `fat_last_error()` 拷进 `keep`
   再交给 `fat_probe()`；没有挂载尝试时 `fat_last_error()` 返回的是**显示用占位串**
   `"unknown error"`，于是它被当成真实原因写回 `mount_err`，把 `fat_probe()` 真正的
   失败原因盖掉了——用户看到的正是这个。现在 `fat_has_error()` 区分“真的有消息”，
   占位串永不回写；`fs_ensure_mounted()` 保留**第一条具体**原因（如 `NTFS volume ...`）。
3. **`format` 之后没人重新挂载**。`fs_format()` 是 `fat_mkfs(); fs_init();`，而 `fs_init()`
   用的还是格式化**之前**的分区表（`part_init()` 在 `cmd_format()` 里排在后面）。
   现在 `fs_format()` = `fat_sync → mkfs → part_init → fs_ensure_mounted → chdir("/")`，
   返回 0/-1；`cmd_format()` 据此打印成功几何或失败原因。

顺带：

- **惰性挂载**：`cd` / `ls` / `run` / `spawn` / `desktop` 在 `!fs_fs_ready()` 时调用
  `fs_ensure_mounted()`（重读分区表 → 逐个 FAT 候选 → `fat_probe()` → 兜底 `fat_mount_at(1)`），
  所以格式化后、换盘后无需重启；`/cd` 仍走 ISO9660，不受影响。
- **`fat_mkfs()` 的 FAT 其实没写**：`write_fat_region()` 只写“脏”扇区，而 mkfs 直接
  `memz(fat_cache)` 后写字节，从不置脏位 → 重新格式化时盘上还是**旧卷的簇链**。新增
  `dirty_mark_all()` 强制全量回写（4 GiB 卷 = 2 × 4 MiB）。
- **`fat_mkfs()` 边界**：`sectors/cluster` 上限 128（64 KiB），超出 4 MiB FAT 的巨盘改为
  **截短分区**（约 64 GiB）而不是写出非法的 SPC 字节；`vol_total < 4096` 直接拒绝。
- **AHCI 坏盘快速失败**：连续 4 条命令失败后该端口短路返回 -1（此前每条命令都要
  1 s 超时 + 软复位 + 再 1 s，一次 `cd` 的挂载尝试能卡 20 s 以上，看起来像死机）；
  `port_bring_up()` 清零计数，`disk rescan` 可恢复。

验收（QEMU 无头，blkdebug 注入 EIO 模拟坏盘）：

| 场景 | 0.18.1 | 0.18.2 |
|---|---|---|
| 4 GiB 空 SATA → `format` → `cd /dev` | 成功（复现不了时通过） | 成功，打印 `1046523 clusters` |
| 32 MiB 空 SATA → 开机自动建卷 → `mkdir/cd/touch/ls` | 通过 | 通过 |
| NTFS 分区 → `format` 覆盖 | 通过 | 通过，先报 `NTFS volume (...)` |
| 注入写错误（模拟宿主机磁盘满/只读） | 打印 “formatted”，`cd` 报 `unknown error` | `format: FAILED - write failed (...)`，`cd` 报 `cannot read sector 0`，命令秒回 |
| 已格式化 32 MiB SATA → `desktop` | 通过 | 通过（截图见交付） |
| IDE(PATA) 32 MiB → `cd /t1` | 通过 | 通过 |
| 无盘 live → RAM 盘 → `desktop` | 通过 | 通过 |

## 9. 仍存在的边界

- SMP 只做到“AP 活着”，没有 per-CPU 调度、没有锁，因此不能把进程/文件系统放到 AP 上跑。
- AHCI 每端口单 command slot 集（4 槽）、轮询完成，没有 NCQ、没有中断；
  热插拔是 `disk rescan` 主动触发而非中断驱动。
- “完整 SATA”指每端口一块 ATA 盘；端口上的 master/slave 双设备只支持 device 0
  （SATA 本来就是 1:1），ATAPI 光驱只识别不驱动。
- 分区表支持 MBR（含 EBR 链）与 GPT（主/备头），但**不支持 GPT 的 2 TiB 以上分区**
  （块层 LBA 是 32 位，超过会被跳过）。
- FAT32 一次只挂一个卷（`mount N` 是切换而不是叠加多挂载点）。
- RAM 盘最大 16 MiB（`RAMDISK_MAX_PAGES`），只够放 26 个内置应用与用户小文件；
  live 模式下没有 swap，`format` 也只是重造这块 RAM 盘。
- NVMe 只识别不驱动（`hwinfo` 会提示），SATA 走 AHCI，IDE 模式 SATA 走 ATA PIO。
- 文件系统只挂 FAT32：FAT12/FAT16/exFAT/NTFS 能被**识别并报出类型**（`cd`/`ls` 会说明原因），
  但不会挂载；要在这类盘上用 CatOS 请先 `format`（会清盘）。
- FAT 表整体缓存在 4 MiB 里，超过的 FAT32 卷（约 >16 GiB 且 512 B 簇的第三方格式）会被拒绝；
  `fat_mkfs()` 自己建的卷永远在限额内。

---

## 6. VMware 上 SATA 盘不可用（`format` 写失败 / `ls` 读不到扇区）

### 6.1 现象

VMware Workstation 里用 SATA（`15ad:07e0`，4 GiB VMDK）启动：

```
storage: ahci 15ad:07e0, 1 ctrl, 1 disk /dev/ahci0 4096 MiB
[!] No usable FAT32 volume.  cannot read sector 0
format: FAILED - write failed (read-only disk, or it is smaller than it reports)
ls: no filesystem mounted - cannot read sector 0
```

QEMU 的 ich9-ahci 上同样的镜像一切正常。

### 6.2 根因

| # | 根因 | 后果 |
|---|---|---|
| 1 | `TFD_BUSY` 定义成 `1 << 7`。AHCI 里 bit7 是 **DRDY（设备就绪）**，BSY 是 bit6 | 每条完成的命令都被当成“忙”，`ahci_cmd()` 报错并软复位重试，4 次后端口停用 → 读 0 扇区失败、`format` 第一笔写就失败 |
| 2 | VMware 先清 `PxCI` 再写状态 FIS，驱动在 CI 清零后立刻读 `PxTFD`，拿到 `0xC0(BSY\|DRDY)` 的中间态 | 即使改成 bit6，仍会误判；必须等 BSY 落下再看 ERR/DF |
| 3 | `port_stop()` 只清 `PxCMD.ST`，没清 `FRE` | 再次 `port_start()` 时在 `FR=1` 状态下改 `PxFB`，VMware 日志报 `AHCI-VMM: PxFB being modified while PxCMD.FR is set`，违反 AHCI 1.3.1 §10.1.1 |
| 4 | 串口从未初始化（原注释说 `net_init()` 会做，但 net.c 重写后那段没了） | VMware 沿用固件残留的 5 数据位格式，`[ahci]` 日志变成乱码（每个字节只剩低 5 位），排障时完全读不出来 |

### 6.3 改动

| 文件 | 改动 |
|---|---|
| `src/ahci.c` | `TFD_BUSY(1<<7)` → `TFD_BSY(1<<6)` + `TFD_DF(1<<5)`；新增 `cmd_wait()`：等 `PxCI` 清零 → 轮询 `PxTFD` 直到 BSY 落下 → 只把 `ERR/DF` 当失败；`ahci_cmd()` 与 `port_identify()` 都改用它 |
| `src/ahci.c` | `port_stop()` 按规范两步停：清 `ST` 等 `CR=0`，再清 `FRE` 等 `FR=0` |
| `src/ahci.c` | 失败日志补上 `lba/n/ci/tfd/cmd/is/serr`，下次一眼能看出是超时还是设备报错 |
| `src/kernel.c` | 新增 `serial_init()`（115200 8N1，FIFO 打开），在 `vga_init()` 之后立即调用；新增 `#ifdef STORAGE_SELFTEST` 的 `storage_selftest()`（无键盘的 VMware 验证用，调用 `fs_format()` 并把结果打给 COM1） |

### 6.4 验收

| 环境 | 结果 |
|---|---|
| VMware SATA 4 GiB（`build/catos_sata.vmx`，headless + COM1 到文件） | `selftest: format OK, 1046523 clusters, 8 sectors/cluster`，全程无 `[ahci] cmd err`；重启后 `[ce] up-to-date`（卷可读、已挂载） |
| QEMU ich9-ahci 32 MiB | `format` → 64479 簇，`ls /` 15 个目录正常 |
| QEMU IDE（legacy ata） | `ls /` 正常，未受影响 |

复现环境：`build/catos_sata.vmx`（sata0:0 = `sata4g.vmdk`，`serial0.fileType=file` → `build/vm_serial.log`），
`vmrun -T ws start ... nogui`。

---

## 7. 构建陷阱：ISO 里的 kernel.bin 是旧的

`build/patch_work_iso.py` 一直采用“往模板 ISO 末尾追加 kernel.bin + 在根目录**新增**一条记录”的做法。
模板 `build/catos_work.iso` 本身就是从旧 `catos.iso` 复制来的，里面**已经有一条** `kernel.bin` 记录。
GRUB 的 ISO9660 读取器取**第一条**同名记录，于是每次构建出的 ISO 都启动模板里的旧内核，
新内核被写在镜像末尾但永远用不到——源码改了、行为不变，非常难查（本轮 VMware 排查一开始就被它误导）。

修复：脚本改为**就地改写**已有的 `kernel.bin` 记录（LBA + 大小），没有记录时才追加；并断言同名记录只有一条。

自检方法：解析 `catos.iso` 的 PVD → 根目录 → `kernel.bin` 记录的 extent LBA/大小，
把该区间与 `build/kernel.bin` 做 md5 比对（应完全一致）。

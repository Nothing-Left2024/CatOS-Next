# CatOS — 基于 GRUB 的 32 位类 Unix 教学操作系统

## 特性
- 32 位 x86 (i386)，GRUB Multiboot 1 引导
- **完全 32 位**：进入保护模式后不再返回实模式（VGA 模式切换直接编程寄存器）
- **物理页框分配器 + 内核堆**：解析 multiboot mmap，4 KiB 位图，`kmalloc/kfree`（first-fit + 合并），`mem`/`memtest` 可视化与自检
- **分页 + ring 3 隔离**：内核恒等映射，每个 CE 进程独立页目录/私有窗口；用户态野指针只会杀掉该进程，shell 存活
- **抢占式调度**：PIT 100 Hz 时间片轮转，`run`（前台）/`spawn`（后台）/`ps`/`kill`，支持并行跑多个 CE 程序；32 进程槽（Phase 3b）
- **fork() + COW（Phase 3b）**：CE 应用可调 `fork()`；父子共享只读页，任一方写入时
  由 #PF 复制私有副本（引用计数保证退出一致）。单次 fork 约 12 页而非整份地址空间；
  `forktest.ce` 验证写隔离。按需分页/mmap 尚未实现
- **同步原语 + 内核线程（Phase 1）**：`atomic_cas` / `spinlock` / `mutex` / `semaphore` / `waitqueue`，
  `kthread_create` 内核线程与进程统一调度，`synctest` 命令验证 20 万次原子计数精确 +
  mutex 真争用 + lockdep 报出故意构造的 AB-BA 死锁
- **fd 表 + 多开文件 + pipe + 信号（Phase 2）**：每进程 8 个 fd（0/1/2 = stdio），
  文件缓冲池 4 槽（多个编辑器不再互相踩数据），`ipc_pipe` 环形管道、`dup2`、`kill`/`signal`
  基础信号；`iptest` 命令验证管道往返 + 双文件隔离 + 信号 handler 投递
- **多用户与权限（Phase 4）**：账号持久化在 `/etc/passwd`（`name:uid:hash:home`），
  `users`/`useradd`/`userdel`/`passwd`/`login`/`su`/`whoami` 全套命令；
  每个账号有独立 `/home/<name>` 作为本地存储，登录后自动进入，`cd ~` 回到 home；
  `format`/`install`/`mount N`/`kill`/`useradd`/`userdel`/`fsck -r` 需 root；
  32 条审计环（`audit`）；口令是 FNV-1a 教学哈希，非真实安全
- **启动页 + 进度条**：文本模式启动画面，块字母 logo 与逐格推进的进度条，
  各初始化阶段报告百分比（约 7 秒，刻意放慢便于观察）
- **启动选择**：开机扫描所有磁盘分区，找到已安装的 CatOS 就用它（而不是
  RAM 盘临时环境），并比较 `/etc/version` 与内核版本，旧安装会提示升级；
  `version` 命令随时查看内核版本与卷版本
- **运行模式（live / installed）**：无磁盘或用 RAM 盘启动时为 `live-cd`，
  禁用持久化账号管理等高级功能并提示 `install` 到硬盘；真实磁盘装好系统后为
  `installed`，启动横幅直接显示当前模式
- **可靠性与崩溃恢复（Phase 5）**：内核日志环 + 落盘 `/var/log/klog`（`dmesg` 看本次、
  `dmesg -p` 看上次启动，含上次 fault/panic 记录）；`fsck` 只读检查 FAT32
  （环/交叉链接/坏链/泄漏簇），`fsck -r` 回收泄漏簇；`/var/log/state` 脏标志
  在非正常关机后于下次启动告警并提示 `fsck -r`；**扇区级 undo journal**（卷保留区
  sector 8..31）在写 FAT 表/目录项前保存旧扇区，挂载时回滚未提交事务（`journal` 查看状态）
- **VFS**：`/` 为 FAT32，`/cd` 挂载启动光盘的 ISO9660（只读，ATAPI 驱动）
- VGA 文本控制台 80x25 / 16 色；图形层支持 320x200x8（VGA 与 VMware SVGA 两条路径）
- PS/2 键盘（含 Shift/CapsLock、方向键、命令历史）与 PS/2 鼠标
  （**IRQ12 中断采集** + 轮询兜底，键鼠共享 8042 不互相饿死；软件光标最上层合成）
- **/dev 虚拟设备**：`null/zero/random/full/console/tty0/version/hostname/uptime/meminfo/cpuinfo` +
  `/dev/hdaN` 分区节点；所有设备文本输出**全程带边界**，杜绝 `ls /dev` 在多云核机器上溢出踩栈
- **块设备层 v0.18**：AHCI (SATA) → legacy PIO ATA → RAM 盘三级后端，启动时自动探测；
  AHCI 支持**多个控制器**（芯片组 + 扩展卡，最多 4 个，每个 8 端口）、**每个端口一块盘**
  （`/dev/ahci0..N`）、任意 prog-if（0/1/0x80，IDE 兼容模式下仍按 AHCI 驱动）、
  COMRESET 唤醒冷盘、48 位 LBA、IDENTIFY 容量与**型号字符串**、4 MiB PRD、
  命令出错软复位重试、`disk rescan` 轮询式热插拔
- **live 模式（无盘运行）**：一个盘都找不到时自动分配 16 MiB RAM 盘、格式化 FAT32
  并装好 `/bin`，于是 `desktop`、编辑器、所有 CE 程序在纯光盘环境下都能用
  （重启即恢复原状，适合演示 / 试机）
- **/dev 分区节点跟盘命名**：SATA 上是 `/dev/ahci0p1`、PATA 是 `/dev/ata0p1`、
  live 是 `/dev/ram0p1`（旧写法 `/dev/hdaN` 仍可当别名用），`disk` / `mount` / `/dev` 三处名字一致
- **首启空盘自动建卷**：挂了一块没分区表的新 SATA/IDE 盘，开机自动 `format` 成 FAT32
  并装好 `/bin`（只有「LBA0 没有 0x55AA」的真空盘才会这样做，有分区表/有文件系统的盘不动）
- **挂载失败说清原因**：`cd` / `ls` / 开机提示会直接写出 `NTFS volume (only FAT32 is
  supported)`、`FAT16 volume (...)`、`exFAT (...)`、`no boot record (blank volume?)`、
  `FAT32 table too large to cache` 等；`mount N` / `disk N` 会同步更新挂载状态
  （此前手动 mount 后 `cd` 仍报「没有文件系统」）
- **`format` 逐写校验**：MBR / BPB / FAT 每个写入都检查返回值，并回读 DBR、FAT 首扇区确认
  真的落盘；失败时输出 `format: FAILED - <原因>`（`write failed (read-only disk, or it is
  smaller than it reports)` / `disk does not store what was written` / `disk reports no
  usable capacity`），不再“显示格式化成功、实际没建成卷”
- **挂载是惰性的**：`cd` / `ls` / `run` / `desktop` 发现没有卷时会**自己重读分区表并挂载**
  （`fs_ensure_mounted()`），所以 `format` 之后、热插拔换盘之后都不需要重启或手动 `mount`
- **AHCI 坏盘快速失败**：连续 4 条命令出错就把该端口标记为不可用，后续 I/O 立即返回 -1
  （不再每条命令都等 1 s 超时 + 软复位），`disk rescan` 可重新激活
- **MBR + GPT 分区**：解析 4 个主分区与 EBR 逻辑分区链；遇到保护性 MBR（0xEE）
  自动改读 GPT 头与 128 字节分区项（EFI 系统分区 → FAT 候选，Windows 基本数据 → 0x07），
  每个分区作为 `/dev/hdaN` 暴露，`disk` 显示 `table: MBR/GPT`，`mount N` 运行时切换 FAT32 卷
- **`hwinfo` 硬件清单**：CPUID 厂商/型号/品牌串/特性位、物理内存与内核堆、显示模式、
  RTC、bootloader、SATA 控制器与端口位图、每块盘的型号与容量、分区表、
  整条 PCI 总线（含“NVMe 无驱动”提示）、网卡 MAC/IP
- **SMP**：MP 表探测 + INIT/SIPI 唤醒 AP（无 MP 表时按 APIC ID 探测），
  AP 使用独立内核栈与共享 CR3 运行 idle 循环，`cpu` 与 `/dev/cpuinfo` 可看各核计数
- **FAT32 持久化文件系统**（IDE/AHCI 硬盘）：多级目录、任意大小文件、**长文件名 (LFN)**、
  删除/递归删除、复制/移动、剩余空间统计、**脏扇区写回缓存**
- **四种网卡驱动，自动探测**（`src/net.c`，v0.19 重写）：Intel 8254x/e1000e（MMIO + DMA 环，
  VMware/VirtualBox/QEMU 默认）、Realtek RTL8139（I/O + 8 KiB CBR/CAPR 环）、
  AMD PCnet-PCI（I/O + 32 位描述符 style 2）、NE2000/RTL8029（I/O + 远程 DMA，不依赖 guest DMA）；
  探测顺序 e1000 → rtl8139 → pcnet → ne2000，`netdiag` / `net_probe_log()` 显示每步结果
- 自写 ARP/IPv4/ICMP/UDP/DNS/DHCP/TCP 协议栈（`src/net.c`）：**DHCP 可真正拿到租约**
  （广播目标地址不再被丢），QEMU/VirtualBox/VMware NAT 与真实 DHCP 网络都能自动配置
- **TCP 实现 + socket API**：4 个连接槽（`tcp_conn_t` 表），未确认段按 300 ms 起
  指数退避重传、5 次无 ACK 判定死链；RST/窗口更新处理；
  `sock_open/connect/send/recv/close` 按 fd 索引连接。`rtxtest` 可在无对端时自检定时器
- **curl 支持公网与裸主机名**：`curl www.baidu.com` / `curl 10.0.2.2:8080/x`；路由按 /24 自动选直连或网关，
  任何可解析的 HTTP 状态（200/301/404…）都返回正文（同 curl 不带 `-f`）
- CE 应用容器：可执行文件格式 + 系统调用表（API 2.15），支持 `exec()` 嵌套调用；
  `.ce` 头里记录程序类型（0 = 控制台 / 1 = 图形），文件管理器据此决定给终端还是给窗口
- **CDE 桌面环境 v0.12（Win95 风格）**：`desktop` 启动完整桌面外壳 —— 蓝绿壁纸、
  四个可双击图标、四色旗 **Start** 按钮 + 弹出菜单（↑↓ / Enter / Esc）、每窗口一个
  任务栏按钮、时钟。应用窗口一律用**下拉菜单**（不再有按钮行）：
  **My Computer**（File / Go 菜单、规范化路径、可直接进 `/dev`）、
  **Terminal**（**真正的完整 cmd**：GUI 命令 + 任意 shell 命令转发 + `run` / `edit` /
  `reboot` / `shutdown` + 命令历史 + `>` / `>>` 重定向）、
  **Editor**（Ctrl+S；**新文件弹 Save As 对话框**选目录 + 文件名）。
  窗口层支持标题栏/最小化/最大化/关闭/缩放/拖动/置顶，菜单 `&` 加速键、
  Alt+字母、方向键；8x12 紧凑 VGA 字库 + 12px 度量，长文本 `..` 截断。
- **桌面外壳 0.16**：`desktop.ce` 由 6 个源文件组成（`dui/dfm/dterm/dedit/dset/dmain`）——
  文件管理器有 **Rename…（重命名对话框，Enter 确认/Esc 取消，目录也能改名）** 和
  **右键上下文菜单**（桌面空白处 / 文件管理器行 / 终端 / 编辑器）；
  **双击运行 `.ce`** 时控制台程序分配一个终端窗口（它就是程序的 stdin/stdout），
  图形程序由内核托管到一个窗口里（`cde_guest_begin`，独立进程运行、崩溃不拖垮桌面，
  画面按窗口大小**自动缩放**）。
- **后台作业（API 2.13）**：`src/job.c` 给每个被窗口启动的程序配一个进程加两条管道 ——
  `cde_job_start` / `cde_job_shell` 立刻返回，`cde_job_read` / `cde_job_state`
  从事件循环里非阻塞地收输出和退出码，`cde_job_write` 把窗口里打的字送进程序的 stdin。
  终端里的 `run calc.ce` 可以真正交互，`ps` / `ping` / `format` 走 `/bin/sh.ce`
  在后台跑真 shell —— 命令再慢也不会冻结桌面（死循环程序运行时开始菜单照样弹出）。
- **`/dev` 虚拟设备文件系统**：`/dev` 是真 FAT32 目录（`ls /` 可见、`cd /dev` 可用），
  其下节点由 `src/devfs.c` 提供 —— `null`（写丢弃）、`zero`、`random`、
  `full`（写必失败）、`console` / `tty0`（写回显到控制台 + COM1）、
  `version` / `hostname` / `uptime` / `meminfo`。shell、CDE 应用与 CE 程序
  共用同一套 `cat / save / ls / file_exists` 调用，无需专用 API。
- **登录目录 `/home/user`**：开机自动建 `/dev`、`/home`、`/home/user` 并 `chdir`
  到用户目录；shell 提示符变 `catos:/home/user$`，桌面终端和文件管理器也从这里起步
  （终端里 `~` 展开为用户目录）。
- 中断描述符表 + 异常处理：**内核异常触发全屏蓝屏（BSOD）**，蓝底白字显示 STOP 码、异常名、CR2、寄存器与 `函数+偏移` 符号化 EIP，并镜像到 COM1；用户态异常只杀进程
- **Shell 分页器**：`help`/`ls`/`cat`/`ps` 输出超过一屏时在末行显示
  `-- More --`，按任意键翻页、`q` 中断；`ls` 目录优先排序、颜色区分、大小右对齐
- **v0.9/v0.10 图形栈**：双缓冲 + 脏矩形 flush、`gfx_bitmap/bitmap_masked/snapshot`；
  堆不足时自动退回直写模式。mode 13h 的 CRTC 表按 IBM 标准全量重写
  （此前少了 6 个值导致画面右移 160px、扫描行变 512，QEMU 下桌面"错位"）

## Shell 命令
| 类别 | 命令 |
|---|---|
| 系统 | `help [CMD]` `clear` `echo TEXT` `about` `uname` `date` `mem` `hwinfo`（别名 `hw`，CPU/内存/SATA/PCI/网卡） `disk` `cpu` `memtest` `pagesweep` `synctest`（锁/线程自检） `iptest`（fd/pipe/信号自检） `whoami` `users` `useradd N [PW]` `userdel N` `passwd N PW` `login USER [PW]` `su USER` `audit` `dmesg [-p]` `fsck [-r]` `journal` `jtest` `color N` `reboot` `hang` `bsod`（蓝屏演示） |
| 进程 | `run FILE.ce [args..]`（ring3 隔离） `spawn FILE.ce` `ps` `kill PID` |
| 文件 | `ls [PATH]`（别名 `dir`） `cd [PATH]` `pwd` `mkdir PATH` `touch FILE` `cat FILE` `cp SRC DST` `mv SRC DST` `rm [-r] PATH` `df` `edit FILE` `format` |
| VFS | `mount`（挂载 /cd） `umount` `ls /cd` `cat /cd/...` |
| 程序 | `desktop`（Win95 桌面外壳，双击 .ce 即可运行） `win_demo`（窗口控件演示） `cde_demo` `gfxtest`（帧缓冲自检） `snake` `exitcode N` |
| 网络 | `ping IP` `dns NAME` `curl URL` `udp IP PORT TEXT` `nettest` `ifconfig [IP GW [DNS]]` `netdiag` `socktest [HOST] [PORT]` |
| 存储/CPU | `disk`（列全部盘 + SATA 控制器 / `disk N` 选盘并挂载 / `disk rescan` 热插拔重扫） `mount N`（切换 FAT32 分区） `cpu`（核数与 AP 计数） |

- 裸 `cd` 回到 `/`；`rm` 不加 `-r` 不会删除非空目录；`cp` 的目标可以是目录。
- 每个 CE 程序结束后 shell 都会打印状态：正常退出 `[exit code: N]`（含 0），
  被异常杀死 `[killed: signal N]`（红色）。
- `uname` 带**内核构建时间戳**。换 ISO 后先跑一次 `uname`，确认虚拟机实际
  引导的是新镜像；旧 ISO 搭配新 `/bin` 会因 CE API 表长度不一致而崩溃。
  新内核开机时按文件内容的 FNV-1a 校验 `/bin`，会自动修正不一致的内置应用。
- 内置应用安装器会**顺便修文件名**：旧内核只写过截断的 8.3 短名（例如磁盘上是
  `STACKTES.CE`，没有长名条目），`ls` 就会显示成 `stacktes.ce`。现在开机时比对
  「磁盘上的显示名」和清单里的名字，不一致就删掉重建成带长名条目的文件；
  目录同理（`/appdevel` → `/appdevelop`，内容先搬到临时目录再搬回，不会丢文件）。
  串口会打印 `[ce] N written, M unchanged, K renamed`。
- `edit` 是 nano 风格全屏编辑器：方向键移动、`^O` 保存、`^X` 退出（有改动时弹出
  `^O 保存退出 / ^Y 不保存退出 / ^C 取消`）、`^Q` 直接放弃改动退出、`^K` 删行、`^U` 清空。
  重绘采用**屏幕差分**（先在影子缓冲里合成整屏，只写变化的单元），打字时不再整屏闪烁。
- 方向键 ↑/↓ 可以调出最近 8 条命令（shell 行模式）。
- `help` 按 System / Files / Programs / Desktop / Network 分组；`help ls` 只显示该命令。
  输出超过一屏会自动进入 `-- More --`：任意键下一页，`q` 放弃剩余输出（`ls`/`cat` 立即停止遍历）。

## 目录结构
```
catos/
├── boot/boot.s            # Multiboot 头 + 入口（含 64 KiB 内核栈）
├── boot/bootsec.s         # El Torito 引导扇区（自制 ISO 用）
├── src/
│   ├── kernel.c           # 内核 main
│   ├── mm.c               # 页框分配器（multiboot mmap）+ 内核堆 kmalloc/kfree
│   ├── paging.c           # 恒等映射 + 每进程私有 4 MiB 窗口
│   ├── gdt.c / gdt.s      # GDT + TSS（ring 3 段与内核栈切换）
│   ├── proc.c             # 进程表 / PIT 100 Hz 抢占调度 / spawn,wait,kill
│   ├── syscall.c / .s     # int 0x80 前端 + 用户态 API 跳板
│   ├── vga.c              # VGA 文本驱动
│   ├── gfx.c / gfx_font.c # 图形层（VGA mode13h + VMware SVGA 线性帧缓冲）
│   ├── cde.c              # CDE 桌面环境
│   ├── keyboard.c         # PS/2 键盘 + 行编辑（历史）
│   ├── mouse.c            # PS/2 鼠标
│   ├── ata.c / ahci.c     # legacy ATA PIO + AHCI (SATA, 多控制器/每端口一盘/COMRESET)
│   ├── block.c / part.c   # 块设备抽象（AHCI/ATA/RAM 盘）+ MBR/EBR/GPT 分区表
│   ├── hwinfo.c           # `hwinfo`：CPUID/内存/PCI/SATA/网卡汇总
│   ├── smp.c / boot/smp_tramp.s  # AP 唤醒（16→32 位 trampoline）
│   ├── fat.c              # FAT32（LFN、删除、复制、脏扇区写回）
│   ├── atapi.c / iso.c    # ATAPI CD-ROM + ISO9660 只读驱动
│   ├── vfs.c              # 挂载表与路径路由（/ 与 /cd）
│   ├── fs.c               # 路径解析 / 文件 API / 编辑器缓冲
│   ├── ce.c               # CE 可执行文件加载器 + 系统调用表（API 2.15）
│   ├── net.c              # 四款网卡驱动 + TCP/IP 协议栈 + socket API
│   ├── ksym.c             # 异常地址符号化（build/gen_ksym.py 生成表）
│   ├── shell.c            # Shell 命令解释器
│   ├── rtc.c / idt.c      # RTC / 中断与异常分发
│   └── bsod.c             # 内核蓝屏（BSOD）+ kernel_panic()
├── extapp/                # CE 应用与工具链（gcc -m32 + 打包脚本）
├── include/               # 内核头文件
├── legacy/rmode.s         # 旧实模式 VGA 调用（仅存档，不参与构建）
├── build.sh               # 一键构建（内核 + ISO）
└── catos.iso              # 构建产物（可直接启动）
```

## 编译
需要 `gcc`（支持 `-m32`）、`ld`、`objcopy`、`python`。
```bash
sh build.sh          # 内核 + ISO
sh build.sh kernel   # 只编内核
```
构建脚本会自动探测可用的 32 位工具链（`extapp/toolchain.sh`）；
`extapp/*.ce` 应用由 `extapp/build_ce.sh` 单独编译，再经 `build/gen_builtin.py`
嵌入内核并附带 FNV-1a 版本清单（版本未变时开机不重写 `/bin`）。

## 运行
### QEMU（推荐，`run-qemu.bat`）
```bash
qemu-system-i386 -m 128 -cdrom catos.iso -boot order=d \
  -drive file=disk.vhdx,format=vhdx,if=ide \
  -netdev user,id=n0 -device e1000,netdev=n0
```
网卡任意选一款即可（驱动自动探测）：`-device e1000`（推荐，QEMU/VMware/VirtualBox 默认）、
`-device rtl8139`、`-device pcnet`、`-device ne2k_pci`；不加 `-device` 时 QEMU 自带的网卡也能识别。
首次使用空硬盘时，在 Shell 里执行 `format` 建立 FAT32 卷。

SATA 盘（推荐，AHCI）：
```bash
qemu-system-i386 -m 256 -cdrom catos.iso -boot order=d \
  -device ahci,id=ahci \
  -drive file=disk.img,format=raw,if=none,id=d0 \
  -device ide-hd,drive=d0,bus=ahci.0 \
  -netdev user,id=n0 -device e1000,netdev=n0
```
`disk` 会打印 `sata ctrl 0 : 8086:2922 pi=003f` 与 `/dev/ahci0 32 MiB ctrl0/port0 "QEMU HARDDISK"`；
盘里已有 FAT32（MBR 或 GPT 均可）会直接挂载，空盘按提示 `format` 即可。

### live 模式（无盘也能用桌面）
不带任何 `-drive` 直接 `-cdrom catos.iso` 启动，内核会打印
`storage: no disk found -> live session on a 16 MiB RAM disk`，自动建立 FAT32 并安装
`/bin`。此时 `desktop`、`My Computer`、Terminal、Editor 与所有 CE 程序都可正常使用，
只是改动不会保存（重启回到初始状态）。

### VMware
新建"其他 Linux 3.x"虚拟机，挂载 `catos.iso` 即可。显示走 VMware SVGA
线性帧缓冲（8bpp），无需安装 VMware Tools。

## 快速上手

> 开机默认进入 `/home/user`；下面示例为简洁仍写成 `catos:/$`（可先 `cd /`）。

```
catos:/$ format                 # 首次使用：建立 FAT32 卷（会写入内置应用）
catos:/$ mkdir /docs
catos:/$ cd /docs
catos:/docs$ touch my-notes.txt # 长文件名自动生成 LFN + 8.3 短名
catos:/docs$ edit my-notes.txt
catos:/docs$ cat my-notes.txt
catos:/docs$ cp my-notes.txt /tmp/
catos:/docs$ mv my-notes.txt notes.txt
catos:/docs$ rm notes.txt
catos:/docs$ df
catos:/$ run /bin/snake.ce
catos:/home/user$ ls /dev          # 虚拟设备列表
catos:/home/user$ cat /dev/version # 内核信息
catos:/home/user$ cat /dev/meminfo # 内存用量
catos:/$ desktop                   # Win95 风格桌面：双击图标 / Start 菜单
                                  # 文件管理器 | 完整终端 | 编辑器 | 任务栏切换
```
**桌面终端就是完整 cmd**：`ps` `mem` `mount` `ping` `curl` `format` 等任意 shell
命令都会转发给真正的 shell，输出捕获到窗口里；`run /bin/add.ce 30 12` 打印
`[exit code: 42]`，直接敲 `add 30 12` 也能按 PATH 找到；`edit FILE` 打开 GUI 编辑器；
`reboot` 真重启；`shutdown` 回 shell；`Up`/`Down` 翻命令历史，`^A`/`^U` 清空输入行。

桌面内操作：窗口一律用**下拉菜单**（File / Go / Help）；双击 `My Computer` 浏览文件；
`Start` 菜单 ↑↓ 选择、Enter 执行、Esc 关闭；终端敲 `help` 看命令表，支持
`>` / `>>` 重定向和 `cat /dev/*`；编辑器新文件按 `Ctrl+S` 会弹 **Save As** 选目录和
文件名；点任务栏按钮最小化/恢复窗口；`Start > Shut Down...` 回 shell。

## 技术说明
- 内核加载地址 0x01000000（16 MiB，见 `pe.ld` / `boot/boot.s` 的 multiboot 头）；
  网卡 DMA 区固定在 16 MiB 以下（恒等映射，物理 = 虚拟）：
  PCnet 0x500000（24 位地址寄存器上限）、e1000 0x520000、RTL8139 0x530000，
  NE2000 用网卡内部缓冲 + 远程 DMA，不占 guest 内存
- 内存：multiboot mmap → 4 KiB 页框位图（`src/mm.c`），内核堆优先放在 64 MiB 的
  16 MiB 窗口；RAM 不够时自动下移到内核镜像/CE 窗口之后并收缩（最低 1 MiB），
  所以 32 MiB 的虚拟机也能跑（`mem` 会显示实际布局）
- 分页 + ring 3（v0.7）：内核恒等映射，每个 CE 进程有独立 4 MiB 窗口
  （镜像 / 私有堆 / 8 KiB 栈 / syscall 跳板页），系统调用走 `int 0x80`
- PIT 100 Hz 抢占调度，时间片 30 ms；`spawn/ps/kill/wait`，越界访问只杀该进程
- FAT32：卷几何由 ATA IDENTIFY 动态决定，整张 FAT 缓存在 RAM；
  目录项支持 8.3 + VFAT 长文件名（长名不跨簇，便于删除时整段回收）；
  改动按脏扇区写回，只刷变化的部分
- VFS：`/` 走 FAT32，`/cd` 走 ATAPI + ISO9660（`mount`/`umount`）
- CE 应用运行在 ring 3，`exec()` = spawn + wait（子进程独立地址空间）
- 仅 freestanding 编译，不依赖 libc；图形层使用 VGA 卡自带点阵字库裁剪出的 8x12 紧凑字形（无重采样）
- CDE 窗口控件按创建时的右/下边缘锚点自动跟随客户区缩放，列表滚动条的轨道与滑块随之重算；窗口可部分出屏，只要标题栏留有一段在屏内即可拖回
- 鼠标滚轮（IntelliMouse 4 字节包）：列表滚动由内核处理，编辑器/应用收到 `CDE_EVT_WHEEL`；每格滚动行数可调
- 设置窗口：壁纸色、鼠标速度、滚轮速度、任务栏名称折叠（完整/简短/编号）、分辨率（SVGA 下 320×200 / 640×400）；**每次改动即时自动保存到 `/home/user/.cdeconf`，下次启动自动加载**（File/Save 仍可手动确认）
- 同一应用可开多个窗口：文件管理器/终端/编辑器各有独立会话（cwd、历史、缓冲区互不干扰）
- 自制 ISO（`make_iso.py`）：ISO9660 + El Torito no-emulation

## 已知限制
- 无换页/交换文件：物理内存用尽时 `kmalloc` 直接失败；用户态堆是 bump 分配器，不回收
- TCP 无滑动窗口/拥塞控制，重传只有 300 ms 起的指数退避；连接槽 4 个
- 图形层为直接绘制（无合成缓冲），窗口可重叠，但任务栏永远置顶
- LFN 最长 255 字符，但 shell 的路径组件限制 47 字符
- 单核（UP-only）调度：AP 已启动但只跑 idle

## 启动与安装

构建后会生成两个 ISO：

| 镜像 | 引导参数 | 行为 |
|---|---|---|
| `catos.iso` | `catos_mode=auto` | **发布版**。开机扫描硬盘：未安装 → 安装向导；已安装 → 启动选择菜单 |
| `dev.iso` | `catos_mode=live` | **开发版**。直接进 shell，回归测试用这个 |

从硬盘启动时 stage1/stage2 传 `catos_mode=boot`，显示一行 "Booting CatOS from disk" 后直接进系统。
命令行里也可以手动 `install` 启动安装向导。安装向导和启动菜单都可以按 ESC 退回 live 会话，
所以任何时候都有一条可恢复的退路。

## 许可证

[Apache License 2.0](LICENSE) — Copyright 2026 Nothing-Left2024

可自由使用、修改、分发和商用，需保留版权与许可声明；贡献者同时授予专利许可。
详见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)。

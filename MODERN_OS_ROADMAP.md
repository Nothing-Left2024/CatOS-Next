# CatOS 迈向现代操作系统：详细路线规划

> 版本：2026-11-28 · 基于当前代码库实测盘点（commit `0f3057a`，CDE 0.19）
>
> **实施进度**：Phase 0 ✅（文档校准 + `make test` 冒烟底座 + 极简断言框架）；
> Phase 1 ✅（atomic CAS / spinlock / mutex / semaphore / waitqueue / kthread / lockdep，
> `synctest` 内核自检全绿）；
> Phase 2 ✅（2a：每进程 fd 表 + 4 槽文件缓冲区 + pipe + dup2 + 信号基础，`iptest` 11/11；
> 2b：CE ABI 2.16 尾部追加 fd/pipe/signal，`iptest_ce.ce` ring3 侧 7/7，旧 ABI 槽位不变）。
> shell 的 `>` 重定向与消息队列/命名管道仍待后续。
> Phase 3a ✅（用户栈 guard page：栈溢出诊断 STACK OVERFLOW 而非踩堆，`t_phase3.py` 5/5；
> fork/COW/按需分页/mmap 风险高，留待 3b）。
> Phase 4 ✅（root/user uid 模型 + login/su/whoami + 敏感命令门控 + /etc/shadow 保护 +
> audit 审计环，`t_phase4.py` 13/13）—— **里程碑 M4 达成，初期至中期完成**。
> Phase 3b ✅（fork() + PROC_MAX 32；3b-2 改为 **COW**：父子共享只读页，
> 写时复制 + 页引用计数，单次 fork 仅耗 12 页 vs 深拷贝 ~257 页，
> `t_phase3b.py` 6/6 + `t_phase3b2.py` 7/7；按需分页/mmap 仍留待后续）。
> Phase 5 ✅（5a 持久化 klog/`dmesg -p`、5b 内核 `fsck` 检测+`-r` 修复、5c 脏标志崩溃检测，
> `t_phase5.py` 15/15；5d 扇区级 undo journal 挂在卷保留区 8..31，FAT 表与目录项写
> 全部走日志，挂载时回滚未提交事务，`t_phase5d.py` 9/9）。
> Phase 6a ✅（多用户持久化：/etc/passwd、useradd/userdel/passwd/users、
> 每用户 /home/<name> 本地存储、live/installed 模式门控，`t_phase6_users.py` 20/20）。
> Phase 7 ⏸（SMP：AP 启动上线但只跑 idle 循环，调度器仍是 UP-only，
> `cpu` 命令直接显示这一限制；多核调度需要 per-CPU 状态与围绕全局的锁，
> 当前单核测试环境无法验证，故不启用，避免无法验证的改动）。
> Phase 9d ✅（常驻驱动：`drvload -d` 后台进程 + `sleep_ticks`；中断转发：
> `drv_irq_claim/poll/release`，`irq_dispatch` 在 EOI 后计数、驱动 poll 取走，
> 中断上下文不碰用户态；`irqtest`/`irqstat`；`t_phase9d.py` 7/7）。
> Phase 9b/9c ✅（驱动模型完整化：CE ABI 2.20 的 `drv_list`/`drv_info`/
> `drv_unregister`/`drv_out`/`drv_in`，`/etc/drivers.conf` + `drvinstall`/
> `drvuninstall`/`drvconf` 开关机自启；2.21 的 `drv_attach`/`drv_push`/`drv_pull`
> 让驱动发布 `/dev/<name>` 数据通道，`t_phase9b.py` 11/11 + `t_phase9c.py` 6/6）。
> Phase 18 ✅（安装分流：`catos_mode=auto|setup|boot|live`，未装进安装向导、
> 装了进启动选择；双 ISO — `catos.iso` 发布版 / `dev.iso` 直进 shell 保测试；
> `t_phase18.py` 9/9，全量回归 21/21）。
> Phase 10 ✅（用户态线程：线程共享页目录、独立 16KB 栈，`thread_create/join`，
> `t_phase10.py` 9/9；修了"线程初始 esp 贴着栈顶、syscall 取 8 参数越界"的真 bug）。
> Phase 15 ✅（TCP 重传：记录未确认段、300ms 起指数退避、5 次退役；
> `rtxtest` 自检不依赖真实 peer，`t_phase15.py` 7/7）。
> Phase 12 ✅（文件权限 ACL-lite：`/etc/perms` 记 path|mode|uid，未列出默认开放、
> root 绕过；`chmod`/`chown`/`perms`，`t_phase12.py` 9/9）。
> Phase 9 ✅（驱动模型：builtin 驱动表 + 用户可安装驱动，`drv_register` 绑定进程、
> 授予 ≤8 个 IO 端口、退出撤销；`drivers`/`drvload`/`drvunload`，`t_phase9.py` 19/19；
> 另补硬盘启动来源提示）。CE ABI 现在有编译期槽位校验，防止两份头文件漂移。
> 2026-11-29 修复与体验：桌面托管程序关窗后桌面被误判 QUIT 而退出（已修，
> `cdeclose.ce` 回归）；新增启动页进度条、启动时扫描已安装系统并按版本比较、
> `version` 命令。下方评分卡保留最初盘点值作基线，已落地项加 ✅。
>
> 本文对照一份"现代操作系统应具备的能力"清单，逐项核查 CatOS 的**真实实现程度**，
> 给出差距、分期路线、验收标准与风险。所有结论都落到具体文件或函数；
> **以代码为准**，README/ROADMAP 中与代码不符的宣传在 §2.3 单独勘误。
>
> 这是一份**教学型业余 OS** 的路线，不是产品路线图。工作量按"单人、每晚 2–3 小时"
> 估算，用 S/M/L/XL 表示相对量级（S≈1–2 周，M≈3–6 周，L≈2–4 月，XL≈半年以上）。

---

## 1. 一句话定位

CatOS 现在是一个**功能面接近 DOS、架构上处于 v0.7 隔离原型的教学 OS**：
有页框分配、内核堆、ring3 隔离、抢占调度、FAT32、VFS、图形桌面、TCP/IP，
但缺线程、通用 IPC、同步原语、换页、多用户权限、日志与崩溃一致性、SMP 调度。

**决定下一步的不是"再加什么命令"，而是三条主线**：
① 并发模型（线程 + 同步 + IPC）→ ② 抽象统一（fd + 权限 + 多用户）→ ③ 可靠性（日志 + 一致性 + 测试）。
GUI 与网络功能已经领先于底层地基，继续堆功能只会放大架构债。

---

## 2. 现状评分卡

### 2.1 对照五大标准逐项评估

图例：● 完整 · ◐ 部分 · ○ 缺失

| 标准 | 能力项 | 状态 | 代码证据 |
|---|---|---|---|
| **1 核心资源管理** | 进程创建/退出 | ◐ | `proc_spawn/wait/kill`，8 槽固定（`include/proc.h:19`） |
| | 调度/切换 | ◐ | PIT 100 Hz 轮询，`PROC_SLICE=3`（30ms）`include/proc.h:21`，抢占式 |
| | 线程 | ◐ ✅ | Phase 1：内核线程 `kthread_create` 与进程统一调度（ring0）；仍无用户线程/`clone`/TLS |
| | 进程间通信 | ◐ ✅ | Phase 2a：双向 pipe + 信号基础（SIGKILL/TERM/INT）；消息队列/命名管道待 2b |
| | 同步/互斥 | ◐ ✅ | Phase 1：`atomic_cas`/`spinlock`/`mutex`/`semaphore`/`waitqueue`（`src/sync.c`） |
| | 死锁处理 | ◐ ✅ | Phase 1：lockdep 式等待图，能报 AB-BA；无自动恢复 |
| | 物理/虚拟内存 | ◐ | `mm.c` 页框位图 + 堆；`paging.c` 恒等映射 + 每进程 4 MiB 私有窗口 |
| | 换页/按需分页/COW | ◐ ✅ | Phase 3a guard page + 3b-2 fork **COW**（写时复制+引用计数）；按需分页/mmap 未做 |
| | 文件/目录抽象 | ◐ | FAT32 LFN/读写/删除/重命名，脏扇区写回 |
| | 文件描述符 / 多开文件 | ◐ ✅ | Phase 2a：每进程 8 fd 表 + 4 槽文件缓冲池（原 `g_ent` 单缓冲已拆）；CE ABI 重定向待 2b |
| | 文件权限 | ○ | 无 uid/gid/权限位，只有 FAT 只读属性未用 |
| | 空间管理 | ◐ | `df` 准确；无碎片整理、无配额 |
| | 一致性/崩溃恢复 | ● ✅ | Phase 5b/5c/5d：`fsck` + 脏标志 + 扇区级 undo journal（回滚未提交元数据） |
| | 设备驱动 | ◐ | AHCI/ATA/ATAPI/4 款网卡/键鼠，自动探测 |
| | 中断处理 | ◐ | IDT + PIC 重映射；仅 PIT/键盘/鼠标 IRQ 真正启用 |
| | I/O 调度/块缓存 | ○ | 网卡全轮询（`net_poll`），无电梯调度、无统一块缓存 |
| | 网络协议栈 | ◐ | ARP/IPv4/ICMP/UDP/DNS/DHCP/TCP(最小)，无 IPv6 |
| | TCP 完整性 | ○ | 全局单例 `tcp_state`，停止-等待、无滑动窗口/拥塞控制 |
| **2 抽象与接口** | 系统调用 API | ◐ | 60+ API，`int 0x80` 跳转表，用户指针校验有限 |
| | 命令行 | ● | 完整 shell：历史/分页/重定向/PATH/多类命令 |
| | 图形界面 | ◐ | CDE 0.19 Win95 风格：窗口/任务栏/菜单/多进程 guest |
| | 多任务 | ◐ | 8 进程抢占；无线程、无优先级 |
| | 多用户 | ● ✅ | Phase 4+6a：持久化 /etc/passwd、useradd/userdel/passwd/users、每用户 /home/<name> 本地存储 |
| | 多处理器 | ○ | AP 已唤醒并计核（`src/smp.c`），但**不参与调度** |
| **3 安全与保护** | 身份认证 | ● ✅ | Phase 4+6a：/etc/passwd 持久化账号，useradd/userdel/passwd，FNV-1a 教学哈希 |
| | 授权与权限控制 | ◐ ✅ | Phase 4：uid/gid + format/install/mount N/kill 门控；文件 rwx 位未做 |
| | 进程隔离 | ◐ | ring3 + 独立页目录，用户态野指针只杀自己（已验证） |
| | 内存保护 | ◐ | 页级 supervisor/user位；无 COW、无栈保护 |
| | 文件权限 | ◐ ✅ | Phase 4：/etc/shadow 对非 root 拒绝；完整 rwx 位未做 |
| | 审计/最小权限 | ◐ ✅ | Phase 4：32 条审计环 + `audit` 命令；syscall 仍对 ring3 全开 |
| **4 可靠性** | CPU 异常处理 | ● | 0–31 向量全分发，BSOD 符号化 + COM1 镜像 |
| | 用户态异常隔离 | ● ✅ | 用户态 fault 只杀进程，shell 存活（`crashtest`）；Phase 3a 加栈溢出 STACK OVERFLOW 诊断 |
| | 内核异常恢复 | ○ | 内核 fault 即蓝屏停机，无恢复 |
| | 日志系统 | ◐ | 串口/VGA 即时输出，无持久化 syslog |
| | 崩溃一致性 | ● ✅ | Phase 5c 脏标志告警 + 5d journal 回滚（FAT 表/目录项写前记日志，挂载时重放） |
| | 单程序崩溃隔离 | ● | 已实现且验证 |
| **5 性能与可维护性** | 调度合理性 | ○ | 固定 RR，无优先级/IO 亲和/负载均衡 |
| | 可移植性 | ○ | x86-only、freestanding、自带工具链（教学价值高） |
| | 可扩展性 | ◐ | VFS 薄路由 + API 表末尾追加，扩展成本低 |
| | 配置系统 | ◐ | 桌面 `.cdeconf`；内核无统一配置 |
| | 诊断命令 | ● | `hwinfo`/`netdiag`/`mem`/`ps`/`cpu`/BSOD/符号回溯 |
| | 测试体系 | ◐ ✅ | Phase 0：`make test` + `build/run_tests.py`（5 场景）+ `build/testlib.py`（PASS/FAIL + JSON）；CI 仍未接 |

**统计**（42 个能力项）：完整 5 项、部分 17 项、缺失 20 项。
**短板集中在**：并发模型、权限安全、持久化一致性、测试工程化。

### 2.2 各子系统的真实水位

**进程与内存**（`src/proc.c` `paging.c` `mm.c`）
- 8 个进程槽，PIT 100 Hz、3 tick（30 ms）时间片、round-robin 抢占（`proc.c:201`）。
- 每个 CE 进程独立页目录，共享内核映射，用户态在 `0x02000000` 有 4 MiB 私有窗口；
  `int 0x80` 进内核，野指针只杀自己（`crashtest` 已验证 vec=14 被隔离）。
- **没有线程、没有通用 IPC、没有信号量/互斥、没有按需分页/COW**。
- SMP：AP 通过 INIT/SIPI 唤醒、有独立内核栈和 `atomic_inc` 计数，但**AP 只跑 idle，不参与调度**（`src/smp.c`）。

**文件与存储**（`src/fat.c` `fs.c` `vfs.c` `block.c`）
- FAT32 完整：LFN、多级目录、读写、递归删除、重命名（`fs_rename`）、脏扇区写回。
- VFS 是**薄路由层**（`include/vfs.h` 注释直言 "thin routing layer rather than a full vnode abstraction"）：
  按前缀把 `/cd` 路由到 ISO9660，其余落到 FAT32；没有统一 `vnode`/`fd`。
- **单打开缓冲** `g_ent`（`src/fs.c:22`）：同时只能处理一个打开文件，编辑器与 shell 各自复制内容。
- **无权限、无 journal、无 fsck、无配额**。

**设备、网络、安全、可靠性**（`src/net.c` `idt.c` `shell.c`）
- 网卡驱动 4 款（e1000/rtl8139/pcnet/ne2000）自动探测，但**全部轮询**（`net_poll`），未接 IRQ。
- TCP 是**HTTP 客户端式最小实现**：全局 `tcp_state`（idle/SYN_SENT/ESTAB/done）、
  停止-等待重传、4 KiB 接收缓冲；`sock_*` API 只是包装，**没有真正 4 连接并发**。
- 无用户认证、无 uid/gid、无权限位、无审计。
- 异常处理是亮点：0–31 全分发，用户态 fault 杀进程，内核态 BSOD + 符号化 EIP + COM1 镜像。
- 153 个测试脚本散落 `build/`，`Makefile` 只有 `run`，**无 `make test`**。

### 2.3 文档与代码的偏差（务必先修）

盘点中发现现有文档有多处**与代码不符**，会误导后续开发，列为 Phase 0 前置项：

| 文档说法 | 代码事实 |
|---|---|
| README："TCP 多连接 + socket API，4 条并发连接" | `src/net.c` 只有全局 `tcp_state` 单例；`sock_*` 是包装，非多连接 |
| ROADMAP：`src/netstack.c` 独立文件 | 该文件不存在，协议栈已并入 `src/net.c` |
| ROADMAP 标题写 "v0.5" | 实际已到 v0.19（CDE 0.19） |
| README："PIT 100Hz 时间片 30ms" | 代码 `PROC_SLICE=3` tick，PIT 100 Hz ⇒ 30 ms ✓（此项一致） |
| ROADMAP "窗口无 resize/滚动条" | 早已实现（0.9/0.16），文档过时 |

---

## 3. 分期路线

按依赖关系与 ROI 排序。每阶段给出目标、交付物、验收、依赖、工作量、风险。

### Phase 0：文档校准 + 测试底座（前置，S）

**目标**：让"文档=代码"，并建立可重复的回归入口；否则后续重构无法判断好坏。

- 修正 §2.3 列出的文档偏差；把本文件设为路线唯一入口，ROADMAP 降级为历史摘要。
- 建立 `make test`：编排现有 153 个脚本中的核心子集（启动、shell、FAT、网络、GUI），
  统一"启动 QEMU → 串口断言 → 截图 → 退出码"。
- 引入极简断言框架（Python 侧）：每个测试输出 `PASS/FAIL` 与机器可读结果。

**验收**：`make test` 一条命令跑完 5 个冒烟场景，全绿；文档偏差全部消除。
**风险**：低。**依赖**：无，必须最先做。

### Phase 1：同步原语 + 内核线程（M）

**目标**：补上并发的地基。没有锁和线程，多用户、SMP、网络并发都无从谈起。

- 原子操作扩展到 CAS；`spinlock`/`mutex`/`semaphore`/`waitqueue`。
- 内核线程：`kthread_create`，与进程调度器统一。
- 用锁保护已经共享的全局状态（`g_ent`、FAT 缓存、net 缓冲、CDE 窗口表）——
  这一步顺带消除业余 OS 常见的竞态。
- 死锁预防约定：锁层级 + `lockdep` 式简单检测（可选）。

**验收**：两个内核线程用 mutex 争用共享计数器 10 万次，结果精确；
`lockdep` 能报出一个故意构造的 AB-BA 死锁。
**依赖**：Phase 0 的测试底座。**风险**：中（引入锁要防止关中断下睡眠）。

### Phase 2：通用 IPC + fd 模型（L）

**目标**：把"进程"从孤岛变成可组合的单元；统一"一切皆 fd"。

- 通用 pipe（双向/命名）、消息队列、信号（至少 SIGKILL/SIGTERM/SIGINT）。
- fd 表：每进程一个 fd 数组，文件/设备/pipe/socket 统一 `read/write/close`。
  替换 `g_ent` 单缓冲——这是当前架构最大的"假抽象"。
- 重定向（`>`/`>>`）改用 fd dup2，而不是现在的字符串替换。

**验收**：`producer | consumer` 管道级联；两个进程各开不同文件互不干扰；
shell 的 `>` 用 dup2 实现并通过回归。
**依赖**：Phase 1。**风险**：中高（触及所有文件 API 与 CE ABI，需兼容层）。

### Phase 3：虚拟内存进阶（L）

**目标**：从"全量预分配"走向真正的虚拟内存。

- 按需分页：页目录项标 Present=0，缺页异常从镜像/文件调页。
- COW：`fork()` 共享页表，写时复制（有了它才有真正的 Unix 进程模型）。
- 共享内存 / `mmap` 基础：进程间共享页。
- 用户栈保护页（ Guard Page），检测栈溢出。

**验收**：`fork()` 后父子各改变量互不影响（COW 生效）；
`mmap` 两块共享内存通信；栈溢出触发可诊断 fault 而非踩坏堆。
**依赖**：Phase 1（锁保护页表）。**风险**：高（x86 页错误码处理、TLB shootdown）。

### Phase 4：多用户与权限（M）

**目标**：从"单用户玩具"到具备安全边界的系统。

- uid/gid、文件权限位（rwx，复用 FAT 属性或扩展侧车文件）。
- 登录认证（初始 `root`/`user`，密码明文哈希存 `/etc/passwd` 简化版）。
- syscall 权限检查：致命操作（format/mount/kill 他人进程）需特权。
- 审计日志（写 `/var/log/audit`，ring buffer）。

**验收**：普通用户不能 `format`、不能读 `/etc/shadow` 模拟文件；
`su`/`login` 切换身份后权限生效；审计日志能追到敏感操作。
**依赖**：Phase 2（fd）、Phase 3（进程隔离）。**风险**：中。

### Phase 5：可靠性与崩溃一致性（M）

**目标**：从"能跑"到"断电不丢数据、出错能恢复"。

- FAT journaling：元数据操作写 undo/redo 日志，挂载时重放。
- `fsck` 离线一致性检查器（已有 `fat_verify.py` 可升级为内核/用户态工具）。
- 内核日志系统：持久化 `dmesg` ring buffer，落盘 `/var/log/klog`。
- 内核 panic 后自动重启 + 转储现场（代替无限 hlt）。

**验收**：模拟在 FAT 写中途断电，重启后 `fsck` 自动修复且文件系统可用；
`dmesg` 能读到上次启动的异常记录。
**依赖**：Phase 2（fd 写日志）。**风险**：中高（journal 的正确性）。

### Phase 6：网络完整化（L）

**目标**：把"HTTP 客户端原型"升级为真正的网络子系统。

- TCP 状态机完整化：滑动窗口、拥塞控制（Reno）、快速重传、TIME_WAIT、
  多连接表（替换全局 `tcp_state`）。
- 中断驱动收包：接网卡 IRQ，环形缓冲替代 `net_poll` 忙等。
- listen/accept：服务端能力；HTTP/1.1 keep-alive、chunked。
- IPv6（可选，放最后）。

**验收**：同时 4 条 TCP 连接互不干扰；对真实服务器完成一次 chunked 下载；
中断模式下 `ping` 延迟稳定（不再随忙等波动）。
**依赖**：Phase 1（锁保护连接表）、Phase 2（socket fd）。**风险**：高。

### Phase 7：SMP 调度（L）

**目标**：让已经点亮的 AP 真正干活。

- 每 CPU 运行队列 + IPI 调度；全局任务队列的锁保护。
- 每 CPU 本地 APIC 定时器替代全局 PIT。
- TLB shootdown（配合 Phase 3）。
- 负载均衡（简单的工作窃取）。

**验收**：`cpu` 显示 2+ 核都有非零调度计数；两个 CPU 各跑一个 spin 程序，
`ps` 可见并行推进；`smptest` 并发计数无丢失。
**依赖**：Phase 1（锁）、Phase 3（TLB）。**风险**：高。

### Phase 8：性能与工程化（贯穿，M）

**目标**：从"能验证"到"高效验证、可持续维护"。

- 统一 `make test`/`make check`，接入所有 Phase 的验收脚本。
- 性能基准：`bench` 命令（调度延迟、FAT 吞吐、网络 RTT）。
- 配置系统：内核启动参数 + `/etc/catos.conf`，替代散落的 `#define`。
- 可移植性准备：把 x86 相关代码隔离到 `arch/i386/`，为将来 RISC-V 留接口（教学加成）。

**验收**：一条命令跑全套回归；`bench` 输出可对比的数字；改配置无需重编内核。
**依赖**：Phase 0 起贯穿。**风险**：低。

---

## 4. 推荐执行顺序与里程碑

```
Phase 0 ──> Phase 1 ──> Phase 2 ──┬──> Phase 3 ──> Phase 7
   │          │          │         └──> Phase 4 ──> Phase 5
   │          │          └─────────────> Phase 6
   └──────────┴────────────────────────> Phase 8 (贯穿)
```

**关键路径**：Phase 0 → 1 → 2 → 3 → 7（并发与内存是地基）。
**可并行插入**：Phase 4/5/6 在 Phase 2 之后即可启动，按兴趣插花做，避免长期只啃硬骨头。

| 里程碑 | 完成时系统的样子 | 对应现代 OS 能力 |
|---|---|---|
| M0 | 文档可信、`make test` 全绿 | 可维护性 |
| M1 | 有线程与锁，共享状态无竞态 | 进程/线程管理、同步互斥 |
| M2 | 一切皆 fd、有 pipe/信号、多开文件 | 抽象与接口、IPC |
| M3 | fork/COW/按需分页/mmap | 虚拟内存、地址保护 |
| M4 | 登录/权限/审计 | 安全与保护 |
| M5 | journal/fsck/dmesg/panic 恢复 | 可靠性、崩溃一致性 |
| M6 | 真多连接 TCP + 中断收包 | 网络与通信 |
| M7 | 多核真正并行调度 | 多处理器 |
| M8 | 全套自动化回归 + 基准 | 性能与可维护性 |

---

## 5. 关键设计决策（硬骨头怎么啃）

1. **锁与关中断**：单核上，短期临界区用 `cli/sti`；SMP 后必须换 spinlock。
   约定"持有 spinlock 期间禁止睡眠"，mutex 用于可睡眠上下文，避免死锁。
2. **fd 与 CE ABI 兼容**：现有 60+ API 直接操作路径；引入 fd 后保留旧 API 作为
   `open+read+close` 的语法糖，分两个 ABI 版本过渡，避免一次性重编所有 `.ce`。
3. **fork 的成本**：8 进程槽太少；`fork` 前先把 `PROC_MAX` 提到 32，并让内核栈按需分配。
4. **journal 的可行性**：FAT32 没有日志区；在最尾预留区（已有 24 MiB `KERNEL_RESERVE_SECS`
   附近的思路）划一块固定日志分区，只 journal 元数据（FAT 表 + 目录项），数据区直接写。
5. **TCP 多连接**：不要修补全局 `tcp_state`；新建 `tcp_pcb[N]`（N=8），每 fd 指向一个 pcb，
   四元组匹配收包，旧的单连接实现保留为 `curl` 的快速路径。
6. **测试先于重构**：每个 Phase 落地前，先写会失败的测试（如 COW 测试），再实现功能让它变绿。

---

## 6. 优先级矩阵（ROI）

| 优先级 | 阶段 | 收益 | 成本 | 理由 |
|---|---|---|---|---|
| P0 | Phase 0 文档+测试 | 高 | S | 没有基线，任何改动都无法验证 |
| P0 | Phase 1 同步+线程 | 高 | M | 一切并发的地基，且不依赖其他模块 |
| P1 | Phase 2 fd+IPC | 高 | L | 修掉最大的假抽象（g_ent），解锁安全/网络 |
| P1 | Phase 5 可靠性 | 高 | M | 教学价值高，日志/journal 独立性强 |
| P2 | Phase 3 虚拟内存 | 高 | L | fork/COW 是"像 Unix"的关键，但风险高 |
| P2 | Phase 6 网络 | 中 | L | 功能已可用，完善度提升边际递减 |
| P3 | Phase 4 多用户 | 中 | M | 教学完整，但业余单用户体验收益有限 |
| P3 | Phase 7 SMP | 中 | L | 硬件门槛高、调试难，放在最后 |

**如果只有一个周末**：做 Phase 0（文档 + `make test`），它让后续每一行代码都有据可依。

---

## 7. 工程原则（延续 ROADMAP，补充）

1. **先地基后装修**：没有锁就不做多用户；没有 fd 就不做 journal。
2. **每个子系统都要有离线可验证的产物**：FAT 有 `fat_verify.py`，网络有串口日志，
   GUI 有 screendump，调度要有 `bench` 数字。没有验证手段的功能等于没写。
3. **保持 freestanding**：不引 libc/newlib，这是项目最大的教学价值。
4. **文档即代码**：改代码必须同步改本文的状态表；以代码为准，宣传性描述要能落地。
5. **兼容过渡**：ABI 变更用版本号 + 旧接口保留，避免"改内核就要重编全部 .ce"。
6. **小步快跑**：每个 Phase 拆成可独立验收的 PR，每个 PR 前有失败测试、后有绿测。

---

## 8. 风险登记

| 风险 | 影响 | 缓解 |
|---|---|---|
| 锁引入竞态/死锁 | 内核不稳定 | Phase 1 先做 lockdep 式检测；锁层级文档化 |
| fd 改造破坏现有 CE 程序 | 大面积回归 | ABI 版本化 + 旧 API 语法糖；Phase 0 测试兜底 |
| 按需分页/COW 的页错误码处理出错 | 三重故障、难调试 | 先写 `crashtest` 类隔离测试；串口全程探针 |
| journal 正确性 | 数据损坏 | 只在元数据做 journal；用断电模拟反复验证 |
| SMP 调试难度 | 进度停滞 | 放最后；先单核验证所有逻辑，再开 AP |
| 文档再次漂移 | 误导开发 | 每次提交检查清单：代码改了没？文档改了没？测试改了没？ |

---

## 10. 面向 "WinXP 级" 的下一阶段路线（2026-11-29 追加）

前面 §3 的 Phase 0–9 解决的是"地基有没有"：同步原语、IPC、COW、日志、多用户、驱动表。
这一节回答另一个问题：**如果目标是把 CatOS 做到"WinXP 那种程度"，还差什么。**

### 10.1 先定义标尺：WinXP 到底强在哪

WinXP 不是"功能多"，它的门槛是五件事：

1. **抢占式多任务 + 线程**：一个进程能并发做多件事，内核能强制切走
2. **完整虚拟内存**：按需分页 + 页面文件，程序申请的地址空间可以超过物理内存
3. **安全模型**：每个对象有 ACL，访问检查在内核里做，不是命令里写 if
4. **驱动/设备框架**：驱动可分层的、可热插拔的、有电源管理的
5. **系统服务**：后台守护进程有生命周期管理，不是靠 shell 手动前台跑

CatOS 现在具备 1 的一半（有进程、无用户态线程）、2 的一半（有 COW、无换页）、
3 的一小部分（uid + 两个文件硬编码保护）、4 的雏形（驱动表但无 PnP）、5 的零。

### 10.2 能力对照表

| 能力 | WinXP | CatOS 现状 | 差距 |
|---|---|---|---|
| 多核 | 支持（Pro 版 2 路） | **UP-only**，AP 空转（`cpu` 命令自曝） | 大 |
| 用户态线程 | CreateThread，同进程共享地址空间 | **无**，只有进程级 fork | 大 |
| 线程同步 | 临界区/事件/信号量 | 内核有 mutex/sem，**未暴露给 ring3** | 中 |
| 按需分页 | 页错误按需映射 | COW 是按需的一种，**匿名页仍一次性分配** | 中 |
| 页面文件 | `pagefile.sys`，工作集回收 | **无**，内存耗尽即失败 | 大 |
| 文件系统 | NTFS：日志 + ACL + 配额 + 压缩 + 加密 | FAT32 + 元数据 undo journal | 大 |
| 文件权限 | 每对象安全描述符 + 访问检查 | uid 门控 + `/etc/passwd` 硬编码保护 | 大 |
| 账户 | SAM + 域 + 令牌 | `/etc/passwd` + FNV 教学哈希 | 中 |
| ACPI/电源 | 关机/睡眠/电池/热管理 | 端口技巧关机，**无 ACPI 表解析** | 中 |
| 即插即用 | WDM + PnP 管理器 | 驱动表静态登记，**无设备匹配** | 大 |
| 服务 | SCM + svchost + 依赖 | **无**，后台程序靠 `job` 前台托管 | 大 |
| 网络栈 | 完整 TCP（重传/窗口/拥塞）+ Winsock | 4 连接槽，`net_tick()` 是空函数（**无重传**） | 大 |
| 图形 | GDI+ / DirectX / 主题 / ClearType | 自制 CDE，320x200 画布，**无合成无抗锯齿** | 中 |
| 音频 | DirectSound / WDM 音频 | **无** | 中 |
| 打印 | 打印后台 + 驱动 | **无** | 低（可不做） |
| 安装/更新 | MSI + Windows Update | `install` 面板把系统写到盘 | 中 |
| 地址空间 | 32 位 4GB（PAE 可选） | 32 位，**用户窗口 4MB / 物理 512MB 上限** | 中 |
| 用户态堆 | 完整 malloc/free | **bump allocator，无 free** | 中 |

### 10.3 Phase 10–16：按 ROI 排序的下一程

量级沿用 §0 的约定（S≈1–2 周，M≈3–6 周，L≈2–4 月，XL≈半年+），
按"单人、每晚 2–3 小时"估。

#### Phase 10：用户态线程（M，ROI 最高）
**为什么先做**：没有线程，"现代 OS"就无从谈起；它同时是服务框架（Phase 14）
和图形（Phase 16）的前置。内核已经有 kthread 和 mutex/sem，缺的是把它暴露出去。

- 交付：`thread_create/thread_join/thread_exit` syscall；每进程线程表共享一个地址空间；
  `mutex_lock/unlock`、`sem_wait/post` 暴露到 CE（API 2.19）
- 验收：一个 CE 程序 4 线程并发累加，结果等于单线程；线程退出不留栈页；
  `threads` 命令列出每进程线程数
- 风险：与现有 `PROC_MAX 32` 的槽位模型冲突，需要"进程 = 地址空间 + N 个执行流"的改造

#### Phase 11：按需分页 + 页面文件（L）
- 交付：#PF 驱动的匿名页分配（`mmap` 匿名区）；`/swap.img` 换出/换入；
  简单 LRU 工作集回收；`mem` 增加 swap 统计
- 验收：申请 2× 物理内存的地址空间仍可运行；换出后读回数据一致；`mem` 显示 swap in/out
- 风险：与 COW 的 #PF 路径合并时要小心（两种 fault 用同一个入口）

#### Phase 12：文件权限（ACL-lite）（M）
**不做 NTFS**——FAT32 改 ACL 需要新文件系统，工程量是 XL。折中：每个文件一个
侧车 `.acl` 记录 owner/mode，路径解析时检查。

- 交付：`chmod/chown`、每文件 owner+rwx、目录遍历检查、`ls -l` 显示权限
- 验收：user 无法读 root 的 0600 文件；CE 的 `fs_open` 走同一套检查
- 风险：侧车文件与主文件的一致性（可复用 journal 事务）

#### Phase 13：ACPI + 电源管理（M）
- 交付：RSDP/RSDT/FADT 解析，`acpi` 命令打印表；用 ACPI 的 S5 真正关机；
  读电池状态（笔记本）；`reboot` 走 ACPI reset
- 验收：QEMU 里 `poweroff` 让进程退出（而不是靠 0x64 端口）；`acpi` 显示 FACP/DSDT 地址
- 风险：ACPI 表解析容易踩物理地址映射的坑

#### Phase 14：PnP + 服务框架（L）
- 交付：PCI 设备枚举 → 驱动匹配表（vendor:device）；USB 热插拔事件；
  服务管理器（`/etc/services`，开机自启、依赖、重启策略）
- 验收：插入 U 盘自动挂载；`services` 列出运行中的守护进程并能 `svc stop`
- 风险：热插拔需要 USB 中断/轮询改造，现有 usb.c 是轮询的

#### Phase 15：网络完整化（L）
**现有网络是能通但不能用**：`net_tick()` 空实现意味着**没有重传**，丢一个包就卡死。

- 交付：TCP 重传定时器 + RTT 估计 + 滑动窗口；连接槽 4→16；DNS 缓存；
  DHCP 续租；`sock_listen/accept`（服务端）
- 验收：`ping` 丢包率统计；故意丢包（QEMU netem）下 HTTP 仍能完成；并发 8 连接
- 风险：定时器与调度器交互（需要 Phase 10 的线程或至少内核定时器队列）

#### Phase 16：图形现代化（L）
- 交付：双缓冲合成（现在 CDE 直接画到 framebuffer，拖动会撕裂）；
  8x16 点阵字体升级为抗锯齿位图；主题（颜色/边框可换）；DPI 缩放
- 验收：拖动窗口无撕裂；`theme` 命令切换；320x200 与 640x400 下布局都不破
- 风险：framebuffer 内存翻倍（320x200x4 已经 256KB，双缓冲要 512KB）

#### Phase 17（可选，XL）：PAE / 64 位
只有当"想跑真实硬件大内存"时才值得。教学内容 512MB 够用，ROI 最低。

### 10.4 如果只做三件事

按"投入产出"和"是否卡住其他功能"排：

1. **Phase 10 用户态线程** —— 它解锁服务、图形、网络的并发，是最大瓶颈
2. **Phase 15 TCP 重传** —— 现在 `net_tick()` 是空的，网络只能演示不能实用
3. **Phase 12 文件权限** —— 有了多用户却没有文件 ACL，安全模型是残缺的

SMP（Phase 7/现 Phase 14 的一部分）仍然建议**先不碰**，除非能拿到多核验证环境；
理由和 §3 Phase 7 一样：单核测不出的竞态等于埋雷。

### 10.5 明确不做的事（避免范围爆炸）

- **NTFS 完整实现**：日志 + B+ 树 + ACL + 压缩 + 加密，是数年工程量
- **WDM 级驱动框架**：IRP 分层、电源状态机，收益对业余项目不成比例
- **DirectX/GDI+ 兼容层**：不如把 CDE 打磨到"自己的 Win95"
- **打印子系统**、**蓝牙**、**域认证**：与教学目标无关

---

## 9. 结论

CatOS 已经越过"能不能用"的门槛（能启动、能上网、有桌面、能装到硬盘），
下一个真正的门槛是"**像不像一个现代 OS**"——答案不在新功能，而在**并发、抽象、安全、可靠**四块地基。

按本路线走完 Phase 0–2，CatOS 就从"带 GUI 的裸机程序"变成"有并发模型的 OS"；
走完 Phase 3–5，具备 Unix 的核心气质；Phase 6–7 是锦上添花的性能与规模。

**现在就做 Phase 0**：校准文档偏差 + 建立 `make test`。这是所有后续工作的前提。

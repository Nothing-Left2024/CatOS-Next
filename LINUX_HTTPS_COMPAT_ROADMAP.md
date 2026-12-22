# CatOS：Linux 兼容层 + HTTPS/TLS 兼容层——分阶段实施路线

> 版本：2026-12-22 · 基线：当前工作树（commit `31ed15d`，CE ABI 200/200 槽）
>
> 本文是对 `MODERN_OS_ROADMAP.md` 的**专项补充**：那份路线回答"怎么像现代 OS"，
> 这份只回答一件事——**怎么让 CatOS 跑 Linux 程序、怎么让 `curl https://` 真正通**。
>
> 所有现状结论均来自代码勘察，标注了文件与行号；**以代码为准**。
> 工作量沿用既有约定：S≈1–2 周，M≈3–6 周，L≈2–4 月，XL≈半年以上（单人、每晚 2–3 小时）。

---

## 0. 结论先行

**两条兼容层都是"从零起步"，但地基可以共用。**

三条硬约束决定了路线怎么排：

1. **ABI 槽位已经 200/200 用满**（`include/ce.h:434`、`extapp/ce_abi.h:417`，末位 `cde_start_search` 在 `include/ce.h:424`，`src/ce.c:1060` 有编译期断言）。
   → 不能再靠"加 API"堆功能。**第一件事必须是引入一个通用系统调用网关槽**，用 `nr` + 参数块把 Linux/POSIX 调用塞进同一个槽，否则每加一个调用都要改 ABI、重编全部 `.ce`。
2. **完全没有 ELF 加载器，也没有标准 libc**。`.ce` 是自定义 CE01 格式（`include/ce.h:28-45`，20 字节头 + 平坦镜像），客内 `gcc.ce` 只是 int 子集编译器。
   → "Linux 兼容"要分两级：**源码级 POSIX 兼容**（先做，成本低）和 **二进制级 ELF/i386 ABI 兼容**（后做，成本高）。跳过前者直接啃后者会很难验证。
3. **TLS/加密 ecosystem 完全为零**。`src/net.c:2348` 明确 `https → return -1 /* 没有 TLS */`；`/dev/random` 是**可打印字符的 LCG**（`src/devfs.c:355-362`），不能用作密钥材料；TCP 接收缓冲只有 4096 字节（`src/net.c:191`），而证书链通常 3–8 KB。
   → HTTPS 的第一阶段不是"写 TLS 握手"，而是**先补密码学原语 + 安全 RNG + 放大 TCP 缓冲**。

**推荐总路线（按依赖排序）**：

```
S0 通用 ABI 网关 + 用户态 libc + 时间/时钟  ──┬──> L0 源码级 POSIX 兼容
                                              └──> T0 密码学原语与证书基建
                                                        │
                              L0 ──> L1 Linux i386 syscall ABI ──> L2 ELF32 静态加载器
                                                        │
                              T0 ──> T1 TLS1.3 记录层 ──> T2 TLS1.3 客户端握手
                                                        │
                              L2 + T2 ──> T3 接入 curl（含 TCP 缓冲扩容）
                                                        │
                              T3 ──> T4 HTTP/1.1 现代化 + HTTPS CE API ──> T5 加固自测
                              L2 ──> L3 系统调用 breadth ──> L4 binfmt 集成
                                                        │
                                                   L5 动态链接（可选，stretch）
```

**一句话取舍**：先做**源码级 POSIX + TLS 1.3 静态客户端**，再谈 ELF 二进制兼容和 TLS 1.2 回退。
理由：前者解决"我自己写的 C 程序能不能跑、能不能上网"，后者解决"别人的二进制能不能跑"，后者几乎不可能在业余项目里做到"完全兼容"，但前者能真正把系统变得可用。

---

## 1. 基线盘点（代码事实）

### 1.1 两条线共同关心的现状

| 子系统 | 现状 | 对兼容层的影响 | 代码证据 |
|---|---|---|---|
| 可执行格式 | CE01 自定义格式，20 字节头 + 平坦镜像，256 KiB 上限；`entry` 高字节存 kind | 没有 ELF 加载器，Linux 二进制无法载入 | `include/ce.h:28-45`、`extapp/build_ce.sh`、`extapp/ce.ld` |
| 系统调用 | `int 0x80`，每进程私有 stub 页（`mov eax,nr; int 0x80; ret`），cdecl，最多 8 参数 | Linux i386 的 `int 0x80` 用**寄存器传参**（ebx/ecx/edx/esi/edi/ebp），需按 `abi_mode` 分流 | `src/idt.c:272,295`、`src/syscall.c:71-124`、`src/syscall.s:40-66`、`src/proc.c:203-239` |
| ABI 槽位 | 200 个，**已用满**；只能尾部追加，旧索引不能变 | 必须引入通用网关槽，不能再逐个加 API | `include/ce.h:434,424`、`extapp/ce_abi.h:417`、`src/ce.c:1060` |
| 用户态 libc | **无共享 libc**；每应用直接调 `__ce_api`；`api_alloc` 是 512 KiB first-fit + bump，**无 free** | TLS 会频繁分配/释放临时缓冲，bump allocator 必然耗尽 | `extapp/ce_abi.h:420-421`、`src/ce.c:105-160` |
| 用户地址空间 | `USER_BASE=0x2000000`，私有窗口 4 MiB；栈 32 KiB + guard page；`USER_HIGH_BASE=0x40000000` 有 1 GiB 按需分页 VMA 区 | ELF 加载可用高 1 GiB 窗口；`brk` 需要单独设计 | `include/paging.h:36-64`、`src/proc.c:881-916,1015-1044` |
| 进程模型 | 32 槽，COW fork + 按需分页已实现；用户态线程已实现；SMP 已在跑 | Linux 的 `fork`/`clone` 有部分基础，但 `clone` 语义不完整 | `MODERN_OS_ROADMAP.md` Phase 3b/10/N2 |
| 网络 | ARP/IPv4/ICMP/UDP/DNS/DHCP/TCP；TCP 4 槽连接表 + 重传（300ms 起退避，5 次） | 有可靠的底层可叠加 TLS，但**停止-等待、无滑动窗口** | `src/net.c:191-238,998-1032,2506-2538` |
| TCP 缓冲 | `TCP_RX_MAX=4096`，`TCP_MAX_CONN=4`，`tcp_send` 单次 ≤1500 字节 | **证书链 + TLS 记录放不下**，必须在 T3 前扩容 | `src/net.c:191,201,224` |
| HTTP | `net_http_get()` 发 **HTTP/1.0**，只带 `Host`/`Connection: close` 两个头；无 chunked、无重定向 | HTTPS 通了之后仍需要补齐 1.1 才能用真实站点 | `src/net.c:2337-2381,1838-1932` |
| Socket API | `sock_open/connect/send/recv/close/state`；`connect/send` 阻塞，`recv` 非阻塞；仅 4 并发 | TLS 层可直接构建在 `sock_*` 之上，无需改驱动 | `src/net.c:2413-2496`、`include/ce.h:162-172` |
| 时间 | `rtc_read()` 返回年月日时分秒（`include/rtc.h`），CE API 只有 `time_str()` 和 PIT `ticks()` | **没有 Unix epoch 时间 API**，证书有效期校验必须先补 | `include/rtc.h:6-11`、`include/ce.h:59-60,172` |
| 随机数 | `/dev/random` 是 LCG，输出 `'0'..'9'`；`api_random()` 也是 LCG；无 `rdrand` | **不能用于密钥/随机数生成**，必须先做 CSPRNG | `src/devfs.c:355-362`、`src/ce.c:455-467`、`src/hpet.c:121`（仅 rdtsc） |
| 文件系统 | FAT32 读写 + LFN；VFS 只是 `/cd` 前缀路由；`/dev` 虚拟节点；**无 `/proc`、无符号链接** | Linux 程序期望的 `/lib/ld-linux.so.2`、`/proc/self/*` 不存在 → 优先静态二进制 | `include/vfs.h:6-17`、`src/devfs.c`、`include/fs.h:12,21` |
| 路径限制 | `FS_PATH_MAX=160`、组件名 48 字节 | 深层 Linux 目录树（如 `/usr/lib/x86_64-linux-gnu/`）会撞墙 | `include/fs.h:12,21` |
| 测试 | `make test` 5 场景；`build/qrun.py` QEMU + 串口；`build/tcpsrv.py` 本地 HTTP server | 可复用，需新增 TLS server fixture 与 ELF 测试二进制 | `Makefile:56-60`、`build/run_tests.py`、`build/tcpsrv.py` |

### 1.2 明确不存在的东西（规划时不要假设已有）

- ❌ ELF 解析/加载（`Elf32_*`、`PT_LOAD`、`e_ident` 全仓零命中）
- ❌ 任何哈希 / HMAC / 对称加密 / 非对称加密 / ASN.1 / X.509 / base64 / PEM / TLS / SSL
- ❌ 标准 libc（`malloc/free/printf/fopen/errno/getenv/time` 都没有）
- ❌ Unix epoch 时间、安全随机数、`/proc`、符号链接
- ❌ HTTP/1.1 keep-alive、chunked、重定向、HTTPS
- ❌ Linux 系统调用号表、`brk`、Linux 风格的 `argc/argv/envp` 栈布局

---

## 2. 目标定义：什么叫"兼容"

不定义清楚就会无限膨胀。这里把两条线各切成 4 级，**明确推荐目标**。

### 2.1 Linux 兼容的四个层级

| 层级 | 含义 | 用户能做什么 | 代价 | 推荐 |
|---|---|---|---|---|
| **L0 源码级 POSIX** | 提供 POSIX 头文件 + libc，用宿主工具链把 C 源码编成 `.ce` | 自己写的 POSIX 程序能跑；`curl`/`cat` 这类应用可重写 | M | ✅ **必做** |
| **L1 Linux i386 syscall ABI** | 内核按 Linux 寄存器约定解释 `int 0x80`，有 `abi_mode` | 手写汇编 / 极简静态二进制能跑 | M | ✅ 必做（L2 前置） |
| **L2 ELF32 静态二进制** | 加载 `gcc -m32 -static` 产出的 ET_EXEC，建立完整栈布局 | 跑真实的静态 Linux 小程序 | L | ✅ 做 |
| **L3 宽系统调用 + 用户态** | `stat`/`getdents64`/信号/`select`/`socketcall`/`/proc` 最小集 | 跑 busybox-static 子集 | L | ⚠️ 尽力而为 |
| **L4 动态链接（PIE + ld-linux）** | PT_INTERP、 relocation、共享 libc.so.6 | 跑普通动态链接发行版二进制 | XL | ❌ 不做（见 §9） |

### 2.2 HTTPS 兼容的四个层级

| 层级 | 含义 | 用户能做什么 | 代价 | 推荐 |
|---|---|---|---|---|
| **T0 密码学基建** | CSPRNG + SHA-256/HKDF/HMAC + ChaCha20-Poly1305 + X25519 + RSA 验签 + ASN.1/X.509 | 有可用的密码学积木，能离线验证书 | L | ✅ 必做 |
| **T1 TLS 1.3 记录层** | 密钥调度、transcript hash、记录加密/解密 | 能处理加密记录 | M | ✅ 必做 |
| **T2 TLS 1.3 客户端握手** | ClientHello/SNI/key_share、证书链验证、Finished | 与真实 TLS 1.3 服务器握手成功 | L | ✅ 必做 |
| **T3 接入 curl** | `https_get()` 接到 `sock_*`，TCP 缓冲扩容 | `curl https://example.com` 出结果 | M | ✅ 必做 |
| **T4 HTTP/1.1 现代化** | chunked、keep-alive、重定向、CE API | 能访问真实现代站点 | M | ✅ 做 |
| **T5 加固与回退** | 主机名/SAN 校验、有效期、alerts、超时、TLS 1.2 回退 | 安全且兼容老站点 | L | ⚠️ 部分做 |

**明确技术取舍**：

- **TLS 只做 1.3，不做 1.2**（T5 的回退列为可选）。理由：从零实现时，TLS 1.3 的状态机比 1.2 简单得多——没有 CBC、没有 MD5/SHA-1 PRF、没有静态 RSA 密钥交换、1-RTT。2026 年主流站点普遍支持 1.3。
- **首个套件选 `TLS_CHACHA20_POLY1305_SHA256` + X25519**，AES-GCM 作为第二个。理由：软件实现 ChaCha20 在 32 位 x86 上比 AES 简单且更快（无 AES-NI 假设）。
- **证书验证先做 RSA 验签**（modular exponentiation，公钥指数 65537），ECDSA P-256 后补。理由：RSA 验签只需要大数模幂，不需要完整椭圆曲线。

---

## 3. 共享地基（两条线都要先做）

### S0：通用 ABI 网关槽（**必须第一个做**，S）

**问题**：ABI 已 200/200 满，且规则是"只能尾部追加，旧索引不能变"。每加一个 Linux/POSIX/TLS 调用都改 ABI 会让所有 `.ce` 失效。

**方案**：一次性扩到 201 槽，只加一个万能入口：

```c
/* include/ce.h —— 追加在末尾，索引 200 */
int ce_syscall(int nr, void *args);   /* args 指向 6 个 uint32_t 的参数块 */
```

- `nr` 直接用 **Linux i386 系统调用号**（`__NR_read=3`、`__NR_write=4`、`__NR_brk=45` …），这样 glibc 风格的封装可以直接 translate。
- 内核新增 `linux_syscall.c` 分发表；未实现号返回 `-38`（-ENOSYS），符合 Linux 约定。
- ring3 侧所有 libc 封装都只调这一个槽，**以后加调用只改内核分发表，不动 ABI**。
- 同时把 `CE_API_SLOTS`/`CE_ABI_SLOTS` 改为 201，两处头文件和 `src/ce.c` 断言同步。

**验收**：写 `syscall_probe.ce`，分别调用 `nr=1(exit)`、`nr=4(write)`、`nr=20(getpid)`，返回值符合 Linux 约定；老 `.ce` 全部不重编仍能跑（`make test` 全绿）。

**风险**：低，但**这是所有后续工作的开关**，必须先落地并验证旧 ABI 兼容。

### S1：用户态 libc（M）

在 `extapp/libc/` 建立一套可被宿主工具链编译进 `.ce` 的 POSIX 子集：

- `stdlib.h`：`malloc/free/calloc/realloc`（基于 S0 的 `brk`/`mmap` 实现一个真正的 free 链表）、`exit/atexit`、`getenv`、`atoi/strtol`
- `stdio.h`：`printf/sprintf/fprintf/snprintf`（mini printf，`%d/%x/%s/%c/%p/%u`）、`puts/putchar`
- `string.h`：`memcpy/memmove/memset/memcmp/strlen/strcpy/strncpy/strcmp/strncmp/strchr`
- `unistd.h`：`read/write/open/close/lseek/getpid/sleep/brk`
- `fcntl.h` `errno.h` `time.h` `sys/socket.h` `netinet/in.h` `arpa/inet.h`
- 所有函数最终落到 `ce_syscall()`；`errno` 由返回值取负得到。

**注意**：客内 `gcc.ce` 是 int 子集编译器，**编不了这套 libc**；必须用宿主 `i686 gcc` 经 `extapp/build_ce.sh` 编译。文档要写清楚这个边界。

**验收**：一个 POSIX 风格 hello world + 文件复制 + TCP 客户端，用宿主工具链编译成 `.ce` 在 CatOS 跑通。

### S2：时间 / 时钟（S）

- 新增 `rtc_epoch()`：把 `rtc_read()` 的 BCD/二进制时间转成 Unix epoch（只需处理 2000–2100，无需复杂时区）。
- 通过 S0 暴露 `gettimeofday`（`__NR_gettimeofday=78`）和 `time`（`__NR_time=201`）。
- 证书有效期校验依赖它；没有它 TLS 握手只能跳过有效期校验（安全上不可接受）。

### S3：TCP 接收缓冲与流式接收（M，T3 前置）

- `TCP_RX_MAX` 从 4096 提到 **16384 或 32768**（对应 TLS 记录上限 16 KiB）。
- 当前 `tcp_conn_t.rxbuf` 是静态数组，4 槽 × 32 KiB = 128 KiB，可接受；但要注意内核堆/全局变量布局。
- `sock_recv` 目前"无数据返回 0"，TLS 需要**按长度读取**的语义；加 `sock_recv_exact(fd, buf, n)` 或在 libc 层做 read-exact 循环。
- 长期：把 TCP 收包改成环形缓冲 + 流式读取，避免大响应被截断。

### S4：构建与测试扩展（S，贯穿）

- 新增内核 `.c` 必须**同时**改 `build.sh` 的 `SRCS=`（`:176`）和 `LINK_OBJS=`（`:245`），否则符号不进镜像（症状：命令 unknown）。用 `strings catos.iso | grep <symbol>` 验证。
- 新增 CE 应用要同时进 `build.sh:77` 的显式列表和 `build/gen_builtin.py:16-60` 的 `FILES`。
- 新测试脚本：`build/t_linux_*.py`、`build/t_tls_*.py`；复用 `build/qrun.py` 的串口方案。
- 文档同步：改代码后更新本文状态表 + `MODERN_OS_ROADMAP.md`。

---

## 4. Track L：Linux 兼容层分阶段

### L0：源码级 POSIX 兼容（依赖 S0/S1，M）

**目标**：POSIX C 源码用宿主工具链编译后能在 CatOS 上运行。

**交付**：`extapp/libc/` 头文件与实现；`syscall_probe.ce`；`posix_hello.ce`；一篇"如何为 CatOS 编译 POSIX 程序"的短文。

**关键实现要点**：
- `ce_syscall` 的参数块用 `struct { uint32_t a[6]; }`，寄存器传参在内核侧组装。
- Linux 返回约定：成功返回 ≥0，失败返回 `-errno`；libc 封装负责转成 `-1` 并设置 `errno`。
- `brk` 的实现：以 `USER_HIGH_BASE` 内一块匿名 VMA 作为 break 区，`brk(0)` 返回当前 break，`brk(addr)` 扩展/收缩。

**验收**：
1. `posix_hello.ce` 用 `printf`/`malloc`/`fopen`/`fwrite` 写文件并读回，内容一致。
2. 故意 `open` 不存在的文件，`errno == 2`（ENOENT）。
3. `make test` 5 场景全绿（旧 `.ce` 零回归）。

**风险**：低。工作量：M。

---

### L1：Linux i386 系统调用 ABI（依赖 L0，M）

**目标**：内核能按 Linux 的 `int 0x80` 寄存器约定解释系统调用。

**关键实现要点**：
- 在 `proc_t` 加 `abi_mode`（`CE_ABI` / `LINUX_ABI`），由 ELF 加载器或显式命令设置。
- `int 0x80` 入口不能直接用 C 取参数——Linux 约定把第 1 个参数放 `ebx`（C 的 callee-saved 寄存器，进 C 后可能被改）。必须在 `src/syscall.s` 加汇编 trampoline，先压保 `ebx/ecx/edx/esi/edi/ebp`，再传给 C。
- `syscall_dispatch()` 按 `abi_mode` 分流：CE 走原表，Linux 走 `linux_syscall()` 分发表。
- 首批 syscall：`exit(1)`、`read(3)`、`write(4)`、`open(5)`、`close(6)`、`waitpid(7)`、`getpid(20)`、`brk(45)`、`gettimeofday(78)`、`uname(122)`、`exit_group(252)`、`mmap2(192)`、`munmap(91)`、`rt_sigaction(174)`/`rt_sigprocmask(175)`/`rt_sigreturn(173)`（最小）、`nanosleep(162)`、`sched_yield(158)`。

**验收**：
1. 用 nasm 手写一个 200 字节的静态测试程序，直接 `int 0x80` 调 `write(1, msg, len)` + `exit(0)`，在 CatOS 输出预期文本。
2. 未实现号返回 `-38`，不崩溃。
3. `fork` 在 Linux ABI 下返回值语义正确（父子各一次）。

**风险**：中（寄存器约定、`ebx` 保存、信号返回帧）。工作量：M。

---

### L2：ELF32 静态加载器（依赖 L1，L）

**目标**：加载 `gcc -m32 -static` 产出的 i386 ELF 可执行文件。

**交付**：`src/elf.c`（新文件）、`execve` 集成、`runelf` shell 命令、`/bin/linux/` 测试程序目录。

**关键实现要点**：
- 只支持 **ET_EXEC + EM_386 + ELFCLASS32 + ELFDATA2LSB**；`ET_DYN`/PIE 明确报错退出（不做动态链接）。
- 解析 program header，映射 `PT_LOAD` 段到进程地址空间（`p_vaddr`、`p_memsz`、`p_filesz`、`p_flags` → 页表 U/S/RW 位）；`.bss` 清零；处理 `p_align`。
- 建立 i386 SysV 用户栈：`argc` → `argv[]` → NULL → `envp[]` → NULL → `auxv`（`AT_NULL` 至少要有）。**这是真实 glibc 静态二进制能否跑起来的关键**。
- 入口 `e_entry`，切换到新进程的用户栈执行（复用现有 `proc_spawn` 的分页切换逻辑）。
- 与 CE 加载器共存：按文件魔数分流（`CE01` vs `\x7fELF`）。

**验收**：
1. 宿主机 `gcc -m32 -static hello.c -o hello` → 拷进 CatOS → `runelf /bin/linux/hello` 打印 `Hello from Linux ABI`。
2. 传 3 个参数，`argc==4`、`argv[1..3]` 正确。
3. 加载 PIE 二进制时给出清晰错误，不三重故障。

**风险**：高（页表映射、栈布局、段权限）。工作量：L。

---

### L3：宽系统调用 + 最小用户态（依赖 L2，L，尽力而为）

**目标**：让 busybox-static 子集能跑。

**交付**：
- 文件：`stat/lstat/fstat(106/107/108)`、`getdents64(220)`、`access(33)`、`chdir(12)`、`getcwd(183)`、`readlink(85)`（可 stub）、`fcntl(55)`、`ioctl(54)` 最小
- 进程：`fork(2)`、`vfork(190)`（映射为 fork）、`wait4(114)`、`kill(37)`、`get priority` 等 stub
- 网络：`socketcall(102)` → 复用现有 `sock_*`（`SYS_SOCKET/CONNECT/SEND/RECV/CLOSE`）
- 内存：`mmap2(192)`/`munmap(91)`/`mprotect(125)` → 映射到高 1 GiB VMA 窗口
- 最小 `/proc`：`/proc/cpuinfo`、`/proc/meminfo`、`/proc/self/stat`、`/proc/self/maps`（通过 VFS 虚拟节点，仿 `src/devfs.c` 的做法）
- `/dev/urandom` → S0/CSPRNG（见 T0）

**验收**：busybox-static 的 `echo`/`cat`/`ls`/`pwd`/`ifconfig`（若 socketcall 够用）能跑；`strace` 式的 syscall 日志能打出未实现号清单。

**风险**：高（系统调用 breadth 是无底洞）。工作量：L。**建议设置时间盒**：达到 80% 常用调用即收工。

---

### L4：binfmt 集成与用户态工具集（依赖 L3，M）

**目标**：用户无感地运行 Linux 程序。

- `exec()` 按魔数自动分流：CE01 / ELF / `#!` shebang 脚本（脚本解释器指向 `/bin/linux/sh`）。
- shell `PATH` 同时搜索 `/bin`（CE）和 `/bin/linux`（ELF）。
- 安装器把一份精选的静态 Linux 工具集写到 `/usr/linux`（busybox-static、一个静态 shell）。
- 明确安全边界：Linux 进程使用 CatOS 的 uid 模型，无 chroot、无完整 POSIX 权限。

**验收**：`echo hello` 在 shell 里直接解析到 busybox 或本地 echo；`sh -c '...'` 能跑。

**风险**：中。工作量：M。

### L5（可选，XL）：动态链接

**不做**。理由见 §9。若未来要做，需要 PT_INTERP、`ld-linux.so.2`、R_386_RELATIVE/GLOB_DAT/JMP_SLOT/COPY 重定位、共享 `libc.so.6`、符号解析与 lazy binding——工程量 XL，且 FAT32 无符号链接会让 `/lib/ld-linux.so.2` 路径模拟很痛苦。

---

## 5. Track T：HTTPS/TLS 兼容层分阶段

### T0：密码学原语与证书基建（依赖 S2/S3，L）

**目标**：有一套可离线自测的密码学积木。

**交付**（建议新建 `src/crypto/`，每个文件一个主题）：

| 模块 | 内容 | 备注 |
|---|---|---|
| `rng.c` | CSPRNG：优先 `rdrand/rdseed`；无则 Hash_DRBG，种子来自 `rdtsc` + RTC + 网卡收包时序 + HPET | **必须替换 `/dev/random` 的 LCG**；新增 `/dev/urandom` 输出原始字节 |
| `sha256.c` | SHA-256 压缩函数 + 流式 update/final | TLS 1.3 transcript hash 核心 |
| `hmac_hkdf.c` | HMAC-SHA256、HKDF-Extract/Expand | TLS 1.3 密钥调度 |
| `chacha20.c` | ChaCha20-Poly1305 AEAD（IETF 版本，12 字节 nonce） | 首选套件 |
| `aes.c` | AES-128/256 + GCM（GHASH） | 第二套件，可延后 |
| `bignum.c` | 大数加减乘模、模幂（ Montgomery 可选） | 用于 RSA 验签 |
| `x25519.c` | Curve25519 标量乘（32 字节字段算术） | ECDHE key_share |
| `rsa.c` | RSA PKCS#1 v1.5 / PSS 验签（e=65537） | 证书链验证 |
| `base64.c` | Base64 解码 + PEM 解析 | 证书格式 |
| `asn1.c` | DER 最小解析（SEQUENCE/INTEGER/OID/BIT STRING/OCTET STRING/UTF8String/Time） | |
| `x509.c` | 证书解析：版本/序列号/签名算法/issuer/subject/有效期/SPKI/扩展（SAN、basicConstraints、keyUsage）；链验证（用内置根证书） | 有效期校验依赖 S2 |

**关键实现要点**：
- 手写密码学的第一原则是**可验证**：每个原语都要有 host 侧 Python 对照测试（用标准库 `hashlib`/`hmac`/`cryptography` 生成期望值），在 QEMU 里打印结果比对。
- RNG 在 QEMU 下确定性很强，**必须明确标注"教学级，不可用于真实安全场景"**。
- 内置根证书：`build/gen_certs.py` 从 PEM 生成 C 数组（选择几个主要 CA，或先用自签测试链）。
- 大数模幂注意时序侧信道——教学 OS 可先不防，但文档要写清楚。

**验收**：
1. SHA-256 对 "abc" 输出 `ba7816bf8f01cfea...`；HMAC/HKDF 与 Python 标准库一致。
2. ChaCha20-Poly1305 通过 RFC 8439 测试向量。
3. 用 OpenSSL 生成的自签证书链，CatOS 能解析出 subject/issuer/有效期并验签通过；过期证书被拒。
4. `/dev/urandom` 连续读 32 字节不重复，且不是 `'0'..'9'`。

**风险**：高（密码学正确性）。工作量：L。**建议每个原语单独一个可失败的测试，先写测试再写实现。**

---

### T1：TLS 1.3 记录层与密钥调度（依赖 T0，M）

**目标**：实现 TLS 1.3 的记录保护与密钥派生。

**交付**：`src/tls.c`（新文件）中的记录层部分。

**关键实现要点**：
- 密钥调度：`early_secret → handshake_secret → master_secret`，`c_hs_traffic_secret`/`s_hs_traffic_secret`/`c_ap_traffic_secret`/`s_ap_traffic_secret`，全部用 HKDF-Expand-Label。
- transcript hash 用 SHA-256，覆盖所有握手消息（含 record header 之外的明文）。
- 记录加密：`TLSCiphertext = content_type || legacy_version(0x0303) || length || AEAD(plaintext || inner_type || padding)`；sequence number 每个方向独立计数，nonce = seq XOR iv。
- 记录长度上限 16384；**依赖 S3 的 TCP 缓冲扩容**。
- 先只处理 `application_data(23)` 和握手数据（握手期间也包在 23 里）。

**验收**：用 Python `cryptography` 或 OpenSSL 生成一段 TLS 1.3 密钥调度中间值，CatOS 派生出相同 secret/iv/key（打印比对）。

**风险**：高（HKDF label 拼接、密钥派生容易错）。工作量：M。

---

### T2：TLS 1.3 客户端握手（依赖 T1，L）

**目标**：与真实 TLS 1.3 服务器完成握手，拿到应用数据。

**交付**：`src/tls.c` 握手状态机 + `tls_connect()` API。

**关键实现要点**：
- **ClientHello**：legacy_version=0x0303、random(32B，来自 CSPRNG)、session_id(32B)、cipher_suites=`0x1303`(CHACHA20_POLY1305_SHA256) 与 `0x1301`(AES_128_GCM_SHA256)、compression=0、扩展：
  - `server_name`(SNI)
  - `supported_versions` = {0x0304}
  - `supported_groups` = {x25519(0x001d)}
  - `key_share` = X25519 公钥（32B）
  - `signature_algorithms` = {rsa_pss_rsae_sha256, ecdsa_secp256r1_sha256}
- 解析 ServerHello，提取 server key_share，算共享密钥 → handshake secrets。
- 解密 EncryptedExtensions / Certificate / CertificateVerify / Finished：验证书链（T0）、验 CertificateVerify 签名、验 Finished verify_data。
- 发送自己的 Finished（HMAC 基于 c_hs_traffic_secret）。
- 切换到 application traffic secrets，之后收发应用数据。
-  alerts：收到 alert 要解析并报出描述码；本地错误要发 alert（至少 `bad_certificate`/`handshake_failure`）。
-  超时：握手各步设 PIT tick 超时（依赖 S2），避免无限等待。
-  **会话恢复（PSK/0-RTT）不做**，先完整握手。

**验收**：
1. 本地 `openssl s_server -tls1_3 -www` 监听，CatOS 的 `tlstest` 连接并 GET `/`，收到 HTTP 响应。
2. 对至少一个公网 TLS 1.3 站点（如 `www.google.com` 或 `example.com`，视 QEMU 网络）完成握手。
3. 故意用过期/错域名证书，握手被拒并给出明确错误。

**风险**：高（状态机 + 消息分片 + 多 record 重组）。工作量：L。

---

### T3：接入 curl（依赖 T2 + L2 或 S1，M）

**目标**：`curl https://...` 可用。

**交付**：
- `net_https_get()`：DNS 解析 → `sock_open/connect` → `tls_connect` → 发 HTTP 请求 → 读响应 → `tls_close` → `sock_close`。
- 修改 `src/net.c:2348`：去掉 `https → return -1`，改为调用 `net_https_get()`。
- 端口：https 默认 443；URL 解析要支持 `https://host:port/path`。
- 依赖 S3 的 TCP 缓冲扩容（证书链往往 >4 KiB）。

**验收**：
1. QEMU 内 `curl https://www.example.com` 返回 HTTP/1.x 200 与 HTML 正文（至少 >1 KiB 不被截断）。
2. 本地 `openssl s_server` 场景可重复稳定通过。
3. `make test` 的 `net` 场景不回退。

**风险**：中（URL 解析、缓冲截断、阻塞 semantics）。工作量：M。

---

### T4：HTTP/1.1 现代化 + HTTPS CE API（依赖 T3，M）

**目标**：能访问真实现代站点，并让 CE 应用能用 HTTPS。

**交付**：
- HTTP/1.1：请求带 `User-Agent`/`Accept`/`Connection: close`，解析状态码、响应头、`Transfer-Encoding: chunked` 解码、重定向跟随（最多 5 次，需处理相对 Location）。
- 响应缓冲：从 8192 提到 64 KiB，或用高 1 GiB VMA 窗口做流式。
- 通过 S0 网关暴露：`__NR_socketcall` 的 TLS 变体或新增内部 `ce_https_get(url, buf, max)` 子号（**只走网关，不加 ABI 槽**）。
- `extapp/curl.c` 升级支持这些能力。

**验收**：
1. 对返回 chunked 的测试 server 能正确解码完整正文。
2. 301/302 重定向到相对路径能跟随。
3. 一个 CE 应用通过 `ce_syscall` 下载 HTTPS 页面并写到文件。

**风险**：中。工作量：M。

---

### T5：加固与自测（依赖 T4，L，部分做）

**目标**：安全边界清晰、错误可诊断。

**交付**：
- 主机名校验：SAN dNSName 匹配（含通配符 `*.example.com`）；无 SAN 时回退 CN（现代证书已不用，建议直接拒绝）。
- 证书有效期：用 S2 的 `gettimeofday` 校验 notBefore/notAfter。
- 证书链：完整性、basicConstraints CA 位、keyUsage、签名算法白名单（禁用 SHA-1 签名）。
- TLS alerts 与超时全覆盖；错误码表（证书错误/握手失败/网络错误分开）。
- `tlstest` 自检工具：连本地 server，打印套件、证书信息、握手耗时。
- **可选回退**：TLS 1.2 + `TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256`（0xC02F），仅当时间允许。

**验收**：错域名/过期/自签未信任/弱签名四类证书均被拒，且错误信息不同。

**风险**：中。工作量：L（不含 TLS 1.2 回退时约 M）。

---

## 6. 总执行顺序与里程碑

```mermaid
flowchart TD
    S0["S0 通用ABI网关槽"] --> S1["S1 用户态 libc"]
    S0 --> S2["S2 时间/epoch"]
    S0 --> S3["S3 TCP缓冲扩容"]
    S1 --> L0["L0 源码级POSIX"]
    S2 --> T0["T0 密码学+证书"]
    S3 --> T0
    L0 --> L1["L1 Linux syscall ABI"]
    L1 --> L2["L2 ELF32静态加载"]
    L2 --> L3["L3 宽syscall/最小用户态"]
    L3 --> L4["L4 binfmt集成"]
    T0 --> T1["T1 TLS1.3记录层"]
    T1 --> T2["T2 TLS1.3握手"]
    L2 --> T3
    T2 --> T3["T3 接入 curl"]
    T3 --> T4["T4 HTTP1.1 + CE API"]
    T4 --> T5["T5 加固/自测"]
    L4 -.-> L5["L5 动态链接 ❌不做"]

    style S0 fill:#2a4a6a,stroke:#7ab,color:#fff
    style T0 fill:#2a4a6a,stroke:#7ab,color:#fff
    style L5 fill:#4a2a2a,stroke:#a77,color:#fff
```

**里程碑表**：

| 里程碑 | 完成时系统的样子 | 对应能力 |
|---|---|---|
| **M-A** | `ce_syscall` 网关 + 老 ABI 零回归 | 可扩展的 ABI 地基 |
| **M-B** | POSIX 程序（宿主编译）能在 CatOS 跑 | 源码级 Linux 兼容 |
| **M-C** | 密码学原语自测全绿，证书能离线验证 | TLS 地基 |
| **M-D** | `gcc -m32 -static` 的 hello 能跑 | 二进制级 Linux 兼容 |
| **M-E** | 对本地 TLS 1.3 server 握手成功 | HTTPS 地基 |
| **M-F** | `curl https://...` 通，chunked/重定向可用 | 真实上网 |
| **M-G** | 证书校验完整、busybox 子集可用 | 可用 + 有边界 |

**推荐节奏（按周，S/M/L 为相对量级）**：

| 顺序 | 阶段 | 量级 | 说明 |
|---|---|---|---|
| 1 | S0 | S | **开关**，先做且先验证零回归 |
| 2 | S1 + S2 | M | libc + 时间，L0/T0 都要 |
| 3 | S3 | M | TCP 扩容，T0 前完成 |
| 4 | T0 | L | 最硬的一块，但独立可测，适合拆成多个小 PR |
| 5 | L0 + L1 | M | 验证网关设计是否真的够用 |
| 6 | T1 + T2 | L | TLS 核心，先本地 server 再公网 |
| 7 | L2 | L | ELF 加载器，与 TLS 并行推进也行 |
| 8 | T3 + T4 | M | 这时候 `curl https` 才真正可用 |
| 9 | L3 + L4 | L | 尽力而为，设时间盒 |
| 10 | T5 | L | 加固与回退 |

---

## 7. 文件改动清单

| 文件 | 改动 | 阶段 | 备注 |
|---|---|---|---|
| `include/ce.h` | `CE_API_SLOTS` 200→201；追加 `ce_syscall` 声明 | S0 | **只能追加在尾部** |
| `extapp/ce_abi.h` | `CE_ABI_SLOTS` 200→201；同步结构体 | S0 | 两处必须一致 |
| `src/ce.c` | API 表追加 `api_linux_syscall`；断言同步 | S0 | 断言在 `:1060` |
| `src/syscall.s` | 新增 Linux ABI 寄存器保存 trampoline | L1 | `ebx` 是 callee-saved |
| `src/syscall.c` | 按 `abi_mode` 分流 | L1 | |
| `src/proc.h` / `src/proc.c` | `abi_mode` 字段、`brk`、ELF exec 支持 | L1/L2 | |
| `src/linux_syscall.c` | **新建**：Linux 系统调用分发表 | L1/L3 | 必须加进 `build.sh` 两处 |
| `src/elf.c` | **新建**：ELF32 加载器 | L2 | 同上 |
| `src/crypto/*.c` | **新建**：rng/sha256/hmac_hkdf/chacha20/aes/bignum/x25519/rsa/base64/asn1/x509 | T0 | 建议每文件一个 PR |
| `src/tls.c` | **新建**：TLS 1.3 记录层 + 握手状态机 | T1/T2 | |
| `src/net.c` | `TCP_RX_MAX` 扩容；`net_https_get()`；去掉 `:2348` 的 https 拒绝 | S3/T3 | |
| `src/devfs.c` | `/dev/random` 换成 CSPRNG；新增 `/dev/urandom` | T0 | 现为可打印 LCG |
| `src/rtc.c` / `include/rtc.h` | `rtc_epoch()` | S2 | |
| `extapp/libc/**` | **新建**：POSIX 头文件与实现 | S1 | 宿主工具链编译 |
| `extapp/curl.c` | HTTP/1.1 + chunked + 重定向 | T4 | |
| `build.sh` | `SRCS=` 与 `LINK_OBJS=` 同步加新 `.c` | 贯穿 | **漏了就符号缺失** |
| `build/gen_builtin.py` | 新增 CE 应用进 `FILES` | 贯穿 | |
| `build/gen_certs.py` | **新建**：PEM → C 数组 | T0 | |
| `build/t_linux_*.py` / `t_tls_*.py` | **新建**：测试脚本 | 贯穿 | |
| `build/tcpsrv.py` | 增加 OpenSSL TLS server fixture | T2 | |
| 本文 + `MODERN_OS_ROADMAP.md` | 状态表同步 | 贯穿 | 文档即代码 |

---

## 8. 风险登记

| 风险 | 影响 | 缓解 |
|---|---|---|
| ABI 网关设计不当，老 `.ce` 回归 | 全系统崩 | S0 先做，`make test` 全绿才算过关；只追加不重排 |
| `ebx` 未保存就被 C 覆盖 | Linux syscall 参数错乱 | 汇编 trampoline 先压全部寄存器 |
| ELF 栈布局不完整 | 静态 glibc 二进制启动即崩 | 严格按 SysV ABI 建 argc/argv/envp/auxv；先跑最小 nasm 程序 |
| 手写密码学有细微错误 | TLS 握手莫名失败 | 每个原语配 host 标准库对照测试向量；先写失败测试 |
| QEMU 无硬件 RNG，随机性不足 | 密钥可预测 | 多源种子 + 明确文档标注"教学级" |
| TCP 缓冲 4 KiB 截断证书链 | 握手失败且难诊断 | S3 提前做；打印 record 长度与剩余字节 |
| TLS 消息跨多个 TCP 段 | 解析错位 | 用 read-exact 循环 + 按 TLS header 长度重组 |
| 证书链验证过严/过松 | 连不上 或 假安全 | 先本地自签链控制变量，再上公网；明确错误码 |
| 系统调用 breadth 无底洞 | L3 长期不完成 | 设时间盒，80% 常用调用即收工；用 syscall 日志找缺口 |
| FAT32 无符号链接、路径 160 字节 | Linux 目录树模拟困难 | 静态二进制 + 扁平 `/bin/linux` 布局 |
| 客内 `gcc.ce` 编不了 libc | 误以为能在系统内开发 | 文档明确：POSIX 程序必须宿主编译 |

---

## 9. 明确不做（范围边界）

- ❌ **动态链接 / PIE / ld-linux.so**：工程量 XL，FAT32 无符号链接使路径模拟很痛苦，收益低。
- ❌ **完整 glibc 兼容**：只覆盖常用子集，不追求 100% 符号。
- ❌ **Wine 式用户态兼容层**：不在业余 OS 的能力范围内。
- ❌ **TLS 1.2 / SSL 3.0 / 老套件**：先只做 TLS 1.3；TLS 1.2 回退列为 T5 可选，不做 MD5/SHA-1/CBC。
- ❌ **0-RTT / 会话恢复**：先完整握手。
- ❌ **浏览器 / HTML 渲染**：这是 HTTPS 之后的另一条线，不在本文档范围。
- ❌ **Qt/GTK/大型图形应用**：CDE 不支持，Linux 兼容层不解决图形 API。
- ❌ **内核 TLS（kTLS）/ 硬件加速**：先纯软件在用户态做。

---

## 10. 验收总表（Definition of Done）

| # | 验收项 | 对应阶段 |
|---|---|---|
| 1 | `make test` 5 场景全绿，旧 `.ce` 零回归 | S0 |
| 2 | POSIX hello 用 `malloc/printf/fopen` 跑通，`errno` 正确 | S1/L0 |
| 3 | 手写 `int 0x80` 汇编程序按 Linux 约定输出文本并退出 | L1 |
| 4 | `gcc -m32 -static` hello 在 CatOS 输出 `Hello from Linux ABI` | L2 |
| 5 | SHA-256 / HMAC / HKDF / ChaCha20-Poly1305 与 Python/OpenSSL 向量一致 | T0 |
| 6 | 自签证书链解析 + 验签通过；过期/错域名被拒 | T0/T5 |
| 7 | 本地 `openssl s_server -tls1_3` 握手成功并取回页面 | T2 |
| 8 | `curl https://www.example.com` 返回完整正文（>1 KiB 不截断） | T3 |
| 9 | chunked 解码 + 301/302 相对重定向跟随 | T4 |
| 10 | busybox-static 的 `echo`/`cat`/`ls`/`pwd` 可用 | L3 |
| 11 | 全部新增内核 `.c` 都在 `build.sh` 两处列表里，`strings catos.iso` 能查到符号 | 贯穿 |
| 12 | 文档状态表与代码一致 | 贯穿 |

---

## 附录 A：关键技术决策说明

**为什么先做网关槽，而不是加 20 个 API 槽？**
因为 ABI 已 200/200，且规则是"只能追加，不能重排"。逐个加 API 会让 `include/ce.h` 和 `extapp/ce_abi.h` 的同步越来越脆弱（历史上已经出过两次漂移）。一个通用 `ce_syscall(nr, args)` 把扩展点从"编译期结构体"移到"运行期分发表"，后续所有 Linux/POSIX/TLS 调用都不再触碰 ABI。

**为什么 TLS 只做 1.3？**
从零实现时，TLS 1.2 的兼容性包袱（CBC、RC4、MD5/SHA-1 PRF、静态 RSA 密钥交换、重协商）远大于 1.3。TLS 1.3 的握手只需 1-RTT，套件少，密钥调度统一走 HKDF。2026 年主流服务普遍支持 1.3。先做 1.3 是"用最小代码量换最大可用面积"。

**为什么第一个套件是 ChaCha20-Poly1305 + X25519？**
CatOS 是 32 位 x86 且不能假设 AES-NI。软件 ChaCha20 只需加法/异或/循环移位，比 AES 的 S-box + 密钥扩展简单且不易写错；X25519 的字段算术是自包含的 32 字节运算，比 ECDSA P-256 简单。RSA 验签只需大数模幂（e=65537），不需要完整椭圆曲线实现。

**为什么静态 ELF 而不是动态链接？**
静态 ET_EXEC 只需要段映射 + 栈布局，不需要 relocation、符号表、共享库加载器。FAT32 没有符号链接，`/lib/ld-linux.so.2` 这类路径模拟很麻烦。用 `gcc -m32 -static` 或 busybox-static 能覆盖绝大多数"跑个工具"的需求。

---

## 附录 B：踩坑提醒（本项目历史教训）

1. **新增内核 `.c` 必须同时改 `build.sh` 两处**：`SRCS=`（`:176`）和 `LINK_OBJS=`（`:245`）。漏一处表现为命令 unknown / 符号未定义；用 `strings catos.iso | grep <symbol>` 验证。
2. **ABI 只能追加在尾部**：`include/ce.h` 与 `extapp/ce_abi.h` 两处槽位数必须一致，`src/ce.c:1060` 有编译期断言。
3. **构建用 `SKIP_TOOL=1 sh build.sh iso`**：跳过 tool_*.o 清理避免安全护栏；干净克隆要先完整跑一次生成 `builtin_apps.inc`/`ksym_tab.inc`/`tool.ce`。
4. **客内 `gcc.ce` 是 int 子集编译器**（`extapp/tool/ggcc.c`），编不了 POSIX libc；宿主工具链才是正道。
5. **`CE_MAX_IMAGE=256 KiB`**：libc 若静态链进 `.ce` 要控制体积，必要时拆成多个小库。
6. **无 `/proc`、无符号链接**：Linux 程序期望的虚拟路径要用 VFS 虚拟节点仿（参考 `src/devfs.c`）。
7. **网络验证靠串口**：`qrun.py` 用 COM1 115200，脚本等窗口 ≥60 s；`sendkey` 不认大写；两个抓音/抓包脚本共用端口时必须串行。
8. **写 memory 日志注意 UTF-8**：中文有 GBK 风险，追加前先备份（`cat >>` 曾截断旧内容）。
9. **危险操作**：绝不用 `git gc --prune=now`（Windows 实测清空 .git）；历史重写前 `cp -r .git .git.bak`。

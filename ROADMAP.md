# CatOS 发展方向与技术路线（历史摘要）

> **本文是 v0.5 时期的历史盘点，已由 [`MODERN_OS_ROADMAP.md`](MODERN_OS_ROADMAP.md) 取代。**
> 当前唯一路线入口是 `MODERN_OS_ROADMAP.md`，以代码实测为准（commit `0f3057a`）。
> 本文保留作设计沿革参考；§1 表格描述的是 **v0.5 当时**的状态，多项已被后续版本实现，
> 每行已就地标注当前进度。要继续开发请直接看 `MODERN_OS_ROADMAP.md`。

> 原文基于 v0.5（FAT32 完整化 + 文件操作 + 长文件名）盘点能力、诊断瓶颈，
> 给出可执行的分期路线。所有结论都对应到具体文件与当时实现。

---

## 1. 现状盘点

| 子系统 | 已有 | 关键缺口 |
|---|---|---|
| 启动 | GRUB Multiboot 1，32 位保护模式，64 KiB 内核栈 | 无 multiboot2、无 EFI；硬盘已走自研 stage1/stage2 |
| 内存 | multiboot 内存图仅用于 `mem` 显示 | ~~无物理页分配器、无内核堆、无分页~~ **v0.6 已实现页框位图 + 堆，v0.7 已实现分页** |
| 任务 | 单线程，`for(;;)` 轮询 | ~~无调度器~~ **v0.7 已实现 8 进程 PIT 抢占调度**；仍无线程 |
| 中断 | IDT + 256 个异常/IRQ 门，异常打印现场 | PIC 已重映射；**IRQ0/IRQ1/IRQ12 已启用**（PIT/键鼠），网卡仍轮询 |
| 存储 | ATA PIO + FAT32（8.3 + LFN、删除、复制、多级目录） | ~~无 VFS / 写回缓存 / ISO9660~~ **v0.8 已实现**；AHCI/SMP 后续加入 |
| 文件 API | 路径解析、编辑器缓冲、任意大小读写 | 仍是单打开文件（`g_ent`）、无 fd 表、无权限/时间戳（Phase 2/4 目标） |
| 网络 | PCnet 驱动 + ARP/IPv4/ICMP/UDP/DNS/TCP(最小) | 已加停止-等待重传 + `sock_*` 单连接包装；**仍无多连接**，协议栈在 `src/net.c`（`netstack.c` 从未存在） |
| 图形 | mode13h + VMware SVGA 8bpp 线性帧缓冲，双缓冲 + 脏矩形 + 3 窗口合成 | ~~窗口无 resize/滚动条~~ **v0.9/0.16 已实现拖动/缩放/滚动条**；无位图文件解码 |
| 应用 | CE 格式 + 60+ 系统调用 + `exec()` 嵌套 | ~~全部跑在 ring0~~ **v0.7 已改 ring3 + 独立页目录** |
| 工具链 | 内置 `gcc.ce`/`nasm.ce`/`ld.ce` + 宿主机 `extapp/build_ce.sh` | 无版本管理、无依赖、无包格式 |
| 测试 | `build/screen.py`（注入按键）、`shot.py`（截图）、`fat_verify.py`（离线校验 FAT） | ~~无统一回归入口~~ **Phase 0 建立 `make test`**；仍无 CI |

**一句话诊断**：功能面已经像一个"能用的 DOS"，但架构上仍是一个"带文件系统的大号裸机程序"。
下一步的瓶颈不是再加命令，而是**内存管理 → 隔离 → 并发**这条主线。

---

## 2. 五个方向（按投入产出排序）

### 方向 A：内核基础设施（最高优先级，其他一切的地基）

1. **物理页框分配器**：解析 multiboot mmap，建立 4 KiB 位图；`pfa_alloc/free`。
2. **内核堆**：在页框之上实现 first-fit + 合并的空闲链表（或 8/16/32/64… 的 slab）。
   现在 CE 的 512 KiB 堆是静态数组，`api_alloc` 无法增长。
3. **分页 + ring3**：恒等映射前 16 MiB，CE 程序加载到独立地址空间；
   `int 0x80` 作为系统调用门，参数校验（用户指针必须落在用户页内）。
4. **抢占式调度**：PIT 100 Hz → 时间片轮转；先做内核线程，再做用户进程。
5. **异常可诊断**：异常处理里用 `EIP` 查符号表打印 `函数+偏移`（编译器已能出 `.map`）。

**验收**：写一个故意野指针的 CE 程序，它被杀掉、shell 存活；
两个 CE 程序（一个死循环、一个回显）能并发跑。

> 为什么排第一：没有分页，多任务只是"协作式切换 + 共享地址空间"，一个 bug 依然全崩；
> 而所有后续功能（socket、窗口、包管理）都会假设"进程是隔离的"。

### 方向 B：存储与 VFS

1. **VFS 层**：`vfs_node`（name/type/size/ops）+ 挂载表；FAT32 变成后端之一。
2. **ISO9660 只读驱动**：CD 里就是 `catos.iso` 自身，可以直接 `dir /mnt/cd` 看安装介质。
3. **写回缓存**：现在是"改一个簇 → 整张 FAT（最多 4 MiB）双份写盘"，
   10 MB 文件会触发上百次全表 flush。改成脏簇位图 + 延迟 1 s 或 32 簇批量刷。
4. **原子 rename**：同目录改目录项（含 LFN 重建），跨目录 copy+unlink。
5. **元数据**：mtime/atime（RTC 已有）、只读属性、`truncate`。

**验收**：`df` 与真实空闲一致；写 10 MB 文件 < 2 s；`mount` 后能读 ISO 内容。

### 方向 C：网络

1. **TCP 完整化**：发送队列 + 重传（RTO 指数退避）+ 接收窗口 + 乱序缓存。
2. **socket API**：`sock_open/connect/send/recv/close` 进 CE 系统调用表，
   内核维护 fd → 连接表（现在 `tcp` 是全局单例）。
3. **DNS 缓存**（TTL）+ **HTTP/1.1**（chunked、302、Host 头）。
4. **中断驱动收包**：接 IRQ 11，收包进环形缓冲，替代 `net_poll()` 忙等。

**验收**：同时 4 条 TCP 连接；`curl` 能跟一个真实 Web 服务器完成 chunked 响应。

### 方向 D：图形与交互

1. **双缓冲 + 脏矩形**：现在每次绘制直接写显存，CDE 拖动会撕裂。
2. **窗口管理器**：窗口结构（x/y/w/h/z/标题/客户区）+ 裁剪 + 焦点 + 键盘路由。
3. **控件扩展**：文本框、滚动条、菜单；键盘 Tab 焦点链。
4. **位图**：BMP/PNG 解码（PNG 只需 zlib inflate 的简化实现）+ 图标。

**验收**：两个窗口重叠，拖动上层窗口不闪烁、下层正确恢复。

### 方向 E：开发体验与可靠性

1. **回归测试入口** `tests/run.py`：启动 QEMU → 串口断言 → 截图比对 → 退出码。
   现有的 `screen.py` / `shot.py` / `fat_verify.py` 已经是零件，缺一个编排器。
2. **内核符号化回溯**：链接时保留 `.map`，异常时打印 `EIP 0x0010abcd <fat_write_file+0x42>`。
3. **CE 包格式**：`.cep` = 头部（名字/版本/依赖）+ 压缩镜像，`pkg install` 解包到 `/bin`。
4. **宿主机一键脚本**：`make test` / `make run`（现在只有 `build.sh`）。

---

## 3. 分期路线

| 版本 | 主题 | 交付内容 | 验收标准 |
|---|---|---|---|
| **v0.5** | 文件系统完整化 | LFN 读写、`rm/-r`、`cp`、`mv`、`cat`、`df`、命令历史、64 KiB 栈、路径溢出修复 | 已通过 QEMU + 离线 FAT 校验 |
| **v0.6（已完成）** | 内存与可诊断性 | 页框分配器、内核堆、`kmalloc/kfree`、异常符号回溯、`mem` 显示堆用量 | 连续分配/释放 10 万次无泄漏；异常能打印函数名 |
| **v0.7（已完成）** | 隔离与并发 | 分页、ring3、`int 0x80`、PIT 调度、`spawn/wait/kill` | 野指针程序被杀、shell 存活；两进程并发 |
| **v0.8（已完成）** | VFS 与网络 | VFS + ISO9660 + 写回缓存；TCP 重传 + socket API | 读 ISO；单连接 + 重传可用；写大文件不再全表刷盘 |
| **v0.9（本轮）** | 图形 | 双缓冲 + 脏矩形 + 窗口管理器（拖动/焦点/关闭）+ 位图 | `win_demo` 重叠窗口拖动，下层像素级恢复（QEMU 断言 PASS） |
| **v1.0** | 自举 | 包格式 + 内置工具链编译自身源码 | 在 CatOS 内 `cc` 出一个能跑的 `.ce` |

---

## 3.1 v0.6 实现要点

| 文件 | 内容 |
|---|---|
| `src/mm.c` / `include/mm.h` | 解析 multiboot mmap，4 KiB 位图（512 MiB 上限），`pfa_alloc/pfa_free`，保留低 1 MiB / 内核镜像 / CE 区 / 堆区 |
| 内核堆 | 64 MiB 起 16 MiB arena，地址有序 first-fit + 前后合并；统计 used/peak/alloc/free/fail/fragments |
| `src/ksym.c` + `build/gen_ksym.py` | 链接后用 `nm` 提取文本符号，异常打印 `函数+偏移`；构建时两遍链接保证表与镜像一致 |
| `mem` / `memtest` / `pagesweep` | 页框与堆实时用量；10 万次 kmalloc/kfree + 4096 帧分配释放自检 |

**验证输出**：`memtest: 100000 heap cycles.......` → `memtest: PASS`；`pagesweep ... OK`。

## 3.2 v0.7 实现要点

| 文件 | 内容 |
|---|---|
| `src/gdt.c` / `src/gdt.s` | 自建 GDT（内核/用户代码与数据段）+ TSS（`esp0` 每任务切换，无 I/O 位图） |
| `src/paging.c` | 恒等映射实测物理内存（4 KiB 页，supervisor），开启 CR0.PG/WP；每进程独立 PD，共享内核页表，仅替换 `0x2000000` 的 4 MiB 窗口为用户可访问 |
| `src/proc.c` | 进程表（8 槽）、每进程 8 KiB 内核栈、伪中断帧启动、PIT 100 Hz 时间片轮转、ZOMBIE 回收、用户堆 bump 分配 |
| `src/syscall.c` / `.s` | API 槽指向**函数指针数组**，每项指向用户区 `mov eax,N; int 0x80; ret` 跳板；内核按 cdecl 转发 6 个参数；`exec` 改为 spawn+wait |
| `src/idt.c` / `.s` | 统一分发：异常（用户态→杀进程，内核态→打印符号并停机）、IRQ0→调度、0x80→系统调用；返回“下一个 frame”实现任务切换 |
| `ce.c` | `ce_run` 走 ring3，保留 `ce_run_ring0` 与 `run0` 调试路径 |

**关键坑**（都已在代码注释中标注）：
1. 进程不能在 frame 构造完成前发布 READY —— spawn 期间的 PIT 会切到 `esp=0` 并三重故障。
2. API 槽必须指向**指针数组**，直接放 stub 代码会让用户读到 `0xB8`（`mov eax,0` 的操作码）。
3. `sys_call6` 的参数数组下标从 `0(%ecx)` 开始，偏移 4 会让所有调用少传一个参数。
4. 用户栈必须显式写入 argv 指针本身（`[esp+8]`），否则 `ce_main` 把数组首元素当指针。

**验收**：`run /bin/crashtest.ce` → `[kill] pid=1 vec=14 err=6 eip=0x02000016 cr2=0x40000000 cs=0x1b`，随后 `catos:/$` 正常；`spawn /bin/spin.ce 20` 后台计时，`ps` 同时可见 shell。

## 3.3 v0.8 实现要点

| 文件 | 内容 |
|---|---|
| `src/atapi.c` | 第二 IDE 通道主盘，IDENTIFY PACKET + PACKET/READ(10)，每次最多 16×2048 字节 |
| `src/iso.c` | PVD → 根目录 extent，目录记录遍历（长度 0 = 扇区填充），名字去 `;1` 并转小写，路径逐级解析 |
| `src/vfs.c` | 挂载表 + 前缀路由：`/cd` → ISO，其余 → FAT32；`dir/cat/exists` 统一入口 |
| `src/fat.c` | FAT 缓存改为**脏扇区写回**：每个被修改的 512 B 扇区打位，flush 只写连续脏段（两份 FAT），累计 64 扇区强制刷 |
| `src/net.c` | TCP：全局单例 `tcp_state`、接收缓冲、停止-等待 + 未确认段重传（1 s 起指数退避，5 次放弃）、SYN 重试；`sock_*` 单连接包装；`net_http_get` 改用 socket |
| `include/ce.h` / `extapp/ce_abi.h` | API 2.5 追加 `sock_open/connect/send/recv/close` 与 `ticks()` |

**验收**：`mount; dir /cd/boot/grub` 列出 7 项；`cat /cd/boot/grub/grub.cfg` 输出 93 字节；`socktest` → `fd 0..3: 96 bytes` 全部成功；`curl http://10.0.2.2:8000/` → `hello catos`。

---

## 4. 三条工程原则（避免走偏）

1. **先地基后装修**：没有分页就不做多任务；没有 VFS 就不做包管理。
   GUI 美化、主题、动画放在 v0.9 之后。
2. **每个子系统都要有"离线可验证"的产物**：
   FAT 有 `fat_verify.py`，网络有串口 pcap 式日志，图形有 `shot.py` 截图。
   没有验证手段的功能等于没写。
3. **保持 freestanding**：不引入 libc/newlib，所有依赖自己实现或有界移植。
   这是这个项目最好的教学价值所在。

---

## 5. 本轮（v0.5）已完成的修复

| 问题 | 根因 | 处理 |
|---|---|---|
| 无法删除文件/目录 | FAT 层只有创建没有 unlink | `fat_unlink`（含 LFN 段标记 0xE5）+ `fs_remove` 递归 + 簇链回收 |
| 无复制/移动/查看 | 缺 API | `fat_copy` 按簇流式复制（无 RAM 上限）+ `fs_copy`/`fs_cat` |
| 长文件名被静默截断 | `fat_name83` 直接截 8.3，`document.txt` 变 `documen.t`，还会撞名 | 完整 VFAT LFN 读写：短名 `NAME~N.EXT` 自动去重，LFN 校验和正确 |
| `cd` 不带参数无效 | 空路径被当成"当前目录" | 空参数回到 `/` |
| `run` 路径拼接栈溢出 | `char p[160]` + 无界 `strcat_` | 有界 `path_cat()` |
| 编辑大文件后保存会截断 | 打开时静默 clamp 到 128 KiB | 超过编辑器视图直接拒绝打开，磁盘文件不受损 |
| `rm` 可删掉当前目录的祖先 | 无保护 | 路径前缀检查 |
| 内核栈只有 16 KiB | 递归删除/深调用链风险 | 提升到 64 KiB |
| `df` 簇大小显示 0K | 512 B 簇按 KiB 整除 | 按字节显示 |
| `dir` 列出 `.` / `..` 噪音 | 未过滤 | 列表隐藏，底层遍历仍保留 |
| 帮助文本过期（写"RAM 文件系统，512 字节上限"） | 文档未跟随实现 | README + `help` + `/appdevelop/API.TXT` 全部更新 |

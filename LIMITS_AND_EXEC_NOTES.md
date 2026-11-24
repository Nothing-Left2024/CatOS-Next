# CatOS 解除写盘 / 栈大小限制，并完善 CE 调用 CE（exec）——改造与实机验收记录

> 配套上一轮《GCC_CRASH_FIX_NOTES.md》（内置 gcc 崩溃修复）。本轮在已修复 gcc 崩溃的
> `CatOS-grub` 上完成三项内核侧改造：解除文件写盘 512 字节硬上限、解除 CE 程序 8 KiB
> 栈上限、补齐 `exec()` 跨程序调用的参数传递、嵌套调用与内存 / 栈 / 镜像 / argv 隔离，
> 并在 QEMU 实机逐项验收。

## 1. 需求与结论

| # | 需求 | 改造前 | 改造后 | 实机结论 |
|---|------|--------|--------|----------|
| 1 | 解除函数写盘限制 | `FS_DATA_MAX = 512`，`api->save()` 写出超过 512 字节即被内核拒绝 / 截断 | CE 程序、编辑器、内置编译器可向 FAT32 写出任意大小文件（磁盘簇链按需扩展） | `bigwrite.ce` 写出 8192 字节并回读大小一致，**OK** |
| 2 | 解除栈大小限制 | 每个 CE 程序固定 8 KiB 栈（`CE_STACK_SIZE = 8192`），深递归 / 大局部变量即溢出崩溃 | 主程序 128 KiB 栈；每层 `exec()` 子进程 64 KiB 栈 | `stacktest.ce` 3000 字节局部数组 + 800 层递归完成，**无栈溢出** |
| 3 | 完善 CE 调用其他 CE（exec） | 单层可跑；嵌套时堆泄漏 / 污染、argv 被内层覆盖、单层镜像缓冲被内层覆盖导致外层崩溃 | 镜像 / 堆 / argv / 内核上下文按层级保存恢复；堆快照回滚；多层镜像缓冲；失败路径完整清理 | 两层嵌套 `nestdemo → middle → add` 返回 142，argv 存活、堆隔离 **OK** |

本轮**未**放开（用户未要求，保持现状）：CE 镜像 256 KiB、bss 512 KiB、堆 512 KiB、
`CE_LOAD_BASE = 0x2000000`、内置编译器内部 `TOOL_MAX_*` 容量。

---

## 2. 解除写盘 512 字节限制

### 2.1 限制分布（改造前）

512 字节硬上限分散在内核三层：

- `include/fs.h`：`FS_DATA_MAX = 512`；`fs_entry_t.data` 是内嵌 `data[FS_DATA_MAX+1]`
  数组；`size` 为 `uint16_t`。
- `src/fs.c`：
  - `fs_write_text()`：先检查 `size > 512` 直接拒绝，并经全局 `g_ent.data` 中转；
    CE 的 `api->save()` 正映射到它——这是编译器 / 工具写出 >512 字节被拒的根因。
  - `fs_open_file()`：超过 512 字节截断，并用栈上 `tmp[513]` 中转。
  - `fs_append_line()` / `fs_delete_line()` 按 512 边界操作。
- `src/shell.c`：nano 编辑器 `ed_save()` 先查 `total > FS_DATA_MAX`；`ED_MAX_LINES = 64`；
  失败文案硬编码 "exceeds 512-byte file limit"。

磁盘层 `fat_write_file()` / `fat_read_file()` 本就支持多簇扩展、截断、覆盖与任意大小，
`fs_write_raw()` 是已有的无限制通道；瓶颈只在内核这层内存视图与检查。

### 2.2 改动清单

**`include/fs.h`**
- 新增 `FS_BUFFER_MAX = 128 KiB`（仅约束内核 nano 编辑器单次 RAM 视图）；
  `FS_DATA_MAX` 保留为它的别名，避免旧引用编译断裂。
- `fs_entry_t.size` 改为 `uint32_t`；`data` 由内嵌数组改为 `char *data` 指针。

**`src/fs.c`**
- 新增静态 `fs_buf[FS_BUFFER_MAX + 1]`；`fs_init()` / `fs_open_file()` 把
  `g_ent.data` 绑定到 `fs_buf`。
- `fs_open_file()` 去掉 512 截断与栈 `tmp` 中转；超过缓冲只截断**内存视图**，
  磁盘文件保持真实大小。
- `fs_append_line()` / `fs_delete_line()` 适配 `uint32_t` 长度。
- **`fs_write_text()` 整体改为直接委托 `fs_write_raw(path, data, size)`**，删除 512
  检查与 `g_ent` 中转；`fs_save()` 随 `uint32_t` 自动适配。

**`src/shell.c`**
- `ED_MAX_LINES` 64 → 256（列宽 79 不变，受屏幕宽度硬约束）。
- `ed_save()` 删除 512 检查，改为对 `FS_BUFFER_MAX` 兜底；失败文案改为
  "file too large for editor view or disk full"；行数提示 64 → 256。

### 2.3 边界说明

- CE 程序与内置编译器走 `api->save() → fs_write_text() → fs_write_raw()`，**没有固定
  大小上限**，文件大小只受 FAT32 卷容量与磁盘簇链限制。
- 仅 shell nano 编辑器的单次 RAM 视图受 128 KiB 约束（编辑器一次打开一个文件）；
  这是编辑器交互视图的内存限制，不影响 CE 程序写盘。

---

## 3. 解除 CE 程序 8 KiB 栈限制

### 3.1 改造前

`src/ce.c` 中 `CE_STACK_SIZE = 8192` + 静态 `ce_stack[8192]`；顶层 `ce_run` 用静态栈尾；
`api_exec` 每层从 512 KiB 内核堆 `api_alloc(8192)` 子栈，跑完 `api_free`。

### 3.2 改动（`src/ce.c`）

- `CE_MAIN_STACK_SIZE = 128 KiB`（顶层静态 `ce_stack`）。
- `CE_CHILD_STACK_SIZE = 64 KiB`（`exec()` 子进程从堆分配的栈）。
- `ce_run` 顶层栈顶按主栈尺寸；`api_exec` 子栈按子栈尺寸。

注释明确：这是充足的默认尺寸而非新的紧限制；512 KiB 堆容量同时刻约束嵌套层数。
子栈由堆分配，`exec()` 返回后即回收（见第 4 节堆回滚）。

---

## 4. 完善 CE 调用 CE（`exec()`）

### 4.1 改造前的缺陷

`exec()` 单层调用可跑，但存在四类问题，嵌套调用时暴露：

1. **堆泄漏 / 污染**：子进程 `alloc` 的块返回后未回收，累积占用 512 KiB 堆，并可能
   与后续分配互相踩踏。
2. **嵌套 argv 冲突**：全局 `ce_argbuf` / `ce_argv` 被内层 `ce_run_ex` 覆盖；外层
   `exec()` 返回后再读 `argv` 即错乱。
3. **参数上限过小**：`CE_ARGC_MAX = 16`、`CE_ARGBUF_MAX = 384`。
4. **单层镜像缓冲被内层覆盖（两层嵌套崩溃的根因）**：`ce_save` 是单层静态 768 KiB
   缓冲。外层 `api_exec` 先把调用者镜像备份进 `ce_save`；内层 `api_exec` 又把自己的
   调用者镜像备份进**同一个**缓冲，覆盖外层备份；内层返回恢复后，外层再用被污染的
   缓冲恢复，把外层内存覆盖成内层镜像，外层继续执行即崩溃。单层 `execdemo` 只有一层、
   不二次覆盖，所以一直正常，掩盖了该缺陷。

### 4.2 堆重构：first-fit 复用 + bump 水位 + 快照 / 回滚

原堆为 first-fit 单空闲链表。改造后（`src/ce.c`）：

- first-fit 复用空闲链表；找不到可复用块时从 bump 水位 `heap_top` 向上分配（带
  `HEAP_SIZE` 边界判断）。
- 新增 `heap_snap_t { free, top }`、`heap_snapshot()`、`heap_restore()`；
  `heap_init()` 置 `heap_free = 0, heap_top = 0`。
- `api_free()` 仍为链表头插（不合并，CE 程序规模下足够）。
- `heap_restore()`：把子进程在快照水位之上分配的块全部回收，重建一块覆盖
  `[s.top, HEAP_SIZE)` 的单一空闲块；快照水位以下父进程已持有的块保留。带防御性
  clamp（`s.top > HEAP_SIZE` 截断；剩余空间不足时 `size = 0`）。

### 4.3 argv 隔离与参数上限

- `CE_ARGC_MAX 16 → 32`、`CE_ARGBUF_MAX 384 → 2048`。
- `api_exec` 在 `ce_run_ex` 前后保存 / 恢复 argv 快照：局部 `saved_argbuf[CE_ARGBUF_MAX]`、
  `saved_argv[CE_ARGC_MAX]`，`memmove_` 整份拷贝，避免内层覆盖外层参数。

### 4.4 多层镜像缓冲（修复两层嵌套崩溃）

`ce_save` 改为按层级轮转的多层缓冲：

- `#define CE_NEST_MAX 4`；`static uint8_t ce_save[CE_NEST_MAX][CE_MAX_TOTAL]`；
  `static int ce_save_depth`；`ce_init()` 置 `ce_save_depth = 0`。
- `api_exec`：先检查 `d = ce_save_depth; if (d >= CE_NEST_MAX) return -1`；保存上下文 /
  堆快照 / argv 快照后 `ce_save_depth++`，镜像存入 `ce_save[d]`；子栈分配失败路径同样
  执行 `heap_restore`、argv 恢复、`ce_save_depth--`、上下文恢复后返回 -1；成功路径
  `ce_run_ex` → `api_free(stk)` → `heap_restore` → 从 `ce_save[d]` 恢复镜像 → argv 恢复
  → `ce_save_depth--` → 恢复上下文，返回子进程退出码。
- 容量边界统一用 `sizeof(ce_save[0])`。

### 4.5 `api_exec` 保存 / 恢复清单

围绕子进程执行，`api_exec` 保存并在返回时恢复：

| 状态 | 保存位置 | 恢复时机 |
|------|----------|----------|
| 调用者镜像 + bss（`CE_LOAD_BASE`） | 当前层级 `ce_save[d]` | 子进程返回、堆回滚之后 |
| 堆空闲链表头 + bump 水位 | `heap_snap_t` | 子进程返回后 `heap_restore` |
| 命令行 `ce_argbuf` / `ce_argv` | 局部 `saved_argbuf` / `saved_argv` | 镜像恢复之后 |
| 内核 ESP `ce_kernel_sp`、返回点 `ce_ret_target` | 局部 `saved_sp` / `saved_ret` | 所有恢复之后 |

子进程自己的栈由 `api_alloc(CE_CHILD_STACK_SIZE)` 分配，返回时 `api_free`，再由堆回滚
兜底回收。文件缺失 / 格式错误时 `ce_run_ex` 返回 -1，镜像未被覆盖，恢复路径同样安全。

### 4.6 内存校核

- 内核 VMA 从 `0x1000000`（16 MiB）起，`CE_LOAD_BASE = 0x2000000`（32 MiB），
  BSS 必须落在 32 MiB 之前。
- 4 层 × 768 KiB = 3 MiB 静态镜像缓冲，外加 128 KiB 主栈；重建后 `kernel.bin`
  8,789,788 字节（`0x861f1c`，约 8.38 MiB），结束地址 `0x1861f1c < 0x2000000`，
  安全余量约 7.62 MiB。

### 4.7 配套示例程序（`extapp/`）

- `middle.c`：中间层，`exec("/bin/add.ce")` 转发自己收到的两个参数，返回 add 结果 +100
  （`nestdemo → middle → add` 两层链路）。
- `nestdemo.c`：依次验证
  ① 两层嵌套 `middle 30 12` 期望 142（add 42 + 100）；
  ② 单层 `add 100 250` 期望 350；
  ③ 缺失文件期望 -1；
  ④ `exec()` 后外层 `argc / argv[0]` 仍正确；
  ⑤ 堆隔离（分配 16 字节哨兵填 `0xAA+i`，子进程运行后回读校验未被破坏）；
  返回 0。
- `bigwrite.c`：分配 8192 字节填充模式，`save("/bigfile.dat", buf, 8192)`，`fsize`
  回读比对，相等打印 OK 返回 0，否则 FAIL 返回 1。
- `stacktest.c`：主帧 3000 字节局部数组填充求和 + `recurse(800)` 每帧 64 字节局部缓冲
  深递归，完成后打印 "OK (no stack overflow)"。

> 注：`stacktest.c` 最初用 20000 字节单帧，触发 MinGW 栈探测 `__chkstk_ms` 未定义引用
> （单帧超过一页 4096 才触发）；已改为单帧 3000 字节（< 一页，不触发探测），大栈用量由
> 800 层递归累积。

构建登记：`build.sh` CE 编译列表与 `build/gen_builtin.py` FILES 追加上述程序；当前内置
共 **17 条**记录：12 个应用 + nasm/gcc/ld 三条（指向共用 `tool.ce`）+ 2 个开发文档
（`API.TXT`、`CEFORMAT.TXT`）。

---

## 5. 文档同步

- `extapp/docs/API.txt`：`save` 描述去掉 512；`exec` 段补嵌套 / 隔离 / 31 参数 /
  2048 字节；Limits 段重写（写盘无固定上限、编辑器 RAM 视图 128 KiB；堆 512 KiB 且子
  进程块返回即回收；栈主 128 KiB / 子 64 KiB）；内置清单追加 middle / nestdemo /
  bigwrite / stacktest。
- `extapp/docs/CEFORMAT.txt`：栈描述由 8 KiB 改为主 128 KiB / 子 64 KiB。
- `include/ce.h`、`extapp/ce_abi.h`：`exec` 注释补全隔离语义。

---

## 6. QEMU 实机验收记录

构建：`sh build.sh`；`fs.c / ce.c / shell.c` 三个改动文件零警告零错误，仅既有
`net.c` 三条警告（unused variable `cls`、两条 address-of-packed-member）。
实机画面经 monitor `pmemsave 0xb8000 4000` 整屏保存后本地渲染（`screen.py` 分块读取会产生
列错位伪影，不代表真实画面）。

### 6.1 exec 单层与参数 / 退出码

| 命令 | 实测结果 | 期望 |
|------|----------|------|
| `run /bin/add.ce 30 12` | `[exit code: 42]` | 42 |
| `run /bin/add.ce 100 250` | `[exit code: 350]` | 350 |
| `run /bin/middle.ce 30 12` | `[exit code: 142]` | 142（42 + 100） |
| `run /bin/execdemo.ce` | add 30 12 → **42**；add 100 250 → **350**；calc 7*6 打印 42 退出 **0**；缺失文件 → **-1**；程序自身 `[exit code: 7]` | 42 / 350 / 0 / -1 / 7 |

### 6.2 两层嵌套隔离（`nestdemo`）

`run /bin/nestdemo.ce` 整屏输出：

```
== nested exec demo: two levels, args, exit codes, isolation ==
1) middle.ce 30 12 (middle -> add.ce) ...
   exit code = 142  (expect 142)
2) add.ce 100 250 ...
   exit code = 350  (expect 350)
3) nope.ce (missing) ...
   exit code = -1  (expect -1)
4) caller argv after execs: argc = 1  argv[0] = /bin/nestdemo.ce
5) heap guard block preserved after child: OK
nested exec demo done
catos:/$
```

- 两层链路 `nestdemo → middle → add` 连通，142 正确；
- `exec()` 后外层 `argc = 1`、`argv[0] = /bin/nestdemo.ce`（argv 存活，未被内层覆盖）；
- 堆哨兵块子进程运行后未被破坏（堆隔离 OK）；
- 程序完整跑完回到提示符，QEMU 未崩溃。

### 6.3 写大文件（解除 512 限制）

`run /bin/bigwrite.ce`：

```
bigwrite: wrote 8192 bytes, file size = 8192  OK
```

8192 字节写出成功，回读大小与写入一致。

### 6.4 深栈（解除 8 KiB 限制）

`run /bin/stacktest.ce`：

```
stacktest: 3000-byte local array sum = 1092
stacktest: recursion depth 800 done, value = 144
stacktest: OK (no stack overflow)
catos:/$
```

3000 字节局部数组 + 800 层递归（每帧 64 字节局部缓冲，累积约 70 KiB 栈）完成，
旧 8 KiB 栈在该深度必然溢出停机；改造后正常回到提示符。

### 6.5 内置工具链全链回归（确认未回退上一轮 gcc 修复）

| 命令 | 实测输出 |
|------|----------|
| `gcc demo.c demo.asm` | `gcc: wrote demo.asm (384 bytes)` |
| `nasm demo.asm demo.o` | `nasm: wrote demo.o (75 code bytes, 3 syms, 2 relocs)` |
| `ld demo.o demo.ce` | `ld: wrote demo.ce (79 bytes, bss 0)` |
| `run demo.ce` | 输出 **42**，回到提示符 |

批量案例 `gcc N.c N.asm`（N = 1…6）在新镜像上复跑，结果与上一轮 v9 留档逐行一致，
全程 QEMU 存活、无崩溃停机：

| 案例 | 结果 |
|------|------|
| `1.c → 1.asm` | `gcc: wrote 1.asm (471 bytes)` |
| `2.c → 2.asm` | `gcc: wrote 2.asm (251 bytes)` |
| `3.c / 4.c / 5.c / 6.c` | `tool: bad expression`，`[exit code: 1]`（源码含编译器尚未支持的表达式，受控报错退出，非崩溃；与 v9 留档相同） |

留档：`build/guest_batch_v10.txt`。

### 6.6 最终构建产物

- `build/kernel.bin` — 8,789,788 字节
- `catos.iso` — 19,515,392 字节
- `extapp/bin/` — 16 个 `.ce` 文件（12 应用 + `tool.ce` 本体与 nasm/gcc/ld 三个副本）；
  内置清单 17 条记录 = 15 条 `.ce` 路径 + 2 个开发文档。

---

## 7. 本轮未处理的已知边界（不在本次需求内）

- `common.c obj_add_sym` 满表返回 `0xFFFFFFFF` 未校验；`ld.c` 重定位符号索引未校验
  `< o->nsym`；`ggcc.c cc_add` 满表返回 `~0xFFFFFFFF`；`gen_primary` 非内置调用实参
  无上限；gcc 写盘失败文案硬编码 `.s`；bss VMA 与加载器清零区约 16 字节对齐空洞
  （靠 memset 自清兜底）。
- `CE_NEST_MAX = 4`：超过 4 层并发嵌套时 `exec()` 返回 -1；当前示例最深两层，够用。
- 内置编译器内部容量（`TOOL_MAX_SRC / CODE / SYM / REL`）本轮未放大。


---

## 11. 0.19：窗口管理器审查 —— 修 3 个真 bug，补 Win95 交互

用户要求「完善桌面、检查 bug、测试 GUI 程序，至少达到 Win95 标准」。
先让子代理通读 `src/cde.c` / `dmain.c` / 各窗口程序做代码审查，再逐项修。

### 11.1 修掉的三个真 bug

1. **关窗时的空指针崩溃（critical）**：`cde_win_close()` 清了 `drag_win` 和
   `focus_widget`，却漏了 `press_widget` / `scroll_drag`。如果程序在
   `MOUSE_DOWN` 回调里把自己关掉，松开鼠标时 `cde_poll_event()` 的 release 分支
   找到的是已死控件（`kind==0`），`win_by_id()` 返回 NULL 后传给 `win_cx()` →
  内核崩溃。修法：关窗时清掉这两个锁存器；release/scroll-drag 分支再加
   `wd->kind` 与 `win_by_id()!=NULL` 双重防御。
2. **关窗/最小化后打字丢失（major）**：`focus_topmost()` 只置 `w->focused`，
   不像 `cde_win_focus()` 那样把 edit 控件设为焦点。关掉当前窗口后，下一个
   终端虽然高亮，但打字没反应，必须再点一下输入框。抽 `autofocus_edit()` 给
   两条路径共用，优先选 edit 控件（终端的输出 list 先创建，取第一个会吃方向键）。
3. **任务栏按钮倒挂缺失（major）**：`paint_taskbar()` 用「剩余窗口数」分摊
   宽度并 `if (bw<24) continue`。因为计数逐次递减，靠后的窗口反而分到宽按钮，
   靠前的（含最小化的）一个按钮都没有，无法从任务栏恢复。改成等宽按钮、
   下限 18px，保证每个窗口都可达。

### 11.2 补齐的 Win95 交互

- **双击标题栏切换最大化/还原**（50 tick，与文件管理器双击一致）。触发后
  `last_title_win` / `last_title_t` 一起失效——留着时间戳会让一次长按/连击
  在一个手势里反复 toggle（实测探针序列 `MRRRMRRR...` 就是这个症状）。
- **最大化窗口禁止拖动/缩放**：Win95 里最大化窗口没有 move/resize grip。
- **最大化还原的原子性**：`win_realloc()` 成功后再清 `maximized`，内存不足时
  保持最大化状态可重试，不留半还原窗口。

### 11.3 有意不做（高风险，避免引入 bug）

- Alt+Tab 全局切换：guest 与桌面两进程共享 CDE 状态，输入归属刚在 0.18 修好；
  动焦点/输入路由容易回归。
- Esc 语义：现在无菜单时 Esc 退出桌面，是唯一的键盘关机途径；Win95 里 Esc
  只关菜单/对话框，但改动会牵动桌面事件循环与 `poweroff()`，本轮不碰。

### 11.4 验证

- 新增 `build/wm2_test.py`：Start→终端，最小化→任务栏恢复→单击最大化→还原→
  双击最大化→双击还原→拖动越界→抓回→关闭，每步 screendump。
  截图 `w2_minimized`（窗口消失）、`w3_restored`（恢复）、`w4_maximized`、
  `w5_restored2`、`w6_dbl_max`（双击最大化）、`w7_dbl_restore`（双击还原）
  均符合预期；串口无 `[exc]`/`[kill]`。
- `build/guest_test.py` 回归：gfxdemo / cde_demo 缩放、widget 点击、关窗恢复
  全部通过，串口无 fault。
- `build/desk_full.py`：文件管理器、编辑器保存、终端 cat、任务栏 6 项 PASS。
  关机步骤后脚本 `read_screen` 报连接拒绝——`poweroff()` 经 ACPI 端口让 QEMU
  直接退出、monitor 随之关闭，是脚本对该步骤的时序假设问题，非产品 bug。
�单 API（API 2.12）：

```
CDE_EVT_RCLICK       右键按下：widget = 指针下的控件，tag = 窗口 id（-1 = 桌面），
                     index = 桌面图标序号，key = 列表行号
CDE_EVT_POPUP_CLOSE  菜单关闭：index = 1 选中了某项 / 0 被取消
cde_popup_start(x,y) / cde_popup_item(label,tag,flags) / cde_popup_show()
```

弹出菜单由内核**最后绘制**（在窗口、任务栏、开始菜单之上），所以不会被打开它的
客户区裁掉；命中测试在 `cde_poll_event()` 里**先于**任何窗口/控件进行，点空白处
只关闭菜单。键盘同样可用：↑↓ 选择、Enter 确认、Esc 取消、字母加速键。

桌面上的三个菜单：

| 位置 | 菜单项 |
|---|---|
| 桌面空白 | My Computer / Terminal / Editor / Settings… / Home folder / Shut Down… |
| 文件管理器（行上） | Open / Run in Terminal·Window（.ce 才有）/ Edit（文本）/ Rename… / Delete / New Folder / Refresh / Up |
| 文件管理器（空白） | New Folder / New File / Refresh / Up / Home |
| 终端、编辑器 | Clear·Commands·Close / Save·Save As·Close |

标签分段：`100..199` 开始菜单、`300..499` 上下文菜单、`500+` 窗口菜单。
弹出菜单若复用窗口菜单的标签，`CDE_EVT_MENU` 的 `widget` 是 `-1`，桌面外壳据此
把事件路由回“打开菜单的那个会话”。

---

## 4. 双击运行程序

### 程序类型存在 .ce 头里

`mkce.py` 原来写死 `entry = 0`。现在 `entry` 的高 8 位存**程序类型**，
低 24 位仍然必须是 0（加载器检查 `entry & 0xFFFFFF == 0`）：

- `0` = 控制台程序；
- `1` = 图形程序（调用了 `cde_enter`）。

`build_ce.sh` 用 `grep -q cde_enter "$SRC"` 自动判断，`build_desktop.sh` 固定写 1，
所以**不用维护任何名单**（原来 shell 里那份 `gui_unsafe_prog()` 硬编码列表已删除）。
内核侧新增 `fs_ce_kind(path)`，读文件头 20 字节返回 0/1/-1。

> 踩坑：`proc_spawn()` 里 `user_entry = USER_BASE + h->entry`。kind 塞进高字节后
> 忘了掩码，入口直接变成 `0x03000000`，一启动就 `vec=14 eip=0x03000000`。
> 现在写成 `USER_BASE + (h->entry & 0x00FFFFFF)`。

### 控制台程序 → 终端窗口

`term_open_app(path)`：以程序所在目录为 cwd 开一个终端窗口，标题改成
`Run: hello.ce`，先把命令行回显进去，然后 `sys_shell(cwd, "run <path>")`。
`sys_shell` 把 `vga_write` 重定向到缓冲区，所以程序的输出（包括 shell 打印的
`[exit code: N]`）会一行行填进窗口。程序在**独立进程**里跑，崩了只死它自己。
窗口在程序结束后仍然是一个可用的 shell。

### 图形程序 → 窗口（guest 模式）

320x200 的桌面上没法再嵌一个 320x200 的桌面，于是让**内核**托管：

```
int host = cde_guest_begin(318, 167, "snake.ce");   // 建宿主窗口 + 320x200 私有画布
api->sys_shell(cwd, "run /path/snake.ce", ...);     // 程序照常跑，独立进程
cde_guest_end();                                   // 收掉宿主窗口 + 程序建的所有窗口
```

guest 模式下：

- `cde_enter()` 不再重置桌面——它只是把绘图目标换成那块私有画布（`gfx_set_base`），
  所以**宿主桌面、窗口、控件全都还在**；
- `cde_exit()` 变成空操作（收尾由宿主做）；
- 程序 `cde_win_create` 出来的窗口带 `guest` 标记，正常叠在桌面上，`cde_guest_end`
  一次性回收；
- `cde_desk_icon / cde_start_item` 在 guest 模式被忽略，程序抢不走任务栏；
- 每帧 `compose()` 先把私有画布 blit 进宿主窗口客户区（按 1:1 裁剪，
  `gfx_scale=2` 时按像素放大），滚轮平移（内核侧处理，因为 guest 运行时桌面被阻塞、
  拿不到事件）。

宿主窗口 318x167 是整个工作区能放下的最大值，所以程序画面右下角会被裁掉一点；
滚轮可以上下平移看全。

> 踩坑：`compose()` 必须画在**屏幕**上而不是私有画布上，否则桌面的合成结果会被
> 写进 guest 的画布。为此 `gfx.c` 增加了 `gfx_set_base()`：`gfx_end_target()`
> 恢复的是“基准目标”，CDE 在 guest 模式下把基准设成画布，只在合成/光标时临时切回屏幕。

### 这一轮踩到的三个真 bug（都已修）

1. **`fs_rename()` 释放了还在用的簇。** 第一版创建新条目后直接 `fat_unlink(旧名)`，
   而旧条目和新条目指向同一条簇链——`fat_unlink` 会把这条链标记为空闲，
   于是“改名后的文件”指向了空闲簇，下一次写文件就会占用这些簇，
   把**另一个毫不相干的文件**写坏（实测表现为 `snake.ce` 突然 `rc=-7` 魔数不对）。
   现在新增 `fat_unlink_keep()`：只删目录项、不动簇链；`fat_create()` 额外分配的
   那个簇也会释放，不再泄漏。

2. **`format` 造不出能挂载的卷。** `fat_mkfs()` 里 `vol_total` 只做了比较没有赋值，
   分区大小下溢成 `0xFFFFFFFF`，于是簇大小被“优化”成 4 MiB —— 4 GiB 盘只有 1024 个簇，
   FAT32 根本不允许，格式化完就挂不上。改成 `vol_total = block_total_sectors()`。

3. **guest 窗口一直没有画面。** 程序用裸 `gfx_*` 画图、自己从不调用 `cde_redraw()`
   （snake 就是），而 `compose()` 只在 `screen_dirty` 时才跑 —— 于是窗口一直是
   `cde_guest_begin()` 填的灰色底。现在 guest 模式下每次 `cde_poll_event()` 都强制合成。

另外 `gui_unsafe_prog()`（判断“这个程序会不会顶掉桌面”）原来把参数一律当成
“当前目录下的裸名字”并加 `.ce`，于是 `run /bin/snake.ce` 被拼成
`/home/user//bin/snake.ce.ce`、判定失败、直接全屏启动。现在支持裸名 / 带扩展名 / 绝对路径。

---

## 5. 验收（QEMU 11.1，`-display none` + monitor `screendump`）

| 场景 | 结果 |
|---|---|
| 启动 `desktop` | 壁纸 + 4 图标 + 任务栏 + 时钟，光标正常 |
| 双击 My Computer | 窗口打开，列表 4 项，状态栏显示路径与条目数 |
| 右键列表行 | 弹出菜单（Open/Edit/Rename/Delete/New/Refresh/Up），悬停高亮 |
| Rename… → 输入 `z.txt` → Enter | 状态栏 `Renamed`，列表刷新为新名字；shell `ls` 一致 |
| 双击 `hello.ce` | 出现 `Run: hello.ce` 终端窗口，输出与 `[exit code: 0]` 都在窗口里 |
| 双击 `snake.ce` | 出现 `snake.ce` 窗口，游戏在自己的画面里跑，任务栏两个按钮 |
| 开始菜单 → Settings | 五组单选按钮，点击立即生效 |

`guitest.py` / `uitest.py` 是这轮加的测试脚本：用 QEMU monitor 的 `screendump`
取 320x200 画面（转 PNG）、`mouse_move`/`mouse_button` 点鼠标、`sendkey` 打字。
鼠标位移是相对量，所以 `pos(x,y)` 先往左上角“撞墙”归零再走绝对坐标，
否则会越来越偏。

---

## 6. 0.16：命令不再卡死桌面，窗口画面跟着缩放

0.15 里"双击运行程序"是能用的，但它建立在 `sys_shell()` 之上——那个调用会在
**调用者的栈上**把命令跑完。于是三个问题一起冒出来：

1. `run calc.ce` 之后桌面完全冻结。calc 用 `api->readline()` 等输入，而能给它
   键盘事件的正是被冻结的桌面，两边互等。
2. `ps` / `ping` / `format` 这类命令也一样：命令跑多久，任务栏、鼠标、重绘就停多久。
3. 图形程序（`snake.ce`）虽然开了窗口，但画面是 320x200 的 1:1 裁剪——窗口客户区
   只有 318x167，右下角被切掉，只能用滚轮平移。

### 6.1 内核：作业（job）层

新增 `src/job.c` / `include/job.h`，一个作业就是"一个进程 + 两条管道"：

| 部分 | 作用 |
|---|---|
| `out[8192]` | 程序 `api_write()` / `api_putc()` / `print_int()` 的输出被截到这里 |
| `in[1024]` | 窗口里打的字，程序通过 `api_readline()` 从这里取（阻塞在**它自己**的进程里） |
| `pid` | 由 `proc_spawn()` 创建，`proc_peek()` 非阻塞查僵尸状态 |

`api_write()` 改成先问 `job_write_out()`：当前进程若属于某个作业，字节进管道，
否则才走 `vga_write()`。`api_readline()` 同理走 `job_read_line()`：
队列空时 `sti; hlt; cli` 睡到下一个 PIT tick——**睡的是程序自己**，桌面照常跑。

`proc.c` 新增两个小接口，因为 `proc_wait()` 不能用在窗口里：

```c
int  proc_peek(int pid, int *code);   /* 0 运行 / 1 僵尸 / -1 没了 */
void proc_reap_pid(int pid);          /* 回收僵尸 */
```

### 6.2 CE API 2.13

```c
int  cde_job_start(cwd, path, args);   /* 跑一个 .ce，返回 job id */
int  cde_job_shell(cwd, cmdline);      /* 跑一条 shell 命令（见 sh.ce） */
int  cde_job_read(job, buf, cap);      /* 非阻塞取输出 */
int  cde_job_write(job, buf, n);       /* 送给程序 stdin */
int  cde_job_state(job);               /* 0 运行 / 1 结束 / -1 无效 */
int  cde_job_exit(job);                /* 结束后的退出码 */
void cde_job_close(job);               /* 杀掉 + 释放槽位 */
```

`/bin/sh.ce` 是这套东西的另一半：它只有四行有效代码——把自己收到的命令行交给
`api->sys_shell()`，再把捕获到的文本 `api->write()` 出去。因为它在**自己的进程**
里阻塞，窗口只负责轮询。`ps`、`ping`、`format`、`uname`、`kill` 因此和文本控制台
完全同源，同时不阻塞桌面。`api_sys_shell()` 里加了一个 `sys_shell_busy` 自旋锁：
捕获缓冲是全局的，两个终端同时跑命令时必须串行。

### 6.3 桌面侧

- `app_t` 多出 `job / job_stdin / jrow[96] / jrow_n`：每个终端记住自己的作业，
  并缓存**半行输出**（读取边界可能落在一行中间，直接 `term_put` 会把行切断）。
- `term_pump()` 在主循环里每轮调用一次：把新输出灌进窗口、结束的作业打印
  `[exit code: N]` 并释放槽位。作业运行期间，输入框里的内容变成程序 stdin。
- `guest_run()` 改用 `cde_job_start()`，`guest_job` 由 `guest_pump()` 观察。
  guest 运行期间桌面**不碰** CDE 状态（窗口表、事件队列、画面都是共享的，两个
  进程同时动会撕裂），只等它结束。窗口拖动/缩放由 guest 自己的
  `cde_poll_event()` 处理，所以运行中照样能移动和拉伸。
- 空闲时 `api->delay(8)` 睡一个 tick，把 CPU 让给作业进程；死循环程序
  （`spin.ce`）运行时开始菜单依然能弹出。

### 6.4 缩放

`guest_paint()` 从"1:1 拷贝 + 视口偏移"改成"按窗口客户区缩放"：

```c
sy = (y * GFX_H) / ch;      sx = (x * GFX_W) / cw;   /* 最近邻 */
```

320x200 的程序画面现在**整体**显示在窗口里，窗口被拉成任意大小都跟着变；
`cde_guest_pan()` 保留在 ABI 里但已经是空操作（没有可滚动的部分了）。

### 这一轮踩到的两个真 bug

1. **`print_int()` 的输出进不了窗口。** `api_print_int()`/`api_print_hex()`/
   `api_putc()` 当年直接调 `vga_putc()`，绕过了新的 `api_write()` 重定向。
   表现是 calc 收到 `42 - 7` 后窗口里什么都没有（35 写进了看不见的文本缓冲）。
   现在三个原语都走 `api_write()`。
2. **终端里 `run xxx.ce` 不判断程序类型。** 0.15 里那个判断在 `term_dispatch`
   分支上，改成 job 之后 `term_run_line()` 直接 `cde_job_start()`，于是
   `run snake.ce` 变成"在终端里跑 GUI 程序"——snake 调 `cde_enter()` 时没有宿主
   表面，直接把整屏接管了。现在 `term_run_line()` 先看 `.ce` 头的 kind，
   图形程序交给 `run_ce_path()` 开窗口。

---

## 7. 验收（0.16，交付 ISO + QEMU 11.1）

| 场景 | 结果 |
|---|---|
| 终端 `run calc.ce` → `42 - 7` | 窗口内提示符、输入回显、`35` 全部正常，桌面全程可点 |
| 继续 `6 * 7` / `quit` | `[exit code: 0]`，输入框恢复成 shell，可继续 `ls` |
| `ps` | 经 `sh.ce` 输出进程表：pid 1 `desktop.ce`、pid 2 `sh.ce` |
| `uname` | `CatOS 0.13 / CDE 0.13 / cmd`，走真 shell |
| `run spin.ce`（死循环） | 终端显示占位提示，开始菜单仍能打开、文件管理器仍能点 |
| 双击 `hello.ce` | `Run: hello.ce` 窗口，输出 + `[exit code: 0]` |
| 双击 `snake.ce` | 窗口内完整 320x200 画面（缩放），Esc 退出后桌面原样恢复 |
| 拖动 guest 窗口右下角缩小 | 画面跟着缩小重排，不裁剪、不留黑边 |
| 拖动 guest 标题栏 | 窗口移动，下面的终端窗口重新露出 |

---

## 8. 仍然是边界的地方

- guest 运行期间桌面自己的事件循环停摆（CDE 状态是两个进程共享的，没有锁）。
  窗口能拖能缩放，靠的是 guest 进程自己的 poll；任务栏按钮、开始菜单这时不响应。
- 一个终端同时只能跑一个作业；想并行跑两个就开两个终端窗口（`JOB_MAX = 4`）。
- 作业输出缓冲 8 KiB，超出部分丢弃（不阻塞程序），`ls /` 这种会截尾。
- 重命名不支持跨目录移动（对话框只改名字），跨目录请用 `mv`。
- 弹出菜单没有子菜单、没有图标。

---

## 9. 0.17：GUI 缩放的三个真 bug + 配置自动保存

### 9.1 `cde_button`/`cde_list` 等桌面级控件全部创建失败

`widget_new()` 里 `if (win && !win_by_id(win)) return 0;` —— `win == -1` 表示“桌面级”，
但在 C 里 `-1` 为真，于是 `win_by_id(-1)` 返回 NULL，**所有 `win=-1` 的控件被静默拒绝创建**。
cde_demo 的按钮、列表、进度条正是桌面级控件，所以 0.16 里它进了 guest 窗口却一片空白，
看起来像“没缩放”。改成 `if (win >= 0 && !win_by_id(win))` 后控件正常出现。

### 9.2 guest 表面按逻辑像素分配，却被按设备像素写入

SVGA 下 `gfx_scale()==2`，`gfx_set_base(guest_fb, 320, 200)` 会把所有坐标乘 2，
实际需要 `640*400 = 256 KiB`。原来只 `kmalloc(320*200) = 64 KiB`，越界 192 KiB 踩坏堆，
后面的窗口创建随机失败。现在按 `GFX_W*scale * GFX_H*scale` 分配并清零，
`guest_paint()` 读源时也用设备像素 pitch（`GFX_W*scale`）。

### 9.3 guest 的控件画到了屏幕坐标，没进宿主窗口

`compose()` 原来只把裸 `gfx_*` 画面缩放进 host 窗口，而 guest 用 CDE API 建的
按钮/列表是按 guest 的 320x200 坐标直接画到**屏幕**上的。现在 compose 分两遍：
先把所有 `guest` 标记的小部件/窗口画进 guest 表面（临时 `gfx_set_base`），
再把整块表面缩放 blit 进 host 窗口；host 的桌面/任务栏单独画。指针命中也做逆映射：
点在 host 客户区时换算成 guest 坐标，并在命中测试里临时跳过 host 窗口和 guest 窗口。

### 9.4 `sh.c` 注释触发的 kind 误判

`build_ce.sh` 原来用 `grep -q "cde_enter"` 判断源码是否 GUI；`sh.c` 的注释
“a GUI program that calls cde_enter” 命中，把控制台程序 sh.ce 标成 kind=1。
改成只匹配真正的调用 `(^|[^A-Za-z0-9_])cde_enter[[:space:]]*\\(`，
重建后 `sh/hello/calc` 的 kind=0、`snake/cde_demo/gfxdemo/win_demo/desktop` 的 kind=1。

### 9.5 配置自动保存

0.16 的设置只在 File/Save 时写 `~/.cdeconf`，用户改完直接关窗/退出就丢失。
现在 `set_click()` 每次改动后立刻 `cfg_save()`（分辨率切换失败时提前返回不写），
File/Save 保留为手动确认。实测：点 Blue → `cat ~/.cdeconf` 得 `wall=1` →
下次启动 desktop 壁纸为蓝色。


---

## 10. 0.18：图形程序窗口化后键盘跟随高亮窗口

### 10.1 根因

guest 模式和桌面分别在两个进程里，却共用内核同一份 CDE 状态。原来只看
「guest 进程还活着」决定谁处理输入，而且 guest 期间桌面的事件循环整个停摆：

- 点任务栏把终端切到高亮后，方向键仍被 snake 吃掉（guest 在收键）；
- 终端根本收不到 `↑` 历史，普通字符也进不了输入行；
- guest 没退出前，桌面的任务栏/菜单一律不响应。

### 10.2 修法

- `cde_guest_begin()` 记下宿主进程的 PID；`cde_poll_event()` 按 PID 区分调用方，
  再按 `wins[guest_host].focused`（或 guest 自建窗口的 focused）决定输入归属：
  **高亮属于哪边，哪边才 poll 输入**，另一边直接返回 0。
- 桌面主循环不再 `continue` 空转，guest 运行时照常轮询退出状态；仅当 guest
  高亮时跳过 `term_pump()` 和 CDE 控件写入，避免两个进程同时改共享窗口表。
- guest 高亮时点击其它窗口的**标题栏**也可以切焦点（只处理边框，不碰对方客户区
  控件）；切过去后下一帧输入自动归桌面。任务栏按钮原本就能切焦点。
- `cde_win_focus()` 在焦点控件为空时，优先把该窗口的 **edit 控件**设为焦点。
  终端的输出 list 比输入行先创建，若取「第一个控件」会把 `↑` 送给列表而输入
  行毫无反应——这是过程中实测抓到的一个回归。
- 新 API 2.15 `cde_guest_owns_input()`（追加在 API 表末尾，不影响旧偏移），
  三份头文件同步：`include/ce.h`、`extapp/ce_abi.h`、`src/ce.c`。

### 10.3 验证

- `build/guest_test.py`：gfxdemo / cde_demo 的画面完整缩放进窗口，窗口按钮、
  widget 点击、关闭窗口后终端恢复、串口无 fault。
- `build/guest_kbd_probe.py`：snake 高亮时方向键生效；点任务栏或点终端标题栏
  切焦点后，`↑` 从终端历史里调出 `/bin/snake.ce`，字符也能进输入行。

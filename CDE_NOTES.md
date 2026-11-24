
---

## 18. 窗口左出屏黑带：图形原语裁剪符号错误

### 18.1 现象

窗口拖到屏幕左侧之外（v0.14 起允许出屏，仅保留一条标题栏在屏内）时，
屏幕左边留下一整条黑带，里面残留桌面图标，窗口自身的边框/客户区向右错位。

### 18.2 根因

`src/gfx.c` 的三个绘图原语在坐标越过目标左/上边界时，裁剪量写成了**加**：

```c
if (x < clip_x0) { w += clip_x0 - x; x = clip_x0; }   /* 错 */
```

窗口完全在屏内时 `x < clip_x0` 永不成立，所以这个错误潜伏了很久；
v0.14 允许窗口出屏后首次被触发：负数 x 使 `w` 被**放大** |x| 像素，
于是窗口的阴影、`gfx_rect` 边框、客户区白底从 x=0 起一路多画到屏幕右侧，
把桌面涂黑并造成内容偏移。

同文件的 `px_run()` 与 `gfx_blit()` 用的都是正确的 `w -= clip_x0 - x`，
这三条是唯一的漏网之鱼。

### 18.3 修复

`gfx_hline()`、`gfx_vline()`、`gfx_fill_rect()` 三处的 `+=` 全部改为 `-=`，
使裁掉的列/行真正从宽度/高度里扣减，与其他原语一致。

### 18.4 验收

`SKIP_TOOL=1 sh build.sh kernel` 编译通过、零 warning；重新打包
`catos.iso` 20,793,344 B。修复后窗口左出屏时仅可见部分被绘制，
不再向右侧蔓延覆盖桌面。
ad()+cfg_apply()`。

**多窗口**：`extapp/desktop.c` 把原来的单实例全局状态改为 `app_t` 会话数组
（8 槽），历史全局名通过宏重定向到 `cur` 会话；`open_*` 每次分配新会话、
级联偏移窗口；事件按 widget/window id 路由到对应会话。窗口菜单事件改为在
`ev.widget` 携带窗口 id，Start 菜单仍用 -1（按 tag<500 区分）。
`CDE_MAX_WINS` 6→8，`CDE_MAX_WIDGETS` 40→56。

### 17.3 API 表同步（顺序敏感）

API 2.11 追加到 3 处且顺序一致：`include/ce.h`、`extapp/ce_abi.h` 的结构体尾部，
`src/ce.c` 的 `ce_api` 初始化表（含 `api_*` 包装）。新增 `cde_set_checked` 供
单选组互斥勾选。`extapp/cde.h` 补 `CDE_EVT_WHEEL`、折叠常量与内联包装。

### 17.4 验收

`SKIP_TOOL=1 sh build.sh kernel` 零 warning，`catos.iso` 20,793,344 B。QEMU 实测：

- 串口：`[mouse] IntelliMouse wheel detected (4-byte packets)` ✓
- Start 菜单连开 My Computer / Terminal / Editor，三个窗口并存、任务栏三个按钮 ✓
- Settings 窗口五组控件全部可见；点击滚轮 "6" → 单选标记移动、状态栏显示
  "wheel rows updated"，证明点击→内核偏好写入链路通 ✓
- 壁纸色跨重启保留（`.cdeconf` 持久化）✓
- `640x400` 在纯 VGA 下被拒绝并提示 "needs SVGA"（符合预期）✓
（QEMU vmsvga 只支持 32bpp） |
| 颜色只有 1/4 亮度 | 8bpp 下 VMware 把 VGA DAC 的调色板当 **8bit** 分量读，我们写的是 6bit 值 | `load_dac_palette()` 写 8bit 等值（`v*255/63`）；VGA DAC 只取低 6 位，所以 VGA 路径同时保持正确 |
| 绘制原语写死 320 步长 | 帧缓冲可能带 padding | 加 `pitch`，`gfx_clear/pixel/hline/vline/fill_rect` 全部按 `pitch` 走；字体快照固定用 `vga_fb`（0xA0000） |
| 退出图形模式回到文本 | SVGA 模式下 VGA 寄存器没被改过，但帧缓冲写坏了 plane 2 字库 | `svga_disable()` → 回放文本寄存器快照 → `restore_font()` → 回填 `text_snap` |

验证（真机 VMware Workstation 17.6，无头 VM + `vmrun` + 宿主 GDI 截屏）：

- VMware 日志 `SWBScreen: Screen 1 Defined: xywh(0, 0, 320, 200)`。
- 自检内核（`-DGFX_SELFTEST`，见 `src/kernel.c`）四阶段全部通过：
  进入 320x200x8 → 四象限红/绿/蓝/白 + 文字 → 回文本（字体完好）→
  再进入（横条 + 文字）→ 再回文本。
- QEMU 回归：`-vga std`（`[gfx] no svga` → CRTC 路径）与 `-vga vmware`
  （`[gfx] svga: 8bpp refused` → CRTC 路径）都正常。

截图工具：`build/vmshot.py`（按窗口标题抓宿主窗口存 PNG）。VMware 自带的
`vmrun captureScreen` 需要 guest 里装 VMware Tools，裸机 OS 用不了。

## 8. Known limits / not in scope

- Only `button` and `list` widgets exist; no window dragging, multiple
  windows, scroll bars or dialogs.
- The test VM (`-display none`, telnet monitor) cannot inject real pointer
  movement or physical mouse clicks, so hover, click and list-select event
  paths were reviewed in code but not exercised with a real PS/2 pointer.
  Position/button reads and event generation are wired through `cde_poll_event`.
- The white arrow cursor blends into white buttons/list rows.
- The core's per-frame refresh repaints chrome and widgets but does not
  repaint the application's own work-area background; a CE app redraws its
  own scene each frame (the demos do this).

## 9. 指针不动 / 输出分页（当前轮）

### 9.1 屏幕冻结，指针"不能移动"

| 现象 | 根因 | 修复 |
|---|---|---|
| CDE 首帧之后整个画面静止，`mouse_x/y` 在变但光标不动 | v0.9 双缓冲只在 `gfx_clear()` 和 `gfx_blit()` 里标脏；`gfx_pixel/hline/fill_rect/text/bitmap` 全部直接写 back buffer，**从不调用 `gfx_dirty()`**，`gfx_flush()` 拿到空脏表就什么都不拷 | 在 `px_run()`（所有图元的唯一出口）调用 `dirty_touch()`，把一次绘制的所有 run 合并成一个 pending 包围盒，`gfx_flush()` 时并入脏表再 blit。窗口 app 的 `gfx_blit` 仍走原来的多矩形路径 |
| 慢速重绘时指针丢移动（VMware/SVGA 路径尤甚） | 纯轮询：CDE 一次全屏合成期间 8042 输出队列会溢出 | 打开 8042 辅助中断 + PIC IRQ12（`pic_remap` 解掩 IRQ2/IRQ12，`irq_dispatch` 调 `mouse_irq()`），`mouse_poll()` 仅作 IF=0 时的兜底；包组装用 `irq_save/irq_restore` 保护 |
| 按键与鼠标包互相踩 | `kbq` 在 IRQ12 与主循环同时读写 | `kb_push_scancode()` / `kbq_pop()` 内部关中断 |

验证：`build/cursor_probe2.py` 在 0xA0000 帧缓存上比较两次移动前后的像素，
diff 包围盒正好覆盖旧/新光标位置；`wm_test.py` 仍 PASS（窗口拖动/关闭/置顶）。

### 9.2 Shell 分页与列表

- `vga_page_begin()/end()`：`vga_putc()` 统计换行（含 80 列自动折行），
  到第 23 行在末行显示 `-- More --  any key: next page  q: quit`；
  任意键清屏进入下一页，`q`/Esc/^C 置 abort，后续输出直接丢弃，
  命令结束打印 `[output truncated]`。默认关闭，boot/编辑器/应用不受影响。
- `help`：表驱动（分组 + `help CMD`），不再是一整段硬编码文本。
- `ls`：先收集再排序（目录优先、忽略大小写），目录青色带 `/`、
  文件白色、大小右对齐并带千位分隔；超过 128 项提示剩余数量。
  FAT32 与 ISO9660 两条路径格式一致。

## 10. v0.10：现代窗口环境 + 退出码 + CRTC（当前轮）

### 10.1 `add.ce` 退出码变成 0

| 现象 | 根因 | 修复 |
|---|---|---|
| `run /bin/add.ce 30 12` 打印 `[exit code: 0]` | ring3 退出桩 `USER_EXIT_STUB` 里第一条指令是 `xor eax,eax`，`ce_main()` 放在 EAX 里的返回值被清零，`int 0x80` 拿到的退出码永远是 0 | 退出桩改成连续 `push eax` 两次（一次给 `int 0x80` 的返回槽，一次给退出码），再 `mov eax, exit` + `int 0x80` |
| `add 100 250`（=350）打印 `[killed: signal 222]` | `report_status()` 用 `rc >= 128` 判信号，CE 程序可以合法返回大于 127 的整数 | 新增 tagged 编码 `PROC_EXIT_KILLED = 0x4B4C0000`，低 8 位放 signal；只有高 24 位匹配 tag 才当 killed，其余一律 `[exit code: N]` |

验证：`run /bin/add.ce 30 12` → 42，`run /bin/add.ce 100 250` → 350，
`run0` 同；`execdemo.ce` 的 `exec()` 子进程退出码（42/350/-1/7）全部正确。

### 10.2 桌面画面整体右移 160px、左侧出现残影

- 现象：QEMU（真实帧缓冲 `pmemsave 0xA0000`）里桌面正确，但屏幕上窗口出现在
  错误的 x 位置，左侧还能看到窗口右半边的碎片，扫描行数变成 512。
- 根因：`gfx_program_mode13h()` 的 CRTC 表只有 19 项，中间漏了
  `0x00,0x00,0x00` 和 `0x9C,0x0E,0x8F`，于是 `CR0x0D`（显示起始地址低字节）
  被写成 `0x28`（= 160 像素偏移 + 环绕），`CR0x12`（垂直显示结束）被写成
  `0xFF`（512 行）。显示器按 CRTC 扫描，自然错位。
- 修复：换成 IBM 标准 25 项 mode 13h 表（`CR0x00..CR0x18`，跳过 `0x11`），
  并在 `gfx_trace` 里核对：`CR=5F 4F 50 82 54 80 BF 1F 00 41 00 00 00 00 00 00
  9C 0E 8F 28 40 96 B9 A3 FF`。

### 10.3 CDE 0.10 字体与排布

| 问题 | 处理 |
|---|---|
| 8x8 字库把 `New` 显示成 `P noiexL` 之类 | 放弃 8x8，整套 UI 改用 8x12 VGA 字库（`gfx_text`） |
| 文字压到控件边框（"穿模"） | 所有度量按 16px 重算：标题栏 20、菜单/状态栏 18、按钮 18、列表行 17、菜单项 18；`text_clip()` 用 `..` 截断 |
| 分组框标题压住 checkbox | 分组框按 16px 标题高度留白，`Opts` 只画在边框上 |
| 单选圆圈偏左 | 圆心改成 `box/2`，勾选点半径 `r-2` |
| 焦点虚线与文字重叠 | 按钮焦点改为内缩 2px 的实线框 |

### 10.4 菜单：真正可用的键盘操作

- 标签支持 Win32 的 `&` 加速键（`&New` 显示 `New` 且 N 带下划线），
  打开菜单后按字母直接执行该项。
- `Alt+字母` 打开对应菜单（菜单栏标题首字母），键盘状态由
  `keyboard.c` 新增的 `kb_alt()` 提供。
- 方向键 ↑/↓ 在项间移动（跳过分隔线与 disabled），←/→ 在菜单栏间切换，
  Enter 执行，Esc 关闭。
- 两个坑：
  1. 打开菜单时 `hover_item = -1`，键盘选中后每轮 poll 又被"鼠标不在弹窗上"
     的分支重置成 -1 —— 高亮永远看不到。修法：记录上次鼠标坐标，
     只有指针**真的移动**时才让命中测试接管高亮。
  2. 菜单高亮条高度还是 8x8 时代的 `10`，在 18px 行高里只剩一条细线。
     改为 `MENU_ITEM_H - 1`。
- 弹窗几何（宽度/高度/边缘夹取）原来在绘制、点击命中、hover 命中里各写一遍，
  且只有绘制做了"贴边回退"，所以窗口靠下时点击位置对不上。
  统一到 `dropdown_rect()`，三处共用；菜单栏标题 x 也统一到
  `menubar_title_x()`（不再依赖上一次绘制留下的 `menu_x[]`）。

### 10.5 API 2.7（只追加）

`cde_win_menubar/menu_item/status/button/label/check/radio/edit/list/
progress/group/progress_value/get_text/set_text/focused_widget/resize/
maximize/minimize/is_maximized/is_minimized`。

- 参数超过 6 个（按钮有 label+tag，菜单项有 label+tag+flags），
  原来的 `sys_call6` 只转发 6 个，后面的参数是用户栈垃圾值 ——
  表现是点击 `Auto` 回调 tag 变成 `084`、菜单项串味。
  新增 `sys_call8`，`syscall_dispatch` 一次复制 8 个参数。
- 内核 `include/ce.h` 与用户态 `extapp/ce_abi.h` 的表必须逐项一致，
  否则所有后续函数指针错位。

### 10.6 验收

`build/cde_kbd_test.py`（纯键盘，无需鼠标）：

| 步骤 | 期望 | 结果 |
|---|---|---|
| `Alt+F` | File 菜单展开，首项 `New` 高亮 | PASS |
| 按 `N` | 菜单关闭，状态栏 `New project`，串口 `[k]110` | PASS |
| `Alt+H` | Help 菜单展开，`About CDE` 高亮 | PASS |
| `Down` | 高亮下移，串口 `[k]257`（KB_DOWN） | PASS |
| `Esc` | 菜单关闭 | PASS |
| COM1 | 无 `[exc]` / `[kill]` | PASS |
redraw(void);
```

### Graphics primitives (coordinates in pixels, color index 0..15)
```c
void gfx_clear(int color);
void gfx_pixel(int x, int y, int color);
void gfx_line(int x0, int y0, int x1, int y1, int color);
void gfx_rect(int x, int y, int w, int h, int color);
void gfx_fill_rect(int x, int y, int w, int h, int color);
void gfx_circle(int cx, int cy, int r, int color);
void gfx_fill_circle(int cx, int cy, int r, int color);
void gfx_text(int x, int y, int color, const char *s);
```

### Raw mouse state
```c
int mouse_x(void);          /* 0..319 */
int mouse_y(void);          /* 0..199 */
int mouse_buttons(void);     /* bit0 left, bit1 right, bit2 middle */
```

### Events (`cde_event_t`)
Fields: `type`, `widget`, `tag`, `x`, `y`, `buttons`, `key`, `index`.

| Type | Value | Meaning |
|------|-------|---------|
| `CDE_EVT_NONE` | 0 | none |
| `CDE_EVT_MOUSE_MOVE` | 1 | pointer moved |
| `CDE_EVT_MOUSE_DOWN` | 2 | button pressed |
| `CDE_EVT_MOUSE_UP` | 3 | button released |
| `CDE_EVT_CLICK` | 4 | press+release over a button |
| `CDE_EVT_KEY` | 5 | keyboard key (`key`) |
| `CDE_EVT_LIST_SELECT` | 6 | list row clicked (`index`) |
| `CDE_EVT_QUIT` | 7 | Esc / close requested |

Limits enforced by the core: 24 widgets, 16 list rows, 40-char button labels.

## 11. 文本层与文件系统（editor 闪烁 / `ls` 乱名）

### 11.1 `ls /bin` 出现 `stacktes.ce` 之类的名字

- 现象：`ls /bin` 里 `stacktest.ce` 显示成 `stacktes.ce`，`ls` 的第二页还有
  更多"被截断"的名字。
- 定位：把 `disk.vhdx` 转成 raw 后直接解析 FAT32（`build/fatdump.py`），
  发现 24 个条目里 **23 个没有长名条目**，8.3 短名是"直接截断"而不是
  `NAME~1.EXT` 形式（`STACKTES CE`、`CDE_DEMO CE` …）。这是**旧版安装器**
  用 `fat_name83()` 写出来的，新安装器只按内容哈希决定要不要重写，
  名字一直是旧的，也永远不会被修复。
- 修复（`src/builtin_apps.c`）：
  1. `fat_dirent_t` 增加 `disp[64]`，`lookup_cb` 把"显示名"一起带回来；
  2. 新增 `fs_entry_name(path, buf, max)`（`src/fs.c`）——返回磁盘上这个名字
     真正的显示名；
  3. 安装器比对"显示名"和清单里的文件名，不一致就 `fs_remove()` + 重写，
     文件因此重新得到带长名条目的正规名字；
  4. 快速路径（版本文件 + 内容哈希都匹配就 0 写入）里也加了名字检查，
     否则永远进不了修复分支；
  5. 串口摘要多了 `K renamed`：`[ce] 1 written, 23 unchanged, 1 renamed`。
- 顺手加固：`lfn_reset()` 清空整个 256 字节缓冲（否则更短的名字可能继承上一条
  长名的尾巴）；`entry_display_name()` 发现长名里有控制字符就退回 8.3 名显示。
- **目录名也被截断**：`/appdevelop` 在磁盘上是 `APPDEVEL`（同样没有长名条目），
  `ls /` 里看起来就是个拼错的目录。FAT 这层没有 rename，做法是
  「建临时目录 `/dirtmp` → 复制 + 删除源文件 → 删掉旧目录 → `fs_mkdir` 正确名字 →
  搬回来 → 删临时目录」，任一步失败就保留旧目录（不丢数据）。
  - 坑 1：`fs_mkdir("/appdevelop")` 当时直接返回"已存在"——因为 8.3 别名让
    `appdevelop` 截断后正好等于磁盘上的 `APPDEVEL`，`resolve_path` 认为它存在。
    所以必须先删旧目录再建新目录，不能直接建。
  - 坑 2：`move_cb` 一开始只 `fs_copy` 不删源文件，旧目录永远非空，
    `fs_remove(..., 0)`（非递归）必然失败。改成 copy + unlink 才走通。
- 验证：把 `crashtest.ce` 的长名条目人为删掉、短名改成 `CRASHTES.CE`，
  开机得到 `1 renamed`，`fatdump.py` 复查长名 `crashtest.ce` + 校验和 OK；
  `/appdevelop` 改名后 `ls` 显示正确，两个文档（`api.txt` 22 KB、
  `ceformat.txt` 2.4 KB）完整搬过去。

### 11.2 `edit` 打字时整屏闪

- 根因：`ed_redraw()` 每次按键先把 23 行 × 80 列全部写空格，再写回内容。
  VGA 文本显存在扫描输出期间被改写，全屏擦除那一帧是肉眼可见的白闪。
- 修复：影子缓冲 + 屏幕差分。
  - `vga.h/vga.c` 新增 `vga_get_cell(x,y)` / `vga_put_cell(x,y,cell)`（字符+属性
    一次读写）；
  - 编辑器先在 `ed_frame[25][80]` 里合成整屏，`ed_present()` 只对**与显存不同**
    的单元调用 `vga_put_cell`。一次按键通常只改 1~2 个单元，不再闪；
  - `ed_msg()` 只重写第 24 行（否则第一次提示会把整屏铺成 0x0000）。
- **坑**：提示条最初用 `VGA_BLACK on VGA_YELLOW`，结果整行看不见字。VGA 文本
  模式的背景只有 bit4..6，**bit7 是闪烁位**，属性 `0xE0` 让整行闪烁，截图正好
  落在"灭"的相位。改用 `VGA_WHITE on VGA_RED`（`0x4F`）后正常。

### 11.3 不保存退出

| 按键 | 行为 |
|---|---|
| `^X` | 没改动直接退出；有改动弹出红条 `^O = 保存退出 / ^Y = 不保存退出 / ^C = 取消` |
| `^Y` | 在提示里选择"不保存退出"，屏幕打印 `closed, changes dropped.` |
| `^Q` | 编辑时直接放弃改动退出（不弹提示） |
| `^C` / `Esc` | 提示里取消，回到编辑 |

验收：`build/edit_test.py`（12 项）——打字上屏、`[modified]`、`^Q` 不落盘、
`^X`+`^Y` 不落盘、`^X`+`^O` 落盘、`cat` 复查、无异常，全部 PASS。

## 12. v0.11：Win95 风格桌面外壳（当前轮）

`desktop` 命令现在跑 `/bin/desktop.ce`（`extapp/desktop.c`），不再是 `win_demo.ce`。
新的 CDE 核心（API 2.8）把桌面本身也交给内核绘制：壁纸、图标、任务栏开始按钮、
开始菜单都是 core 对象，应用只注册 + 收事件。

### 12.1 新增 API 2.8（全部只追加，旧 .ce 不受影响）

| 调用 | 作用 |
|---|---|
| `cde_desktop_color(c)` | 壁纸颜色（VGA 调色板索引） |
| `cde_desk_icon(x,y,kind,label,tag)` | 桌面图标；单击 `CDE_EVT_CLICK`、双击 `CDE_EVT_ICON_OPEN` |
| `cde_start_button(label)` / `cde_start_clear()` / `cde_start_item(...)` | 任务栏 Start 按钮 + 弹出菜单，选中项发 `CDE_EVT_MENU` |
| `cde_focused_win()` | 当前焦点窗口 id（多窗口键盘路由必需） |
| `cde_focus_widget(id)` | 主动把键盘焦点交给某个控件（终端输入框免点一下） |
| `cde_list_select(id,idx)` / `cde_list_scroll(id,top)` | 列表选中/滚动（终端滚到底且不高亮任何行） |

新事件：`CDE_EVT_ICON_OPEN=15`、`CDE_EVT_TASKBAR=16`、`CDE_EVT_START=17`。
`CDE_MAX_WINS` 3 → 4。任务栏按钮现在真的可点：点当前窗口 = 最小化，点别的 = 恢复。

### 12.2 三个真 bug

| 现象 | 根因 | 修复 |
|---|---|---|
| 点 Start 没反应（但第二次点菜单项能打开应用） | `cde_poll_event()` 末尾的重绘分支是 `win_used()>0` 才 `compose()`；桌面没有窗口时只重画任务栏和 legacy 控件，`startm.open` 改了却没人画 | 改成只要 `screen_dirty` 就 `compose()`，与窗口数无关 |
| 终端第一行永远一条蓝色选中条 | `cde_list_items()` 里 `list_sel<0` 被强制设成 0，滚动到底后第一行仍算"选中" | 允许 `list_sel=-1` 表示无选择；新增 `cde_list_scroll` 只滚不选 |
| 编辑器输入框在后台时抢走按键 | `focus_widget` 是全局的，终端 edit 框能在 Editor 置顶时继续吃字符 | 键盘分发前检查控件所属窗口 == `focused_win()`；点空白客户区清 `focus_widget`；`cde_win_focus` 也会清掉别的窗口的旧焦点 |

另外：`widget_new()` 复用「控件 kind=0 或所属窗口已关闭」的槽位，反复开窗不再把
40 个控件槽用光。

### 12.3 桌面应用

- 壁纸 `CDE_CYAN`（Win95 蓝绿），4 个图标：My Computer / Terminal / Editor /
  Documents；任务栏：四色旗 Start + 每窗口按钮 + 凹陷时钟。
- **My Computer**：`ls` 回调按「目录优先 + 不区分大小写」插入排序，双击进目录，
  `Up` 回上级，`+Dir`/`+File` 自动找不重名的 `NEWDIR*`/`NEW*.TXT`，
  文本文件交给 Editor，`.ce` 提示回 shell 运行。
- **Terminal**：24 行滚动缓冲，`help ls cd cat pwd mkdir touch echo > FILE date ver
  clear exit`，`echo` 支持重定向写文件；命令回显 `> cmd`。
- **Editor**：64 行 x 76 列自有缓冲，插入/换行/退格/删除、方向键/Home/End/PgUp/PgDn、
  横向与纵向滚动、`Ctrl+S` 保存（空路径默认 `/untitled.txt`）、Save/Reload/Close 按钮，
  状态栏文件名后带 `*` 表示未保存。
- `Start > Shut Down...` 关掉所有窗口后 `cde_exit()` 回 shell。

### 12.4 验收

`build/desk_full.py`：双击图标开文件管理器 → Start 键盘 ↑↓/Enter 开编辑器 →
打字 + Ctrl+S → Start 开终端 → `cat /untitled.txt` 读到内容 → 任务栏切换 →
Shut Down 回 shell → shell 复查文件 → `run0` 已移除 → COM1 无 `[exc]`/`[kill]`，
**6/6 PASS**。`build/desk_test.py` 另有桌面/菜单/终端/ls 四张截图。

`run0` 命令（ring0 调试路径）已从 help 表、`cmd_run0()`、命令分发和 README 删掉；
`ce_run_ring0()` 内核实现保留但不再有 shell 入口。
形模式 |
| CDE 文字糊成一片（"乱码"） | 字模是 Consolas 9px 阈值化到 8x8，小写字母糊死 | 改用 VGA 卡自带点阵字库：`save_font()` 已经从 plane 2 复制过，直接按 CR9+1 的行高取 8x16 使用；`gfx_text_height()` 让控件按真实行高居中 |
| 画面撕裂 / 空按钮 | `cde_poll_event()` 每次轮询都整屏重绘（≈2 万次/秒），抓帧会抓到半张 | 只在鼠标坐标变化时 `refresh_frame()`；hover/press/select 各自重绘自己的控件 |
| 松开鼠标后按钮一直是按下态 | 清除 `pressed` 标志后没有重绘 | 清除时顺手 `paint_widget()` |
| 列表点击选错行 | `list_row_at()` 里行高写死 10 | 与 `paint_list()` 统一用 `gfx_text_height() + 1` |


## 13. 8x12 紧凑字体（当前轮）

用户："优化一下，缩小字体"。第 10 章里记录的 8x16 度量是 v0.10 当时的做法，
本章已将其取代。

### 13.1 先做字库样张实验

`build/font_lab.py` / `build/font_lab2.py` 把候选字库放大 3 倍画成 PNG
（`build/font_cmp.png` / `font_cmp2.png`），样本特意带上降部字母 g/j/p/q/y：

| 候选 | 结果 |
|---|---|
| 内置 `gfx_font8`（Consolas 9px 阈值化到 8x8） | 小写糊成块，否决 |
| Consolas 8/10/11/12px 渲染到 8x8/8x10/8x12 | 8x12 清晰，但 `0` 带斜线、降部贴底截断，风格也和原 VGA 不一致 |
| 8x16 OR 相邻行 / 隔行采样压到 8x8、8x10 | 重现老问题：`e` 糊成 `o`、`V` 变 `U` |
| **8x16 裁掉空白行 0,1,14,15 → 8x12** | **笔画 100% 原样保留、清晰、降部仍可辨，选用** |

### 13.2 实现

`src/gfx.c` 新增 `ui_font[95][12]`；`build_ui_font()` 在 `build_runtime_font()`
之后把 `rt_font[g][2..13]` 直接复制过来。**没有任何 OR / 重采样 / 阈值化**，
所以不会重现 8x8 那种糊。`gfx_text()` 统一走这张表，`gfx_text_height()` 返回 12；
若 VGA plane 2 没抓到字体，则回退到内置 8x8 表（底部 4 行留空），保证总能显示。

关键点：**字宽仍是 8px**，所以 `gfx_text_width()`、`text_clip()` 的 `maxw/8`、
菜单宽度、任务栏按钮宽度全部不用改 —— 只有高度相关。

### 13.3 度量同步（`src/cde.c`）

| 常量 | 旧 (8x16) | 新 (8x12) |
|---|---|---|
| UI_H | 16 | 12 |
| TITLE_H | 20 | 15 |
| MENU_H / STATUS_H | 18 | 13 |
| TASKBAR_H | 20 | 16 |
| CAP_BTN | 12 | 9 |
| LIST_ROW | 17 | 12 |
| MENU_ITEM_H | 18 | 13 |
| MENU_SEP_H | 7 | 5 |
| ICON_CELL_H | 42 | 38 |

收益：工作区 `GFX_H - TASKBAR_H` 180 → 184；同样高的列表从 5~6 行变成 8 行；
窗口整体变矮，一屏能叠更多窗口。

### 13.4 顺带修掉的 4 个真 bug

1. **`font8_rt` 位序反转**：`build_runtime_font()` 里 `rt_font` 已经是 LSB-first，
   生成 8x8 表时又 `rev8(v)` 一次，`gfx_text8()` 用 `1<<col` 读就成了水平镜像 ——
   这是当年 `New` 显示成 `P noiexL` 的根因之一（之前只归咎于 OR 糊）。
2. **任务栏命中测试**：`taskbtn_at()` / `startbtn_at()` 还按 `y+2..y+18`
   （16px 按钮）判定，按钮改成 12px 后点击范围比视觉大 4px。
3. **标题栏按钮符号**：最小化/最大化/关闭图标按 12px 画（`y+8`、6x6 方框），
   CAP_BTN 缩到 9 会画出边框，改成 5x5 符号。
4. **Editor 行距**：`extapp/desktop.c` 的编辑器是应用自己用
   `api->gfx_text(4, 26+r*16, ...)` 逐行画的，不走 CDE 列表控件；
   行距、`ed_rows()`、光标 `gfx_vline(...,16,...)` 必须同步改成 12/22，
   否则字挤在一起而光标/滚动还是老高度。

另外：任务栏四色旗 4x4 → 3x3、时钟框 14 → 12、图标选中框 16 → 12、
加速键下划线 `y+14` → `y+11`、Start 菜单分隔线与项目符号按 13px 行重排。
按钮/编辑框高度在 `extapp/desktop.c` 里 18 → 14。

### 13.5 验收

| 项目 | 结果 |
|---|---|
| `build/desk_test.py` | 桌面 / Start 菜单 / 终端 / `ls /bin` 四张截图，字体清晰、无穿模，COM1 无 fault |
| `build/desk_full.py` | **6/6 PASS**：双击图标 → 键盘开编辑器 → 打字 + Ctrl+S → 终端 `cat` 读回 `hello win95` → 任务栏切换 → Shut Down → `run0` 已移除 |
| `build/regress.py`（真 ISO） | **8/8 PASS**，COM1 无 `[exc]` / `[kill]` |
| 构建 | `catos.iso` 20,736,000 B，`SKIP_TOOL=1 sh build.sh` exit=0，零 warning |

文件管理器列表从 5~6 行变成 **8 行**，终端/编辑器在同样窗口高度里显示更多内容；
标题栏、下拉菜单、开始菜单、任务栏、状态栏、图标标签全部按 12px 重排，无重叠、
无穿模。标题栏三个按钮符号缩到 5x5 后仍可辨。

测试脚本也要跟着改：`desk_test.py` 原来按绝对 `y=80` 点 Start 菜单第二项，
菜单变矮后点空了（截图是空桌面，但产品本身没坏）；改成键盘 `down + ret`，
不再依赖菜单几何。`desk_full.py` 全部用键盘导航/固定图标坐标，无需改动。


## 14. /dev、用户目录、菜单式应用与 Save As（v0.12，当前轮）

用户要求：修文件管理器路径问题；终端支持完整；去掉应用里难看的按钮改下拉菜单；
新文件保存时要选位置和文件名；默认进用户目录；让 `/dev` 等目录真正可用。

### 14.1 文件管理器的路径 bug（根因）

旧 `fm_load()` 在 `api->ls()` 失败时**静默回退 `/`** 并覆盖 `fm_path`，一次失败
导航看起来像"跳到根目录"；更糟的是 `path_join()` 只是字符串拼接，双击 `..`
得到 `/bin/..`（内核会规范化，但应用自己的 `fm_path` 不会），下一次拼接继续变长。

修法：`extapp/desktop.c` 新增 `path_clean()`（折叠 `//`、解析 `.` / `..`、
始终以 `/` 开头），`path_join()` / `path_up()` / `term_resolve()` 全部走它；
`fm_load()` 失败时**显示 `Cannot open <path>` 并保留上一个有效目录**；
`fm_open()` 特判 `..` → `fm_up()`；状态栏改显示路径尾部 24 字符。

### 14.2 devfs：/dev 真的能用

`/dev` 本身是**真 FAT32 目录**（开机 `fs_mkdir("/dev")`），所以 `ls /` 能看到它、
`cd /dev` 能进去；其下节点是 `src/devfs.c` 提供的虚拟字符设备。
`src/fs.c` 在 `fs_list / fs_foreach / fs_resolve_file / fs_read_text /
fs_write_raw / fs_cat / fs_entry_name` 七个入口先查 devfs，再落回 FAT；
`create_path / fs_remove / fs_copy` 对 `/dev` 一律拒绝写入，保护虚拟挂载点。
因此 **shell（vfs.c → fs_*）、CDE 应用、CE 程序（ce.c → fs_*）语义完全一致**。

| 设备 | 读 | 写 |
|---|---|---|
| `null` | 空（成功，0 字节） | 丢弃，返回成功 |
| `zero` | 32 个 NUL | 丢弃 |
| `random` | 16 个可打印伪随机字符 | 丢弃 |
| `full` | 空 | **永远失败** |
| `console` / `tty0` | 不可读 | 回显到控制台 + COM1 |
| `version` / `hostname` / `uptime` / `meminfo` | 内核信息文本 | 只读 |

`fs_resolve_file` 对设备返回 `cluster=0` + 虚拟 size；`fs_read_text` / `fs_cat`
必须先拦截（否则会拿 0 号簇去 `fat_read_file`）。`devfs_size()` 对文本设备
现场生成一次内容取长度，所以 `ls /dev` 里的大小是真实的。
`cat /dev/null` 返回 0 表示"空文件"，桌面终端 `term_cat()` 相应改成
`n<0` 才算失败、`n==0` 静默成功。

### 14.3 默认用户目录

`src/shell.c:shell_run()` 在 `ce_install_builtins()` 之后创建
`/dev`、`/home`、`/home/user` 并 `fs_chdir("/home/user")`。`prompt()` 本来就
用 `fs_pwd()`，所以提示符自动变成 `catos:/home/user$`，无需改提示符代码。
桌面终端 `term_cwd`、文件管理器 `fm_path`、Save As 初始目录都从 `USER_HOME` 起步；
终端 `~` 展开为用户目录。

### 14.4 按钮 → 下拉菜单

删掉文件管理器的 Up/Open/+Dir/+File 和编辑器的 Save/Reload/Close 按钮行，
改成窗口菜单：My Computer `File|Go`、Terminal `File|Help`、Editor `File`、
Save As `File`。菜单项支持 `&` 加速键 + Alt+字母 + ↑↓/Enter/Esc（核心已实现）。
客户区全部让给列表/文本，文件管理器列表可见行数从 6 行增到 10 行。

**tag 分段**：`CDE_EVT_MENU` 只带 tag、不带窗口 id，无法区分 Start 菜单和窗口菜单。
所以 Start 用 100..199，窗口菜单分别占 500（FM）/520（Term）/540（Editor）/
560（Save As），事件循环里 `tag >= 500 → app_menu()` 否则 `shell_cmd()`。
`CDE_MAX_WINS` 4 → 6（多出的 Save As 对话框 + 余量）。

### 14.5 Save As

新文档 `ed_path` 为空时，Ctrl+S 不再偷偷写 `/untitled.txt`，而是打开模态
`Save As` 窗口：目录列表（只列目录 + `..`）、文件名输入框（默认 `untitled.txt`）、
状态栏显示当前目录、`File` 菜单（Save Here / Up / Cancel）。
双击目录进入，Save Here 拼 `<dir>/<name>` 并拒绝覆盖已存在文件。
保存成功后编辑器状态栏显示 `Saved <完整路径>`。

**踩坑**：第一版把 `USER_HOME`（`/home/user`）当成"已有文件路径"去掉末段，
新文档的起始目录变成 `/home`，文件存错位置。改成只有 `ed_path` 非空时才截目录。

### 14.6 终端命令集（CE API 2.9，只追加 4 个函数）

`fs_rm(path,recursive)`、`fs_cp(src,dst)`、`fs_statfs(total,free)`、`fs_pwd(out,max)`。
五处必须同步：`include/ce.h`、`extapp/ce_abi.h`、`src/ce.c` wrapper、
`src/ce.c` 表尾、`extapp/docs/API.txt`。

命令：`ls cd pwd cat mkdir touch rm rmdir cp mv echo write stat tree find df
free uptime meminfo dev date ver uname whoami hostname about clear help exit`，
`echo TEXT > FILE` 覆盖、`>> FILE` 追加。路径统一经 `term_resolve()` 支持
绝对路径 / 相对路径 / `..` / `~` / `.`。`cat /dev/*` 与 `> /dev/null` 走同一套 API。

### 14.7 其它踩坑

- **链接失败**：`build.sh` 有**两个**源列表 —— 编译循环（93 行）和
  `LINK_OBJS`（115 行）。新增 `src/devfs.c` 时只改了前者，链接报
  `undefined reference to devfs_in`。两处都要加；顺手加了 `LINK_ONLY=1`
  开关，只重链/重新打包时可跳过全量编译。
- **测试脚本的 Esc**：CDE 里菜单打开时 Esc 只关菜单，没菜单时 Esc 是退出桌面。
  脚本误以为菜单已打开（其实鼠标点偏了），Esc 直接关掉桌面，后续步骤全跑在
  shell 里。改用 Alt+F 打开菜单。
- **QEMU 相对鼠标坐标**有放大系数，字面 `(30,26)` 会落到标题栏；菜单验证改用
  键盘加速键。
- **分页器吞字符**：`ls /` 超过一屏时留下 `-- More --`，紧接着
  `type_cmd('ls /dev')` 的第一个字符被分页器吃掉（变成 `s /dev`）。
  测试里先 `sendkey q` 中断分页。

### 14.8 验收

| 脚本 | 结果 |
|---|---|
| `build/desk_v12.py` | **12/12 PASS**：默认 cwd `/home/user`；`ls /` 有 `dev/` + `home/`；`ls /dev` 列出 10 个设备；`cat /dev/version` / `meminfo` / `uptime`；桌面启动；Shut Down 回 shell；Save As 写入 `/home/user/untitled.txt`；终端命令集；COM1 无 fault |
| `build/desk_full.py` | **6/6 PASS**：双击图标 → 键盘开编辑器 → 打字 + Ctrl+S → Save As → 终端 `cat` 读回 `hello win95` → 任务栏切换 → Shut Down → `run0` 已移除 |
| `build/regress.py`（真 ISO） | **8/8 PASS**，COM1 无 `[exc]` / `[kill]` |
| 构建 | `catos.iso` 20,752,384 B，`SKIP_TOOL=1 sh build.sh` exit=0，零 warning |

截图：`v1_filemgr.png`（File/Go 菜单、无按钮行、状态栏 `/home/user`）、
`v2_fm_menu.png`（下拉菜单 + `&` 加速键下划线）、`v3_editor.png`（新文件状态栏）、
`v4_saveas.png`（Save As：目录列表 + 文件名输入框）、`v5_saved.png`（保存成功）、
`v7_terminal_cmds.png`（`tree /` 与 `find txt` 输出、用户目录状态栏）。

两套桌面脚本开头都先 `rm /home/user/untitled.txt`：Save As 按设计**拒绝覆盖同名文件**，
不清干净会让第二轮测试误判。交付前已删除全部测试残留，`/home/user` 为空。



## 15. 完整 cmd 终端（v0.13，当前轮）

用户："让里面的终端就是完整终端，支持 reboot, edit, run 等，类似 cmd"。

### 15.1 思路：不重写命令，而是转发给真正的 shell

旧终端是应用内重新实现的 ~30 条命令的"仿制品"。这轮新增 **CE API 2.10**
`int sys_shell(const char *cwd, const char *line, char *out, int max)`：
应用把一行命令交给内核，内核用**同一个 `shell_exec_line()`**（文本控制台也用它）
执行，并把控制台输出捕获到 `out`。于是 `ps / mem / mount / ping / curl /
format / ifconfig / nettest / 裸程序名` 全部原生可用，行为与 shell 完全一致。

支撑改动：

| 层 | 改动 |
|---|---|
| `src/vga.c` / `include/vga.h` | `vga_capture_begin/end()`：`vga_putc()` 在捕获期间把文本写进内核缓冲、**不碰显存不分页**；`vga_page_begin/end()` 直接 no-op（否则嵌套命令会 `kb_getkey()` 阻塞 GUI）；`vga_clear()` 只清捕获缓冲 |
| `src/shell.c` / `include/shell.h` | 从 `shell_run()` 抽出 `int shell_exec_line(const char *line, int nested)`；`nested=1` 时拒绝 `edit / desktop / gfxtest / format / hang / fault / memtest / pagesweep / spawn` 等会切模式/阻塞/破坏磁盘的命令 |
| `src/ce.c` / `include/ce.h` / `extapp/ce_abi.h` | 新增 `sys_shell` wrapper 与表项；`api_exec` 改名为可导出的 `ce_exec_nested()` |
| `src/cde.c` | 编辑框不再吞 `Up/Down/^A/^U`，作为 `CDE_EVT_KEY` 交给应用做命令历史与行编辑 |

**捕获缓冲必须在内核 .bss**：一开始直接用应用传入的 `out`（在 CE 映像的 bss 里），
`run` 的嵌套执行会把 `CE_LOAD_BASE` 换成子程序映像，任何 `vga_write()` 都会写花
子程序代码。改成内核静态 `sys_shell_buf[4096]`，执行完再拷回应用。

### 15.2 `run` 的两个真 bug

1. **页错误 `vec=14 eip=0x02000220 cs=0x1b cr2=0`**：`CE_LOAD_BASE`
   (=0x2000000) 同时也是 ring3 进程的 `USER_BASE`，即 **desktop 自己的代码窗口**。
   `ce_exec_nested()` 靠 `ce_loaded_size` 决定保存/恢复多少字节，而这个变量只在
   ring0 加载路径赋值 —— ring3 调用方是 0，于是子程序直接覆盖 desktop 代码，
   返回后立刻崩。修法：新增 `ce_run_nested()`，走 `proc_spawn()` + `proc_wait()`
   起一个**独立页目录的 ring3 进程**，绝不碰调用者窗口。
2. 捕获缓冲放错位置（见上），已一并修复。

`gui_unsafe_prog()` 拦截 `snake/gfxdemo/gfxtest/cde_demo/win_demo/desktop`，
这些程序会切视频模式、毁掉当前 CDE；文本控制台仍可正常运行它们。

### 15.3 命令表（cmd 风格）

| 类别 | 命令 |
|---|---|
| 本地 GUI | `reboot` `restart`（真重启）、`shutdown` `logoff`（回 shell）、`edit` `notepad FILE`（打开 GUI 编辑器）、`exit`（关窗口）、`cls` `clear`、`help` `?` |
| 别名 | `type` `more`（=cat）、`md`（=mkdir）、`rd`（=rmdir）、`ren` `move`、`del` `copy` `dir` |
| 转发真实 shell | `ps kill mem df mount umount color uname date ver format curl ping dns udp ifconfig nettest netdiag socktest about`，以及任何未识别的命令（走 PATH 找 `/bin/<name>.ce`） |
| 程序 | `run FILE.ce [args]` 或直接 `NAME [args]`；`[exit code: N]` 回显在窗口里 |
| 行编辑 | `Up`/`Down` 翻 16 条历史、`^A`/`^U` 清空输入行 |

### 15.4 其它踩坑

- **`reboot` 验收**要用不带 `-no-reboot` 的 QEMU，靠串口 `[sh] clear` 计数从 1 变 2
  判定真的重启了。
- **`^A` 不透传**：CDE 的 edit 控件把 `^A` 当普通字符吞掉（`consumed=1`），
  历史命令残留在输入框，`shutdown` 被拼成长串变成 `edit ...`。改成把
  `Up/Down/^A/^U` 都推 `CDE_EVT_KEY`。
- **重新选终端要恢复控件焦点**：`open_term()` 在窗口已存在时只调
  `cde_win_focus()`，从 Editor 切回来后光标还在别的窗口的控件上。补
  `cde_focus_widget(term_edit)`。
- **长行截断**：旧 `term_put()` 用 `scpy_n(..., 34)` 直接砍掉超长文本，`ps` 表头、
  `help` 都缺字。改成**按最后一个空格折行**，输出完整。
- **版本号**：`/dev/version`、shell help、`cde_enter()` 标题统一到 0.13；
  `desk_v12.py` 里硬编码的 `CatOS 0.11` 期望值同步更新。

### 15.5 验收

| 脚本 | 结果 |
|---|---|
| `build/desk_cmd.py`（新） | **11/11 PASS**：`help/ps/mem/uname` 转发、`run` 与裸程序名退出码 42、`edit` 开 GUI 编辑器、`Up` 历史、`^A` 清行、`shutdown` 回 shell 且 cwd 传播、`reboot` 真重启、COM1 无 fault |
| `build/regress.py`（真 ISO） | **8/8 PASS** |
| `build/desk_full.py` | **6/6 PASS** |
| `build/desk_v12.py` | **12/12 PASS**（版本号期望值更新后） |

构建：`SKIP_TOOL=1 sh build.sh`，零 warning，`catos.iso` 20,760,576 B。

---

## 16. 窗口可出屏 + 缩放时滚动条自适应

### 16.1 需求

- 文件管理器（以及其它带列表的窗口）用右下角握把缩放时，右侧滚动条的轨道、
  滑块大小与位置必须跟着客户区高度一起变化。
- 窗口不再被强制完全约束在屏幕内：只要标题栏还有一部分留在工作区里，
  就能抓着标题栏把它拖回来。

### 16.2 根因

| 现象 | 根因 |
|---|---|
| 缩放后滚动条停在原处 | `win_realloc()` 只换了客户区缓冲，控件的 `w/h` 仍是创建时的值；`paint_list()` 每次按 `h` 算滚动条，但 `h` 根本没变 |
| 滑块滚到底压住下箭头 | 旧公式在整条 `track` 上按 `scroll_top` 线性定位，没有扣掉滑块自身高度 `th` |
| 窗口出屏后客户区内容整体错位 | `gfx_blit()` 在 `dx/dy` 越过裁剪边界时只收缩目标矩形，**源指针没有同步偏移**，被裁掉的左上部分会从缓冲区 (0,0) 重新画一遍 |
| 向下出屏的窗口盖住任务栏 | `compose()` 先画任务栏、后画窗口，窗口层级更高 |

### 16.3 改动

| 文件 | 改动 |
|---|---|
| `src/cde.c` | `cde_widget_t` 记录创建时相对客户区右/下边的锚点；新增 `win_relayout()`，在每次 `win_realloc()` 后按锚点重算控件几何、裁剪进新客户区并 clamp `scroll_top`；`paint_list()` 改在 `track - th` 上定位滑块，并与 `list_scroll_drag()` 共用同一公式；`win_clamp()` 改为「标题栏保留 24 px 水平 / 6 px 垂直可见」；`compose()` 把任务栏移到窗口之后绘制（永远置顶）；`win_fit_size()` 允许客户区大于屏幕，同时用 256 KiB 上限钉住缓冲大小 |
| `src/gfx.c` | `gfx_blit()` 记录左上被裁掉的逻辑像素数，源指针按 `gscale` 同步偏移 |

锚点判定完全基于几何，**没有新增 CE API**：控件创建时贴右边（`gap_r <= 8`）且宽 >= 24
→ 宽度跟随；贴下边（`gap_b <= 40`）且高 >= 24 → 高度跟随；底部的小控件（编辑框，
`h < 24`）保持与下边的距离而不是被拉高。三条规则在初始尺寸下算出的
`x/y/w/h` 与原布局逐像素一致，只在 resize 时生效，因此文件管理器、终端、
Save As 都不需要改一行应用代码。

边界细节：`win_clamp()` 允许 `x` 小到 `24 - 窗口宽`、`y` 小到 `-(TITLE_H - 5)`，
也允许 `y` 到任务栏上沿；任务栏改为置顶绘制，所以窗口伸进任务栏区域时
被正确遮住，标题栏露出的一条仍可抓取。`win_fit_size()` 在 `gfx_scale() = 2`
时会自动收缩客户区，避免单个窗口吃光内核堆。

### 16.4 验收

按本轮要求只编译、不跑 QEMU 回归：`SKIP_TOOL=1 sh build.sh kernel`。

## 17. 桌面里跑图形程序：窗口承载 + 等比缩放（v0.18，当前轮）

### 17.1 现象

| 现象 | 说明 |
|---|---|
| 桌面终端里 `run /bin/gfxdemo.ce` 或直接输入路径 | 内核 shell 回一句 `graphical app - start it from the text console`，图形程序被**停用** |
| 用文件管理器 `run` 强行打开 | 窗口出来了，客户区一片灰，只剩一个 `Quit` 按钮 |
| 窗口内容比例 | 320x200 的画面被塞进 318x167，纵向被压掉 16% |
| 点标题栏关闭 / 最大化后再操作 | 偶发 `[exc] vec=14`，访客进程被 kill，桌面窗口全没 |

### 17.2 根因

| # | 根因 |
|---|---|
| 1 | `dterm.c` 的 `term_dispatch()` 只把 `run FILE` 交给 `run_ce_path()`；直接打一个 `.ce` 路径会落到 `term_shell()`，由文本 shell 判断，而文本 shell 明确拒绝 GUI 程序（`gui_unsafe_prog()`） |
| 2 | `compose()` 在访客模式下每次都 `gfx_clear(GFX_GREY)` **清空访客表面**再重画 CDE 控件。用 `gfx_*` 自己画场景的程序，画面每帧被抹掉，只剩 CDE 控件 |
| 3 | `guest_paint()` 把 320x200 非等比拉伸到客户区，最大化时更明显 |
| 4 | 访客进程有自己的页目录，桌面进程的 `list_items[]` 指针在那里**没有映射**；访客跑的时候命中测试仍会选中桌面自己的窗口（终端），一 hover/点击就 `cmpb (%edx)` 读未映射地址 → 页错误 0x0200E748 |
| 5 | 关闭程序窗口只发 `CDE_EVT_WIN_CLOSE`，访客程序不理这个事件，窗口没了程序还在跑；`cde_guest_end()` 也不恢复桌面原先的键盘焦点 |

### 17.3 改动

| 文件 | 改动 |
|---|---|
| `extapp/dterm.c` | 新增 `term_ce_path()`：按「当前目录 → /bin」解析，缺扩展名补 `.ce`；`term_dispatch()` 在兜底给 shell 之前先试它，命中就 `term_run_line()`。GUI 程序进窗口，控制台程序照旧当 job 跑 |
| `src/cde.c` | 新增 `guest_ovl` 叠加层（`GUEST_KEY = 0xFF` = 透明）：访客自己的像素留在 `guest_fb`，CDE 控件/窗口画进 `guest_ovl`，`guest_paint()` 逐点合成后再缩放。`widget_begin/end`、`paint_win_frame()` 在访客上下文里改指向叠加层（`guest_layer_begin/end()` 带嵌套计数） |
| `src/cde.c` | `guest_view_rect()`：等比缩放 + 居中 + 黑边；`guest_paint()` 按它合成，鼠标命中测试反向换算同一矩形 |
| `src/cde.c` | `cde_guest_begin()` 把客户区改成 8:5（最大 267x167），不再压扁画面；同时分配叠加层 |
| `src/cde.c` | 访客运行时命中测试跳过**桌面自己的窗口**（`guest_mode && i != guest_host && !wins[i].guest`），只保留宿主窗口 + 任务栏 → 修掉跨地址空间页错误 |
| `src/cde.c` | 宿主窗口标题栏的关闭按钮由 CDE 自己关：`cde_win_close()` 把 `guest_host` 置 -1 并置 `guest_quit`，`cde_poll_event()` 随后对访客回 `CDE_EVT_QUIT`，程序正常退出 |
| `src/cde.c` | `cde_guest_end()` 把进入前的 `focus_widget` 还回去（校验控件仍存在），关闭程序窗口后终端仍能直接打字 |

### 17.4 验收

`SKIP_TOOL=1 sh build.sh iso`，`build/guest_test.py` 全流程截图：

| 步骤 | 结果 |
|---|---|
| 桌面终端输入 `/bin/gfxdemo.ce` | 打开 267x167 程序窗口，`mode 13h primitives` / 色条 / 圆 / 线 / 鼠标读数全部可见（之前是灰底 + Quit） |
| 点最大化 | 客户区变 318x167，画面等比放大居中，左右黑边，不拉伸 |
| 点窗口关闭 | 程序退出，终端回来，提示符可继续输入（焦点已恢复），串口无 `[exc]` |
| 再输入 `/bin/cde_demo.ce` | 按钮 + 列表框 + 进度条 + 自绘深灰底条同时正确（叠加层与程序像素共存） |
| 在缩放后的画面里点 `Add Item` | 列表新增 `Panel`，状态行 `added an item`（鼠标反向换算正确） |
| 点 `Quit` | 程序退出回终端 |
| `/bin/hello.ce`、`ls /` | 控制台程序与 shell 命令行为不变 |

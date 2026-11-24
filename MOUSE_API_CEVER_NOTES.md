# 鼠标 / API 2.4 / CE 版本文件

本轮三件事：修鼠标、扩 API、把"每次开机重写整个 /bin"改成版本文件驱动的增量安装。

---

## 1. 鼠标

### 1.1 光标把画面擦成灰块（用户截图里的那些灰色方块）

旧实现每帧用 `gfx_fill_rect(prev_x-1, prev_y-1, 11, 15, GFX_DARKGREY)` "擦"光标。
桌面只会重绘自己的标题栏 / 任务栏 / 控件，app 自己画的区域（snake 的边框、游戏内容、
状态栏）没人重绘 —— 于是光标走过的路径留下一串深灰方块。

改成 **save-under 软件光标**：

```
cursor_hide():  把上次保存的 11x15 背景像素写回
    ... 重绘控件 / 处理事件 ...
cursor_show():  保存新位置下的背景，再画箭头
```

每帧成对调用（`cde_poll_event` 开头 hide、结尾 show；`cde_redraw` 整屏重画前清掉
保存状态）。app 的画面从此不会被光标破坏。

### 1.2 白箭头在白底列表上看不见

光标原本是纯白像素，列表选中行（白底）上完全隐形。现在画 **1px 黑色描边**
（每个箭头像素先扩成 3x3 黑色，再画白色本体），在任何背景上都清晰。

### 1.3 鼠标完全不动（本轮自己引入又修掉的回归）

PS/2 reset 的响应顺序是 **ACK(0xFA) → BAT(0xAA) → device id(0x00)**。
新写的初始化把第一个字节当 BAT 判断，条件永远不成立 → 后面的
`0xF6/0xE8/0xF3/0xF4` 一条都没发 → 设备从未 enable reporting → 指针纹丝不动。

现在按正确顺序读三个字节，并且把顺序调整为
`0xF6(默认) → 0xF4(开始上报) → 0xE8/0xF3(分辨率/采样率)`：
即使设备拒绝可选参数，上报也已经打开。

### 1.4 按住方向键时鼠标卡死

8042 的输出缓冲区是键盘和鼠标共用的。旧 `mouse_poll()` 一看到键盘字节就
`break`，按住方向键（typematic 自动重复）时缓冲区里全是键盘数据，鼠标包永远读不到。

现在读到键盘字节就 `kb_push_scancode()` 入队，继续排空；`kb_getkey()` 反过来
把鼠标字节交给 `mouse_push_byte()`，不再丢弃。两个设备不会再互相饿死。

### 1.5 丢一个字节就永久错位

PS/2 包首字节的 **bit3 永远是 1**。旧代码不校验，一旦丢字节（VMware 在高负载下
会丢），标志字节被当成位移、位移被当成标志，之后全乱。
现在校验 bit3，不满足就把窗口后移一字节重新同步；溢出位（bit6/7）仍然整包丢弃。

### 1.6 其它

| 项 | 改动 |
|---|---|
| 报告率 | 初始化时设置 200 reports/s + 8 counts/mm（原来只有默认 100Hz） |
| 每帧排空 | 16 → 64 字节，快速移动不再积压 |
| 控制器配置 | 清掉 IRQ1/IRQ12 位（内核是轮询模型，开着只会产生没人处理的中断） |
| 速度调节 | `mouse_set_speed(num, den)`，带余数累加，默认 1:1 |

---

## 2. CE API 2.4（表尾追加 15 个调用，旧 .ce 不受影响）

| 调用 | 说明 |
|---|---|
| `mouse_dx()` / `mouse_dy()` | 自上次轮询以来的位移（dy 正 = 向下） |
| `mouse_left_clicked()` | 左键按下沿，读一次消费一次 |
| `gfx_text_width(s)` / `gfx_text_height()` | 当前字体的像素宽 / 行高（8 或 16） |
| `gfx_hline()` / `gfx_vline()` | 横线 / 竖线 |
| `cde_label(x,y,text,color)` | 静态文字控件，不拦截鼠标 |
| `cde_checkbox(x,y,w,h,label,checked,tag)` | 复选框；点击事件的 `ev.index` = 新状态 |
| `cde_checked(id)` | 读复选框当前状态 |
| `cde_progress(x,y,w,h,pct)` | 进度条 0..100 |
| `append(path,data,size)` | 追加写文件（不存在则创建） |
| `random(max)` | 0..max-1 伪随机（RTC 播种） |
| `reboot()` | 复位机器 |

`desktop`（cde_demo.ce）已改成新布局演示 label + 进度条 + 复选框：
点 Sound 复选框，状态栏在 "sound on / sound off" 之间切换，进度条跟随列表占用率。

API 表**只在末尾追加**，所以用旧头文件编译的 .ce 仍能正常运行。

---

## 3. CE 版本文件：开机不再重写整个 /bin

### 之前

`ce_install_builtins()` 每次启动把内核里内嵌的 20 个文件全部写到 FAT32，不管有没有变化。
每个文件都是一次完整的簇链写入，冷启动因此要 100 秒上下。

### 现在

构建时 `build/gen_builtin.py` 给每个文件算 **FNV-1a 32 位内容哈希**，生成内核里的清单：

```
/bin/hello.ce 4300 f34cfbdf
/bin/snake.ce 4264 0a1b2c3d
...
```

启动时 `ce_install_builtins()`：

1. 读磁盘上的 **`/bin/CEVER.TXT`**（就是"版本文件"，593 字节）。
2. 与内核清单**整串比较**：完全一致且每个文件都存在、大小对得上 → **一次写入都不做**，直接返回。
3. 否则逐条比较 `(size, hash)`，**只重写有变化或缺失的文件**，最后刷新版本文件。
4. 版本文件不存在时（第一次升级 / 新格式化的盘）按大小判断，避免第一次就全量重写。

实际日志（QEMU 串口 + VGA 各一份）：

```
首次升级:  builtin: 19 written, 1 unchanged
之后每次:  builtin: 20 apps up-to-date (version file match)
           [ce] up-to-date, 0 writes
```

冷启动时间：**101 s → 40 s**（40 s 里主要是 QEMU 自身启动 + 内核初始化）。

改一个 CE 程序重新打包后，下次启动只会写那一个文件。

---

## 4. 顺带修掉的构建坑

`extapp/build_ce.sh` / `build_tool.sh` 用 `pwd` 取路径，从某些 shell 调用时返回
MSYS 风格 `/i/Files/...`，而 `L:\mingw64` 的 `as.exe` 不认识这种路径，报

```
Assembler messages: Fatal error: can't create /i/Files/.../hello.o: No such file or directory
```

三处 `pwd` 改成 `pwd -W`（拿 `I:/Files/...`），`build.sh` 的 TMP 目录同样处理。
现在无论从 bash、cmd 还是 WorkBuddy 调用都能构建。

---

## 5. 验证

| 场景 | 结果 |
|---|---|
| QEMU 注入 `mouse_move` | `m_x/m_y` 从 160/100 正常变化，1:1 跟手 |
| QEMU 点击 Add Item | 列表新增、状态栏 "added an item"、按钮回弹 |
| QEMU 点击 Sound 复选框 | 方框勾选状态切换、状态栏 "sound off" |
| 光标扫过状态栏 / 按钮 / 列表 | 文字与边框完好，无灰色残块 |
| 第二次启动 | `[ce] up-to-date, 0 writes`，40 s |
| `dir /bin` | `CEVER.TXT 593 bytes`，20 个文件 |
| `sh build.sh` | exit=0，零告警 |

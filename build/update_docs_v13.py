# -*- coding: utf-8 -*-
"""Documentation pass for the v0.13 full cmd terminal."""

def rep(path, pairs):
    s = open(path, encoding='utf-8').read()
    for a, b in pairs:
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    open(path, 'w', encoding='utf-8', newline='\n').write(s)
    print('OK', path)

rep('README.md', [
('- CE 应用容器：可执行文件格式 + 114 个系统调用（API 2.9），支持 `exec()` 嵌套调用',
 '- CE 应用容器：可执行文件格式 + 115 个系统调用（API 2.10），支持 `exec()` 嵌套调用'),
("  **Terminal**（近 30 条命令 + `/dev` 读写 + `>` / `>>` 重定向）、",
 "  **Terminal**（**真正的完整 cmd**：GUI 命令 + 任意 shell 命令转发 + `run` / `edit` /\n"
 "  `reboot` / `shutdown` + 命令历史 + `>` / `>>` 重定向）、"),
("""catos:/$ desktop                   # Win95 风格桌面：双击图标 / Start 菜单
                                  # 文件管理器 | 终端 | 编辑器 | 任务栏切换
```
桌面内操作：窗口一律用**下拉菜单**（File / Go / Help）；双击 `My Computer` 浏览文件；
`Start` 菜单 ↑↓ 选择、Enter 执行、Esc 关闭；终端敲 `help` 看近 30 条命令，支持
`>` / `>>` 重定向和 `cat /dev/*`；编辑器新文件按 `Ctrl+S` 会弹 **Save As** 选目录和""",
 """catos:/$ desktop                   # Win95 风格桌面：双击图标 / Start 菜单
                                  # 文件管理器 | 完整终端 | 编辑器 | 任务栏切换
```
**桌面终端就是完整 cmd**：`ps` `mem` `mount` `ping` `curl` `format` 等任意 shell
命令都会转发给真正的 shell，输出捕获到窗口里；`run /bin/add.ce 30 12` 打印
`[exit code: 42]`，直接敲 `add 30 12` 也能按 PATH 找到；`edit FILE` 打开 GUI 编辑器；
`reboot` 真重启；`shutdown` 回 shell；`Up`/`Down` 翻命令历史，`^A`/`^U` 清空输入行。

桌面内操作：窗口一律用**下拉菜单**（File / Go / Help）；双击 `My Computer` 浏览文件；
`Start` 菜单 ↑↓ 选择、Enter 执行、Esc 关闭；终端敲 `help` 看命令表，支持
`>` / `>>` 重定向和 `cat /dev/*`；编辑器新文件按 `Ctrl+S` 会弹 **Save As** 选目录和"""),
])

chapter = r'''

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
'''
with open('CDE_NOTES.md', 'a', encoding='utf-8') as f:
    f.write(chapter)
print('CDE_NOTES.md chapter 15 appended')

api = r'''

=====================================================================
API 2.10 - full shell inside the GUI terminal
=====================================================================

  int sys_shell(const char *cwd, const char *line, char *out, int max);

Runs ONE command line through the very same shell_exec_line() the text
console uses.  cwd is chdir'd first (the GUI terminal keeps its own cwd);
console output is captured into out (NUL-terminated) and the return value
is its length.  The pager is disabled during capture, so no command can
block waiting for a keypress.  Interactive / video-mode-switching commands
(edit, desktop, gfxtest, format, hang, fault, memtest, pagesweep, spawn)
are refused in this nested mode and simply print a hint.

Any command the GUI does not implement itself is forwarded here, so
ps / mem / mount / ping / curl / color / ifconfig / nettest / bare program
names all behave exactly as at the text console.  `run FILE.ce [args]`
starts the child in a SEPARATE ring-3 address space (ce_run_nested ->
proc_spawn + proc_wait) and prints [exit code: N].

  int ce_run_nested(const char *path, int argc, char **argv);
      kernel-only helper; never use ce_exec_nested() from a GUI app:
      CE_LOAD_BASE is the caller's own USER_BASE window, and the nested
      loader would overwrite the caller's code.

The desktop terminal also offers: reboot (8042 reset), shutdown (leave
CDE), edit FILE (open the GUI Editor), cls, help, cmd aliases (type/more/
md/rd/ren/move/del/copy/dir), Up/Down command history and ^A/^U to clear
the input line.  Output is word-wrapped to the list width.
'''
with open('extapp/docs/API.txt', 'a', encoding='utf-8') as f:
    f.write(api)
print('API.txt 2.10 appended')


---

## 9. nasm→ld 链断 + gcc 现代语法（2026-11-21）

### 9.1 `.ce` 头看起来是 `CTO1'` —— 其实是对象文件 + ld 链断

用户截图：nano 打开 `1.ce` 第一行显示 `CTO1'`，以为 .ce 头坏了。

**真相有两层**：

1. `CTO1` 是 CatOS **对象文件（.o）**的魔数（0x314F5443），可执行 CE 文件
   的魔数是 `CE01`。`nasm` 只汇编成 `.o`，**必须再过一遍 `ld`** 才是真正
   的 `.ce`。用 nano 打开 .o（或把 nasm 输出直接命名成 .ce）看到 CTO1 头
   是正常的。
2. 但顺带发现一个**真 bug**：当前工具链里 `ld` 读不动自己 `nasm` 产出的
   `.o`，报 `obj_parse: bounds fail need=271`（文件正好 271 字节）。

**根因**：`extapp/tool/common.c` 的 `read_file()` 无条件剥掉文件尾随 NUL
（为文本源码里 edit 留的 NUL 加的）。二进制 .o 的 code 数据末尾本来就可能
是 0 字节，一剥就把长度截短，ld 的 `p + nsym*24 + nrel*12 + code_size > len`
校验随即失败。

**修复**：`read_file(path, size, binary)` 增加 `binary` 参数；asm/ggcc 读源码
传 0（仍剥 NUL），ld 读 .o 传 1（不剥）。

**验收**：`nasm demo.s demo.o` → `ld demo.o demo.ce`，产物头
`43 45 30 31`（CE01），api_off=0x63，image_size=0x67，完全合法。

### 9.2 gcc 现代语法扩展

`extapp/tool/ggcc.c` 原子集缺 for/++/--/复合赋值/do-while/break/continue。
用户写标准 C 循环会 `bad expression`。本次补齐：

| 语法 | 实现要点 |
|---|---|
| `for(init;cond;step)` | 单遍代码生成，token 顺序 init→cond→step→body，故先发 cond、jmp body、step 块、body 块；continue→step，break→exit |
| `++/--` 前后缀 | 前缀更新后取新值；后缀用 edx 暂存旧值，结果取旧值 |
| `+= -= *= /= %=` | 压栈保存旧值，算 rhs，edx 暂存，pop 旧值后 add/sub/imul/idiv；取模取 edx |
| `do{}while(e);` | 先执行 body 再测条件；结尾分号必须消费（首版漏掉导致 `bad expression`） |
| `break/continue` | cc_ctx 加 16 层循环标签栈，while/for/do 各压 (cont,brk)，函数入口清空 |
| 关键字 | enum/kw_names 加 for/do/break/continue；ops 表加 `++ -- += -= *= /= %=` |

**踩坑**：for 的首版把 step 的解析放在 body 之后，与 token 顺序矛盾，
生成出的汇编里 step 和 body 颠倒（死循环）。改为 jmp-over-body 布局解决。

**验收**（宿主 harness，同一份 tool 源码，gcc→nasm→ld 全链路）：

- 6 个语法用例（for/++、`while`+break/continue、do-while、复合赋值、
  前缀、后缀）全部编译成功
- 完整混合用例生成 1870B 汇编 → nasm 412 code bytes → ld 416B CE，头 CE01 ✓
- 原 `build/demo.c` 仍产出 471B 汇编 / 103B CE，与历史验收一致，无回归 ✓
- for 生成汇编控制流核对：`L0(cond)→je exit / jmp body; body→jmp step;
  step→jmp cond`，`for(i=0;i<3;i++)s+=i` 得 s=3，逻辑正确 ✓

### 9.3 边界

- `/= %=` 用有符号 idiv，除零会触发 #DE（IDT 已装，会报向量 0 而非静默）。
- `printf` 仍只接单个字符串字面量，不支持 `%d` 格式化。
- 循环嵌套上限 16 层；超过则 break/continue 无上下文（报 outside loop）。
段选择子是 `0x10`（即当前 CS），
   数据段是 `0x18`。用 `0x08` 跳转中断处理门会再次触发 #GP，无法进入 ISR。
2. **栈帧 `vector` 与 `err` 字段顺序颠倒**：桩先压 error code、再压 vector，内存
   低 → 高顺序是 `vector, err, eip, cs, eflags`；`frame_t` 旧定义把 `err` 放在
   `vector` 前面，导致处理器读到 vector=0、误报 `#0 DIVIDE BY ZERO`。

## 3. 修复清单

### 编译器（`extapp/tool/ggcc.c`）

| 位置 | 改动 |
|---|---|
| `cc_lex` 词法循环 | 条件改为 `ntoks < MAX_TOK - 1`，哨兵不越界 |
| `oput` 输出缓冲 | 先算 `need = out_len + n + 1`；`nc = max(2*cap, need)`，8 字节对齐；`alloc` 失败置 `failed` 并 return |
| `gen_primary` 两处 | `gen_expr` 之后补 `if (c->failed) return;`，错误路径不再停滞死循环 |

### 命令分派（`extapp/tool/tool.c`）

- 先识别 `argv[1]` 是否为显式子命令（`nasm / asm / gcc / cc / ld`），行为不变。
- 否则从 `argv[0]` 剥目录、剥 `.ce` 取基名：`gcc/cc → tool_cc`，
  `nasm/asm → tool_nasm`，`ld → tool_ld`，参数相应移位。
- 快捷 `ld` 分支**不再多 shift**（`tool_ld` 内部约定 `argv[0]` 为程序名占位、
  输入 `argv[1..argc-2]`、输出 `argv[argc-1]`）；显式 `ld` 仍 `tool_ld(argc-1, argv+1)`。
- `argc < 2` 输出 usage。

### 宿主 harness（`extapp/tool/host_dispatch.c`）

宿主 `main` 改为 `ce_main(argc - 1, argv + 1)`，与实机 argv 层对齐。

### 文件系统覆盖写（`src/fs.c`、`include/fs.h`）

- `fs_write_raw`：文件已存在时复用其首簇，调 `fat_write_file`（内部支持扩展新簇、
  截断旧链多余簇）写入，再 `fat_update_entry` 更新簇号与大小；不存在才走
  `fat_mkfile` 原流程。
- `fs.h`：`data[FS_DATA_MAX]` 改为 `data[FS_DATA_MAX + 1]`，消除 `data[512]=0`
  越界 1 字节。

### 内置程序无条件覆盖（`src/builtin_apps.c`）

内置表列出的系统程序每次启动都用内核镜像内副本覆盖；用户自创文件不在内置表内，
不受影响。两次构建二进制尺寸相同、内容已变，size 匹配判定无法识别陈旧二进制，
因此最终方案为无条件覆盖。

### CE 打包（`extapp/ce.ld`、`extapp/build_tool.sh`）

- `ce.ld` 追加 `/DISCARD/ : { *(.reloc*) }`，剔除 PE 额外 `.reloc` 段，使镜像末尾
  正好衔接 .bss VMA，与加载器 `memz(CE_LOAD_BASE + img, bss)` 清零地址对齐。
- `build_tool.sh` 链接循环跳过宿主 harness 残留目标（`host_*`、`measure`），
  避免 `main / __ce_api` 多重定义与 mingw CRT 未定义引用。

### 内核 IDT（`include/idt.h`、`src/idt.s`、`src/idt.c`、`src/kernel.c`）

- `idt.s`：gas 宏铺 256 个桩；错误码向量（#8/#10/#11/#12/#13/#14）不压占位 0，
  其余压 0；统一 `isr_common` 保存 `pushal` + `ds` + `es`，把栈帧传给 C handler，
  恢复后 `addl $8, %esp; iret`；导出 `_isr_stub_table`。
- `idt.c`：填 32 位中断门（flags `0x8E` present / ring0 / 32 位门），`idt_init`
  循环 256 项 `set_gate` 后 `lidt`；`idt_handler(frame_t*)` 在红字报告向量号、
  异常名、错误码、EIP、CS、EAX/EBX/ECX/EDX，然后 `cli; hlt` 死循环（状态已损坏
  不尝试返回，避免再次触发异常升级三重错误）。
- `kernel_main` 在 `vga_init()` 之后、`kb_init()` 之前调 `idt_init()`。
- **本轮修复**：`set_gate` 选择子 `0x08 → 0x10`；`frame_t` 中 `vector` 置于
  `err` 之前，对齐真实内存压栈顺序。

## 4. 实机验收（最新 `catos.iso`，QEMU）

引导判据：屏幕出现 `catos:/$`（内置程序覆盖写入约需 15–20s）。

### 4.1 用户原始命令

```
catos:/$ gcc 1.c 1.asm
```

输出 `gcc: wrote 1.asm (471 bytes)`，回到提示符，VM 存活。

### 4.2 快捷形式批量（`build/guest_short.py 1 2 3 4 5 6`）

| 用例 | 结果 | 存活 |
|---|---|---|
| 1.c → 1.asm | `wrote 1.asm (471 bytes)` | alive=True |
| 2.c → 2.asm | `wrote 2.asm (251 bytes)` | alive=True |
| 3.c → 3.asm | `tool: bad expression [exit code: 1]` | alive=True |
| 4.c → 4.asm | `tool: bad expression [exit code: 1]` | alive=True |
| 5.c → 5.asm | `tool: bad expression`（受控拒绝） | alive=True |
| 6.c → 6.asm | `tool: bad expression [exit code: 1]` | alive=True |

### 4.3 显式形式批量（`build/guest_batch.py 1 2 3 4 5 6`）

`run /bin/gcc.ce gcc N.c N.s`，6 个用例全部 `alive=True`，合法写出、错误受控
退出，无一崩溃。

### 4.4 完整工具链（`build/chain_test.py`）

```
nasm demo.s demo.o  → nasm: wrote demo.o (75 code bytes, 3 syms, 2 relocs)
ld   demo.o demo.ce → ld:   wrote demo.ce (79 bytes, bss 0)
run  demo.ce        → 42
gcc  demo.c demo.asm → gcc: wrote demo.asm (384 bytes)
```

四步全程存活。

### 4.5 IDT 兜底实测（`bad.ce`，入口 `UD2 = 0F 0B`，应触发向量 6 #UD）

屏幕红字报告：

```
*** CPU EXCEPTION ***
vector #00000006  INVALID OPCODE
error code: 00000000
EIP=0x02000000  CS=0x00000010
EAX=0x00000001  EBX=...
```

monitor 实测：`HLT=1`，EIP 停在 handler 的 `cli; hlt` 循环内，**不再三重错误
停机**；向量号、异常名、EIP、CS、寄存器字段全部对齐正确。

## 5. 已知遗留边界（拿到复现证据前不宣称已修，均不在 gcc 主阶段）

- `common.c` `obj_add_sym` 符号表满（≥ `TOOL_MAX_SYM=384`）返回 `0xFFFFFFFF`，
  `asm.c` 调用点未校验返回值即索引符号表；属 **nasm 阶段**。
- `ld.c` reloc 的符号索引未校验 `< o->nsym`；损坏 `.o` 可越界；gcc 阶段不调 ld。
- `ggcc.c` `cc_add` 符号表满返回 `~0xFFFFFFFF`，内部满表已 return，风险低。
- `gen_primary` 非内置调用实参数量无上限（未校验 `nargs`）；当前子集不触发。
- 文案：gcc 写盘失败提示硬编码 `tool: cannot write .s`，输出文件名是 `.asm` 时
  文案仍显示 `.s`。
- 输出 >512 字节被 `fs_write_text` 的 `FS_DATA_MAX=512` 受控拒绝，属容量限制，
  不是崩溃；编译更大程序需要放宽编辑器 / 写盘缓冲。
- .bss VMA 与加载器清零区存在约 16 字节对齐空洞，当前靠 `tool_cc` 开头
  `memset(&c,0,...)` 自清最大 bss 块兜底，非致命，未彻底对齐。

## 6. 关键构建 / 测试入口

- 一键重建：`sh build.sh`（先构建内置 CE 与工具，编译 boot.s / idt.s / 各内核 .c，
  `pe.ld` 链接，objcopy 出 `build/kernel.bin`，再生成 `catos.iso`）。
- 工具链 CE 重建：`sh extapp/build_tool.sh`，产物 `extapp/bin/{tool,gcc,nasm,ld}.ce`。
- 实机回归脚本（`build/`）：`guest_short.py`（快捷）、`guest_batch.py`（显式）、
  `chain_test.py`（nasm→ld→run→gcc）、`screen.py`（monitor 读屏 / 发命令）、
  `make_badce.py` / `inject_badce.py`（#UD 兜底测试镜像）。
- 环境：QEMU `F:\Tools\qemu`；交叉编译器 `F:\Tools\MSY32\msys64\mingw32\bin`；
  MSYS sh `F:\Tools\MSY32\msys64\usr\bin\sh.exe`；Python `F:\Tools\Python312`。
  环境无 gdb，monitor 支持 `info registers` / `xp`，无硬件断点。

---

## 7. 构建工具链不可用：build.sh 绕过 resolve_toolchain（2026-11-21）

### 7.1 现象

`sh build.sh` 在特定 shell 环境下报 `gcc: command not found` / `ld: not found`，
或 gcc 静默产出空 .o；实机里的 gcc/nasm/ld 三个 CE 工具本身则一切正常。

### 7.2 排查

| 检查 | 结果 |
|---|---|
| 宿主 PATH 里 gcc/nasm/ld | 当前环境 `/l/mingw64/mingw64/bin` 可用；文档记载 F 盘 MSYS2 gcc 16.2.0 有 cc1 崩溃 |
| 实机 `gcc in out` / `nasm in out` / `ld in out` | 三个分别进入 tool_cc / tool_nasm / tool_ld 核心，报合法语法/格式错误 → 分派与核心均正常 |
| `sh build.sh kernel` 完整重建 | 通过（含 in-guest tool.ce 重建） |
| 剥离 PATH 后 `sh build.sh` | gcc/ld 找不到；即使解析出来，`gen_ksym.py` 的裸 `nm` 找不到 → 符号表变 0 项，kernel.bin 不可用 |

### 7.3 根因

`build.sh` 硬编码 `CC=gcc / LD=ld / OBJCOPY=objcopy` 从 PATH 取工具，
而 `extapp/toolchain.sh` 早已实现经过 `-m32` 冒烟测试、缓存、支持
`TOOLCHAIN_BIN` 覆盖的 `resolve_toolchain()`，专治"PATH 里没有工具或第一个
gcc 是坏的"。build.sh 与 CE-app 构建（`build_ce.sh`/`build_tool.sh`）用的
是两套机制，前者脆弱。此外 `gen_ksym.py` 调用裸 `nm`，PATH 一被剥离就产出
空符号表——这是比"编译失败"更隐蔽的坏产物。

### 7.4 修复（`build.sh`）

1. source `extapp/toolchain.sh`，用 `resolve_toolchain()` 得到可用 bin 目录；
   CC/LD/OBJCOPY 改用该目录的绝对路径，找不到则带清晰错误退出。
2. 把解析出的 bin 目录 prepend 到 PATH 并 export，使 `gen_ksym.py` 的 `nm`
   等所有子进程一并可用。

### 7.5 验收

| 场景 | 结果 |
|---|---|
| 正常 PATH 完整重建 | 通过，符号表 905 项 |
| `PATH=/usr/bin:/bin sh build.sh`（故意剥离工具） | 通过，符号表 904 项（vs 修复前 0 项），kernel.bin 正常 |
| 实机 gcc/nasm/ld 快捷分派 + 核心 | 全部正常（无回归） |

产物 `build/kernel.bin`、`catos.iso` 已用正常环境重新打包。

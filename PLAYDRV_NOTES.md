# play.ce 自包含音频播放器 —— 设计、内核 API 与踩坑记录

> `play.ce` 是一个**自带驱动**的用户态播放器：它自己接管 Intel HDA 或 ES1371，
> 自己解 WAV / MP3，内核完全不需要有任何声音支持。这样音频能力可以独立于
> 内核演进而存在，内核只要提供 3 组通用原语即可。

## 1. 代码位置与构建

| 内容 | 位置 |
|---|---|
| 源码 | `extapp/playdrv/playdrv_ce.c` |
| MP3 解码器（定点化 minimp3） | `extapp/playdrv/mp3/minimp3.c` + `mp3_tables.inc` |
| 构建脚本 | `extapp/playdrv/build.sh` |
| 产物 | `extapp/bin/play.ce`（被 `.gitignore` 的 `*.ce` 忽略） |

`*.ce` 是构建产物、不入库，所以 `build/gen_builtin.py` 里的 `ensure_play_ce()`
会在打包内置应用前检查 `extapp/bin/play.ce`，缺失就用 `sh extapp/playdrv/build.sh`
现场编译。**干净克隆只需要跑一次 `sh build.sh iso`**，不需要手工准备这个二进制。

`mp3_tables.inc`（630 KB）是**入库**的生成文件：CatOS 用 `-mno-80387` 编译，
minimp3 原本在运行时用 `sin/cos/pow` 现算的表必须变成常量。生成器在
`I:/Files/CatOSApps/tools/gen_mp3_tables.c`，只有改解码器时才会用到它。

## 2. 依赖的内核 API（三组，按版本递增）

| 版本 | 原语 | 用途 |
|---|---|---|
| 2.23 | `pci_conf_read/write`、`mmio_map`、`virt_to_phys` | 让 .ce 能自己拥有一个 PCI 设备 |
| 2.24 | `stream_open/size/read/close` | 流式读任意大小文件 |
| 2.25 | `dma_alloc` | 拿到**物理连续**的缓冲区 |

**为什么需要 2.24**：原有的 `fd_open/fd_read` 走编辑器视图，上限 128 KB 且不能 seek，
一个 29 MB 的 MP3 根本读不进来。`stream_*` 直接走 FAT32 簇链，就是内核音频播放器
用的那个读取器。

**为什么需要 2.25**：`proc_user_alloc()` 一次给一页，每页独立映射，所以普通 CE 缓冲区
在物理上是散开的。ES1371 的 DAC1 只有**一个**基址寄存器，散页直接不可用。
`dma_alloc` 映射的是一块 64 KiB 的静态内核数组（内核恒等映射，所以数组地址就是
物理地址），用户态窗口固定为 `0x2390000..0x23E0000`（320 KiB），
重跑程序只是重映射同一批页，不会泄漏，也不需要 free。

窗口选址不是随手写的：主线程栈尾在 `0x2388000`，`mmio_map` 的暂存区在
`0x23E0000`，DMA 窗口正好落在中间的空档，两者不会互相踩。

## 3. 实测矩阵（重要）

| 平台 | 声卡 | 结果 |
|---|---|---|
| QEMU | Intel HDA | **通过**，131/149 个分析窗口有声、timeline 连续 |
| VMware | `hdaudio`（ALC885 模型） | **通过** |
| VMware | `es1371` | **不可用**，见下节 |

**结论：VMware 上只能选 `sound.virtualDev = "hdaudio"`。** 写 `"hda"` 会被静默
改成 `sb16`（ISA，不支持），`guestOS = "other"` 也可能触发降级。

## 4. ES1371：VMware 的模型根本不给总线主控

现象：codec 有应答（`4352:5913`）、端口 `0x1000` 正常、所有节目寄存器读回都正确
（`D1_ADDR` 写入值与读回值一致、`D1_DEF=2fff` 对应 48 KiB），但 **帧计数器恒为
初始值**，永远不出声。

根因：写 `PCI CMD |= 0x05`（I/O 解码 + 总线主控）后读回 **`cmd=00`**。
VMware 直接丢弃了总线主控位，没有总线主控就不可能有 DMA，与环形缓冲怎么排布无关。

代码里对此做了**快速失败**：初始化后先等计数器离开初始值，等不到就打印

```
play: ES1371 has no bus master (PCI cmd=00), so it cannot DMA.
      This VM's ES1371 model is unusable for audio.
      Fix: sound.virtualDev = "hdaudio" in the .vmx,
      then power off and on (restart is not enough).
```

而不是让用户干等 stall 超时（寄存器读回全部正确，"等计数器动"是唯一诚实的判据）。

### 4.1 即便换到真机，ES1371 这三处也必须照 spec 写

| 寄存器 | 正确含义 | 写错的后果 |
|---|---|---|
| `D1_DEF` (0x04) | 缓冲区大小，单位 **DWORD 减一** | 长度和与 CBL 不符 |
| `D1_FRAMES` (0x0C) 高 16 位 | 采样计数器，单位 **AC'97 帧**（每帧每声道一个采样） | 立体声下多算一倍，引擎走过缓冲区尾部后计数器再也不回来，表现成"stream stalled" |
| `D1_FRAMES` 高 16 位 | 我们读它算播放位置，单位是 **16 位字**（2 字节） | 乘 4 会让位置翻倍、refill 提前返回，听到断续 |

另外两个必须动作：

- `SERIAL` 的 **bit 7** 要"置 1 再清 0"强制计数器重装，否则引擎没有东西可倒计数，
  一个字节都不会取；
- DAC1 环形缓冲 **不要超过 48 KiB**（用 3 × 16 KiB）。64 KiB 越界，计数器同样卡死。

## 5. HDA：三条只在真实 codec 上暴露的硬约束

QEMU 的 HDA 模型异常宽容，以下三处写错在 QEMU 上照样出声，换 VMware 就静音，
所以必须按 spec 写而不是"QEMU 过了就算过"：

1. **`SET_CONVERTER_STREAM_CHANNEL`(0x706) 的 payload 是 `(tag << 4) | channel`**。
   只写 tag 会落进 channel 位，描述符和 converter 挂不到一起 —— DMA 按时搬完、
   寄存器全部正常、就是完全静音。
2. **BDL 缓冲区地址必须 128 字节对齐**（`kmalloc` 只给 8/16，需要对齐暂存区）。
3. **BDL 条目第三个 dword 是 `IOC << 31 | length`，不要设 IOC 位**：
   OR 上 `0x80000000` 等于把最后一条描述符的长度写成 ~2 GB。VMware 会校验
   "描述符长度之和 == `SD_CBL`"，不匹配立刻报 **DESE**（`SD_STS` bit4）、`RUN` 自清、
   `LPIB` 恒 0。自写播放器一律用 LPIB 轮询判完成，不需要中断。

还有两点：描述符 tag 在 VMware 上用 **1**（0 表示未分配），只有 QEMU（vendor
`0x1af4`）用 0；真实 codec 必须走 **pin → connection list → converter** 的通路遍历
并写 `SET_CONNECTION_SELECT`，不能直接取 AFG 里第一个 DAC。

## 6. 验证

```sh
# 构建（仓库内即可，不依赖 CatOSApps）
sh extapp/playdrv/build.sh

# QEMU HDA 回归：打印有声窗口数 / timeline
python tools/hosttest/qemu_playdrv_capture.py 12

# VMware：VNC 里 run /play.ce /文件.mp3
#   抓音脚本 tools/hosttest/cap_playce_vmware.py（宿主 WASAPI 回环，
#   本机没有可用扬声器，只能回环录音）
```

判据：QEMU 抓到的 PCM `peak > 100` 且有声窗口占比高；MP3 解码正确性另用
`build/mp3_hosttest.c` 在宿主上验（正确文件应 `peak ≈ 11000`、nonzero > 400000）。
**用全 0 的 `bigtest.mp3` 测通不代表解码正确**，必须用真实有声音的文件。

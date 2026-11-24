# PCnet 驱动解析问题 —— 根因与修复记录

> 本轮同时修掉了阻断构建的三处问题（见第 5 节）。

## 1. 现象

`netdiag` / 启动日志里能看到 PCnet（1022:2000）被找到，但：

- 16 位探测必然失败，日志固定出现 `[net] 16-bit probe failed, trying 32-bit`；
- 只能靠 QEMU 被"意外"切进 DWIO 才跑得起来，VMware / 真机没有这个巧合；
- MAC 永远读到 `52:54:00:12:34:56`（其实是代码里写死的常量，不是芯片里的值），
  用 `-device pcnet,mac=...` 指定别的地址也不生效。

## 2. 根因：RAP 在 16 位模式下位于 `+0x12`，不是 `+0x14`

PCnet-PCI 有两套 I/O 宽度，**偏移不同**（QEMU `hw/net/pcnet.c` 与 Am79C970A 数据手册一致）：

| | 16 位（复位默认，软件风格 0） | DWIO（32 位访问） |
|---|---|---|
| RDP | `+0x10`（16 位） | `+0x10`（32 位） |
| RAP | **`+0x12`** | `+0x14` |
| BDP | `+0x16` | `+0x1C` |
| 软复位 | 读 `+0x14` | 读 `+0x18` |

旧驱动两种模式都往 `+0x14` 写 RAP。在 16 位模式下：

- `outw(+0x14, idx)` 落在 `addr & 0x0F == 4`，QEMU 的 `pcnet_ioport_writew()` 没有这个 case，
  **寄存器选择被静默丢弃**，RAP 永远是 0；
- 于是 `pnet_rcsr(0/12/13/14)` 全部读回 CSR0，`mac_words_valid()` 判定"宽度错误"，
  16 位探测失败 —— 这条路径从设计上就不可能成功。

进入 DWIO 的唯一自动条件（`pcnet_ioport_writel()`）：

```c
} else if ((addr & 0x0f) == 0) {   /* 16 位模式下的 32 位写 +0x10 */
    pcnet_bcr_writew(s, BCR_BSBC, pcnet_bcr_readw(s, BCR_BSBC) | 0x0080);
```

旧代码 `try_width(32)` 里先 `outl(+0x14, 0)`（无效偏移）、再 `outl(+0x10, stop)` ——
这一写触发了 DWIO 切换，但 **STOP 命令本身被丢弃**。之后的所有 32 位访问才正常，
所以 QEMU 上"看起来能跑"，把问题掩盖了。

## 3. 修复清单（`src/net.c` 重写）

| 位置 | 改动 |
|---|---|
| 寄存器访问 | 16 位：RAP `+0x12` / RDP `+0x10` / BDP `+0x16`；DWIO：RAP `+0x14` / RDP `+0x10` / BDP `+0x1C` |
| 宽度探测 | 16 位 word I/O 为主路径（QEMU/VMware/真机通吃）；失败才用"32 位写 +0x10"主动切 DWIO 再试 |
| 软件风格 | `INIT` 前显式写 BCR20(SWSTYLE)=0 并回读校验 → 锁定 8 字节描述符 + 16 位 init block，避免上一份 OS 留下的风格 |
| MAC | 从 CSR12-14 读，带合法性校验（全 0/全 F/组播位）；删掉写死的 `52:54:00:12:34:56`，读不到才回退 `02:00:00:00:00:01` |
| 布局判定 | 删除伪概念 `pnet_layout`（"LANCE vs PCnet-PCI"）与 LANCE 专用 ring 区 `0x506000`：两种硬件都是同一套 16 位格式 |
| RX | 只认 OWN 完成位。旧代码把"OWN 仍置位但 STP\|ENP=1"也当完成，会把芯片正在写的描述符抢走；补 STP/ERR 检查、MCNT 取低 12 位、重挂时先写 BCNT 再发布 OWN |
| TX | 等待 OWN 归还（同步发送）+ 检查 ERR 状态，描述符不会在芯片读它时被重写；短帧补到 60 字节 |
| INIT | 等 `IDON` **或** `ERR`，出错明确报错返回；用 CSR76/78 回读 RCVRL/XMTRL，验证 ring 长度编码 `log2(n)<<29` 被芯片正确解析 |
| 诊断 | 新增 `nettest`、`ifconfig`；`netdiag` 增加 `rx_errors / rx_dropped / bridge` |

## 4. 协议栈修复（`src/netstack.c`）

| 位置 | 问题 | 修复 |
|---|---|---|
| TCP 收包 | 固定按 20 字节取头，忽略 data offset | 用 `t[12]>>4` 的真实头长 |
| TCP 发送 | 发完 GET 之后 `seq` 不推进，后续 ACK 全是旧序号 | `tcp_do_send()` 按 SYN / 数据 / FIN 推进 seq |
| TCP 收包 | 只比对目的端口，不校验对端 IP/端口 | 加 peer IP + sport 校验 |
| DNS 题目段 | 压缩指针后偏移多算 1（`+5` 当 `+4`） | 统一用 `dns_skip_name()` |
| DNS 答案名 | 压缩指针后又多 `off++`，答案整体错位 | 同上 |
| 配置 | 切 IP 后 ARP 缓存仍指向旧网关 | `net_set_config()` 里失效缓存 |

## 5. 顺带修掉的构建阻断

| 文件 | 问题 | 修复 |
|---|---|---|
| `src/rmode.s:97,102` | `.MARK 0x44` —— 文件顶部定义的是局部宏 `MARK`，`.mark` 不是 gas 伪指令 → `Error: unknown pseudo-op` | 改回 `MARK 0x44/0x45` |
| `extapp/build_ce.sh`、`build_tool.sh` | 硬编码 `F:\Tools\MSY32\...\mingw32\bin`；该 gcc 16.2.0 在本机 cc1 崩溃：exit 1、不产出 .o、**无任何报错**，构建停在 `== building hello.ce ==` | 新增 `extapp/toolchain.sh`：一行源码烟雾测试后按候选目录挑选可用工具链（现命中 `L:\mingw64\mingw64\bin`），结果缓存；`TOOLCHAIN_BIN=` 可覆盖 |
| 同上 + `build.sh` | 父 shell 传来空的 `TMP/TEMP/TMPDIR` → mingw gcc 回退到 `C:\Windows`，报 `Cannot create temporary file in C:\Windows\: Permission denied` | 统一把 TMP/TEMP/TMPDIR 指到工程内 `build/tmp` |

## 6. 实机验收（QEMU 11.1.0，`-device pcnet,mac=52:54:00:11:22:33`）

```
[net] pcnet bus=0 dev=3 fn=0 id=0x20001022 io=0x0000C000 cmd=0x00000107
[net] io_base=0x0000C000 width=16-bit
[net] BCR20(SWSTYLE)=0x00000200 (16-bit descriptors/init block)
[net] MAC=0x00000052:0x00000054:0x00000000:0x00000011:0x00000022:0x00000033
[net] rings parsed by chip: RX=8 TX=4
[net] csr0=0x000001B3 net_ready=1
```

- `width=16-bit`：16 位 CSR 通路成立（旧版必然落到 32 位）。
- `MAC=52:54:00:11:22:33`：就是命令行传入的值，证明 CSR12-14 解析正确（旧版恒为 52:54:00:12:34:56）。
- `nettest`：

```
nettest: mac=52:54:00:11:22:33 ip=10.0.2.15 gw=10.0.2.2 dns=10.0.2.3 (csr0=435)
  arp  gateway ................ PASS (52:55:0a:00:02:02)
  icmp gateway ................ PASS
  dns  example.com ............ PASS (172.66.147.243)
nettest: 0 failure(s)
```

- `curl http://10.0.2.2:8080/test.txt` → 客户机 `--- 15 bytes ---`，
  宿主 `http.server` 记录 `"GET /test.txt HTTP/1.0" 200`（TX/RX/ARP/TCP 全链路）。
- `netdiag`：`tx_calls=10 tx_last=0 rx_frames=9 rx_errors=0`，
  `desc_tx0=0x35032A0`（OWN 已归还，STP|ENP 置位）、`desc_rx0=0x805000A0`（已重新挂给芯片）。

## 7. 复现/回归

```sh
sh build.sh                      # 全量重建（内核 + ISO）
qemu-system-i386 -cdrom catos.iso -m 256 \
  -netdev user,id=n0 -device pcnet,netdev=n0,mac=52:54:00:11:22:33 \
  -monitor tcp:127.0.0.1:4444,server,nowait -serial file:qemu-serial.log -display none
python build/screen.py cmd nettest      # 读 VGA + sendkey
python build/screen.py cmd "curl http://10.0.2.2:8080/test.txt"
```

## 8. 已知边界（本次未动）

- RX 仍是轮询（无中断）。TCP 已是 4 条并发连接 + 停等重传（指数退避），
  但**没有乱序缓存**：乱序段被丢弃后依赖对端重传。
- ~~VMware 侧默认 IP 仍写死 `192.168.64.10/24`~~ —— 已在第 10 节移除，改为
  DHCP 自动获取 + `ifconfig` 手动覆盖。
- `net_dns_lookup` 仍是单发缓冲；UDP 接收不校验目的端口。

---

## 9. curl / 公网访问修复（第二轮）

### 9.1 现象

`nettest`（ARP / ICMP / DNS）全 PASS，`curl http://10.0.2.2:8080/...` 也正常，
但 `curl http://example.com/`、`curl www.baidu.com` 一律 `curl: error -3`（connect failed）。
抓包看**连一个 SYN 都没发出去**。

### 9.2 根因

| # | 位置 | 根因 |
|---|---|---|
| 1 | `sock_connect()` | 连接前无条件 `arp_resolve(peer, mac)`。slirp 只对自己所在的 10.0.2.0/24 代理 ARP，公网地址必然 3×30 万次轮询后失败 —— 在 `ip_send()` 的网关路由生效之前就返回 -1 |
| 2 | `sock_connect()` | 失败后不重置 `state`：`TCP_SYN_SENT` 槽位永久泄漏，连续 4 次失败后再也 `sock_open()` 不到连接 |
| 3 | `tcp_handle()` | 不认 RST：服务器拒绝端口或主动中止时要等满 10 s 超时 |
| 4 | `sock_recv()` | 接收窗口降到 0 后不再发窗口更新：响应大于 4 KiB 时对端停在零窗口，双方互等（死锁） |
| 5 | `dns_build_qname()` | 没有长度上限，超长主机名会写爆 512 字节栈缓冲 |
| 6 | `http_parse_url()` | 只认 `http://`；Host 头从 `url+7` 硬编码偏移取，裸主机名必错；3xx 一律返回 -4 |
| 7 | `run-qemu.bat` | QEMU 路径写死 `D:\Tools\qemu`，本机实际在 `F:\Tools\qemu`，双击启动直接失败 |

### 9.3 修复清单

| 位置 | 改动 |
|---|---|
| `sock_connect()` | 删除连接前的 ARP，路由统一交给 `ip_send()`（同 /24 直连 ARP，其余走网关）；失败路径复位 `TCP_CLOSED` 并清空收发缓冲；SYN 超时 5 s → 10 s |
| `tcp_handle()` | 加 RST 处理：收到 RST 立即 `TCP_CLOSED`，`connect` 快速失败 |
| `sock_recv()` | 窗口从「< MSS 余量」恢复时主动发一个窗口更新 ACK，避免 >4 KiB 响应死锁 |
| `sock_send()` | 重传计时器放弃（state 变 CLOSED）后不再继续发新数据 |
| `dns_build_qname()` | 加 `cap` 参数与 label 长度校验（1..63），超长返回 -1 |
| `http_parse_url()` | 支持裸主机名 `host[:port][/path]`；显式拒绝 `https://` 与其它 scheme；host 拷贝到出参，Host 头不再二次扫描 URL |
| `net_http_get()` | 接收缓冲 4096 → 8192；读超时 5 s → 10 s；**任何可解析的 HTTP 状态都连 body 一起返回**（301/404 不再当网络故障），与 `curl` 不带 `-f` 的行为一致 |
| `include/net.h` | 错误码注释同步（-4 现在只表示「不是 HTTP 响应」） |
| `src/shell.c` / `extapp/curl.c` | 错误码提示改为 `-1=NIC/URL -2=host -3=connect -4=not-http -5=empty -6=send`；usage 支持裸主机名 |
| `run-qemu.bat` | QEMU 路径改为「F 盘 → D 盘 → PATH」依次探测 |

### 9.4 验收（QEMU slirp + 宿主机 `http.server:8080`）

| 命令 | 结果 |
|---|---|
| `curl http://10.0.2.2:8080/test.txt` | `30 bytes`，正文两行 ✓（回归） |
| `curl 10.0.2.2:8080/test.txt` | `30 bytes` ✓（裸主机名） |
| `curl www.baidu.com` | `7195 bytes`，百度首页 HTML ✓（公网 TCP + HTTP） |
| `curl http://www.baidu.com/this-path-should-404` | `218 bytes`，404 页面正文 ✓（非 2xx 也显示） |
| `curl neverssl.com` | SYN 已按网关 MAC 发出，本机无国际出口故无 SYN+ACK —— 环境限制，不是协议栈问题 |
| `nettest` | ARP / ICMP / DNS 仍全 PASS |

抓包（`-object filter-dump,id=f1,netdev=n0,file=build/net.pcap`）确认：

- 所有 IP/TCP 校验和 `calc=ffff`；
- 公网 SYN 的以太网目的地址是网关 `52:55:0a:00:02:02`（修复前根本没有 SYN 发出）；
- 公网握手完整：`SYN → SYN+ACK → ACK → GET → 200/302/404`；大响应时窗口能正常回涨。

### 9.5 遗留边界

- 无 TLS：`https://` 直接拒绝（需要 TLS 栈，不在本轮范围）。
- 不跟随 3xx：返回重定向响应体；需要跟随的话下一轮加 `Location` 解析。
- 响应上限 8 KiB（`net_http_get` 内部缓冲），超出截断。
- 分块传输（`Transfer-Encoding: chunked`）未解码，按原始 chunk 文本返回。

---

## 10. 第三轮：QEMU 下 `curl: error -3` 的真正根因（IP 配错网段）

### 10.1 现象

截图：开机横幅 `net: AMD PCnet-PCI up (192.168.64.10)`，
`curl baidu.com` / `curl http://baidu.com` 都是 `curl: error -3`（connect failed），
但同一台 QEMU 里 `nettest` 的 ARP/ICMP/DNS 竟然全 PASS。

### 10.2 根因

`src/net.c` 用 `netdbg_behind_bridge = (pnet_bus != 0)` 判断「是否 VMware」，
成立时把 IP 写死成 `192.168.64.10 / gw 192.168.64.1 / dns 192.168.64.2`。

问题：**QEMU 的 PCnet 也挂在 PCI-PCI 桥后面的 01 号总线上**（串口日志
`[net] pcnet bus=0 dev=3 fn=0`，需展开桥才算到），所以 `pnet_bus != 0`
在 QEMU 里同样成立 → 客户机把自己配到 `192.168.64.0/24`。

这个网段上没有任何设备：

- ARP 网关（192.168.64.1）无人应答……但 `nettest` 之所以「PASS」，是因为
  slirp 会对**任意 ARP** 做代理应答（含网关 MAC），所以探测看起来正常；
- DNS 查询发给 192.168.64.2，slirp 不代理该地址 → 无响应；
- `curl` 解析主机名失败/或 TCP SYN 发到网关，源地址是 192.168.64.10，
  slirp 不认这个网段，直接丢弃 → 永远收不到 SYN+ACK → `error -3`。

一句话：**把「有桥」当成「是 VMware」是错的**，QEMU 也有桥。

### 10.3 修复

| 文件 | 改动 |
|---|---|
| `src/net.c` | 删除 `pnet_bus != 0 → VMware` 的推断，`netdbg_behind_bridge` 恒为 0；默认配置统一为 slirp 的 `10.0.2.15 / 10.0.2.2 / 10.0.2.3` |
| `src/netstack.c` | 新增 `net_dhcp_configure()`：广播 DISCOVER → 收 OFFER → 单播/广播 REQUEST → 收 ACK，从选项 3/6 取网关和 DNS，回填 `net_set_config()`。QEMU 秒回同一地址；VMware/VirtualBox/Bochs/真实 LAN 则拿到真实地址，不再依赖任何硬编码猜测 |
| `src/net.c`（init 末尾） | NIC START 后调用 `net_dhcp_configure()`；失败则保留 `10.0.2.15/24` 并在串口提示用 `ifconfig` 手动改 |
| `src/net.c`（`net_selftest`） | 新增第 4 项 `route ip/gw same /24`：网关和自己不在同一 /24 时直接判 FAIL —— 正是本次「看起来全 PASS 却上不了网」的那类配置错误 |
| `include/net.h` | 导出 `net_dhcp_configure()` |

### 10.4 验收

| 项 | 结果 |
|---|---|
| 开机横幅 | `net: AMD PCnet-PCI up (10.0.2.15)` ✓（不再出现 192.168.64.10） |
| `nettest` | ARP / ICMP / DNS / route 四项全 PASS，`0 failure(s)` |
| `curl http://baidu.com` | `--- 57 bytes ---`，返回 `301 Moved Permanently` 正文 ✓ |
| `curl http://www.baidu.com` | 首页 HTML ✓ |

串口：`[net] no DHCP lease, keeping default 10.0.2.15/24`（slirp 的 DHCP 走
UDP 广播，QEMU user-net 默认不代理 DHCP，这不影响静态回退）。

### 10.5 遗留边界

- `https://` 仍不支持（无 TLS），`curl https://...` 会直接报错。
- 3xx 不自动跟随，只返回重定向正文。
- 若换到 VMware NAT 而 DHCP 又没应答，需手动 `ifconfig <ip> <gw> <dns>`；
  `nettest` 的 route 项会立刻指出问题。

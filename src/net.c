/* =====================================================================
 * net.c - NE2000 (RTL8029) 网卡驱动 + 最小 TCP/IP 协议栈 (ARP + IPv4 + ICMP)
 *
 * 功能:
 *   - PCI 扫描定位 NE2000 兼容网卡 (10EC:8029), 初始化寄存器
 *   - 以太网帧收发 (轮询模式, 通过网卡内部缓冲 + 远程 DMA, 不依赖 guest DMA)
 *   - ARP: 应答本机 ARP 请求; 主动解析网关 MAC
 *   - ICMP: 应答 echo request; ping 命令发起 echo 并等待回复
 *
 * 背景: 原先基于 RTL8139 的实现, 在 QEMU 11.1.0 中 pci_dma_read/Write
 *       读取 guest 物理内存内容异常 (monitor 验证物理内容正确但网卡 DMA
 *       读到全 0), 导致发送帧全 0、ping 不通。NE2000 使用网卡内部缓冲,
 *       经远程 DMA 与 CPU 交换数据, 完全绕开该问题 (已实测帧内容正确)。
 * =====================================================================*/
#include <stdint.h>
#include "net.h"
#include "klog.h"
#include "paging.h"
#include "proc.h"
#include "tls.h"
#include "http.h"
#include "io.h"

/* The reference kernel had its own tiny libc and a 100 Hz `net_now()`
 * counter; the port supplies both here. */
static void net_memcpy(void *d, const void *s, int n)
{
	uint8_t *dd = (uint8_t *)d;
	const uint8_t *ss = (const uint8_t *)s;
	while (n-- > 0) *dd++ = *ss++;
}
static void net_memzero(void *d, int n)
{
	uint8_t *dd = (uint8_t *)d;
	while (n-- > 0) *dd++ = 0;
}
static uint32_t net_now(void) { return proc_ticks(); }

static int  e1000_init(void);
static int  pcnet_init(void);
static int  rtl8139_init(void);
static int  ne2k_init(void);
static int  rtl_ok;
static void rtl8139_poll_rx(void);
static int  tcp_send(uint16_t flags, const uint8_t *data, int len,
                     const uint8_t *dip, uint16_t dstp);
static void plog(const char *s);

/* ---------------- PCI 配置空间 ---------------- */
#define PCI_CFG_ADDR  0xCF8
#define PCI_CFG_DATA  0xCFC

/* 端口 IO 内联 */
static inline void io_out_b(uint16_t p, uint8_t v)
{
	__asm__ volatile("outb %0, %1" : : "a"(v), "d"((uint16_t)p));
}
static inline uint8_t io_in_b(uint16_t p)
{
	uint8_t v;
	__asm__ volatile("inb %1, %0" : "=a"(v) : "d"((uint16_t)p));
	return v;
}
static inline void io_out_w(uint16_t p, uint16_t v)
{
	__asm__ volatile("outw %0, %1" : : "a"(v), "d"((uint16_t)p));
}
static inline uint16_t io_in_w(uint16_t p)
{
	uint16_t v;
	__asm__ volatile("inw %1, %0" : "=a"(v) : "d"((uint16_t)p));
	return v;
}
static inline void io_out_l(uint16_t p, uint32_t v)
{
	__asm__ volatile("outl %0, %1" : : "a"(v), "d"((uint16_t)p));
}
static inline uint32_t io_in_l(uint16_t p)
{
	uint32_t v;
	__asm__ volatile("inl %1, %0" : "=a"(v) : "d"((uint16_t)p));
	return v;
}

static uint32_t net_pci_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
	uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11)
		| ((uint32_t)fn << 8) | (reg & 0xFC);
	io_out_l(PCI_CFG_ADDR, addr);
	return io_in_l(PCI_CFG_DATA);
}

static inline void net_pci_write(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t val)
{
	uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) |
		((uint32_t)fn << 8) | (reg & 0xFC);
	io_out_l(PCI_CFG_ADDR, addr);
	io_out_l(PCI_CFG_DATA, val);
}

/* ---------------- NE2000 寄存器偏移 (I/O) ---------------- */
#define NE_CR      0x00   /* 命令寄存器 */
#define NE_PSTART  0x01   /* 页0: 接收缓冲起始页 */
#define NE_PSTOP   0x02   /* 页0: 接收缓冲结束页 */
#define NE_BNRY    0x03   /* 页0: 边界(读指针) */
#define NE_TPSR    0x04   /* 页0: 发送缓冲起始页 */
#define NE_TCNT0   0x05   /* 页0: 发送字节数低 */
#define NE_TCNT1   0x06   /* 页0: 发送字节数高 */
#define NE_ISR     0x07   /* 页0: 中断状态 */
#define NE_RSAR0   0x08   /* 页0: 远程DMA 起始地址低 */
#define NE_RSAR1   0x09   /* 页0: 远程DMA 起始地址高 */
#define NE_RBCR0   0x0A   /* 页0: 远程DMA 字节数低 */
#define NE_RBCR1   0x0B   /* 页0: 远程DMA 字节数高 */
#define NE_RCR     0x0C   /* 页0: 接收配置 */
#define NE_TCR     0x0D   /* 页0: 发送配置 */
#define NE_DCR     0x0E   /* 页0: 数据配置 */
#define NE_DATA    0x10   /* 远程 DMA 数据端口 */
#define NE_RESET   0x1F   /* 复位端口 */

/* CR 位 */
#define NE_CR_STP    0x01   /* 停止 */
#define NE_CR_STA    0x02   /* 启动 */
#define NE_CR_TX     0x04   /* 发送 */
#define NE_CR_RREAD  0x08   /* 远程DMA 读 */
#define NE_CR_RWRITE 0x10   /* 远程DMA 写 */
#define NE_CR_RD2    0x20   /* 远程DMA 模式 */
#define NE_CR_PS0    0x40   /* 页0 */
#define NE_CR_PS1    0x80   /* 页1 (实际 QEMU 用 cmd>>6 取页, PS0=1 即页1) */

/* ---------------- 全局状态 ---------------- */
int  net_ready = 0;
static uint16_t ne2k_io = 0;
static uint8_t  ne2k_start = 0x46;   /* 接收缓冲起始页 */
static uint8_t  ne2k_stop  = 0x60;   /* 接收缓冲结束页 */
uint8_t  net_mac[6];
uint8_t  net_our_ip[4] = {10, 0, 2, 15};   /* QEMU user 网络默认 */

/* 收发缓冲 (身份映射区, 物理=虚拟) */
static uint8_t *net_tx = (uint8_t*)0x2B6A00;
static uint8_t *net_rx = (uint8_t*)0x2B6C00;

/* ARP 缓存: 网关 MAC (10.0.2.2) */
static int  net_arp_have = 0;
static uint8_t  net_arp_mac[6];
static uint8_t  net_arp_ip[4] = {10, 0, 2, 2};

/* ping 状态 */
/* 收发统计 (诊断) */
static int  net_tx_cnt = 0;
static int  net_rx_cnt = 0;
static int  net_arp_rx_cnt = 0;
static int  net_ip_rx_cnt = 0;
static int  net_icmp_tx_cnt = 0;

static int  net_ping_wait = 0;

/* 调试变量 */
/* PCnet 调试变量 */

/* e1000 状态变量 (定义在文件头, 供 net_send_frame 分派) */
static int  e1000_ok = 0;
static uint32_t e1000_mmio = 0;
static int  e1000_rx_next = 0;
static int  e1000_tx_next = 0;

/* e1000 前向声明 (定义在文件后部) */
static int  e1000_init(void);
static int  e1000_send(uint8_t *frame, int len);
static void e1000_poll_rx(void);
static void net_handle_frame(uint8_t *dst, int len);
 void net_poll(void);          /* 前向声明 (定义在文件后部) */
static void dns_handle(uint8_t *udp, int udp_len);

/* ---- PCnet/Am79c970a (AMD Lance) 状态 ---- */
static int  pcnet_ok = 0;
static uint16_t pcnet_io = 0;
static int  pcnet_rx_next = 0;
static int  pcnet_tx_next = 0;
static int  pcnet_init(void);
static int  pcnet_send(uint8_t *frame, int len);
static void pcnet_poll_rx(void);

static int  net_ping_ok = 0;
static uint8_t  net_ping_dst[4];
static uint16_t net_ping_id = 0x1234;
static uint16_t net_ping_seq = 1;
static int  net_ping_t0 = 0;      /* ping 发出时刻 (RTT 计算) */

/* ---------------- TCP (HTTP 客户端, 最小实现) ---------------- */
/* 固定缓冲: PCnet 收发区止于 0x2C6200, 之后为身份映射空闲 RAM */
#define TCP_TX_BUF   0x2C7000      /* IP+TCP 组包缓冲 2KB */
#define TCP_RX_BUF   0x2C7800      /* legacy marker (tcp_rxstore in .bss now) */
/* S3: TLS records are up to 16 KiB and certificate chains often exceed 4 KiB.
 * 4 connections x 32 KiB = 128 KiB in .bss, acceptable on 64 MiB QEMU. */
#define TCP_RX_MAX   32768

/* Phase 6b: TCP connection table.
 *
 * Each slot owns its sequence state and a private receive buffer, so several
 * connections can be open at once.  The transmit buffer stays shared because
 * every send is built and pushed synchronously.  The macros below map the
 * original single-connection names onto "the connection currently being
 * serviced" (cur_conn); with one active connection the data path is byte
 * for byte identical to the old code. */
#define TCP_MAX_CONN 4

typedef struct {
    int      used;
    int      state;              /* 0=idle 1=SYN_SENT 2=ESTAB 4=done */
    uint32_t seq, ack;
    uint16_t srcp, dstp;
    uint8_t  dip[4];
    int      rx_len;
    uint8_t *rxbuf;

    /* Phase 15: retransmission state for the last segment this side sent.
     * Without it a single dropped packet leaves both ends waiting forever --
     * net_tick() used to be an empty function. */
    uint8_t  rtx_data[1024];
    int      rtx_len;
    uint32_t rtx_seq;            /* sequence number of that segment */
    uint16_t rtx_flags;
    uint32_t rtx_time;           /* tick when it was (re)sent */
    int      rtx_tries;
    int      awaiting_ack;
} tcp_conn_t;

static tcp_conn_t conns[TCP_MAX_CONN];
static uint8_t    tcp_rxstore[TCP_MAX_CONN][TCP_RX_MAX];
static int        cur_conn;
static int        tcp_tab_ready;

static uint8_t *tcp_txbuf = (uint8_t*)TCP_TX_BUF;

#define tcp_state  (conns[cur_conn].state)
#define tcp_seq    (conns[cur_conn].seq)
#define tcp_ack    (conns[cur_conn].ack)
#define tcp_srcp   (conns[cur_conn].srcp)
#define tcp_dstp   (conns[cur_conn].dstp)
#define tcp_dip    (conns[cur_conn].dip)
#define tcp_rx_len (conns[cur_conn].rx_len)
#define tcp_rxbuf  (conns[cur_conn].rxbuf)

static void tcp_table_init(void) {
    if (tcp_tab_ready) return;
    for (int i = 0; i < TCP_MAX_CONN; i++) {
        conns[i].used = 0;
        conns[i].state = 0;
        conns[i].seq = 0x12340000u;
        conns[i].ack = 0;
        conns[i].srcp = (uint16_t)(0xE000 + i);   /* one port per slot */
        conns[i].dstp = 0;
        conns[i].rx_len = 0;
        conns[i].rxbuf = tcp_rxstore[i];
    }
    cur_conn = 0;
    tcp_tab_ready = 1;
}

static int tcp_slot_alloc(void) {
    tcp_table_init();
    for (int i = 0; i < TCP_MAX_CONN; i++) {
        if (!conns[i].used) {
            conns[i].used = 1;
            conns[i].state = 0;
            conns[i].rx_len = 0;
            conns[i].ack = 0;
            return i;
        }
    }
    return -1;
}

static void tcp_slot_free(int slot) {
    if (slot < 0 || slot >= TCP_MAX_CONN) return;
    conns[slot].used = 0;
    conns[slot].state = 0;
    conns[slot].rx_len = 0;
}

int net_tcp_conn_active(void) {
    int n = 0;
    tcp_table_init();
    for (int i = 0; i < TCP_MAX_CONN; i++)
        if (conns[i].used && conns[i].state != 0) n++;
    return n;
}

/* Phase 15 self-test: fabricate a connection with an overdue segment and
 * verify net_tick() actually retransmits it, then that five failures retire
 * the connection.  No real peer is needed, so this checks the timer logic
 * even on a network with no server to talk to.
 * Returns 0 on success and writes a short report into out. */
int net_tcp_selftest(char *out, int cap) {
    int o = 0;
    tcp_table_init();

    int slot = -1;
    for (int i = 0; i < TCP_MAX_CONN; i++)
        if (!conns[i].used) { slot = i; break; }
    if (slot < 0) {
        const char *m = "no free slot";
        while (m[o] && o < cap - 1) { out[o] = m[o]; o++; }
        out[o] = 0;
        return -1;
    }

    tcp_conn_t *c = &conns[slot];
    c->used = 1;
    c->state = 2;                       /* ESTAB */
    c->srcp = (uint16_t)(0xE000 + slot);
    c->dstp = 9;
    c->dip[0] = 10; c->dip[1] = 0; c->dip[2] = 2; c->dip[3] = 99;
    c->rtx_len = 0;
    c->rtx_flags = 0x10;                /* bare ACK: nothing to corrupt */
    c->rtx_seq = c->seq = 0x1000;
    c->rtx_tries = 0;
    c->awaiting_ack = 1;
    c->rtx_time = net_now() - 1000;     /* long overdue */

    net_tick();
    int after_one = c->rtx_tries;

    /* now pretend four more rounds went by without an ACK */
    int rounds = 0;
    for (int i = 0; i < 8 && c->state == 2; i++) {
        c->rtx_time = net_now() - 1000;
        net_tick();
        rounds++;
    }
    int retired = (c->state == 4);

    c->used = 0;
    c->state = 0;
    c->awaiting_ack = 0;

    const char *m = (after_one == 1 && retired)
                  ? "retransmit ok (1 after timeout, retired after 5)"
                  : (after_one != 1 ? "FAIL: timer did not fire"
                                    : "FAIL: never retired the dead link");
    while (m[o] && o < cap - 1) { out[o] = m[o]; o++; }
    out[o] = 0;
    return (after_one == 1 && retired) ? 0 : -1;
}

/* Fill `out` with up to max "slot:state:rx" lines; returns the slot count. */
int net_tcp_conn_dump(char *out, int max) {
    int o = 0;
    tcp_table_init();
    for (int i = 0; i < TCP_MAX_CONN && o < max - 32; i++) {
        const char *st;
        switch (conns[i].state) {
        case 0: st = "free";     break;
        case 1: st = "SYN_SENT"; break;
        case 2: st = "ESTAB";    break;
        case 4: st = "CLOSED";   break;
        default: st = "?";       break;
        }
        if (!conns[i].used) st = "unused";
        out[o++] = (char)('0' + i);
        out[o++] = ':';
        while (*st) out[o++] = *st++;
        out[o++] = ':';
        {
            int v = conns[i].rx_len, n = 0;
            char b[12];
            if (!v) b[n++] = '0';
            while (v > 0) { b[n++] = (char)('0' + v % 10); v /= 10; }
            while (n) out[o++] = b[--n];
        }
        out[o++] = ' ';
    }
    out[o] = 0;
    return TCP_MAX_CONN;
}
static void net_tcp_handle(uint8_t *frame, int len);

/* ---------------- UDP / DHCP 状态 ---------------- */
static uint8_t  net_udp_pkt[600];        /* DHCP 等 payload 构造缓冲 */
static uint8_t  net_udp_tx[600];        /* UDP 组包输出缓冲 (与 payload 隔离, 防别名覆盖) */
static uint8_t  net_udp_hdr[640];       /* UDP 校验和伪头部临时缓冲 */
static uint32_t dhcp_xid   = 0x12345678; /* DHCP 事务 ID */
static int  dhcp_phase = 0;          /* 0=idle, 1=已收 OFFER, 2=已收 ACK */
static int  dhcp_wait  = 0;          /* 1=等待响应 */
static uint8_t  dhcp_srv[4]    = {0,0,0,0}; /* DHCP 服务器 IP */
static uint8_t  dhcp_reqip[4]  = {0,0,0,0}; /* OFFER 建议 IP */
uint8_t  net_gw_ip[4]   = {0,0,0,0}; /* DHCP option 3 (网关) */
uint8_t  net_dns_ip[4] = {0,0,0,0}; /* DHCP option 6 (DNS 服务器) */
static int  dns_manual = 0;         /* 1=用户手动设置 (DHCP 不覆盖) */

/* ---------------- DNS (UDP:53) ---------------- */
static int  dns_wait  = 0;          /* 1=等待响应 */
static int  dns_done  = 0;          /* 1=已收到有效应答 */
static uint32_t dns_txid  = 0x11112222; /* 事务 ID */
static uint8_t  dns_name[64];           /* 当前查询域名 */
static uint8_t  dns_rx_ip[4] = {0,0,0,0}; /* 解析结果 */
#define DNS_SPORT 0x5353             /* 本机 DNS 客户端源端口 */
static int  dns_pkt_cnt = 0;        /* 调试: 收到 dport==DNS_SPORT 的包数 */
static int  dns_id_miss = 0;        /* 调试: txid 不匹配数 */
static int  dns_parse_fail = 0;     /* 调试: 解析失败数 */

/* ---------------- 校验和 ---------------- */
static uint16_t net_cksum(uint8_t *data, int len)
{
	uint32_t sum = 0;
	while (len > 1) {
		sum += ((uint16_t)data[0] << 8) | data[1];
		data += 2; len -= 2;
	}
	if (len) sum += (uint16_t)data[0] << 8;
	while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
	return (uint16_t)~sum;
}

/* ---------------- NE2000 底层操作 ---------------- */
static inline void ne2k_outb(uint16_t reg, uint8_t v) { io_out_b(ne2k_io + reg, v); }
static inline uint8_t  ne2k_inb(uint16_t reg) { return io_in_b(ne2k_io + reg); }

/* 远程 DMA 写 len 字节到内部缓冲 off (off 为 16 位内部地址) */
static void ne2k_rdma_write(uint16_t off, uint8_t *data, int len)
{
	int i;
	ne2k_outb(NE_CR, NE_CR_STP | NE_CR_RD2);  /* 页0 停止 (RSAR/RBCR 在页0) */
	ne2k_outb(NE_RSAR0, (uint8_t)(off & 0xFF));
	ne2k_outb(NE_RSAR1, (uint8_t)(off >> 8));
	ne2k_outb(NE_RBCR0, (uint8_t)(len & 0xFF));
	ne2k_outb(NE_RBCR1, (uint8_t)((len >> 8) & 0xFF));
	ne2k_outb(NE_CR, NE_CR_RWRITE | NE_CR_STA | NE_CR_RD2);
	for (i = 0; i < len; i += 2) {
		uint16_t w = (uint16_t)(data[i] | (data[i + 1] << 8));
		io_out_w(ne2k_io + NE_DATA, w);
	}
}

/* 远程 DMA 读 len 字节从内部缓冲 off 到 data */
static void ne2k_rdma_read(uint16_t off, uint8_t *data, int len)
{
	int i;
	ne2k_outb(NE_CR, NE_CR_STP | NE_CR_RD2);  /* 页0 停止 */
	ne2k_outb(NE_RSAR0, (uint8_t)(off & 0xFF));
	ne2k_outb(NE_RSAR1, (uint8_t)(off >> 8));
	ne2k_outb(NE_RBCR0, (uint8_t)(len & 0xFF));
	ne2k_outb(NE_RBCR1, (uint8_t)((len >> 8) & 0xFF));
	ne2k_outb(NE_CR, NE_CR_RREAD | NE_CR_STA | NE_CR_RD2);
	for (i = 0; i < len; i += 2) {
		uint16_t w = io_in_w(ne2k_io + NE_DATA);
		data[i] = (uint8_t)(w & 0xFF);
		if (i + 1 < len) data[i + 1] = (uint8_t)(w >> 8);
	}
}

/* 发送一帧 (frame 为完整以太网帧, len 为长度, 不足 60 补零) */
static int ne2k_send(uint8_t *frame, int len)
{
	int i;
	if (!ne2k_io || len > 1500) return -1;
	if (len < 60) {
		for (i = len; i < 60; i++) frame[i] = 0;
		len = 60;
	}
	/* 发送长度 (页0) */
	ne2k_outb(NE_TCNT0, (uint8_t)(len & 0xFF));
	ne2k_outb(NE_TCNT1, (uint8_t)((len >> 8) & 0xFF));
	/* 远程 DMA 写帧到 TPSR 页 (0x4000) */
	ne2k_rdma_write(0x4000, frame, len);
	/* 触发发送: TX | STA | RD2 */
	ne2k_outb(NE_CR, NE_CR_TX | NE_CR_STA | NE_CR_RD2);
	return 0;
}

/* ---------------- 以太网帧发送 ---------------- */
static int net_send_frame(const uint8_t *dst_mac, uint16_t ether_type, const uint8_t *payload, int len)
{
	int i;
	if (!net_ready || len > 1500) return -1;
	for (i = 0; i < 6; i++) net_tx[i] = dst_mac[i];
	for (i = 0; i < 6; i++) net_tx[6 + i] = net_mac[i];
	net_tx[12] = (uint8_t)(ether_type >> 8);
	net_tx[13] = (uint8_t)(ether_type & 0xFF);
	for (i = 0; i < len; i++) net_tx[14 + i] = payload[i];
	if (e1000_ok) {
		if (e1000_send(net_tx, 14 + len) == 0)
			net_tx_cnt++;
	} else if (pcnet_ok) {
		if (pcnet_send(net_tx, 14 + len) == 0)
			net_tx_cnt++;
	} else if (ne2k_send(net_tx, 14 + len) == 0) {
		net_tx_cnt++;
	}
	return 0;
}

/* ---------------- ARP ---------------- */
static void net_arp_reply(uint8_t *frame, int len)
{
	uint8_t payload[42];
	int i;
	/* frame: eth(14) + arp(28), 其中 sha/spa 在 arp 头 8-27 */
	uint8_t *arp = frame + 14;
	uint8_t target_mac[6], target_ip[4];
	uint16_t op = (uint16_t)((arp[6] << 8) | arp[7]);
	if (op != 1) return;                 /* 只应答请求 */
	if (arp[4] != 6 || arp[5] != 4) return;
	if (arp[14] != 10 || arp[15] != 0) return;   /* 只响应 10.0.0.0/8 段的 ARP 请求 */
	for (i = 0; i < 6; i++) target_mac[i] = arp[8 + i];   /* sender MAC */
	for (i = 0; i < 4; i++) target_ip[i] = arp[14 + i];   /* sender IP */
	/* 构造 ARP 应答: eth 头 */
	payload[0] = 0x00; payload[1] = 0x01;   /* htype */
	payload[2] = 0x08; payload[3] = 0x00;   /* ptype */
	payload[4] = 6; payload[5] = 4;
	payload[6] = 0x00; payload[7] = 0x02;   /* op=reply */
	for (i = 0; i < 6; i++) payload[8 + i] = net_mac[i];
	for (i = 0; i < 4; i++) payload[14 + i] = net_our_ip[i];
	for (i = 0; i < 6; i++) payload[18 + i] = target_mac[i];
	for (i = 0; i < 4; i++) payload[24 + i] = target_ip[i];
	net_send_frame(target_mac, 0x0806, payload, 28);
}

/* 解析网关 MAC: 广播 ARP 请求 */
static void net_arp_request(const uint8_t *target_ip)
{
	uint8_t payload[28];
	int i;
	/* One slot only: a mapping for another peer must be dropped before
	 * asking, otherwise the wait loops below see the stale "have" flag
	 * and send to the wrong MAC (that is how a DNS lookup used to
	 * inherit the gateway's address). */
	{
		int same = 1;
		for (i = 0; i < 4; i++)
			if (net_arp_ip[i] != target_ip[i]) same = 0;
		if (!same) net_arp_have = 0;
		for (i = 0; i < 4; i++) net_arp_ip[i] = target_ip[i];
	}
	payload[0] = 0x00; payload[1] = 0x01;
	payload[2] = 0x08; payload[3] = 0x00;
	payload[4] = 6; payload[5] = 4;
	payload[6] = 0x00; payload[7] = 0x01;   /* op=request */
	for (i = 0; i < 6; i++) payload[8 + i] = net_mac[i];
	for (i = 0; i < 4; i++) payload[14 + i] = net_our_ip[i];
	for (i = 0; i < 6; i++) payload[18 + i] = 0xFF;
	for (i = 0; i < 4; i++) payload[24 + i] = target_ip[i];
	{
		uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
		net_send_frame(bcast, 0x0806, payload, 28);
	}
	net_icmp_tx_cnt += 0;  /* (计数槽) */
}

/* ---------------- ICMP (IPv4) ---------------- */
static void net_icmp_reply(uint8_t *frame, int len)
{
	uint8_t payload[300];
	int i;
	uint8_t *ip = frame + 14;              /* IPv4 头 */
	uint8_t *icmp = frame + 14 + 20;       /* ICMP 头 */
	uint16_t tot_len;
	int icmp_len;
	uint8_t src[4], dst[4];
	uint8_t type = icmp[0];

	if (type != 8) return;             /* 只应答 echo request */
	/* 记录源/目的 IP */
	for (i = 0; i < 4; i++) src[i] = ip[12 + i];
	for (i = 0; i < 4; i++) dst[i] = ip[16 + i];
	tot_len = (uint16_t)((ip[2] << 8) | ip[3]);
	icmp_len = tot_len - 20;

	/* 构造 echo reply: eth + ip + icmp */
	for (i = 0; i < 14; i++) payload[i] = frame[i];   /* 保留 eth? 下面重填 */
	/* IP 头 (20 字节) */
	payload[14] = 0x45;
	payload[15] = 0x00;
	payload[16] = (uint8_t)(tot_len >> 8); payload[17] = (uint8_t)(tot_len & 0xFF);
	payload[18] = 0x00; payload[19] = 0x00;           /* id */
	payload[20] = 0x00; payload[21] = 0x00;           /* frag */
	payload[22] = 64;                                 /* ttl */
	payload[23] = 1;                                  /* ICMP */
	payload[24] = 0; payload[25] = 0;                 /* cksum 稍后 */
	for (i = 0; i < 4; i++) payload[26 + i] = dst[i]; /* src = 原目的 */
	for (i = 0; i < 4; i++) payload[30 + i] = src[i]; /* dst = 原源 */
	/* ICMP echo reply */
	payload[34] = 0x00;                               /* type=reply */
	payload[35] = 0x00;                               /* code */
	payload[36] = 0; payload[37] = 0;                 /* cksum 稍后 */
	for (i = 0; i < icmp_len - 8; i++) payload[38 + i] = icmp[8 + i];
	/* ICMP 校验和 */
	{
		uint16_t ck = net_cksum(&payload[34], icmp_len);
		payload[36] = (uint8_t)(ck >> 8); payload[37] = (uint8_t)(ck & 0xFF);
	}
	/* IP 校验和 */
	{
		uint16_t ck = net_cksum(&payload[14], 20);
		payload[24] = (uint8_t)(ck >> 8); payload[25] = (uint8_t)(ck & 0xFF);
	}
	/* 以太网帧 (目标 = 请求源 MAC = 原帧源 MAC) */
	net_send_frame(&frame[6], 0x0800, &payload[14], tot_len);
}

/* 处理收到的 ICMP echo reply (ping 完成) */
static void net_icmp_check_reply(uint8_t *frame, int len)
{
	uint8_t *ip = frame + 14;
	uint8_t *icmp = frame + 34;
	int i;
	if (icmp[0] != 0) return;          /* echo reply */
	if (ip[9] != 1) return;            /* protocol ICMP */
	/* 校验目的 IP 是否是我们 */
	for (i = 0; i < 4; i++) if (ip[16 + i] != net_our_ip[i]) return;
	if (net_ping_wait) {
		net_ping_ok = 1;
		net_ping_wait = 0;
		net_ping_t0 = net_now() - net_ping_t0;   /* 记录 RTT (net_now() 差) */
	}
}

/* ---------------- UDP (IPv4) ---------------- */
/* 发送 UDP 包 (指定目的 MAC): src_ip/dst_ip 各 4 字节, 完整 IP+UDP+data 组包后发送 */
static int net_udp_xmit_mac(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,
                             const uint8_t *data, int len, const uint8_t *dst_mac)
{
	uint8_t *p = net_udp_tx;   /* 独立组包缓冲, 防止 data 与组包区别名覆盖 */
	uint16_t udp_len = (uint16_t)(8 + len);
	uint16_t ck;
	int i;

	if (len > 560) return -1;
	if (!net_ready) return -1;

	/* IP 头 (20 字节) */
	p[0] = 0x45; p[1] = 0x00;
	p[2] = (uint8_t)((20 + udp_len) >> 8); p[3] = (uint8_t)((20 + udp_len) & 0xFF);
	p[4] = 0x00; p[5] = 0x00;
	p[6] = 0x00; p[7] = 0x00;
	p[8] = 64;
	p[9] = 17;                            /* UDP */
	p[10] = 0; p[11] = 0;
	for (i = 0; i < 4; i++) p[12 + i] = src_ip[i];
	for (i = 0; i < 4; i++) p[16 + i] = dst_ip[i];
	/* UDP 头 (8 字节) */
	p[20] = (uint8_t)(src_port >> 8); p[21] = (uint8_t)(src_port & 0xFF);
	p[22] = (uint8_t)(dst_port >> 8); p[23] = (uint8_t)(dst_port & 0xFF);
	p[24] = (uint8_t)(udp_len >> 8);  p[25] = (uint8_t)(udp_len & 0xFF);
	p[26] = 0; p[27] = 0;
	for (i = 0; i < len; i++) p[28 + i] = data[i];

	/* UDP 校验和: 伪头部(12) + UDP头(8) + 数据 */
	{
		uint8_t *hdr = net_udp_hdr;
		for (i = 0; i < 4; i++) hdr[i] = src_ip[i];
		for (i = 0; i < 4; i++) hdr[4 + i] = dst_ip[i];
		hdr[8] = 0; hdr[9] = 17;
		hdr[10] = (uint8_t)(udp_len >> 8); hdr[11] = (uint8_t)(udp_len & 0xFF);
		for (i = 0; i < 8; i++) hdr[12 + i] = p[20 + i];
		for (i = 0; i < len; i++) hdr[20 + i] = data[i];
		ck = net_cksum(hdr, 20 + len);
		p[26] = (uint8_t)(ck >> 8); p[27] = (uint8_t)(ck & 0xFF);
	}
	/* IP 校验和 */
	ck = net_cksum(p, 20);
	p[10] = (uint8_t)(ck >> 8); p[11] = (uint8_t)(ck & 0xFF);

	return net_send_frame(dst_mac, 0x0800, p, 20 + udp_len);
}

/* 发送 UDP 包 (广播 MAC, 原行为) */
int net_udp_xmit(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,
                 const uint8_t *data, int len)
{
	uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	return net_udp_xmit_mac(src_ip, dst_ip, src_port, dst_port, data, len, bcast);
}

/* 检查目的 IP 是否发给本机 (广播或本机地址) */
static int net_udp_dst_ok(uint8_t *dip)
{
	int i, is_bcast = 1;
	/* DHCP 等协议经广播响应 (255.255.255.255), 必须接受 */
	for (i = 0; i < 4; i++) {
		if (dip[i] != 255) { is_bcast = 0; break; }
	}
	if (is_bcast) return 1;
	for (i = 0; i < 4; i++) {
		if (dip[i] != net_our_ip[i]) return 0;
	}
	return 1;
}

/* ---------------- DHCP 客户端 ---------------- */
/* 构造 DHCP 消息 (BOOTP 头 + cookie + options), 返回总长度 */
static int dhcp_build(uint8_t *p, int msg_type, uint8_t *opt_server, uint8_t *opt_reqip)
{
	int i, o;
	static const uint8_t params[] = {1, 3, 6, 15, 28, 51};  /* mask/router/dns/domain/bcast/lease */

	for (i = 0; i < 236; i++) p[i] = 0;
	p[0] = 1;                   /* BOOTREQUEST */
	p[1] = 1;                   /* htype: Ethernet */
	p[2] = 6;                   /* hlen */
	p[4] = (uint8_t)(dhcp_xid >> 24); p[5] = (uint8_t)(dhcp_xid >> 16);
	p[6] = (uint8_t)(dhcp_xid >> 8);  p[7] = (uint8_t)dhcp_xid;
	p[10] = 0x80; p[11] = 0x00; /* flags: broadcast */
	for (i = 0; i < 6; i++) p[28 + i] = net_mac[i];
	/* magic cookie */
	p[236] = 0x63; p[237] = 0x82; p[238] = 0x53; p[239] = 0x63;
	o = 240;
	/* option 53: message type */
	p[o++] = 53; p[o++] = 1; p[o++] = (uint8_t)msg_type;
	if (msg_type == 1) {
		/* option 55: 参数请求列表 */
		p[o++] = 55; p[o++] = (uint8_t)sizeof(params);
		for (i = 0; i < (int)sizeof(params); i++) p[o++] = params[i];
	} else if (msg_type == 3) {
		if (opt_server) {
			p[o++] = 54; p[o++] = 4;
			for (i = 0; i < 4; i++) p[o++] = opt_server[i];
		}
		if (opt_reqip) {
			p[o++] = 50; p[o++] = 4;
			for (i = 0; i < 4; i++) p[o++] = opt_reqip[i];
		}
	}
	p[o++] = 255;               /* end */
	return o;
}

/* 处理收到的 DHCP OFFER(2)/ACK(5) */
static void dhcp_handle(uint8_t *udp, int udp_len)
{
	uint8_t *b = udp + 8;           /* BOOTP 头 */
	int i, o;
	int msg_type = 0;
	uint8_t srv[4] = {0, 0, 0, 0};

	if (udp_len < 244) return;
	if (b[0] != 2) return;      /* BOOTREPLY */
	if (b[4] != (uint8_t)(dhcp_xid >> 24) || b[5] != (uint8_t)(dhcp_xid >> 16) ||
	    b[6] != (uint8_t)(dhcp_xid >> 8)  || b[7] != (uint8_t)dhcp_xid) return;
	/* 解析 options */
	o = 240;
	while (o < udp_len && b[o] != 255) {
		int t = b[o], l = b[o + 1];
		if (t == 0) { o++; continue; }
		if (o + 2 + l > udp_len) break;
		if (t == 53 && l == 1) msg_type = b[o + 2];
		if (t == 54 && l == 4) for (i = 0; i < 4; i++) srv[i] = b[o + 2 + i];
		if (t == 3  && l >= 4) for (i = 0; i < 4; i++) net_gw_ip[i] = b[o + 2 + i];
		if (t == 6  && l >= 4 && !dns_manual) for (i = 0; i < 4; i++) net_dns_ip[i] = b[o + 2 + i];
		o += 2 + l;
	}
	if (msg_type == 2 && dhcp_phase == 0 && dhcp_wait) {
		/* OFFER: 记录服务器 + 建议 IP */
		for (i = 0; i < 4; i++) dhcp_srv[i] = srv[i];
		for (i = 0; i < 4; i++) dhcp_reqip[i] = b[16 + i];
		dhcp_phase = 1;
		dhcp_wait = 0;
	} else if (msg_type == 5 && dhcp_phase == 1 && dhcp_wait) {
		/* ACK: 采用 yiaddr */
		for (i = 0; i < 4; i++) net_our_ip[i] = b[16 + i];
		dhcp_phase = 2;
		dhcp_wait = 0;
	}
}

/* 跳过 DNS 名字 (支持 0 结尾或压缩指针), 返回新偏移; <0 出错 */
static int dns_skip_name(uint8_t *p, int off, int len)
{
	int o = off;
	while (o < len) {
		uint8_t c = p[o];
		if (c == 0) return o + 1;
		if ((c & 0xC0) == 0xC0) return o + 2;   /* 压缩指针 */
		o += 1 + c;
		if (o >= len) return -1;
	}
	return -1;
}

/* 发送 DNS 查询 (A 记录) */
static int dns_send_query(void)
{
	int i, o = 0;
	uint8_t *p = net_udp_pkt;
	if (net_dns_ip[0] == 0 && net_dns_ip[1] == 0 &&
	    net_dns_ip[2] == 0 && net_dns_ip[3] == 0) return -1;
	/* header */
	p[0] = (uint8_t)(dns_txid >> 8); p[1] = (uint8_t)dns_txid;
	p[2] = 0x01; p[3] = 0x00;        /* RD=1 */
	p[4] = 0; p[5] = 1;              /* QDCOUNT=1 */
	p[6] = 0; p[7] = 0;
	p[8] = 0; p[9] = 0;
	p[10] = 0; p[11] = 0;
	o = 12;
	/* QNAME */
	{
		uint8_t *n = dns_name;
		while (*n) {
			uint8_t *dot = n;
			int l = 0;
			while (*dot && *dot != '.') { dot++; l++; }
			if (l > 0) {
				p[o++] = (uint8_t)l;
				for (i = 0; i < l; i++) p[o++] = n[i];
			}
			if (*dot == '.') n = dot + 1;
			else break;
		}
	}
	p[o++] = 0;
	/* QTYPE=A, QCLASS=IN */
	p[o++] = 0; p[o++] = 1;
	p[o++] = 0; p[o++] = 1;
	/* 单播发送 (DNS 服务器 MAC 已 ARP 解析); 未解析则广播兜底 */
	if (net_arp_have)
		return net_udp_xmit_mac(net_our_ip, net_dns_ip, DNS_SPORT, 53, p, o, net_arp_mac);
	return net_udp_xmit(net_our_ip, net_dns_ip, DNS_SPORT, 53, p, o);
}

/* 处理 DNS 响应 (udp 指向 UDP 头) */
static void dns_handle(uint8_t *udp, int udp_len)
{
	uint8_t *d = udp + 8;        /* DNS payload */
	int i, off, ancount;
	dns_pkt_cnt++;
	if (udp_len < 8 + 12) return;
	if (d[0] != (uint8_t)(dns_txid >> 8) || d[1] != (uint8_t)dns_txid) { dns_id_miss++; return; }
	if (!(d[2] & 0x80)) { dns_parse_fail++; return; }  /* QR=1 */
	if ((d[3] & 0x0F) != 0) { dns_parse_fail++; return; }  /* RCODE=0 */
	ancount = (d[6] << 8) | d[7];
	if (ancount <= 0) { dns_parse_fail++; return; }
	/* 跳过 question */
	off = dns_skip_name(d, 12, udp_len - 8);
	if (off < 0) { dns_parse_fail++; return; }
	off += 4;                                   /* QTYPE + QCLASS */
	for (i = 0; i < ancount; i++) {
		int type, rdlen;
		off = dns_skip_name(d, off, udp_len - 8);
		if (off < 0 || off + 10 > udp_len - 8) { dns_parse_fail++; return; }
		type  = (d[off] << 8) | d[off + 1];
		rdlen = (d[off + 8] << 8) | d[off + 9];
		if (type == 1 && rdlen == 4 && off + 10 + 4 <= udp_len - 8) {
			dns_rx_ip[0] = d[off + 10];
			dns_rx_ip[1] = d[off + 11];
			dns_rx_ip[2] = d[off + 12];
			dns_rx_ip[3] = d[off + 13];
			dns_done = 1;
			dns_wait = 0;
			return;
		}
		off += 10 + rdlen;
	}
	dns_parse_fail++;
}

/* 解析域名 → IP (阻塞等待, 重试 3 次, 每次约 1s) */
int net_dns_resolve(const uint8_t *name, uint8_t *ip_out)
{
	int i, attempt;
	uint32_t t0;
	if (!net_ready) return -1;
	if (net_dns_ip[0] == 0 && net_dns_ip[1] == 0 &&
	    net_dns_ip[2] == 0 && net_dns_ip[3] == 0) return -2;  /* 无 DNS */
	for (i = 0; name[i] && i < 63; i++) dns_name[i] = name[i];
	dns_name[i] = 0;
	for (attempt = 0; attempt < 3; attempt++) {
		dns_txid++;
		dns_done = 0;
		dns_wait = 1;
		/* 尝试解析目标 MAC (同网段解析 DNS 服务器, 跨网段经网关) */
		if (attempt == 0) {
			uint8_t *target = net_dns_ip;
			int same = 1;
			if (net_gw_ip[0] || net_gw_ip[1] || net_gw_ip[2] || net_gw_ip[3]) {
				for (i = 0; i < 3; i++)
					if (net_dns_ip[i] != net_our_ip[i]) same = 0;
				if (!same) target = net_gw_ip;
			}
			for (i = 0; i < 4; i++) net_arp_ip[i] = target[i];
			net_arp_request(target);
			uint32_t ta = net_now();
			while (!net_arp_have && (net_now() - ta) < 100) net_poll();
		}
		if (dns_send_query() != 0) { dns_wait = 0; return -1; }
		t0 = net_now();
		while (dns_wait && (net_now() - t0) < 100) net_poll();
		dns_wait = 0;
		if (dns_done) {
			for (i = 0; i < 4; i++) ip_out[i] = dns_rx_ip[i];
			return 0;
		}
	}
	return -3;   /* 超时 */
}

/* 读取 DNS 服务器 IP */
void net_get_dns(uint8_t *dns)
{
	int i;
	for (i = 0; i < 4; i++) dns[i] = net_dns_ip[i];
}

/* 手动设置 DNS 服务器 IP (0.0.0.0=清除自定义, 恢复 DHCP 自动) */
int net_dns_set(uint8_t *dns)
{
	int i;
	for (i = 0; i < 4; i++) net_dns_ip[i] = dns[i];
	if (dns[0] == 0 && dns[1] == 0 && dns[2] == 0 && dns[3] == 0)
		dns_manual = 0;   /* 清除: 恢复 DHCP 自动 */
	else
		dns_manual = 1;   /* 手动指定: DHCP 不再覆盖 */
	return 0;
}

/* Generic UDP receive: one slot, for `udp send/recv` and net_udp_recv */
static uint8_t  udp_rx_data[600];
static int      udp_rx_len;
static uint8_t  udp_rx_ip[4];
static uint16_t udp_rx_sport;

/* 处理收到的 IPv4/UDP 帧 (frame 从以太网头开始) */
static void net_udp_handle(uint8_t *frame, int len)
{
	uint8_t *ip = frame + 14;
	uint8_t *udp = frame + 14 + 20;
	uint16_t dport, ulen;

	if (ip[9] != 17) return;
	ulen = (uint16_t)((udp[4] << 8) | udp[5]);
	if (ulen < 8) return;
	if (20 + ulen > len) return;
	if (!net_udp_dst_ok(ip + 16)) return;
	dport = (uint16_t)((udp[2] << 8) | udp[3]);
	if (dport == 68) dhcp_handle(udp, ulen);
	else if (dport == DNS_SPORT) dns_handle(udp, ulen);
	else {
		int plen = (int)ulen - 8;
		if (plen > 0 && plen <= (int)sizeof(udp_rx_data)) {
			int i;
			udp_rx_sport = (uint16_t)((udp[0] << 8) | udp[1]);
			for (i = 0; i < 4; i++) udp_rx_ip[i] = ip[12 + i];
			net_memcpy(udp_rx_data, udp + 8, plen);
			udp_rx_len = plen;
		}
	}
}

/* ---------------- 接收轮询 (NE2000 环形缓冲 + 远程 DMA 读) ---------------- */
static void net_poll_rx(void)
{
	uint8_t isr, bndry, next;
	uint16_t len, off, part, stop_off, start_off;
	int base;
	uint8_t *dst;

	if (!net_ready || !ne2k_io) return;

	/* 页0 读 ISR (保持运行状态) */
	ne2k_outb(NE_CR, NE_CR_STA | NE_CR_RD2);
	isr = ne2k_inb(NE_ISR);
	if (!(isr & 0x01)) return;          /* 无待收帧 */

	bndry = ne2k_inb(NE_BNRY);
	stop_off = (uint16_t)((uint16_t)ne2k_stop << 8);
	start_off = (uint16_t)((uint16_t)ne2k_start << 8);

	/* 远程 DMA 读 4 字节帧头 (rsr|next_hi | len_lo|len_hi) */
	{
		uint8_t hdr[4];
		ne2k_rdma_read((uint16_t)((uint16_t)bndry << 8), hdr, 4);
		next = hdr[1];
		len = (uint16_t)((hdr[3] << 8) | hdr[2]);
	}
	if (len < 4 || len > 1518) {
		/* 无效帧: 跳过 */
		ne2k_outb(NE_BNRY, next);
		ne2k_outb(NE_ISR, 0x01);
		return;
	}
	len -= 4;                            /* 数据长度 */
	dst = net_rx;
	off = (uint16_t)(((uint16_t)bndry << 8) + 4);
	part = len;
	if (off + part > stop_off)
		part = (uint16_t)(stop_off - off);
	if (part > 0)
		ne2k_rdma_read(off, dst, part);
	/* 环绕部分 */
	if (part < len) {
		base = part;
		ne2k_rdma_read(start_off, dst + base, len - part);
	}
	/* 更新边界与清 ISR */
	ne2k_outb(NE_BNRY, next);
	ne2k_outb(NE_ISR, 0x01);

	/* 处理帧 */
	net_handle_frame(dst, len);
}

/* 帧分发: 以太网帧 → ARP/IPv4(UDP/ICMP) (ne2k 与 e1000 共用) */
static void net_handle_frame(uint8_t *dst, int len)
{
	int i;
	uint16_t et;
	int rxlen = len;

	et = (uint16_t)((dst[12] << 8) | dst[13]);
	net_rx_cnt++;
	if (et == 0x0806) {
		net_arp_rx_cnt++;
		net_arp_reply(dst, rxlen);
		/* 若 ARP 应答来自网关, 缓存 MAC */
		{
			uint8_t *arp = dst + 14;
			uint16_t op = (uint16_t)((arp[6] << 8) | arp[7]);
			if (op == 2 && arp[4] == 6 && arp[5] == 4) {
				if (arp[14] == net_arp_ip[0] && arp[15] == net_arp_ip[1] &&
				    arp[16] == net_arp_ip[2] && arp[17] == net_arp_ip[3]) {
					for (i = 0; i < 6; i++) net_arp_mac[i] = arp[8 + i];
					net_arp_have = 1;
				}
			}
		}
	} else if (et == 0x0800) {
		net_ip_rx_cnt++;
		if (dst[14 + 9] == 17) {
			net_udp_handle(dst, rxlen);
		} else if (dst[14 + 9] == 6) {
			net_tcp_handle(dst, rxlen);
		} else {
			net_icmp_reply(dst, rxlen);
			net_icmp_check_reply(dst, rxlen);
		}
	}
}

/* =====================================================================
   Intel e1000 (VMware 默认网卡) 驱动
   PCI IDs: 8086:1000 (82540EM), 8086:100E (82540EM), 8086:100F (82545EM),
            8086:10D3 (82574L, e1000e)
   MMIO 寄存器 (BAR0), 收发环为 DMA 描述符 (16 字节/描述符)
   =====================================================================*/
#define E1000_CTRL      0x0000
#define E1000_STATUS    0x0008
#define E1000_EERD      0x0014
#define E1000_IMC       0x00D8
#define E1000_RCTL      0x0100
#define E1000_TCTL      0x0400
#define E1000_TIPG      0x0410
#define E1000_MTA       0x5200
#define E1000_RAL       0x5400
#define E1000_RAH       0x5404
#define E1000_RDBAL     0x2800
#define E1000_RDBAH     0x2804
#define E1000_RDLEN     0x2808
#define E1000_RDH       0x2810
#define E1000_RDT       0x2818
#define E1000_TDBAL     0x3800
#define E1000_TDBAH     0x3804
#define E1000_TDLEN     0x3808
#define E1000_TDH       0x3810
#define E1000_TDT       0x3818

#define E1000_CTRL_RST    0x04000000u
#define E1000_CTRL_SLU    0x00000040u
#define E1000_RCTL_EN     0x00000002u
#define E1000_RCTL_SBP    0x00000004u
#define E1000_RCTL_UPE    0x00000008u
#define E1000_RCTL_MPE    0x00000010u
#define E1000_RCTL_BAM    0x00008000u
#define E1000_RCTL_SECRC  0x04000000u
#define E1000_TCTL_EN     0x00000002u
#define E1000_TCTL_PSP    0x00000008u
#define E1000_TCTL_CT     0x00000100u   /* CT = 16 << 4 */
#define E1000_TCTL_COLD   0x00004000u   /* COLD = 64 << 10 */
#define E1000_EERD_START  0x00000001u
#define E1000_EERD_DONE   0x00000010u
#define E1000_TXD_CMD_EOP 0x01
#define E1000_TXD_CMD_RS  0x08
#define E1000_RXD_STAT_DD 0x01
#define E1000_TXD_STAT_DD 0x01

#define E1000_RX_NUM  8
#define E1000_TX_NUM  8
/* 收发环与包缓冲 (身份映射固定区, 16 字节对齐) */
#define E1000_RX_RING  0x2B7000
#define E1000_TX_RING  0x2B7100
#define E1000_RX_BUF   0x2B8000   /* 8 x 2048 = 16KB */
#define E1000_TX_BUF   0x2BC000   /* 8 x 2048 = 16KB */


static inline void e1000_w32(uint32_t reg, uint32_t v)
{
	*(volatile uint32_t*)(e1000_mmio + reg) = v;
}
static inline uint32_t e1000_r32(uint32_t reg)
{
	return *(volatile uint32_t*)(e1000_mmio + reg);
}

/* 初始化收发环 */
static void e1000_init_rings(void)
{
	uint32_t *rx = (uint32_t*)E1000_RX_RING;
	uint32_t *tx = (uint32_t*)E1000_TX_RING;
	int i;

	for (i = 0; i < E1000_RX_NUM; i++) {
		rx[i * 4 + 0] = E1000_RX_BUF + i * 2048;
		rx[i * 4 + 1] = 0;
		rx[i * 4 + 2] = 0;
		rx[i * 4 + 3] = 0;
	}
	for (i = 0; i < E1000_TX_NUM; i++) {
		tx[i * 4 + 0] = E1000_TX_BUF + i * 2048;
		tx[i * 4 + 1] = 0;
		tx[i * 4 + 2] = 0;
		tx[i * 4 + 3] = 0;
	}
	e1000_w32(E1000_RDBAL, E1000_RX_RING);
	e1000_w32(E1000_RDBAH, 0);
	e1000_w32(E1000_RDLEN, E1000_RX_NUM * 16);
	e1000_w32(E1000_RDH, 0);
	e1000_w32(E1000_RDT, E1000_RX_NUM - 1);
	e1000_rx_next = 0;

	e1000_w32(E1000_TDBAL, E1000_TX_RING);
	e1000_w32(E1000_TDBAH, 0);
	e1000_w32(E1000_TDLEN, E1000_TX_NUM * 16);
	e1000_w32(E1000_TDH, 0);
	/* TDT 是环尾指针 (最后一个有效描述符+1): 初始 0 = 环空 */
	e1000_w32(E1000_TDT, 0);
	e1000_tx_next = 0;
}

/* 从 EEPROM 读 MAC (EERD 寄存器) */
static void e1000_read_mac(void)
{
	int t;
	uint32_t w0, w1, w2;

	e1000_w32(E1000_EERD, E1000_EERD_START | (0 << 8));
	t = 0; while (!(e1000_r32(E1000_EERD) & E1000_EERD_DONE) && t < 200000) t++;
	w0 = (e1000_r32(E1000_EERD) >> 16) & 0xFFFF;
	e1000_w32(E1000_EERD, E1000_EERD_START | (1 << 8));
	t = 0; while (!(e1000_r32(E1000_EERD) & E1000_EERD_DONE) && t < 200000) t++;
	w1 = (e1000_r32(E1000_EERD) >> 16) & 0xFFFF;
	e1000_w32(E1000_EERD, E1000_EERD_START | (2 << 8));
	t = 0; while (!(e1000_r32(E1000_EERD) & E1000_EERD_DONE) && t < 200000) t++;
	w2 = (e1000_r32(E1000_EERD) >> 16) & 0xFFFF;

	net_mac[0] = (uint8_t)(w0 & 0xFF); net_mac[1] = (uint8_t)(w0 >> 8);
	net_mac[2] = (uint8_t)(w1 & 0xFF); net_mac[3] = (uint8_t)(w1 >> 8);
	net_mac[4] = (uint8_t)(w2 & 0xFF); net_mac[5] = (uint8_t)(w2 >> 8);
	if (net_mac[0] == 0 && net_mac[1] == 0 && net_mac[2] == 0 &&
	    net_mac[3] == 0 && net_mac[4] == 0 && net_mac[5] == 0) {
		/* 兜底: QEMU 默认 MAC */
		net_mac[0] = 0x52; net_mac[1] = 0x54;
		net_mac[2] = 0x00; net_mac[3] = 0x12;
		net_mac[4] = 0x34; net_mac[5] = 0x56;
	}
}

/* 返回当前网卡型号名 */
const char *net_adapter_name(void)
{
	if (e1000_ok) return "Intel E1000";
	if (pcnet_ok) return "AMD PCnet (Am79c970)";
	if (rtl_ok) return "Realtek RTL8139";
	return "NE2000";
}

/* e1000 初始化 (PCI 扫描 + MMIO 映射 + 寄存器配置) */
static int e1000_init(void)
{
	uint8_t bus, dev, fn;
	uint8_t e_bus = 0, e_dev = 0, e_fn = 0;
	uint32_t id, bar, cmd;
	int found = 0, i, t;

	/* PCI 扫描: Intel 网卡 */
	for (bus = 0; bus < 4 && !found; bus++) {
		for (dev = 0; dev < 32 && !found; dev++) {
			for (fn = 0; fn < 8; fn++) {
				id = net_pci_read(bus, dev, fn, 0);
				if (id == 0xFFFFFFFF || id == 0) break;
				if ((id & 0xFFFF) == 0x8086) {
					uint16_t d = (uint16_t)(id >> 16);
					if (d == 0x1000 || d == 0x100E || d == 0x100F ||
					    d == 0x10D3 || d == 0x10EA || d == 0x10D5) {
						bar = net_pci_read(bus, dev, fn, 0x10);
						e1000_mmio = bar & 0xFFFFFFF0u;
						e_bus = bus; e_dev = dev; e_fn = fn;
						found = 1;
						break;
					}
				}
			}
		}
	}
	if (!found) return -1;

	/* PCI Command: Memory Space + I/O Space + Bus Master (e1000 DMA 必需) */
	cmd = net_pci_read(e_bus, e_dev, e_fn, 0x04);
	net_pci_write(e_bus, e_dev, e_fn, 0x04, cmd | 0x07);

	/* 映射 MMIO (高位物理地址, 动态页表) */
	if (!paging_map_mmio(e1000_mmio, 0x20000)) return -1;

	/* 复位网卡 */
	e1000_w32(E1000_CTRL, E1000_CTRL_RST);
	t = 0;
	while ((e1000_r32(E1000_CTRL) & E1000_CTRL_RST) && t < 1000000) t++;

	/* 链路使能 */
	e1000_w32(E1000_CTRL, E1000_CTRL_SLU);
	t = 0;
	while (!(e1000_r32(E1000_STATUS) & 0x00000002) && t < 1000000) t++; /* LU */

	/* MAC */
	e1000_read_mac();

	/* 清组播表 */
	for (i = 0; i < 128; i++) e1000_w32(E1000_MTA + i * 4, 0);

	/* 写接收地址 (RA0) */
	e1000_w32(E1000_RAL,
		(uint32_t)net_mac[0] | ((uint32_t)net_mac[1] << 8) |
		((uint32_t)net_mac[2] << 16) | ((uint32_t)net_mac[3] << 24));
	e1000_w32(E1000_RAH,
		(uint32_t)net_mac[4] | ((uint32_t)net_mac[5] << 8) | 0x80000000u);

	/* 接收/发送配置 */
	e1000_w32(E1000_RCTL,
		E1000_RCTL_EN | E1000_RCTL_SBP | E1000_RCTL_UPE |
		E1000_RCTL_MPE | E1000_RCTL_BAM | E1000_RCTL_SECRC);
	e1000_w32(E1000_TCTL,
		E1000_TCTL_EN | E1000_TCTL_PSP | E1000_TCTL_CT | E1000_TCTL_COLD);
	e1000_w32(E1000_TIPG, 0x0060200Au);
	/* 屏蔽中断 (轮询) */
	e1000_w32(E1000_IMC, 0xFFFFFFFFu);

	/* 收发环 */
	e1000_init_rings();

	/* 再次确认使能 */
	e1000_w32(E1000_RCTL, e1000_r32(E1000_RCTL) | E1000_RCTL_EN);
	e1000_w32(E1000_TCTL, e1000_r32(E1000_TCTL) | E1000_TCTL_EN);

	e1000_ok = 1;
	return 0;
}

/* e1000 发送一帧 */
static int e1000_send(uint8_t *frame, int len)
{
	int idx = e1000_tx_next;
	uint32_t *d = (uint32_t*)E1000_TX_RING + idx * 4;
	int t;

	if (!e1000_ok || len > 1500) return -1;

	/* 拷贝帧到发送缓冲 */
	net_memcpy((void*)(E1000_TX_BUF + idx * 2048), frame, len);

	/* 描述符: 地址 + 长度 + cmd(EOP|RS) */
	d[0] = E1000_TX_BUF + idx * 2048;
	d[1] = 0;
	d[2] = (uint32_t)len | ((uint32_t)(E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS) << 24);
	d[3] = 0;

	/* 推进 TDT (环尾指针 = 填充描述符 + 1, 触发网卡发送) */
	e1000_w32(E1000_TDT, (uint32_t)((idx + 1) % E1000_TX_NUM));
	e1000_tx_next = (idx + 1) % E1000_TX_NUM;

	/* 等待发送完成 */
	t = 0;
	while (!(d[3] & E1000_TXD_STAT_DD) && t < 2000000) t++;
	d[3] = 0;
	return 0;
}

/* e1000 轮询接收 */
static void e1000_poll_rx(void)
{
	int idx = e1000_rx_next;
	int guard = 0;

	while (guard++ < E1000_RX_NUM) {
		uint32_t *d = (uint32_t*)E1000_RX_RING + idx * 4;
		int len;

		if (!(d[3] & E1000_RXD_STAT_DD)) break;

		len = d[2] & 0xFFFF;
		if (len >= 14 && len <= 1518) {
			net_handle_frame((uint8_t*)(E1000_RX_BUF + idx * 2048), len);
		}
		/* 归还描述符 */
		d[3] = 0;
		e1000_w32(E1000_RDT, (uint32_t)idx);
		idx = (idx + 1) % E1000_RX_NUM;
	}
	e1000_rx_next = idx;
}

/* ================================================================
 * AMD PCnet/Am79c970a (Lance) 驱动
 * PCI ID: 1022:2000, I/O 端口映射, 32-bit 描述符模式 (SWSTYLE=1)
 * 16 位 I/O 映射: RAP=+0x02, RDP(CSR 数据)=+0x00, BDP(BCR 数据)=+0x06
 * ================================================================ */
#define PCNET_RING_NUM  8
#define PCNET_INIT_BLK  0x2C0000
#define PCNET_RX_RING   0x2C0080
#define PCNET_TX_RING   0x2C0100
#define PCNET_RX_BUF    0x2C0200
#define PCNET_TX_BUF    0x2C4200

/* QEMU pcnet I/O 布局: +0x00..+0x0f = MAC PROM, +0x10..+0x1f = 寄存器区 */
#define PCNET_REG_RAP   0x12
#define PCNET_REG_RDP   0x10
#define PCNET_REG_BDP   0x16
#define PCNET_REG_RESET 0x14

/* CSR0 位 */
#define PCNET_CSR0_INIT  0x0001
#define PCNET_CSR0_STRT  0x0002
#define PCNET_CSR0_STOP  0x0004
#define PCNET_CSR0_TDMD  0x0008
#define PCNET_CSR0_IDON  0x0100

static inline void pcnet_rap(uint16_t reg)
{
	io_out_w(pcnet_io + PCNET_REG_RAP, reg);
}
static inline uint16_t pcnet_rdp(void)
{
	return io_in_w(pcnet_io + PCNET_REG_RDP);
}
static inline void pcnet_wdp(uint16_t v)
{
	io_out_w(pcnet_io + PCNET_REG_RDP, v);
}
static inline uint16_t pcnet_bdp(void)
{
	return io_in_w(pcnet_io + PCNET_REG_BDP);
}
static inline void pcnet_wbdp(uint16_t v)
{
	io_out_w(pcnet_io + PCNET_REG_BDP, v);
}
static inline uint16_t pcnet_csr(uint16_t reg)
{
	pcnet_rap(reg);
	return pcnet_rdp();
}
static inline void pcnet_csr_w(uint16_t reg, uint16_t v)
{
	pcnet_rap(reg);
	pcnet_wdp(v);
}
static inline uint16_t pcnet_bcr(uint16_t reg)
{
	pcnet_rap(reg);
	return pcnet_bdp();
}
static inline void pcnet_bcr_w(uint16_t reg, uint16_t v)
{
	pcnet_rap(reg);
	pcnet_wbdp(v);
}

static int pcnet_init(void)
{
	uint8_t bus, dev, fn;
	uint8_t e_bus = 0, e_dev = 0, e_fn = 0;
	uint32_t id, bar, cmd;
	int found = 0, i, t;
	uint16_t *ib;
	uint32_t *d;

	for (bus = 0; bus < 4 && !found; bus++) {
		for (dev = 0; dev < 32 && !found; dev++) {
			for (fn = 0; fn < 8; fn++) {
				id = net_pci_read(bus, dev, fn, 0);
				if (id == 0xFFFFFFFF || id == 0) break;
				if ((id & 0xFFFF) == 0x1022 && (id >> 16) == 0x2000) {
					bar = net_pci_read(bus, dev, fn, 0x10);
					pcnet_io = (uint16_t)(bar & 0xFFFC);
					e_bus = bus; e_dev = dev; e_fn = fn;
					found = 1;
					break;
				}
			}
		}
	}
	if (!found) { return -1; }

	/* 开 I/O 空间 + bus master */
	cmd = net_pci_read(e_bus, e_dev, e_fn, 0x04);
	net_pci_write(e_bus, e_dev, e_fn, 0x04, cmd | 0x05);

	/* 软复位: 读 I/O +0x14 触发复位 (复位后 CSR0=0x0004 STOP, DWIO=0, rap=0) */
	io_in_w(pcnet_io + PCNET_REG_RESET);

	/* 读 MAC: 复位后 CSR12/13/14 = PROM (IEEE 地址) */
	{
		uint16_t w0, w1, w2;
		w0 = pcnet_csr(12);
		w1 = pcnet_csr(13);
		w2 = pcnet_csr(14);
		net_mac[0] = (uint8_t)(w0 & 0xFF);
		net_mac[1] = (uint8_t)(w0 >> 8);
		net_mac[2] = (uint8_t)(w1 & 0xFF);
		net_mac[3] = (uint8_t)(w1 >> 8);
		net_mac[4] = (uint8_t)(w2 & 0xFF);
		net_mac[5] = (uint8_t)(w2 >> 8);
		/* 容错: CSR12-14 无效 (全 0 / 全 FF) 时改读 APROM (I/O +0x00..0x0E) */
		{
			int z = 1, o = 1, k;
			for (k = 0; k < 6; k++) {
				if (net_mac[k] != 0) z = 0;
				if (net_mac[k] != 0xFF) o = 0;
			}
			if (z || o) {
				w0 = io_in_w(pcnet_io + 0x00);
				w1 = io_in_w(pcnet_io + 0x02);
				w2 = io_in_w(pcnet_io + 0x04);
				net_mac[0] = (uint8_t)(w0 & 0xFF);
				net_mac[1] = (uint8_t)(w0 >> 8);
				net_mac[2] = (uint8_t)(w1 & 0xFF);
				net_mac[3] = (uint8_t)(w1 >> 8);
				net_mac[4] = (uint8_t)(w2 & 0xFF);
				net_mac[5] = (uint8_t)(w2 >> 8);
			}
		}
	}

	/* SWSTYLE=2 + SSIZE32=1: 32-bit 描述符(16字节步进) + initblk32.
	 * BCR_SWS = 20; 必须显式写 SSIZE32 位 (0x0102)!
	 * 写 0x0001 在 QEMU 会被强制转 0x0101, 但真实 PCnet 芯片 (VMware vlance)
	 * 不强制: SSIZE32=0 走 16 位 initblk, rdra/tdra 错位 -> VERIFY 崩溃. */
	pcnet_bcr_w(20, 0x0102);

	/* 构建 INIT block (initblk32, 28 字节) */
	ib = (uint16_t *)PCNET_INIT_BLK;
	for (i = 0; i < 16; i++) ib[i] = 0;
	ib[0] = 0x0000;                 /* mode: 正常 (广播+单播匹配) */
	ib[1] = 0x3030;                 /* rlen=0x30, tlen=0x30 -> 8 描述符 */
	ib[2] = net_mac[0] | (net_mac[1] << 8);   /* padr[0] */
	ib[3] = net_mac[2] | (net_mac[3] << 8);   /* padr[1] */
	ib[4] = net_mac[4] | (net_mac[5] << 8);   /* padr[2] */
	ib[5] = 0x0000;                 /* _res */
	ib[6] = 0; ib[7] = 0; ib[8] = 0; ib[9] = 0;  /* ladrf[0..3] */
	((uint32_t*)&ib[10])[0] = PCNET_RX_RING;      /* rdra @ +20 */
	((uint32_t*)&ib[10])[1] = PCNET_TX_RING;      /* tdra @ +24 */

	/* RX 描述符: 16 字节, OWN=1, buf_length = 0x1000-2048 */
	for (i = 0; i < PCNET_RING_NUM; i++) {
		d = (uint32_t*)(PCNET_RX_RING + i * 16);
		d[0] = PCNET_RX_BUF + i * 2048;
		((uint16_t*)&d[1])[0] = 0xF800;   /* ONES=0xF | BCNT=0x800 (2048B) */
		((uint16_t*)&d[1])[1] = 0x8000;   /* OWN=1 */
		d[2] = 0;
		d[3] = 0;
	}
	/* TX 描述符: 16 字节, OWN=0 */
	for (i = 0; i < PCNET_RING_NUM; i++) {
		d = (uint32_t*)(PCNET_TX_RING + i * 16);
		d[0] = PCNET_TX_BUF + i * 2048;
		((uint16_t*)&d[1])[0] = 0;
		((uint16_t*)&d[1])[1] = 0;
		d[2] = 0;
		d[3] = 0;
	}
	pcnet_rx_next = 0;
	pcnet_tx_next = 0;

	/* 设置 INIT block 地址 (CSR1=低 16, CSR2=高 16) */
	pcnet_csr_w(1, (uint16_t)(PCNET_INIT_BLK & 0xFFFF));
	pcnet_csr_w(2, (uint16_t)(PCNET_INIT_BLK >> 16));

	/* 触发初始化, 等待 IDON (CSR0 bit8, 不是 bit7!) */
	pcnet_csr_w(0, PCNET_CSR0_INIT);
	for (t = 0; t < 100000; t++) {
		if (pcnet_csr(0) & PCNET_CSR0_IDON) break;
	}
	if (!(pcnet_csr(0) & PCNET_CSR0_IDON)) { return -1; }

	/* 启动 */
	pcnet_csr_w(0, PCNET_CSR0_STRT);
	pcnet_ok = 1;
	return 0;
}

static int pcnet_send(uint8_t *frame, int len)
{
	int idx = pcnet_tx_next;
	int i;
	uint32_t *d;

	if (!pcnet_ok || len > 1514) return -1;
	if (len < 60) {
		for (i = len; i < 60; i++) frame[i] = 0;
		len = 60;
	}

	net_memcpy((void*)(PCNET_TX_BUF + idx * 2048), frame, len);

	d = (uint32_t*)(PCNET_TX_RING + idx * 16);
	d[0] = PCNET_TX_BUF + idx * 2048;
	((uint16_t*)&d[1])[0] = (uint16_t)(0xF000 | (0x1000 - len)); /* ONES=0xF | BCNT */
	((uint16_t*)&d[1])[1] = 0x8300;                /* OWN | STP | ENP */
	d[2] = 0;
	d[3] = 0;

	/* 触发发送 (TDMD) */
	pcnet_csr_w(0, pcnet_csr(0) | PCNET_CSR0_TDMD);

	pcnet_tx_next = (idx + 1) % PCNET_RING_NUM;
	return 0;
}

static void pcnet_poll_rx(void)
{
	int idx = pcnet_rx_next;
	int guard = PCNET_RING_NUM;

	while (guard-- > 0) {
		uint32_t *d = (uint32_t*)(PCNET_RX_RING + idx * 16);
		uint16_t status = ((uint16_t*)&d[1])[1];
		uint16_t frlen;

		if (status & 0x8000) break;   /* OWN=1, 网卡未写入 */

		frlen = (uint16_t)(d[2] & 0xFFF); /* msg_length 低 12 位 */
		if ((status & 0x0100) && frlen > 0) {  /* ENP 且长度有效 */
			net_handle_frame((uint8_t*)(PCNET_RX_BUF + idx * 2048), frlen);
		}

		((uint16_t*)&d[1])[1] = 0x8000;   /* 归还 OWN 给网卡 */
		idx = (idx + 1) % PCNET_RING_NUM;
	}
	pcnet_rx_next = idx;
}

/* tty 主循环调用: 处理收到的帧 (自动应答 ARP/ICMP) */
 void net_poll(void)
{
	net_poll_rx();
	if (e1000_ok) e1000_poll_rx();
	if (pcnet_ok) pcnet_poll_rx();
	if (rtl_ok) rtl8139_poll_rx();
	net_tick();          /* Phase 15: retransmit overdue segments */

	/* Callers loop until net_now() (the scheduler tick) passes a timeout.
	 * A ring-3 syscall enters via int 0x80 with IF=0, so without a yield
	 * point the timer could never advance and the wait loop would freeze
	 * the entire machine (netinfo/DNS/ping/curl from the desktop).  If
	 * interrupts are currently masked, open a one-instruction window and
	 * hlt until the next timer interrupt -- the scheduler may switch to
	 * another task here and resume us later. */
	{
		uint32_t fl;
		__asm__ volatile ("pushf; popl %0" : "=r"(fl));
		if (!(fl & 0x200u))
			__asm__ volatile ("sti; hlt; cli");
	}
}

/* ---------------- 初始化 ---------------- */

int net_get_gw_mac(uint8_t *mac)
{
	int i;
	net_arp_ip[0] = 10; net_arp_ip[1] = 0; net_arp_ip[2] = 2; net_arp_ip[3] = 2;
	if (net_arp_have) {
		for (i = 0; i < 6; i++) mac[i] = net_arp_mac[i];
		return 1;
	}
	net_arp_request(net_arp_ip);
	return 0;
}

/* ---------------- ping ---------------- */
int net_ping_ip(const uint8_t *dst_ip, int *ok, int *rtt_ticks)
{
	uint8_t payload[40];
	int i;
	uint16_t ck;
	int same = 1;

	if (!net_ready) return -1;

	/* ARP 解析目标 IP 的 MAC (缓存不是该 IP 则重新解析) */
	for (i = 0; i < 4; i++)
		if (net_arp_ip[i] != dst_ip[i]) same = 0;
	if (!net_arp_have || !same) {
		int t0 = net_now();
		for (i = 0; i < 4; i++) net_arp_ip[i] = dst_ip[i];
		net_arp_request(dst_ip);
		while (!net_arp_have && (net_now() - t0) < 100) {
			net_poll();
		}
	}

	/* 构造 ICMP echo request */
	payload[0] = 0x45; payload[1] = 0x00;
	payload[2] = 0x00; payload[3] = 0x28;          /* 总长 40 = 20 IP + 20 ICMP */
	payload[4] = 0x12; payload[5] = 0x34;          /* id */
	payload[6] = 0x00; payload[7] = 0x00;          /* frag */
	payload[8] = 64; payload[9] = 1;               /* ttl/icmp */
	payload[10] = 0; payload[11] = 0;              /* cksum */
	for (i = 0; i < 4; i++) payload[12 + i] = net_our_ip[i];
	for (i = 0; i < 4; i++) payload[16 + i] = dst_ip[i];
	payload[20] = 8; payload[21] = 0;              /* echo request */
	payload[22] = 0; payload[23] = 0;              /* cksum */
	payload[24] = (uint8_t)(net_ping_id >> 8); payload[25] = (uint8_t)(net_ping_id & 0xFF);
	payload[26] = (uint8_t)(net_ping_seq >> 8); payload[27] = (uint8_t)(net_ping_seq & 0xFF);
	for (i = 28; i < 40; i++) payload[i] = 0x41;   /* data */
	ck = net_cksum(&payload[20], 20);
	payload[22] = (uint8_t)(ck >> 8); payload[23] = (uint8_t)(ck & 0xFF);
	ck = net_cksum(payload, 20);
	payload[10] = (uint8_t)(ck >> 8); payload[11] = (uint8_t)(ck & 0xFF);

	for (i = 0; i < 4; i++) net_ping_dst[i] = dst_ip[i];
	net_ping_wait = 1;
	net_ping_ok = 0;
	net_ping_t0 = net_now();   /* 发送时刻, 收到回复时转成 RTT */

	/* 发送: 目标 MAC (解析失败则广播) */
	if (net_arp_have) {
		net_send_frame(net_arp_mac, 0x0800, payload, 40);
	} else {
		uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
		net_send_frame(bcast, 0x0800, payload, 40);
	}

	/* 等待回复: 2 秒超时 */
	{
		int t0 = net_now();
		while (net_ping_wait && (net_now() - t0) < 200) {
			net_poll();
		}
	}
	*ok = net_ping_ok;
	net_ping_seq++;
	return 0;
}

/* =====================================================================
 * NE2000 (PCI) 对照测试命令: 发一帧测试帧 (发送路径已验证)
 * =====================================================================*/

int net_dhcp(int *ok)
{
	int t0;
	uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	uint8_t all255[4] = {255, 255, 255, 255};
	uint8_t zero[4] = {0, 0, 0, 0};
	uint8_t *p = net_udp_pkt;

	if (!net_ready) return -1;

	dhcp_xid++;
	/* 阶段 1: DISCOVER (源 0.0.0.0:68 → 广播:67) */
	dhcp_phase = 0;
	dhcp_wait = 1;
	{
		int n = dhcp_build(p, 1, 0, 0);
		net_udp_xmit(zero, all255, 68, 67, p, n);
	}
	t0 = net_now();
	while (dhcp_wait && (net_now() - t0) < 150) net_poll();
	if (dhcp_phase != 1) { *ok = 0; return 0; }

	/* 阶段 2: REQUEST (携带 server id + 请求 IP) */
	dhcp_wait = 1;
	{
		int n = dhcp_build(p, 3, dhcp_srv, dhcp_reqip);
		net_udp_xmit(zero, all255, 68, 67, p, n);
	}
	t0 = net_now();
	while (dhcp_wait && (net_now() - t0) < 150) net_poll();

	*ok = (dhcp_phase == 2);
	return 0;
}

/* 查询 DHCP 状态 (0=idle, 1=offered, 2=acked) */
 void net_get_dhcp(int *phase) { *phase = dhcp_phase; }

/* 启动时自动获取 IP: 优先 DHCP (VMware NAT 等动态网段), 失败保持静态 10.0.2.15 */
int net_auto_dhcp(void)
{
	int ok = 0;
	if (!net_ready) return -1;
	if (net_dhcp(&ok) == 0 && ok) return 0;
	return -1;
}

/* =====================================================================
 * TCP (HTTP 客户端) 最小实现
 *   三次握手: SYN -> SYN+ACK -> ACK; 发送 HTTP GET; 接收数据段直至 FIN
 *   无重传/窗口管理, 超时兜底 (适用于 curl 命令)
 * =====================================================================*/
/* TCP 校验和: 伪头(12) + TCP 段 */
static uint16_t tcp_cksum(const uint8_t *src, const uint8_t *dst, const uint8_t *tcp, int tlen)
{
	uint32_t sum = 0;
	uint8_t pseudo[12];
	int i;
	for (i = 0; i < 4; i++) pseudo[i] = src[i];
	for (i = 0; i < 4; i++) pseudo[4 + i] = dst[i];
	pseudo[8] = 0; pseudo[9] = 6;
	pseudo[10] = (uint8_t)(tlen >> 8); pseudo[11] = (uint8_t)(tlen & 0xFF);
	for (i = 0; i < 12; i += 2)
		sum += ((uint16_t)pseudo[i] << 8) | pseudo[i + 1];
	for (i = 0; i < tlen; i += 2) {
		uint8_t b0 = tcp[i], b1 = (i + 1 < tlen) ? tcp[i + 1] : 0;
		sum += ((uint16_t)b0 << 8) | b1;
	}
	while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
	return (uint16_t)~sum;
}

/* 发送 TCP 段 (IP 头 + TCP 头 + 数据), 目标 MAC 用 ARP 缓存 */
static int tcp_send(uint16_t flags, const uint8_t *data, int len, const uint8_t *dip, uint16_t dstp)
{
	uint8_t *p = tcp_txbuf;
	int tlen = 20 + len;
	uint16_t ck;
	int i;
	if (!net_ready || tlen > 1500) return -1;
	/* IP 头 (20) */
	p[0] = 0x45; p[1] = 0x00;
	p[2] = (uint8_t)((20 + tlen) >> 8); p[3] = (uint8_t)((20 + tlen) & 0xFF);
	p[4] = 0x00; p[5] = 0x00;
	p[6] = 0x00; p[7] = 0x00;
	p[8] = 64; p[9] = 6;                       /* TTL/TCP */
	p[10] = 0; p[11] = 0;
	for (i = 0; i < 4; i++) p[12 + i] = net_our_ip[i];
	for (i = 0; i < 4; i++) p[16 + i] = dip[i];
	/* TCP 头 (20) */
	p[20] = (uint8_t)(tcp_srcp >> 8); p[21] = (uint8_t)(tcp_srcp & 0xFF);
	p[22] = (uint8_t)(dstp >> 8); p[23] = (uint8_t)(dstp & 0xFF);
	p[24] = (uint8_t)(tcp_seq >> 24); p[25] = (uint8_t)(tcp_seq >> 16);
	p[26] = (uint8_t)(tcp_seq >> 8);  p[27] = (uint8_t)tcp_seq;
	p[28] = (uint8_t)(tcp_ack >> 24); p[29] = (uint8_t)(tcp_ack >> 16);
	p[30] = (uint8_t)(tcp_ack >> 8);  p[31] = (uint8_t)tcp_ack;
	p[32] = 0x50;                               /* data offset=5 */
	p[33] = (uint8_t)flags;
	p[34] = 0x40; p[35] = 0x00;                 /* window 16384 */
	p[36] = 0; p[37] = 0;                       /* cksum */
	p[38] = 0; p[39] = 0;                       /* urg */
	for (i = 0; i < len; i++) p[40 + i] = data[i];
	/* TCP 校验和 */
	ck = tcp_cksum(net_our_ip, dip, p + 20, tlen);
	p[36] = (uint8_t)(ck >> 8); p[37] = (uint8_t)(ck & 0xFF);
	/* IP 校验和 */
	ck = net_cksum(p, 20);
	p[10] = (uint8_t)(ck >> 8); p[11] = (uint8_t)(ck & 0xFF);
	if (net_arp_have) {
		return net_send_frame(net_arp_mac, 0x0800, p, 20 + tlen);
	} else {
		uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
		return net_send_frame(bcast, 0x0800, p, 20 + tlen);
	}
}

/* 处理收到的 TCP 段: SYN+ACK / 数据(PSH) / FIN */
static void net_tcp_handle(uint8_t *frame, int len)
{
	uint8_t *ip = frame + 14;
	uint8_t *tcp = frame + 34;
	uint16_t sport, dport;
	uint32_t seq;
	int tlen, dlen, i;
	uint8_t flags;

	if (ip[9] != 6) return;
	dport = (uint16_t)((tcp[2] << 8) | tcp[3]);
	for (i = 0; i < 4; i++) if (ip[16 + i] != net_our_ip[i]) return;
	/* Phase 6b: route the segment to the connection that owns this port. */
	tcp_table_init();
	{
		int k, found = -1;
		for (k = 0; k < TCP_MAX_CONN; k++)
			if (conns[k].used && conns[k].srcp == dport) { found = k; break; }
		if (found < 0) return;              /* not one of ours */
		cur_conn = found;
	}
	tlen = (uint16_t)((ip[2] << 8) | ip[3]) - 20;
	if (tlen < 20 || 20 + tlen > len) return;
	sport = (uint16_t)((tcp[0] << 8) | tcp[1]);
	seq = ((uint32_t)tcp[4] << 24) | ((uint32_t)tcp[5] << 16) |
	      ((uint32_t)tcp[6] << 8) | tcp[7];
	flags = tcp[13];
	dlen = tlen - 20;

	if (tcp_state == 1 && (flags & 0x12) == 0x12) {
		/* SYN+ACK: 建立连接 */
		tcp_dstp = sport;
		tcp_ack = seq + 1;
		tcp_seq++;                               /* 我方 seq + 1 */
		tcp_state = 2;
		tcp_send(0x10, 0, 0, tcp_dip, tcp_dstp); /* ACK */
	} else if (tcp_state == 2 && (flags & 0x01)) {
		/* FIN (可能带数据): 服务器关闭连接 */
		if (dlen > 0 && tcp_rx_len + dlen <= TCP_RX_MAX) {
			for (i = 0; i < dlen; i++)
				tcp_rxbuf[tcp_rx_len + i] = tcp[20 + i];
			tcp_rx_len += dlen;
		}
		tcp_ack = seq + dlen + 1;
		tcp_state = 4;
		tcp_send(0x10, 0, 0, tcp_dip, tcp_dstp); /* ACK */
	} else if (tcp_state == 2 && (flags & 0x10) && dlen == 0) {
		/* Pure ACK: if it covers the segment we are holding, the peer got
		 * it and the retransmit slot can be released. */
		uint32_t ackno = ((uint32_t)tcp[8] << 24) | ((uint32_t)tcp[9] << 16) |
		                 ((uint32_t)tcp[10] << 8) | tcp[11];
		if (conns[cur_conn].awaiting_ack &&
		    (int32_t)(ackno - (conns[cur_conn].rtx_seq + (uint32_t)conns[cur_conn].rtx_len)) >= 0) {
			conns[cur_conn].awaiting_ack = 0;
			conns[cur_conn].rtx_tries = 0;
		}
	} else if (tcp_state == 2 && dlen > 0 && seq == tcp_ack) {
		/* 数据段 (PSH 或普通 ACK 段, 按序接收) */
		if (tcp_rx_len + dlen <= TCP_RX_MAX) {
			for (i = 0; i < dlen; i++)
				tcp_rxbuf[tcp_rx_len + i] = tcp[20 + i];
			tcp_rx_len += dlen;
		}
		tcp_ack = seq + dlen;
		tcp_send(0x10, 0, 0, tcp_dip, tcp_dstp); /* ACK */
	}
}

/* HTTP GET 获取: ARP 解析 -> TCP 握手 -> 发 GET -> 收响应直至 FIN/超时 */
int net_curl(const uint8_t *dip, uint16_t port, const uint8_t *path, uint8_t *out, int out_max, int *out_len)
{
	int t0, i, same = 1;
	uint8_t req[160];
	int req_len = 0;
	int v, d, wrote;

	if (!net_ready) return -1;
	*out_len = 0;

	/* ARP 解析目标 IP 的 MAC (跨网段走网关, 带重试) */
	for (i = 0; i < 4; i++)
		if (net_arp_ip[i] != dip[i]) same = 0;
	if (!net_arp_have || !same) {
		uint8_t *target = dip;
		if (net_gw_ip[0] || net_gw_ip[1] || net_gw_ip[2] || net_gw_ip[3]) {
			int netsame = 1;
			for (i = 0; i < 3; i++)
				if (dip[i] != net_our_ip[i]) netsame = 0;
			if (!netsame) target = net_gw_ip;   /* 跨网段: ARP 网关 */
		}
		for (i = 0; i < 4; i++) net_arp_ip[i] = target[i];
		net_arp_have = 0;                        /* 强制重新解析 */
		for (v = 0; v < 3; v++) {
			net_arp_request(target);
			t0 = net_now();
			while (!net_arp_have && (net_now() - t0) < 100) net_poll();
			if (net_arp_have) break;
		}
		if (!net_arp_have) return -2;            /* ARP 超时 */
	}

	/* Phase 6b: this request gets its own connection slot so it cannot
	 * disturb (or be disturbed by) a socket the shell already opened. */
	{
		int slot = tcp_slot_alloc();
		if (slot < 0) return -5;
		cur_conn = slot;
	}
	/* TCP 握手 (带重试) */
	tcp_state = 1;
	tcp_dstp = port;
	tcp_rx_len = 0;
	tcp_seq  = 0x12340000;
	tcp_ack  = 0;
	for (i = 0; i < 4; i++) tcp_dip[i] = dip[i];
	for (v = 0; v < 3; v++) {
		tcp_send(0x02, 0, 0, dip, port);         /* SYN */
		t0 = net_now();
		while (tcp_state == 1 && (net_now() - t0) < 300) net_poll();
		if (tcp_state == 2) break;
		tcp_seq += 0x1000;                       /* 重试: 新序列号 */
	}
	if (tcp_state != 2) { tcp_state = 0; return -3; }

	/* 构造 HTTP GET 请求 */
	req[req_len++] = 'G'; req[req_len++] = 'E'; req[req_len++] = 'T'; req[req_len++] = ' ';
	if (path[0] != '/') req[req_len++] = '/';
	while (*path) req[req_len++] = *path++;
	req[req_len++] = ' '; req[req_len++] = 'H'; req[req_len++] = 'T'; req[req_len++] = 'T';
	req[req_len++] = 'P'; req[req_len++] = '/'; req[req_len++] = '1'; req[req_len++] = '.';
	req[req_len++] = '0'; req[req_len++] = '\r'; req[req_len++] = '\n';
	req[req_len++] = 'H'; req[req_len++] = 'o'; req[req_len++] = 's'; req[req_len++] = 't';
	req[req_len++] = ':'; req[req_len++] = ' ';
	for (i = 0; i < 4; i++) {
		v = dip[i]; wrote = 0;
		for (d = 100; d >= 1; d /= 10) {
			if (v >= d || wrote) { req[req_len++] = (uint8_t)('0' + v / d); v %= d; wrote = 1; }
		}
		if (i < 3) req[req_len++] = '.';
	}
	req[req_len++] = '\r'; req[req_len++] = '\n';
	req[req_len++] = 'C'; req[req_len++] = 'o'; req[req_len++] = 'n'; req[req_len++] = 'n';
	req[req_len++] = 'e'; req[req_len++] = 'c'; req[req_len++] = 't'; req[req_len++] = 'i';
	req[req_len++] = 'o'; req[req_len++] = 'n'; req[req_len++] = ':'; req[req_len++] = ' ';
	req[req_len++] = 'c'; req[req_len++] = 'l'; req[req_len++] = 'o'; req[req_len++] = 's';
	req[req_len++] = 'e'; req[req_len++] = '\r'; req[req_len++] = '\n';
	req[req_len++] = '\r'; req[req_len++] = '\n';
	tcp_send(0x18, req, req_len, dip, port);     /* PSH+ACK */
	tcp_seq += req_len;

	/* 等待响应: 数据段累积, 收到 FIN 或超时结束 */
	t0 = net_now();
	while (tcp_state == 2 && (net_now() - t0) < 500) net_poll();
	tcp_state = 0;

	if (tcp_rx_len > out_max) tcp_rx_len = out_max;
	for (i = 0; i < tcp_rx_len; i++) out[i] = tcp_rxbuf[i];
	{
		int got = tcp_rx_len;
		tcp_slot_free(cur_conn);
		*out_len = got;
		return got > 0 ? 0 : -4;
	}
}


/* =====================================================================
 * NE2000 (RTL8029) init - PCI probe + internal-buffer setup
 * ===================================================================== */
static int ne2k_init(void)
{
	uint8_t bus, dev, fn;
	uint32_t id, bar;
	int i, found = 0;

	for (bus = 0; bus < 8 && !found; bus++) {
		for (dev = 0; dev < 32 && !found; dev++) {
			for (fn = 0; fn < 8; fn++) {
				id = net_pci_read(bus, dev, fn, 0);
				if (id == 0xFFFFFFFF || id == 0) break;
				if ((id & 0xFFFF) == 0x10EC && (id >> 16) == 0x8029) {
					bar = net_pci_read(bus, dev, fn, 0x10) & ~3;
					ne2k_io = (uint16_t)bar;
					{
						uint32_t cmd = net_pci_read(bus, dev, fn, 0x04);
						net_pci_write(bus, dev, fn, 0x04, cmd | 0x07);
					}
					found = 1;
					break;
				}
			}
		}
	}
	if (!found) return -1;

	io_out_b(ne2k_io + NE_RESET, 0);
	io_in_b(ne2k_io + NE_RESET);
	ne2k_outb(NE_CR, NE_CR_STP | NE_CR_RD2);
	ne2k_outb(NE_DCR, 0x49);
	ne2k_outb(NE_PSTART, ne2k_start);
	ne2k_outb(NE_PSTOP, ne2k_stop);
	ne2k_outb(NE_BNRY, ne2k_start);
	ne2k_outb(NE_TPSR, 0x40);
	ne2k_outb(NE_RCR, 0x10);              /* promiscuous */
	ne2k_outb(NE_TCR, 0x00);
	ne2k_outb(NE_CR, NE_CR_PS0 | NE_CR_STP | NE_CR_RD2);
	io_out_b(ne2k_io + 0x07, ne2k_start); /* CURPAG */
	{
		uint8_t mbuf[12];
		ne2k_outb(NE_CR, NE_CR_STP | NE_CR_RD2);
		ne2k_outb(NE_RSAR0, 0x00);
		ne2k_outb(NE_RSAR1, 0x00);
		ne2k_outb(NE_RBCR0, 12);
		ne2k_outb(NE_RBCR1, 0x00);
		ne2k_outb(NE_CR, NE_CR_RREAD | NE_CR_STA | NE_CR_RD2);
		for (i = 0; i < 12; i += 2) {
			uint16_t w = io_in_w(ne2k_io + NE_DATA);
			mbuf[i] = (uint8_t)(w & 0xFF);
			mbuf[i + 1] = (uint8_t)(w >> 8);
		}
		for (i = 0; i < 6; i++) net_mac[i] = mbuf[i * 2];
	}
	ne2k_outb(NE_CR, NE_CR_STA | NE_CR_RD2);
	ne2k_outb(NE_ISR, 0xFF);
	return 0;
}

/* =====================================================================
 * RTL8139 (10EC:8139) - flat RX ring, four TX buffers, no descriptors
 * ===================================================================== */
#define RTL_IDR0      0x00
#define RTL_TSD0      0x10
#define RTL_TSAD0     0x20
#define RTL_RBSTART   0x30
#define RTL_CMD       0x37
#define RTL_CAPR      0x38
#define RTL_CBR       0x3A
#define RTL_IMR       0x3C
#define RTL_ISR       0x3E
#define RTL_TCR       0x40
#define RTL_RCR       0x44

#define RTL_RX_BUF    0x2D0000
#define RTL_RX_SIZE   8192
#define RTL_TX_BUF    0x2D4000
#define RTL_TX_NUM    4

static uint16_t rtl_io;
static int      rtl_tx_next;
static uint32_t rtl_rx_off;
static int      rtl8139_send(uint8_t *frame, int len);

static int rtl8139_init(void)
{
	uint8_t bus, dev, fn;
	uint32_t id, bar, cmd;
	int found = 0, i, t;

	for (bus = 0; bus < 8 && !found; bus++) {
		for (dev = 0; dev < 32 && !found; dev++) {
			for (fn = 0; fn < 8; fn++) {
				id = net_pci_read(bus, dev, fn, 0);
				if (id == 0xFFFFFFFF || id == 0) break;
				if ((id & 0xFFFF) == 0x10EC && (id >> 16) == 0x8139) {
					bar = net_pci_read(bus, dev, fn, 0x10);
					if (!(bar & 1)) break;          /* I/O BAR only */
					rtl_io = (uint16_t)(bar & ~0x1F);
					cmd = net_pci_read(bus, dev, fn, 0x04);
					net_pci_write(bus, dev, fn, 0x04, cmd | 0x05);
					found = 1;
					break;
				}
			}
		}
	}
	if (!found || !rtl_io) return -1;

	io_out_b(rtl_io + 0x52, 0x00);                  /* power on */
	io_out_b(rtl_io + RTL_CMD, 0x10);               /* software reset */
	for (t = 0; t < 100000; t++)
		if (!(io_in_b(rtl_io + RTL_CMD) & 0x10)) break;

	for (i = 0; i < 6; i++) net_mac[i] = io_in_b(rtl_io + RTL_IDR0 + i);
	{
		int zero = 1, ff = 1;
		for (i = 0; i < 6; i++) {
			if (net_mac[i]) zero = 0;
			if (net_mac[i] != 0xFF) ff = 0;
		}
		if (zero || ff) {
			static const uint8_t dflt[6] = { 0x52,0x54,0x00,0x12,0x34,0x56 };
			for (i = 0; i < 6; i++) net_mac[i] = dflt[i];
		}
	}

	rtl_rx_off = 0;
	io_out_w(rtl_io + RTL_IMR, 0x0000);              /* polled */
	io_out_w(rtl_io + RTL_ISR, 0xFFFF);
	io_out_l(rtl_io + RTL_RBSTART, RTL_RX_BUF);
	io_out_l(rtl_io + RTL_RCR, 0x0000000F);          /* AAP|APM|AM|AB, 8K */
	io_out_l(rtl_io + RTL_TCR, 0x00000600);
	io_out_l(rtl_io + RTL_TSD0, 0x00000000);
	io_out_b(rtl_io + RTL_CMD, 0x0C);                /* RX|TX enable */

	rtl_ok = 1;
	rtl_tx_next = 0;
	return 0;
}

static int rtl8139_send(uint8_t *frame, int len)
{
	int idx = rtl_tx_next, i;

	if (!rtl_ok || len > 1514) return -1;
	if (len < 60) {
		for (i = len; i < 60; i++) frame[i] = 0;
		len = 60;
	}
	net_memcpy((void*)(RTL_TX_BUF + idx * 2048), frame, len);
	io_out_l(rtl_io + RTL_TSAD0 + idx * 4, RTL_TX_BUF + idx * 2048);
	io_out_l(rtl_io + RTL_TSD0 + idx * 4, (uint32_t)len);
	for (i = 0; i < 1000000; i++)
		if (io_in_l(rtl_io + RTL_TSD0 + idx * 4) & 0x8000) break;
	rtl_tx_next = (idx + 1) & (RTL_TX_NUM - 1);
	return 0;
}

static void rtl8139_poll_rx(void)
{
	int guard = 64;

	if (!rtl_ok) return;
	while (guard-- > 0) {
		uint16_t cbr = io_in_w(rtl_io + RTL_CBR);
		uint8_t *p;
		uint16_t status, len;

		if ((uint16_t)rtl_rx_off == cbr) break;
		p = (uint8_t *)(RTL_RX_BUF + rtl_rx_off);
		status = (uint16_t)(p[0] | (p[1] << 8));
		len    = (uint16_t)(p[2] | (p[3] << 8));
		if (len < 8 || len > 1604) break;

		if ((status & 0x01) && len > 4)
			net_handle_frame(p + 4, (int)len - 4);   /* drop the CRC */

		rtl_rx_off = (rtl_rx_off + len + 4 + 3) & ~3u;
		rtl_rx_off %= RTL_RX_SIZE;
		io_out_w(rtl_io + RTL_CAPR, (uint16_t)(rtl_rx_off - 16));
	}
}

/* =====================================================================
 * probe log / configuration / lifecycle
 * ===================================================================== */
int net_send(const uint8_t *frame, uint32_t len)
{
	uint8_t *f = (uint8_t *)frame;
	if (!net_ready || !f || len < 14 || len > 1514) return -1;
	if (e1000_ok) return e1000_send(f, (int)len);
	if (pcnet_ok) return pcnet_send(f, (int)len);
	if (rtl_ok)   return rtl8139_send(f, (int)len);
	return ne2k_send(f, (int)len);
}

static char probe_buf[48];
static int  probe_len;

static void plog(const char *s)
{
	if (probe_len && probe_len < (int)sizeof(probe_buf) - 1)
		probe_buf[probe_len++] = ',';
	while (s && *s && probe_len < (int)sizeof(probe_buf) - 1)
		probe_buf[probe_len++] = *s++;
	probe_buf[probe_len] = 0;
}

const char *net_probe_log(void) { return probe_buf; }

void net_set_config(const uint8_t *ip, const uint8_t *gw, const uint8_t *dns)
{
	int i;
	if (ip)  for (i = 0; i < 4; i++) net_our_ip[i] = ip[i];
	if (gw)  for (i = 0; i < 4; i++) net_gw_ip[i] = gw[i];
	if (dns) for (i = 0; i < 4; i++) net_dns_ip[i] = dns[i];
}

int net_up(void) { return net_ready; }
int net_link_up(void) { return net_ready; }

int net_dhcp_lease(int *ok)
{
	int got = 0;
	if (!net_ready) return -1;
	if (net_dhcp(&got) == 0 && got) {
		if (ok) *ok = 1;
		return 0;
	}
	if (ok) *ok = 0;
	return -1;
}

void net_get_stats(int *tx, int *rx, int *arp_rx, int *ip_rx)
{
	if (tx) *tx = net_tx_cnt;
	if (rx) *rx = net_rx_cnt;
	if (arp_rx) *arp_rx = net_arp_rx_cnt;
	if (ip_rx) *ip_rx = net_ip_rx_cnt;
}

int net_init(void)
{
	probe_buf[0] = 0;
	probe_len = 0;

	if (e1000_init() == 0) {
		plog("e1000:ok");
	} else if (pcnet_init() == 0) {
		plog("pcnet:ok");
	} else if (ne2k_init() == 0) {
		plog("ne2000:ok");
	} else {
		plog("no-nic");
		return -1;
	}

	net_ready = 1;

	/* defaults for QEMU user-net; DHCP overwrites them when it answers */
	net_set_config((const uint8_t[]){10, 0, 2, 15},
	               (const uint8_t[]){10, 0, 2, 2},
	               (const uint8_t[]){10, 0, 2, 3});

	{
		uint32_t t0 = net_now();
		while (net_now() - t0 < 10) net_poll();   /* let the link settle */
	}
	{
		int ok = 0;
		net_dhcp_lease(&ok);
		if (!ok) net_dhcp_lease(&ok);             /* one retry */
		plog(ok ? "dhcp:ok" : "dhcp:none");
	}
	return 0;
}

/* ---- string/socket adapter layer (saved from the original port) ---- */

/* =====================================================================
 * CatOS 适配层：字符串接口 + socket 封装
 *
 * 旧 CatOS 的协议栈用的是 4 字节 IP 数组；内核里其他地方（shell、
 * CE ABI、hwinfo）习惯用 "1.2.3.4" 字符串，所以这里补一层薄封装。
 * TCP 仍然只支持一条连接（和旧实现一致，net_curl 也共用它）。
 * ===================================================================== */

/* "1.2.3.4" -> 4 字节；成功 0 */
int net_parse_ip(const char *s, uint8_t ip[4])
{
	int part = 0, val = 0, digits = 0;
	const char *p = s;
	if (!s || !*s) return -1;
	for (;;) {
		char c = *p++;
		if (c >= '0' && c <= '9') {
			val = val * 10 + (c - '0');
			if (++digits > 3 || val > 255) return -1;
		} else if (c == '.' || c == 0) {
			if (!digits) return -1;
			ip[part++] = (uint8_t)val;
			val = 0; digits = 0;
			if (c == 0) break;
			if (part > 3) return -1;
		} else {
			return -1;
		}
	}
	return part == 4 ? 0 : -1;
}

static void net_ip_to_str(const uint8_t *ip, char *out)
{
	int i, n = 0;
	for (i = 0; i < 4; i++) {
		int v = ip[i];
		char t[4];
		int k = 0;
		if (v == 0) t[k++] = '0';
		while (v > 0) { t[k++] = (char)('0' + v % 10); v /= 10; }
		while (k > 0) out[n++] = t[--k];
		if (i < 3) out[n++] = '.';
	}
	out[n] = 0;
}

/* 解析目的 MAC：同网段直接 ARP 目标，跨网段 ARP 网关 */
static int net_arp_for(const uint8_t *dip, uint8_t mac[6])
{
	uint8_t target[4];
	int i, same = 1;
	for (i = 0; i < 3; i++)
		if (dip[i] != net_our_ip[i]) same = 0;
	if (same) {
		for (i = 0; i < 4; i++) target[i] = dip[i];
	} else if (net_gw_ip[0] || net_gw_ip[1] || net_gw_ip[2] || net_gw_ip[3]) {
		for (i = 0; i < 4; i++) target[i] = net_gw_ip[i];
	} else {
		for (i = 0; i < 4; i++) target[i] = dip[i];
	}
	for (i = 0; i < 4; i++) net_arp_ip[i] = target[i];
	if (net_arp_have && net_arp_mac[0]) {
		for (i = 0; i < 6; i++) mac[i] = net_arp_mac[i];
		return 0;
	}
	net_arp_request(target);
	{
		uint32_t t0 = net_now();
		while (!net_arp_have && net_now() - t0 < 100) net_poll();
	}
	if (!net_arp_have) return -1;
	for (i = 0; i < 6; i++) mac[i] = net_arp_mac[i];
	return 0;
}

int net_dns_lookup(const char *host, uint8_t ip[4])
{
	if (!net_ready) return -1;
	if (net_parse_ip(host, ip) == 0) return 0;
	return net_dns_resolve((const uint8_t *)host, ip) == 0 ? 0 : -2;
}

int net_ping(const char *host)
{
	uint8_t ip[4];
	int ok = 0, rtt = 0;
	if (!net_ready) return -1;
	if (net_parse_ip(host, ip) != 0) {
		if (net_dns_resolve((const uint8_t *)host, ip) != 0) return -2;
	}
	if (net_ping_ip(ip, &ok, &rtt) != 0) return -1;
	return ok ? 0 : -1;
}

int net_udp_send(const char *ipstr, uint16_t port, const uint8_t *data, uint32_t len)
{
	uint8_t dst[4], mac[6];
	if (!net_ready) return -1;
	if (net_parse_ip(ipstr, dst) != 0) {
		if (net_dns_resolve((const uint8_t *)ipstr, dst) != 0) return -1;
	}
	if (net_arp_for(dst, mac) != 0) return -1;
	return net_udp_xmit_mac(net_our_ip, dst, 0xE001, port, data, (int)len, mac);
}

int net_udp_recv(char *ip_out, int *port_out, uint8_t *buf, int max)
{
	int n;
	if (udp_rx_len <= 0 || !buf || max <= 0) return 0;
	n = udp_rx_len;
	if (n > max) n = max;
	if (ip_out) net_ip_to_str(udp_rx_ip, ip_out);
	if (port_out) *port_out = (int)udp_rx_sport;
	net_memcpy(buf, udp_rx_data, n);
	udp_rx_len = 0;
	return n;
}

/* ---- HTTPS GET (T3): DNS -> TCP -> TLS1.3 -> HTTP -> close ---- */
int net_https_get(const char *url, char *out, int max);

/* ---- HTTP GET: [http://]host[:port][/path] -> net_curl() ---- */
int net_http_get(const char *url, char *out, int max)
{
	const char *p = url;
	char host[64];
	char path[128];
	int hp = 0, pp = 0, port = 80, i;
	uint8_t ip[4];
	int rlen = 0;

	if (!net_ready || !url || max <= 0) return -1;
	if (p[0] == 'h' && p[1] == 't' && p[2] == 't' && p[3] == 'p') {
		if (p[4] == 's') return net_https_get(url, out, max);  /* TLS 1.3 (T3) */
		p += 4;
		if (p[0] == ':' && p[1] == '/' && p[2] == '/') p += 3;
	}
	while (*p && *p != ':' && *p != '/' && hp < (int)sizeof(host) - 1) host[hp++] = *p++;
	host[hp] = 0;
	if (*p == ':') {
		port = 0;
		p++;
		while (*p >= '0' && *p <= '9') { port = port * 10 + (*p - '0'); p++; }
		if (port <= 0 || port > 65535) return -1;
	}
	path[pp++] = '/';
	if (*p == '/') p++;
	while (*p && pp < (int)sizeof(path) - 1) path[pp++] = *p++;
	path[pp] = 0;
	if (!hp) return -1;

	if (net_parse_ip(host, ip) != 0) {
		if (net_dns_resolve((const uint8_t *)host, ip) != 0) return -2;
	}
	/* 目标 MAC：跨网段走网关 */
	{
		uint8_t mac[6];
		if (net_arp_for(ip, mac) != 0) return -3;
	}
	if (net_curl(ip, (uint16_t)port, (uint8_t *)path, (uint8_t *)out, max, &rlen) != 0)
		return rlen > 0 ? rlen : -3;
	for (i = 0; i < rlen; i++)
		if (i + 3 < rlen && out[i] == '\r' && out[i + 1] == '\n' &&
		    out[i + 2] == '\r' && out[i + 3] == '\n')
			break;
	return rlen;                                  /* 含响应头，和旧 curl 一致 */
}

/* ---- socket 封装（单连接，和旧实现的 TCP 状态机共用） ---- */
static int tcp_conn_open_at(int slot, const uint8_t *dip, uint16_t port)
{
	int i, v;
	uint32_t t0;

	if (!net_ready || slot < 0 || slot >= TCP_MAX_CONN) return -1;
	cur_conn = slot;
	{
		uint8_t mac[6];
		if (net_arp_for(dip, mac) != 0) return -3;
	}
	tcp_state = 1;
	tcp_dstp = port;
	tcp_rx_len = 0;
	tcp_seq = 0x50000000u;
	tcp_ack = 0;
	for (i = 0; i < 4; i++) tcp_dip[i] = dip[i];

	for (v = 0; v < 3; v++) {
		tcp_send(0x02, 0, 0, tcp_dip, port);      /* SYN */
		t0 = net_now();
		while (tcp_state == 1 && net_now() - t0 < 300) net_poll();
		if (tcp_state == 2) return 0;
		tcp_seq += 0x1000;
	}
	tcp_state = 0;
	return -3;
}

int sock_open(void)
{
	if (!net_ready) return -1;
	return tcp_slot_alloc();
}

int sock_connect(int fd, const char *host, int port)
{
	uint8_t ip[4];
	if (fd < 0 || fd >= TCP_MAX_CONN || !conns[fd].used) return -1;
	if (port <= 0 || port > 65535) return -1;
	if (net_parse_ip(host, ip) != 0) {
		if (net_dns_resolve((const uint8_t *)host, ip) != 0) return -2;
	}
	{
		int r = tcp_conn_open_at(fd, ip, (uint16_t)port);
		if (r != 0) tcp_slot_free(fd);
		return r;
	}
}

int sock_send(int fd, const void *buf, int len)
{
	if (fd < 0 || fd >= TCP_MAX_CONN || !conns[fd].used) return -1;
	cur_conn = fd;
	if (tcp_state != 2 || len <= 0) return -1;
	if (tcp_send(0x18, (uint8_t *)buf, len, tcp_dip, tcp_dstp) != 0) return -1;
	{
		tcp_conn_t *c = &conns[fd];
		int n = len > (int)sizeof(c->rtx_data) ? (int)sizeof(c->rtx_data) : len;
		for (int i = 0; i < n; i++) c->rtx_data[i] = ((const uint8_t *)buf)[i];
		c->rtx_len = n;
		c->rtx_seq = tcp_seq;          /* sequence BEFORE the payload */
		c->rtx_flags = 0x18;
		c->rtx_time = net_now();
		c->rtx_tries = 0;
		c->awaiting_ack = 1;
	}
	tcp_seq += (uint32_t)len;
	return len;
}

int sock_recv(int fd, void *buf, int max)
{
	int n, i;
	if (fd < 0 || fd >= TCP_MAX_CONN || !conns[fd].used || max <= 0) return -1;
	cur_conn = fd;
	if (tcp_rx_len <= 0) {
		net_poll();
		if (tcp_rx_len <= 0) return tcp_state == 4 ? -1 : 0;
	}
	n = tcp_rx_len;
	if (n > max) n = max;
	net_memcpy(buf, tcp_rxbuf, n);
	if (n < tcp_rx_len) {
		for (i = n; i < tcp_rx_len; i++) tcp_rxbuf[i - n] = tcp_rxbuf[i];
	}
	tcp_rx_len -= n;
	return n;
}

int sock_close(int fd)
{
	if (fd < 0 || fd >= TCP_MAX_CONN || !conns[fd].used) return -1;
	cur_conn = fd;
	if (tcp_state == 2) {
		tcp_send(0x11, 0, 0, tcp_dip, tcp_dstp);  /* FIN+ACK */
		tcp_seq++;
	}
	tcp_slot_free(fd);
	return 0;
}

int sock_state(int fd)
{
	if (fd < 0 || fd >= TCP_MAX_CONN) return -1;
	return conns[fd].state;
}

int sock_peer_closed(int fd)
{
	if (fd < 0 || fd >= TCP_MAX_CONN) return 0;
	return conns[fd].state == 4;
}

/* Phase 15: TCP retransmission timer.
 *
 * Every send records the segment plus its starting sequence number.  While
 * an ACK is outstanding, a tick older than the current timeout re-sends it
 * from the original sequence.  The timeout doubles each round (300 ms up to
 * 2.4 s) and after five attempts the connection is declared dead instead of
 * hanging the caller forever.
 */
void net_tick(void) {
	if (!tcp_tab_ready) return;
	uint32_t now = net_now();
	for (int i = 0; i < TCP_MAX_CONN; i++) {
		tcp_conn_t *c = &conns[i];
		if (!c->used || !c->awaiting_ack) continue;
		if (c->state != 2) { c->awaiting_ack = 0; continue; }

		uint32_t to = 30u << (c->rtx_tries > 3 ? 3 : c->rtx_tries);
		if (now - c->rtx_time < to) continue;

		if (c->rtx_tries >= 5) {
			c->state = 4;              /* peer is gone: fail the socket */
			c->awaiting_ack = 0;
			klog_add("NET", "tcp: retransmit gave up");
			continue;
		}

		int saved_conn = cur_conn;
		cur_conn = i;
		{
			uint32_t saved_seq = tcp_seq;
			tcp_seq = c->rtx_seq;
			tcp_send(c->rtx_flags, c->rtx_len ? c->rtx_data : 0,
			         c->rtx_len, c->dip, c->dstp);
			tcp_seq = saved_seq;
		}
		cur_conn = saved_conn;

		c->rtx_tries++;
		c->rtx_time = now;
	}
}                            /* 无重传定时器 */

/* ---- 自检（nettest 命令） ---- */
typedef struct { char *p; int n; int max; } nsbuf_t;
static void ns_ch(nsbuf_t *b, char c) { if (b->n + 1 < b->max) { b->p[b->n++] = c; b->p[b->n] = 0; } }
static void ns_str(nsbuf_t *b, const char *s) { while (*s) ns_ch(b, *s++); }
static void ns_num(nsbuf_t *b, int v)
{
	char t[12]; int n = 0;
	if (v < 0) { ns_ch(b, '-'); v = -v; }
	if (v == 0) { ns_ch(b, '0'); return; }
	while (v > 0 && n < 11) { t[n++] = (char)('0' + v % 10); v /= 10; }
	while (n > 0) ns_ch(b, t[--n]);
}
static void ns_ip(nsbuf_t *b, const uint8_t *ip)
{
	for (int i = 0; i < 4; i++) { ns_num(b, ip[i]); if (i < 3) ns_ch(b, '.'); }
}

int net_selftest(char *out, int max)
{
	nsbuf_t b; int fails = 0, ok = 0, rtt = 0;
	char gw[20];
	b.p = out; b.n = 0; b.max = max;
	if (max > 0) out[0] = 0;
	if (!net_ready) { ns_str(&b, "nettest: NIC not initialised\n"); return -1; }

	ns_str(&b, "nettest: "); ns_str(&b, net_adapter_name());
	ns_str(&b, "  ip="); ns_ip(&b, net_our_ip);
	ns_str(&b, " gw=");  ns_ip(&b, net_gw_ip);
	ns_str(&b, " dns="); ns_ip(&b, net_dns_ip);
	ns_str(&b, " probe="); ns_str(&b, net_probe_log()); ns_str(&b, "\n");

	net_ip_to_str(net_gw_ip, gw);
	ns_str(&b, "  arp  gateway ................ ");
	if (net_ping_ip(net_gw_ip, &ok, &rtt) == 0 && ok) ns_str(&b, "PASS\n");
	else { ns_str(&b, "FAIL\n"); fails++; }

	ns_str(&b, "  icmp gateway ................ ");
	{
		int ok2 = 0, rtt2 = 0;
		if (net_ping_ip(net_gw_ip, &ok2, &rtt2) == 0 && ok2) {
			ns_str(&b, "PASS ("); ns_num(&b, (int)rtt2); ns_str(&b, " ticks)\n");
		} else { ns_str(&b, "FAIL\n"); fails++; }
	}

	ns_str(&b, "  dns  example.com ............ ");
	{
		uint8_t dip[4];
		if (net_dns_resolve((const uint8_t *)"example.com", dip) == 0) {
			ns_str(&b, "PASS ("); ns_ip(&b, dip); ns_str(&b, ")\n");
		} else { ns_str(&b, "FAIL\n"); fails++; }
	}

	ns_str(&b, "  counters tx="); ns_num(&b, net_tx_cnt);
	ns_str(&b, " rx="); ns_num(&b, net_rx_cnt);
	ns_str(&b, " arp="); ns_num(&b, net_arp_rx_cnt);
	ns_str(&b, " ip="); ns_num(&b, net_ip_rx_cnt); ns_str(&b, "\n");

	ns_str(&b, "nettest: "); ns_num(&b, fails); ns_str(&b, " failure(s)\n");
	return fails;
}



/* ---- HTTPS GET (T3) ---- */
struct tls_sock_ud { int fd; };
static int tls_sock_send(void *ud, const uint8_t *buf, int len) {
    struct tls_sock_ud *u=(struct tls_sock_ud*)ud;
    /* TCP send is capped at 1500 bytes per segment; TLS records fit here. */
    if (len > 1400) return -1;
    return sock_send(u->fd, buf, len);
}
static int tls_sock_recv(void *ud, uint8_t *buf, int max) {
    struct tls_sock_ud *u=(struct tls_sock_ud*)ud;
    return sock_recv(u->fd, buf, max);
}
static uint32_t tls_sock_now(void *ud) { (void)ud; return proc_ticks()*10; } /* ms */

int net_https_get(const char *url, char *out, int max)
{
    const char *p=url;
    char host[96], path[192];
    int hp=0, pp=0, port=443;
    if (!net_ready || !url || max<=0) return -1;
    if (p[0]=='h'&&p[1]=='t'&&p[2]=='t'&&p[3]=='p') {
        if (p[4]!='s') return -1;
        p+=4; if (p[0]==':') p+=3;
    }
    while (*p && *p!=':' && *p!='/' && hp<(int)sizeof(host)-1) host[hp++]=*p++;
    host[hp]=0;
    if (*p==':') { port=0;p++; while(*p>='0'&&*p<='9'){port=port*10+(*p-'0');p++;} }
    path[pp++]='/';
    if (*p=='/') p++;
    while (*p && pp<(int)sizeof(path)-1) path[pp++]=*p++;
    path[pp]=0;
    if (!hp) return -1;

    int fd=sock_open();
    if (fd<0) return -1;
    if (sock_connect(fd,host,port)!=0) { sock_close(fd); return -2; }

    struct tls_sock_ud ud={fd};
    tls_io_t io={tls_sock_send,tls_sock_recv,tls_sock_now,&ud};
    tls_keys_t keys;
    x509_cert_t cert;
    int r=tls_handshake(&io,host,&keys,&cert);
    if (r!=TLS_OK) { sock_close(fd); return -3; }

    /* send HTTP GET over TLS */
    char req[512];
    int rl=0;
    const char *h1="GET ";
    for(int i=0;h1[i];i++)req[rl++]=h1[i];
    for(int i=0;path[i];i++)req[rl++]=path[i];
    const char *h2=" HTTP/1.1\r\nHost: ";
    for(int i=0;h2[i];i++)req[rl++]=h2[i];
    for(int i=0;host[i];i++)req[rl++]=host[i];
    const char *h3="\r\nUser-Agent: CatOS/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n";
    for(int i=0;h3[i];i++)req[rl++]=h3[i];
    static uint8_t sealed[TLS_REC_MAX+32];
    int sn=tls_seal_record(&keys,0,(const uint8_t*)req,rl,23,sealed,sizeof(sealed));
    if (sn<0||sn>1400) { sock_close(fd); return -4; }
    if (sock_send(fd,sealed,sn)<0) { sock_close(fd); return -4; }

    /* read TLS application records until close/EOF */
    int total=0;
    uint32_t t0=proc_ticks();
    while (total<max-1) {
        static uint8_t plain[TLS_REC_MAX]; int it;
        int n=tls_recv_record(&io,&keys,1,plain,sizeof(plain),&it);
        if (n<=0) break;
        if (it==21) break;                 /* alert */
        if (it!=23) continue;              /* NewSessionTicket (22) etc: not HTTP body */
        int take=n; if (total+take>max-1) take=max-1-total;
        net_memcpy(out+total,plain,take); total+=take;
        if (proc_ticks()-t0>600) break;    /* 60s timeout */
    }
    out[total]=0;
    sock_close(fd);
    return total>0?total:-5;
}


/* ---- net_fetch (T4): HTTP/1.1 GET with status, chunked decode, redirects.
 * Returns decoded body length, or -errno-style negative on failure. ---- */
int net_fetch(const char *url, char *out, int max)
{
    static char cururl[512];
    static char raw[32768];
    static uint8_t decoded[32768];
    if (!url || !out || max<=0) return -1;
    int sl=0; while (url[sl] && sl<500) cururl[sl]=url[sl], sl++; cururl[sl]=0;
    for (int hop=0; hop<5; hop++) {
        int n=net_http_get(cururl,raw,sizeof(raw)-1);
        if (n<=0) return -5;
        int st=http_status((const uint8_t*)raw,n);
        if (st>=300 && st<400) {
            char path[512];
            if (http_redirect_path((const uint8_t*)raw,n,path,sizeof(path))<0) return -6;
            /* rebuild URL: scheme://host + path */
            const char *pp=cururl; int scheme=0;
            while (pp[scheme] && pp[scheme]!='/') scheme++;
            /* find "://" then host end */
            const char *h=cururl; int hs=0;
            while (h[hs] && h[hs]!='/') hs++;
            int auth_start=0;
            /* locate start of authority (after ://) */
            for (int i=0;i+2<hs;i++) if (cururl[i]==':'&&cururl[i+1]=='/'&&cururl[i+2]=='/') { auth_start=i+3; break; }
            int authority_len=hs-auth_start;
            int o=0;
            for (int i=0;i<auth_start && o<500;i++) cururl[o++]=cururl[i]; /* "http://" prefix */
            for (int i=0;i<authority_len && o<500;i++) cururl[o++]=cururl[auth_start+i];
            for (int i=0;path[i] && o<500;i++) cururl[o++]=path[i];
            cururl[o]=0;
            continue;
        }
        int dl=http_decode_body((const uint8_t*)raw,n,decoded,sizeof(decoded));
        if (dl<0) return -7;
        if (dl>max) dl=max;
        for (int i=0;i<dl;i++) out[i]=(char)decoded[i];
        return dl;
    }
    return -8; /* too many redirects */
}

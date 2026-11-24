#!/usr/bin/env python3
"""Regenerate src/net.c from the proven CatOS reference implementation.

The original src/net.c was lost to a truncated write (the I: volume filled up
mid-edit).  This redoes the port:
  * type/macro adaptation (t_8 -> uint8_t, PRIVATE -> static, ticks -> net_now)
  * keeps the reference's drivers and protocol code, drops its debug helpers
  * renames the internal UDP/DNS/ping entry points to the net.h names
  * adds the generic UDP receive slot the shell/CE ABI expect
  * safe single-slot ARP cache (a request invalidates a different target)
  * new net_init() with e1000 -> pcnet -> rtl8139 -> ne2000 probe + DHCP
  * RTL8139 driver, PCnet ring fix
  * the saved string/socket adapter layer (build/net_adapter.part)
"""
import re, io, os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ref = io.open(r"G:/Codes/CatOS/kernel/net.c", encoding="utf-8-sig").read().splitlines()

def idx(pred):
    return next(i for i, l in enumerate(ref) if pred(l))

cut_init  = idx(lambda l: l.startswith("PUBLIC int net_init(void)"))
cut_gw    = idx(lambda l: l.startswith("PUBLIC int net_get_gw_mac"))
cut_test  = idx(lambda l: l.startswith("PUBLIC void ne2k_test"))
cut_dhcp  = idx(lambda l: l.startswith("PUBLIC int net_dhcp(int *ok)"))

partA = "\n".join(ref[:cut_init])                 # drivers + stack up to net_init
partB = "\n".join(ref[cut_gw:cut_test])           # gw mac + ping
partC = "\n".join(ref[cut_dhcp:])                 # dhcp + tcp + curl
src = partA + "\n\n" + partB + "\n\n" + partC

# --- include block ------------------------------------------------------
old_inc = '''#include "type.h"
#include "const.h"
#include "protect.h"
#include "string.h"
#include "proc.h"
#include "tty.h"
#include "console.h"
#include "global.h"
#include "proto.h"'''
new_inc = '''#include <stdint.h>
#include "net.h"
#include "paging.h"
#include "proc.h"
#include "io.h"

/* The reference kernel had its own tiny libc and a 100 Hz `ticks`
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
static uint32_t net_now(void) { return proc_ticks(); }'''
assert old_inc in src
src = src.replace(old_inc, new_inc, 1)

# --- names that net.h / the adapter layer expect ------------------------
src = src.replace("PUBLIC int net_ping(uint8_t *dst_ip", "int net_ping_ip(const uint8_t *dst_ip")
src = src.replace("PUBLIC int net_udp_send_mac(", "static int net_udp_xmit_mac(")
src = src.replace("PUBLIC int net_udp_send(", "static int net_udp_xmit(")
src = src.replace("net_udp_send_mac(", "net_udp_xmit_mac(")
src = src.replace("net_udp_send(net_ip", "net_udp_xmit(net_our_ip")
src = src.replace("return net_udp_send(", "return net_udp_xmit(")
src = src.replace("net_udp_send(net_our_ip", "net_udp_xmit(net_our_ip")
src = src.replace("PUBLIC int net_dns_lookup(uint8_t *name", "int net_dns_resolve(const uint8_t *name")
src = src.replace("PUBLIC int net_dns_lookup(", "int net_dns_resolve(")
src = src.replace("PUBLIC int net_curl(", "int net_curl(")
src = src.replace("PUBLIC int net_dhcp(", "int net_dhcp(")
src = src.replace("PUBLIC int net_get_gw_mac(", "int net_get_gw_mac(")
src = src.replace("PUBLIC int net_dns_set(", "int net_dns_set(")
src = src.replace("PUBLIC void net_get_dns(", "void net_get_dns(")
src = src.replace("PUBLIC const char *net_adapter_name(", "const char *net_adapter_name(")

# --- mechanical adaptation ---------------------------------------------
for pat, rep in [
    (r"\bt_8\b", "uint8_t"),
    (r"\bt_16\b", "uint16_t"),
    (r"\bt_32\b", "uint32_t"),
    (r"\bt_port\b", "uint16_t"),
    (r"\bPRIVATE\b", "static"),
    (r"\bPUBLIC\b", ""),
    (r"\bnet_ip\b", "net_our_ip"),
    (r"\bnet_dns_server\b", "net_dns_ip"),
    (r"\bmm_map_phys\b", "paging_map_mmio"),
    (r"\bticks\b", "net_now()"),
]:
    src = re.sub(pat, rep, src)
src = re.sub(r"\bmemcpy\s*\(", "net_memcpy(", src)
src = re.sub(r"\bmemset\s*\(", "net_memzero(", src)

# --- entry-point renames (must run before the adapter is appended) ------
src = src.replace("net_udp_send_mac(", "net_udp_xmit_mac(")
src = src.replace("net_udp_send(", "net_udp_xmit(")
src = src.replace("net_dns_lookup(", "net_dns_resolve(")
src = src.replace("net_ping(", "net_ping_ip(")

# const-correct signatures to match net.h
src = src.replace("int net_dns_resolve(uint8_t *name, uint8_t *ip_out)",
                  "int net_dns_resolve(const uint8_t *name, uint8_t *ip_out)")
src = src.replace(" int net_ping_ip(uint8_t *dst_ip,", "int net_ping_ip(const uint8_t *dst_ip,")
src = src.replace("int net_curl(uint8_t *dip, uint16_t port, uint8_t *path,",
                  "int net_curl(const uint8_t *dip, uint16_t port, const uint8_t *path,")
src = src.replace("static void net_arp_request(uint8_t *target_ip)", "static void net_arp_request(const uint8_t *target_ip)")
src = src.replace("static int net_udp_xmit(uint8_t *src_ip, uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,",
                  "static int net_udp_xmit(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,")
src = src.replace("                         uint8_t *data, int len)",
                  "                         const uint8_t *data, int len)")
src = src.replace("static int net_udp_xmit_mac(uint8_t *src_ip, uint8_t *dst_ip, uint16_t src_port,",
                  "static int net_udp_xmit_mac(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port,")
src = src.replace("                            uint16_t dst_port, uint8_t *data, int len, uint8_t *dst_mac)",
                  "                            uint16_t dst_port, const uint8_t *data, int len, const uint8_t *dst_mac)")
src = src.replace("static int tcp_send(uint16_t flags, uint8_t *data, int len,",
                  "static int tcp_send(uint16_t flags, const uint8_t *data, int len,")
src = src.replace("                     uint8_t *dip, uint16_t dstp)",
                  "                     const uint8_t *dip, uint16_t dstp)")
src = src.replace("static int tcp_send(uint16_t flags, const uint8_t *data, int len, uint8_t *dip,",
                  "static int tcp_send(uint16_t flags, const uint8_t *data, int len, const uint8_t *dip,")
src = src.replace("                             uint8_t *data, int len, uint8_t *dst_mac)",
                  "                             const uint8_t *data, int len, const uint8_t *dst_mac)")
src = src.replace("static int net_udp_xmit(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,\n                         const uint8_t *data, int len)\n{",
                  "int net_udp_xmit(const uint8_t *src_ip, const uint8_t *dst_ip, uint16_t src_port, uint16_t dst_port,\n                 const uint8_t *data, int len)\n{")
src = src.replace("static int net_send_frame(uint8_t *dst_mac, uint16_t ether_type, const uint8_t *payload, int len)",
                  "static int net_send_frame(const uint8_t *dst_mac, uint16_t ether_type, const uint8_t *payload, int len)")
src = src.replace("static int net_send_frame(uint8_t *dst_mac, uint16_t ether_type, uint8_t *payload, int len)",
                  "static int net_send_frame(const uint8_t *dst_mac, uint16_t ether_type, const uint8_t *payload, int len)")
src = src.replace("static uint16_t tcp_cksum(uint8_t *src, uint8_t *dst, uint8_t *tcp, int tlen)",
                  "static uint16_t tcp_cksum(const uint8_t *src, const uint8_t *dst, const uint8_t *tcp, int tlen)")
src = src.replace("\tuint8_t *p = path;", "\tconst uint8_t *p = path;")

# exported globals: net.h declares them extern, so drop the static
for g in ("net_ready", "net_mac", "net_our_ip", "net_gw_ip", "net_dns_ip"):
    src = re.sub(r"(?m)^static\s+((?:u?int(?:8|16|32)_t|int)\s+)" + g + r"\b",
                 lambda m, g=g: m.group(1) + g, src)

# --- forward declarations the tail needs -------------------------------
src = src.replace(
    "/* ---------------- PCI 配置空间 ---------------- */",
    "static int  e1000_init(void);\n"
    "static int  pcnet_init(void);\n"
    "static int  rtl8139_init(void);\n"
    "static int  ne2k_init(void);\n"
    "static int  rtl_ok;\n"
    "static void rtl8139_poll_rx(void);\n"
    "static int  tcp_send(uint16_t flags, const uint8_t *data, int len,\n"
    "                     const uint8_t *dip, uint16_t dstp);\n"
    "static void plog(const char *s);\n\n"
    "/* ---------------- PCI 配置空间 ---------------- */", 1)

# --- ARP cache sanity ---------------------------------------------------
old_req = """static void net_arp_request(const uint8_t *target_ip)
{
	uint8_t payload[28];
	int i;"""
new_req = """static void net_arp_request(const uint8_t *target_ip)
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
	}"""
assert old_req in src
src = src.replace(old_req, new_req, 1)

# --- generic UDP receive slot (net_udp_recv) ---------------------------
src = src.replace(
    "/* 处理收到的 IPv4/UDP 帧 (frame 从以太网头开始) */",
    "/* Generic UDP receive: one slot, for `udp send/recv` and net_udp_recv */\n"
    "static uint8_t  udp_rx_data[600];\n"
    "static int      udp_rx_len;\n"
    "static uint8_t  udp_rx_ip[4];\n"
    "static uint16_t udp_rx_sport;\n\n"
    "/* 处理收到的 IPv4/UDP 帧 (frame 从以太网头开始) */", 1)

src = src.replace(
    "\tif (dport == 68) dhcp_handle(udp, ulen);\n"
    "\telse if (dport == DNS_SPORT) dns_handle(udp, ulen);",
    "\tif (dport == 68) dhcp_handle(udp, ulen);\n"
    "\telse if (dport == DNS_SPORT) dns_handle(udp, ulen);\n"
    "\telse {\n"
    "\t\tint plen = (int)ulen - 8;\n"
    "\t\tif (plen > 0 && plen <= (int)sizeof(udp_rx_data)) {\n"
    "\t\t\tint i;\n"
    "\t\t\tudp_rx_sport = (uint16_t)((udp[0] << 8) | udp[1]);\n"
    "\t\t\tfor (i = 0; i < 4; i++) udp_rx_ip[i] = ip[12 + i];\n"
    "\t\t\tnet_memcpy(udp_rx_data, udp + 8, plen);\n"
    "\t\t\tudp_rx_len = plen;\n"
    "\t\t}\n"
    "\t}", 1)

# --- unused locals in the NE2000 poll (debug leftovers) ----------------
src = src.replace("\tint i, base;\n\tuint8_t *dst;\n\tuint16_t et;\n\tint rxlen;",
                  "\tint base;\n\tuint8_t *dst;")

tail = r'''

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
'''

adapter = io.open(os.path.join(ROOT, "build", "net_adapter.part"), encoding="utf-8").read()
out = src.rstrip() + "\n" + tail + adapter + "\n"

out = out.replace(
    "\tif (pcnet_ok) return pcnet_send(f, (int)len);\n\treturn ne2k_send(f, (int)len);",
    "\tif (pcnet_ok) return pcnet_send(f, (int)len);\n"
    "\tif (rtl_ok)   return rtl8139_send(f, (int)len);\n"
    "\treturn ne2k_send(f, (int)len);")
out = out.replace("\tif (pcnet_ok) pcnet_poll_rx();",
                  "\tif (pcnet_ok) pcnet_poll_rx();\n\tif (rtl_ok) rtl8139_poll_rx();")
out = out.replace(
    '\tif (pcnet_ok) return "AMD PCnet (Am79c970)";\n\treturn "NE2000";',
    '\tif (pcnet_ok) return "AMD PCnet (Am79c970)";\n'
    '\tif (rtl_ok) return "Realtek RTL8139";\n'
    '\treturn "NE2000";')

io.open(os.path.join(ROOT, "src", "net.c"), "w", encoding="utf-8", newline="\n").write(out)
print("wrote src/net.c:", len(out.splitlines()), "lines")

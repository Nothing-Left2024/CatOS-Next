#ifndef NET_H
#define NET_H

#include <stdint.h>

/*
 * CatOS networking.
 *
 * src/net.c is a direct port of the original CatOS kernel/net.c, so the
 * drivers and the protocol stack are the ones that were proven there:
 *
 *   drivers : NE2000 / RTL8029 (I/O + remote DMA), Intel e1000 (MMIO + DMA
 *             rings), AMD PCnet-PCI (I/O + DMA rings)
 *   stack   : Ethernet ARP / IPv4 / ICMP (echo reply + ping) / UDP / DHCP
 *             client / DNS resolver / TCP client + HTTP GET (`curl`)
 *
 * The original file used 4-byte IP arrays everywhere; the small string
 * wrappers at the end of net.c (net_ping, net_dns_lookup, net_http_get,
 * net_udp_send/recv) keep the shell and the CE ABI unchanged.
 *
 * QEMU user-net (slirp) defaults: guest 10.0.2.15, gateway 10.0.2.2,
 * DNS 10.0.2.3.  Anything that answers DHCP replaces them at boot.
 */

/* ---- driver / lifecycle ---- */
int  net_init(void);                    /* probe + start the NIC, then DHCP */
int  net_up(void);                      /* 1 when the NIC is running */
int  net_link_up(void);                 /* 1 when the link is usable */
void net_poll(void);                    /* service RX (ARP/ICMP/... answers) */
int  net_send(const uint8_t *frame, uint32_t len);   /* raw Ethernet frame */

/* ---- adapter information (about / hwinfo / netdiag) ---- */
const char *net_adapter_name(void);     /* "Intel E1000", "NE2000", ... */
const char *net_probe_log(void);      /* what the probe tried, e.g. "e1000:ok" */
void        net_get_stats(int *tx, int *rx, int *arp_rx, int *ip_rx);

/* ---- configuration (shared with the whole kernel) ---- */
extern uint8_t net_mac[6];
extern uint8_t net_our_ip[4];
extern uint8_t net_gw_ip[4];
extern uint8_t net_dns_ip[4];
extern int     net_ready;

void net_set_config(const uint8_t *ip, const uint8_t *gw, const uint8_t *dns);

/* ---- low-level protocol entry points (4-byte IP arrays) ---- */
int  net_dns_resolve(const uint8_t *name, uint8_t *ip_out);   /* 0 = ok */
int  net_ping_ip(const uint8_t *dst_ip, int *ok, int *rtt_ticks);
int  net_udp_xmit(const uint8_t *src_ip, const uint8_t *dst_ip,
                  uint16_t src_port, uint16_t dst_port,
                  const uint8_t *data, int len);
int  net_curl(const uint8_t *dip, uint16_t port, const uint8_t *path,
              uint8_t *out, int out_max, int *out_len);
int  net_dhcp_lease(int *ok);                            /* DISCOVER/REQUEST */
void net_get_dns(uint8_t *dns);
int  net_dns_set(uint8_t *dns);
int  net_auto_dhcp(void);

/* ---- string-level API used by the shell and the CE ABI ---- */
int  net_parse_ip(const char *s, uint8_t *ip);          /* 0 = parsed */
int  net_dns_lookup(const char *host, uint8_t *ip);     /* dotted quad or DNS */
int  net_ping(const char *host);                        /* 0 = reply received */
int  net_udp_send(const char *ip, uint16_t port, const uint8_t *data, uint32_t len);
int  net_udp_recv(char *ip_out, int *port_out, uint8_t *buf, int max);
int  net_http_get(const char *url, char *buf, int max); /* [http://]host[:port][/path] */
int  net_fetch(const char *url, char *buf, int max);      /* T4: decoded body + redirects */
int  net_selftest(char *out, int max);                  /* `nettest` report */

/* ---- sockets: up to TCP_MAX_CONN (4) concurrent connections.
 *      sock_open() returns a slot id; the classic "one connection" usage
 *      (open -> connect -> send/recv -> close) still works unchanged. ---- */
/* Number of slots whose state is not idle, and a one-line table dump. */
int  net_tcp_conn_active(void);
int  net_tcp_conn_dump(char *out, int max);
/* Phase 15: verify the retransmission timer without a peer. */
int  net_tcp_selftest(char *out, int cap);
int  sock_open(void);
int  sock_connect(int fd, const char *host, int port);
int  sock_send(int fd, const void *buf, int len);
int  sock_recv(int fd, void *buf, int max);
int  sock_close(int fd);
int  sock_state(int fd);
int  sock_peer_closed(int fd);
void net_tick(void);

#endif

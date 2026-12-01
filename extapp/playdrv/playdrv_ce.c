/* playdrv_ce.c - fully self-contained CatOS audio player.
 *
 * This .ce owns its own Intel HD Audio driver: it enumerates PCI through the
 * API 2.23 primitives (pci_conf_read/write, mmio_map, virt_to_phys), programs
 * the controller and codec, decodes WAV/MP3 in user space and drives the DMA
 * engine directly.  No kernel sound driver, no `play` command, no sys_shell:
 * copy this single play.ce to any CatOS build with API 2.23 and it plays.
 *
 * Usage:  run /bin/play.ce /MUSIC/song.mp3
 */
#include "ce_abi.h"
#include "mp3/minimp3.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;
void __chkstk_ms(void) { }

/* ------------------------------------------------------------------------ */
/* libc helpers backed by the CE API                                        */
/* ------------------------------------------------------------------------ */
void *ce_memset(void *d, int c, int n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *ce_memcpy(void *d, const void *s, int n) {
    unsigned char *p = (unsigned char *)d;
    const unsigned char *q = (const unsigned char *)s;
    while (n--) *p++ = *q++;
    return d;
}
void *ce_memmove(void *d, const void *s, int n) {
    unsigned char *p = (unsigned char *)d;
    const unsigned char *q = (const unsigned char *)s;
    if (p < q) { while (n--) *p++ = *q++; }
    else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}
/* CE alloc() is a bump allocator with no free().  Track allocation sizes so
 * realloc() can really copy the old contents -- minimp3's VLC huffman tables
 * are built with realloc(), and dropping their contents decodes all silence. */
#define CE_ALLOC_TRACK 256
static void *ce_alloc_ptrs[CE_ALLOC_TRACK];
static int   ce_alloc_sizes[CE_ALLOC_TRACK];
static int   ce_alloc_count;

static void ce_track_size(void *p, int size) {
    if (ce_alloc_count < CE_ALLOC_TRACK) {
        ce_alloc_ptrs[ce_alloc_count] = p;
        ce_alloc_sizes[ce_alloc_count] = size;
        ce_alloc_count++;
    }
}
static int ce_known_size(void *p) {
    int i;
    for (i = 0; i < ce_alloc_count; i++)
        if (ce_alloc_ptrs[i] == p) return ce_alloc_sizes[i];
    return 0;
}

void *ce_malloc(int size) {
    void *p;
    if (size < 1) size = 1;
    p = CE_API()->alloc((uint32_t)size);
    if (p) ce_track_size(p, size);
    return p;
}
void *ce_calloc(int size, int nmemb) {
    int n = size * nmemb;
    void *p = ce_malloc(n);
    if (p) ce_memset(p, 0, n);
    return p;
}
void *ce_realloc(void *p, int size) {
    int old;
    void *n = ce_malloc(size);
    if (!n) return 0;
    if (p) {
        old = ce_known_size(p);
        if (old > 0) {
            if (old > size) old = size;
            ce_memcpy(n, p, old);
        }
    }
    return n;
}
void ce_free(void *p) { (void)p; /* no-op: bump allocator frees on exit */ }

/* Hex printers used by the PCI probe, so a device reads as 15ad:1975 instead
 * of a decimal blob. */
void hx16(unsigned int v) {           /* exactly 4 hex digits */
    static const char hexd[] = "0123456789abcdef";
    char s[5];
    int i;
    for (i = 3; i >= 0; i--) { s[i] = hexd[v & 0xFu]; v >>= 4; }
    s[4] = 0;
    CE_API()->write(s);
}
void hx8(unsigned int v) {            /* exactly 2 hex digits */
    static const char hexd[] = "0123456789abcdef";
    char s[3];
    s[0] = hexd[(v >> 4) & 0xFu];
    s[1] = hexd[v & 0xFu];
    s[2] = 0;
    CE_API()->write(s);
}
/* vendor:device for a PCI header dword (low half = vendor). */
void hxid(unsigned int id) {
    hx16(id & 0xFFFFu); CE_API()->write(":"); hx16(id >> 16);
}

/* ------------------------------------------------------------------------ */
/* MMIO helpers                                                             */
/* ------------------------------------------------------------------------ */
static volatile unsigned char *mm;   /* mapped HDA BAR0 */

static void w8(unsigned o, unsigned char v)  { mm[o] = v; }
static void w16(unsigned o, unsigned short v){ *(volatile unsigned short *)(mm + o) = v; }
static void w32(unsigned o, unsigned int v)  { *(volatile unsigned int *)(mm + o) = v; }
static unsigned char  r8(unsigned o)  { return mm[o]; }
static unsigned short r16(unsigned o) { return *(volatile unsigned short *)(mm + o); }
static unsigned int   r32(unsigned o) { return *(volatile unsigned int *)(mm + o); }

/* ------------------------------------------------------------------------ */
/* HDA state                                                                */
/* ------------------------------------------------------------------------ */
static unsigned int hda_sd_out = 0x100u;
static int codec, dac = -1, pin = -1, amp_max, tag;
static unsigned int corb_phys, rirb_phys, bdl_phys;
static volatile unsigned int *corb, *rirb;
static volatile unsigned int *bdl;
/* Ring depth.  A 2-segment ring leaves the decoder only 0.54 s of budget per
 * refill, which is fine on an idle machine and audibly stutters the moment the
 * guest CPU is busy (MP3 decode of 24000 frames is not free, and the VMM also
 * steals cycles).  Six segments give 2.7 s of headroom: even if a refill takes
 * half a second the stream never runs dry. */
#define NSEG_MAX 6                /* HDA ring depth; ES1371 uses fewer */
#define MAXF 24000                /* frames per HDA segment = 0.54 s stereo */
#define BDL_MAX_ENTRIES 176       /* 6 x 24 pages + slack */

/* Ring geometry is per backend: HDA gets 6 x 96 KB from the CE heap, while
 * the ES1371 takes a single 64 KB physically-contiguous window and slices it
 * into 4 x 16 KB.  Everything below reads these instead of the constants. */
static int nseg;                  /* segments actually in use */
static int seg_frames;            /* PCM frames per segment */
static unsigned int seg_bytes;    /* bytes per segment */
static unsigned char *pcm_buf[NSEG_MAX];
static int cur_rate, cur_chan;
static int is_mp3;                  /* decoder selection, set once in ce_main */
static unsigned int stream_len;     /* whole ring in bytes */

/* Which sound chip we ended up driving.  VMware's "Add Sound Card" default
 * is an ES1371 (PCI class 0401), not HDA, so a player that only knows HDA
 * reports "no sound card" on a stock VM. */
#define SND_NONE    0
#define SND_HDA     1
#define SND_ES1371  2
static int snd_kind = SND_NONE;
static unsigned short es_port;      /* ES1371 I/O base (BAR0) */

/* ES1371 register offsets (I/O space, 0x40 bytes).  Kept up here because
 * hw_pos() needs the frame counter before the rest of the driver. */
#define ES_CONTROL    0x00u
#define ES_STATUS     0x04u
#define ES_PAGE       0x0cu
#define ES_SRC        0x10u
#define ES_CODEC      0x14u
#define ES_LEGACY     0x18u
#define ES_SERIAL     0x20u
#define ES_D1_FRAMES  0x24u
#define ES_D1_ADDR    0x30u
#define ES_D1_DEF     0x34u

static void delay_ms(int ms) {
    int i;
    for (i = 0; i < ms; i++) CE_API()->sleep_ticks(1);
}

static unsigned int command(int nid, unsigned int low) {
    unsigned int cmd = ((unsigned int)codec << 28) |
                       ((unsigned int)(nid & 0xFF) << 20) | (low & 0xFFFFFu);
    int attempt;
    for (attempt = 0; attempt < 2; attempt++) {
        unsigned int n = 0;
        w16(0x4A, 0x8000); w16(0x4A, 0x0000);
        w16(0x58, 0x8000);
        corb[1] = cmd;
        w16(0x48, 1);
        while (r16(0x58) != 1u && ++n < 500000u) { }
        if (n < 500000u) {
            unsigned int resp = rirb[2];
            w8(0x5D, 0x05);
            return resp;
        }
        w8(0x5D, 0x05);
    }
    return 0;
}
static unsigned int verb(int nid, int v, int data) {
    return command(nid, ((unsigned int)(v & 0xFFF) << 8) | (unsigned int)(data & 0xFF));
}
static unsigned int verb16(int nid, int v, unsigned short payload) {
    return command(nid, ((unsigned int)(v & 0xF) << 16) | payload);
}
static int widget_type(int nid) { return (int)((verb(nid, 0xF00, 0x09) >> 20) & 0xF); }

static int node_range(unsigned int r, int *start, int *count) {
    *start = (int)((r >> 16) & 0xFFFF);
    *count = (int)(r & 0xFFFF);
    if (*count > 256) *count = 256;
    return *count;
}

static int route(int nid, int depth) {
    int type, n, i;
    if (depth > 5) return -1;
    type = widget_type(nid);
    if (type == 0) return nid;
    if (type != 2 && type != 3 && type != 4) return -1;
    n = (int)(verb(nid, 0xF00, 0x0E) & 0xFFu);
    if (n <= 0 || n > 32) return -1;
    for (i = 0; i < n; i++) {
        int child = (int)(verb(nid, 0xF02, i) & 0xFFu);
        int d;
        if (!child) continue;
        d = route(child, depth + 1);
        if (d >= 0) {
            if (type == 3 || type == 4) verb(nid, 0x701, i);
            return d;
        }
    }
    return -1;
}

static int setup_codec(void) {
    unsigned int r = verb(0, 0xF00, 0x04);
    int start, count, afg = -1, i, any_pin = -1;
    node_range(r, &start, &count);
    for (i = 0; i < count && i < 256; i++) {
        int nid = start + i;
        if ((verb(nid, 0xF00, 0x05) & 0xFF) == 1) { afg = nid; break; }
    }
    if (afg < 0) return -1;
    r = verb(afg, 0xF00, 0x04);
    node_range(r, &start, &count);
    for (i = 0; i < count && i < 256; i++) {
        int nid = start + i, type = widget_type(nid);
        if (type == 0 && dac < 0) dac = nid;
        if (type == 4) {
            unsigned int cap = verb(nid, 0xF00, 0x0C);
            unsigned int cfg = verb(nid, 0xF00, 0x1C);
            int dev = (int)((cfg >> 20) & 0xF);
            if (dev > 3) continue;
            if (any_pin < 0) any_pin = nid;
            if (cap & (1u << 4)) {
                if (pin < 0 || dev == 1) pin = nid;
            }
        }
    }
    if (pin < 0) pin = any_pin;
    if (pin >= 0) { int d = route(pin, 0); if (d >= 0) dac = d; }
    return (dac >= 0 && pin >= 0) ? 0 : -1;
}

static int format_word(int rate, int channels) {
    struct { int rate, base44, mult, div; } tab[] = {
        { 44100, 1, 0, 0 }, { 48000, 0, 0, 0 }, { 32000, 0, 1, 2 },
        { 22050, 1, 0, 1 }, { 16000, 0, 0, 2 }, { 11025, 1, 0, 3 },
        { 8000,  0, 0, 5 },
    };
    int i;
    for (i = 0; i < 7; i++) if (tab[i].rate == rate)
        return (channels - 1) | (1 << 4) | (tab[i].div << 8) |
               (tab[i].mult << 11) | (tab[i].base44 << 14);
    return (channels - 1) | (1 << 4) | (1 << 14);
}
static unsigned short amp_payload(int vol) {
    if (vol <= 0) return 0xB080u;
    if (amp_max) return (unsigned short)(0xB000u | (vol * amp_max / 100));
    return (unsigned short)(0xB000u | ((100 - vol) * 0x7F / 100));
}

/* page-aligned buffer via CE alloc, with a 128-byte-aligned sub-region */
static void *aligned_buf(int size, unsigned int *phys_out) {
    catos_api_t *api = CE_API();
    unsigned char *raw = (unsigned char *)api->alloc((uint32_t)(size + 256));
    unsigned char *p;
    if (!raw) return 0;
    p = raw;
    while ((unsigned int)p & 127u) p++;
    if (phys_out) *phys_out = api->virt_to_phys(p);
    return p;
}

/* 4096-byte-aligned buffer.  CE alloc() maps each page separately, so a
 * large PCM buffer is physically discontiguous; we split it into one BDL
 * descriptor per 4 KB page using virt_to_phys() on each page.  Page-aligning
 * the start makes every descriptor address 128-byte aligned as HDA requires. */
static void *page_buf(int size) {
    catos_api_t *api = CE_API();
    unsigned char *raw = (unsigned char *)api->alloc((uint32_t)(size + 4096));
    unsigned char *p;
    if (!raw) return 0;
    p = raw;
    while ((unsigned int)p & 0xFFFu) p++;
    return p;
}

static int hda_init(unsigned int raw_bar) {
    catos_api_t *api = CE_API();
    unsigned int base = raw_bar & 0xFFFFF000u, n;
    unsigned short gcap;
    unsigned int vid;
    unsigned char *p;

    mm = (volatile unsigned char *)(uintptr_t)api->mmio_map(base, 0x2000);
    if (!mm) { api->write("play: HDA mmio_map failed\n"); return -1; }

    w32(0x08, 0); delay_ms(2); w32(0x08, 1);
    n = 0; while (!(r32(0x08) & 1u) && ++n < 500000u) { }
    if (n >= 500000u) { api->write("play: HDA reset timeout\n"); return -1; }
    delay_ms(20);

    gcap = r16(0x00);
    {
        int iss = (int)((gcap >> 8) & 0x0Fu);
        int oss = (int)((gcap >> 12) & 0x0Fu);
        if (oss > 0 && iss >= 0 && iss < 16) hda_sd_out = 0x80u + (unsigned int)iss * 0x20u;
    }

    p = (unsigned char *)aligned_buf(512, &corb_phys);
    if (!p) return -1; corb = (volatile unsigned int *)p;
    p = (unsigned char *)aligned_buf(512, &rirb_phys);
    if (!p) return -1; rirb = (volatile unsigned int *)p;

    w32(0x40, corb_phys); w32(0x44, 0);
    w32(0x50, rirb_phys); w32(0x54, 0);
    w8(0x4E, 1); w8(0x5E, 1);
    w16(0x4A, 0x8000); w16(0x4A, 0x0000);
    w16(0x58, 0x8000);
    w16(0x5A, 1);
    w8(0x4C, 2); w8(0x5C, 3);
    delay_ms(2);

    vid = verb(0, 0xF00, 0x00);
    amp_max = ((vid >> 16) == 0x1af4u) ? 0x4A : 0;
    tag = ((vid >> 16) == 0x1af4u) ? 0 : 1;

    if (setup_codec() != 0) { api->write("play: HDA codec scan failed\n"); return -1; }

    /* BDL table: BDL_MAX_ENTRIES descriptors x 16 bytes, 128-byte aligned.
     * The table itself must live in physically contiguous memory because the
     * controller reads it as one block; it is small (< 1 KB) so a single
     * alloc() page is enough. */
    p = (unsigned char *)aligned_buf(BDL_MAX_ENTRIES * 16 + 128, &bdl_phys);
    if (!p) return -1; bdl = (volatile unsigned int *)p;

    verb16(dac, 0x02, (unsigned short)format_word(44100, 2));
    verb16(dac, 0x03, amp_payload(100));
    verb16(pin, 0x03, amp_payload(100));
    verb(dac, 0x706, (unsigned int)(tag << 4));
    verb(pin, 0x707, 0x03);
    {
        int n = (int)(verb(pin, 0xF00, 0x0E) & 0xFFu);
        int i, sel = -1;
        for (i = 0; i < n && i < 32; i++)
            if ((int)(verb(pin, 0xF02, i) & 0xFFu) == dac) { sel = i; break; }
        if (sel >= 0) verb(pin, 0x701, sel);
        else if (n > 0) verb(pin, 0x701, 0);
    }
    verb(dac, 0x705, 0x00); verb(pin, 0x705, 0x00);
    if (verb(pin, 0xF00, 0x0C) & 2u) verb(pin, 0x70C, 0x02);
    return 0;
}

static unsigned int es_in(unsigned int reg);
static void es_out(unsigned int reg, unsigned int val);

static void stream_stop(void) {
    if (snd_kind == SND_ES1371) {
        es_out(ES_CONTROL, es_in(ES_CONTROL) & ~(1u << 6));   /* DAC1 off */
        return;
    }
    w8(hda_sd_out, 0);
}

static unsigned int cyc_half;       /* bytes in one ring segment */
static int cyc_n;                   /* descriptors in the ring */

static unsigned int lpib(void) {
    return r32(hda_sd_out + 0x04) & 0x7FFFFFFFu;
}

/* LPIB only walks 0..CBL and wraps, so it cannot be compared against an
 * absolute target.  Accumulate deltas instead (honouring the wrap) to get a
 * monotonic byte counter, then "segment i of round k has finished playing"
 * is simply pos_acc >= (k*NSEG + i + 1) * cyc_half.
 *
 * Polling sleeps one tick between samples.  The earlier version spun on the
 * MMIO register with an empty loop, which pinned a guest CPU at 100%: under
 * VMware that starves the VMM's audio thread and is itself a cause of
 * stutter, so the busy-wait had to go. */
static unsigned int pos_acc;        /* monotonic bytes played */
static unsigned int pos_last;       /* previous raw LPIB */
static volatile int pos_stalled;    /* set when LPIB stopped moving */
static unsigned int underruns;      /* refills that missed their deadline */

/* Byte offset of the play head, 0..stream_len, wrapping.  Both backends
 * expose the same thing: HDA counts bytes in SD_LPIB, the ES1371 counts
 * frames in the top half of ES_D1_FRAMES, so convert. */
static unsigned int hw_pos(void) {
    if (snd_kind == SND_ES1371) {
        /* Top half of ES_D1_FRAMES is the live AC'97 frame counter; a frame
         * carries one sample per channel, so convert to bytes with the
         * channel stride (4 for stereo, 2 for mono). */
        unsigned int fr = (unsigned int)(CE_API()->drv_in(es_port + ES_D1_FRAMES, 32) >> 16);
        return fr * (unsigned int)(cur_chan > 0 ? cur_chan : 2) * 2u;
    }
    return lpib();
}

static void poll_pos(void) {
    unsigned int cur = hw_pos();
    if (cur >= pos_last) pos_acc += cur - pos_last;
    else pos_acc += stream_len - pos_last + cur;   /* wrapped */
    pos_last = cur;
}

/* Wait until pos_acc reaches `target`.  Guarded by a tick timeout so a dead
 * stream (RUN cleared by DESE, codec gone) cannot hang the player forever. */
static void wait_pos(unsigned int target) {
    unsigned int guard = 0;
    poll_pos();
    while (pos_acc - target >= 0x80000000u) {      /* unsigned: not reached yet */
        CE_API()->sleep_ticks(1);
        poll_pos();
        if (++guard > 400u) { pos_stalled = 1; return; }   /* ~4 s of silence */
    }
}

/* Queue all NSEG PCM segments as ONE cyclic BDL and start the engine exactly
 * once.  The original code stopped, reset and restarted the stream for every
 * block, which on VMware left a hole of a few tens of milliseconds between
 * blocks -- 3 to 4 audible stutters per second.  A continuously running ring
 * removes that, and the depth of NSEG segments removes the second kind of
 * stutter: the decoder running slower than real time.
 *
 * No IOC bit anywhere: the controller validates sum(descriptor lengths) against
 * SD_CBL, and a stray IOC in the length dword makes the last descriptor claim
 * ~2 GB.  VMware answers with DESE (SD_STS bit 4), clears RUN and never moves
 * LPIB; QEMU does not validate and plays anyway.  We poll LPIB instead. */
static int cyclic_start(void) {
    unsigned int base = hda_sd_out;
    unsigned int half = seg_bytes;
    int i, n = 0;
    catos_api_t *api = CE_API();

    stream_stop();
    w8(base + 0x00, 1); delay_ms(1);   /* assert stream reset (bit0) */
    w8(base + 0x00, 0); delay_ms(1);   /* release reset */

    for (i = 0; i < nseg; i++) {
        unsigned int done = 0;
        while (done < half && n < BDL_MAX_ENTRIES) {
            unsigned int va = (unsigned int)pcm_buf[i] + done;
            unsigned int phys = api->virt_to_phys((void *)va);
            unsigned int chunk = half - done;
            unsigned int page_left = 0x1000u - (va & 0xFFFu);
            if (chunk > page_left) chunk = page_left;   /* one page per entry */
            bdl[n * 4 + 0] = phys;
            bdl[n * 4 + 1] = 0;                        /* address high dword */
            bdl[n * 4 + 2] = chunk;                    /* length, IOC = 0 */
            bdl[n * 4 + 3] = 0;
            done += chunk;
            n++;
        }
    }
    if (n < 2) return -1;

    w32(base + 0x18, bdl_phys); w32(base + 0x1C, 0);
    w32(base + 0x08, half * (unsigned int)nseg);  /* CBL = the whole ring */
    w16(base + 0x0C, (unsigned short)(n - 1));    /* LVI = last valid index */
    w16(base + 0x12, (unsigned short)format_word(cur_rate, cur_chan));
    w8(base + 0x02, (unsigned char)((tag << 4) | 0x08));
    w8(base + 0x00, 2);                           /* RUN */
    cyc_half = half;
    cyc_n = n;
    stream_len = half * (unsigned int)nseg;
    /* Seed the monotonic counter with whatever has already been played (the
     * stream starts advancing the instant RUN goes high). */
    pos_last = lpib();
    pos_acc = pos_last;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* ES1371 / ES1373 backend                                                  */
/* ------------------------------------------------------------------------ */
/* VMware's "Add Sound Card" default is this chip, not HDA: PCI 1274:1371,
 * class 0401.  A player that only knows HDA reports "no sound card" on a
 * stock VM, which is exactly the report that started this work.
 *
 * Ported from the kernel driver (snd_vmware.c), where each sequence below
 * was validated against a real codec.  The ordering is load-bearing:
 *   - the AC'97 warm reset starts the AC-link bit clock; without it every
 *     codec access times out and the mixer stays at its muted reset value;
 *   - the SRC RAM must be cleared and both DACs programmed before the SRC
 *     is enabled, or the chip locks up until power cycle;
 *   - a codec write only latches while the SRC state machine sits in its
 *     safe window, hence es_codec_gate().
 *
 * Two structural differences from HDA:
 *   - every register is an I/O port, reached through drv_in/drv_out after
 *     drv_register() grants the 0x40-byte window;
 *   - DAC1 takes ONE physical base address, so the ring must be physically
 *     contiguous -> dma_alloc(), not alloc(). */

#define ES_SRC_BUSY  (1u << 23)      /* SRC RAM interface busy */
#define ES_SRC_WE    (1u << 24)      /* SRC RAM write enable */
#define ES_SRC_KEEP  0x00780000u     /* bits that must survive a rewrite */

static unsigned int es_dma_va;       /* user VA of the contiguous ring */
static unsigned int es_dma_phys;     /* its physical address, for DAC1 */
static unsigned int es_pci_cmd;      /* PCI command register after enabling */
static int es_src_dead;

static unsigned int es_in(unsigned int reg) {
    return (unsigned int)CE_API()->drv_in((int)(es_port + reg), 32);
}
static void es_out(unsigned int reg, unsigned int val) {
    CE_API()->drv_out((int)(es_port + reg), (int)val, 32);
}

/* Wait until the SRC RAM interface is idle.  `snap` receives the register
 * contents with the disable bits still in place. */
static int src_idle(unsigned int *snap) {
    unsigned int n, v;
    if (es_src_dead) return -1;
    for (n = 0; n < 50000u; n++) {
        v = es_in(ES_SRC);
        if (!(v & ES_SRC_BUSY)) { if (snap) *snap = v; return 0; }
    }
    es_src_dead = 1;
    return -1;
}

static void src_write(unsigned int reg, unsigned int val) {
    unsigned int x;
    if (src_idle(&x) != 0) return;
    x &= ES_SRC_KEEP;
    x |= ES_SRC_WE | ((reg & 0x7Fu) << 25) | val;
    es_out(ES_SRC, x);
    src_idle(0);
}

static unsigned int src_read(unsigned int reg) {
    unsigned int x;
    if (src_idle(&x) != 0) return 0;
    x &= ES_SRC_KEEP;
    x |= (reg & 0x7Fu) << 25;
    es_out(ES_SRC, x);
    if (src_idle(&x) != 0) return 0;
    return x & 0xFFFFu;
}

/* The codec hangs off the SRC serial port: the chip only latches a codec
 * access while the SRC state machine is in its "safe" window.  Linux
 * programs SMPRATE to enter it before every access; poking 0x14 directly
 * made every mixer write land nowhere and left the codec muted. */
static void es_codec_gate(unsigned int *saved) {
    unsigned int x, n;
    if (src_idle(&x) != 0) x = 0;
    *saved = x;
    es_out(ES_SRC, (x & ES_SRC_KEEP) | 0x00010000u);
    /* state 0 first, to avoid catching a transition, then state 1 */
    for (n = 0; n < 20000u; n++)
        if ((es_in(ES_SRC) & 0x00870000u) == 0u) break;
    for (n = 0; n < 20000u; n++)
        if ((es_in(ES_SRC) & 0x00870000u) == 0x00010000u) break;
}

static int es_codec_write(unsigned int reg, unsigned int val) {
    unsigned int saved, n;
    for (n = 0; n < 20000u; n++) {
        if (!(es_in(ES_CODEC) & (1u << 30))) {
            es_codec_gate(&saved);
            es_out(ES_CODEC, ((reg & 0x7Fu) << 16) | val);
            src_idle(0);
            es_out(ES_SRC, saved);
            return 0;
        }
    }
    /* Fallback for emulations that accept a bare write. */
    es_out(ES_CODEC, ((reg & 0x7Fu) << 16) | val);
    return 0;
}

static int es_codec_read(unsigned int reg, unsigned int *out) {
    unsigned int saved, n, r;
    for (n = 0; n < 20000u; n++) {
        if (!(es_in(ES_CODEC) & (1u << 30))) {
            es_codec_gate(&saved);
            es_out(ES_CODEC, ((reg & 0x7Fu) << 16) | (1u << 23));
            src_idle(0);
            es_out(ES_SRC, saved);
            for (r = 0; r < 20000u; r++)
                if (!(es_in(ES_CODEC) & (1u << 30))) break;
            for (r = 0; r < 20000u; r++) {
                unsigned int v = es_in(ES_CODEC);
                if (v & (1u << 31)) { *out = v & 0xFFFFu; return 0; }
            }
            return -1;
        }
    }
    es_out(ES_CODEC, ((reg & 0x7Fu) << 16) | (1u << 23));
    for (r = 0; r < 20000u; r++) {
        unsigned int v = es_in(ES_CODEC);
        if (v & (1u << 31)) { *out = v & 0xFFFFu; return 0; }
    }
    return -1;
}

static void es_set_rate(int rate) {
    unsigned int freq, x;
    if (rate < 4000)  rate = 4000;
    if (rate > 48000) rate = 48000;
    freq = (((unsigned int)rate << 15) + 1500u) / 3000u;   /* rounded */
    if (src_idle(&x) != 0) x = 0;
    es_out(ES_SRC, (x & ES_SRC_KEEP) | (1u << 21));        /* freeze DAC1 */
    src_write(0x71, (src_read(0x71) & 0x00FFu) | ((freq >> 5) & 0xFC00u));
    src_write(0x73, freq & 0x7FFFu);
    if (src_idle(&x) != 0) x = 0;
    /* Releasing the freeze is the whole point: ES_SRC_KEEP contains the very
     * bit just set, so masking with it left the DAC1 accumulator update
     * disabled for good -- the engine then moves nothing at all even though
     * the enable bit reads back set. */
    es_out(ES_SRC, x & (ES_SRC_KEEP & ~(1u << 21)));
}

/* Find an ES1371-class chip and claim its port window.  Returns the I/O base
 * (BAR0 with the space bit masked off), or 0. */
static unsigned int es_probe(void) {
    catos_api_t *api = CE_API();
    int bus, dev, fn;
    for (bus = 0; bus < 8; bus++)
        for (dev = 0; dev < 32; dev++)
            for (fn = 0; fn < 8; fn++) {
                unsigned int id = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x00);
                unsigned int did, bar, cmd;
                if (id == 0u || (id & 0xFFFFu) == 0xFFFFu) continue;
                if ((id & 0xFFFFu) != 0x1274u) continue;      /* Ensoniq/Creative */
                did = id >> 16;
                if (did != 0x1371u && did != 0x1373u &&
                    did != 0x5880u && did != 0x5000u) continue;
                bar = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x10);
                if (!(bar & 1u)) continue;                    /* needs I/O space */
                /* I/O decode + bus master, or the chip cannot fetch PCM. */
                cmd = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x04);
                api->pci_conf_write(bus, dev, fn, 0x04, (int)(cmd | 0x05u));
                return bar & 0xFFFEu;
            }
    return 0;
}

static int es_init(unsigned int io_base) {
    unsigned int id1 = 0, id2 = 0, i;
    int ok = 0;
    catos_api_t *api = CE_API();

    es_port = (unsigned short)io_base;
    /* Claim the 0x40-byte register window before touching it: drv_in/drv_out
     * refuse every access outside the granted range. */
    if (api->drv_register("play-ce", 4 /* DRV_KIND_CHAR */,
                          (int)es_port, 64) != 0) {
        api->write("play: cannot claim ES1371 port range\n");
        return -1;
    }

    /* Controller soft reset (OSDev AudioPCI sequence): writing STATUS bit 5
     * resets the chip and the bit clears itself when it is done. */
    es_out(ES_STATUS, 0x20u);
    for (i = 0; i < 200000u; i++)
        if (!(es_in(ES_STATUS) & 0x20u)) break;
    delay_ms(5);

    es_out(ES_CONTROL, 0);
    es_out(ES_SERIAL, 0);
    es_out(ES_LEGACY, 0);

    /* Warm AC'97 reset: this is what starts the AC-link bit clock. */
    es_out(ES_CONTROL, 1u << 14);
    (void)es_in(ES_CONTROL);
    delay_ms(20);
    es_out(ES_CONTROL, 0);
    es_out(ES_STATUS, 0);
    delay_ms(5);

    /* Sample-rate converter: clear its RAM, program both DACs, then enable.
     * Turning it on half-initialised locks the chip up. */
    es_out(ES_SRC, 1u << 22);
    for (i = 0; i < 0x80u; i++) src_write(i, 0);
    src_write(0x70, 16 << 4);      /* DAC1 truncation */
    src_write(0x71, 16 << 10);     /* DAC1 integer regs */
    src_write(0x74, 16 << 4);      /* DAC2 truncation */
    src_write(0x75, 16 << 10);     /* DAC2 integer regs */
    src_write(0x7C, 1 << 12);      /* DAC1 L volume = 1.0 */
    src_write(0x7D, 1 << 12);
    src_write(0x7E, 1 << 12);      /* DAC2 L volume = 1.0 */
    src_write(0x7F, 1 << 12);
    es_out(ES_SRC, 0);
    es_set_rate(44100);

    /* Reset the codec, then wait for it to answer.  A real AC'97 part needs
     * several hundred milliseconds after reset. */
    es_codec_write(0x00, 0x0000);
    delay_ms(300);
    for (i = 0; i < 20u; i++) {
        if (es_codec_read(0x7C, &id1) == 0 && id1 != 0x0000u && id1 != 0xFFFFu) {
            ok = 1; break;
        }
        delay_ms(30);
    }
    if (ok) {
        es_codec_read(0x7E, &id2);
        /* Master and PCM-out: 0x0000 = 0 dB, unmuted.  AC'97 volume is
         * attenuation, so the reset value 0x8000 means full mute. */
        es_codec_write(0x02, 0x0000);
        es_codec_write(0x18, 0x0000);
        es_codec_write(0x0A, 0x0000);      /* PC beep off */
        api->write("play: ES1371 codec ");
        hxid((id2 << 16) | id1);
        api->write("\n");
    } else {
        /* Keep going: some emulations never answer but still play. */
        api->write("play: ES1371 codec not answering\n");
    }
    return 0;
}

/* Programme DAC1 with the whole contiguous ring and let it loop.  Loop mode
 * is bit 13 clear, so the engine wraps forever and only the frame counter
 * moves -- no stop/start between buffers. */
static int es_start(void) {
    /* ES_D1_DEF counts DWORDs; ES_D1_FRAMES counts AC'97 FRAMES (one frame
     * carries one sample per channel).  Passing the SAMPLE count to
     * ES_D1_FRAMES claimed twice the buffer for stereo, so the engine walked
     * off the end of the ring and the counter never came back -- which is
     * what "stream stalled" looked like. */
    unsigned int frames_total = (unsigned int)seg_frames * (unsigned int)nseg;
    unsigned int samples = frames_total * (unsigned int)cur_chan;
    unsigned int serial = ((cur_chan > 1) ? 0x0103u : 0x0102u) | (1u << 15);
    catos_api_t *api = CE_API();
    /* bit 15 = P1 interrupt enable (unused, we poll), bit 8 = P1 enable */
    serial |= (1u << 8);

    /* Match the converter to the file instead of leaving it at the 44100 the
     * init used, otherwise a 48 kHz file plays at the wrong pitch. */
    es_set_rate(cur_rate);

    es_out(ES_STATUS, 0);
    es_out(ES_CONTROL, es_in(ES_CONTROL) & ~(1u << 6));
    es_out(ES_PAGE, 0x0Cu);
    es_out(ES_D1_ADDR, es_dma_phys);
    es_out(ES_D1_DEF, (samples / 2u) - 1u);        /* size in DWORDs - 1 */
    es_out(ES_SERIAL, serial);
    es_out(ES_D1_FRAMES, frames_total - 1u);
    /* Force the sample counter to reload: without it the engine has nothing
     * to count down and never requests a single byte from memory. */
    es_out(ES_SERIAL, serial | (1u << 7));
    es_out(ES_SERIAL, serial);
    es_out(ES_CONTROL, es_in(ES_CONTROL) | (1u << 6));

    /* Fail fast when the engine does not fetch.  Every register above reads
     * back exactly as programmed even on a hypervisor that yields no sound,
     * so "wait for the counter to move" is the only honest test.  VMware's
     * ES1371 model is the pathological case: it drops the PCI bus-master bit
     * on write (command reads back 0), so DMA can never start no matter how
     * the ring is programmed.  Say that outright instead of letting the
     * caller sit through a stall timeout. */
    {
        unsigned int f0 = es_in(ES_D1_FRAMES) >> 16;
        int w;
        for (w = 0; w < 12; w++) delay_ms(1);        /* ~120 ms */
        if ((es_in(ES_D1_FRAMES) >> 16) == f0) {
            if (!(es_pci_cmd & 0x04u)) {
                api->write("play: ES1371 has no bus master (PCI cmd=");
                hx8(es_pci_cmd & 0xFFu);
                api->write("), so it cannot DMA.\n"
                           "      This VM's ES1371 model is unusable for audio.\n"
                           "      Fix: sound.virtualDev = \"hdaudio\" in the .vmx,\n"
                           "      then power off and on (restart is not enough).\n");
            } else {
                api->write("play: ES1371 DMA did not start (ring not accepted).\n");
            }
            return -1;
        }
    }

    cyc_half = seg_bytes;
    stream_len = seg_bytes * (unsigned int)nseg;
    pos_last = hw_pos();
    pos_acc = pos_last;
    return 0;
}

static void es_stop(void) {
    if (snd_kind != SND_ES1371) return;
    es_out(ES_CONTROL, es_in(ES_CONTROL) & ~(1u << 6));
    es_out(ES_SERIAL, es_in(ES_SERIAL) & ~(1u << 8));
}

/* ------------------------------------------------------------------------ */
/* Minimal WAV decoder                                                      */
/* ------------------------------------------------------------------------ */
static int wav_fd, wav_data_left, wav_rate, wav_chan, wav_align, wav_bits;

static int rd(void *buf, int n) { return CE_API()->stream_read(wav_fd, buf, n); }

static int wav_open(void) {
    char h[44], x[8];
    int n;
    ce_memset(h, 0, sizeof(h));
    n = rd(h, 44);
    if (n < 44 || h[0] != 'R' || h[1] != 'I' || h[8] != 'W' || h[9] != 'A') return -1;
    wav_rate = *(int *)(h + 24);
    wav_chan = *(unsigned short *)(h + 22);
    wav_bits = *(unsigned short *)(h + 34);
    wav_align = wav_chan * (wav_bits / 8);
    /* skip to data chunk */
    {
        int p = 12;
        while (p + 8 <= 44) {
            if (h[p] == 'd' && h[p+1] == 'a' && h[p+2] == 't' && h[p+3] == 'a') {
                wav_data_left = *(int *)(h + p + 4);
                break;
            }
            p += 8 + *(int *)(h + p + 4);
        }
    }
    if (wav_data_left <= 0 || wav_bits != 16 || (wav_chan != 1 && wav_chan != 2)) return -1;
    (void)x;
    return 0;
}
static int wav_next(short *out, int max) {
    int bytes = max * wav_align;
    int got;
    if (wav_data_left <= 0) return 0;
    if (bytes > wav_data_left) bytes = wav_data_left;
    got = rd(out, bytes);
    if (got <= 0) return 0;
    wav_data_left -= got;
    return got / wav_align;
}

/* ------------------------------------------------------------------------ */
/* MP3 stream decoder                                                       */
/* ------------------------------------------------------------------------ */
#define MP3BUFSZ 16384
static int mp3_fd;
static unsigned char *mp3_buf;
static int mp3_len, mp3_pos;
static void *mp3_dec;
static int mp3_rate, mp3_chan;

static int mp3_refill(void) {
    int left = mp3_len - mp3_pos;
    if (left > 0) ce_memmove(mp3_buf, mp3_buf + mp3_pos, left);
    mp3_len = left; mp3_pos = 0;
    {
        int n = CE_API()->stream_read(mp3_fd, mp3_buf + mp3_len, MP3BUFSZ - mp3_len);
        if (n > 0) mp3_len += n;
        return n;
    }
}
static int mp3_open(void) {
    mp3_buf = (unsigned char *)ce_malloc(MP3BUFSZ);
    if (!mp3_buf) return -1;
    if (mp3_refill() <= 0) return -1;
    mp3_dec = mp3_create();
    if (!mp3_dec) return -1;
    mp3_rate = 44100; mp3_chan = 2;
    return 0;
}
static int mp3_next(short *out, int max) {
    mp3_info_t info;
    int total = 0, guard;
    for (guard = 0; guard < 512 && total < max; guard++) {
        int used, frames, room;
        if (mp3_len - mp3_pos < 4096)
            if (mp3_refill() <= 0 && mp3_len - mp3_pos <= 0) break;
        info.sample_rate = 0; info.channels = 0; info.audio_bytes = 0;
        room = max - total;
        if (room < MP3_MAX_SAMPLES_PER_FRAME) break;
        used = mp3_decode(mp3_dec, mp3_buf + mp3_pos, mp3_len - mp3_pos,
                          out + total * mp3_chan, &info);
        if (used <= 0) break;
        mp3_pos += used;
        if (!info.audio_bytes) continue;
        if (info.sample_rate >= 8000 && info.sample_rate <= 48000 &&
            (info.channels == 1 || info.channels == 2)) {
            mp3_rate = info.sample_rate; mp3_chan = info.channels;
        }
        frames = info.audio_bytes / (mp3_chan * 2);
        if (frames > room) frames = room;
        total += frames;
    }
    return total;
}

/* ------------------------------------------------------------------------ */
/* main                                                                     */
/* ------------------------------------------------------------------------ */
/* Decode one MAXF-frame block straight into ring half `i`.  A short final
 * block is padded with silence: the half is a fixed-size slot, so leaving the
 * previous block's samples there would blast a few hundred ms of stale PCM at
 * the end of every file. */
static int decode_half(int i) {
    short *out = (short *)pcm_buf[i];
    int f = is_mp3 ? mp3_next(out, seg_frames) : wav_next(out, seg_frames);
    int ch, n;
    unsigned char *p;
    if (f <= 0) return f;
    ch = is_mp3 ? mp3_chan : wav_chan;
    if (ch < 1) ch = cur_chan ? cur_chan : 2;
    if (f < seg_frames) {
        p = (unsigned char *)out + f * ch * 2;
        n = (seg_frames - f) * ch * 2;
        while (n-- > 0) *p++ = 0;
    }
    return f;
}

/* Fill one ring segment with silence (used past EOF). */
static void zero_seg(int i) {
    unsigned int n = seg_bytes;
    unsigned char *p = pcm_buf[i];
    if (!p) return;
    while (n-- > 0) *p++ = 0;
}

/* ------------------------------------------------------------------------ */
/* audio file lookup                                                        */
/* ------------------------------------------------------------------------ */
/* "play: cannot open file" almost always means the requested name is not the
 * one on disk -- `megamix.mp3` vs `Megamix3.mp3`, or no argument at all.
 * Resolve before complaining: exact path, then a case-insensitive match of
 * the basename inside "/", then the sole audio file present. */
#define PICK_NAME_MAX 64
static char pick_path[300];
static char pick_name[PICK_NAME_MAX];
static const char *pick_want;
static int pick_count, pick_exact;
static const char *src_path;          /* what the decoders actually open */

static int ch_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int name_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (ch_lower((unsigned char)*a) != ch_lower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static int ends_with_ci(const char *s, const char *suf) {
    int ls = 0, lf = 0, i;
    while (s[ls]) ls++;
    while (suf[lf]) lf++;
    if (lf > ls) return 0;
    for (i = 0; i < lf; i++)
        if (ch_lower((unsigned char)s[ls - lf + i]) !=
            ch_lower((unsigned char)suf[i])) return 0;
    return 1;
}

static void copy_name(char *dst, const char *src) {
    int i = 0;
    while (src[i] && i < PICK_NAME_MAX - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int is_audio(const char *n) {
    return ends_with_ci(n, ".mp3") || ends_with_ci(n, ".wav");
}

static void pick_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    (void)size; (void)ud;
    if (is_dir || !name || !*name || !is_audio(name)) return;
    pick_count++;
    if (pick_count == 1) copy_name(pick_name, name);
    if (pick_want && name_eq_ci(name, pick_want)) {
        copy_name(pick_name, name);   /* exact (case-insensitive) wins */
        pick_exact = 1;
    }
}

static void list_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    catos_api_t *api = CE_API();
    (void)ud;
    if (is_dir || !name || !*name || !is_audio(name)) return;
    api->write("  /"); api->write(name);
    api->write("  "); api->print_int((int)size); api->write(" B\n");
}

/* Openable path, or 0 when nothing usable is on the volume.
 * *substituted = 1 when the returned name differs from the request. */
static const char *resolve_audio(const char *want, int *substituted) {
    catos_api_t *api = CE_API();
    const char *leaf = want ? want : "";
    const char *q;

    *substituted = 0;
    if (want && *want && api->file_exists(want)) return want;

    for (q = leaf; *q; q++) if (*q == '/') leaf = q + 1;
    pick_want = (want && *want && *leaf) ? leaf : 0;
    pick_count = 0; pick_exact = 0; pick_name[0] = 0;
    api->ls("/", pick_cb, 0);
    if (pick_count == 0) return 0;
    /* Several files and none matches by name: let the user choose instead of
     * silently playing the wrong track. */
    if (!pick_exact && pick_count > 1) return 0;
    pick_path[0] = '/';
    copy_name(pick_path + 1, pick_name);
    *substituted = 1;
    return pick_path;
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    int bus, dev, fn, found = 0;
    unsigned int bar = 0;
    short *buf[NSEG_MAX];
    int frames[NSEG_MAX], i;
    unsigned int seg, round, end_pos;
    int valid, eof;
    char hdr[12];

    if (argc < 2 || !argv[1][0]) {
        api->write("usage: play.ce <file.mp3|file.wav>\n");
        /* fall through: if the volume holds exactly one audio file, play it */
    }
    {
        int substituted = 0;
        const char *path = resolve_audio(argc >= 2 ? argv[1] : 0, &substituted);
        if (!path) {
            if (argc >= 2 && argv[1][0]) {
                api->write("play: cannot open '"); api->write(argv[1]);
                api->write("'\n");
            }
            api->write("play: audio files on /:\n");
            api->ls("/", list_cb, 0);
            return 1;
        }
        if (substituted) {
            api->write("play: using "); api->write(path); api->write("\n");
        }
        src_path = path;
    }
    /* Probe PCI explicitly.  Two failure modes look identical to a user
     * ("no sound"): the card is missing, or it is an ES1371/AC'97 whose
     * class is 0x0401 rather than HDA's 0x0403.  Printing the host bridge
     * first also proves the API 2.23 primitives exist at all -- on an older
     * kernel pci_conf_read would return garbage instead of 8086:xxxx. */
    api->write("pci host ");
    hxid((unsigned int)api->pci_conf_read(0, 0, 0, 0));
    api->write("\n");
    {
        int mm_count = 0, non_hda_mm = 0;
        for (bus = 0; bus < 8; bus++)
            for (dev = 0; dev < 32; dev++)
                for (fn = 0; fn < 8; fn++) {
                    unsigned int id = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x00);
                    unsigned int cc;
                    if (id == 0u || (id & 0xFFFFu) == 0xFFFFu) continue;
                    cc = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x08) >> 8;
                    if (((cc >> 16) & 0xFFu) != 0x04u) continue;   /* multimedia */
                    mm_count++;
                    api->write("mm ");
                    api->print_int(bus); api->write(":");
                    api->print_int(dev); api->write(".");
                    api->print_int(fn);
                    api->write(" id="); hxid(id);
                    api->write(" cc=");
                    hx8((cc >> 16) & 0xFFu); hx8((cc >> 8) & 0xFFu);
                    api->write("\n");
                    if (((cc >> 8) & 0xFFu) == 0x03u && !found) {
                        unsigned int b0 = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x10);
                        if (!(b0 & 1u)) {                      /* MMIO BAR */
                            unsigned int cmd = (unsigned int)api->pci_conf_read(bus, dev, fn, 0x04);
                            api->pci_conf_write(bus, dev, fn, 0x04, (int)(cmd | 0x07u));
                            bar = b0;
                            found = 1;
                        }
                    } else if (((cc >> 8) & 0xFFu) != 0x03u) {
                        non_hda_mm = 1;
                    }
                }
        if (!found && mm_count == 0) {
            api->write("play: no multimedia PCI device at all.\n"
                       "      VMware: the VM needs a sound card and a full power cycle.\n");
            return 1;
        }
        (void)non_hda_mm;
    }

    if (found) {
        snd_kind = SND_HDA;
        if (hda_init(bar) != 0) return 1;
    } else {
        /* No HDA: fall back to the ES1371, which is what VMware hands out by
         * default when you click "Add Sound Card". */
        unsigned int io = es_probe();
        if (!io) {
            api->write("play: no supported sound card "
                       "(need HDA class 0403 or ES1371 1274:1371)\n");
            return 1;
        }
        snd_kind = SND_ES1371;
        if (es_init(io) != 0) return 1;
        api->write("play: using ES1371 at io=0x");
        hx16(io);
        api->write("\n");
    }

    /* stream_open walks the FAT32 cluster chain, so unlike fd_open it has
     * no 128 KB editor-view cap and works on multi-megabyte MP3s. */
    wav_fd = api->stream_open(src_path);
    if (wav_fd < 0) { api->write("play: cannot open file\n"); return 1; }
    mp3_fd = wav_fd;
    {
        int n = api->stream_read(wav_fd, hdr, 12);
        if (n >= 12 && !(hdr[0]=='R' && hdr[1]=='I' && hdr[8]=='W' && hdr[9]=='A'))
            is_mp3 = 1;
        if (n >= 3 && hdr[0]=='I' && hdr[1]=='D' && hdr[2]=='3') is_mp3 = 1;
        /* Re-open so the WAV/MP3 decoder starts from byte 0.  With only 4
         * stream handles, close the probe handle first. */
        api->stream_close(wav_fd);
        wav_fd = api->stream_open(src_path);
        mp3_fd = wav_fd;
        if (wav_fd < 0) { api->write("play: reopen failed\n"); return 1; }
    }
    if (is_mp3) { if (mp3_open() != 0) { api->write("play: mp3 init failed\n"); return 1; } }
    else        { if (wav_open()  != 0) { api->write("play: wav init failed\n"); return 1; } }

    cur_rate = is_mp3 ? mp3_rate : wav_rate;
    cur_chan = is_mp3 ? mp3_chan : wav_chan;
    if (cur_chan < 1) cur_chan = 2;   /* assume stereo rather than divide by 0 */

    if (snd_kind == SND_ES1371) {
        /* One contiguous 64 KiB DMA window, sliced into four segments.  The
         * chip takes a single base address for DAC1, so the whole ring has
         * to be physically adjacent -- CE heap pages are not. */
        /* 3 x 16 KiB = 48 KiB.  The kernel driver -- the only ES1371 path
         * that ever produced sound on VMware -- uses 48 KiB too.  A full
         * 64 KiB ring (D1_DEF = 0x3FFF, the largest the 16-bit field can
         * express) left the frame counter parked at its last value and the
         * engine never fetched, so stay clear of the limit. */
        nseg = 3;
        seg_bytes = 16384u;
        seg_frames = (int)(seg_bytes / ((unsigned int)cur_chan * 2u));
        es_dma_va = api->dma_alloc((int)(seg_bytes * (unsigned int)nseg));
        if (!es_dma_va) {
            api->write("play: dma_alloc failed (needs API 2.25, <= 64 KiB)\n");
            return 1;
        }
        es_dma_phys = api->virt_to_phys((void *)es_dma_va);
        for (i = 0; i < nseg; i++) {
            pcm_buf[i] = (unsigned char *)(es_dma_va + (unsigned int)i * seg_bytes);
            buf[i] = (short *)pcm_buf[i];
            frames[i] = 0;
        }
    } else {
        nseg = NSEG_MAX;
        seg_frames = MAXF;
        seg_bytes = (unsigned int)MAXF * (unsigned int)cur_chan * 2u;
        /* Page-aligned heap segments; cyclic_start() splits each into one
         * BDL descriptor per physical page. */
        for (i = 0; i < nseg; i++) {
            pcm_buf[i] = (unsigned char *)page_buf((int)seg_bytes);
            if (!pcm_buf[i]) { api->write("play: pcm alloc failed\n"); return 1; }
            buf[i] = (short *)pcm_buf[i];
            frames[i] = 0;
        }
    }

    api->write("play: now playing (user-mode ");
    api->write(snd_kind == SND_ES1371 ? "ES1371" : "HDA");
    api->write(" driver)\n");

    /* Pre-fill the ENTIRE ring before starting the DMA engine.  From then on
     * every refill has (nseg-1) segments of headroom -- 2.7 s on HDA, 0.28 s
     * on the ES1371 -- instead of the 0.54 s a two-segment ring allowed,
     * which is what made playback stutter whenever MP3 decoding fell behind
     * real time. */
    valid = 0;
    for (i = 0; i < nseg; i++) {
        frames[i] = decode_half(i);
        if (frames[i] <= 0) break;
        valid++;
    }
    if (valid == 0) { api->write("play: no decodable frames\n"); return 1; }
    /* Any segment past EOF must be silence: the slot is a fixed size, so
     * leaving stale memory there would blast garbage at the end of the file. */
    for (; i < nseg; i++) zero_seg(i);

    if (snd_kind == SND_ES1371) {
        if (es_start() != 0) return 1;   /* es_start() explains why */
    } else {
        if (cyclic_start() != 0) { api->write("play: dma start failed\n"); return 1; }
    }

    /* The stream now runs forever.  Refill segment `seg` as soon as it has
     * finished playing, while the controller is working through the other
     * nseg-1 segments. */
    seg = 0; round = 0; end_pos = 0; eof = (valid < nseg);
    for (;;) {
        unsigned int target = (round * (unsigned int)nseg + seg + 1u) * cyc_half;
        wait_pos(target);
        if (pos_stalled) {
            api->write("play: stream stalled (pos="); api->print_int((int)pos_acc);
            api->write(" raw="); api->print_int((int)hw_pos());
            api->write(")\n");
            break;
        }
        if (eof) {
            /* Nothing left to decode: stop once the last real segment is out. */
            if (pos_acc - end_pos < 0x80000000u) break;
        } else {
            if (decode_half(seg) <= 0) { zero_seg(seg); eof = 1; }
            else {
                end_pos = target;
                /* Did we miss the deadline?  pos_acc has already run past the
                 * segment we just rewrote => what the controller played for
                 * it was the previous lap's data (a click).  Count it so a
                 * still-stuttering build can be diagnosed without guessing. */
                if (pos_acc - target >= 0x80000000u) underruns++;
            }
        }
        if (++seg == nseg) { seg = 0; round++; }
    }
    stream_stop();
    if (underruns) {
        api->write("play: underruns="); api->print_int((int)underruns); api->write("\n");
    }
    api->write("play: done\n");
    return 0;
}

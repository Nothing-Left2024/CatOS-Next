/* ttf.c - minimal TrueType rasteriser for the CatOS desktop.
 *
 * The goal is deliberately narrow: turn the printable ASCII range of a
 * user-supplied .ttf into 8x10 bitmaps for gfx_text().  Anything we do not
 * need (composite glyphs, hinting, kerning, cmap 12, variable fonts) is
 * reported and falls back to the built-in VGA face.
 */
#include "ttf.h"
#include "fs.h"
#include "fat.h"
#include "mm.h"
#include "vga.h"
#include "klog.h"

/* No fixed font-size cap: the kernel heap is 16 MiB and a modern CJK TTF
 * can be several MiB.  We bound the allocation by the actual heap size
 * (minus a reserve for the rest of the system) instead of an arbitrary
 * constant, and kmalloc() itself rejects anything that will not fit. */
#define TTF_HEAP_RESERVE (1024u * 1024u)
#define TTF_MAX_POINTS  512
#define TTF_MAX_EDGES   (TTF_MAX_POINTS * 2)

static uint8_t  *ttf_data;
static uint32_t  ttf_size;
static char      ttf_family_buf[64];
static char      ttf_status_buf[80] = "not loaded";

const char *ttf_status(void) { return ttf_status_buf; }
const char *ttf_family(void) { return ttf_family_buf; }

static void say(const char *s) {
    int i = 0;
    while (s[i] && i < (int)sizeof(ttf_status_buf) - 1) { ttf_status_buf[i] = s[i]; i++; }
    ttf_status_buf[i] = 0;
}

/* ---- big-endian primitives ------------------------------------------ */
static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static int16_t be16s(const uint8_t *p) { return (int16_t)be16(p); }
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static const uint8_t *find_table(const uint8_t *f, const char *tag, uint32_t *len) {
    uint16_t n = be16(f + 4);
    for (uint16_t i = 0; i < n; i++) {
        const uint8_t *r = f + 12 + (uint32_t)i * 16;
        if (r[0] == (uint8_t)tag[0] && r[1] == (uint8_t)tag[1] &&
            r[2] == (uint8_t)tag[2] && r[3] == (uint8_t)tag[3]) {
            uint32_t off = be32(r + 8);
            uint32_t sz  = be32(r + 12);
            if ((uint64_t)off + sz > ttf_size) return 0;
            if (len) *len = sz;
            return f + off;
        }
    }
    return 0;
}

/* ---- cmap format 4: Unicode BMP -> glyph id -------------------------- */
static uint16_t cmap4_gid(const uint8_t *sub, uint16_t code) {
    if (!sub || be16(sub) != 4) return 0;
    uint16_t segX2 = be16(sub + 6);
    uint16_t segs = (uint16_t)(segX2 / 2);
    if (segs == 0 || segs > 1024) return 0;

    const uint8_t *ends   = sub + 14;
    const uint8_t *starts = ends + segX2 + 2;
    const uint8_t *deltas = starts + segX2;
    const uint8_t *ranges = deltas + segX2;

    for (uint16_t i = 0; i < segs; i++) {
        uint16_t end = be16(ends + (uint32_t)i * 2);
        if (code > end) continue;
        uint16_t start = be16(starts + (uint32_t)i * 2);
        if (code < start) return 0;
        int16_t delta = be16s(deltas + (uint32_t)i * 2);
        uint16_t range = be16(ranges + (uint32_t)i * 2);
        if (range == 0) return (uint16_t)((code + (uint16_t)delta) & 0xFFFFu);
        const uint8_t *g = ranges + (uint32_t)i * 2 + range +
                           (uint32_t)(code - start) * 2;
        if ((uint32_t)(g - sub) + 2 > ttf_size) return 0;
        uint16_t gid = be16(g);
        if (gid) gid = (uint16_t)((gid + (uint16_t)delta) & 0xFFFFu);
        return gid;
    }
    return 0;
}

static const uint8_t *find_cmap4(const uint8_t *cmap) {
    if (!cmap) return 0;
    uint16_t n = be16(cmap + 2);
    const uint8_t *best = 0;
    for (uint16_t i = 0; i < n; i++) {
        const uint8_t *s = cmap + 4 + (uint32_t)i * 8;
        uint16_t platform = be16(s), encoding = be16(s + 2);
        uint32_t off = be32(s + 4);
        if ((uint64_t)off + 4 > ttf_size) continue;
        const uint8_t *sub = ttf_data + off;
        /* Windows Unicode BMP (3,1), Unicode (0,*), or Mac Roman (1,0) */
        if ((platform == 3 && (encoding == 1 || encoding == 10)) ||
            (platform == 0) || (platform == 1 && encoding == 0)) {
            if (be16(sub) == 4 && (!best || platform == 3)) best = sub;
        }
    }
    return best;
}

/* ---- glyph outline --------------------------------------------------- */
typedef struct { int16_t x, y; uint8_t on; } ttf_point;

static ttf_point pts[TTF_MAX_POINTS];
static int       npts;
static int       ends[64];               /* contour end indices */
static int       ncontours;

static const uint8_t *glyph_ptr(const uint8_t *loca, int locfmt,
                                uint16_t gid, uint32_t *size) {
    uint32_t a, b;
    if (locfmt == 0) {
        a = (uint32_t)be16(loca + (uint32_t)gid * 2) * 2;
        b = (uint32_t)be16(loca + (uint32_t)gid * 2 + 2) * 2;
    } else {
        a = be32(loca + (uint32_t)gid * 4);
        b = be32(loca + (uint32_t)gid * 4 + 4);
    }
    if (b < a || b > ttf_size) return 0;
    *size = b - a;
    return ttf_data + a;
}

static int parse_glyph(const uint8_t *g, uint32_t size) {
    if (!g || size < 10) return 0;
    int nc = be16s(g);
    if (nc <= 0 || nc > 64) return 0;     /* composites are not supported */
    ncontours = nc;

    const uint8_t *p = g + 10;            /* skip bbox */
    if ((uint32_t)(p - g) + (uint32_t)nc * 2 > size) return 0;
    for (int i = 0; i < nc; i++) {
        ends[i] = be16(p + (uint32_t)i * 2);
        if (ends[i] >= TTF_MAX_POINTS) return 0;
    }
    p += (uint32_t)nc * 2;

    uint16_t ilen = be16(p); p += 2 + ilen;
    if ((uint32_t)(p - g) > size) return 0;

    npts = ends[nc - 1] + 1;
    if (npts < 1 || npts > TTF_MAX_POINTS) return 0;

    static uint8_t flags[TTF_MAX_POINTS];
    int i = 0;
    while (i < npts) {
        if ((uint32_t)(p - g) >= size) return 0;
        uint8_t f = *p++;
        flags[i++] = f;
        if (f & 0x08) {                    /* REPEAT */
            if ((uint32_t)(p - g) >= size) return 0;
            int rep = *p++;
            while (rep-- > 0 && i < npts) flags[i++] = f;
        }
    }

    for (i = 0; i < npts; i++) {
        uint8_t f = flags[i];
        int16_t dx;
        if (f & 0x02) {
            if ((uint32_t)(p - g) >= size) return 0;
            dx = *p++;
            if (!(f & 0x10)) dx = -dx;
        } else {
            if (!(f & 0x10)) {
                if ((uint32_t)(p - g) + 2 > size) return 0;
                dx = be16s(p); p += 2;
            } else dx = 0;
        }
        pts[i].x = dx;
        pts[i].on = (uint8_t)(f & 0x01);
    }
    for (i = 0; i < npts; i++) {
        uint8_t f = flags[i];
        int16_t dy;
        if (f & 0x04) {
            if ((uint32_t)(p - g) >= size) return 0;
            dy = *p++;
            if (!(f & 0x20)) dy = -dy;
        } else {
            if (!(f & 0x20)) {
                if ((uint32_t)(p - g) + 2 > size) return 0;
                dy = be16s(p); p += 2;
            } else dy = 0;
        }
        pts[i].y = dy;
    }
    /* deltas are relative to the previous point */
    for (i = 1; i < npts; i++) {
        pts[i].x = (int16_t)(pts[i - 1].x + pts[i].x);
        pts[i].y = (int16_t)(pts[i - 1].y + pts[i].y);
    }
    return 1;
}

/* ---- quadratic flattening + scanline fill ---------------------------- */
typedef struct { int x0, y0, x1, y1; } ttf_edge;
static ttf_edge edges[TTF_MAX_EDGES];
static int       nedges;

static void add_edge(int x0, int y0, int x1, int y1) {
    if (nedges >= TTF_MAX_EDGES) return;
    if (y0 == y1) return;
    edges[nedges].x0 = x0; edges[nedges].y0 = y0;
    edges[nedges].x1 = x1; edges[nedges].y1 = y1;
    nedges++;
}

static void flatten(ttf_point a, ttf_point c, int scale, int xoff, int rows) {
    /* Both endpoints off-curve: insert the implied midpoint first. */
    if (!a.on && !c.on) {
        ttf_point mid;
        mid.x = (int16_t)((a.x + c.x) / 2);
        mid.y = (int16_t)((a.y + c.y) / 2);
        mid.on = 1;
        a = mid;
    }
    int ax = xoff + ((a.x * scale) >> 6);
    int ay = rows - 1 - ((a.y * scale) >> 6);
    int cx = xoff + ((c.x * scale) >> 6);
    int cy = rows - 1 - ((c.y * scale) >> 6);

    if (a.on && c.on) { add_edge(ax, ay, cx, cy); return; }

    /* one control point between two on-curve points, or a final off-curve
     * point whose control is the first point of the contour */
    ttf_point b = c.on ? a : c;
    if (!c.on) { b = c; }
    ttf_point start = a.on ? a : c;
    ttf_point end   = c.on ? c : a;
    if (!a.on) { start = a; end = c; b = a; }

    int bx = xoff + ((b.x * scale) >> 6);
    int by = rows - 1 - ((b.y * scale) >> 6);
    (void)start; (void)end;

    int px = ax, py = ay;
    for (int t = 1; t <= 6; t++) {
        int inv = 6 - t;
        int qx = (inv * inv * ax + 2 * inv * t * bx + t * t * cx) / 36;
        int qy = (inv * inv * ay + 2 * inv * t * by + t * t * cy) / 36;
        add_edge(px, py, qx, qy);
        px = qx; py = qy;
    }
}

static void raster_into(uint8_t *bmp, int glyph_w, int rows) {
    for (int r = 0; r < rows; r++) bmp[r] = 0;
    int sy = 0;
    for (int row = 0; row < rows; row++) {
        static int xs[TTF_MAX_EDGES];
        int n = 0;
        /* row centre in glyph coordinates; our y is already flipped */
        for (int e = 0; e < nedges; e++) {
            int y0 = edges[e].y0, y1 = edges[e].y1;
            if ((y0 <= row && y1 > row) || (y1 <= row && y0 > row)) {
                int t = (row - y0) * 256 / (y1 - y0);
                xs[n++] = edges[e].x0 + ((edges[e].x1 - edges[e].x0) * t) / 256;
                if (n >= TTF_MAX_EDGES) break;
            }
        }
        if (n < 2) continue;
        for (int i = 0; i < n - 1; i++)
            for (int j = i + 1; j < n; j++)
                if (xs[j] < xs[i]) { int t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
        for (int i = 0; i + 1 < n; i += 2) {
            int xa = xs[i] < 0 ? 0 : xs[i];
            int xb = xs[i + 1] > glyph_w ? glyph_w : xs[i + 1];
            for (int x = xa; x < xb && x < glyph_w; x++)
                bmp[row] |= (uint8_t)(1u << (glyph_w - 1 - x));
        }
    }
    (void)sy;
}

static int render_glyph(const uint8_t *loca, int locfmt, uint16_t gid,
                        int scale, int rows, uint8_t *bmp, int glyph_w) {
    uint32_t gsize;
    const uint8_t *g = glyph_ptr(loca, locfmt, gid, &gsize);
    if (!g || !parse_glyph(g, gsize)) return 0;

    nedges = 0;
    int start = 0;
    for (int c = 0; c < ncontours; c++) {
        int end = ends[c];
        int first = -1, prev = -1;
        for (int i = start; i <= end; i++) {
            if (pts[i].on) {
                if (prev >= 0) flatten(pts[prev], pts[i], scale, 0, rows);
                prev = i;
                if (first < 0) first = i;
            } else if (prev >= 0) {
                flatten(pts[prev], pts[i], scale, 0, rows);
                prev = i;                 /* becomes the control point */
                pts[i].on = 1;            /* treat it as an anchor for next */
            } else {
                /* leading off-curve point: control is the last point */
                flatten(pts[end], pts[i], scale, 0, rows);
                prev = i;
                pts[i].on = 1;
            }
        }
        if (prev >= 0 && first >= 0 && prev != first)
            flatten(pts[prev], pts[first], scale, 0, rows);
        start = end + 1;
    }
    raster_into(bmp, glyph_w, rows);
    return 1;
}

/* ---- config + public entry ------------------------------------------- */
#define FONT_CFG "/etc/font.cfg"
#define FONT_PATH_MAX 64

int ttf_apply(uint8_t out[][10], int rows, int glyph_w) {
    ttf_close();
    if (rows != 10 || glyph_w != 8) { say("unsupported cell size"); return 0; }
    if (!fs_fs_ready()) { say("no filesystem"); return 0; }

    static char cfg[256];
    int cn = fs_read_text(FONT_CFG, cfg, (int)sizeof(cfg) - 1);
    if (cn <= 0) { say("no /etc/font.cfg"); return 0; }
    cfg[cn] = 0;

    char path[FONT_PATH_MAX];
    path[0] = 0;
    int height = rows;
    char *line = cfg;
    while (*line) {
        char *eol = line;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        char save = *eol;
        *eol = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#' && *p != ';') {
            char *eq = p;
            while (*eq && *eq != '=') eq++;
            if (*eq == '=') {
                *eq = 0;
                char *v = eq + 1;
                while (*v == ' ' || *v == '\t') v++;
                if (v[0] == '"' || v[0] == '\'') {
                    char q = *v++;
                    char *z = v;
                    while (*z && *z != q) z++;
                    *z = 0;
                }
                int k = 0;
                while (p[k] == ' ' && k < 3) k++;
                if (p[0] == 'f' && p[1] == 'i' && p[2] == 'l' && p[3] == 'e') {
                    int j = 0;
                    while (v[j] && j < FONT_PATH_MAX - 1) { path[j] = v[j]; j++; }
                    path[j] = 0;
                } else if (p[0] == 'h' && p[1] == 'e' && p[2] == 'i' && p[3] == 'g' && p[4] == 'h' && p[5] == 't') {
                    int h = 0;
                    while (*v >= '0' && *v <= '9') { h = h * 10 + (*v - '0'); v++; }
                    if (h >= 6 && h <= 16) height = h;
                }
                *eq = '=';
            }
        }
        *eol = save;
        if (!save) break;
        line = eol + 1;
    }
    if (!path[0]) { say("font.cfg has no file="); return 0; }

    uint32_t cluster = 0, size = 0;
    if (fs_resolve_file(path, &cluster, &size) != 0 || size < 12) {
        say("ttf file not found"); return 0;
    }
    uint32_t arena = kheap_arena();
    uint32_t budget = (arena > TTF_HEAP_RESERVE) ? arena - TTF_HEAP_RESERVE : 0;
    if (size > budget) { say("ttf exceeds kernel heap budget"); return 0; }

    /* fat_read_file() terminates with out[got] = 0, so allocate one extra
     * byte even though size is the exact file length. */
    ttf_data = (uint8_t *)kmalloc(size + 1);
    if (!ttf_data) { say("out of memory (font larger than free heap)"); return 0; }
    if (fat_read_file(cluster, size, (char *)ttf_data) != 0) {
        say("ttf read failed"); ttf_close(); return 0;
    }
    ttf_size = size;

    uint32_t sig = be32(ttf_data);
    if (sig != 0x00010000u && sig != 0x74727565u /* 'true' */) {
        say("not a TrueType font"); ttf_close(); return 0;
    }

    uint32_t hlen;
    const uint8_t *head = find_table(ttf_data, "head", &hlen);
    const uint8_t *hhea = find_table(ttf_data, "hhea", 0);
    const uint8_t *maxp = find_table(ttf_data, "maxp", 0);
    const uint8_t *cmap = find_table(ttf_data, "cmap", 0);
    const uint8_t *loca = find_table(ttf_data, "loca", 0);
    if (!head || !hhea || !maxp || !cmap || !loca) {
        say("missing sfnt table"); ttf_close(); return 0;
    }
    const uint8_t *sub = find_cmap4(cmap);
    if (!sub) { say("no cmap format 4"); ttf_close(); return 0; }

    int upem = be16(head + 18);
    int asc = be16s(hhea + 4);
    int desc = be16s(hhea + 6);
    if (upem < 16 || asc <= desc) { say("bad metrics"); ttf_close(); return 0; }
    int locfmt = be16s(head + 50);
    if (locfmt < 0 || locfmt > 1) { say("bad loca format"); ttf_close(); return 0; }
    int ng = be16(maxp + 4);

    /* 16.6 fixed scale: ascender maps to row 0, descender below the cell */
    int scale = ((rows - 1) << 6) / (asc - desc);
    if (scale < 1) { say("scale too small"); ttf_close(); return 0; }

    static char line2[48];
    int n = 0;
    const char *pfx = "ttf: ";
    for (int i = 0; pfx[i]; i++) line2[n++] = pfx[i];
    for (int i = 0; path[i] && n < (int)sizeof(line2) - 1; i++) line2[n++] = path[i];
    line2[n] = 0;
    say(line2);
    if (ng > 0) {
        for (int i = 0; i < 0; i++) (void)i;  /* keep ng referenced */
    }

    for (int ch = 32; ch <= 126; ch++) {
        uint16_t gid = cmap4_gid(sub, (uint16_t)ch);
        uint8_t bmp[10];
        for (int r = 0; r < 10; r++) bmp[r] = 0;
        if (gid && gid < ng) render_glyph(loca, locfmt, gid, scale, rows, bmp, glyph_w);
        for (int r = 0; r < 10; r++) out[ch - 32][r] = bmp[r];
    }
    return 1;
}

void ttf_close(void) {
    if (ttf_data) { kfree(ttf_data); ttf_data = 0; }
    ttf_size = 0;
    ttf_family_buf[0] = 0;
    say("not loaded");
}

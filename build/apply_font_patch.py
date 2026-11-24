"""apply_font_patch.py - shrink the CDE UI font from 8x16 to a crisp 8x12.

The 8x12 glyphs are the *original* VGA 8x16 rows 2..13 (rows 0,1,14,15 are
blank), so no stroke is merged or re-sampled -- the old 8x8 experiment blurred
lowercase letters and mirrored the bits.  Glyph width stays 8 px, so every
width/clipping calculation is untouched; only heights and a few hardcoded
chrome offsets need to follow.
"""
import os, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

def patch(path, subs, loose=()):
    p = os.path.join(ROOT, path)
    s = open(p, encoding='utf-8').read()
    for a, b in subs:
        n = s.count(a)
        if n != 1:
            print('FAIL', path, 'count=%d for' % n, repr(a[:70]))
            sys.exit(1)
        s = s.replace(a, b)
    for a, b in loose:
        if s.count(a):
            print('  loose %-24s x%d' % (path, s.count(a)))
        s = s.replace(a, b)
    open(p, 'w', encoding='utf-8', newline='\n').write(s)
    print('OK  ', path, len(subs), 'edits')

# ---------------------------------------------------------------- gfx.c
patch('src/gfx.c', [
("""static uint8_t rt_font[95][16];
static int     rt_font_ok = 0;
""",
"""static uint8_t rt_font[95][16];
static int     rt_font_ok = 0;

/* Compact 8x12 UI font.  A VGA 8x16 glyph only has ink in rows 2..13;
 * rows 0,1 and 14,15 are blank.  Cropping them keeps EVERY stroke intact
 * while shrinking the cell by 25%.  Downsampling (OR-ing neighbouring rows
 * or sampling every other line) was tried here before and turned 'e' into
 * 'o' / 'V' into 'U' -- never do that.  Glyph width is still 8 px. */
#define UI_FONT_H 12
static uint8_t ui_font[95][UI_FONT_H];
static int     ui_font_ok = 0;

static void build_ui_font(void) {
    for (int g = 0; g < 95; g++)
        for (int r = 0; r < UI_FONT_H; r++)
            /* fallback path: the built-in 8x8 table, bottom 4 rows blank */
            ui_font[g][r] = rt_font_ok ? rt_font[g][r + 2]
                                       : (r < 8 ? gfx_font8[g][r] : 0);
    ui_font_ok = 1;
}
"""),
("""                font8_rt[g][r] = rev8(v);       /* back to LSB = leftmost */""",
 """                /* rt_font is already LSB-first; a second rev8() here
                 * mirrored every glyph -- one cause of the old 8x8 garbage. */
                font8_rt[g][r] = v;"""),
("""    build_runtime_font();             /* use the VGA bitmap font for CDE text */
    gfx_trace(rt_font_ok ? "font=vga8x8" : "font=builtin");""",
 """    build_runtime_font();             /* VGA 8x16 glyphs */
    build_ui_font();                  /* cropped 8x12 UI glyphs */
    gfx_trace(rt_font_ok ? "font=vga8x12" : "font=builtin8x8");"""),
("""void gfx_text(int x, int y, uint8_t color, const char *s) {
    if (!s) return;
    int cx = x;
    if (rt_font_ok) {
        while (*s) {
            unsigned char c = (unsigned char)*s++;
            if (c >= 32 && c <= 126) {
                const uint8_t *g = rt_font[c - 32];
                for (int row = 0; row < 16; row++) {
                    uint8_t bits = g[row];
                    for (int col = 0; col < 8; col++)
                        if (bits & (1 << col))
                            gfx_pixel(cx + col, y + row, color);
                }
            }
            cx += 8;
        }
        return;
    }
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 32 && c <= 126) {
            const uint8_t *g = gfx_font8[c - 32];
            for (int row = 0; row < 8; row++) {
                uint8_t bits = g[row];
                for (int col = 0; col < 8; col++)
                    if (bits & (1 << col))
                        gfx_pixel(cx + col, y + row, color);
            }
        }
        cx += 8;
    }
}""",
 """void gfx_text(int x, int y, uint8_t color, const char *s) {
    if (!s) return;
    int cx = x;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 32 && c <= 126) {
            for (int row = 0; row < UI_FONT_H; row++) {
                uint8_t bits = ui_font_ok ? ui_font[c - 32][row]
                             : (row < 8 ? gfx_font8[c - 32][row] : 0);
                for (int col = 0; col < 8; col++)
                    if (bits & (1 << col))
                        gfx_pixel(cx + col, y + row, color);
            }
        }
        cx += 8;
    }
}"""),
("""int gfx_text_height(void) { return rt_font_ok ? 16 : 8; }""",
 """int gfx_text_height(void) { return UI_FONT_H; }"""),
])

# ---------------------------------------------------------------- gfx.h
patch('include/gfx.h', [
("""/* bitmap text: 8 pixels wide, gfx_text_height() tall (16 with the VGA font,
 * 8 with the built-in fallback).  gfx_text_width() returns the pixel width. */""",
 """/* bitmap text: 8 pixels wide, gfx_text_height() = 12 tall.  The glyphs are
 * the crisp VGA 8x16 font cropped to rows 2..13 (no resampling), so the UI
 * is 25% shorter without any loss of legibility. */"""),
("""/* Compact 8x8 text, kept for dense labels (file listings, debug overlays).
 * CDE deliberately does NOT use it for chrome: at 8x8 the VGA lowercase
 * glyphs collapse into blobs, which is what made window titles look garbled.
 * The desktop draws everything with gfx_text() at 8x16 instead. */""",
 """/* Legacy 8x8 text, kept for CE apps that explicitly want tiny labels.
 * The CDE itself uses gfx_text() (crisp 8x12) -- see above. */"""),
])

# ---------------------------------------------------------------- cde.c
patch('src/cde.c', [
("""/* ---- layout metrics (all derived from the 8x16 VGA font) ----------- */
#define UI_H         16
#define TITLE_H      20
#define MENU_H       18
#define STATUS_H     18
#define TASKBAR_H    20
#define CAP_BTN      12
#define LIST_ROW     17
#define MENU_ITEM_H  18
#define MENU_SEP_H   7""",
 """/* ---- layout metrics (all derived from the compact 8x12 UI font) ---- */
#define UI_H         12
#define TITLE_H      15
#define MENU_H       13
#define STATUS_H     13
#define TASKBAR_H    16
#define CAP_BTN       9
#define LIST_ROW     12
#define MENU_ITEM_H  13
#define MENU_SEP_H    5"""),
# accelerator underline must follow the shorter glyph
("""        if (accel) { gfx_hline(cx, y + 14, 8, color); accel = 0; }""",
 """        if (accel) { gfx_hline(cx, y + 11, 8, color); accel = 0; }"""),
# dropdown check mark: centre inside the 13 px item
("""            gfx_line(mx + 4, y + 5, mx + 6, y + 7, tc);
            gfx_line(mx + 6, y + 7, mx + 9, y + 3, tc);""",
 """            gfx_line(mx + 4, y + 4, mx + 6, y + 6, tc);
            gfx_line(mx + 6, y + 6, mx + 9, y + 2, tc);"""),
# icon label selection box / cell height
("""        gfx_fill_rect(lx - 1, ic->y + 25, tw + 2, 16, GFX_BLUE);
        gfx_rect(lx - 1, ic->y + 25, tw + 2, 16, GFX_WHITE);""",
 """        gfx_fill_rect(lx - 1, ic->y + 25, tw + 2, 12, GFX_BLUE);
        gfx_rect(lx - 1, ic->y + 25, tw + 2, 12, GFX_WHITE);"""),
("""#define ICON_CELL_H   42""", """#define ICON_CELL_H   38"""),
# taskbar: chrome must fit inside the 16 px bar
("""    box_rect(2, y + 2, start_w, 16, GFX_GREY, startm.open ? 0 : 1);
    gfx_fill_rect(5, y + 5, 4, 4, GFX_RED);
    gfx_fill_rect(9, y + 5, 4, 4, GFX_GREEN);
    gfx_fill_rect(5, y + 9, 4, 4, GFX_BLUE);
    gfx_fill_rect(9, y + 9, 4, 4, GFX_YELLOW);""",
 """    box_rect(2, y + 2, start_w, 12, GFX_GREY, startm.open ? 0 : 1);
    gfx_fill_rect(5, y + 4, 3, 3, GFX_RED);
    gfx_fill_rect(8, y + 4, 3, 3, GFX_GREEN);
    gfx_fill_rect(5, y + 8, 3, 3, GFX_BLUE);
    gfx_fill_rect(8, y + 8, 3, 3, GFX_YELLOW);"""),
("""        box_rect(bx, y + 2, bw, 16, fill, !active);""",
 """        box_rect(bx, y + 2, bw, 12, fill, !active);"""),
("""    box_rect(clock_x, y + 3, 42, 14, GFX_GREY, 0);""",
 """    box_rect(clock_x, y + 2, 42, 12, GFX_GREY, 0);"""),
# Start menu: separators and bullets inside shorter items
("""            gfx_hline(x + 4, iy + 3, w - 8, GFX_DARKGREY);
            gfx_hline(x + 4, iy + 4, w - 8, GFX_WHITE);""",
 """            gfx_hline(x + 4, iy + 2, w - 8, GFX_DARKGREY);
            gfx_hline(x + 4, iy + 3, w - 8, GFX_WHITE);"""),
("""        gfx_fill_rect(x + 7, iy + 5, 6, 7, hot ? GFX_WHITE : GFX_BLUE);
        gfx_rect(x + 7, iy + 5, 6, 7, col);
        if (fl & CDE_MENU_CHECKED)
            gfx_hline(x + 8, iy + 8, 5, col);""",
 """        gfx_fill_rect(x + 7, iy + 3, 6, 7, hot ? GFX_WHITE : GFX_BLUE);
        gfx_rect(x + 7, iy + 3, 6, 7, col);
        if (fl & CDE_MENU_CHECKED)
            gfx_hline(x + 8, iy + 6, 5, col);"""),
], loose=[('8x16 VGA font', '8x12 VGA font'),
          ('16-pixel metrics', '12-pixel metrics'),
          ('16-px glyphs', '12-px glyphs'),
          ('8x16 VGA 字库', '8x12 VGA 字库')])

# ---------------------------------------------------------------- desktop.c
patch('extapp/desktop.c', [
("""    int r = (ed_ch - 26) / 16;""", """    int r = (ed_ch - 22) / 12;"""),
("""    api->gfx_fill_rect(0, 24, ed_cw, ed_ch - 24, CDE_WHITE);""",
 """    api->gfx_fill_rect(0, 20, ed_cw, ed_ch - 20, CDE_WHITE);"""),
("""        if (n) api->gfx_text(4, 26 + r * 16, CDE_BLACK, tmp);""",
 """        if (n) api->gfx_text(4, 22 + r * 12, CDE_BLACK, tmp);"""),
("""    int cy = 26 + (ed_cy - ed_top) * 16;""",
 """    int cy = 22 + (ed_cy - ed_top) * 12;"""),
("""    if (cy >= 24 && cy < ed_ch - 2)
        api->gfx_vline(cx, cy, 16, CDE_BLACK);""",
 """    if (cy >= 20 && cy < ed_ch - 2)
        api->gfx_vline(cx, cy, 12, CDE_BLACK);"""),
], loose=[(', 18, "Up", 201)', ', 14, "Up", 201)'),
          (', 18, "Open", 202)', ', 14, "Open", 202)'),
          (', 18, "+Dir", 203)', ', 14, "+Dir", 203)'),
          (', 18, "+File", 204)', ', 14, "+File", 204)'),
          ('TERM_CW - 26, 18, "", 60, 311)', 'TERM_CW - 26, 14, "", 60, 311)'),
          (', 18, "Save", 401)', ', 14, "Save", 401)'),
          (', 18, "Reload", 402)', ', 14, "Reload", 402)'),
          (', 18, "Close", 403)', ', 14, "Close", 403)')])

# ---------------------------------------------------------------- docs
patch('README.md', [], loose=[
    ('8x16 VGA 字库 + 16px 度量', '8x12 紧凑 VGA 字库 + 12px 度量'),
    ('全部文字用 8x16 VGA 字库，控件按 16px 度量排布',
     '全部文字用 8x12 紧凑 VGA 字库（无重采样），控件按 12px 度量排布'),
])
patch('CDE_NOTES.md', [], loose=[
    ('8x16 VGA 字库', '8x12 VGA 字库'),
    ('8x16 VGA font', '8x12 VGA font'),
    ('16px 度量', '12px 度量'),
])
patch('extapp/docs/API.txt', [], loose=[
    ('8x16 VGA', '8x12 VGA'),
])

print('\npatch complete')

#ifndef TTF_H
#define TTF_H

#include <stdint.h>

/* Phase 24: TrueType font support.
 *
 * Reads /etc/font.cfg (if present), loads the configured .ttf from the
 * FAT volume and rasterises ASCII 32..126 into the UI font bitmap used by
 * gfx_text().  A missing file, a malformed font or an unsupported table
 * format is NOT fatal: the caller keeps the built-in VGA face.
 *
 * Only what the desktop needs is implemented:
 *   - sfnt table directory, big-endian
 *   - cmap subtable format 4 (Unicode BMP)
 *   - simple glyphs from glyf/loca (no composite glyphs)
 *   - quadratic curves flattened to lines, scanline fill (nonzero winding)
 *   - fixed 8 px advance; kerning and hinting are ignored
 */

/* Try /etc/font.cfg and apply the font on success.
 * Returns 1 when ui_font[][] was replaced, 0 when the built-in face stays. */
int  ttf_apply(uint8_t out[][10], int rows, int glyph_w);

/* Diagnostics for `font` / dmesg. */
const char *ttf_status(void);
const char *ttf_family(void);

/* Drop the loaded font and free its memory. */
void ttf_close(void);

#endif

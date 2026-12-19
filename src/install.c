/* install.c - graphical CatOS installer (320x200, mouse + keyboard).
 *
 * `install` opens this panel: pick a disk, choose whether to format it,
 * mark it as the CatOS resource disk (vol.c tag, so the next boot mounts
 * it as /), and install the built-in system apps.
 *
 * The installer runs as a plain kernel-mode GUI - no CDE, no CE process -
 * because it has to survive formatting the volume the desktop might be
 * running from.
 *
 * Layout is a fixed 320x200 grid; every event repaints the whole frame
 * (the back buffer makes that cheap and flicker-free).
 */
#include "install.h"
#include "gfx.h"
#include "mouse.h"
#include "keyboard.h"
#include "proc.h"
#include "fs.h"
#include "version.h"
#include "fat.h"
#include "part.h"
#include "block.h"
#include "vol.h"
#include "ce.h"
#include "vga.h"
#include <stdint.h>
/* stage1/stage2 byte arrays, generated from the boot assembly sources by
 * build/gen_bootblob.py during the build (see build.sh). */
#include "bootblob.inc"

#define IW 320
#define IH 200
#define ROW_Y0   34
#define ROW_H    14
#define ROW_MAX  4
#define OPT_Y0   102
#define OPT_H    14

static int st_sel;              /* selected disk */
static int st_top;              /* first visible disk */
static int st_format = 1;
static int st_mark = 1;
static int st_apps = 1;
static int st_busy;
static int st_done;
static int st_err;
static int st_cancel;
static int st_pct;

/* Phase 18b: step wizard.  Step 0..3 are pure UI (welcome / license / disk /
 * options / confirm); INSTALL is the existing progress panel, DONE the
 * summary.  Keeping the machine linear means ESC is always "go back one". */
#define STEP_WELCOME 0
#define STEP_LICENSE 1
#define STEP_DISK    2
#define STEP_OPTIONS 3
#define STEP_CONFIRM 4
#define STEP_INSTALL 5
#define STEP_DONE    6
#define STEP_LAST    STEP_CONFIRM   /* last step of the wizard proper */

static int st_step;
static int st_focus;            /* 0 = Back/Decline, 1 = Next/Accept/Install */
static int st_opt;              /* highlighted option row on the options page */
static char st_msg[80];
static char st_sub[80];

/* saved state to restore when the panel closes */
static int  save_disk = -1;
static char save_cwd[FS_PATH_MAX];

static void txt(int x, int y, uint8_t color, const char *s) {
    gfx_text(x, y, color, s);
}

/* decimal into buf, returns buf */
static char *num(char *buf, uint32_t v) {
    char t[12]; int n = 0, k = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) buf[k++] = t[--n];
    buf[k] = 0;
    return buf;
}

static int has_volume(int disk) {
    uint32_t start = 0;
    for (int i = 0; i < part_count_disk(disk); i++) {
        part_ent_t *e = part_get_disk(disk, i);
        if (e && e->valid) { start = e->start_lba; break; }
    }
    uint8_t sec[512];
    if (block_read_disk(disk, start, 1, sec) != 0) return 0;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return 0;
    if (sec[0x0B] != 0x00 || sec[0x0C] != 0x02) return 0;
    return 1;
}

/* ---- drawing --------------------------------------------------------- */
static void draw_box(int x, int y, int w, int h, uint8_t fill, uint8_t edge) {
    gfx_fill_rect(x, y, w, h, fill);
    gfx_rect(x, y, w, h, edge);
}

static void draw_check(int x, int y, int on) {
    draw_box(x, y, 9, 9, GFX_WHITE, GFX_BLACK);
    if (on) {
        gfx_line(x + 2, y + 4, x + 4, y + 7, GFX_BLACK);
        gfx_line(x + 4, y + 7, x + 7, y + 2, GFX_BLACK);
    }
}

static void draw_button(int x, int y, int w, int h, const char *label, int hot) {
    draw_box(x, y, w, h, hot ? GFX_LCYAN : GFX_GREY, GFX_BLACK);
    gfx_line(x + 1, y + h - 2, x + w - 2, y + h - 2, GFX_DARKGREY);
    int tw = gfx_text_width(label);
    txt(x + (w - tw) / 2, y + (h - gfx_text_height()) / 2 + 1, GFX_BLACK, label);
}

static int ap(char *o, int n, const char *s) {
    while (s && *s) o[n++] = *s++;
    o[n] = 0;
    return n;
}
static int ap_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static int ap_pad(char *o, int n, const char *s, int w) {
    int k = 0;
    while (s && s[k] && k < w) o[n++] = s[k++];
    while (k++ < w) o[n++] = ' ';
    o[n] = 0;
    return n;
}
static int ap_num(char *o, int n, uint32_t v, int w) {
    char b[12];
    num(b, v);
    int len = ap_len(b);
    for (int i = len; i < w; i++) o[n++] = ' ';
    for (int i = 0; i < len; i++) o[n++] = b[i];
    o[n] = 0;
    return n;
}

/* text clipped to the 320-pixel screen */
static void txt_clip(int x, int y, uint8_t color, const char *s) {
    char b[48];
    int n = 0, max = (IW - 2 - x) / 8;
    if (max > (int)sizeof(b) - 1) max = (int)sizeof(b) - 1;
    while (s[n] && n < max) { b[n] = s[n]; n++; }
    b[n] = 0;
    gfx_text(x, y, color, b);
}

static void draw_install_frame(void) {
    gfx_clear(GFX_BLACK);
    gfx_rect(0, 0, IW, IH, GFX_BLUE);

    /* title bar */
    gfx_fill_rect(0, 0, IW, 15, GFX_BLUE);
    txt(6, 2, GFX_WHITE, "CatOS Setup");
    txt(238, 2, GFX_LBLUE, "Esc quits");

    txt(8, 19, GFX_YELLOW, "1. Target disk");
    txt(214, 19, GFX_DARKGREY, "click=select");

    int nd = block_disk_count();
    if (nd == 0) {
        txt(12, ROW_Y0, GFX_LRED, "no disk detected");
    }
    for (int i = 0; i < ROW_MAX && st_top + i < nd; i++) {
        int d = st_top + i;
        int y = ROW_Y0 + i * ROW_H;
        int sel = (d == st_sel);
        char line[64], nm[16];
        int n = 0;
        block_disk_name(d, nm, sizeof(nm));
        n = ap_pad(line, n, nm, 5);
        n = ap_num(line, n, block_disk_sectors(d) / 2048u, 5);
        n = ap(line, n, "M ");
        n = ap_pad(line, n, block_disk_kind(d), 4);
        line[n++] = ' ';
        n = ap_pad(line, n, has_volume(d) ? "FAT" : "---", 3);
        line[n++] = ' ';
        const char *tag = vol_tag_desc(d);
        if (tag[0]) n = ap_pad(line, n, tag, 8);
        else        n = ap_pad(line, n, "", 8);
        line[n] = 0;

        if (sel) {
            gfx_fill_rect(8, y, IW - 16, ROW_H - 2, GFX_BLUE);
            txt(12, y + 1, GFX_YELLOW, ">");
            txt_clip(22, y + 1, GFX_WHITE, line);
        } else {
            txt_clip(22, y + 1, GFX_GREY, line);
        }
    }
    if (nd > ROW_MAX) {
        txt(IW - 14, ROW_Y0 + 1, GFX_DARKGREY, "+");
    }

    txt(8, 90, GFX_YELLOW, "2. Options");
    draw_check(12, OPT_Y0, st_format);
    txt_clip(28, OPT_Y0 - 2, GFX_WHITE, "Format disk (erases everything)");
    draw_check(12, OPT_Y0 + 14, st_mark);
    txt_clip(28, OPT_Y0 + 12, GFX_WHITE, "Mark as resource disk (used at boot)");
    draw_check(12, OPT_Y0 + 28, st_apps);
    txt_clip(28, OPT_Y0 + 26, GFX_WHITE, "Install system apps (/bin, /etc)");

    /* status / progress */
    uint8_t c1 = st_err ? GFX_LRED : st_done ? GFX_LGREEN : GFX_GREY;
    uint8_t c2 = st_err ? GFX_LRED : st_done ? GFX_WHITE : GFX_DARKGREY;
    txt_clip(8, 146, c1, st_msg);
    txt_clip(8, 158, c2, st_sub);

    /* progress bar */
    draw_box(8, 168, IW - 16, 9, GFX_DARKGREY, GFX_BLACK);
    int w = (IW - 20) * st_pct / 100;
    if (w > 0) gfx_fill_rect(10, 170, w, 5, GFX_LGREEN);

    /* buttons */
    draw_button(IW - 176, 182, 80, 14, st_done ? "Done" : "Install", !st_busy);
    draw_button(IW - 88, 182, 80, 14, "Cancel", 1);

    /* mouse pointer */
    int mx = mouse_x() / gfx_scale();
    int my = mouse_y() / gfx_scale();
    gfx_line(mx, my, mx, my + 9, GFX_WHITE);
    gfx_line(mx, my, mx + 6, my + 5, GFX_WHITE);
    gfx_line(mx, my + 9, mx + 2, my + 7, GFX_WHITE);
    gfx_line(mx + 6, my + 5, mx + 2, my + 7, GFX_WHITE);

    gfx_flush_all();
}

/* ---- wizard front end (Phase 18b) ---------------------------------- */

static const char *step_name(int i) {
    switch (i) {
    case STEP_WELCOME: return "Welcome";
    case STEP_LICENSE: return "License";
    case STEP_DISK:    return "Target disk";
    case STEP_OPTIONS: return "Options";
    case STEP_CONFIRM: return "Confirm";
    default:           return "";
    }
}

static void draw_dots(int y) {
    int x = 8;
    for (int i = 0; i <= STEP_LAST; i++) {
        uint8_t c = (i == st_step) ? GFX_YELLOW
                  : (i < st_step)  ? GFX_LGREEN : GFX_DARKGREY;
        gfx_fill_rect(x, y, 5, 5, c);
        x += 8;
    }
    char l[40];
    int n = 0;
    n = ap(l, n, "Step ");
    n = ap_num(l, n, st_step + 1, 1);
    n = ap(l, n, " of 5 - ");
    n = ap(l, n, step_name(st_step));
    l[n] = 0;
    txt(56, y - 2, GFX_LBLUE, l);
}

static void draw_nav(void) {
    const char *left  = (st_step == STEP_LICENSE) ? "Decline" : "Back";
    const char *right = (st_step == STEP_CONFIRM) ? "Install"
                      : (st_step == STEP_LICENSE) ? "Accept" : "Next";
    draw_button(8, 178, 76, 14, left, st_focus == 0);
    draw_button(IW - 84, 178, 76, 14, right, st_focus == 1);
}

static void body_welcome(void) {
    txt(8, 24, GFX_YELLOW, "Welcome to CatOS Setup");
    txt_clip(8, 44, GFX_WHITE, "Install CatOS on a hard disk.");
    txt_clip(8, 56, GFX_WHITE, "Files and settings survive a reboot.");
    txt(8, 78, GFX_LRED, "Before you continue:");
    txt_clip(16, 92, GFX_GREY, "- the target disk will be FORMATTED");
    txt_clip(16, 104, GFX_GREY, "- everything on that disk is lost");
    txt_clip(8, 128, GFX_DARKGREY, "Leaving with Esc changes nothing;");
    txt_clip(8, 140, GFX_DARKGREY, "nothing is written until the end.");
}

static void body_license(void) {
    txt(8, 24, GFX_YELLOW, "License Agreement");
    txt_clip(8, 44, GFX_WHITE, "CatOS uses the Apache License 2.0.");
    txt_clip(8, 58, GFX_GREY, "Use, modify and redistribute freely,");
    txt_clip(8, 70, GFX_GREY, "keep the copyright notices.");
    txt_clip(8, 88, GFX_DARKGREY, "Full text: LICENSE in the source tree");
    txt_clip(8, 100, GFX_DARKGREY, "apache.org/licenses/LICENSE-2.0");
}

static void body_disk(void) {
    txt(8, 24, GFX_YELLOW, "Select the target disk");
    txt(IW - 60, 24, GFX_DARKGREY, "arrows");

    int nd = block_disk_count();
    if (nd == 0) {
        txt(12, 48, GFX_LRED, "no disk detected");
        return;
    }
    for (int i = 0; i < ROW_MAX && st_top + i < nd; i++) {
        int d = st_top + i;
        int y = 42 + i * ROW_H;
        int sel = (d == st_sel);
        char line[64], nm[16];
        int n = 0;
        block_disk_name(d, nm, sizeof(nm));
        n = ap_pad(line, n, nm, 5);
        n = ap_num(line, n, block_disk_sectors(d) / 2048u, 5);
        n = ap(line, n, "M ");
        n = ap_pad(line, n, block_disk_kind(d), 4);
        line[n++] = ' ';
        n = ap_pad(line, n, has_volume(d) ? "FAT" : "---", 3);
        line[n++] = ' ';
        const char *tag = vol_tag_desc(d);
        n = ap_pad(line, n, tag[0] ? tag : "", 8);
        line[n] = 0;

        if (sel) {
            gfx_fill_rect(8, y, IW - 16, ROW_H - 2, GFX_BLUE);
            txt(12, y + 1, GFX_YELLOW, ">");
            txt_clip(22, y + 1, GFX_WHITE, line);
        } else {
            txt_clip(22, y + 1, GFX_GREY, line);
        }
    }
    if (nd > ROW_MAX) txt(IW - 14, 43, GFX_DARKGREY, "+");
}

static void body_options(void) {
    txt(8, 24, GFX_YELLOW, "Installation options");
    const char *labels[3] = {
        "Format the disk (erases everything)",
        "Mark as resource disk (used at boot)",
        "Install system apps (/bin, /etc)"
    };
    int vals[3] = { st_format, st_mark, st_apps };
    for (int i = 0; i < 3; i++) {
        int y = 52 + i * 18;
        if (i == st_opt) {
            gfx_fill_rect(6, y - 4, IW - 12, 16, GFX_BLUE);
            txt(10, y - 2, GFX_YELLOW, ">");
        }
        draw_check(22, y, vals[i]);
        txt_clip(38, y - 2, i == st_opt ? GFX_WHITE : GFX_GREY, labels[i]);
    }
    txt_clip(8, 116, GFX_DARKGREY, "Space toggles the highlighted option.");
}

static void body_confirm(void) {
    txt(8, 24, GFX_YELLOW, "Ready to install");
    char nm[16], l[64];
    int n;
    block_disk_name(st_sel, nm, sizeof(nm));

    n = 0; n = ap(l, n, "Target   : "); n = ap(l, n, nm);
    n = ap(l, n, "  "); n = ap_num(l, n, block_disk_sectors(st_sel) / 2048u, 5);
    n = ap(l, n, " MB"); l[n] = 0;
    txt_clip(12, 50, GFX_WHITE, l);

    n = 0; n = ap(l, n, "Format   : ");
    n = ap(l, n, st_format ? "yes, erases the disk" : "no, keep existing data");
    l[n] = 0;
    txt_clip(12, 64, st_format ? GFX_LRED : GFX_GREY, l);

    n = 0; n = ap(l, n, "Apps     : "); n = ap(l, n, st_apps ? "install /bin and /etc" : "skip");
    l[n] = 0;
    txt_clip(12, 78, GFX_WHITE, l);

    n = 0; n = ap(l, n, "Boot flag: "); n = ap(l, n, st_mark ? "write CatOS tag" : "leave untouched");
    l[n] = 0;
    txt_clip(12, 92, GFX_WHITE, l);

    txt_clip(12, 118, GFX_YELLOW, "Press Install - this is final.");
}

static void draw_wizard_frame(void) {
    gfx_clear(GFX_BLACK);
    gfx_rect(0, 0, IW, IH, GFX_BLUE);
    gfx_fill_rect(0, 0, IW, 15, GFX_BLUE);
    txt(6, 2, GFX_WHITE, "CatOS Setup");

    switch (st_step) {
    case STEP_WELCOME: body_welcome(); break;
    case STEP_LICENSE: body_license(); break;
    case STEP_DISK:    body_disk();    break;
    case STEP_OPTIONS: body_options(); break;
    case STEP_CONFIRM: body_confirm(); break;
    }
    draw_dots(160);
    draw_nav();

    int mx = mouse_x() / gfx_scale();
    int my = mouse_y() / gfx_scale();
    gfx_line(mx, my, mx, my + 9, GFX_WHITE);
    gfx_line(mx, my, mx + 6, my + 5, GFX_WHITE);
    gfx_line(mx, my + 9, mx + 2, my + 7, GFX_WHITE);
    gfx_line(mx + 6, my + 5, mx + 2, my + 7, GFX_WHITE);
    gfx_flush_all();
}

static void draw_frame(void) {
    if (st_step < STEP_INSTALL) draw_wizard_frame();
    else                        draw_install_frame();
}

static void say(const char *m) {
    int i = 0;
    while (m[i] && i < (int)sizeof(st_msg) - 1) { st_msg[i] = m[i]; i++; }
    st_msg[i] = 0;
}
static void say_sub(const char *m) {
    int i = 0;
    while (m[i] && i < (int)sizeof(st_sub) - 1) { st_sub[i] = m[i]; i++; }
    st_sub[i] = 0;
}

/* progress callback from builtin_apps.c */
static void prog_cb(int done, int total, const char *path) {
    st_pct = total > 0 ? (10 + done * 90 / total) : 10;
    say("Installing system apps...");
    say_sub(path);
    draw_frame();
}

/* ---- hard-disk boot chain -------------------------------------------- */
/* The kernel runs on an identity map of low memory (see paging.c), so the
 * multiboot header the loader copied to 0x1000000 is still readable from
 * here.  That lets the installer copy "itself" onto the target disk without
 * keeping a second 10 MiB copy inside the kernel image. */
#define BOOT_KERNEL_ADDR  0x1000000u
#define BOOT_MAGIC        0x1BADB002u
#define BOOT_STAGE2_LBA   1u
#define BOOT_CHUNK        32u          /* sectors per ATA write (<= 255) */

static void boot_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static uint32_t boot_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Lay down stage1 (MBR), stage2 (LBA 1) and the kernel image (just past the
 * FAT32 volume, whose tail fat_mkfs reserves) so the disk boots on its own.
 * Returns 0 on success. */
static int boot_install(int disk) {
    uint8_t sec[512];

    /* --- the disk must already carry a partition table --- */
    if (block_read_disk(disk, 0, 1, sec) != 0) return -1;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return -1;
    uint32_t part_start = boot_get32(sec + 446 + 8);
    if (part_start < 3u || part_start >= block_disk_sectors(disk)) return -1;

    /* --- the running kernel tells us where it ends --- */
    const uint8_t *k = (const uint8_t *)BOOT_KERNEL_ADDR;
    if (boot_get32(k) != BOOT_MAGIC) return -1;
    uint32_t load_addr = boot_get32(k + 0x10);
    uint32_t load_end  = boot_get32(k + 0x14);
    if (load_addr != BOOT_KERNEL_ADDR || load_end <= load_addr) return -1;
    uint32_t ksecs = (load_end - load_addr + 511u) / 512u;

    /* --- where the kernel may live: right after the FAT32 volume --- */
    if (block_read_disk(disk, part_start, 1, sec) != 0) return -1;
    uint32_t vol_secs = boot_get32(sec + 0x20);
    uint32_t kernel_lba = part_start + vol_secs;
    if (kernel_lba + ksecs > block_disk_sectors(disk)) return -1;

    /* --- stage1 into the MBR, keeping the partition table and 0xAA55 --- */
    if (block_read_disk(disk, 0, 1, sec) != 0) return -1;
    for (int i = 0; i < 0x1BE; i++) sec[i] = boot_stage1_blob[i];
    sec[446] = 0x80;                /* boot flag on the first partition */
    if (block_write_disk(disk, 0, 1, sec) != 0) return -1;

    /* --- stage2 with the kernel location patched into it --- */
    static uint8_t st2[BOOT_STAGE2_LEN];
    for (int i = 0; i < BOOT_STAGE2_LEN; i++) st2[i] = boot_stage2_blob[i];
    boot_put32(st2 + 0x600, kernel_lba);
    boot_put32(st2 + 0x604, ksecs);
    if (block_write_disk(disk, BOOT_STAGE2_LBA, 4, st2) != 0) return -1;

    /* --- the kernel image, copied straight out of memory --- */
    for (uint32_t off = 0; off < ksecs; ) {
        uint32_t n = ksecs - off;
        if (n > BOOT_CHUNK) n = BOOT_CHUNK;
        if (block_write_disk(disk, kernel_lba + off, (uint8_t)n,
                             k + off * 512u) != 0) return -1;
        off += n;
        if ((off & 0x1FFu) == 0 || off >= ksecs) {
            st_pct = 10 + (int)(off * 82u / ksecs);
            say("Writing the boot loader...");
            draw_frame();
        }
    }

    /* --- read back: the disk must really hold the kernel magic --- */
    if (block_read_disk(disk, kernel_lba, 1, sec) != 0) return -1;
    if (boot_get32(sec) != BOOT_MAGIC) return -1;
    return 0;
}

/* ---- the install itself --------------------------------------------- */
static void do_install(void) {
    int target = st_sel;
    if (target < 0 || target >= block_disk_count()) {
        st_err = 1; say("No disk selected"); return;
    }
    char nm[16];
    block_disk_name(target, nm, sizeof(nm));

    st_busy = 1;
    st_err = 0;
    st_pct = 3;
    say("Preparing the target disk...");
    say_sub(nm);
    draw_frame();

    if (st_format) {
        if (fs_format_disk(target) != 0) {
            st_busy = 0; st_err = 1; st_pct = 0;
            say("Format failed:");
            say_sub(fat_last_error());
            draw_frame();
            return;
        }
    } else {
        if (fs_switch_disk(target) != 0) {
            st_busy = 0; st_err = 1; st_pct = 0;
            say("No FAT32 volume on this disk - enable Format");
            say_sub(fat_last_error());
            draw_frame();
            return;
        }
    }
    st_pct = 8;

    /* Write the boot chain first: stage1 overwrites the first 446 bytes of
     * the MBR, so the resource tag (0x1A0) must be applied afterwards or it
     * would be wiped. */
    say("Writing the boot loader...");
    draw_frame();
    if (boot_install(target) != 0) {
        st_busy = 0; st_err = 1; st_pct = 0;
        say("Could not write the boot loader");
        say_sub("the disk rejected the boot sector write");
        draw_frame();
        return;
    }

    if (st_mark) {
        say("Writing the CatOS resource tag...");
        draw_frame();
        if (vol_tag_write(target, "CATOS") != 0) {
            st_busy = 0; st_err = 1;
            say("Could not write the volume tag");
            say_sub("the disk refused the MBR write");
            draw_frame();
            return;
        }
    }

    if (st_apps) {
        ce_install_progress(prog_cb);
        ce_install_builtins();
        ce_install_progress(0);
        st_pct = 96;
    }

    fs_mkdir("/dev");
    fs_mkdir("/home");
    fs_mkdir("/home/user");
    fs_mkdir("/home/user/Desktop");
    fs_mkdir("/var");
    fs_mkdir("/var/log");
    fs_mkdir("/root");
    fs_mkdir("/etc");
    /* Boot selector reads this back to compare versions. */
    {
        #define BS_STR2(x) #x
        #define BS_STR(x)  BS_STR2(x)
        static const char vnum[] = BS_STR(CATOS_VERSION_NUM);
        fs_write_raw("/etc/version", vnum, sizeof(vnum) - 1);

        /* Build fingerprint (commit + UTC time), so a running system can
         * always be traced to the source it was built from. */
        #include "buildid.inc"
        {
            int blen = 0;
            while (catos_build_id[blen]) blen++;
            fs_write_raw("/etc/buildid", catos_build_id, (uint32_t)blen);
        }

        /* Shell profile: this is what makes PATH survive a reboot.  The
         * shell also has built-in defaults, so a hand-deleted profile just
         * falls back to /bin instead of leaving the system unusable. */
        {
            static const char prof[] =
                "# CatOS shell profile - applied at every boot\r\n"
                "# Syntax: NAME=VALUE (an optional leading 'export' is ignored)\r\n"
                "PATH=/bin:/usr/bin:/usr/local/bin\r\n"
                "HOME=/home/user\r\n"
                "SHELL=/bin/sh.ce\r\n"
                "EDITOR=/bin/editor.ce\r\n"
                "export PATH HOME SHELL EDITOR\r\n";
            static const char autostart[] =
                "# CatOS boot autostart - one program path per line.\r\n"
                "# Lines starting with # are comments.  Examples:\r\n"
                "# /bin/sensordrv.ce\r\n"
                "# Drivers installed with drvinstall live in /etc/drivers.conf\r\n";
            fs_mkdir("/usr");
            fs_mkdir("/usr/bin");
            fs_write_raw("/etc/profile", prof, sizeof(prof) - 1);
            fs_write_raw("/etc/autostart", autostart, sizeof(autostart) - 1);
        }
        #undef BS_STR
        #undef BS_STR2
    }
    if (st_mark) {
        /* The fourth argument is the byte count: passing 0 here created
         * SYSTEM.TXT as an empty file, so a freshly installed disk had a
         * "system" file that could not be read. */
        static const char sys_txt[] =
            "CatOS system volume\r\n"
            "Installed by the CatOS setup panel.\r\n"
            "This disk is tagged as the boot resource disk: CatOS mounts it as /\r\n"
            "when the tag is found at boot.\r\n";
        fs_write_raw("/SYSTEM.TXT", sys_txt, sizeof(sys_txt) - 1);
    }
    /* Give the login directory something to show: a fresh install used to
     * drop you in an empty /home/user, which reads as "the volume is empty /
     * unusable" even when every app is present in /bin. */
    {
        static const char home_txt[] =
            "Welcome to CatOS.\r\n"
            "\r\n"
            "This is your home directory.  Things to try:\r\n"
            "  ls /        list the volume root (bin, etc, home, ...)\r\n"
            "  ls /bin     list the installed applications\r\n"
            "  run hello   start a bundled program\r\n"
            "  help        list every shell command\r\n"
            "  df          show volume size and free space\r\n";
        fs_write_raw("/home/user/README.TXT", home_txt, sizeof(home_txt) - 1);
    }

    st_pct = 100;
    st_busy = 0;
    st_done = 1;
    say("Installation complete.");
    say_sub(st_mark ? "Restart: the tagged disk becomes the system volume."
                    : "The disk is ready; no resource tag was written.");
    draw_frame();
}

/* ---- event loop ------------------------------------------------------ */
/* Advance / retreat one step.  CONFIRM is the point of no return: pressing
 * its right button runs the existing do_install() and then parks on the
 * progress panel. */
static void wizard_next(void) {
    if (st_step >= STEP_LAST) {
        st_step = STEP_INSTALL;
        do_install();
        st_step = st_done ? STEP_DONE : STEP_CONFIRM;
        return;
    }
    st_step++;
    st_focus = 1;
    if (st_step == STEP_DISK) {
        if (st_sel < st_top) st_top = st_sel;
        if (st_sel >= st_top + ROW_MAX) st_top = st_sel - ROW_MAX + 1;
    }
}

static void wizard_back(void) {
    if (st_step == STEP_WELCOME) { st_cancel = 1; return; }
    if (st_step >= STEP_INSTALL) return;     /* installing / done: no way back */
    st_step--;
    st_focus = 1;
}

static void click_at(int x, int y) {
    if (st_busy) return;

    /* navigation row */
    if (y >= 178 && y < 192) {
        if (x >= 8 && x < 84) { st_focus = 0; wizard_back(); return; }
        if (x >= IW - 84 && x < IW - 8) { st_focus = 1; wizard_next(); return; }
    }
    if (st_step == STEP_DISK) {
        if (y >= 42 && y < 42 + ROW_MAX * ROW_H && x >= 8 && x <= IW - 8) {
            int d = st_top + (y - 42) / ROW_H;
            if (d < block_disk_count()) st_sel = d;
        }
        return;
    }
    if (st_step == STEP_OPTIONS) {
        for (int i = 0; i < 3; i++) {
            int yy = 52 + i * 18;
            if (y >= yy - 4 && y < yy + 12 && x >= 6 && x <= IW - 6) {
                st_opt = i;
                if (i == 0) st_format = !st_format;
                else if (i == 1) st_mark = !st_mark;
                else st_apps = !st_apps;
                return;
            }
        }
    }
}

int install_run(void) {
    if (!gfx_enter_mode13h()) return -1;

    /* snapshot what the shell was doing */
    save_disk = block_cur_disk();
    fs_pwd(save_cwd, sizeof(save_cwd));

    mouse_init();
    for (int i = 0; i < 64; i++) if (kb_peekkey() <= 0) break;

    st_sel = save_disk >= 0 ? save_disk : 0;
    if (st_sel >= block_disk_count()) st_sel = 0;
    st_top = 0;
    st_busy = st_done = st_err = st_cancel = 0;
    st_pct = 0;
    st_step = STEP_WELCOME;
    st_focus = 1;
    st_opt = 0;
    say("Ready.");
    say_sub("");
    draw_frame();

    uint32_t t0 = proc_ticks();
    while (!st_cancel) {
        mouse_poll();
        int dirty = 0;

        if (mouse_left_just_pressed()) {
            click_at(mouse_x() / gfx_scale(), mouse_y() / gfx_scale());
            dirty = 1;
        }

        int k = kb_peekkey();
        if (k > 0) {
            dirty = 1;
            if (k == 27) {                            /* Esc = back one step */
                if (st_step >= STEP_INSTALL) { if (st_done) break; }
                else wizard_back();
            }
            else if (k == '\n' || k == '\r') {
                if (st_step >= STEP_INSTALL) { if (st_done) break; }
                else if (st_focus == 1) wizard_next();
                else                    wizard_back();
            }
            else if (k == KB_LEFT)  { st_focus = 0; }
            else if (k == KB_RIGHT) { st_focus = 1; }
            else if (k == KB_UP) {
                if (st_step == STEP_DISK)    { if (st_sel > 0) st_sel--; }
                else if (st_step == STEP_OPTIONS) { st_opt = (st_opt + 2) % 3; }
            }
            else if (k == KB_DOWN) {
                if (st_step == STEP_DISK)    { if (st_sel + 1 < block_disk_count()) st_sel++; }
                else if (st_step == STEP_OPTIONS) { st_opt = (st_opt + 1) % 3; }
            }
            else if (k == ' ') {
                if (st_step == STEP_OPTIONS) {
                    if (st_opt == 0)      st_format = !st_format;
                    else if (st_opt == 1) st_mark = !st_mark;
                    else                  st_apps = !st_apps;
                }
            }
            else if (k == 'f' || k == 'F') { st_format = !st_format; }
            else if (k == 'm' || k == 'M') { st_mark = !st_mark; }
            else if (k == 'a' || k == 'A') { st_apps = !st_apps; }
            /* keep the disk selection visible */
            if (st_sel < st_top) st_top = st_sel;
            if (st_sel >= st_top + ROW_MAX) st_top = st_sel - ROW_MAX + 1;
        }

        /* a click on a row also needs the scroll window adjusted */
        if (st_sel < st_top) st_top = st_sel;
        if (st_sel >= st_top + ROW_MAX) st_top = st_sel - ROW_MAX + 1;

        if (dirty) draw_frame();
        /* idle repaint keeps the pointer alive even without events */
        if (proc_ticks() - t0 > 5) { t0 = proc_ticks(); draw_frame(); }
    }

    /* restore the volume the shell was using */
    if (save_disk >= 0 && save_disk != block_cur_disk() && save_disk < block_disk_count())
        fs_switch_disk(save_disk);
    if (save_cwd[0] == '/' && save_cwd[1]) fs_chdir(save_cwd);

    /* Drain whatever the last keypress left in the buffer: without this the
     * first character typed at the shell gets eaten (the user sees
     * "unknown command: isk" after typing "disk"). */
    for (int i = 0; i < 64; i++) if (kb_peekkey() <= 0) break;

    gfx_restore_text();
    return st_done ? 0 : 1;
}

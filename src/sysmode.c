/* sysmode.c - live-CD versus installed-disk feature gating. */
#include "sysmode.h"
#include "block.h"
#include "fs.h"
#include "vga.h"
#include "klog.h"

static int mode = SYSMODE_LIVE;
static int probed;
static int hint_shown;

void sysmode_init(void) {
    mode = SYSMODE_LIVE;
    probed = 0;
    hint_shown = 0;
}

void sysmode_probe(void) {
    if (probed) return;
    probed = 1;

    if (!fs_fs_ready()) { mode = SYSMODE_LIVE; return; }
    if (block_is_ramdisk()) {
        /* The CD path formats a RAM disk: nothing survives a reboot, so
         * this is a live session even though /bin is fully populated. */
        mode = SYSMODE_LIVE;
        return;
    }
    /* A real disk with the installed system markers is a full system. */
    if (fs_resolve_file("/SYSTEM.TXT", 0, 0) == 0 ||
        fs_resolve_file("/bin/sh.ce", 0, 0) == 0) {
        mode = SYSMODE_INSTALLED;
    } else {
        mode = SYSMODE_LIVE;
    }
}

int sysmode_get(void) { return mode; }

const char *sysmode_name(void) {
    return mode == SYSMODE_INSTALLED ? "installed" : "live-cd";
}

int sysmode_full(const char *feature) {
    if (mode == SYSMODE_INSTALLED) return 1;
    vga_set_fg(VGA_YELLOW);
    vga_write("sysmode: ");
    vga_write(feature);
    vga_write(" needs durable storage\n");
    vga_set_fg(VGA_WHITE);
    if (!hint_shown) {
        vga_write("  This is a live session (RAM disk / no installed system).\n");
        vga_write("  Run 'install' to put CatOS on the hard disk, then reboot\n");
        vga_write("  from that disk to get the full system.\n");
        hint_shown = 1;
    }
    klog_add("SYSMODE", "live mode denied a durable feature");
    return 0;
}

void sysmode_banner(void) {
    vga_write("system: ");
    vga_write(sysmode_name());
    if (mode == SYSMODE_LIVE) {
        vga_write(" (advanced features need a disk install)");
    }
    vga_write("\n");
}

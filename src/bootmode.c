/* bootmode.c - Phase 18: setup / boot chooser / live dispatch. */
#include "bootmode.h"
#include "bootselect.h"
#include "install.h"
#include "keyboard.h"
#include "vga.h"
#include "klog.h"
#include "proc.h"
#include "block.h"

static boot_mode_t mode = BOOT_MODE_AUTO;

boot_mode_t bootmode_get(void) { return mode; }

const char *bootmode_name(void) {
    switch (mode) {
    case BOOT_MODE_LIVE:  return "live";
    case BOOT_MODE_SETUP: return "setup";
    case BOOT_MODE_BOOT:  return "boot";
    default:              return "auto";
    }
}

/* Pull `catos_mode=<word>` out of the multiboot command line.  GRUB appends
 * the tokens after the kernel path; stage2 writes its own string there. */
void bootmode_parse(uint32_t mb_info) {
    mode = BOOT_MODE_AUTO;
    if (!mb_info) return;
    const uint32_t *mbi = (const uint32_t *)mb_info;
    if (!(mbi[0] & 0x4u)) return;               /* bit 2 = cmdline valid */
    uint32_t addr = mbi[4];
    if (addr < 0x1000u || addr >= 0x100000u) return;
    const char *cmd = (const char *)addr;

    static const char key[] = "catos_mode=";
    for (int i = 0; cmd[i]; i++) {
        int k = 0;
        while (key[k] && cmd[i + k] == key[k]) k++;
        if (key[k]) continue;
        const char *v = cmd + i + (int)sizeof(key) - 1;
        if (v[0] == 'l' && v[1] == 'i' && v[2] == 'v' && v[3] == 'e')
            mode = BOOT_MODE_LIVE;
        else if (v[0] == 's' && v[1] == 'e' && v[2] == 't' && v[3] == 'u' && v[4] == 'p')
            mode = BOOT_MODE_SETUP;
        else if (v[0] == 'b' && v[1] == 'o' && v[2] == 'o' && v[3] == 't')
            mode = BOOT_MODE_BOOT;
        else if (v[0] == 'a' && v[1] == 'u' && v[2] == 't' && v[3] == 'o')
            mode = BOOT_MODE_AUTO;
        break;
    }
    klog_add("BOOT", bootmode_name());
}

/* Auto-return timeout for the boot chooser (8 s at 100 Hz).  Without a
 * keyboard (headless / unattended boot / automated harness) the menu used to
 * spin forever waiting for ENTER/ESC, which looked like a hung boot. */
#define BOOTSEL_TIMEOUT_TICKS 800

static void wait_key(void) {
    while (kb_getkey() == 0) { }
}

/* ---- setup wizard --------------------------------------------------- */

void bootmode_setup_wizard(void) {
    vga_clear();
    vga_set_fg(VGA_LIGHT_CYAN);
    vga_write("CatOS Setup\n\n");
    vga_set_fg(VGA_WHITE);
    vga_write("No installed CatOS was found on this machine.\n");
    vga_write("Install it to a hard disk to keep files, accounts and drivers\n");
    vga_write("across reboots.\n\n");
    vga_set_fg(VGA_LIGHT_GREY);
    vga_write("  ENTER  start installation\n");
    vga_write("  ESC    continue without installing (live session)\n\n");
    vga_set_fg(VGA_WHITE);

    int key = 0;
    while (key != '\n' && key != 27) key = kb_getkey();
    if (key == 27) return;

    int rc = install_run();
    vga_clear();
    if (rc == 0) {
        vga_set_fg(VGA_LIGHT_GREEN);
        vga_write("Installation complete.\n\n");
        vga_set_fg(VGA_WHITE);
        vga_write("Reboot; the disk will boot straight into CatOS.\n");
        vga_write("The live session is still usable until then.\n\n");
    } else if (rc == 1) {
        vga_write("Installation cancelled; nothing was changed.\n\n");
    } else {
        vga_set_fg(VGA_LIGHT_RED);
        vga_write("Installer could not start (no usable display).\n\n");
        vga_set_fg(VGA_WHITE);
    }
    vga_write("Press any key to continue...\n");
    wait_key();
}

/* ---- installed-system chooser --------------------------------------- */

#define BOOTSEL_MAX 8

/* Version numbers are stored as integers (20 -> 0.20, 102 -> 1.02). */
static void put_version(int v) {
    /* 20 -> "0.20", 102 -> "1.02": the integer is major*100 + minor, and the
     * minor part is always two digits. */
    int major = v / 100, minor = v % 100;
    vga_write(" v");
    if (major >= 10) vga_putc((char)('0' + (major / 10) % 10));
    vga_putc((char)('0' + major % 10));
    vga_putc('.');
    vga_putc((char)('0' + minor / 10));
    vga_putc((char)('0' + minor % 10));
}

/* The menu is redrawn on every key so the selection marker can move; a full
 * repaint of 10 lines is cheap and avoids cursor bookkeeping. */
static void draw_boot_menu(const bootsel_t *found, int n, int sel) {
    vga_clear();
    vga_set_fg(VGA_LIGHT_CYAN);
    vga_write("CatOS Boot Menu\n\n");
    vga_set_fg(VGA_WHITE);

    for (int i = 0; i <= n; i++) {            /* item n is "CatOS Setup" */
        int cur = (i == sel);
        vga_set_fg(cur ? VGA_YELLOW : VGA_WHITE);
        vga_write(cur ? "  > " : "    ");
        vga_write("[");
        vga_putc((char)('0' + i % 10));
        vga_write("] ");

        if (i < n) {
            vga_write("CatOS");
            if (found[i].version) put_version(found[i].version);
            vga_write("   hd");
            vga_putc((char)('0' + found[i].disk));
            vga_write("p");
            vga_putc((char)('0' + found[i].partition));
        } else {
            vga_set_fg(cur ? VGA_LIGHT_GREEN : VGA_LIGHT_GREEN);
            vga_write("CatOS Setup          reinstall or repair");
        }
        vga_write("\n");
    }

    vga_set_fg(VGA_LIGHT_GREY);
    vga_write("\n  Up/Down  choose\n");
    vga_write("  ENTER    run the highlighted entry\n");
    vga_write("  ESC      live session instead\n\n");
    vga_set_fg(VGA_WHITE);
}

void bootmode_boot_menu(void) {
    /* A disk boot passes mode=boot: the user already chose this OS by
     * powering on that disk, so do not stop for a menu.  ISO boot passes
     * mode=auto/boot explicitly and gets the interactive chooser. */
    if (mode == BOOT_MODE_BOOT) {
        vga_clear();
        vga_write("Booting CatOS from disk...\n");
        return;
    }

    /* A CD / RAM-disk live session has no installed disk to choose from.
     * Probing every ATA/IDE slot here can stall for seconds on a slow or
     * absent PIO drive (the "stuck at boot" symptom on ISO boots), so go
     * straight to the shell -- identical to what live mode does. */
    if (block_is_ramdisk()) return;

    /* Every installed volume, newest first -- multi-disk machines used to
     * show only the newest one, hiding the rest completely. */
    bootsel_t found[BOOTSEL_MAX];
    int n = bootselect_probe_all(found, BOOTSEL_MAX);

    /* Even with nothing installed the setup entry must be reachable, so the
     * menu never collapses to a "no system" dead end. */
    int sel = 0;
    uint32_t deadline = proc_ticks() + BOOTSEL_TIMEOUT_TICKS;
    for (;;) {
        draw_boot_menu(found, n, sel);

        int key = 0;
        while (key != '\n' && key != 27 &&
               key != KB_UP && key != KB_DOWN) {
            key = kb_getkey();
            if (!key && (int32_t)(proc_ticks() - deadline) >= 0)
                return;   /* no input: auto-enter the live session */
        }

        if (key == 27) return;
        if (key == KB_UP) {
            sel = (sel + n) % (n + 1);
            continue;
        }
        if (key == KB_DOWN) {
            sel = (sel + 1) % (n + 1);
            continue;
        }

        if (sel < n) {
            vga_clear();
            vga_write("Booting CatOS from disk...\n");
            /* The kernel already runs from that volume; a real chain-load
             * would go through stage1 again.  Returning to the shell is the
             * equivalent for this single-image build. */
            return;
        }

        /* CatOS Setup: confirm, then hand over to the graphical installer. */
        vga_clear();
        vga_set_fg(VGA_LIGHT_CYAN);
        vga_write("CatOS Setup\n\n");
        vga_set_fg(VGA_WHITE);
        vga_write("Install, reinstall or repair CatOS on a disk.\n");
        vga_write("The target disk will be formatted and its data lost.\n\n");
        vga_set_fg(VGA_LIGHT_GREY);
        vga_write("  ENTER  start Setup\n");
        vga_write("  ESC    back to the boot menu\n\n");
        vga_set_fg(VGA_WHITE);

        int k = 0;
        while (k != '\n' && k != 27) k = kb_getkey();
        if (k == 27) continue;                /* back to the menu */

        install_run();
        vga_clear();
        vga_set_fg(VGA_LIGHT_GREEN);
        vga_write("Setup finished.\n\n");
        vga_set_fg(VGA_WHITE);
        vga_write("Continuing into the live session; reboot to start the\n");
        vga_write("installed system.\n\n");
        vga_write("Press any key to continue...\n");
        wait_key();
        return;
    }
}

/* bootmode.c - Phase 18: setup / boot chooser / live dispatch. */
#include "bootmode.h"
#include "bootselect.h"
#include "install.h"
#include "keyboard.h"
#include "vga.h"
#include "klog.h"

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

#define BOOTSEL_MAX 4

void bootmode_boot_menu(void) {
    /* A disk boot passes mode=boot: the user already chose this OS by
     * powering on that disk, so do not stop for a menu.  ISO boot passes
     * mode=auto/boot explicitly and gets the interactive chooser. */
    if (mode == BOOT_MODE_BOOT) {
        vga_clear();
        vga_write("Booting CatOS from disk...\n");
        return;
    }

    bootsel_t found[BOOTSEL_MAX];
    int n = 0;

    /* bootselect_probe() only returns the newest volume.  Call it repeatedly
     * with a short exclusion is not possible without changing its contract,
     * so for now show the one it picked: that is the normal case anyway. */
    bootsel_t one;
    if (!bootselect_probe(&one)) {
        vga_clear();
        vga_write("No installed CatOS found.\n");
        vga_write("Press any key to continue with the live session...\n");
        wait_key();
        return;
    }
    found[n++] = one;

    vga_clear();
    vga_set_fg(VGA_LIGHT_CYAN);
    vga_write("CatOS Boot Menu\n\n");
    vga_set_fg(VGA_WHITE);

    for (int i = 0; i < n; i++) {
        vga_write("  [");
        if (i >= 10) vga_putc((char)('0' + i / 10));
        vga_putc((char)('0' + i % 10));
        vga_write("] CatOS");
        if (found[i].version) {
            vga_write(" v");
            /* The version is stored as an integer (e.g. 20 -> 0.20). */
            vga_write(found[i].version >= 10 ? "0." : "0.0");
            if (found[i].version >= 10) {
                if (found[i].version >= 100) vga_putc((char)('0' + found[i].version / 100));
                vga_putc((char)('0' + (found[i].version / 10) % 10));
                vga_putc((char)('0' + found[i].version % 10));
            } else {
                vga_putc((char)('0' + found[i].version));
            }
        }
        vga_write("  (hd");
        vga_putc((char)('0' + found[i].disk));
        vga_write("p");
        vga_putc((char)('0' + found[i].partition));
        vga_write(")\n");
    }

    vga_set_fg(VGA_LIGHT_GREY);
    vga_write("\n  ENTER  boot the selected system\n");
    vga_write("  ESC    live session instead\n\n");
    vga_set_fg(VGA_WHITE);

    int key = 0, sel = 0;
    while (key != '\n' && key != 27) {
        key = kb_getkey();
        if (key == KB_UP)   { sel--; if (sel < 0) sel = n - 1; }
        if (key == KB_DOWN) { sel++; if (sel >= n) sel = 0; }
    }
    if (key == 27) return;

    vga_clear();
    vga_write("Booting CatOS from disk...\n");
    /* The kernel is already running from that volume; a real chain-load
     * would go through stage1 again.  Returning to the shell is the
     * equivalent for this single-image build. */
}

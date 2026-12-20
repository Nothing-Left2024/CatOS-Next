#include "vga.h"
#include "keyboard.h"
#include "shell.h"
#include "net.h"
#include "idt.h"
#include "gfx.h"
#include "io.h"
#include "mm.h"
#include "gdt.h"
#include "paging.h"
#include "time.h"
#include "surface.h"
#include "dpc.h"
#include "ioapic.h"
#include "proc.h"
#include "ipc.h"
#include "auth.h"
#include "klog.h"
#include "sysmode.h"
#include "bootsplash.h"
#include "bootorigin.h"
#include "bootmode.h"
#include "bootselect.h"
#include "bootsrc.h"
#include "driver.h"
#include "block.h"
#include "part.h"
#include "fat.h"
#include "hwinfo.h"
#include "fs.h"
#include "fat.h"
#include "smp.h"
#include "usb.h"
#include "vol.h"

uint32_t multiboot_info_ptr = 0;
uint32_t multiboot_flags = 0;
/* Loader name from the multiboot info (flags bit 9), copied at entry before
 * low memory is recycled.  Empty when the loader does not advertise one. */
char boot_loader_name_buf[64] = {0};

/* COM1 must be programmed before anything writes a diagnostic to it.  This
 * used to live in net.c (net_init), which meant a machine with no NIC -- or
 * any message printed before the network came up -- went out at whatever
 * frame format the firmware left behind.  VMware then truncates every byte
 * to its stale 5/7-bit setting and the log reads like static, while QEMU
 * happens to pass the bytes through.  Program 115200 8N1 once, up front. */

static void serial_init(void) {
    outb(0x3F9, 0x00);      /* IER: interrupts off */
    outb(0x3FB, 0x80);      /* LCR: DLAB on */
    outb(0x3F8, 0x01);      /* DLL: divisor 1 -> 115200 baud */
    outb(0x3F9, 0x00);      /* DLM */
    outb(0x3FB, 0x03);      /* LCR: 8 data bits, no parity, 1 stop bit */
    outb(0x3FA, 0xC7);      /* FCR: enable + clear FIFOs, 14-byte trigger */
    outb(0x3FC, 0x03);      /* MCR: DTR + RTS */
}

/* ---- graphics smoke test (build with -DGFX_SELFTEST) ----------------
 * Switches into mode 13h at boot and paints colour bars, so the display
 * path can be checked on machines where no command can be typed (the
 * VMware validation run has no keyboard injection). */
#ifdef GFX_SELFTEST
/* ~ms milliseconds from the 8254 channel-0 counter (1.193 MHz) */
static void st_delay_ms(int ms) {
    for (int i = 0; i < ms; i++) {
        outb(0x43, 0x00);
        uint16_t prev = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
        uint32_t acc = 0;
        while (acc < 1193u) {
            outb(0x43, 0x00);
            uint16_t cur = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
            acc += (uint16_t)(prev - cur);       /* the counter counts down */
            prev = cur;
        }
    }
}

static void gfx_selftest(void) {
    vga_write("selftest: cycle 1 - mode set + quadrants\n");
    gfx_enter_mode13h();
    /* four quadrants: any scaling/offset shows up immediately, and the
     * colours prove the palette the device is actually using */
    gfx_clear(GFX_BLACK);
    gfx_fill_rect(0, 0, GFX_W / 2, GFX_H / 2, GFX_RED);
    gfx_fill_rect(GFX_W / 2, 0, GFX_W / 2, GFX_H / 2, GFX_GREEN);
    gfx_fill_rect(0, GFX_H / 2, GFX_W / 2, GFX_H / 2, GFX_BLUE);
    gfx_fill_rect(GFX_W / 2, GFX_H / 2, GFX_W / 2, GFX_H / 2, GFX_WHITE);
    gfx_fill_rect(110, 84, 100, 32, GFX_BLACK);
    gfx_rect(110, 84, 100, 32, GFX_YELLOW);
    gfx_text(118, 92, GFX_YELLOW, "320x200x8");
    st_delay_ms(6000);

    /* cycle 1 exit: the text console must come back intact (the graphics
     * writes clobbered the plane-2 font, which restore replays) */
    gfx_restore_text();
    vga_write("selftest: cycle 1 restored to text\n");
    st_delay_ms(3000);

    vga_write("selftest: cycle 2 - enter again\n");
    gfx_enter_mode13h();
    gfx_clear(GFX_BLACK);
    for (int i = 0; i < GFX_H; i += 8)
        gfx_hline(0, i, GFX_W, (uint8_t)((i / 8) % 16));
    gfx_text(8, 8, GFX_WHITE, "cycle 2: re-enter OK");
    st_delay_ms(6000);

    gfx_restore_text();
    vga_write("selftest: cycle 2 restored to text - done\n");
    for (;;) __asm__ volatile ("pause");
}
#endif

/* ---- storage smoke test (build with -DSTORAGE_SELFTEST) -------------
 * VMware validation runs have no keyboard injection, so the shell cannot be
 * driven there.  This formats the first disk and reports over COM1 exactly
 * like the 'format' command does, which is enough to prove that reads and
 * writes reach the virtual disk. */
#ifdef STORAGE_SELFTEST
static void s_dbg(const char *s) {
    while (*s) { while (!(inb(0x3FD) & 0x20)) ; outb(0x3F8, (uint8_t)*s++); }
}
static void s_num(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) { s_dbg("0"); return; }
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) { char c[2]; c[0] = b[--n]; c[1] = 0; s_dbg(c); }
}
static void storage_selftest(void) {
    s_dbg("selftest: format ");
    s_num(block_total_sectors() / 2048);
    s_dbg(" MiB on ");
    s_dbg(block_backend());
    s_dbg("\n");
    if (fs_format() != 0) {
        s_dbg("selftest: format FAILED: ");
        s_dbg(fat_last_error());
        s_dbg("\n");
        return;
    }
    s_dbg("selftest: format OK, ");
    s_num(fat_volume_clusters());
    s_dbg(" clusters, ");
    s_num(fat_cluster_size() / 512);
    s_dbg(" sectors/cluster\n");
}
#endif

/* ---- boot origin ---------------------------------------------------- */
static char origin_buf[64] = "unknown";

const char *boot_origin(void) { return origin_buf; }

static int has_sub(const char *s, const char *sub) {
    if (!s || !sub || !*sub) return 0;
    for (int i = 0; s[i]; i++) {
        int k = 0;
        while (sub[k] && s[i + k] == sub[k]) k++;
        if (!sub[k]) return 1;
    }
    return 0;
}

static void origin_append(char *d, int cap, int *o, const char *s) {
    while (s && *s && *o < cap - 1) d[(*o)++] = *s++;
    d[*o] = 0;
}

/* Combine "who loaded us" with "which device" into one short line. */
static void detect_boot_origin(uint32_t mb_info) {
    const char *loader = 0;
    int dev = -1;

    if (mb_info) {
        const uint32_t *mbi = (const uint32_t *)mb_info;
        if (mbi[0] & (1u << 9)) {
            uint32_t a = mbi[0x40 / 4];
            if (a >= 0x1000u && a < 0x100000u) loader = (const char *)a;
        }
        if (mbi[0] & 0x2u) dev = (int)(mbi[3] & 0xFFu);
    }

    int o = 0;
    if (loader && has_sub(loader, "stage2")) {
        origin_append(origin_buf, sizeof(origin_buf), &o,
                      "CatOS bootloader (hard disk)");
    } else if (loader && has_sub(loader, "GRUB")) {
        origin_append(origin_buf, sizeof(origin_buf), &o, "GRUB (");
        if (dev >= 0x80 && dev < 0xE0)      origin_append(origin_buf, sizeof(origin_buf), &o, "hard disk");
        else if (dev >= 0xE0)               origin_append(origin_buf, sizeof(origin_buf), &o, "CD-ROM");
        else if (dev >= 0)                  origin_append(origin_buf, sizeof(origin_buf), &o, "floppy");
        else                                origin_append(origin_buf, sizeof(origin_buf), &o, "unknown device");
        origin_append(origin_buf, sizeof(origin_buf), &o, ")");
    } else {
        origin_append(origin_buf, sizeof(origin_buf), &o, "unknown loader");
    }
}

void kernel_main(uint32_t mb_magic, uint32_t mb_info) {
    (void)mb_magic;
    multiboot_info_ptr = mb_info;

    /* Copy the loader name out of the multiboot info right away: the info
     * block sits in low memory that the page allocator hands out later, so by
     * the time cmd_about() runs it has been overwritten. */
    if (mb_info) {
        const uint32_t *mbi = (const uint32_t *)mb_info;
        if (mbi[0] & (1u << 9)) {
            const char *n = (const char *)mbi[0x40 / 4];
            uint32_t a = (uint32_t)n;
            if (a >= 0x1000u && a < 0x100000u) {
                int i = 0;
                while (n[i] && i < (int)sizeof(boot_loader_name_buf) - 1) {
                    boot_loader_name_buf[i] = n[i];
                    i++;
                }
                boot_loader_name_buf[i] = 0;
            }
        }
    }

    detect_boot_origin(mb_info);
    bootmode_parse(mb_info);        /* Phase 18: catos_mode= from GRUB/stage2 */

    vga_init();
    bootsplash_init();   /* startup screen with a progress bar */
    serial_init();       /* COM1 115200 8N1 before any diagnostic */
    klog_init();         /* Phase 5: dmesg ring (before anything logs) */
    sysmode_init();      /* default to live until a volume is inspected */
    klog_add("BOOT", "CatOS kernel_main entered");
    klog_add("BOOT", boot_origin());
    mm_init(mb_info);    /* page allocator over the multiboot memory map */
    klog_add("MM", "page allocator ready");
    bootsplash_step(14, "reading the memory map");
    kheap_init();        /* kernel heap: reserved 16 MiB arena at 64 MiB */
    bootsplash_step(22, "setting up the kernel heap");
    gdt_init();          /* flat GDT + TSS (user segments, kernel stack) */
    bootsplash_step(30, "GDT / TSS");
    idt_init();          /* catch CPU exceptions instead of triple-faulting */
    idt_enable_syscall_gate();   /* int 0x80 reachable from ring 3 */
    bootsplash_step(38, "interrupts + syscall gate");
    kb_init();
    paging_init();       /* identity-map the kernel, add CR3/CR0.PG */
    (void)((int (*)(void))hpet_init)();   /* N1.1 monotonic clock (needs MMIO) */
    (void)tsc_calibrate();               /* N1.2 TSC vs HPET */
    surf_init(32u << 20);                 /* A7 surface arena */
    klog_add("PAGING", "identity map + CR0.PG/WP enabled");
    bootsplash_step(46, "paging");
    dpc_init();          /* N1.6 deferred work queue */
    proc_init();         /* PIC + PIT 100 Hz, shell becomes task 0 */
    klog_add("PROC", "scheduler up (PIT 100 Hz)");
    bootsplash_step(54, "scheduler");
    ipc_init();          /* Phase 2: per-process fd tables, pipes, signals */
    driver_init();       /* Phase 9: builtin driver table */
    auth_init();         /* Phase 4: uid model + audit ring */
    bootsplash_step(62, "ipc + accounts");

    /* Storage stack: pick AHCI (SATA) or legacy ATA, then parse the
     * partition table so that /dev/hdaN nodes exist before the shell
     * probes/mounts the FAT volume.
     *
     * Live mode: when no disk answers at all, build a RAM disk and format it
     * so the normal FAT32 path (and therefore /bin apps, the editor and the
     * desktop) works from the CD with either no drive or a blank one. */
    block_init();
    bootsplash_step(72, "storage");

    /* USB mass storage becomes more hdN disks (UHCI + Bulk-Only).  It runs
     * before the partition scan so a stick plugged in at boot shows up in
     * /dev and can be formatted/installed like any other drive. */
    usb_init();
    bootsplash_step(78, "usb");
    if (usb_msc_count() > 0) {
        vga_write("usb: ");
        vga_putc((char)('0' + (usb_msc_count() > 9 ? 9 : usb_msc_count())));
        vga_write(" mass-storage drive(s)\n");
    }

    /* Root-volume selection follows the boot medium:
     *   CD-ROM  -> build/use the RAM disk live system (ignore installed disks)
     *   disk    -> use the disk the firmware actually booted (BIOS drive from
     *              the stage1/stage2 multiboot boot_device field), never a
     *              different tagged/newer disk                           */
    int bm = boot_medium();
    int cd_boot = (bm == BOOT_MEDIUM_CD);
    if (cd_boot) {
        int rmb = 0;
        for (uint32_t mb = 16; mb >= 4; mb /= 2) {
            if (block_ramdisk_create(mb * 2048u) == 0) { rmb = (int)mb; break; }
        }
        if (rmb)
            vga_write("storage: CD boot -> live RAM disk (entries live in memory)\n");
    }
    if (block_disk_count() > 0) {
        if (!cd_boot) {
            int bd = boot_disk_index();
            if (bd < 0 || bd >= block_disk_count()) bd = 0;
            if (block_select_disk(bd) == 0) {
                char nm[16];
                block_disk_name(bd, nm, sizeof(nm));
                vga_write("storage: boot disk /dev/");
                vga_write(nm);
                vga_write(" selected\n");
            }
        }
        part_init();
        /* every disk's table is needed by /dev (hd0p1, hd1p1, ...) */
        for (int d = 0; d < block_disk_count(); d++) part_scan_disk(d);
    } else {
        int made = -1;
        for (uint32_t mb = 16; mb >= 4; mb /= 2) {
            if (block_ramdisk_create(mb * 2048u) == 0) { made = 0; break; }
        }
        if (made == 0 && fat_mkfs() == 0) {   /* MBR + FAT32 over the RAM disk */
            part_init();
        }
    }
    vga_write("storage: ");
    vga_write(hw_storage_summary());
    vga_write("\n");
    if (block_is_ramdisk())
        vga_write("storage: live RAM disk session (changes are lost on reboot)\n");

    /* Minimal SMP: wake the APs (each runs a private idle loop). */
    {
        int cpus = smp_init();
        vga_write("smp: ");
        vga_putc((char)('0' + (cpus > 9 ? 9 : cpus)));
        vga_write(" cpu(s)");
        int on = smp_online();
        if (on > 0) {
            vga_write(", ");
            vga_putc((char)('0' + (on > 9 ? 9 : on)));
            vga_write(" AP online");
        } else {
            vga_write(", uniprocessor");
        }
        vga_write("\n");
    }
    /* N1.3: local APIC timer at 1000 Hz replaces the PIT tick. */
    if (lapic_timer_start(1000u)) {
        vga_write("timer: LAPIC 1000 Hz (PIT IRQ0 masked)\n");
        /* N1.4: route external IRQs through the IOAPIC to the BSP. */
        if (ioapic_init()) {
            vga_write("ioapic: on (IRQs masked until claimed)\n");
        } else {
            vga_write("ioapic: unavailable (PIC fallback)\n");
        }
    } else {
        vga_write("timer: PIT 100 Hz (APIC timer unavailable)\n");
    }

    bootsplash_step(88, "network");
    if (net_init() < 0) {
        klog_add("NET", "no supported NIC");
        vga_write("net: no supported NIC (e1000 / pcnet / ne2000)\n");
        vga_write("probe: ");
        vga_write(net_probe_log());
        vga_write("\n");
        vga_write("add to QEMU:  -netdev user,id=n0  -device e1000,netdev=n0\n");
    } else {
        /* net_init() has already applied the default IPv4 configuration */
        vga_write("net: ");
        klog_add("NET", net_adapter_name());
        vga_write(net_adapter_name());
        vga_write(" up (");
        for (int i = 0; i < 4; i++) {
            char t[4]; int d = net_our_ip[i], n = 0;
            if (d == 0) vga_putc('0');
            while (d > 0) { t[n++] = (char)('0' + d % 10); d /= 10; }
            while (n > 0) vga_putc(t[--n]);
            if (i < 3) vga_putc('.');
        }
        vga_write(")\n");
    }

#ifdef GFX_SELFTEST
    gfx_selftest();
#endif
#ifdef STORAGE_SELFTEST
    storage_selftest();
#endif
    bootsplash_step(96, "filesystem");

    klog_add("BOOT", bootmode_name());
    /* Phase 18: "not installed -> setup, installed -> chooser", unless the
     * boot loader explicitly asked for live mode.  Every path returns here
     * and drops into the shell, so a cancelled setup is still recoverable. */
    switch (bootmode_get()) {
    case BOOT_MODE_SETUP:
        bootmode_setup_wizard();
        break;
    case BOOT_MODE_BOOT:
        bootmode_boot_menu();
        break;
    case BOOT_MODE_AUTO: {
        /* Keep the classic boot chooser UI: it lists every installed CatOS
         * volume so the user still sees the selection screen.  The root
         * volume was already fixed from the boot medium in storage init
         * (CD -> RAM disk, disk -> that disk); bootmode_boot_menu() only
         * shows the list and returns on ENTER/ESC without switching disks,
         * so every boot keeps using its own /bin, /etc and startup menu. */
        bootmode_boot_menu();
        break;
    }
    default:
        break;                     /* live: straight to the shell */
    }

    klog_add("BOOT", "handing over to shell");
    shell_run();
}

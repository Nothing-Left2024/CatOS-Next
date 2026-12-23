#include "shell.h"
#include "vga.h"
#include "keyboard.h"
#include "rtc.h"
#include "io.h"
#include "fs.h"
#include "ata.h"
#include "fat.h"
#include "ce.h"
#include "net.h"
#include "mm.h"
#include "proc.h"
#include "vfs.h"
#include "iso.h"
#include "gfx.h"
#include "cde.h"
#include "block.h"
#include "ahci.h"
#include "part.h"
#include "hwinfo.h"
#include "smp.h"
#include "bsod.h"
#include "usb.h"
#include "vol.h"
#include "install.h"
#include "sync.h"
#include "ipc.h"
#include "auth.h"
#include "klog.h"
#include "fsck.h"
#include "journal.h"
#include "recovery.h"
#include "sysmode.h"
#include "bootsplash.h"
#include "bootselect.h"
#include "bootsrc.h"
#include "bootorigin.h"
#include "driver.h"
#include "perm.h"
#include "version.h"
#include "time.h"
#include "idt.h"
#include "ioapic.h"
#include "longmode.h"
#include "lm64.h"
#include "elf64.h"

/* ---------- tiny libc ---------- */
static void dbg(const char *s) {
    while (*s) { while (!(inb(0x3F8 + 5) & 0x20)) ; outb(0x3F8, (uint8_t)*s); s++; }
}

static int strcmp_(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static void itoa(int v, char *out, int width) {
    char tmp[12]; int i = 0, neg = 0;
    if (v < 0) { neg = 1; v = -v; }
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = '0' + (v % 10); v /= 10; }
    while (i < width) tmp[i++] = '0';
    if (neg) tmp[i++] = '-';
    int j = 0; while (i > 0) out[j++] = tmp[--i];
    out[j] = 0;
}

static void print_int(int v) {
    char b[12]; itoa(v, b, 0); vga_write(b);
}
static void print_hex(uint32_t v) {
    char b[10]; int i = 0;
    if (v == 0) { vga_write("0"); return; }
    while (v > 0) { b[i++] = "0123456789ABCDEF"[v & 0xF]; v >>= 4; }
    while (i > 0) { char c = b[--i]; vga_putc(c); }
}
static void print_pad(int v, int w) {
    char b[12]; itoa(v, b, w); vga_write(b);
}
/* right-aligned decimal with space padding (df) */
static void pad_num(uint32_t v, int width) {
    char b[12]; int n = 0;
    if (v == 0) b[n++] = '0';
    while (v > 0) { b[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = n; i < width; i++) vga_putc(' ');
    while (n > 0) vga_putc(b[--n]);
}

/* ---------- multiboot info ---------- */
extern uint32_t multiboot_info_ptr;

typedef struct {
    uint32_t flags;
    uint32_t mem_lower, mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
} multiboot_info_t;

static multiboot_info_t *mbi;

/* ---------- commands ---------- */

/* One table drives both the summary and `help CMD`, so the two can never
 * drift apart again.  Groups are printed in table order. */
typedef struct {
    const char *name;       /* command + arguments, shown padded */
    const char *desc;
    uint8_t     group;      /* 1 system, 2 files, 3 programs, 4 desktop, 5 net */
} help_cmd_t;

static const help_cmd_t help_cmds[] = {
    { "help [CMD]",      "show commands, or details for one command",   1 },
    { "clear",           "clear the screen",                            1 },
    { "echo TEXT",       "print TEXT back",                             1 },
    { "about",           "system banner",                               1 },
    { "uname",           "OS name, version and build stamp",            1 },
    { "clock [-t]",      "monotonic clock; -t compares TSC against HPET", 1 },
    { "date",            "show the RTC date/time",                      1 },
    { "mem",             "RAM size, page frames, kernel heap",          1 },
    { "disk",            "block backend + MBR/GPT partition table",     1 },
    { "usb",             "USB controllers, mass-storage drives, rescan", 1 },
    { "hwinfo",          "CPU, RAM, SATA ports, PCI, NIC (alias: hw)",  1 },
    { "cpu",             "CPUs detected, per-CPU ticks and IPI counts",  1 },
    { "lmtest",          "x86-64 long mode probe + 32<->64 round-trip",  1 },
    { "lm64test",        "64-bit ring-3 user mode + syscall write/exit", 1 },
    { "run64",           "run a static x86-64 ELF64 in 64-bit ring-3",   1 },
    { "smptest",         "N2 AP job / timer / IPI / TLB shootdown test", 1 },
    { "memtest",         "allocator self test",                         1 },
    { "pagesweep",       "map/unmap every page frame once",             1 },
    { "synctest",        "mutex/spinlock/lockdep self test (Phase 1)",   1 },
    { "iptest",          "fd table / pipe / signal self test (Phase 2)", 1 },
    { "whoami",          "show current uid/gid (Phase 4)",                1 },
    { "dmesg [-p]",      "kernel log (Phase 5); -p = previous boot",      1 },
    { "fsck",            "read-only FAT32 consistency check (Phase 5)",   1 },
    { "journal",         "metadata journal status (Phase 5d)",            1 },
    { "nettcp",          "TCP connection table (4 slots, Phase 6b)",      1 },
    { "version",         "kernel version + installed volume version",     1 },
    { "apiprobe",        "dump the CE API table tail (debug)",           1 },
    { "threads",         "user thread count per process (Phase 10)",    1 },
    { "rtxtest",         "TCP retransmission timer self-check",          1 },
    { "chmod PATH MODE", "set file permissions (owner or root)",         1 },
    { "chown PATH USER", "set file owner (root)",                        1 },
    { "perms",           "list explicit file permissions (Phase 12)",    1 },
    { "drivers",         "list builtin and installed drivers (Phase 9)",  1 },
    { "drvload FILE.ce", "install/run a user driver",                     1 },
    { "drvunload NAME",  "remove a user driver (root)",                   1 },
    { "drvinstall FILE",  "install a driver to load at boot (root)",      1 },
    { "drvuninstall NAME", "drop a driver from the boot list (root)",     1 },
    { "drvconf",         "list drivers installed for boot",              1 },
    { "irqtest",         "fire IRQ1 to test driver interrupt delivery",   1 },
    { "irqstat",         "show IRQ owners and pending counts",            1 },
    { "theme",           "list or switch the window theme",               1 },
    { "export N=V",      "set an environment variable (PATH, HOME, ...)",  1 },
    { "env",            "list environment variables",                    1 },
    { "deskadd L PROG", "add a desktop icon (PROG = @fm or /bin/app.ce)", 1 },
    { "desklist",       "list the desktop icons",                        1 },
    { "deskdel LABEL",  "remove a desktop icon",                         1 },
    { "jtest",           "stage an uncommitted txn then reboot (root)",   1 },
    { "users",           "list accounts (persistent /etc/passwd)",        1 },
    { "useradd N [PW]",  "create an account + /home/N (root)",            1 },
    { "userdel N",       "delete an account (root)",                      1 },
    { "passwd N PW",     "set a password (self or root)",                 1 },
    { "login USER [PW]", "switch identity (login user, root via password)",1 },
    { "su USER",         "switch user (root only)",                       1 },
    { "audit",           "dump the security audit ring",                  1 },
    { "ps",              "list processes (pid, state, pages)",          1 },
    { "kill PID",        "terminate a background process",              1 },
    { "color NUM",       "set the text colour (0-15)",                  1 },
    { "reboot",          "warm reboot",                                 1 },
    { "shutdown",        "power off the machine (alias: poweroff)",     1 },
    { "hang",            "halt the CPU",                                1 },
    { "bsod",            "blue screen (kernel panic demo)",              1 },

    { "ls [PATH]",       "list a directory (alias: dir)",                2 },
    { "cd [PATH]",       "change directory (bare 'cd' goes to /)",      2 },
    { "pwd",             "print the current directory",                 2 },
    { "mkdir PATH",      "create a directory",                          2 },
    { "touch FILE",      "create an empty file",                        2 },
    { "cat FILE",        "print a file",                                2 },
    { "cp SRC DST",      "copy a file (DST may be a directory)",        2 },
    { "mv SRC DST",      "move / rename a file",                        2 },
    { "rm [-r] PATH",    "remove files, or a tree with -r",             2 },
    { "df",              "FAT32 volume usage",                          2 },
    { "edit FILE",       "editor (^O save, ^X exit, ^Q quit without saving)", 2 },
    { "mount",           "mount the boot CD at /cd",                    2 },
    { "mount N",         "switch the FAT32 volume to /dev/<disk>pN",     2 },
    { "umount",          "unmount /cd",                                 2 },
    { "format [DISK]",   "choose a disk, erase it, rebuild FAT32",       2 },
    { "install",         "graphical panel: install CatOS to a disk",     2 },

    { "run FILE.ce",     "run a CE app, ring 3 (isolated)",             3 },
    { "which NAME",      "resolve a CE program: cwd -> PATH -> /bin",   1 },
    { "spawn FILE.ce",   "start a CE app in the background",            3 },
    { "fault",           "deliberate page fault (crash reporter test)", 3 },

    { "desktop",         "Win95-style desktop: icons, Start, apps",     4 },
    { "win_demo",        "three overlapping windows: drag/close",       4 },
    { "gfxtest",         "colour bars + active video mode",             4 },

    { "ifconfig [IP GW [DNS]]", "show or set the IPv4 configuration",   5 },
    { "nettest",         "NIC self test: ARP + ICMP + DNS",             5 },
    { "ping IP",         "ICMP echo (3 tries)",                         5 },
    { "dns NAME",        "resolve a hostname",                          5 },
    { "curl URL",        "HTTP GET http://IP[:port]/path",              5 },
    { "udp IP PORT TEXT","send one UDP datagram, wait for a reply",     5 },
    { "socktest HOST [PORT]", "TCP socket API smoke test",              5 },
    { "netdiag",         "dump NIC driver state (PCI/CSR/desc)",        5 },
};

static const char *help_group_name(int g) {
    switch (g) {
    case 1: return "System";
    case 2: return "Files";
    case 3: return "Programs";
    case 4: return "Desktop / graphics";
    case 5: return "Network";
    default: return "Other";
    }
}

static int help_width(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* exact match on the command word ("ls", not "ls /bin") */
static int help_match(const char *entry, const char *want) {
    int i = 0;
    while (entry[i] && want[i] && entry[i] == want[i]) { i++; }
    if (want[i]) return 0;
    return entry[i] == 0 || entry[i] == ' ';
}

static void cmd_help(const char *arg) {
    /* bare 'help' -> grouped overview */
    if (!arg || !*arg) {
        vga_set_fg(VGA_LIGHT_CYAN);
        vga_write("CatOS 0.13 shell commands\n");
        vga_set_fg(VGA_DARK_GREY);
        vga_write("Type 'help CMD' for one command; long output pages with any key.\n");

        int last = 0;
        for (unsigned i = 0; i < sizeof(help_cmds) / sizeof(help_cmds[0]); i++) {
            const help_cmd_t *c = &help_cmds[i];
            if (c->group != last) {
                last = c->group;
                vga_set_fg(VGA_LIGHT_GREEN);
                vga_write("\n ");
                vga_write(help_group_name(c->group));
                vga_write("\n");
            }
            int w = help_width(c->name);
            vga_set_fg(VGA_YELLOW);
            vga_write("  ");
            vga_write(c->name);
            vga_set_fg(VGA_DARK_GREY);
            for (int k = w; k < 23; k++) vga_putc(' ');
            vga_set_fg(VGA_LIGHT_GREY);
            vga_write(c->desc);
            vga_write("\n");
        }
        vga_set_fg(VGA_LIGHT_GREY);
        return;
    }

    /* 'help CMD' -> usage for that command */
    for (unsigned i = 0; i < sizeof(help_cmds) / sizeof(help_cmds[0]); i++) {
        const help_cmd_t *c = &help_cmds[i];
        if (!help_match(c->name, arg)) continue;
        vga_set_fg(VGA_LIGHT_GREEN);
        vga_write("usage: ");
        vga_set_fg(VGA_YELLOW);
        vga_write(c->name);
        vga_write("\n");
        vga_set_fg(VGA_LIGHT_GREY);
        vga_write("  ");
        vga_write(c->desc);
        vga_write("\n");
        if (!strcmp_(arg, "ls") || !strcmp_(arg, "dir"))
            vga_write("  alias: dir, ls\n");
        return;
    }
    vga_set_fg(VGA_YELLOW);
    vga_write("help: no such command: ");
    vga_write(arg);
    vga_write("\n");
    vga_set_fg(VGA_LIGHT_GREY);
}

/* CatOS banner.  One canonical logo shared by the boot screen and the
 * `about` command (shell_run() calls cmd_about() at boot), so the two can
 * never drift apart.  Every row is exactly 38 columns wide -- the old
 * hand-written art had ragged 35/36-column rows and a stray trailing
 * backslash that showed up as a crooked right edge. */
static const char *catos_logo[] = {
    "   _____      _        ____   _____   ",
    "  / ____|    | |      / __ \\ / ____|  ",
    " | |     __ _| |_  ___| |  | | (___    ",
    " | |    / _` | __|/ _ \\ |  | |\\___ \\   ",
    " | |___| (_| | |_  __/ |__| |____) |  ",
    "  \\_____\\__,_|\\__|\\___|\\____/|_____/   ",
    0
};

static void cmd_about(void) {
    vga_set_fg(VGA_LIGHT_CYAN);
    for (int i = 0; catos_logo[i]; i++) {
        vga_write(catos_logo[i]);
        vga_write("\n");
    }
    vga_set_fg(VGA_LIGHT_GREY);
    vga_write("  A tiny Unix-like OS on GRUB Multiboot\n");
    vga_write("  Architecture : i386 (32-bit x86)\n");
    /* Report the loader that actually started us.  kernel_main() copies the
     * multiboot boot_loader_name into this buffer before low memory gets
     * reused; when the loader does not provide one we assume GRUB, which is
     * what the CD image uses. */
    extern char boot_loader_name_buf[64];
    const char *loader = "GRUB 2 (ISO9660 / El Torito)";
    if (boot_loader_name_buf[0]) loader = boot_loader_name_buf;
    vga_write("  Bootloader   : ");
    vga_write(loader);
    vga_write("\n");
    vga_write("  Display      : VGA text 80x25 / SVGA 640x400\n");
    vga_write("  Input        : PS/2 keyboard + mouse\n");
    vga_write("  Storage      : FAT32 on AHCI(SATA)/ATA/ram, MBR+GPT, verified writes\n");
    vga_write("  Network      : e1000 / rtl8139 / pcnet / ne2000, DHCP + TCP/IP\n");
    vga_write("  Shell        : catos 0.19 / CDE 0.19\n");
    vga_write("  Boot volume  : ");
    vga_write(fs_fs_ready() ? fs_volume_name() : "no FAT32 volume");
    vga_write("\n");
    vga_write("  Runs on      : QEMU / VMware / Bochs / real PC\n");
}

static void cmd_uname(void) {
    /* __DATE__ pads single-digit days with an extra space ("Nov  8 2026"):
     * collapse the double space so the stamp reads like a normal date */
    vga_write("CatOS i386 0.9 (grub-multiboot, build ");
    for (const char *d = __DATE__ " " __TIME__; *d; d++) {
        if (d[0] == ' ' && d[1] == ' ') continue;
        vga_putc(*d);
    }
    vga_write(")\n");
}

static void cmd_date(void) {
    rtc_time_t t; rtc_read(&t);
    vga_write("Current RTC: ");
    print_pad(t.year, 4); vga_write("-");
    print_pad(t.month, 2); vga_write("-");
    print_pad(t.day, 2); vga_write(" ");
    print_pad(t.hour, 2); vga_write(":");
    print_pad(t.minute, 2); vga_write(":");
    print_pad(t.second, 2);
    vga_write("\n");
}

static void cmd_partmount(char *arg) {
    if (!*arg) {
        vga_write("volume starts at LBA "); print_int((int)fat_part_start());
        vga_write(" ("); print_int((int)fat_volume_clusters());
        vga_write(" clusters)\n");
        vga_write("usage: mount N   (switch to /dev/<disk>pN, N = 1..)\n");
        return;
    }
    /* accept "mount 2" as well as "mount /dev/hda2" */
    const char *p = arg;
    if (*p == '/') { p = arg + 4; }              /* skip "/dev" */
    while (*p && (*p < '0' || *p > '9')) p++;    /* skip "hda" */
    int n = 0;
    while (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); p++; }
    if (n <= 0) { vga_write("mount: bad partition number\n"); return; }
    part_ent_t *pe = part_get(n - 1);
    if (!pe || !pe->valid) { vga_write("mount: no such partition\n"); return; }

    fat_sync();                                   /* keep pending FAT writes */
    if (fat_mount_at(pe->start_lba) != 0) {
        vga_write("mount: "); vga_write(fat_last_error());
        vga_write(" on /dev/"); vga_write(part_dev_name(n - 1)); vga_write("\n");
        return;
    }
    fs_mount_done();                              /* volume is live: cwd = / */
    vga_write("mounted /dev/"); vga_write(part_dev_name(n - 1));
    vga_write(" ("); print_int((int)fat_volume_clusters());
    vga_write(" clusters)\n");
}

static const char *disk_volume_desc(int d);   /* defined with cmd_format */

static void cmd_disk(char *arg) {
    /* disk rescan  - re-probe SATA ports for hot-plugged disks */
    if (arg && !strcmp_(arg, "rescan")) {
        int n = block_rescan();
        part_init();
        for (int d = 0; d < block_disk_count(); d++) part_scan_disk(d);
        vga_write("rescan: "); print_int(n); vga_write(" disk(s)\n");
        if (!fs_fs_ready()) {
            for (int i = 0; i < part_count(); i++) {
                part_ent_t *pe = part_get(i);
                if (!pe || !pe->valid) continue;
                uint8_t t = pe->type;
                if (!(t == 0x0B || t == 0x0C || t == 0x01 || t == 0x06 || t == 0x07))
                    continue;
                if (fat_mount_at(pe->start_lba) == 0) {
                    fs_mount_done();
                    vga_write("mounted /dev/"); vga_write(part_dev_name(i));
                    vga_write("\n");
                    break;
                }
            }
        }
        return;
    }
    /* disk N - select disk N, re-read its MBR, remount its FAT32 volume */
    if (arg && *arg) {
        int idx = 0, i = 0;
        while (arg[i] >= '0' && arg[i] <= '9') { idx = idx * 10 + (arg[i] - '0'); i++; }
        if (arg[i]) { vga_write("usage: disk [N|rescan]\n"); return; }
        if (idx < 0 || idx >= block_disk_count()) { vga_write("disk: no such disk\n"); return; }
        char nm[16]; block_disk_name(idx, nm, sizeof(nm));
        vga_write("selected /dev/"); vga_write(nm); vga_write("\n");
        if (fs_switch_disk(idx) == 0) {
            vga_write("mounted volume "); vga_write(fs_volume_name());
            vga_write(" ("); print_int((int)(block_disk_sectors(idx) / 2048u));
            vga_write(" MiB, "); vga_write(block_disk_kind(idx));
            vga_write(")\n");
        } else {
            vga_write("not mounted: "); vga_write(fat_last_error());
            vga_write("\n  ('format N' creates FAT32, 'cd /dev/"); vga_write(nm);
            vga_write("' enters the disk)\n");
        }
        return;
    }

    /* list every detected disk */
    int nd = block_disk_count();
    vga_write("block backend : "); vga_write(block_backend());
    if (block_is_ramdisk()) {
        vga_write("  (live RAM disk, ");
        print_int((int)(block_ramdisk_bytes() / (1024u * 1024u)));
        vga_write(" MiB)");
    }
    vga_write("\n");

    /* SATA controllers: port mask tells us how many ports the chip has, so a
     * disk that failed to answer IDENTIFY is visible as a missing port. */
    int nc = ahci_ctrl_count();
    for (int ci = 0; ci < nc; ci++) {
        vga_write("sata ctrl ");
        print_int(ci);
        vga_write("     : ");
        vga_write(ahci_ctrl_info(ci));
        vga_write("\n");
    }

    if (nd > 0) {
        vga_write("disks         : "); print_int(nd); vga_write("\n");
        for (int d = 0; d < nd; d++) {
            char nm[16]; block_disk_name(d, nm, sizeof(nm));
            vga_write("  /dev/"); vga_write(nm);
            if (d == block_cur_disk()) vga_write(" *");
            vga_write("  "); print_int((int)(block_disk_sectors(d) / 2048u));
            vga_write(" MiB  "); vga_write(block_disk_kind(d));
            if (block_disk_kind(d)[0] == 'a' && block_disk_kind(d)[1] == 'h') {
                int hw = block_disk_hw(d);
                vga_write("  ctrl"); print_int(ahci_port_ctrl(hw));
                vga_write("/port"); print_int(ahci_port_phys(hw));
                const char *m = ahci_port_model(hw);
                if (m && *m) { vga_write("  \""); vga_write(m); vga_write("\""); }
            }
            const char *tag = vol_tag_desc(d);
            if (tag[0]) { vga_write("  ["); vga_write(tag); vga_write("]"); }
            vga_write("  "); vga_write(disk_volume_desc(d));
            vga_write("\n");
        }
    } else {
        vga_write("disks         : none\n");
        if (ahci_ctrl_count() == 0)
            vga_write("hint          : no AHCI controller on PCI - attach the disk\n"
                      "                as SATA (or IDE); SCSI/SAS/NVMe need other drivers\n");
        else
            vga_write("hint          : controller found but no disk answered IDENTIFY -\n"
                      "                check the VM's disk is on a SATA port, then 'disk rescan'\n");
    }
    uint32_t total = block_total_sectors();
    vga_write("total sectors : "); print_int((int)total);
    vga_write(" ("); print_int((int)(total / 2048u)); vga_write(" MiB)\n");
    int n = part_count();
    if (n == 0) {
        vga_write("no partition table");
        if (block_disk_count() > 0)
            vga_write(" (blank disk - run 'format' to create FAT32)");
        vga_write("\n");
        return;
    }
    vga_write("table         : "); vga_write(part_is_gpt() ? "GPT\n" : "MBR\n");
    vga_write("partitions    : "); print_int(n); vga_write("\n");
    for (int i = 0; i < n; i++) {
        part_ent_t *pe = part_get(i);
        if (!pe || !pe->valid) continue;
        vga_write("  /dev/"); vga_write(part_dev_name(i));
        vga_write("  type=0x");
        const char *hex = "0123456789abcdef";
        vga_putc(hex[(pe->type >> 4) & 0xF]);
        vga_putc(hex[pe->type & 0xF]);
        vga_write("  start=");  print_int((int)pe->start_lba);
        vga_write("  sectors="); print_int((int)pe->sectors);
        vga_write("  "); print_int((int)(pe->sectors / 2)); vga_write(" KiB\n");
    }
}

static void cmd_cpu(void) {
    vga_write("cpus detected: "); print_int(smp_cpu_count()); vga_write("\n");
    vga_write("APs online   : "); print_int(smp_online()); vga_write("\n");
    vga_write("cpu  ticks      ipi_resched  role\n");
    vga_write("  0  "); print_int((int)smp_cpu_ticks(0));
    vga_write("      -            BSP scheduler (ring-3 tasks)\n");
    for (int i = 1; i < 8; i++) {
        if (!smp_cpu_online(i)) continue;
        vga_write("  "); print_int(i);
        vga_write("  "); print_int((int)smp_cpu_ticks(i));
        vga_write("      "); print_int((int)smp_cpu_ipi_resched(i));
        vga_write("            AP worker (LAPIC timer + job queue)\n");
    }
    vga_write("scheduler    : BSP runs ring-3; APs run per-CPU jobs/timers\n");
}

/* Long-mode foundation check (ELF64 / QQ Linux compatibility layer).
 * Probes CPUID.LM and runs a 32->64->32-bit round-trip through PAE pages. */
static void cmd_lmtest(void) {
    vga_write("lmtest: long mode ");
    if (!lm_supported()) {
        vga_write("NOT supported by this CPU\n");
        return;
    }
    vga_write("supported, running 64-bit round-trip...\n");
    int rc = lm_selftest();
    vga_write("lmtest: ");
    if (rc == 0) vga_write("LM64_OK (entered long mode and returned safely)\n");
    else         vga_write("LM64_FAIL (round-trip failed)\n");
}

/* Run a static x86-64 ELF64 executable via the 64-bit ring-3 bridge. */
static void cmd_run64(const char *arg) {
    if (!*arg) { vga_write("usage: run64 <path.elf>\n"); return; }
    if (!lm_supported()) { vga_write("run64: long mode NOT supported by this CPU\n"); return; }
    int rc = elf64_run(arg);
    if (rc == 0) { vga_write("run64: done (exit 0)\n"); return; }
    vga_write("run64: failed (rc=");
    char b[12]; int i = 0, v = -rc;
    if (v == 0) b[i++] = '0';
    while (v > 0 && i < 10) { b[i++] = (char)('0' + v % 10); v /= 10; }
    for (int j = i - 1; j >= 0; j--) vga_putc(b[j]);
    vga_write(")\n");
}

/* 64-bit ring-3 user program with syscall write/exit trap & return. */
static void cmd_lm64test(void) {
    vga_write("lm64test: 64-bit user mode ");
    if (!lm_supported()) {
        vga_write("NOT supported by this CPU\n");
        return;
    }
    vga_write("(syscall write/exit)...\n");
    int rc = lm64_selftest();
    vga_write("lm64test: ");
    if (rc == 0) vga_write("LM64_USER_OK (64-bit user syscall round-trip)\n");
    else         vga_write("LM64_USER_FAIL\n");
}

/* N2 acceptance: run a kernel job on an AP while the BSP waits, prove both
 * CPUs are executing concurrently, and check per-CPU timer/IPI/TLB paths. */
static volatile uint32_t smptest_hit;
static volatile uint32_t smptest_val;
static void smptest_slave(void *arg) {
    (void)arg;
    smptest_val = 0x5A5A1234u;
    __asm__ volatile ("" ::: "memory");
    __asm__ volatile ("lock incl %0" : "+m"(smptest_hit) :: "memory");
}

static void cmd_smptest(void) {
    vga_write("smptest: cpus="); print_int(smp_cpu_count());
    vga_write(" ap_online="); print_int(smp_online()); vga_write("\n");
    if (smp_online() < 1) {
        vga_write("smptest: SKIP (boot with -smp 2 to exercise an AP)\n");
        return;
    }
    int ap = -1;
    for (int i = 1; i < 8; i++)
        if (smp_cpu_online(i)) { ap = i; break; }
    if (ap < 0) { vga_write("smptest: FAIL no online AP slot\n"); return; }

    smptest_hit = 0;
    smptest_val = 0;
    __asm__ volatile ("" ::: "memory");
    uint32_t ticks0 = smp_cpu_ticks(ap);
    int job = smp_run_job(ap, smptest_slave, 0);
    if (job < 0) {
        vga_write("smptest: FAIL could not queue job on AP\n");
        return;
    }
    uint64_t ns0 = time_ns();
    while (smptest_hit == 0 && time_ns() - ns0 < 2000000000ull)
        __asm__ volatile ("pause" ::: "memory");
    int ran = (smptest_hit != 0 && smptest_val == 0x5A5A1234u);
    int done = 0;
    for (int i = 0; i < 2000000; i++) {
        if (smp_job_state(ap, job) == 3) { done = 1; break; }
        __asm__ volatile ("pause" ::: "memory");
    }

    /* Let the AP's own LAPIC timer run for a few scheduler ticks. */
    uint64_t ts0 = time_ns();
    while (time_ns() - ts0 < 120000000ull) __asm__ volatile ("pause");
    uint32_t ticks1 = smp_cpu_ticks(ap);
    int timer_ok = (ticks1 > ticks0);

    /* IPI resched round-trip. */
    uint32_t ipi0 = smp_cpu_ipi_resched(ap);
    smp_send_ipi(ap, (int)IPI_RESCHED_VEC);
    uint64_t ts1 = time_ns();
    while (smp_cpu_ipi_resched(ap) == ipi0 && time_ns() - ts1 < 500000000ull)
        __asm__ volatile ("pause");
    int ipi_ok = (smp_cpu_ipi_resched(ap) > ipi0);

    /* Broadcast TLB shootdown (waits for AP ack). */
    uint32_t ack0 = smp_tlb_ack_count();
    smp_tlb_shootdown(0x40000000u);
    int tlb_ok = (smp_tlb_ack_count() > ack0);

    vga_write("smptest: lapic_timer="); print_int(lapic_timer_active());
    vga_write(" ap_stage="); print_int((int)smp_cpu_stage(ap));
    vga_write(" ap_irq="); print_int((int)smp_cpu_irq_count(ap));
    vga_write(" ap_ipi="); print_int((int)smp_cpu_ipi_resched(ap));
    vga_write("\n");
    vga_write("smptest: ap="); print_int(ap);
    vga_write(" job="); print_int(job);
    vga_write(" state="); print_int(smp_job_state(ap, job));
    vga_write(" ran="); print_int(ran);
    vga_write(" done="); print_int(done);
    vga_write("\n");
    vga_write("smptest: ap_ticks "); print_int((int)ticks0);
    vga_write(" -> "); print_int((int)ticks1);
    vga_write(" timer="); vga_write(timer_ok ? "PASS" : "FAIL");
    vga_write(" ipi="); vga_write(ipi_ok ? "PASS" : "FAIL");
    vga_write(" tlb="); vga_write(tlb_ok ? "PASS" : "FAIL");
    vga_write("\n");
    if (ran && done && timer_ok && ipi_ok && tlb_ok)
        vga_write("smptest: PASS (AP executed a kernel job in parallel)\n");
    else
        vga_write("smptest: FAIL\n");
}

/* Plan N1.1 acceptance: two clock calls five seconds apart must agree with
 * a wall clock to within 50 ms.  Printed as s.mmm so the millisecond field
 * is directly comparable. */
static void cmd_clock_tsc(void) {
    if (!tsc_ready() && !tsc_calibrate()) {
        vga_write("tsc    : unavailable (no CPUID.TSC or no HPET reference)\n");
        return;
    }
    vga_write("tsc    : calibrated, invariant=");
    vga_write(tsc_invariant() ? "yes\n" : "no\n");
    uint32_t h0 = (uint32_t)time_ms();
    uint64_t c0 = tsc_now();
    while ((uint32_t)((uint32_t)time_ms() - h0) < 1000u) ;
    uint64_t c1 = tsc_now();
    uint32_t h1 = (uint32_t)time_ms();
    uint32_t hms = h1 - h0;
    uint32_t tms = tsc_ms_between(c0, c1);
    vga_write("hpet   : "); print_int((int)hms); vga_write(" ms\n");
    vga_write("tsc    : "); print_int((int)tms); vga_write(" ms\n");
    uint32_t diff = hms > tms ? hms - tms : tms - hms;
    uint32_t permille = hms ? (diff * 1000u) / hms : 0;
    vga_write("diff   : "); print_int((int)diff); vga_write(" ms (");
    print_int((int)(permille / 10)); vga_write("."); print_int((int)(permille % 10));
    vga_write("%)\n");
    vga_write(permille < 10u ? "PASS (<1%)\n" : "FAIL (>=1%)\n");
}

static void cmd_clock(char *arg) {
    while (arg && *arg == ' ') arg++;
    if (arg && arg[0] == '-' && arg[1] == 't') { cmd_clock_tsc(); return; }

    /* Stay inside 32 bits: the kernel has no libgcc, and a uint64_t divide
     * here would pull in __udivdi3.  49 days of milliseconds fits in u32,
     * which is plenty for an uptime readout. */
    uint32_t ms = (uint32_t)time_ms();
    vga_write("source : ");
    vga_write(hpet_active() ? "HPET\n" : "PIT fallback (10 ms)\n");
    vga_write("rate   : ");
    print_int((int)hpet_hz());
    vga_write(" Hz\n");
    vga_write("timer  : ");
    vga_write(timer_name());
    vga_write(" ");
    print_int((int)timer_irq_hz());
    vga_write(" Hz\n");
    vga_write("uptime : ");
    print_int((int)(ms / 1000u));
    vga_write(".");
    uint32_t frac = ms % 1000u;
    if (frac < 100) vga_write("0");
    if (frac < 10)  vga_write("0");
    print_int((int)frac);
    vga_write(" s  (");
    print_int((int)ms);
    vga_write(" ms)\n");
}

static void cmd_mem(void) {
    if (mbi && (mbi->flags & 1)) {
        vga_write("Lower memory (0-640K): "); print_int(mbi->mem_lower); vga_write(" KB\n");
        vga_write("Upper memory (>1MB)  : "); print_int(mbi->mem_upper); vga_write(" KB\n");
        vga_write("Total approx         : ");
        print_int((mbi->mem_lower + mbi->mem_upper) / 1024);
        vga_write(" MB\n");
    } else {
        vga_write("Memory info not provided by GRUB.\n");
    }

    /* page frame allocator (4 KiB frames over the multiboot mmap) */
    uint32_t tot = pfa_total_pages(), fre = pfa_free_pages(), used = pfa_used_pages();
    vga_write("-- physical frames (4 KiB) --\n");
    vga_write("  usable : "); print_int((int)(tot / 256)); vga_write(" MiB  (");
    print_int((int)tot); vga_write(" pages)\n");
    vga_write("  used   : "); print_int((int)(used / 256)); vga_write(" MiB  (");
    print_int((int)used); vga_write(" pages)\n");
    vga_write("  free   : "); print_int((int)(fre / 256)); vga_write(" MiB  (");
    print_int((int)fre); vga_write(" pages)\n");
    vga_write("  top    : 0x"); print_hex(pfa_max_addr()); vga_write("\n");

    vga_write("-- kernel heap --\n");
    vga_write("  arena  : 0x"); print_hex(kheap_base());
    vga_write(" .. 0x"); print_hex(kheap_base() + kheap_arena());
    vga_write("  ("); print_int((int)(kheap_arena() / 1024)); vga_write(" KiB)\n");
    vga_write("  used   : "); print_int((int)(kheap_used() / 1024)); vga_write(" KiB  (peak ");
    print_int((int)(kheap_peak() / 1024)); vga_write(" KiB)\n");
    vga_write("  blocks : "); print_int((int)kheap_alloc_count()); vga_write(" alloc / ");
    print_int((int)kheap_free_count()); vga_write(" free / ");
    print_int((int)kheap_fail_count()); vga_write(" fail, ");
    print_int((int)kheap_fragments()); vga_write(" free fragments\n");
}

/* memtest - allocator self test: 100k kmalloc/kfree cycles must leave the
 * heap byte-identical, then a bounded page sweep must restore the pool. */
#define SWEEP_MAX 4096
static void cmd_pagesweep(void) {
    static void *frames[SWEEP_MAX];
    uint32_t n = 0;
    uint32_t free_before = pfa_free_pages();
    while (n < SWEEP_MAX) {
        void *p = pfa_alloc();
        if (!p) break;
        frames[n++] = p;
    }
    uint32_t free_mid = pfa_free_pages();
    for (uint32_t i = 0; i < n; i++) pfa_free(frames[i]);
    vga_write("pagesweep: took "); print_int((int)n); vga_write(" frames, free=");
    print_int((int)free_mid); vga_write(" at peak, restored free=");
    print_int((int)pfa_free_pages());
    vga_write(pfa_free_pages() == free_before ? "  OK\n" : "  FAIL\n");
}

static void cmd_memtest(void) {
    uint32_t used0 = kheap_used();
    int errors = 0;

    vga_write("memtest: 100000 heap cycles");
    for (int i = 0; i < 100000; i++) {
        uint32_t sz = (uint32_t)((i * 37) % 512) + 1;
        void *p = kmalloc(sz);
        if (!p) { errors++; break; }
        *(volatile uint32_t *)p = (uint32_t)i;      /* touch the block */
        kfree(p);
        if ((i & 0x3FFF) == 0) vga_putc('.');
    }
    vga_write("\n");
    if (kheap_used() != used0) { vga_write("  FAIL: heap used changed\n"); errors++; }
    if (kheap_walk() != 0)      { vga_write("  FAIL: heap list corrupt\n"); errors++; }

    cmd_pagesweep();

    vga_write("memtest: ");
    if (errors == 0) vga_write("PASS\n");
    else { print_int(errors); vga_write(" error(s)\n"); }
}

static void cmd_synctest(void) {
    int rc = sync_selftest();
    vga_write(rc == 0 ? "synctest: PASS\n" : "synctest: FAIL\n");
}

static void cmd_iptest(void) {
    int rc = ipc_selftest();
    vga_write(rc == 0 ? "iptest: PASS\n" : "iptest: FAIL\n");
}

/* ---- Phase 4: identity / audit ------------------------------------ */
static void cmd_whoami(void) {
    vga_write(auth_name());
    vga_write(" (uid ");
    print_int(auth_uid());
    vga_write(", gid ");
    print_int(auth_gid());
    vga_write(", home ");
    vga_write(auth_home());
    vga_write(")\n");
}

static void cmd_login(const char *arg) {
    while (*arg == ' ') arg++;
    char user[32], pass[32];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < 31) { user[i] = arg[i]; i++; }
    user[i] = 0;
    while (arg[i] == ' ') i++;
    int k = 0;
    while (arg[i] && k < 31) { pass[k++] = arg[i++]; }
    pass[k] = 0;
    if (!*user) { vga_write("usage: login USER [PASSWORD]\n"); return; }
    if (auth_login(user, pass) != 0) {
        vga_write("login: invalid credentials\n");
        audit_log("deny login", user);
        return;
    }
    vga_write("logged in as ");
    vga_write(auth_name());
    vga_write("\n");
}

static void cmd_su(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: su USER\n"); return; }
    if (auth_su(arg) != 0) {
        vga_write("su: permission denied\n");
        audit_log("deny su", arg);
        return;
    }
    vga_write("now ");
    vga_write(auth_name());
    vga_write("\n");
}

/* ---- user management (persistent /etc/passwd) -------------------- */
static void pad_to(const char *s, int width) {
    int n = 0;
    while (s[n]) n++;
    vga_write(s);
    for (int i = n; i < width; i++) vga_putc(' ');
}

static void cmd_users(void) {
    vga_write("user        uid  home\n");
    for (int i = 0; i < auth_user_count(); i++) {
        const char *name = 0, *home = 0;
        int uid = 0;
        if (auth_user_info(i, &name, &uid, &home) != 0) continue;
        vga_write("  ");
        pad_to(name, 12);
        print_int(uid);
        vga_write("    ");
        vga_write(home);
        if (uid == auth_uid()) vga_write("   *current");
        vga_write("\n");
    }
}

/* split "NAME [PW]" into two trimmed tokens */
static int split2(const char *arg, char *a, int acap, char *b, int bcap) {
    while (*arg == ' ') arg++;
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < acap - 1) { a[i] = arg[i]; i++; }
    a[i] = 0;
    while (arg[i] == ' ') i++;
    int k = 0;
    while (arg[i] && k < bcap - 1) { b[k++] = arg[i++]; }
    b[k] = 0;
    return a[0] ? 0 : -1;
}

static void cmd_useradd(const char *arg) {
    if (!sysmode_full("useradd")) return;
    char name[AUTH_NAME_MAX], pw[AUTH_PASS_MAX];
    if (split2(arg, name, sizeof(name), pw, sizeof(pw)) != 0) {
        vga_write("usage: useradd NAME [PASSWORD]\n");
        return;
    }
    if (auth_add_user(name, pw) != 0) {
        vga_write("useradd: failed (root only, valid name, max 8, no duplicate)\n");
        return;
    }
    vga_write("useradd: created ");
    vga_write(name);
    vga_write(" with home /home/");
    vga_write(name);
    vga_write("\n");
}

static void cmd_userdel(const char *arg) {
    if (!sysmode_full("userdel")) return;
    char name[AUTH_NAME_MAX], pw[AUTH_PASS_MAX];
    if (split2(arg, name, sizeof(name), pw, sizeof(pw)) != 0) {
        vga_write("usage: userdel NAME\n");
        return;
    }
    if (auth_del_user(name) != 0) {
        vga_write("userdel: failed (root only; root and user are protected)\n");
        return;
    }
    vga_write("userdel: removed ");
    vga_write(name);
    vga_write(" (home directory kept)\n");
}

static void cmd_passwd(const char *arg) {
    if (!sysmode_full("passwd")) return;
    char who[AUTH_NAME_MAX], pw[AUTH_PASS_MAX];
    int has_name = (split2(arg, who, sizeof(who), pw, sizeof(pw)) == 0);
    if (!has_name) {
        vga_write("usage: passwd [NAME] PASSWORD\n");
        return;
    }
    if (auth_set_password(who, pw) != 0) {
        vga_write("passwd: denied (change your own; root may change any)\n");
        return;
    }
    vga_write("passwd: updated ");
    vga_write(who);
    vga_write("\n");
}

static void cmd_audit(void) {
    audit_dump();
}

/* ABI probe: how many API slots does this kernel expose, and are the last
 * few wired up?  Useful when a .ce built against a newer header returns
 * -1 from a brand-new call. */
static void cmd_apiprobe(void) {
    extern int ce_api_count(void);
    extern void *ce_api_fn(int);
    int n = ce_api_count();
    vga_write("api slots: ");
    print_int(n);
    vga_write("\n");
    for (int i = n - 3; i < n; i++) {
        if (i < 0) continue;
        vga_write("  fn[");
        print_int(i);
        vga_write("] = 0x");
        print_hex((uint32_t)(uintptr_t)ce_api_fn(i));
        vga_write("\n");
    }
}

/* Phase 12: file permissions. */
static int parse_octal(const char *s, int *out) {
    int v = 0, n = 0;
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '7') { v = v * 8 + (*s - '0'); s++; n++; }
    if (!n) return -1;
    *out = v & 0777;
    return 0;
}

static void cmd_perms(void) {
    vga_write("path                             mode  owner\n");
    for (int i = 0; i < perm_count(); i++) {
        const perm_ent_t *e = perm_at(i);
        if (!e) continue;
        pad_to(e->path, 32);
        vga_write("0");
        print_int((e->mode >> 6) & 7);
        print_int((e->mode >> 3) & 7);
        print_int(e->mode & 7);
        vga_write("  ");
        if (e->uid < 0) vga_write("-");
        else print_int(e->uid);
        vga_write("\n");
    }
    if (!perm_count()) vga_write("  (no explicit permissions)\n");
}

static void cmd_chmod(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: chmod PATH MODE   (e.g. chmod /secret.txt 600)\n"); return; }
    char path[PERM_PATH_MAX];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < PERM_PATH_MAX - 1) { path[i] = arg[i]; i++; }
    path[i] = 0;
    while (arg[i] == ' ') i++;
    int mode = 0;
    if (parse_octal(arg + i, &mode) != 0) {
        vga_write("chmod: MODE must be octal, e.g. 600\n");
        return;
    }
    if (perm_set(path, mode, -1) != 0) {
        vga_write("chmod: cannot set (table full?)\n");
        return;
    }
    vga_write("chmod: ");
    vga_write(path);
    vga_write(" -> 0");
    print_int((mode >> 6) & 7);
    print_int((mode >> 3) & 7);
    print_int(mode & 7);
    vga_write("\n");
}

static void cmd_chown(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: chown PATH USER\n"); return; }
    char path[PERM_PATH_MAX];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < PERM_PATH_MAX - 1) { path[i] = arg[i]; i++; }
    path[i] = 0;
    while (arg[i] == ' ') i++;
    const char *user = arg + i;
    if (!*user) { vga_write("chown: missing USER\n"); return; }
    int uid = -1;
    const char *home = 0;
    if (auth_lookup(user, &uid, &home) != 0) {
        vga_write("chown: no such user\n");
        return;
    }
    if (perm_set(path, -1, uid) != 0) {
        vga_write("chown: cannot set\n");
        return;
    }
    vga_write("chown: ");
    vga_write(path);
    vga_write(" owned by ");
    vga_write(user);
    vga_write("\n");
}

/* Phase 15: retransmission timer self-check. */
static void cmd_rtxtest(void) {
    char buf[96];
    int rc = net_tcp_selftest(buf, (int)sizeof(buf));
    vga_write(rc == 0 ? "rtxtest: " : "rtxtest: ");
    vga_write(buf);
    vga_write("\n");
}

/* Phase 10: live user-thread counts. */
static void cmd_threads(void) {
    vga_write("pid  threads\n");
    int shown = 0;
    for (int pid = 1; pid < 32; pid++) {
        int n = proc_thread_count(pid);
        if (n <= 0) continue;
        print_int(pid);
        vga_write("    ");
        print_int(n);
        vga_write("\n");
        shown++;
    }
    if (!shown) vga_write("  (no user threads)\n");
}

/* Phase 9: driver model. */
static void cmd_drivers(void) {
    vga_write("name          kind   owner    ports         info\n");
    for (int i = 0; i < driver_count(); i++) {
        const drv_ent_t *d = driver_at(i);
        if (!d) continue;
        pad_to(d->name, 14);
        pad_to(driver_kind_name(d->kind), 7);
        if (d->builtin) {
            pad_to("builtin", 9);
        } else if (d->owner_pid > 0) {
            vga_write("pid ");
            print_int(d->owner_pid);
            vga_write("    ");
        } else {
            pad_to("orphan", 9);
        }
        if (d->io_count > 0) {
            vga_write("0x");
            print_hex((uint32_t)d->io_base);
            vga_write("-0x");
            print_hex((uint32_t)(d->io_base + d->io_count - 1));
            vga_write(" ");
        } else {
            pad_to("-", 13);
        }
        vga_write(d->info);
        vga_write("\n");
    }
}

static void cmd_drvload(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        vga_write("usage: drvload [-d] FILE.ce   (-d = resident, background)\n");
        return;
    }
    if (!fs_fs_ready() && !fs_ensure_mounted()) {
        vga_write("drvload: no FAT32 volume\n"); return;
    }

    /* -d keeps the driver alive in its own process.  A driver that claims an
     * IRQ and runs a service loop never returns, so the synchronous path
     * below would block the shell forever. */
    if (arg[0] == '-' && arg[1] == 'd') {
        arg += 2;
        while (*arg == ' ') arg++;
        if (!*arg) { vga_write("drvload: -d needs a file\n"); return; }
        char *bargv[2];
        bargv[0] = arg;
        int bpid = proc_spawn(arg, 1, bargv);
        if (bpid < 0) {
            vga_write("drvload: cannot start it (rc=");
            print_int(bpid);
            vga_write(")\n");
            return;
        }
        vga_write("drvload: resident driver in background, pid ");
        print_int(bpid);
        vga_write("\n");
        return;
    }

    int before = driver_count();
    char *argv[2];
    argv[0] = arg;
    vga_write("drvload: running ");
    vga_write(arg);
    vga_write("\n");
    int rc = ce_run_nested(arg, 1, argv);
    if (rc < 0) {
        vga_write("drvload: cannot load it (rc=");
        print_int(rc);
        vga_write(")\n");
        return;
    }
    if (driver_count() > before)
        vga_write("drvload: installed - `drivers` now lists it\n");
    else
        vga_write("drvload: the program ran but registered nothing\n");
}

/* ---- environment (Phase 20) ------------------------------------------
 * A small NAME=VALUE table, the way a Unix shell has one.  PATH is the only
 * variable the shell itself acts on (program lookup); HOME/USER are filled
 * from the auth table so `echo $HOME` agrees with `whoami`, and PWD is kept
 * in step with cd.  Everything lives in kernel memory because the shell does;
 * /etc/profile is what makes it survive a reboot. */
#define ENV_MAX   16
#define ENV_NAMEL 24
#define ENV_VALL  128

static struct { char n[ENV_NAMEL]; char v[ENV_VALL]; } envs[ENV_MAX];
static int env_n;

/* Exit status of the last command ($?).  report_status() is the single place
 * that learns a program's result, so it is also the place that stores it. */
static int g_status;

static int same_(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static const char *env_get(const char *name) {
    for (int i = 0; i < env_n; i++)
        if (same_(envs[i].n, name)) return envs[i].v;
    return 0;
}

const char *shell_env_get(const char *name) { return env_get(name); }

static void env_set(const char *name, const char *val) {
    if (!name || !*name) return;
    int k = 0;
    while (name[k] && k < ENV_NAMEL - 1) { envs[env_n].n[k] = name[k]; k++; }
    for (int i = 0; i < env_n; i++) {
        if (same_(envs[i].n, name)) {
            int j = 0;
            while (val[j] && j < ENV_VALL - 1) { envs[i].v[j] = val[j]; j++; }
            envs[i].v[j] = 0;
            return;
        }
    }
    if (env_n >= ENV_MAX) return;
    {
        int j = 0;
        while (name[j] && j < ENV_NAMEL - 1) { envs[env_n].n[j] = name[j]; j++; }
        envs[env_n].n[j] = 0;
        j = 0;
        if (val) while (val[j] && j < ENV_VALL - 1) { envs[env_n].v[j] = val[j]; j++; }
        envs[env_n].v[j] = 0;
        env_n++;
    }
}

/* Defaults, then /etc/profile on top so the file always wins. */
static void env_init(void) {
    env_n = 0;
    env_set("PATH", "/bin:/usr/bin:/usr/local/bin");
    env_set("SHELL", "/bin/sh.ce");       /* name it, even though it is built in */
    env_set("USER", auth_name());
    env_set("HOME", auth_home());
    env_set("PWD", "/");
    env_set("EDITOR", "/bin/editor.ce");
    env_set("TERM", "catos");

    char buf[512];
    int n = fs_read_text("/etc/profile", buf, (int)sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    char *line = buf;
    while (*line) {
        char *eol = line;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        char save = *eol;
        *eol = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            if (p[0] == 'e' && p[1] == 'x' && p[2] == 'p' &&
                p[3] == 'o' && p[4] == 'r' && p[5] == 't') {
                p += 6;
                while (*p == ' ' || *p == '\t') p++;
            }
            char *eq = p;
            while (*eq && *eq != '=') eq++;
            if (*eq == '=') {
                *eq = 0;
                char *v = eq + 1;
                /* strip one layer of quotes */
                if (*v == '"' || *v == '\'') {
                    char q = *v++;
                    char *end = v;
                    while (*end && *end != q) end++;
                    *end = 0;
                }
                env_set(p, v);
                *eq = '=';
            }
        }
        *eol = save;
        line = (*eol == 0) ? eol : eol + 1;
        if (save == 0) break;
    }
}

/* Expand $NAME / ${NAME} in place of `src` into `dst`.  Unknown names are
 * left as-is so a typo is visible instead of silently becoming empty. */
static void env_expand(const char *src, char *dst, int cap) {
    int o = 0, i = 0;
    while (src[i] && o < cap - 1) {
        if (src[i] == '$' && src[i + 1] == '?') {
            int v = g_status < 0 ? -g_status : g_status;
            char num[12];
            int k = 0;
            if (v == 0) num[k++] = '0';
            while (v > 0 && k < (int)sizeof(num) - 1) {
                /* fill backwards below */
                num[k++] = (char)('0' + v % 10);
                v /= 10;
            }
            if (g_status < 0 && o < cap - 1) dst[o++] = '-';
            while (k > 0 && o < cap - 1) dst[o++] = num[--k];
            i += 2;
            continue;
        }
        if (src[i] == '$' && src[i + 1]) {
            int j = i + 1, brace = 0;
            if (src[j] == '{') { brace = 1; j++; }
            char name[ENV_NAMEL];
            int k = 0;
            while (src[j] && (src[j] == '_' ||
                              (src[j] >= 'A' && src[j] <= 'Z') ||
                              (src[j] >= 'a' && src[j] <= 'z') ||
                              (src[j] >= '0' && src[j] <= '9')) &&
                   k < ENV_NAMEL - 1)
                name[k++] = src[j++];
            name[k] = 0;
            if (brace && src[j] == '}') j++;
            const char *val = k ? env_get(name) : 0;
            if (val) {
                for (int m = 0; val[m] && o < cap - 1; m++) dst[o++] = val[m];
                i = j;
                continue;
            }
        }
        dst[o++] = src[i++];
    }
    dst[o] = 0;
}
static void cmd_env(void);

/* ---- desktop icon list (/etc/desktop.icons) -------------------------- */
static int split_words(char *s, char **out, int max);   /* defined below */

#define DESK_ICONS_PATH "/etc/desktop.icons"
#define DESK_ICONS_MAX  8

static int desk_icons_read(char *buf, int cap) {
    int n = fs_read_text(DESK_ICONS_PATH, buf, cap - 1);
    if (n < 0) n = 0;
    buf[n] = 0;
    return n;
}

static void cmd_deskadd(char *arg) {
    char *w[3] = { 0, 0, 0 };
    int nw = split_words(arg, w, 3);
    if (nw < 2) {
        vga_write("usage: deskadd LABEL PROGRAM [KIND]\n");
        vga_write("  PROGRAM: @fm @term @editor @docs @settings, or /bin/app.ce\n");
        vga_write("  KIND   : 1 computer, 2 folder, 3 terminal, 4 editor, 5 app\n");
        return;
    }
    const char *kind = nw >= 3 ? w[2] : "2";

    static char buf[640];
    int n = desk_icons_read(buf, sizeof(buf));

    /* First icon on a fresh system: start from the built-in four so adding
     * one icon does not silently hide the defaults. */
    if (n == 0) {
        static const char seed[] =
            "My Computer|@fm|1\n"
            "Terminal|@term|3\n"
            "Editor|@editor|4\n"
            "Documents|@docs|2\n";
        for (int i = 0; seed[i] && n < (int)sizeof(buf) - 1; i++) buf[n++] = seed[i];
        buf[n] = 0;
    } else {
        /* Re-adding an existing label replaces it instead of duplicating:
         * walk the list and drop any line whose label matches. */
        static char keep[640];
        int ko = 0, skip = 0;
        char *p2 = buf;
        while (*p2) {
            char *e2 = p2;
            while (*e2 && *e2 != '\n') e2++;
            char sv2 = *e2;
            *e2 = 0;
            char *q2 = p2;
            while (*q2 && *q2 != '|') q2++;
            char sc2 = *q2;
            *q2 = 0;
            skip = same_(p2, w[0]);
            *q2 = sc2;
            if (!skip && *p2) {
                for (int i = 0; p2[i] && ko < (int)sizeof(keep) - 1; i++)
                    keep[ko++] = p2[i];
                if (ko < (int)sizeof(keep) - 1) keep[ko++] = '\n';
            }
            *e2 = sv2;
            if (sv2 == 0) break;
            p2 = e2 + 1;
        }
        keep[ko] = 0;
        for (int i = 0; i <= ko && i < (int)sizeof(buf) - 1; i++) buf[i] = keep[i];
        n = ko;
    }
    /* count existing entries to honour the desktop's 8-slot budget */
    int lines = 0;
    for (int i = 0; i < n; i++) if (buf[i] == '\n') lines++;
    if (lines >= DESK_ICONS_MAX) {
        vga_write("deskadd: the desktop shows at most ");
        print_int(DESK_ICONS_MAX);
        vga_write(" icons; remove one first (deskdel LABEL)\n");
        return;
    }
    /* verify the program exists unless it is a built-in */
    if (w[1][0] != '@' && !vfs_exists(w[1])) {
        vga_write("deskadd: no such program: ");
        vga_write(w[1]);
        vga_write("\n");
        return;
    }
    int o = n;
    if (o && buf[o - 1] != '\n') buf[o++] = '\n';
    for (int i = 0; w[0][i] && o < (int)sizeof(buf) - 1; i++) buf[o++] = w[0][i];
    if (o < (int)sizeof(buf) - 1) buf[o++] = '|';
    for (int i = 0; w[1][i] && o < (int)sizeof(buf) - 1; i++) buf[o++] = w[1][i];
    if (o < (int)sizeof(buf) - 1) buf[o++] = '|';
    for (int i = 0; kind[i] && o < (int)sizeof(buf) - 1; i++) buf[o++] = kind[i];
    if (o < (int)sizeof(buf) - 1) buf[o++] = '\n';
    buf[o] = 0;

    if (fs_write_raw(DESK_ICONS_PATH, buf, (uint32_t)o) != 0) {
        vga_write("deskadd: cannot write ");
        vga_write(DESK_ICONS_PATH);
        vga_write("\n");
        return;
    }
    vga_write("desktop icon added: ");
    vga_write(w[0]);
    vga_write(" -> ");
    vga_write(w[1]);
    vga_write("\n  run 'desktop' again to see it\n");
}

static void cmd_desklist(void) {
    static char buf[640];
    int n = desk_icons_read(buf, sizeof(buf));
    if (n <= 0) {
        vga_write("no desktop icon file (");
        vga_write(DESK_ICONS_PATH);
        vga_write("); the desktop is using its built-in four\n");
        return;
    }
    vga_write(DESK_ICONS_PATH);
    vga_write(":\n");
    vga_write(buf);
}

static void cmd_deskdel(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: deskdel LABEL\n"); return; }

    static char buf[640];
    int n = desk_icons_read(buf, sizeof(buf));
    if (n <= 0) { vga_write("deskdel: nothing to remove\n"); return; }

    static char out[640];
    int o = 0, removed = 0;
    char *p = buf;
    while (*p) {
        char *e = p;
        while (*e && *e != '\n') e++;
        char sv = *e;
        *e = 0;
        /* match the part before the first '|' */
        char *q = p;
        while (*q && *q != '|') q++;
        char sc = *q;
        *q = 0;
        int hit = same_(p, arg);
        *q = sc;
        if (hit) {
            removed = 1;
        } else if (*p) {
            for (int i = 0; p[i] && o < (int)sizeof(out) - 1; i++) out[o++] = p[i];
            if (o < (int)sizeof(out) - 1) out[o++] = '\n';
        }
        *e = sv;
        if (sv == 0) break;
        p = e + 1;
    }
    out[o] = 0;
    if (!removed) {
        vga_write("deskdel: no icon named ");
        vga_write(arg);
        vga_write("\n");
        return;
    }
    fs_write_raw(DESK_ICONS_PATH, out, (uint32_t)o);
    vga_write("desktop icon removed: ");
    vga_write(arg);
    vga_write("\n");
}

static void cmd_export(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        cmd_env();
        return;
    }
    char name[ENV_NAMEL];
    int i = 0;
    while (arg[i] && arg[i] != '=' && arg[i] != ' ' && i < ENV_NAMEL - 1) {
        name[i] = arg[i];
        i++;
    }
    name[i] = 0;
    if (arg[i] != '=') {
        /* `export NAME` without a value just keeps what is already set */
        if (env_get(name)) return;
        vga_write("export: usage: export NAME=VALUE\n");
        return;
    }
    char *val = arg + i + 1;
    while (*val == ' ') val++;
    char expanded[ENV_VALL];
    env_expand(val, expanded, (int)sizeof(expanded));
    env_set(name, expanded);
    vga_write(name);
    vga_write("=");
    vga_write(env_get(name));
    vga_write("\n");
    /* PATH is what the shell acts on; say so when it changes */
    if (same_(name, "PATH")) {
        vga_write("(program lookup now uses this PATH for this session)\n");
    }
}

static void cmd_env(void) {
    for (int i = 0; i < env_n; i++) {
        vga_write(envs[i].n);
        vga_write("=");
        vga_write(envs[i].v);
        vga_write("\n");
    }
    vga_write("-- add or change: export NAME=VALUE\n");
}

static void cmd_theme(char *arg) {
    while (*arg == ' ') arg++;
    if (*arg) {
        if (cde_set_theme(arg) != 0) {
            vga_write("theme: no such theme '"); vga_write(arg);
            vga_write("'\n");
            return;
        }
        vga_write("theme: "); vga_write(cde_theme_name()); vga_write("\n");
        return;
    }
    vga_write("window themes (* = active):\n");
    for (int i = 0; i < cde_theme_count(); i++) {
        int cur = cde_theme_name() && !strcmp_(cde_theme_name(), cde_theme_at(i));
        vga_write(cur ? "  * " : "    ");
        vga_write(cde_theme_at(i));
        vga_write("\n");
    }
    vga_write("usage: theme <classic|modern|dark>   (takes effect on the desktop)\n");
}

static void cmd_irqstat(void) {
    for (int i = 0; i < 16; i++) {
        int owner = 0;
        uint32_t pending = 0;
        driver_irq_stat(i, &owner, &pending);
        uint32_t cnt = 0, avg10 = 0, dpc = 0;
        idt_irq_stat_get(i, &cnt, &avg10, &dpc);
        if (i != 0 && !owner && !pending && !cnt && !dpc) continue;
        vga_write("irq");
        print_int(i);
        vga_write(": owner=");
        print_int(owner);
        vga_write(" pending=");
        print_int((int)pending);
        vga_write(" count=");
        print_int((int)cnt);
        vga_write(" avg_isr_us=");
        print_int((int)(avg10 / 10));
        vga_write(".");
        print_int((int)(avg10 % 10));
        vga_write(" dpc_runs=");
        print_int((int)dpc);
        if (i == 0) {
            vga_write("  [");
            vga_write(timer_name());
            vga_write(" ");
            print_int((int)timer_irq_hz());
            vga_write("Hz");
            if (lapic_timer_active()) vga_write(", PIT masked");
            vga_write("]");
        }
        if (ioapic_active()) {
            vga_write(" dest=");
            print_int(ioapic_dest(i));
        }
        vga_write("\n");
    }
    vga_write("ioapic: ");
    if (ioapic_active()) {
        vga_write("on ver="); print_int(ioapic_version());
        vga_write(" bsp_apic="); print_int(ioapic_dest(0));
    } else vga_write("off (8259 PIC)");
    vga_write("\n");
}

/* Phase 9d: prove a claimed IRQ reaches its driver.  int 0x21 is the IRQ1
 * vector, so this runs the normal irq_dispatch path and bumps the owner's
 * counter exactly as a real keyboard byte would. */
static void cmd_irqtest(void) {
    __asm__ volatile ("int $0x21");
    vga_write("irqtest: fired IRQ1 (vector 0x21)\n");
}

/* Phase 9b: install a driver so it loads at every boot.
 *
 * The .ce itself does not know its own driver name, so we run it first and
 * read the name back out of the table: whatever entry appeared is what gets
 * written to /etc/drivers.conf.  A program that registers nothing is not
 * recorded, so a typo cannot add a useless entry. */
static void cmd_drvinstall(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: drvinstall FILE.ce\n"); return; }
    if (!fs_fs_ready() && !fs_ensure_mounted()) {
        vga_write("drvinstall: no FAT32 volume\n"); return;
    }

    char *argv[2];
    argv[0] = arg;
    vga_write("drvinstall: running "); vga_write(arg); vga_write("\n");
    driver_clear_last_registered();
    if (ce_run_nested(arg, 1, argv) < 0) {
        vga_write("drvinstall: cannot load it\n");
        return;
    }

    const char *name = driver_last_registered();
    if (!name || !*name) {
        vga_write("drvinstall: the program registered no driver - not installed\n");
        return;
    }

    int rc = driver_install(arg, name);
    if (rc == 0) {
        vga_write("drvinstall: '"); vga_write(name);
        vga_write("' will load at every boot\n");
    } else if (rc == -2) {
        vga_write("drvinstall: already installed\n");
    } else {
        vga_write("drvinstall: cannot write /etc/drivers.conf\n");
    }
}

static void cmd_drvconf(void) {
    int n = driver_conf_count();
    vga_write("installed drivers (/etc/drivers.conf)\n");
    for (int i = 0; i < n; i++) {
        const char *p = 0, *nm = 0;
        if (driver_conf_at(i, &p, &nm) != 0) continue;
        vga_write("  ");
        pad_to(nm, 14);
        vga_write(p);
        vga_write("\n");
    }
    if (!n) vga_write("  (none)\n");
}

static void cmd_drvuninstall(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: drvuninstall NAME\n"); return; }
    char name[DRV_NAME_MAX];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < DRV_NAME_MAX - 1) { name[i] = arg[i]; i++; }
    name[i] = 0;
    if (driver_uninstall(name) != 0) {
        vga_write("drvuninstall: not in /etc/drivers.conf\n");
        return;
    }
    vga_write("drvuninstall: "); vga_write(name);
    vga_write(" removed (takes effect next boot)\n");
}

static void cmd_drvunload(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: drvunload NAME\n"); return; }
    char name[DRV_NAME_MAX];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < DRV_NAME_MAX - 1) { name[i] = arg[i]; i++; }
    name[i] = 0;
    if (driver_remove(name) != 0)
        vga_write("drvunload: no such user driver (builtins cannot be removed)\n");
    else {
        vga_write("drvunload: removed ");
        vga_write(name);
        vga_write("\n");
    }
}

/* Phase 8: kernel + volume version. */
static void cmd_version(void) {
    /* Fingerprint of the ISO this volume was installed from (commit + time),
     * so a running system can always be traced back to a build. */
    if (fs_fs_ready()) {
        char bid[64];
        int bn = fs_read_text("/etc/buildid", bid, (int)sizeof(bid) - 1);
        if (bn > 0) {
            int i = 0;
            while (i < bn && bid[i] != 13 && bid[i] != 10) i++;
            bid[i] = 0;
            vga_write("image: ");
            vga_write(bid);
            vga_write("\n");
        }
    }
    vga_write("CatOS ");
    vga_write(CATOS_VERSION);
    vga_write(" (build ");
    print_int(CATOS_VERSION_NUM);
    vga_write(")\n");
    vga_write("boot: ");
    vga_write(boot_origin());
    vga_write("\n");
    if (fs_fs_ready()) {
        vga_write("boot disk: ");
        vga_write(fs_volume_name());
        vga_write("\n");
    }
    if (!fs_fs_ready()) { vga_write("no volume mounted\n"); return; }
    {
        char buf[24];
        int n = fs_read_text("/etc/version", buf, (int)sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = 0;
            vga_write("volume /etc/version: ");
            vga_write(buf);
            vga_write("  (installed by setup)\n");
        } else {
            vga_write("volume /etc/version: missing - run install to tag it\n");
        }
    }
}

/* Phase 6b: TCP connection table. */
static void cmd_nettcp(void) {
    char buf[256];
    net_tcp_conn_dump(buf, (int)sizeof(buf));
    vga_write("tcp slots (id:state:rxbytes): ");
    vga_write(buf);
    vga_write("\n");
}

/* Phase 5d: journal status + a controlled crash test. */
static void cmd_journal(void) {
    vga_write("journal: ");
    vga_write(journal_active() ? "active" : (journal_degraded() ? "degraded" : "off"));
    vga_write("  slots=");
    print_int(journal_capacity());
    vga_write("\n");
    journal_debug_dump();
}

static void cmd_jtest(void) {
    int c = fat_debug_journal_bump();
    if (c < 0) {
        vga_write("jtest: could not stage a transaction\n");
        return;
    }
    vga_write("jtest: cluster marked in an UNCOMMITTED transaction\n");
    vga_write("       power the machine off now; the next mount must roll it back\n");
    /* Deliberately do NOT reboot from here: the test harness stops QEMU so
     * the disk backend is flushed with the header still ACTIVE.  A real
     * power cut behaves the same or better (if the cache is lost, the FAT
     * write is lost with it, which is also consistent). */
}

/* Phase 5b: FAT32 consistency checker (read-only). */
static void cmd_fsck(const char *arg) {
    while (*arg == ' ') arg++;
    int repair = (arg[0] == '-' && (arg[1] == 'r' || arg[1] == 'R'));
    fsck_stats_t st;
    vga_write(repair ? "fsck: scanning (repair mode)...\n" : "fsck: scanning (read-only)...\n");
    int rc = fsck_run(&st, repair);
    vga_write("  files="); print_int(st.files);
    vga_write(" dirs=");   print_int(st.dirs);
    vga_write(" used_clusters="); print_int((int)st.used_clusters);
    vga_write("\n  lost=");   print_int((int)st.lost_clusters);
    vga_write(" cross_link="); print_int((int)st.cross_links);
    vga_write(" bad_chain=");  print_int((int)st.bad_chains);
    vga_write(" loop=");       print_int((int)st.loops);
    vga_write(" repaired=");   print_int((int)st.repaired);
    vga_write("\n");
    vga_write(rc == 0 ? "fsck: clean\n" : "fsck: problems found\n");
}
/* Phase 5: kernel log.  `dmesg` shows this boot, `dmesg -p` the saved one. */
static void cmd_dmesg(const char *arg) {
    while (*arg == ' ') arg++;
    int prev = (arg[0] == '-' && (arg[1] == 'p' || arg[1] == 'P'));
    vga_page_begin();
    klog_dump(prev);
    vga_page_end();
}

static void cmd_reboot(void) {
    klog_add("SHUT", "reboot requested");
    recovery_mark_clean();             /* Phase 5c: volume is consistent */
    klog_save();                       /* Phase 5: preserve this boot's log */
    if (fs_fs_ready()) fat_sync();     /* do not lose cached FAT sectors */
    vga_write("Rebooting...\n");
    outb(0x64, 0xFE);
    while (1) __asm__ volatile ("hlt");
}

/* ACPI S5 sleep request, written straight to the PM1a control block.
 *   0x604  QEMU piix4/q35 ACPI (SLP_TYP=0, SLP_EN=1 -> 0x2000)
 *   0xB004 Bochs / older QEMU
 *   0x4004 VirtualBox (0x3400 = S5)
 * Writing to a port that has no device behind it is harmless, so trying
 * all three is safe.  Firmware that exposes none of them leaves the PC
 * running, and we say so instead of pretending it worked. */
void power_off(void) {
    if (fs_fs_ready()) fat_sync();     /* do not lose cached FAT sectors */
    vga_write("Shutting down...\n");
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
    vga_write("This machine does not support ACPI power off.\n"
              "It is now safe to turn off your computer.\n");
    __asm__ volatile ("cli");
    while (1) __asm__ volatile ("hlt");
}

static void cmd_shutdown(void) {
    klog_add("SHUT", "power off requested");
    recovery_mark_clean();             /* Phase 5c: volume is consistent */
    klog_save();                       /* Phase 5: preserve this boot's log */
    vga_write("Saving filesystem...\n");
    power_off();
}

static void cmd_hang(void) {
    vga_write("Halting. Press Ctrl-Alt-Del or close the VM.\n");
    __asm__ volatile ("cli");
    while (1) __asm__ volatile ("hlt");
}

/* ---------- filesystem commands ---------- */
/* Environment table lives further down; cd needs to update PWD. */
static void env_set(const char *name, const char *val);

static void cmd_cd(const char *arg) {
    /* Mounting is lazy: if a volume appeared after the boot probe (fresh
     * 'format', disk swapped in) mount it now instead of refusing to move.
     * A device path (/dev/hd1) mounts its own disk inside fs_chdir. */
    while (*arg == ' ') arg++;
    /* "~" expands to the current account home (= its local storage) */
    char expanded[FS_PATH_MAX];
    if (arg[0] == '~') {
        const char *h = auth_home();
        int o = 0;
        while (h[o] && o < (int)sizeof(expanded) - 1) { expanded[o] = h[o]; o++; }
        const char *rest = arg + 1;
        while (*rest && o < (int)sizeof(expanded) - 1) expanded[o++] = *rest++;
        expanded[o] = 0;
        arg = expanded;
    }
    int r = fs_chdir(arg);
    if (r == FS_ERR_NOENT && !fs_fs_ready() && fs_ensure_mounted())
        r = fs_chdir(arg);
    if (r == FS_OK) {
        {
            char np[160];
            fs_pwd(np, sizeof(np));
            env_set("PWD", np);
        }
        /* entering a disk prints where we landed */
        if (arg[0] == '/' && arg[1] == 'd' && arg[2] == 'e' && arg[3] == 'v') {
            vga_write("entered ");
            vga_write(arg);
            vga_write("  (volume ");
            vga_write(fs_volume_name());
            vga_write(", ");
            print_int((int)(block_total_sectors() / 2048u));
            vga_write(" MiB)\n");
        }
        return;
    }
    if (r == FS_ERR_NODEV) {
        vga_write("cd: no FAT32 volume on that device - ");
        vga_write(fat_last_error());
        vga_write("\n    'format ");
        vga_write(arg + 5);
        vga_write("' creates one, 'ls ");
        vga_write(arg);
        vga_write("' shows the drive\n");
    }
    else if (r == FS_ERR_NOENT)  vga_write("cd: no such directory\n");
    else if (r == FS_ERR_NOTDIR) vga_write("cd: not a directory\n");
}

static void cmd_pwd(void) {
    char p[160];
    fs_pwd(p, sizeof(p));
    vga_write(p);
    if (fs_fs_ready()) {
        vga_write("   (volume ");
        vga_write(fs_volume_name());
        vga_write(", ");
        print_int((int)(block_total_sectors() / 2048u));
        vga_write(" MiB ");
        vga_write(block_backend());
        vga_write(")\n");
    } else {
        vga_write("\n");
    }
}

static void cmd_mkdir(const char *arg) {
    if (!*arg) { vga_write("usage: mkdir PATH\n"); return; }
    int r = fs_mkdir(arg);
    if (r == FS_OK)            return;
    if (r == FS_ERR_NOENT)      vga_write("mkdir: parent directory not found\n");
    else if (r == FS_ERR_NOTDIR) vga_write("mkdir: parent is not a directory\n");
    else if (r == FS_ERR_EXIST) vga_write("mkdir: file or directory already exists\n");
    else if (r == FS_ERR_INVAL) vga_write("mkdir: invalid name\n");
    else if (r == FS_ERR_FULL)  vga_write("mkdir: disk full (FAT32)\n");
}

static void cmd_touch(const char *arg) {
    if (!*arg) { vga_write("usage: touch FILE\n"); return; }
    int r = fs_touch(arg);
    if (r == FS_OK)            return;
    if (r == FS_ERR_NOENT)      vga_write("touch: parent directory not found\n");
    else if (r == FS_ERR_NOTDIR) vga_write("touch: is a directory\n");
    else if (r == FS_ERR_INVAL) vga_write("touch: invalid name\n");
    else if (r == FS_ERR_FULL)  vga_write("touch: disk full (FAT32)\n");
}

/* split a string into words (in place); returns word count, max bounded */
static int split_words(char *s, char **out, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') s++;
        if (!*s) break;
        out[n++] = s;
        while (*s && *s != ' ') s++;
        if (*s) { *s = 0; s++; }
    }
    return n;
}

/* ---------- rm / cp / mv / cat / df ---------- */
static void cmd_rm(const char *arg) {
    int rec = 0;
    while (*arg == ' ') arg++;
    if (arg[0] == '-' && (arg[1] == 'r' || arg[1] == 'R')) {
        rec = 1;
        arg += 2;
        while (*arg == ' ') arg++;
    }
    if (!*arg) { vga_write("usage: rm [-r] PATH...\n"); return; }

    char buf[FS_PATH_MAX];
    int i = 0;
    while (arg[i] && i < (int)sizeof(buf) - 1) { buf[i] = arg[i]; i++; }
    buf[i] = 0;

    char *argv[8];
    int n = split_words(buf, argv, 8);
    for (int k = 0; k < n; k++) {
        int r = fs_remove(argv[k], rec);
        if (r == FS_OK) continue;
        vga_write("rm: ");
        vga_write(argv[k]);
        if (r == FS_ERR_NOENT)        vga_write(": no such file or directory\n");
        else if (r == FS_ERR_NOTEMPTY) vga_write(": directory not empty (use rm -r)\n");
        else if (r == FS_ERR_INVAL)   vga_write(": cannot remove root or the current directory\n");
        else                          vga_write(": failed\n");
    }
}

static void cmd_cp(const char *arg, int move) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        vga_write(move ? "usage: mv SRC DST\n" : "usage: cp SRC DST\n");
        return;
    }
    char buf[FS_PATH_MAX * 2];
    int i = 0;
    while (arg[i] && i < (int)sizeof(buf) - 1) { buf[i] = arg[i]; i++; }
    buf[i] = 0;

    char *argv[4];
    int n = split_words(buf, argv, 4);
    if (n < 2) { vga_write(move ? "usage: mv SRC DST\n" : "usage: cp SRC DST\n"); return; }

    if (move) {
        /* mv is a rename: it keeps the cluster chain, so it also works for a
         * whole directory -- the old copy+delete emulation could not */
        int r = fs_rename(argv[0], argv[1]);
        if (r != FS_OK) {
            vga_write("mv: ");
            vga_write(argv[0]);
            if (r == FS_ERR_NOENT)      vga_write(": source not found\n");
            else if (r == FS_ERR_EXIST) vga_write(": destination exists\n");
            else                        vga_write(": rename failed\n");
        }
        return;
    }
    int r = fs_copy(argv[0], argv[1]);
    if (r != FS_OK) {
        vga_write("cp: ");
        vga_write(argv[0]);
        if (r == FS_ERR_NOENT)  vga_write(": source not found\n");
        else if (r == FS_ERR_NOTDIR) vga_write(": destination is a directory\n");
        else vga_write(": copy failed (disk full?)\n");
        return;
    }
}

static void cmd_cat(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: cat FILE\n"); return; }
    char path[FS_PATH_MAX];
    int i = 0;
    while (arg[i] && arg[i] != ' ' && i < (int)sizeof(path) - 1) { path[i] = arg[i]; i++; }
    path[i] = 0;
    /* Phase 4: protected files are unreadable by non-root */
    if (auth_file_denied(path)) {
        vga_write("cat: ");
        vga_write(path);
        vga_write(": permission denied\n");
        audit_log("deny cat", path);
        return;
    }
    /* Phase 12: an explicit owner/mode entry also gates reading.  Reporting
     * it here (instead of letting fs_read_text return -1) is the difference
     * between "silently prints nothing" and a usable error. */
    if (!perm_can(path, 0, auth_uid())) {
        vga_write("cat: ");
        vga_write(path);
        vga_write(": permission denied (mode)\n");
        audit_log("deny cat-mode", path);
        return;
    }
    if (vfs_cat(path) == FS_ERR_NOENT) {
        vga_write("cat: ");
        vga_write(path);
        vga_write(": no such file or directory\n");
    }
}

/* socktest [HOST] [PORT] - open four TCP connections at once and read a
 * short HTTP reply from each, proving the multi-connection stack. */
static void cmd_socktest(const char *arg) {
    char host[64];
    int port = 8000;
    host[0] = 0;
    int n = 0;
    while (*arg == ' ') arg++;
    while (*arg && *arg != ' ' && n < 63) host[n++] = *arg++;
    host[n] = 0;
    if (!host[0]) { host[0] = '1'; host[1] = '0'; host[2] = '.'; host[3] = '0';
                    host[4] = '.'; host[5] = '2'; host[6] = '.'; host[7] = '2';
                    host[8] = 0; }
    while (*arg == ' ') arg++;
    if (*arg >= '0' && *arg <= '9') {
        int v = 0;
        while (*arg >= '0' && *arg <= '9') { v = v * 10 + (*arg - '0'); arg++; }
        if (v > 0 && v < 65536) port = v;
    }
    if (!net_up()) { vga_write("socktest: NIC is down\n"); return; }

    vga_write("socktest: 4 connections to ");
    vga_write(host);
    vga_write(":");
    print_int(port);
    vga_write("\n");

    int fd[4];
    for (int i = 0; i < 4; i++) fd[i] = -1;
    for (int i = 0; i < 4; i++) {
        fd[i] = sock_open();
        if (fd[i] < 0) { vga_write("  open failed\n"); break; }
        if (sock_connect(fd[i], host, port) != 0) {
            vga_write("  connect ");
            print_int(i);
            vga_write(" failed\n");
            sock_close(fd[i]);
            fd[i] = -1;
        }
    }

    static const char req[] = "GET / HTTP/1.0\r\nHost: test\r\n\r\n";
    for (int i = 0; i < 4; i++) {
        if (fd[i] < 0) continue;
        int sent = sock_send(fd[i], req, (int)(sizeof(req) - 1));
        if (sent <= 0) {
            vga_write("  send ");
            print_int(i);
            vga_write(" failed\n");
        }
    }

    for (int i = 0; i < 4; i++) {
        if (fd[i] < 0) continue;
        int total = 0;
        char buf[256];
        uint32_t t0 = proc_ticks();
        while (proc_ticks() - t0 < 500) {          /* 5 s idle timeout */
            int got = sock_recv(fd[i], buf, (int)sizeof(buf));
            if (got > 0) { total += got; t0 = proc_ticks(); continue; }
            if (got < 0) break;
            net_poll();
            net_tick();
        }
        vga_write("  fd ");
        print_int(i);
        vga_write(": ");
        print_int(total);
        vga_write(" bytes\n");
    }
    for (int i = 0; i < 4; i++) if (fd[i] >= 0) sock_close(fd[i]);
    vga_write("socktest: done\n");
}

/* mount - attach the boot CD's ISO9660 volume at /cd */static void cmd_mount(void) {
    if (vfs_cd_mounted()) { vga_write("/cd is already mounted\n"); return; }
    vga_write("mount: probing ATAPI CD-ROM ...\n");
    if (vfs_mount_cd() != 0) {
        vga_write("mount: no ISO9660 volume found (boot with -cdrom)\n");
        return;
    }
    char id[40];
    iso_info(id, sizeof(id));
    vga_write("mount: /cd <- ISO9660 \"");
    vga_write(id);
    vga_write("\" (read-only)\n");
}

static void cmd_umount(void) {
    if (vfs_umount_cd() != 0) vga_write("umount: /cd is not mounted\n");
    else vga_write("umount: /cd released\n");
}

static void cmd_df(void) {
    uint32_t total = 0, freekb = 0, cbytes = 0;
    fs_statfs(&total, &freekb, &cbytes);
    uint32_t used = total > freekb ? total - freekb : 0;
    vga_write("Filesystem     1K-blocks      used      free   cluster\n");
    vga_write("FAT32           ");
    pad_num(total, 10);
    pad_num(used, 10);
    pad_num(freekb, 10);
    vga_write("   ");
    if (cbytes >= 1024) { print_int((int)(cbytes / 1024)); vga_write("K\n"); }
    else                { print_int((int)cbytes);         vga_write("B\n"); }
}

/* bounded "dir/name.ext"; silently truncates instead of overflowing the
 * caller's buffer (the old code used unbounded strcat_ into a
 * FS_PATH_MAX-byte array, which a deep cwd + long program name could
 * overrun on the stack). */
static void path_cat(char *out, int cap, const char *dir,
                     const char *name, const char *ext) {
    int n = 0;
    if (dir) {
        while (*dir && n < cap - 1) out[n++] = *dir++;
        if (n > 0 && out[n - 1] != '/' && n < cap - 1) out[n++] = '/';
    }
    if (name) while (*name && n < cap - 1) out[n++] = *name++;
    if (ext)  while (*ext  && n < cap - 1) out[n++] = *ext++;
    out[n] = 0;
}

/* Turn a ce_run() result into the one line the shell prints after a program
 * ends.  A killed program is encoded with the PROC_EXIT_KILLED tag, so a
 * normal program may return any int -- the old `rc >= 128` test misread
 * add.ce's 350 as "signal 222". */
static void report_status(int rc) {
    g_status = rc;
    if (((uint32_t)rc & 0xFFFFFF00u) == PROC_EXIT_KILLED) {
        vga_set_fg(VGA_LIGHT_RED);
        vga_write("[killed: signal ");
        print_int(rc & 0xFF);
        vga_write("]\n");
        vga_set_fg(VGA_LIGHT_GREY);
    } else {
        vga_write("[exit code: ");
        print_int(rc);
        vga_write("]\n");
    }
}

/* A GUI program calls cde_enter() and therefore tears down the desktop that
 * is hosting us -- unless that desktop explicitly hosts it as a guest window
 * (cde_guest_begin).  The kind comes out of the .ce header, so there is no
 * program-name list to keep in sync any more.
 *
 * `name` may be a bare program name ("snake"), a name with its extension
 * ("snake.ce") or a full path ("/bin/snake.ce"); the old version always
 * appended ".ce" to the cwd, which turned "/bin/snake.ce" into
 * "/home/user//bin/snake.ce.ce" and let the video-mode switch through. */
static int gui_unsafe_prog(const char *name) {
    if (!name || !*name || !fs_fs_ready()) return 0;
    char p[FS_PATH_MAX];
    if (fs_which(name, p, (int)sizeof(p)) != 0) return 0;
    return fs_ce_kind(p) == 1;
}

/* run "cmd" as a CE program.  Resolution is the shared fs_which() rule:
 * explicit path, then the current directory's .ce, then each $PATH dir,
 * then /bin -- all on the currently mounted (boot-medium) volume. */
static int run_from_path(const char *cmd, char **argv, int argc, int nested) {
    if (!cmd || !*cmd) return -1;
    if (!fs_fs_ready()) return -1;
    char p[FS_PATH_MAX];
    if (fs_which(cmd, p, (int)sizeof(p)) != 0) return -1;
    if (nested && !cde_guest_active() && fs_ce_kind(p) == 1) {
        vga_write(cmd);
        vga_write(": graphical app - start it from the text console\n");
        return 0;
    }
    vga_clear();
    argv[0] = p;              /* argv[0] = real program path */
    int rc = nested ? ce_run_nested(p, argc, argv)
                    : ce_run(p, argc, argv);
    if (rc < 0) { vga_write("run: cannot load '"); vga_write(p); vga_write("'\n"); }
    else        { report_status(rc); }
    return 0;
}

static void cmd_run(char *arg, int nested) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: run FILE.ce [args...]\n"); return; }
    if (!fs_fs_ready() && !fs_ensure_mounted()) { vga_write("run: no FAT32 volume.\n"); return; }
    /* split FILE.ce from its arguments */
    char *file = arg;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg = 0; arg++; }
    char rp[FS_PATH_MAX];
    if (fs_which(file, rp, (int)sizeof(rp)) == 0) file = rp;
    char *argv[16];
    int argc = 1;
    argv[0] = file;
    argc += split_words(arg, argv + 1, 15);
    vga_clear();                        /* clean slate for the app */
    int rc = nested ? ce_run_nested(file, argc, argv)
                    : ce_run(file, argc, argv);
    if (rc < 0) {
        vga_write("run: cannot load '");
        vga_write(file);
        vga_write("' (rc=");
        print_int(rc);
        vga_write(")\n");
    } else {
        report_status(rc);
    }
}

/* spawnd - start a process in the background and return to the prompt */
static void cmd_spawn(char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: spawn FILE.ce [args...]\n"); return; }
    if (!fs_fs_ready() && !fs_ensure_mounted()) { vga_write("spawn: no FAT32 volume.\n"); return; }
    char *file = arg;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg = 0; arg++; }
    char rp[FS_PATH_MAX];
    if (fs_which(file, rp, (int)sizeof(rp)) == 0) file = rp;
    char *argv[16];
    int argc = 1;
    argv[0] = file;
    argc += split_words(arg, argv + 1, 15);
    int pid = proc_spawn(file, argc, argv);
    if (pid < 0) {
        vga_write("spawn: failed (");
        print_int(pid);
        vga_write(")\n");
    } else {
        vga_write("[pid ");
        print_int(pid);
        vga_write(" running in background]\n");
    }
}

/* which NAME - show which CE program the cwd -> PATH -> /bin rule picks on
 * the currently mounted boot volume (also handy to verify volume roots). */
static void cmd_which(char *arg) {
    while (*arg == ' ') arg++;
    char name[160];
    int n = 0;
    while (*arg > ' ' && n < (int)sizeof(name) - 1) name[n++] = *arg++;
    name[n] = 0;
    if (!n) { vga_write("usage: which NAME\n"); return; }
    if (!fs_fs_ready()) { vga_write("which: no filesystem mounted\n"); return; }
    char out[FS_PATH_MAX];
    if (fs_which(name, out, (int)sizeof(out)) == 0) {
        vga_write(out);
        vga_write("  [");
        vga_write(fs_volume_name());
        vga_write("]\n");
    } else {
        vga_write("which: ");
        vga_write(name);
        vga_write(": not found (cwd, PATH, /bin)\n");
    }
}

static void cmd_kill(char *arg) {
    int pid = 0;
    while (*arg == ' ') arg++;
    while (*arg >= '0' && *arg <= '9') { pid = pid * 10 + (*arg - '0'); arg++; }
    if (pid <= 0) { vga_write("usage: kill PID   (see 'ps')\n"); return; }
    if (proc_kill(pid) != 0) vga_write("kill: no such process (or it is the kernel)\n");
}

/* fault - deliberately trip a kernel exception to show the symbolized
 * backtrace.  The shell dies afterwards by design; use 'utest' instead to
 * check that a *user* fault is contained. */
static void cmd_fault(void) {
    vga_write("fault: writing to 0x40000000 (unmapped) ...\n");
    *(volatile uint32_t *)0x40000000u = 0;
}

/* gfxtest - prove which framebuffer path this machine actually gives us.
 * Draws eight colour bars plus the mode name, waits for a key, then puts
 * the text console back.  "Black screen with a window you can't see" ends
 * here: either the bars are on screen or the shell prints why not. */
static void cmd_gfxtest(void) {
    vga_write("gfxtest: entering graphics ...\n");
    if (!gfx_enter_mode13h()) {
        vga_write("gfxtest: no usable framebuffer (all modes refused)\n");
        return;
    }
    gfx_clear(GFX_BLACK);
    for (int i = 0; i < 8; i++)
        gfx_fill_rect(i * 40, 30, 40, 100, (uint8_t)i);
    gfx_rect(0, 0, 320, 200, GFX_WHITE);
    gfx_text(8, 6, GFX_YELLOW, "CatOS gfxtest");
    gfx_text(8, 140, GFX_WHITE, gfx_mode_name());
    gfx_text(8, 158, GFX_LGREEN, "pitch:");
    {   /* print the pitch without stdio */
        char b[12]; int n = 0, v = gfx_pitch();
        if (!v) b[n++] = '0';
        while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
        char o[12]; int k = 0;
        while (n) o[k++] = b[--n];
        o[k] = 0;
        gfx_text(56, 158, GFX_LGREEN, o);
    }
    gfx_text(8, 176, GFX_WHITE, "press any key (Esc) to return");
    gfx_flush_all();                    /* v0.9: primitives draw off-screen */

    for (int i = 0; i < 64; i++)                /* drop keys typed earlier */
        if (kb_peekkey() <= 0) break;
    uint32_t t0 = proc_ticks();
    while (proc_ticks() - t0 < 1500) {          /* 15 s guard */
        if (kb_peekkey() > 0) break;        /* 0 = no key queued */
    }
    gfx_restore_text();
    vga_write("gfxtest: done (");
    vga_write(gfx_mode_name());                 /* mode stays latched */
    vga_write(")\n");
}

static void cmd_desktop(void) {
    if (!fs_fs_ready() && !fs_ensure_mounted()) { vga_write("desktop: no FAT32 volume.\n"); return; }
    char *argv[2];
    const char *app = vfs_exists("/bin/desktop.ce") ? "/bin/desktop.ce"
                    : vfs_exists("/bin/win_demo.ce") ? "/bin/win_demo.ce"
                                                     : "/bin/cde_demo.ce";
    argv[0] = (char *)app;
    argv[1] = 0;
    vga_clear();
    int rc = ce_run(app, 1, argv);
    if (rc < 0) { vga_write("desktop: cannot load "); vga_write(app); vga_write("\n"); }
    else        report_status(rc);
}

/* ---------- netdiag: dump NIC/driver state ---------- */
extern uint8_t net_mac[6];
extern int net_ready;
static void print_ip4(const uint8_t *ip);      /* defined below */

static void cmd_netdiag(const char *arg) {
    (void)arg;
    int tx = 0, rx = 0, arp = 0, ip = 0;
    net_get_stats(&tx, &rx, &arp, &ip);

    vga_write("adapter  : "); vga_write(net_adapter_name());
    vga_write(net_link_up() ? "  (link up)" : "  (link down)"); vga_write("\n");
    vga_write("mac      : ");
    for (int i = 0; i < 6; i++) {
        print_hex(net_mac[i]);
        if (i < 5) vga_write(":");
    }
    vga_write("\n");
    vga_write("ip/gw/dns: "); print_ip4(net_our_ip); vga_write(" / ");
    print_ip4(net_gw_ip); vga_write(" / "); print_ip4(net_dns_ip); vga_write("\n");
    vga_write("frames   : tx="); print_int(tx);
    vga_write(" rx="); print_int(rx);
    vga_write(" arp_rx="); print_int(arp);
    vga_write(" ip_rx="); print_int(ip); vga_write("\n");
    vga_write("probe    : "); vga_write(net_probe_log()); vga_write("\n");
    vga_write("stack    : ported net.c (ARP/ICMP/UDP/DHCP/DNS/TCP), ");
    vga_write(net_ready ? "ready" : "down"); vga_write("\n");
}

/* explain why the network is down, appended to "network not ready" */
static void net_why_down(void) {
    vga_write(" (probe: "); vga_write(net_probe_log());
    vga_write("; run 'netdiag')\n");
}

/* ---------- curl: one-shot HTTP GET ---------- */
static void cmd_curl(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        vga_write("usage: curl [http://]host[:port][/path]\n");
        vga_write("e.g.   curl http://10.0.2.2:8080/API.txt\n");
        vga_write("       curl example.com\n");
        return;
    }
    if (!net_up()) { vga_write("curl: network not ready"); net_why_down(); return; }
    static char buf[8192];
    int n = net_http_get(arg, buf, sizeof(buf));
    if (n < 0) {
        vga_write("curl: error ");
        print_int(n);
        vga_write(" (-1=NIC/URL -2=host -3=connect -4=not-http -5=empty -6=send)\n");
        return;
    }
    vga_write("--- ");
    vga_write(arg);
    vga_write(" ---\n");
    vga_write(buf);
    if (n > 0 && buf[n-1] != '\n') vga_write("\n");
    vga_write("--- "); print_int(n); vga_write(" bytes ---\n");
}

/* ---------- ping: ICMP echo ---------- */
static void cmd_ping(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        vga_write("usage: ping IP_or_host\n");
        return;
    }
    if (!net_up()) { vga_write("ping: network not ready"); net_why_down(); return; }
    for (int i = 0; i < 3; i++) {
        int ok = net_ping(arg);
        vga_write(ok == 0 ? "reply  " : "no-reply ");
        vga_write(arg);
        vga_write("\n");
        if (ok != 0) break;
        for (volatile long d = 0; d < 800000L; d++) { }  /* small gap between tries */
    }
}

/* ---------- dns: resolve a hostname ---------- */
static void cmd_dns(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) { vga_write("usage: dns hostname\n"); return; }
    if (!net_up()) { vga_write("dns: network not ready"); net_why_down(); return; }
    uint8_t ip[4];
    if (net_dns_lookup(arg, ip) != 0) {
        vga_write("dns: could not resolve '");
        vga_write(arg);
        vga_write("'\n");
        return;
    }
    vga_write(arg);
    vga_write(" -> ");
    char t[4];
    for (int i = 0; i < 4; i++) {
        int d = ip[i], ti = 0;
        if (d == 0) { vga_putc('0'); }
        while (d > 0) { t[ti++] = (char)('0' + d % 10); d /= 10; }
        while (ti > 0) vga_putc(t[--ti]);
        if (i < 3) vga_putc('.');
    }
    vga_write("\n");
}

/* ---------- nettest: driver + protocol smoke test ---------- */
static void cmd_nettest(const char *arg) {
    (void)arg;
    static char report[1024];
    net_selftest(report, sizeof(report));
    vga_write(report);
}

/* ---------- ifconfig: show / set the IPv4 configuration ---------- */
static void print_ip4(const uint8_t *ip) {
    char t[4];
    for (int i = 0; i < 4; i++) {
        int d = ip[i], ti = 0;
        if (d == 0) vga_putc('0');
        while (d > 0) { t[ti++] = (char)('0' + d % 10); d /= 10; }
        while (ti > 0) vga_putc(t[--ti]);
        if (i < 3) vga_putc('.');
    }
}
static int parse_ip4(const char **ps, uint8_t out[4]) {
    const char *s = *ps;
    for (int i = 0; i < 4; i++) {
        int n = 0, digits = 0;
        while (*s >= '0' && *s <= '9') { n = n * 10 + (*s - '0'); s++; digits++; }
        if (!digits || n > 255) return -1;
        out[i] = (uint8_t)n;
        if (i < 3) {
            if (*s != '.') return -1;
            s++;
        }
    }
    *ps = s;
    return 0;
}
static void cmd_ifconfig(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg) {
        uint8_t ip[4], gw[4], dns[4];
        const char *p = arg;
        if (parse_ip4(&p, ip) != 0) { vga_write("usage: ifconfig [IP GW [DNS]]\n"); return; }
        while (*p == ' ') p++;
        if (parse_ip4(&p, gw) != 0) { vga_write("usage: ifconfig [IP GW [DNS]]\n"); return; }
        while (*p == ' ') p++;
        if (*p) {
            if (parse_ip4(&p, dns) != 0) { vga_write("usage: ifconfig [IP GW [DNS]]\n"); return; }
        } else {
            for (int i = 0; i < 4; i++) dns[i] = net_dns_ip[i];
        }
        net_set_config(ip, gw, dns);
        vga_write("ifconfig: applied\n");
    }
    vga_write("mac ");
    static const char *hx = "0123456789abcdef";
    for (int i = 0; i < 6; i++) {
        vga_putc(hx[net_mac[i] >> 4]); vga_putc(hx[net_mac[i] & 15]);
        if (i < 5) vga_putc(':');
    }
    vga_write("\n  ip  "); print_ip4(net_our_ip);
    vga_write("\n  gw  "); print_ip4(net_gw_ip);
    vga_write("\n  dns "); print_ip4(net_dns_ip);
    vga_write("\n");
}

/* ---------- udp: send a datagram, then wait for one reply ----------
 * works with a host echo server, e.g.
 *   python -c "import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(('',9999));
 *              while 1: d,a=s.recvfrom(2048); s.sendto(d,a)"
 */
static void cmd_udp(const char *arg) {
    while (*arg == ' ') arg++;
    char ip[64];
    int pi = 0;
    while (*arg && *arg != ' ' && pi < 63) ip[pi++] = *arg++;
    ip[pi] = 0;
    while (*arg == ' ') arg++;
    int port = 0;
    while (*arg >= '0' && *arg <= '9') { port = port * 10 + (*arg - '0'); arg++; }
    while (*arg == ' ') arg++;
    if (!*ip || port <= 0 || port > 65535 || !*arg) {
        vga_write("usage: udp IP port text\n");
        return;
    }
    if (!net_up()) { vga_write("udp: network not ready"); net_why_down(); return; }
    uint32_t tlen = 0;
    while (arg[tlen]) tlen++;
    if (net_udp_send(ip, (uint16_t)port, (const uint8_t *)arg, tlen) != 0) {
        vga_write("udp: send failed\n");
        return;
    }
    vga_write("sent, waiting for reply...\n");
    static char rbuf[2048];
    char rip[24];
    int rport = 0;
    for (long i = 0; i < 2000000L; i++) {
        int n = net_udp_recv(rip, &rport, (uint8_t *)rbuf, sizeof(rbuf));
        if (n > 0) {
            vga_write("reply from ");
            vga_write(rip);
            vga_write(":");
            print_int(rport);
            vga_write(" (");
            print_int(n);
            vga_write(" bytes): ");
            rbuf[n] = 0;
            vga_write(rbuf);
            vga_write("\n");
            return;
        }
    }
    vga_write("udp: no reply\n");
}

/* ---------- format: choose a disk, mark it, rebuild FAT32 ------------- */

/* What the first partition of `d` holds right now.  Read-only probe: the
 * formatter must be able to describe a disk before touching it. */
static const char *disk_volume_desc(int d) {
    uint32_t start = 0;
    for (int i = 0; i < part_count_disk(d); i++) {
        part_ent_t *e = part_get_disk(d, i);
        if (e && e->valid) { start = e->start_lba; break; }
    }
    uint8_t sec[512];
    if (block_read_disk(d, start, 1, sec) != 0) return "read error";
    if (sec[510] != 0x55 || sec[511] != 0xAA) return "blank";
    if (sec[0x0B] != 0x00 || sec[0x0C] != 0x02) return "not FAT";
    if (sec[0x52] == 'F' && sec[0x53] == 'A' && sec[0x54] == 'T') return "FAT32";
    return "FAT";
}

/* "  0  hd0   4096 MiB  ahci   FAT32  [CATOS-SYS]" */
static void disk_line(int d) {
    char nm[16];
    block_disk_name(d, nm, sizeof(nm));
    vga_write("  ");
    print_pad(d, 1);
    vga_write("  ");
    vga_write(nm);
    for (int i = 4 - (int)help_width(nm); i > 0; i--) vga_putc(' ');
    vga_write("  ");
    print_pad((int)(block_disk_sectors(d) / 2048u), 6);
    vga_write(" MiB  ");
    vga_write(block_disk_kind(d));
    for (int i = 4 - (int)help_width(block_disk_kind(d)); i > 0; i--) vga_putc(' ');
    vga_write("  ");
    vga_write(disk_volume_desc(d));
    for (int i = 6 - (int)help_width(disk_volume_desc(d)); i > 0; i--) vga_putc(' ');
    const char *tag = vol_tag_desc(d);
    if (tag[0]) { vga_write(" ["); vga_write(tag); vga_write("]"); }
    else if (fs_volume_disk() == d) vga_write(" *");
}

static void cmd_format(char *arg) {
    int nd = block_disk_count();
    if (nd <= 0) {
        vga_write("format: no usable block device\n");
        vga_write("  'disk' lists the drives; a drive that reports 0 sectors is\n"
                  "  usually a controller/driver problem, not a formatting one.\n");
        return;
    }

    /* optional arguments:  format hd1 [--resource|--no-resource] */
    int target = -1;
    int mark = -1;
    while (*arg) {
        while (*arg == ' ') arg++;
        if (!*arg) break;
        char *tok = arg;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg = 0; arg++; }
        if (!strcmp_(tok, "--resource") || !strcmp_(tok, "-r")) { mark = 1; continue; }
        if (!strcmp_(tok, "--no-resource"))                      { mark = 0; continue; }
        int d = block_find_disk(tok);
        if (d < 0) {
            vga_write("format: unknown disk '"); vga_write(tok);
            vga_write("' (use 'disk' to list them)\n");
            return;
        }
        target = d;
    }

    if (target < 0) {
        vga_write("Disks:\n");
        vga_write("  #  device  size    kind  volume\n");
        for (int d = 0; d < nd; d++) disk_line(d);
        vga_write("Select disk to format [0]: ");
        char ans[24];
        kb_readline(ans, sizeof(ans));
        if (ans[0] == 'q' || ans[0] == 'Q') { vga_write("Aborted.\n"); return; }
        if (!ans[0]) target = 0;
        else {
            target = block_find_disk(ans);
            if (target < 0) { vga_write("format: no such disk\n"); return; }
        }
    }

    uint32_t tot = block_disk_sectors(target);
    if (tot < 4096) {                       /* < 2 MiB: no room for FAT32 */
        vga_write("format: that disk reports no usable capacity\n");
        return;
    }
    if (block_is_ramdisk() && target == block_cur_disk())
        vga_write("note: formatting the live RAM disk (lost on reboot)\n");

    char nm[16];
    block_disk_name(target, nm, sizeof(nm));
    char ans[24];
    vga_write("About to format /dev/"); vga_write(nm);
    vga_write("  ("); print_int((int)(tot / 2048)); vga_write(" MiB, ");
    vga_write(block_disk_kind(target)); vga_write(")\n");
    vga_write("This erases ALL files on that disk.\n");
    vga_write("Proceed? (y/n) ");
    kb_readline(ans, sizeof(ans));
    if (!(ans[0] == 'y' || ans[0] == 'Y')) {
        vga_write("Aborted.\n");
        return;
    }

    /* ---- CatOS resource tag ---- */
    int had_tag = vol_tag_read(target, 0, 0) == 0;
    if (mark < 0) {
        vga_write("Mark /dev/"); vga_write(nm);
        vga_write(" as the CatOS resource disk (mounted at boot)? ");
        vga_write(had_tag ? "[Y/n] " : "[y/N] ");
        kb_readline(ans, sizeof(ans));
        if (ans[0] == 'y' || ans[0] == 'Y') mark = 1;
        else if (ans[0] == 'n' || ans[0] == 'N') mark = 0;
        else mark = had_tag;
    }

    vga_write("Writing FAT32 structures...\n");
    if (fs_format_disk(target) != 0) {
        /* fs_format_disk() verifies every write (MBR, BPB, FAT) before it
         * claims success, so this is a real disk problem, not a swallowed
         * error. */
        vga_write("format: FAILED - ");
        vga_write(fat_last_error());
        vga_write("\n  no volume was created.  'disk' / 'hwinfo' show what the drive\n"
                  "  reports; a read-only disk (frozen VM snapshot) can never be\n"
                  "  formatted -- attach a fresh virtual disk instead.\n");
        return;
    }

    vga_write("FAT32 volume formatted: ");
    print_int((int)(fat_cluster_size() / 512));
    vga_write(" sectors/cluster, ");
    print_int((int)fat_volume_clusters());
    vga_write(" clusters\n");
    vga_write("  mounted at /  (volume "); vga_write(fs_volume_name());
    vga_write(", /dev/"); vga_write(fs_volume_name()); vga_write(")\n");

    if (mark) {
        if (vol_tag_write(target, "CATOS") == 0) {
            vga_write("  resource tag written: this disk is the CatOS system volume\n"
                      "  (the next boot mounts it as / and uses its /bin apps).\n");
        } else {
            vga_write("  resource tag FAILED (the MBR could not be rewritten)\n");
        }
    } else if (had_tag) {
        vol_tag_clear(target);
        vga_write("  resource tag cleared\n");
    }
    vga_write("Top-level dirs: /dev /etc /bin /sbin /lib /usr /home\n"
              "                /root /tmp /var /proc /sys /mnt /boot\n");
    ce_install_builtins();      /* put /bin apps + /appdevelop docs on disk */
}

/* ---------- install: graphical panel --------------------------------- */
static void cmd_install(void) {
    int rc = install_run();
    if (rc < 0) {
        vga_write("install: no usable framebuffer for the panel\n");
        return;
    }
    if (rc == 0) {
        vga_write("install: done.\n");
        vga_write("  Reboot into the CatOS ISO; a tagged disk becomes the\n"
                  "  system volume automatically ('disk' shows the tag).\n");
    } else {
        vga_write("install: cancelled, nothing was changed.\n");
    }
}

/* ---------- usb ------------------------------------------------------ */
static void cmd_usb(char *arg) {
    if (arg && !strcmp_(arg, "rescan")) {
        int n = usb_rescan();
        vga_write("usb rescan: ");
        print_int(n);
        vga_write(" mass-storage device(s)\n");
        part_init();
        return;
    }
    int nc = usb_ctrl_count();
    if (nc == 0) {
        vga_write("usb: no UHCI controller\n");
        vga_write("  log: "); vga_write(usb_log()); vga_write("\n");
        return;
    }
    for (int i = 0; i < nc; i++) {
        vga_write("usb ctrl "); print_int(i); vga_write(" : ");
        vga_write(usb_ctrl_info(i)); vga_write("\n");
    }
    int n = usb_msc_count();
    vga_write("drives      : "); print_int(n); vga_write("\n");
    for (int i = 0; i < n; i++) {
        int d = -1;
        for (int k = 0; k < block_disk_count(); k++)
            if (block_disk_kind(k)[0] == 'u' && block_disk_hw(k) == i) d = k;
        vga_write("  usb"); print_int(i); vga_write(" : ");
        vga_write(usb_msc_name(i));
        vga_write("  "); print_int((int)(usb_msc_sectors(i) / 2048u)); vga_write(" MiB");
        if (d >= 0) {
            char nm[16]; block_disk_name(d, nm, sizeof(nm));
            vga_write("  -> /dev/"); vga_write(nm);
            vga_write(" ("); vga_write(disk_volume_desc(d)); vga_write(")");
            const char *tag = vol_tag_desc(d);
            if (tag[0]) { vga_write(" ["); vga_write(tag); vga_write("]"); }
        }
        vga_write("\n");
    }
    vga_write("log         : "); vga_write(usb_log()); vga_write("\n");
    if (n == 0) {
        vga_write("hint        : 'usb rescan' after plugging a stick in;\n"
                  "              UHCI only (no EHCI/xHCI yet)\n");
    }
}

/* ---------- nano-style full-screen editor ---------- */
#define ED_MAX_LINES 256
#define ED_MAX_COLS  79
#define ED_ROWS      23          /* content rows on screen (rows 1..23) */

static char ed_lines[ED_MAX_LINES][ED_MAX_COLS + 1];
static int  ed_nlines;
static int  ed_modified;
static int  ed_top;              /* first visible content line */
static int  ed_cx, ed_cy;        /* cursor column / content line */
static char ed_fname[FS_NAME_MAX];

static int ed_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* ---- flicker-free frame ---------------------------------------------
 * Compose the whole screen in a shadow buffer, then copy only the cells
 * that differ from what the card already displays.  The old code blanked
 * all 23 content rows and wrote them back on every keystroke; VGA memory
 * is scanned out continuously, so that full repaint was visible as a
 * flash.  Diffing turns a keystroke into one or two cell writes. */
static uint16_t ed_frame[25][80];

#define ED_ATTR(fg, bg) ((uint8_t)((fg) | ((bg) << 4)))

static void ed_put(int x, int y, char c, uint8_t fg, uint8_t bg) {
    if (x < 0 || x >= 80 || y < 0 || y >= 25) return;
    ed_frame[y][x] = (uint16_t)(uint8_t)c | ((uint16_t)ED_ATTR(fg, bg) << 8);
}

static void ed_fill_row(int y, uint8_t fg, uint8_t bg) {
    for (int x = 0; x < 80; x++) ed_put(x, y, ' ', fg, bg);
}

/* draw `s` at (x,y), clipped to the row; returns the column after it */
static int ed_puts(int x, int y, const char *s, uint8_t fg, uint8_t bg) {
    int n = 0;
    for (; s && s[n]; n++) ed_put(x + n, y, s[n], fg, bg);
    return n;
}

static void ed_present(void) {
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++) {
            uint16_t want = ed_frame[y][x];
            if (vga_get_cell(x, y) != want) vga_put_cell(x, y, want);
        }
}

/* message on the key bar.  Only row 24 is touched: writing the whole
 * shadow buffer here would splatter the rest of the screen the first time
 * a message is shown before the first full redraw. */
static void ed_msg(const char *m, uint8_t fg, uint8_t bg) {
    ed_fill_row(24, fg, bg);
    ed_puts(0, 24, m, fg, bg);
    for (int x = 0; x < 80; x++)
        if (vga_get_cell(x, 24) != ed_frame[24][x])
            vga_put_cell(x, 24, ed_frame[24][x]);
}

static void ed_status_msg(const char *m) {
    ed_msg(m, VGA_WHITE, VGA_LIGHT_BLUE);
}

static void ed_load(fs_entry_t *f) {
    ed_nlines = 0;
    int n = fs_line_count(f);
    char lb[ED_MAX_COLS + 2];
    for (int i = 0; i < n && i < ED_MAX_LINES; i++) {
        if (fs_get_line(f, i, lb, sizeof(lb)) == 0) {
            int l = ed_strlen(lb);
            if (l > ED_MAX_COLS) l = ED_MAX_COLS;
            for (int j = 0; j < l; j++) ed_lines[ed_nlines][j] = lb[j];
            ed_lines[ed_nlines][l] = 0;
            ed_nlines++;
        }
    }
    if (ed_nlines == 0) { ed_lines[0][0] = 0; ed_nlines = 1; }
    ed_modified = 0;
    ed_top = 0; ed_cx = 0; ed_cy = 0;
}

static int ed_save(fs_entry_t *f) {
    uint32_t total = 0;
    for (int i = 0; i < ed_nlines; i++) total += ed_strlen(ed_lines[i]) + 1;
    /* only the kernel RAM view is capped; the FAT32 file itself grows to any
     * size through the multi-cluster writer. */
    if (total > FS_BUFFER_MAX) return -1;
    fs_clear_file(f);
    for (int i = 0; i < ed_nlines; i++)
        if (fs_append_line(f, ed_lines[i]) != 0) return -1;
    if (fs_save(f) != 0) return -1;    /* write back to the FAT32 volume */
    ed_modified = 0;
    return 0;
}

static void ed_redraw(void) {
    /* row 0: title, file name, line count, modified marker */
    ed_fill_row(0, VGA_BLACK, VGA_LIGHT_GREY);
    int sx = 0;
    sx += ed_puts(sx, 0, "CatOS nano  ", VGA_BLACK, VGA_LIGHT_GREY);
    sx += ed_puts(sx, 0, ed_fname, VGA_BLACK, VGA_LIGHT_GREY);
    sx += ed_puts(sx, 0, "  ", VGA_BLACK, VGA_LIGHT_GREY);
    char tmp[24];
    itoa(ed_nlines, tmp, 0);
    sx += ed_puts(sx, 0, tmp, VGA_BLACK, VGA_LIGHT_GREY);
    sx += ed_puts(sx, 0, " lines", VGA_BLACK, VGA_LIGHT_GREY);
    if (ed_modified) ed_puts(sx, 0, "  [modified]", VGA_LIGHT_RED, VGA_LIGHT_GREY);

    /* rows 1..23: the text view */
    for (int r = 0; r < ED_ROWS; r++) {
        int y = 1 + r;
        ed_fill_row(y, VGA_LIGHT_GREY, VGA_BLACK);
        int ln = ed_top + r;
        if (ln < ed_nlines) ed_puts(0, y, ed_lines[ln], VGA_LIGHT_GREY, VGA_BLACK);
    }

    /* row 24: key bar */
    ed_fill_row(24, VGA_WHITE, VGA_LIGHT_BLUE);
    ed_puts(0, 24, "^G Help  ^O Save  ^X Exit  ^Q Quit!  ^K Del  ^U Clear",
            VGA_WHITE, VGA_LIGHT_BLUE);

    ed_present();

    int scr_y = 1 + (ed_cy - ed_top);
    if (scr_y < 1) scr_y = 1;
    if (scr_y > 23) scr_y = 23;
    vga_set_cursor((uint8_t)ed_cx, (uint8_t)scr_y);
}

static void ed_insert(char c) {
    char *ln = ed_lines[ed_cy];
    int l = ed_strlen(ln);
    if (l >= ED_MAX_COLS) { ed_status_msg("Line is full (max 79 chars)"); return; }
    for (int i = l; i > ed_cx; i--) ln[i] = ln[i - 1];
    ln[ed_cx] = c;
    ln[l + 1] = 0;
    ed_cx++;
}

static void ed_backspace(void) {
    char *ln = ed_lines[ed_cy];
    if (ed_cx > 0) {
        int l = ed_strlen(ln);
        for (int i = ed_cx - 1; i < l; i++) ln[i] = ln[i + 1];
        ed_cx--;
    } else if (ed_cy > 0) {
        char *prev = ed_lines[ed_cy - 1];
        int pl = ed_strlen(prev);
        char *cur = ed_lines[ed_cy];
        int cl = ed_strlen(cur);
        if (pl + cl > ED_MAX_COLS) cl = ED_MAX_COLS - pl;
        for (int i = 0; i < cl; i++) prev[pl + i] = cur[i];
        prev[pl + cl] = 0;
        for (int i = ed_cy; i < ed_nlines - 1; i++)
            for (int j = 0; j <= ED_MAX_COLS; j++) ed_lines[i][j] = ed_lines[i + 1][j];
        ed_nlines--;
        ed_cy--;
        ed_cx = pl;
    }
}

static void ed_delete(void) {
    char *ln = ed_lines[ed_cy];
    int l = ed_strlen(ln);
    if (ed_cx < l) {
        for (int i = ed_cx; i < l; i++) ln[i] = ln[i + 1];
    } else if (ed_cy < ed_nlines - 1) {
        char *next = ed_lines[ed_cy + 1];
        int nl = ed_strlen(next);
        if (l + nl > ED_MAX_COLS) nl = ED_MAX_COLS - l;
        for (int i = 0; i < nl; i++) ln[l + i] = next[i];
        ln[l + nl] = 0;
        for (int i = ed_cy + 1; i < ed_nlines - 1; i++)
            for (int j = 0; j <= ED_MAX_COLS; j++) ed_lines[i][j] = ed_lines[i + 1][j];
        ed_nlines--;
    }
}

static void ed_enter(void) {
    char *ln = ed_lines[ed_cy];
    int l = ed_strlen(ln);
    if (ed_nlines >= ED_MAX_LINES) { ed_status_msg("Too many lines (max 256)"); return; }
    for (int i = ed_nlines; i > ed_cy + 1; i--)
        for (int j = 0; j <= ED_MAX_COLS; j++) ed_lines[i][j] = ed_lines[i - 1][j];
    int start = ed_cx;
    if (start > l) start = l;
    char *newln = ed_lines[ed_cy + 1];
    int nl = 0;
    for (int i = start; i < l; i++) {
        newln[nl++] = ln[i];
        if (nl > ED_MAX_COLS) break;
    }
    newln[nl] = 0;
    ln[start] = 0;
    ed_nlines++;
    ed_cy++;
    ed_cx = 0;
}

static void ed_del_line(void) {
    for (int i = ed_cy; i < ed_nlines - 1; i++)
        for (int j = 0; j <= ED_MAX_COLS; j++) ed_lines[i][j] = ed_lines[i + 1][j];
    ed_nlines--;
    if (ed_nlines == 0) { ed_lines[0][0] = 0; ed_nlines = 1; }
    if (ed_cy > ed_nlines - 1) ed_cy = ed_nlines - 1;
    if (ed_cx > ed_strlen(ed_lines[ed_cy])) ed_cx = ed_strlen(ed_lines[ed_cy]);
}

/* Ask what to do about unsaved changes.  Returns 1 when the editor may
 * leave, 0 to stay.  The prompt goes on the key bar in white on red so it
 * cannot be missed (the old one-liner was easy to overlook and had no way
 * to say "leave without saving" other than knowing ^Y).
 * Do not use a yellow/white background here: in VGA text mode the
 * background uses bits 4..6 and bit 7 is BLINK, so a 16-colour background
 * such as VGA_YELLOW (14) makes the whole line blink -- half the time the
 * glyphs are hidden and the bar reads as empty. */
static int ed_confirm_exit(fs_entry_t *f) {
    if (!ed_modified) return 1;
    ed_msg("Save changes?   ^O = save and exit    ^Y = exit WITHOUT saving    ^C = cancel",
           VGA_WHITE, VGA_RED);
    for (;;) {
        int k = kb_getkey();
        if (k == 0x0F || k == 0x13) {              /* ^O / ^S: save then go */
            if (ed_save(f) != 0) {
                ed_status_msg("SAVE FAILED - file too large or disk full");
                return 0;
            }
            return 1;
        }
        if (k == 0x19) return 1;                   /* ^Y: discard */
        if (k == 0x03 || k == 27) {                /* ^C / Esc: stay */
            ed_redraw();
            return 0;
        }
    }
}

static void cmd_edit(const char *arg) {
    if (!*arg) { vga_write("usage: edit FILE\n"); return; }
    fs_entry_t *f = fs_create_file(arg);
    if (!f) { vga_write("edit: cannot create/open file\n"); return; }

    int fi = 0;
    while (arg[fi] && fi < FS_NAME_MAX - 1) { ed_fname[fi] = arg[fi]; fi++; }
    ed_fname[fi] = 0;

    ed_load(f);
    ed_redraw();

    for (;;) {
        int k = kb_getkey();

        if (k == 0x18) {                    /* ^X exit (asks when modified) */
            int had_changes = ed_modified;
            if (!ed_confirm_exit(f)) continue;
            /* ed_save() clears the flag; ^Y leaves it set */
            int discarded = had_changes && ed_modified;
            vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
            vga_clear();
            vga_write("edit: ");
            if (discarded) {
                vga_write(ed_fname);
                vga_write(" closed, changes dropped.\n");
            } else {
                vga_write("saved ");
                print_int(fs_file_size(f));
                vga_write(" bytes.\n");
            }
            return;
        }
        if (k == 0x11) {                    /* ^Q quit without saving */
            vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
            vga_clear();
            vga_write("edit: ");
            vga_write(ed_fname);
            vga_write(" closed, changes dropped.\n");
            return;
        }
        if (k == 0x0F || k == 0x13) {       /* ^O / ^S save */
            if (ed_save(f) != 0)
                ed_status_msg("SAVE FAILED: file too large for editor view or disk full");
            else
                ed_status_msg("Saved.");
            continue;
        }
        if (k == 0x07) {                    /* ^G help */
            ed_status_msg("^O/^S save  ^X exit  ^Q quit!  ^K del line  ^U clear  arrows  Del");
            continue;
        }
        if (k == 0x0B) { ed_del_line(); ed_modified = 1; ed_redraw(); continue; }  /* ^K */
        if (k == 0x15) {                    /* ^U clear all */
            ed_nlines = 1; ed_lines[0][0] = 0;
            ed_cy = 0; ed_cx = 0; ed_top = 0; ed_modified = 1; ed_redraw(); continue;
        }
        if (k == KB_UP)          { if (ed_cy > 0) ed_cy--; }
        else if (k == KB_DOWN)   { if (ed_cy < ed_nlines - 1) ed_cy++; }
        else if (k == KB_LEFT)   { if (ed_cx > 0) ed_cx--; }
        else if (k == KB_RIGHT)  { int l = ed_strlen(ed_lines[ed_cy]); if (ed_cx < l) ed_cx++; }
        else if (k == KB_HOME)   { ed_cx = 0; }
        else if (k == KB_END)    { ed_cx = ed_strlen(ed_lines[ed_cy]); }
        else if (k == KB_PGUP)   { ed_cy -= ED_ROWS; if (ed_cy < 0) ed_cy = 0; }
        else if (k == KB_PGDN)   { ed_cy += ED_ROWS; if (ed_cy > ed_nlines - 1) ed_cy = ed_nlines - 1; }
        else if (k == '\b')      { ed_backspace(); ed_modified = 1; }
        else if (k == KB_DEL)    { ed_delete(); ed_modified = 1; }
        else if (k == '\n')      { ed_enter(); ed_modified = 1; }
        else if (k >= 32 && k < 256) { ed_insert((char)k); ed_modified = 1; }

        int ll = ed_strlen(ed_lines[ed_cy]);
        if (ed_cx > ll) ed_cx = ll;
        if (ed_cy < ed_top) ed_top = ed_cy;
        if (ed_cy >= ed_top + ED_ROWS) ed_top = ed_cy - ED_ROWS + 1;
        ed_redraw();
    }
}

/* ---------- shell loop ---------- */
static char input[256];

static void prompt(void) {
    char pwd[160];
    fs_pwd(pwd, sizeof(pwd));
    if (fs_fs_ready()) {
        /* the volume name is the first thing you need to know after
         * 'cd /dev/hd1': hd1p1:/home/user$ */
        vga_set_fg(VGA_LIGHT_GREEN);
        vga_write(fs_volume_name());
    } else {
        vga_set_fg(VGA_LIGHT_GREEN);
        vga_write("catos");
    }
    vga_set_fg(VGA_LIGHT_BLUE);
    vga_write(":");
    vga_write(pwd);
    vga_write("$ ");
    vga_set_fg(VGA_WHITE);
}

/* show the NIC state on the boot screen (kernel's net_init line is
 * cleared by vga_clear, so this re-prints it for the user) */
static void net_boot_status(void) {
    extern int net_ready;
    if (net_ready) {
        vga_write("net: ");
        vga_write(net_adapter_name());
        vga_write(" up (");
        print_ip4(net_our_ip);            /* 10.0.2.15 in QEMU, VMware NAT otherwise */
        vga_write(") link=");
        print_int(net_link_up());
        vga_write("\n");
        return;
    }
    vga_write("net: no supported NIC (e1000 / pcnet / ne2000)\n");
    vga_write("probe: "); vga_write(net_probe_log()); vga_write("\n");
    vga_write("add to QEMU:  -netdev user,id=n0  -device e1000,netdev=n0\n");
}

/* Storage one-liner on the boot screen: backend + active disk, or the live
 * RAM-disk notice.  The kernel prints the same thing before vga_clear(), so
 * it has to be re-printed here for the user to ever see it. */
static void storage_boot_status(void) {
    vga_write("storage: ");
    if (block_is_ramdisk()) {
        vga_write("live session on a ");
        print_int((int)(block_ramdisk_bytes() / (1024u * 1024u)));
        vga_write(" MiB RAM disk (booted from ");
        vga_write(boot_medium_name());
        vga_write("; changes are lost on reboot)\n");
        return;
    }
    vga_write(hw_storage_summary());
    if (block_disk_count() > 0) {
        int d = block_cur_disk();
        if (d < 0) d = 0;
        char nm[16];
        block_disk_name(d, nm, sizeof(nm));
        vga_write("  /dev/"); vga_write(nm);
        vga_write(" "); print_int((int)(block_disk_sectors(d) / 2048u));
        vga_write(" MiB");
        if (part_is_gpt()) vga_write(" (GPT)");
        const char *tag = vol_tag_desc(d);
        if (tag[0]) {
            vga_write("  [resource disk ");
            vga_write(tag);
            vga_write("]");
        }
        if (block_disk_count() > 1) {
            vga_write("  +");
            print_int(block_disk_count() - 1);
            vga_write(" more (see 'disk')");
        }
    }
    vga_write("\n");
}

/* Guarantee the directories and default config files a fresh or previously
 * installed volume may be missing (desktop folder, autostart list, profile). */
static int has_sub_boot(const char *s, const char *sub) {
    for (int i = 0; s && s[i]; i++) {
        int k = 0;
        while (sub[k] && s[i + k] == sub[k]) k++;
        if (!sub[k]) return 1;
    }
    return 0;
}

static void ensure_sys_files(void) {
    if (!fs_fs_ready()) return;
    fs_mkdir("/home/user/Desktop");
    fs_mkdir("/home/user/Documents");
    fs_mkdir("/home/user/Pictures");
    fs_mkdir("/home/user/Music");
    fs_mkdir("/usr");
    fs_mkdir("/usr/bin");
    fs_mkdir("/usr/local");
    fs_mkdir("/usr/local/bin");
    char t[8];
    /* Per-volume Start menu: the desktop reads this from the mounted boot
     * volume (RAM disk on a CD live boot, the boot disk on a disk boot). */
    /* An empty/truncated file makes fs_read_text() return 0, not < 0 -- so
     * a zero-length startmenu used to pass this check and leave the Start
     * menu permanently blank (Calculator/Snake entries "disappeared").
     * Treat anything shorter than a single menu line as missing. */
    if (fs_read_text("/etc/startmenu", t, (int)sizeof(t) - 1) <= 4) {
        static const char sm[] =
            "# CatOS Start menu - one item per line: side|label|program|icon\r\n"
            "# side: left (white column) or right (glass column)\r\n"
            "# program: @builtin shortcut or a .ce name/path (cwd -> PATH -> /bin)\r\n"
            "left|My Computer|@computer|computer\r\n"
            "left|Terminal|@term|terminal\r\n"
            "left|Editor|@editor|editor\r\n"
            "left|Calculator|calc|calc\r\n"
            "left|Snake|snake|games\r\n"
            "left|Settings|@settings|settings\r\n"
            "left|About CatOS|@about|info\r\n"
            "right|Documents|@docs|docs\r\n"
            "right|Pictures|@pictures|pictures\r\n"
            "right|Music|@music|music\r\n"
            "right|Computer|@computer|computer\r\n"
            "right|Control Panel|@control|control\r\n"
            "right|Help and Support|@help|help\r\n";
        fs_write_raw("/etc/startmenu", sm, sizeof(sm) - 1);
    }
    /* Pinned taskbar launchers: /etc/taskbar/*.cl, one shortcut per line
     * (label|target|icon).  Seeded with the programs users ask for most;
     * add/remove .cl files at runtime and the desktop reloads them. */
    fs_mkdir("/etc/taskbar");
    if (fs_read_text("/etc/taskbar/apps.cl", t, (int)sizeof(t) - 1) <= 4) {
        static const char cl[] =
            "# CatOS taskbar launchers - one per line: label|target|icon\r\n"
            "# icon: computer terminal editor folder settings calc info docs\r\n"
            "#       pictures music games help control devices app\r\n"
            "Calc|calc|calc\r\n"
            "Snake|snake|games\r\n"
            "Terminal|@term|terminal\r\n"
            "My Computer|@computer|computer\r\n";
        fs_write_raw("/etc/taskbar/apps.cl", cl, sizeof(cl) - 1);
    }
    if (fs_read_text("/etc/autostart", t, (int)sizeof(t) - 1) <= 4) {
        static const char au[] =
            "# CatOS boot autostart - one program path per line.\r\n"
            "# Lines starting with # are comments.  Examples://r//n"
            "# /bin/sensordrv.ce\r\n"
            "# Drivers installed with drvinstall live in /etc/drivers.conf\r\n";
        fs_write_raw("/etc/autostart", au, sizeof(au) - 1);
    }
    if (fs_read_text("/etc/drivers.conf", t, (int)sizeof(t) - 1) <= 4) {
        static const char dc[] =
            "# CatOS drivers.conf - one path|name line per autoloaded driver\r\n"
            "# (managed by the drvinstall / drvuninstall commands)\r\n";
        fs_write_raw("/etc/drivers.conf", dc, sizeof(dc) - 1);
    }
    static char pb[512];
    int pn = fs_read_text("/etc/profile", pb, (int)sizeof(pb) - 80);
    if (pn <= 4) {
        static const char prof[] =
            "# CatOS shell profile - applied at every boot\r\n"
            "PATH=/bin:/usr/bin:/usr/local/bin\r\n"
            "HOME=/home/user\r\n"
            "SHELL=/bin/sh.ce\r\n"
            "EDITOR=/bin/editor.ce\r\n"
            "export PATH HOME SHELL EDITOR\r\n";
        fs_write_raw("/etc/profile", prof, sizeof(prof) - 1);
    } else {
        pb[pn] = 0;
        if (!has_sub_boot(pb, "EDITOR=")) {
            static const char add[] =
                "PATH=/bin:/usr/bin:/usr/local/bin\r\n"
                "EDITOR=/bin/editor.ce\r\n"
                "export PATH EDITOR\r\n";
            int o = pn;
            if (o > 0 && pb[o - 1] != '\n' && o < (int)sizeof(pb) - 1) pb[o++] = '\n';
            for (int i = 0; add[i] && o < (int)sizeof(pb) - 1; i++) pb[o++] = add[i];
            fs_write_raw("/etc/profile", pb, (uint32_t)o);
        }
    }
}

/* Run the programs listed in /etc/autostart, each in its own background
 * process (like a Unix rc.local).  One path per line, arguments allowed. */
static void boot_autostart(void) {
    static char buf[768];
    if (!fs_fs_ready()) return;
    int n = fs_read_text("/etc/autostart", buf, (int)sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    int started = 0;
    char *p = buf;
    while (*p) {
        char *e = p;
        while (*e && *e != '\n' && *e != '\r') e++;
        char save = *e;
        *e = 0;
        char *line = p;
        while (*line == ' ' || *line == '\t') line++;
        if (*line && *line != '#') {
            char *w[7];
            int nw = split_words(line, w, 7);
            if (nw > 0 && w[0][0] != '@') {
                char path[160];
                /* Same cwd -> PATH -> /bin rule as the shell, volume-local
                 * to the boot root the autostart file came from. */
                if (fs_which(w[0], path, (int)sizeof(path)) == 0) {
                    w[0] = path;
                    int pid = proc_spawn(path, nw, w);
                    if (pid > 0) started++;
                }
            }
        }
        *e = save;
        if (save == 0) break;
        p = e + 1;
    }
    if (started > 0) {
        vga_write("autostart: ");
        print_int(started);
        vga_write(" program(s) started from /etc/autostart\n");
    }
}

void shell_run(void) {
    mbi = (multiboot_info_t *)multiboot_info_ptr;

    bootsplash_step(100, "starting the shell");
    bootsplash_done();               /* clean console for the banner */
    dbg("[sh] clear\n");
    fs_init();
    dbg("[sh] fs_init\n");
    /* Default root: land on the installed system on hd0 (disk 0) so the user
     * does not have to type `cd /dev/hd0` by hand after every boot.  Only
     * switch when hd0 actually holds a mountable FAT32 volume; if hd0 is
     * blank or absent, keep whatever root the boot medium selected (a CD
     * boot still gets its live RAM-disk session).  fs_switch_disk() falls
     * back to the original disk on failure, so this never leaves us with no
     * volume mounted. */
    int auto_hd0 = 0;
    if (block_disk_count() > 0) {
        int orig = block_cur_disk();
        if (orig != 0 && fs_switch_disk(0) == 0)
            auto_hd0 = 1;
        else if (orig != 0)
            fs_switch_disk(orig);       /* restore the boot-medium root */
    }
    if (fs_fs_ready() && fs_volume_disk() >= 0) {
        vga_write("boot: root volume /dev/");
        vga_write(fs_volume_name());
        if (auto_hd0) vga_write(" (hd0)");
        else if (block_is_ramdisk()) vga_write(" (live RAM disk)");
        vga_write("\n");
        klog_add("BOOT", auto_hd0 ? "auto-root: hd0" : "boot-medium root volume");
    } else {
        vga_write("boot: live session (no mountable volume)\n");
        klog_add("BOOT", "live session, no volume");
    }
    /* A disk that was never partitioned/format-ted (brand new QEMU/VMware
     * SATA disk, or the freshly built CD-ROM RAM disk) has nothing to mount,
     * so every file command would fail.  Format the CURRENT boot volume on
     * the spot -- nothing can be lost on a blank disk. */
    int autofmt = 0;
    if (!fs_fs_ready() && block_disk_count() > 0 && block_is_blank_disk()) {
        /* A blank disk is being turned into a volume: if it was tagged as
         * the resource disk, keep the tag (fat_mkfs zeroes the MBR). */
        int keep_tag = vol_tag_read(block_cur_disk(), 0, 0) == 0;
        /* fs_format() checks every write, so a disk that cannot take a
         * volume is reported instead of looking formatted-but-empty. */
        if (fs_format() == 0) {
            autofmt = 1;
            if (keep_tag) vol_tag_write(block_cur_disk(), "CATOS");
        } else {
            vga_write("storage: could not create a volume - ");
            vga_write(fat_last_error());
            vga_write("\n");
        }
    }
    ce_init();
    dbg("[sh] ce_init\n");
    cmd_about();
    dbg("[sh] about\n");
    net_boot_status();
    dbg("[sh] netstat\n");
    storage_boot_status();
    /* Phase 5: now that a volume is mounted, pull in the log saved by the
     * previous boot so `dmesg -p` can show how that session ended. */
    klog_load_prev();
    auth_load();                /* persistent accounts from /etc/passwd */
    perm_load();                /* Phase 12: file owner/mode table */
    /* After the account table: HOME/USER are read from it, and /etc/profile
     * is applied on top of the built-in defaults. */
    env_init();
    /* Phase 9b: run every driver recorded in /etc/drivers.conf */
    {
        int nd = driver_autoload();
        if (nd > 0) {
            vga_write("drivers: autoloaded ");
            print_int(nd);
            vga_write(" from /etc/drivers.conf\n");
        }
    }
    sysmode_probe();            /* live CD vs installed disk */
    sysmode_banner();
    /* Phase 5c: if the marker still says dirty, the last session died
     * without unmounting -- tell the user to check the volume. */
    if (recovery_was_dirty()) {
        vga_write("recovery: previous shutdown was UNCLEAN - run fsck -r\n");
        klog_add("RECOVERY", "previous shutdown was UNCLEAN");
    }
    recovery_mark_dirty();      /* until a clean shutdown clears it */
    if (autofmt) {
        vga_write("storage: blank disk -> FAT32 created automatically (/dev/");
        vga_write(block_is_ramdisk() ? "ram0p1" : part_dev_name(0));
        vga_write(")\n");
    }
    if (!fs_fs_ready()) {
        vga_write("\n[!] No usable FAT32 volume.  ");
        vga_write(fat_last_error());
        vga_write("\n    'format' creates one (erases the disk), 'disk' shows what was found.\n");
    } else {
        ce_install_builtins();      /* fallback: install built-in apps at boot */
    }
    if (fs_fs_ready()) {
        /* /dev is a real FAT directory so `ls /` shows it and `cd /dev`
         * works; its children are virtual devices served by devfs.c.
         * /home/user is the login directory for the shell and the CDE. */
        fs_mkdir("/dev");
        fs_mkdir("/home");
        fs_mkdir("/home/user");
        fs_mkdir("/home/user/Desktop");
        fs_chdir("/home/user");    /* prompt() prints fs_pwd() */
        ensure_sys_files();
        boot_autostart();
    }
    dbg("[sh] install\n");
    vga_write("\nType 'help' for a list of commands.\n\n");
    dbg("[sh] prompt\n");

    while (1) {
        prompt();
        kb_readline(input, sizeof(input));
        shell_exec_line(input, 0);
    }
}

/* Execute one command line.  Both the text console and the GUI terminal
 * (via sys_shell's capture) come through here, so the terminal really is
 * the full shell rather than a look-alike with a reimplemented subset. */
static int chain_depth;

int shell_exec_line(const char *line, int nested) {
    char local[512];
    int li = 0;
    if (!line) return -1;
    for (; li < (int)sizeof(local) - 1 && line[li]; li++) local[li] = line[li];
    local[li] = 0;

    /* `cmd1 && cmd2` and `cmd1 || cmd2`: split at the first separator that
     * is not inside quotes, run the left side, then decide about the right.
     * Recursion depth is capped so a pathological line cannot blow the
     * kernel stack. */
    if (chain_depth < 8) {
        char *sep = 0;
        int is_and = 0;
        for (char *p = local; *p; p++) {
            if (*p == '"' || *p == '\'') {
                char q = *p++;
                while (*p && *p != q) p++;
                if (!*p) break;
                continue;
            }
            if (p[0] == '&' && p[1] == '&') { sep = p; is_and = 1; break; }
            if (p[0] == '|' && p[1] == '|') { sep = p; is_and = 0; break; }
        }
        if (sep) {
            char rest[512];
            char *r = sep + 2;
            int k = 0;
            *sep = 0;
            while (*r == ' ') r++;
            while (r[k] && k < (int)sizeof(rest) - 1) { rest[k] = r[k]; k++; }
            rest[k] = 0;

            g_status = 0;
            chain_depth++;
            shell_exec_line(local, nested);
            int st = g_status;
            chain_depth--;
            if (is_and && st != 0) return st;      /* skip: left failed */
            if (!is_and && st == 0) return st;     /* skip: left succeeded */
            chain_depth++;
            shell_exec_line(rest, nested);
            chain_depth--;
            return g_status;
        }
    }

    {
        /* Split first token */
        char *cmd = local;
        while (*cmd == ' ') cmd++;
        char *arg = cmd;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg = 0; arg++; while (*arg == ' ') arg++; }

        if (!*cmd) return 0;

        /* Commands that need the text console, block for keys, re-enter the
         * GUI or destroy the volume must not run nested inside the CDE. */
        if (nested) {
            if (!strcmp_(cmd, "edit")) {
                vga_write("edit: use the desktop Editor window\n");
                return 0;
            }
            static const char *blocked[] = {
                "desktop", "gfxtest", "format", "install", "hang", "fault",
                "memtest", "pagesweep", "synctest", "iptest", "spawn", 0
            };
            for (int i = 0; blocked[i]; i++)
                if (!strcmp_(cmd, blocked[i])) {
                    vga_write(cmd);
                    vga_write(": not available in the desktop terminal\n");
                    return 0;
                }
        }

        /* Phase 4: privileged commands require uid 0.  `mount` with an
         * argument switches volumes; bare `mount` (read-only ISO) is safe. */
        {
            int privileged = !strcmp_(cmd, "format") || !strcmp_(cmd, "install") ||
                             !strcmp_(cmd, "su");
            if (!strcmp_(cmd, "mount") && *arg) privileged = 1;
            if (!strcmp_(cmd, "kill")) privileged = 1;
            if (!strcmp_(cmd, "useradd") || !strcmp_(cmd, "userdel")) privileged = 1;
            if (!strcmp_(cmd, "jtest")) privileged = 1;
            if (!strcmp_(cmd, "drvunload")) privileged = 1;
            if (!strcmp_(cmd, "drvinstall")) privileged = 1;
            if (!strcmp_(cmd, "drvuninstall")) privileged = 1;
            if (!strcmp_(cmd, "chown")) privileged = 1;
            /* fsck -r writes to the FAT: root only */
            if (!strcmp_(cmd, "fsck") && *arg) privileged = 1;
            if (privileged && auth_uid() != UID_ROOT) {
                vga_write(cmd);
                vga_write(": permission denied (root only)\n");
                audit_log("deny cmd", cmd);
                return 0;
            }
        }

        if (!strcmp_(cmd, "help"))          { vga_page_begin(); cmd_help(arg); vga_page_end(); }
        else if (!strcmp_(cmd, "clear"))      vga_clear();
        else if (!strcmp_(cmd, "echo")) {
            char eb[256];
            env_expand(arg, eb, (int)sizeof(eb));
            vga_write(eb); vga_write("\n");
        }
        else if (!strcmp_(cmd, "about"))      cmd_about();
        else if (!strcmp_(cmd, "uname"))      cmd_uname();
        else if (!strcmp_(cmd, "clock"))      cmd_clock(arg);
        else if (!strcmp_(cmd, "date"))       cmd_date();
        else if (!strcmp_(cmd, "mem"))        cmd_mem();
        else if (!strcmp_(cmd, "disk"))       cmd_disk(arg);
        else if (!strcmp_(cmd, "hwinfo") || !strcmp_(cmd, "hw")) {
            vga_page_begin();
            hw_print();
            vga_page_end();
        }
        else if (!strcmp_(cmd, "mount"))      { if (*arg) cmd_partmount(arg); else cmd_mount(); }
        else if (!strcmp_(cmd, "cpu"))        cmd_cpu();
        else if (!strcmp_(cmd, "lmtest"))     cmd_lmtest();
        else if (!strcmp_(cmd, "lm64test"))   cmd_lm64test();
        else if (!strcmp_(cmd, "run64"))      cmd_run64(arg);
        else if (!strcmp_(cmd, "smptest"))    cmd_smptest();
        else if (!strcmp_(cmd, "memtest"))    cmd_memtest();
        else if (!strcmp_(cmd, "pagesweep"))  cmd_pagesweep();
        else if (!strcmp_(cmd, "synctest"))   cmd_synctest();
        else if (!strcmp_(cmd, "iptest"))     cmd_iptest();
        else if (!strcmp_(cmd, "whoami") || !strcmp_(cmd, "id")) cmd_whoami();
        else if (!strcmp_(cmd, "login"))      cmd_login(arg);
        else if (!strcmp_(cmd, "su"))         cmd_su(arg);
        else if (!strcmp_(cmd, "audit"))      cmd_audit();
        else if (!strcmp_(cmd, "users"))      cmd_users();
        else if (!strcmp_(cmd, "useradd"))    cmd_useradd(arg);
        else if (!strcmp_(cmd, "userdel"))    cmd_userdel(arg);
        else if (!strcmp_(cmd, "passwd"))     cmd_passwd(arg);
        else if (!strcmp_(cmd, "dmesg"))      cmd_dmesg(arg);
        else if (!strcmp_(cmd, "fsck"))       cmd_fsck(arg);
        else if (!strcmp_(cmd, "journal"))    cmd_journal();
        else if (!strcmp_(cmd, "nettcp"))     cmd_nettcp();
        else if (!strcmp_(cmd, "version"))    cmd_version();
        else if (!strcmp_(cmd, "apiprobe"))   cmd_apiprobe();
        else if (!strcmp_(cmd, "threads"))    cmd_threads();
        else if (!strcmp_(cmd, "rtxtest"))    cmd_rtxtest();
        else if (!strcmp_(cmd, "chmod"))      cmd_chmod(arg);
        else if (!strcmp_(cmd, "chown"))      cmd_chown(arg);
        else if (!strcmp_(cmd, "perms"))      cmd_perms();
        else if (!strcmp_(cmd, "drivers"))    cmd_drivers();
        else if (!strcmp_(cmd, "drvload"))    cmd_drvload(arg);
        else if (!strcmp_(cmd, "drvunload"))  cmd_drvunload(arg);
        else if (!strcmp_(cmd, "drvinstall"))   cmd_drvinstall(arg);
        else if (!strcmp_(cmd, "drvuninstall")) cmd_drvuninstall(arg);
        else if (!strcmp_(cmd, "drvconf"))      cmd_drvconf();
        else if (!strcmp_(cmd, "irqtest"))     cmd_irqtest();
        else if (!strcmp_(cmd, "irqstat"))     cmd_irqstat();
        else if (!strcmp_(cmd, "theme"))       cmd_theme(arg);
        else if (!strcmp_(cmd, "export"))      cmd_export(arg);
        else if (!strcmp_(cmd, "env"))         cmd_env();
        else if (!strcmp_(cmd, "deskadd"))     cmd_deskadd(arg);
        else if (!strcmp_(cmd, "desklist"))    cmd_desklist();
        else if (!strcmp_(cmd, "deskdel"))     cmd_deskdel(arg);
        else if (!strcmp_(cmd, "jtest"))      cmd_jtest();
        else if (!strcmp_(cmd, "ps"))         { vga_page_begin(); proc_list(); vga_page_end(); }
        else if (!strcmp_(cmd, "kill"))        cmd_kill(arg);
        else if (!strcmp_(cmd, "spawn"))       cmd_spawn(arg);
        else if (!strcmp_(cmd, "fault"))       cmd_fault();
        else if (!strcmp_(cmd, "reboot"))    cmd_reboot();
        else if (!strcmp_(cmd, "shutdown") || !strcmp_(cmd, "poweroff"))
                                             cmd_shutdown();
        else if (!strcmp_(cmd, "hang"))      cmd_hang();
        else if (!strcmp_(cmd, "bsod"))      kernel_panic("Manual panic: bsod command issued from the shell.");
        else if (!strcmp_(cmd, "dir") || !strcmp_(cmd, "ls")) {
            /* /cd lives in the ISO9660 mount and works without FAT */
            int on_cd = (*arg == '/' && arg[1] == 'c' && arg[2] == 'd' &&
                         (arg[3] == 0 || arg[3] == '/'));
            int on_dev = (*arg == '/' && arg[1] == 'd' && arg[2] == 'e' &&
                          arg[3] == 'v' && (arg[4] == 0 || arg[4] == '/'));
            if (!on_cd && !on_dev && !fs_fs_ready() && !fs_ensure_mounted()) {
                vga_write("ls: no filesystem mounted - ");
                vga_write(fat_last_error());
                vga_write("\n");
            } else {
                vga_page_begin();
                vfs_list(*arg ? arg : 0);
                vga_page_end();
            }
        }
        else if (!strcmp_(cmd, "cd"))         cmd_cd(arg);
        else if (!strcmp_(cmd, "pwd"))        cmd_pwd();
        else if (!strcmp_(cmd, "mkdir"))      cmd_mkdir(arg);
        else if (!strcmp_(cmd, "touch"))      cmd_touch(arg);
        else if (!strcmp_(cmd, "rm"))         cmd_rm(arg);
        else if (!strcmp_(cmd, "cp"))         cmd_cp(arg, 0);
        else if (!strcmp_(cmd, "mv"))         cmd_cp(arg, 1);
        else if (!strcmp_(cmd, "cat"))        { vga_page_begin(); cmd_cat(arg); vga_page_end(); }
        else if (!strcmp_(cmd, "mount"))      cmd_mount();
        else if (!strcmp_(cmd, "socktest"))   cmd_socktest(arg);
        else if (!strcmp_(cmd, "umount"))     cmd_umount();
        else if (!strcmp_(cmd, "df"))         cmd_df();
        else if (!strcmp_(cmd, "format"))     cmd_format(arg);
        else if (!strcmp_(cmd, "install"))    cmd_install();
        else if (!strcmp_(cmd, "usb"))        cmd_usb(arg);
        else if (!strcmp_(cmd, "edit"))      { if (nested) vga_write("edit: desktop Editor\n"); else cmd_edit(arg); }
        else if (!strcmp_(cmd, "run"))        { if (nested && !cde_guest_active() && gui_unsafe_prog(arg)) { vga_write("run: graphical app - use the text console\n"); } else cmd_run(arg, nested); }
        else if (!strcmp_(cmd, "which"))      cmd_which(arg);
        else if (!strcmp_(cmd, "desktop"))    cmd_desktop();
        else if (!strcmp_(cmd, "gfxtest"))    cmd_gfxtest();
        else if (!strcmp_(cmd, "curl"))        cmd_curl(arg);
        else if (!strcmp_(cmd, "ping"))        cmd_ping(arg);
        else if (!strcmp_(cmd, "dns"))         cmd_dns(arg);
        else if (!strcmp_(cmd, "udp"))         cmd_udp(arg);
        else if (!strcmp_(cmd, "nettest"))     cmd_nettest(arg);
        else if (!strcmp_(cmd, "ifconfig"))    cmd_ifconfig(arg);
        else if (!strcmp_(cmd, "netdiag"))     cmd_netdiag(arg);
        else if (!strcmp_(cmd, "color")) {
            int c = 0;
            while (*arg >= '0' && *arg <= '9') { c = c * 10 + (*arg - '0'); arg++; }
            if (c >= 0 && c <= 15) vga_set_fg(c);
            else vga_write("usage: color 0..15\n");
        }
        else {
            /* not a builtin: current-dir program, then /bin (PATH), else
             * report an unknown command */
            char *argv[16];
            int argc = 1;
            argv[0] = cmd;
            argc += split_words(arg, argv + 1, 15);
            if (!cde_guest_active() && gui_unsafe_prog(cmd) && nested) {
                vga_write(cmd);
                vga_write(": graphical app - start it from the text console\n");
                return 0;
            }
            if (run_from_path(cmd, argv, argc, nested) != 0) {
                vga_write("catos: unknown command: ");
                vga_write(cmd); vga_write("\n");
            }
        }
        return 0;
    }
}

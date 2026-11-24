/* hwinfo.c - hardware inventory for the `hwinfo` command and the boot
 * screen.  Everything here is read-only: CPUID, the multiboot memory map,
 * the PCI configuration space, the block layer and the RTC. */
#include "hwinfo.h"
#include "vga.h"
#include "mm.h"
#include "pci.h"
#include "block.h"
#include "part.h"
#include "ahci.h"
#include "smp.h"
#include "net.h"
#include "rtc.h"
#include "gfx.h"
#include <stdint.h>

extern uint32_t multiboot_info_ptr;
extern int net_ready;

/* the first fields of the multiboot info block that we actually read */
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
} mb_info_t;

/* ---- tiny printing helpers ---- */
static void put_dec(uint32_t v) {
    char b[11]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) vga_putc(b[--n]);
}
static void put_hex(uint32_t v, int digits) {
    const char *h = "0123456789abcdef";
    int started = 0;
    for (int i = (digits - 1) * 4; i >= 0; i -= 4) {
        int d = (int)((v >> i) & 0xF);
        if (!started && !d && i > 0) continue;
        started = 1;
        vga_putc(h[d]);
    }
}
/* fixed-width hex: MAC octets and PCI ids must keep their leading zeros */
static void put_hexp(uint32_t v, int digits) {
    const char *h = "0123456789abcdef";
    for (int i = (digits - 1) * 4; i >= 0; i -= 4)
        vga_putc(h[(v >> i) & 0xF]);
}
static void put_pad(const char *s, int width) {
    int n = 0;
    while (s && s[n]) n++;
    if (n > width) n = width;
    for (int i = 0; i < n; i++) vga_putc(s[i]);
    for (int i = n; i < width; i++) vga_putc(' ');
}

/* zero-padded two-digit field */
static void put_2d(uint32_t v) {
    if (v < 10) vga_putc('0');
    put_dec(v);
}

/* ---- CPUID ---- */
static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                              : "a"(leaf), "c"(0));
}

static char brand_buf[49];

static void cpu_brand_fill(void) {
    uint32_t a, b, c, d;
    brand_buf[0] = 0;
    cpuid(0x80000000u, &a, &b, &c, &d);
    if (a < 0x80000004u) return;
    uint32_t *w = (uint32_t *)brand_buf;
    for (uint32_t leaf = 0x80000002u; leaf <= 0x80000004u; leaf++) {
        cpuid(leaf, &a, &b, &c, &d);
        *w++ = a; *w++ = b; *w++ = c; *w++ = d;
    }
    brand_buf[48] = 0;
    /* collapse the leading spaces Intel pads the brand string with */
    int i = 0, k = 0;
    while (brand_buf[i] == ' ') i++;
    while (brand_buf[i]) brand_buf[k++] = brand_buf[i++];
    brand_buf[k] = 0;
}

const char *hw_cpu_brand(void) {
    if (!brand_buf[0]) cpu_brand_fill();
    return brand_buf;
}

/* ---- PCI class names (the ones a normal PC actually has) ---- */
static const char *pci_class_name(uint8_t cls, uint8_t sub) {
    if (cls == 0x00) return "host bridge";
    if (cls == 0x01) {
        if (sub == 0x00) return "SCSI controller";
        if (sub == 0x01) return "IDE controller";
        if (sub == 0x06) return "SATA controller";
        if (sub == 0x07) return "SAS controller";
        if (sub == 0x08) return "NVMe controller";
        return "storage";
    }
    if (cls == 0x02) return "ethernet";
    if (cls == 0x03) return "VGA display";
    if (cls == 0x04) return "multimedia";
    if (cls == 0x05) return "memory controller";
    if (cls == 0x06) {
        if (sub == 0x01) return "ISA bridge";
        if (sub == 0x04) return "PCI bridge";
        return "bridge";
    }
    if (cls == 0x0C) {
        if (sub == 0x03) return "USB controller";
        if (sub == 0x05) return "SMBus";
        return "serial bus";
    }
    if (cls == 0x08) return "system peripheral";
    return "";
}

static void print_pci(void) {
    vga_write("-- PCI bus --\n");
    int count = 0;
    for (uint16_t b = 0; b < 8; b++) {
        for (uint8_t d = 0; d < 32; d++) {
            for (uint8_t f = 0; f < 8; f++) {
                uint32_t id = pci_cfg_read((uint8_t)b, d, f, 0);
                if ((id & 0xFFFFu) == PCI_VENDOR_INVALID) continue;
                uint32_t cc = pci_cfg_read((uint8_t)b, d, f, 0x08);
                uint8_t cls = (uint8_t)(cc >> 24);
                uint8_t sub = (uint8_t)(cc >> 16);
                uint8_t prg = (uint8_t)(cc >> 8);
                vga_write("  ");
                put_hexp(b, 2); vga_putc(':');
                put_hexp(d, 2); vga_putc('.');
                put_hexp(f, 1);
                vga_write("  ");
                put_hexp(id & 0xFFFFu, 4); vga_putc(':');
                put_hexp((id >> 16) & 0xFFFFu, 4);
                vga_write("  ");                put_hex(cls, 2); vga_putc(':');
                put_hex(sub, 2); vga_putc(':');
                put_hex(prg, 2);
                vga_write("  ");
                vga_write(pci_class_name(cls, sub));
                if (cls == 0x01 && sub == 0x08)
                    vga_write("  [!] no NVMe driver in CatOS");
                else if (cls == 0x01 && (sub == 0x00 || sub == 0x07))
                    vga_write("  [!] no SCSI/SAS driver - use SATA or IDE");
                vga_write("\n");
                count++;
            }
        }
    }
    if (!count) vga_write("  none\n");
}

static void print_storage(void) {
    vga_write("-- storage --\n");
    vga_write("  backend   : "); vga_write(block_backend());
    if (block_is_ramdisk()) {
        vga_write(" (live RAM disk, ");
        put_dec(block_ramdisk_bytes() / (1024u * 1024u));
        vga_write(" MiB)");
    }
    vga_write("\n");

    int nc = ahci_ctrl_count();
    if (nc > 0) {
        vga_write("  SATA/AHCI : ");
        put_dec((uint32_t)nc); vga_write(" controller(s)\n");
        for (int i = 0; i < nc; i++) {
            vga_write("    ctrl"); put_dec((uint32_t)i);
            vga_write(" ");
            put_hex(ahci_ctrl_vendor(i), 4); vga_putc(':');
            put_hex(ahci_ctrl_device(i), 4);
            vga_write("  ports=0x");
            put_hex(ahci_ctrl_pi(i), 2);
            vga_write("\n");
        }
    } else {
        vga_write("  SATA/AHCI : no controller");
        if (block_disk_count() > 0 && !block_is_ramdisk())
            vga_write("  (legacy IDE path)");
        vga_write("\n");
    }

    int nd = block_disk_count();
    vga_write("  disks     : "); put_dec((uint32_t)nd); vga_write("\n");
    for (int d = 0; d < nd; d++) {
        char nm[16];
        block_disk_name(d, nm, sizeof(nm));
        vga_write("    "); put_pad(nm, 8);
        put_dec(block_disk_sectors(d) / 2048u);
        vga_write(" MiB  ");
        vga_write(block_disk_kind(d));
        if (d == block_cur_disk()) vga_write("  *active*");
        if (block_disk_kind(d)[0] == 'a' && block_disk_kind(d)[1] == 'h') {
            int hw = block_disk_hw(d);
            int pc = ahci_port_ctrl(hw), pp = ahci_port_phys(hw);
            vga_write("  ctrl"); put_dec((uint32_t)(pc < 0 ? 0 : pc));
            vga_putc('/'); vga_write("p"); put_dec((uint32_t)(pp < 0 ? 0 : pp));
            const char *model = ahci_port_model(hw);
            if (model && *model) { vga_write("  \""); vga_write(model); vga_putc('"'); }
        }
        vga_write("\n");
    }

    int np = part_count();
    vga_write("  table     : ");
    if (!np) vga_write("none (unformatted - use 'format')\n");
    else {
        vga_write(part_is_gpt() ? "GPT\n" : "MBR\n");
        for (int i = 0; i < np; i++) {
            part_ent_t *pe = part_get(i);
            if (!pe || !pe->valid) continue;
            vga_write("    /dev/"); put_pad(part_dev_name(i), 8);
            vga_write("type=0x"); put_hex(pe->type, 2);
            vga_write("  start="); put_dec(pe->start_lba);
            vga_write("  "); put_dec(pe->sectors / 2048u); vga_write(" MiB");
            if (pe->type == 0x0B || pe->type == 0x0C || pe->type == 0x07)
                vga_write("  (FAT/NTFS candidate)");
            vga_write("\n");
        }
    }
}

static void print_cpu(void) {
    uint32_t a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    char vendor[13];
    vendor[0] = (char)(b & 0xFF); vendor[1] = (char)((b >> 8) & 0xFF);
    vendor[2] = (char)((b >> 16) & 0xFF); vendor[3] = (char)((b >> 24) & 0xFF);
    vendor[4] = (char)(d & 0xFF); vendor[5] = (char)((d >> 8) & 0xFF);
    vendor[6] = (char)((d >> 16) & 0xFF); vendor[7] = (char)((d >> 24) & 0xFF);
    vendor[8] = (char)(c & 0xFF); vendor[9] = (char)((c >> 8) & 0xFF);
    vendor[10] = (char)((c >> 16) & 0xFF); vendor[11] = (char)((c >> 24) & 0xFF);
    vendor[12] = 0;

    vga_write("-- CPU --\n");
    vga_write("  vendor    : "); vga_write(vendor);
    vga_write("  (cpu max leaf 0x"); put_hex(a, 4); vga_write(")\n");
    vga_write("  brand     : "); vga_write(hw_cpu_brand()); vga_write("\n");

    if (a >= 1) {
        cpuid(1, &a, &b, &c, &d);
        uint32_t stepping = a & 0xF;
        uint32_t model    = (a >> 4) & 0xF;
        uint32_t family   = (a >> 8) & 0xF;
        uint32_t extmodel = (a >> 16) & 0xF;
        uint32_t extfam   = (a >> 20) & 0xFF;
        if (family == 0xF) family += extfam;
        if (family == 6 || family == 0xF) model += extmodel << 4;

        vga_write("  family    : "); put_dec(family);
        vga_write("  model "); put_dec(model);
        vga_write("  stepping "); put_dec(stepping);
        vga_write("  (0x"); put_hex(a, 8); vga_write(")\n");

        vga_write("  features  :");
        if (d & (1u << 0))  vga_write(" FPU");
        if (d & (1u << 4))  vga_write(" TSC");
        if (d & (1u << 6))  vga_write(" PAE");
        if (d & (1u << 9))  vga_write(" CX8");
        if (d & (1u << 15)) vga_write(" CMOV");
        if (d & (1u << 23)) vga_write(" MMX");
        if (d & (1u << 25)) vga_write(" SSE");
        if (d & (1u << 26)) vga_write(" SSE2");
        if (c & (1u << 0))  vga_write(" SSE3");
        if (c & (1u << 9))  vga_write(" SSSE3");
        if (c & (1u << 19)) vga_write(" SSE4.1");
        if (c & (1u << 20)) vga_write(" SSE4.2");
        if (c & (1u << 31)) vga_write(" HYPERVISOR");
        vga_write("\n");
    }

    vga_write("  cores     : "); put_dec((uint32_t)smp_cpu_count());
    vga_write(" detected, "); put_dec((uint32_t)smp_online());
    vga_write(" AP online\n");
}

static void print_memory(void) {
    mb_info_t *mbi = (mb_info_t *)(uintptr_t)multiboot_info_ptr;
    vga_write("-- memory --\n");
    if (mbi && (mbi->flags & 1u)) {
        uint32_t kb = mbi->mem_lower + mbi->mem_upper;
        vga_write("  firmware  : ");
        put_dec(kb / 1024u); vga_write(" MiB (");
        put_dec(kb); vga_write(" KiB reported)\n");
    }
    vga_write("  frames    : ");
    put_dec(pfa_total_pages() * 4u / 1024u); vga_write(" MiB usable, ");
    put_dec(pfa_free_pages() * 4u / 1024u); vga_write(" MiB free\n");
    vga_write("  heap      : ");
    put_dec(kheap_arena() / 1024u); vga_write(" KiB at 0x");
    put_hex(kheap_base(), 8);
    vga_write(", "); put_dec(kheap_used() / 1024u); vga_write(" KiB used\n");
}

static void print_misc(void) {
    rtc_time_t t;
    rtc_read(&t);
    vga_write("-- display / misc --\n");
    vga_write("  text mode : VGA 80x25 (0xB8000)\n");
    vga_write("  gfx mode  : "); vga_write(gfx_mode_name()); vga_write("\n");
    vga_write("  RTC       : ");
    put_dec((uint32_t)t.year); vga_putc('-');
    put_2d((uint32_t)t.month); vga_putc('-');
    put_2d((uint32_t)t.day); vga_putc(' ');
    put_2d((uint32_t)t.hour); vga_putc(':');
    put_2d((uint32_t)t.minute); vga_putc(':');
    put_2d((uint32_t)t.second);
    vga_write("\n");

    mb_info_t *mbi = (mb_info_t *)(uintptr_t)multiboot_info_ptr;
    if (mbi && (mbi->flags & (1u << 9)) && mbi->boot_loader_name &&
        mbi->boot_loader_name < pfa_max_addr()) {
        /* the string lives in low memory handed over by the boot loader;
         * cap the length so a truncated/garbage pointer cannot run away */
        const char *bl = (const char *)(uintptr_t)mbi->boot_loader_name;
        vga_write("  bootloader: ");
        for (int i = 0; i < 63 && bl[i]; i++) vga_putc(bl[i]);
        vga_write("\n");
    }

    vga_write("-- network --\n");
    if (net_ready) {
        vga_write("  NIC       : ");
        vga_write(net_adapter_name());
        vga_write("   MAC ");
        for (int i = 0; i < 6; i++) {
            put_hexp(net_mac[i], 2);
            if (i < 5) vga_putc(':');
        }
        vga_write("\n  IPv4      : ");
        for (int i = 0; i < 4; i++) {
            put_dec(net_our_ip[i]);
            if (i < 3) vga_putc('.');
        }
        vga_write("  gw ");
        for (int i = 0; i < 4; i++) {
            put_dec(net_gw_ip[i]);
            if (i < 3) vga_putc('.');
        }
        vga_write("  link ");
        put_dec((uint32_t)(net_link_up() ? 1 : 0));
        vga_write("\n");
    } else {
        vga_write("  NIC       : none (e1000/rtl8139/pcnet/ne2000 not present)\n");
        vga_write("  probe     : "); vga_write(net_probe_log()); vga_write("\n");
    }
}

void hw_print(void) {
    vga_write("CatOS hardware information\n");
    print_cpu();
    print_memory();
    print_misc();
    print_storage();
    print_pci();
}

const char *hw_storage_summary(void) {
    static char buf[80];
    if (block_is_ramdisk()) {
        int n = 0;
        const char *s = "ram disk ";
        while (*s) buf[n++] = *s++;
        uint32_t mb = block_ramdisk_bytes() / (1024u * 1024u);
        char d[11]; int k = 0;
        if (!mb) d[k++] = '0';
        while (mb) { d[k++] = (char)('0' + mb % 10); mb /= 10; }
        while (k) buf[n++] = d[--k];
        s = " MiB (live)";
        while (*s && n < (int)sizeof(buf) - 1) buf[n++] = *s++;
        buf[n] = 0;
        return buf;
    }
    if (block_ahci()) return ahci_info();
    if (block_disk_count() > 0) return "ata (legacy IDE), 1 disk";
    return "none";
}

/* bootsrc.c - boot medium / boot disk detection (volume-root selection). */
#include "bootsrc.h"
#include "block.h"

extern uint32_t multiboot_info_ptr;
extern char boot_loader_name_buf[64];

static int contains(const char *s, const char *sub) {
    if (!s || !sub || !*sub) return 0;
    for (int i = 0; s[i]; i++) {
        int k = 0;
        while (sub[k] && s[i + k] == sub[k]) k++;
        if (!sub[k]) return 1;
    }
    return 0;
}

int boot_bios_drive(void) {
    uint32_t p = multiboot_info_ptr;
    if (!p) return -1;
    const uint32_t *mbi = (const uint32_t *)p;
    if (!(mbi[0] & 0x2u)) return -1;
    return (int)(mbi[3] & 0xFFu);
}

int boot_medium(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    int dev = boot_bios_drive();
    const char *ld = boot_loader_name_buf;
    int cd = 0, disk = 0;

    if (contains(ld, "stage2")) {
        disk = 1;                         /* CatOS MBR chain is always disk */
    } else if (dev >= 0xE0) {
        cd = 1;                           /* GRUB/El Torito CD-ROM */
    } else if (dev >= 0x80 && dev < 0xE0) {
        disk = 1;
    } else if (contains(ld, "CDROM") || contains(ld, "CD-ROM")) {
        cd = 1;
    } else {
        /* Legacy loaders did not fill boot_device: keep the historical
         * behaviour (disk if one exists, otherwise the RAM-disk live path). */
        disk = block_disk_count() > 0;
    }
    cached = cd ? BOOT_MEDIUM_CD : (disk ? BOOT_MEDIUM_DISK : BOOT_MEDIUM_UNKNOWN);
    return cached;
}

const char *boot_medium_name(void) {
    int m = boot_medium();
    return m == BOOT_MEDIUM_CD ? "cd-rom (live RAM disk)"
         : m == BOOT_MEDIUM_DISK ? "hard disk"
         : "unknown";
}

/* BIOS drive 0x80 + n maps onto the block layer's enumeration order for the
 * ATA/AHCI paths (the same order SeaBIOS/VMware BIOS assign).  If the loader
 * gave no device or the index is out of range, report -1 and let the caller
 * fall back to disk 0. */
int boot_disk_index(void) {
    if (boot_medium() != BOOT_MEDIUM_DISK) return -1;
    int dev = boot_bios_drive();
    if (dev >= 0x80 && dev < 0xE0) {
        int idx = dev - 0x80;
        if (idx >= 0 && idx < block_disk_count()) return idx;
    }
    if (block_disk_count() > 0) return 0;
    return -1;
}

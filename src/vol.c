/* vol.c - the CatOS volume tag ("system resource disk" marker).
 *
 * See vol.h for the on-disk layout.  The tag lives in the MBR's boot-code
 * tail, which fat_mkfs() writes as zeros, so:
 *
 *   format          -> fresh MBR without a tag
 *   format + mark   -> tag written right after mkfs
 *   boot            -> vol_find_resource() picks the tagged disk
 *
 * A disk that is not partitioned (raw FAT superfloppy at LBA 0) is never
 * tagged: offset 0x1A0 would land in the BPB/FAT of that volume.
 */
#include "vol.h"
#include "block.h"
#include "part.h"
#include <stdint.h>

#define TAG_OFF 0x1A0
#define TAG_LEN 24
#define TAG_VER 1
#define FLAG_RESOURCE 0x01

static const char tag_magic[8] = { 'C','A','T','O','S','R','S','C' };

static int rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* A sector that starts with a FAT BPB is a superfloppy; its bytes at 0x1A0
 * belong to the boot code and must not be touched. */
static int is_superfloppy(const uint8_t *sec) {
    if (sec[0] == 0xEB || sec[0] == 0xE9) {
        if (rd16(sec + 0x0B) == 512) return 1;      /* bytes/sector = 512 */
    }
    return 0;
}

int vol_tag_read(int disk, char *label, int cap) {
    uint8_t sec[512];
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (block_read_disk(disk, 0, 1, sec) != 0) return -1;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return -1;
    for (int i = 0; i < 8; i++) if (sec[TAG_OFF + i] != (uint8_t)tag_magic[i]) return -1;
    if (sec[TAG_OFF + 8] != TAG_VER) return -1;

    if (label && cap > 0) {
        int n = sec[TAG_OFF + 10];
        if (n > 8) n = 8;
        if (n > cap - 1) n = cap - 1;
        for (int i = 0; i < n; i++) label[i] = (char)sec[TAG_OFF + 16 + i];
        label[n] = 0;
        /* trim trailing spaces */
        while (n > 0 && label[n - 1] == ' ') label[--n] = 0;
    }
    return 0;
}

int vol_tag_write(int disk, const char *label) {
    uint8_t sec[512];
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (block_read_disk(disk, 0, 1, sec) != 0) return -1;
    if (is_superfloppy(sec)) return -1;             /* no room: would smash the BPB */

    uint8_t *t = sec + TAG_OFF;
    for (int i = 0; i < TAG_LEN; i++) t[i] = 0;
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)tag_magic[i];
    t[8]  = TAG_VER;
    t[9]  = FLAG_RESOURCE;
    t[11] = 0;

    /* volume start: first FAT partition when there is one, else LBA 1 */
    uint32_t start = 1;
    part_scan_disk(disk);
    for (int i = 0; i < part_count_disk(disk); i++) {
        part_ent_t *e = part_get_disk(disk, i);
        if (e && e->valid) { start = e->start_lba; break; }
    }
    wr32(t + 12, start);

    const char *lab = (label && *label) ? label : "CATOS";
    int n = 0;
    while (lab[n] && n < 8) { t[16 + n] = (uint8_t)lab[n]; n++; }
    while (n < 8) t[16 + n++] = ' ';
    t[10] = (uint8_t)(n > 8 ? 8 : n);

    if (block_write_disk(disk, 0, 1, sec) != 0) return -1;

    /* read back: a disk that silently drops writes must not look tagged */
    uint8_t chk[512];
    if (block_read_disk(disk, 0, 1, chk) != 0) return -1;
    for (int i = 0; i < 8; i++) if (chk[TAG_OFF + i] != (uint8_t)tag_magic[i]) return -1;
    if (chk[TAG_OFF + 8] != TAG_VER) return -1;
    return 0;
}

int vol_tag_clear(int disk) {
    uint8_t sec[512];
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (block_read_disk(disk, 0, 1, sec) != 0) return -1;
    if (is_superfloppy(sec)) return -1;
    for (int i = 0; i < TAG_LEN; i++) sec[TAG_OFF + i] = 0;
    return block_write_disk(disk, 0, 1, sec);
}

int vol_find_resource(void) {
    for (int d = 0; d < block_disk_count(); d++) {
        char lab[VOL_LABEL_MAX];
        if (vol_tag_read(d, lab, sizeof(lab)) == 0) return d;
    }
    return -1;
}

const char *vol_tag_desc(int disk) {
    static char lab[VOL_LABEL_MAX];
    lab[0] = 0;
    if (vol_tag_read(disk, lab, sizeof(lab)) != 0) return "";
    return lab[0] ? lab : "tagged";
}

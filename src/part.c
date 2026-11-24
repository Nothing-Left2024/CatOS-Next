/* part.c - partition table parser: MBR (primary + EBR chain) and GPT.
 *
 * Reads LBA0 of a disk, walks the 4 primary entries, then follows the EBR
 * chain for logical partitions.  A protective MBR (type 0xEE) switches to
 * the GPT reader, which turns the 128-byte entries into the same
 * part_ent_t list, so /dev/hdNpM and the FAT mount work the same on both
 * schemes.
 *
 * Every disk keeps its own table (tabs[]), scanned with block_read_disk()
 * so looking at disk 2 does not disturb the volume mounted from disk 0.
 */
#include "part.h"
#include "block.h"
#include <stdint.h>

static part_ent_t tabs[BLOCK_MAX_DISKS][PART_MAX];
static int        tab_n[BLOCK_MAX_DISKS];
static int        tab_gpt[BLOCK_MAX_DISKS];
static int        tab_done[BLOCK_MAX_DISKS];

/* disk currently being scanned by the parser below */
static int scan_disk;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int is_fat32(uint8_t t) {
    return t == 0x0B || t == 0x0C || t == 0x01 || t == 0x06 || t == 0x07;
}

static int rd(uint32_t lba, uint8_t count, void *buf) {
    return block_read_disk(scan_disk, lba, count, buf);
}

static void add_part(uint8_t type, uint8_t boot, uint32_t start, uint32_t secs) {
    if (scan_disk < 0 || scan_disk >= BLOCK_MAX_DISKS) return;
    if (tab_n[scan_disk] >= PART_MAX || secs == 0 || start == 0) return;
    part_ent_t *e = &tabs[scan_disk][tab_n[scan_disk]];
    e->type = type;
    e->boot = boot;
    e->start_lba = start;
    e->sectors = secs;
    e->valid = 1;
    tab_n[scan_disk]++;
}

/* Walk an extended partition's EBR chain, adding one logical partition per
 * EBR.  `ext_start` is the absolute LBA of the extended partition,
 * `ext_size` its length; next points are relative to ext_start. */
static void walk_ebr(uint32_t ext_start, uint32_t ext_size, int depth) {
    if (depth > 16) return;
    uint8_t buf[512];
    uint32_t cur = ext_start;
    while (cur && cur < ext_start + ext_size && tab_n[scan_disk] < PART_MAX) {
        if (rd(cur, 1, buf) != 0) return;
        const uint8_t *p = buf + 0x1BE;
        /* entry 0: logical partition, start relative to this EBR */
        uint8_t type = p[4];
        uint32_t start = rd32(p + 8) + cur;
        uint32_t secs  = rd32(p + 12);
        if (type && secs) add_part(type, 0, start, secs);
        /* entry 1: next EBR, start relative to the extended partition */
        const uint8_t *q = p + 16;
        if (q[4] != 0x05 && q[4] != 0x0F && q[4] != 0x85) break;
        uint32_t next = rd32(q + 8);
        if (!next) break;
        cur = ext_start + next;
    }
}

/* ---- GPT -------------------------------------------------------------
 * GUIDs are stored mixed-endian, so the on-disk byte patterns below are
 * what actually has to be compared.  Only the types that can hold a FAT
 * volume are mapped onto our 8-bit MBR type codes (ESP -> 0x0C, basic data
 * -> 0x07); everything else is listed as 0x83 so `disk` still shows it. */
static const uint8_t guid_esp[16] = {
    0x28,0x73,0x2A,0xC1, 0x1F,0xF8, 0xD2,0x11,
    0xBA,0x4B, 0x00,0xA0,0xC9,0x3E,0xC9,0x3B
};
static const uint8_t guid_basic[16] = {
    0xA2,0xA0,0xD0,0xEB, 0xE5,0xB9, 0x33,0x44,
    0x87,0xC0, 0x68,0xB6,0xB7,0x26,0x99,0xC7
};

static int guid_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 16; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static int guid_zero(const uint8_t *a) {
    for (int i = 0; i < 16; i++) if (a[i]) return 0;
    return 1;
}

static uint32_t rd32u64(const uint8_t *p) {
    /* a partition's first/last LBA is 64-bit; the block layer only speaks
     * 32-bit LBAs, so anything above 2 TiB is clamped away by the caller */
    if (p[4] || p[5] || p[6] || p[7]) return 0xFFFFFFFFu;
    return rd32(p);
}

/* Parse the GPT header at `hdr_lba`; returns the number of entries added. */
static int gpt_scan(uint32_t hdr_lba) {
    uint8_t hdr[512];
    if (rd(hdr_lba, 1, hdr) != 0) return 0;
    const char sig[8] = {'E','F','I',' ','P','A','R','T'};
    for (int i = 0; i < 8; i++) if (hdr[i] != (uint8_t)sig[i]) return 0;

    uint32_t ent_lba = rd32u64(hdr + 0x48);
    uint32_t nent    = rd32(hdr + 0x50);
    uint32_t esz     = rd32(hdr + 0x54);
    if (ent_lba == 0xFFFFFFFFu || esz < 128) return 0;
    if (esz > 512) esz = 512;
    if (nent > PART_MAX) nent = PART_MAX;
    int added = 0;

    for (uint32_t i = 0; i < nent; i++) {
        uint8_t sec[512];
        uint32_t off = i * esz;
        if (rd(ent_lba + off / 512u, 1, sec) != 0) break;
        const uint8_t *e = sec + (off % 512u);
        if (guid_zero(e)) continue;
        uint32_t first = rd32u64(e + 0x20);
        uint32_t last  = rd32u64(e + 0x28);
        if (first == 0xFFFFFFFFu || last == 0xFFFFFFFFu) continue;
        if (last < first || first == 0) continue;
        uint8_t type = 0x83;                              /* "some filesystem" */
        if (guid_eq(e, guid_esp))        type = 0x0C;     /* EFI system (FAT) */
        else if (guid_eq(e, guid_basic)) type = 0x07;     /* Windows basic data */
        add_part(type, 0, first, last - first + 1u);
        added++;
    }
    return added;
}

int part_scan_disk(int disk) {
    if (disk < 0 || disk >= BLOCK_MAX_DISKS || disk >= block_disk_count())
        return 0;
    scan_disk = disk;
    for (int i = 0; i < PART_MAX; i++) tabs[disk][i].valid = 0;
    tab_n[disk] = 0;
    tab_gpt[disk] = 0;
    tab_done[disk] = 1;

    uint8_t mbr[512];
    if (rd(0, 1, mbr) != 0) return 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;   /* no MBR signature */

    const uint8_t *p = mbr + 0x1BE;
    uint32_t ext_start = 0, ext_size = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = p + i * 16;
        uint8_t type = e[4];
        if (type == 0xEE) tab_gpt[disk] = 1;              /* protective MBR */
    }

    if (tab_gpt[disk]) {
        gpt_scan(1);                    /* primary header at LBA 1 */
        if (tab_n[disk] == 0) {         /* some tools only rewrite the backup */
            uint32_t last = block_disk_sectors(disk);
            if (last > 1) gpt_scan(last - 1);
        }
        if (tab_n[disk] > 0) return tab_n[disk];
        /* unreadable GPT: fall through and use whatever the MBR has */
    }

    for (int i = 0; i < 4; i++) {
        const uint8_t *e = p + i * 16;
        uint8_t type = e[4];
        uint32_t start = rd32(e + 8);
        uint32_t secs  = rd32(e + 12);
        if (!type || !secs) continue;
        if (type == 0x05 || type == 0x0F || type == 0x85) {
            ext_start = start; ext_size = secs;           /* handle after primaries */
            continue;
        }
        if (type == 0xEE) continue;                       /* protective entry */
        add_part(type, e[0], start, secs);
    }
    if (ext_start) walk_ebr(ext_start, ext_size, 0);
    return tab_n[disk];
}

int part_init(void) {
    int d = block_cur_disk();
    if (d < 0) {
        /* no disk at all: clear every table so stale names never resolve */
        for (int i = 0; i < BLOCK_MAX_DISKS; i++) { tab_n[i] = 0; tab_done[i] = 1; }
        return 0;
    }
    return part_scan_disk(d);
}

int part_scanned(int disk) {
    return disk >= 0 && disk < BLOCK_MAX_DISKS && tab_done[disk];
}

int part_is_gpt(void) {
    int d = block_cur_disk();
    return d >= 0 && d < BLOCK_MAX_DISKS ? tab_gpt[d] : 0;
}

int part_is_gpt_disk(int disk) {
    return disk >= 0 && disk < BLOCK_MAX_DISKS ? tab_gpt[disk] : 0;
}

int part_count_disk(int disk) {
    if (disk < 0 || disk >= BLOCK_MAX_DISKS) return 0;
    return tab_n[disk];
}

part_ent_t *part_get_disk(int disk, int i) {
    if (disk < 0 || disk >= BLOCK_MAX_DISKS) return 0;
    if (i < 0 || i >= tab_n[disk]) return 0;
    return &tabs[disk][i];
}

int part_count(void) { return part_count_disk(block_cur_disk()); }

part_ent_t *part_get(int i) { return part_get_disk(block_cur_disk(), i); }

/* "hd<disk>p<index+1>", e.g. hd0p1 */
static void name_for(int disk, int i, char *out, int cap) {
    int k = 0;
    out[k++] = 'h';
    if (k < cap - 1) out[k++] = 'd';
    uint32_t v = (uint32_t)(disk < 0 ? 0 : disk);
    char tmp[8]; int n = 0;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0 && k < cap - 1) out[k++] = tmp[--n];
    if (k < cap - 1) out[k++] = 'p';
    v = (uint32_t)(i + 1); n = 0;
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0 && k < cap - 1) out[k++] = tmp[--n];
    out[k] = 0;
}

const char *part_dev_name_disk(int disk, int i) {
    static char names[BLOCK_MAX_DISKS][PART_MAX][16];
    if (disk < 0 || disk >= BLOCK_MAX_DISKS) return 0;
    if (i < 0 || i >= PART_MAX) return 0;
    name_for(disk, i, names[disk][i], 16);
    return names[disk][i];
}

const char *part_dev_name(int i) {
    return part_dev_name_disk(block_cur_disk() < 0 ? 0 : block_cur_disk(), i);
}

int part_index_of_lba(int disk, uint32_t lba) {
    for (int i = 0; i < part_count_disk(disk); i++) {
        part_ent_t *e = part_get_disk(disk, i);
        if (e && e->valid && e->start_lba == lba) return i;
    }
    return -1;
}

/* Compare "hd0p1" style names; also accepts the <kind><hw>p<idx> spelling
 * ("ahci0p1", "usb0p1") used before disks were renamed to hdN. */
static int name_matches(const char *want, int disk, int i) {
    char hd[16];
    name_for(disk, i, hd, sizeof(hd));
    int k = 0;
    while (hd[k] && want[k] == hd[k]) k++;
    if (!hd[k] && !want[k]) return 1;

    char kind[16];
    const char *kn = block_disk_kind(disk);
    int m = 0;
    while (kn[m] && m < 12) { kind[m] = kn[m]; m++; }
    int hw = block_disk_hw(disk);
    if (hw >= 0) {
        char t[8]; int n = 0;
        if (!hw) t[n++] = '0';
        while (hw) { t[n++] = (char)('0' + hw % 10); hw /= 10; }
        while (n > 0) kind[m++] = t[--n];
    }
    kind[m++] = 'p';
    int v = i + 1; char t2[8]; int n2 = 0;
    while (v) { t2[n2++] = (char)('0' + v % 10); v /= 10; }
    while (n2 > 0) kind[m++] = t2[--n2];
    kind[m] = 0;

    k = 0;
    while (kind[k] && want[k] == kind[k]) k++;
    return !kind[k] && !want[k];
}

int part_locate(const char *name, int *disk_out, uint32_t *start_out) {
    if (!name || !*name) return -1;
    for (int d = 0; d < block_disk_count(); d++) {
        if (!part_scanned(d)) part_scan_disk(d);
        for (int i = 0; i < part_count_disk(d); i++) {
            part_ent_t *e = part_get_disk(d, i);
            if (!e || !e->valid) continue;
            if (!name_matches(name, d, i)) continue;
            if (disk_out) *disk_out = d;
            if (start_out) *start_out = e->start_lba;
            return 0;
        }
    }
    /* legacy "hda2" = partition 2 of the active disk */
    if (name[0] == 'h' && name[1] == 'd' && name[2] == 'a') {
        int n = 0;
        const char *p = name + 3;
        if (!*p) return -1;
        while (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); p++; }
        int d = block_cur_disk();
        if (!*p && n >= 1 && n <= part_count_disk(d >= 0 ? d : 0)) {
            part_ent_t *e = part_get_disk(d >= 0 ? d : 0, n - 1);
            if (!e || !e->valid) return -1;
            if (disk_out) *disk_out = d >= 0 ? d : 0;
            if (start_out) *start_out = e->start_lba;
            return 0;
        }
    }
    return -1;
}

int part_by_name(const char *name) {
    int d = -1;
    uint32_t start = 0;
    if (part_locate(name, &d, &start) != 0) return -1;
    return part_index_of_lba(d, start);
}

uint32_t part_fat_start_lba(void) {
    int d = block_cur_disk();
    for (int i = 0; i < part_count_disk(d); i++) {
        part_ent_t *e = part_get_disk(d, i);
        if (e && e->valid && is_fat32(e->type)) return e->start_lba;
    }
    return 0;
}

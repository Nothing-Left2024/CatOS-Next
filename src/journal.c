/* journal.c - Phase 5d: sector-level undo journal in the FAT32 reserved area. */
#include "journal.h"
#include "block.h"
#include "vga.h"
#include "klog.h"

#define JSTATE_CLEAN  0u
#define JSTATE_ACTIVE 1u

/* MUST be a full 512-byte sector: block_read()/block_write() always move
 * one complete sector, so a 16-byte struct would let block_read scribble
 * 496 bytes past it (that bug showed up as an INVALID OPCODE at EIP=0x3
 * because the caller's return address was overwritten). */
typedef struct {
    uint32_t magic;
    uint32_t state;
    uint32_t count;
    uint32_t seq;
    uint8_t  pad[512 - 16];
} jhead_t;

static uint32_t j_part;          /* volume start LBA */
static uint32_t j_cap;           /* slots (data sectors available) */
static int      j_active;
static int      j_degraded;
static int      j_open;          /* inside begin()/end() */
static uint32_t j_count;         /* slots used in the current batch */

static uint8_t  sec[512];        /* shared scratch: never used across calls */

static void mem_copy_(void *d, const void *s, uint32_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    while (n--) *dp++ = *sp++;
}

static int read_head(jhead_t *h) {
    if (block_read(j_part + JOURNAL_HEAD_SEC, 1, h) != 0) return -1;
    return 0;
}
static int write_head(const jhead_t *h) {
    return block_write(j_part + JOURNAL_HEAD_SEC, 1, h);
}

static int in_journal_area(uint32_t lba) {
    return lba >= j_part + JOURNAL_HEAD_SEC &&
           lba <  j_part + JOURNAL_DATA_SEC + j_cap;
}

int journal_mount(uint32_t part_lba, uint32_t reserved_sectors) {
    journal_unmount();
    if (reserved_sectors <= JOURNAL_DATA_SEC) return -1;
    j_part = part_lba;
    j_cap = reserved_sectors - JOURNAL_DATA_SEC;   /* 22 on a CatOS volume */
    if (j_cap > 64) j_cap = 64;
    if (j_cap < 2) return -1;
    j_active = 1;
    j_degraded = 0;
    j_open = 0;
    j_count = 0;
    return 0;
}

void journal_unmount(void) {
    j_active = 0;
    j_degraded = 0;
    j_open = 0;
    j_count = 0;
    j_cap = 0;
    j_part = 0;
}

int journal_active(void)   { return j_active && !j_degraded; }
int journal_degraded(void) { return j_degraded; }
int journal_capacity(void) { return (int)j_cap; }

/* Diagnostic: show what the on-disk header says right now. */
void journal_debug_dump(void) {
    if (!j_active) { vga_write("  journal: not mounted\n"); return; }
    jhead_t h;
    if (read_head(&h) != 0) { vga_write("  journal: header read failed\n"); return; }
    vga_write("  hdr magic=");
    vga_write(h.magic == JOURNAL_MAGIC ? "CJRN" : "BAD!");
    vga_write(" state=");
    vga_write(h.state == JSTATE_ACTIVE ? "ACTIVE" : "clean");
    vga_write(" count=");
    {
        char b[8]; int n = 0; uint32_t v = h.count;
        if (!v) b[n++] = '0';
        while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) vga_putc(b[--n]);
    }
    vga_write("\n");
}

/* Roll the current batch back: restore every saved sector image, newest
 * last so an earlier image of the same sector wins. */
static void rollback_current(uint32_t count) {
    for (uint32_t i = count; i > 0; i--) {
        uint32_t lba = 0;
        if (block_read(j_part + JOURNAL_INDEX_SEC, 1, sec) != 0) return;
        mem_copy_(&lba, sec + (i - 1) * 4, 4);
        if (!lba || in_journal_area(lba)) continue;
        if (block_read(j_part + JOURNAL_DATA_SEC + (i - 1), 1, sec) != 0) return;
        block_write(lba, 1, sec);
    }
}

int journal_recover(void) {
    if (!j_active) return 0;
    jhead_t h;
    if (read_head(&h) != 0) { j_degraded = 1; return -1; }
    if (h.magic != JOURNAL_MAGIC || h.state != JSTATE_ACTIVE) return 0;

    uint32_t n = h.count;
    if (n > j_cap) n = j_cap;
    rollback_current(n);

    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_CLEAN;
    h.count = 0;
    h.seq++;
    write_head(&h);
    klog_add("JOURNAL", "rolled back an uncommitted transaction");
    vga_write("journal: rolled back uncommitted metadata\n");
    return (int)n;
}

/* Start a batch if one is not already open. */
void journal_begin(void) {
    if (!journal_active() || j_open) return;

    jhead_t h;
    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_ACTIVE;
    h.count = 0;
    h.seq = 0;
    /* Preserve the sequence number when the header is ours (diagnostics). */
    {
        jhead_t old;
        if (read_head(&old) == 0 && old.magic == JOURNAL_MAGIC) h.seq = old.seq + 1;
    }
    if (write_head(&h) != 0) { j_degraded = 1; return; }
    j_count = 0;
    j_open = 1;
}

/* Commit the open batch (clearing state) and immediately open a fresh one,
 * so a transaction larger than the ring still makes forward progress. */
static void commit_and_restart(void) {
    jhead_t h;
    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_CLEAN;
    h.count = 0;
    h.seq = 0;
    if (read_head(&h) == 0 && h.magic == JOURNAL_MAGIC) h.seq++;
    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_CLEAN;
    h.count = 0;
    write_head(&h);

    h.state = JSTATE_ACTIVE;
    h.count = 0;
    if (write_head(&h) != 0) { j_degraded = 1; j_open = 0; return; }
    j_count = 0;
}

void journal_end(int committed) {
    if (!journal_active() || !j_open) return;
    if (!committed) rollback_current(j_count);

    jhead_t h;
    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_CLEAN;
    h.count = 0;
    h.seq = 0;
    if (read_head(&h) == 0 && h.magic == JOURNAL_MAGIC) h.seq++;
    h.magic = JOURNAL_MAGIC;
    h.state = JSTATE_CLEAN;
    h.count = 0;
    write_head(&h);

    j_open = 0;
    j_count = 0;
}

int journal_write(uint32_t lba, uint32_t count, const uint8_t *buf) {
    if (!journal_active() || !j_open || in_journal_area(lba)) {
        /* No journal scope: a plain write is the best we can do. */
        return block_write(lba, (uint8_t)count, buf);
    }

    for (uint32_t i = 0; i < count; i++) {
        if (j_count >= j_cap) commit_and_restart();
        if (!journal_active()) break;
        if (j_count >= j_cap) { j_degraded = 1; break; }

        uint32_t slot = j_count;
        /* 1. save the ORIGINAL sector image */
        if (block_read(lba + i, 1, sec) != 0) { j_degraded = 1; break; }
        if (block_write(j_part + JOURNAL_DATA_SEC + slot, 1, sec) != 0) {
            j_degraded = 1; break;
        }
        /* 2. record which sector it belongs to, then bump the header */
        if (block_read(j_part + JOURNAL_INDEX_SEC, 1, sec) != 0) {
            j_degraded = 1; break;
        }
        mem_copy_(sec + slot * 4, &lba, 4);
        if (block_write(j_part + JOURNAL_INDEX_SEC, 1, sec) != 0) {
            j_degraded = 1; break;
        }
        jhead_t h;
        if (read_head(&h) != 0) { j_degraded = 1; break; }
        h.magic = JOURNAL_MAGIC;
        h.state = JSTATE_ACTIVE;
        h.count = slot + 1;
        if (write_head(&h) != 0) { j_degraded = 1; break; }
        j_count = slot + 1;

        /* 3. now the real write */
        if (block_write(lba + i, 1, buf + i * 512) != 0) return -1;
    }

    if (j_degraded) {
        /* The bookkeeping failed; still complete the operation with a plain
         * write (rewriting already-written sectors is idempotent) and let
         * fsck cover whatever the journal could not. */
        return block_write(lba, (uint8_t)(count > 255 ? 255 : count), buf);
    }
    return 0;
}

#ifndef JOURNAL_H
#define JOURNAL_H

#include <stdint.h>

/* Phase 5d: sector-level undo journal for FAT32 metadata.
 *
 * Layout inside the volume's reserved area (sectors 8..31, right after the
 * DBR/FSInfo/backup copies):
 *
 *   8        header  { magic, state, count, seq }
 *   9        index   { count x uint32 sector number }
 *   10..31   saved copies of the ORIGINAL sector contents
 *
 * A metadata write first appends the old sector image here, then performs
 * the real write.  Clear ordering:
 *
 *   begin  -> header.state = ACTIVE, count = 0
 *   write  -> append old image + bump count, then write the real sector
 *   end    -> header.state = CLEAN
 *
 * If the machine dies anywhere in between, the header still says ACTIVE and
 * the next mount replays the saved images, restoring the pre-transaction
 * metadata.  That converts "half-updated FAT/directory" into "old state",
 * which fsck can then check cheaply.
 *
 * The journal is best-effort: a transaction larger than the 22 available
 * slots is split into consecutive committed batches, and a failure to write
 * the journal marks the volume degraded (writes continue, fsck still works).
 */

#define JOURNAL_MAGIC    0x4E524A43u    /* 'CJRN' */
#define JOURNAL_HEAD_SEC 8u
#define JOURNAL_INDEX_SEC 9u
#define JOURNAL_DATA_SEC 10u

/* Attach the journal to the volume that starts at `part_lba`.
 * reserved_sectors is the BPB's reserved count (32 on CatOS volumes).
 * Returns 0 when the journal is usable. */
int  journal_mount(uint32_t part_lba, uint32_t reserved_sectors);
void journal_unmount(void);

int  journal_active(void);       /* mounted and usable */
int  journal_degraded(void);     /* overflowed / failed: writes bypass it */

/* Replay an ACTIVE header left by a crash.  Returns the number of sectors
 * rolled back (0 when the volume was already clean). */
int  journal_recover(void);

/* Transaction scope.  begin() is idempotent while already open. */
void journal_begin(void);
/* committed=1 clears the header; committed=0 rolls the recorded sectors
 * back before clearing. */
void journal_end(int committed);

/* Journaled multi-sector write: saves the old contents, then writes.
 * Falls back to a plain write (and marks the journal degraded) if the
 * bookkeeping cannot be persisted. */
int  journal_write(uint32_t lba, uint32_t count, const uint8_t *buf);

int  journal_capacity(void);     /* slots available per batch */
/* Print the on-disk header (magic/state/count) for diagnostics. */
void journal_debug_dump(void);

#endif

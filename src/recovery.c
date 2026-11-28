/* recovery.c - Phase 5c: clean/dirty marker for crash detection. */
#include "recovery.h"
#include "fs.h"
#include "klog.h"

static void write_state(const char *s, uint32_t n) {
    if (!fs_fs_ready()) return;
    /* Older volumes may predate /var; create it on demand. */
    fs_mkdir("/var");
    fs_mkdir("/var/log");
    fs_write_raw(RECOVERY_STATE_PATH, s, n);
}

void recovery_mark_dirty(void) {
    write_state("dirty\n", 6);
    klog_add("RECOVERY", "volume mounted (dirty marker set)");
}

void recovery_mark_clean(void) {
    write_state("clean\n", 6);
}

int recovery_was_dirty(void) {
    char buf[16];
    if (!fs_fs_ready()) return 0;
    for (int i = 0; i < (int)sizeof(buf); i++) buf[i] = 0;
    int n = fs_read_text(RECOVERY_STATE_PATH, buf, (int)sizeof(buf) - 1);
    if (n <= 0) return 0;              /* no marker: first boot, not a crash */
    return (buf[0] == 'd') ? 1 : 0;
}

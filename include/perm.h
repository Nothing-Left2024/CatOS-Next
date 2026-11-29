#ifndef PERM_H
#define PERM_H

/* Phase 12: per-file permissions ("ACL-lite").
 *
 * FAT32 has nowhere to store an owner or a mode, and writing a real NTFS is
 * out of scope, so the table lives in /etc/perms as plain text:
 *
 *     /secret.txt|600|1
 *     /home/user/notes|644|1
 *
 *   path | mode (octal) | owner uid      (uid -1 = nobody)
 *
 * Rules:
 *   - a path that is NOT in the table is open (this keeps every existing
 *     program working; only files someone explicitly chmod-ed are checked)
 *   - uid 0 (root) always passes, like Unix
 *   - otherwise the owner uses the 0400/0200 bits, everyone else 0004/0002
 */

#define PERM_MAX      48
#define PERM_PATH_MAX 64

typedef struct {
    char path[PERM_PATH_MAX];
    int  mode;                 /* 0..0777 */
    int  uid;                  /* owner, -1 = nobody */
} perm_ent_t;

void perm_reset(void);
int  perm_load(void);          /* read /etc/perms (absent = empty table) */
int  perm_save(void);          /* write it back */

/* 1 = allowed.  `write` selects the write bits. */
int  perm_can(const char *path, int write, int uid);

/* Set mode and/or owner (-1 keeps the current value).  Creates an entry. */
int  perm_set(const char *path, int mode, int uid);
/* Look up; returns 0 and fills the outputs when present, else -1. */
int  perm_get(const char *path, int *mode, int *uid);
int  perm_remove(const char *path);

int             perm_count(void);
const perm_ent_t *perm_at(int i);

#endif

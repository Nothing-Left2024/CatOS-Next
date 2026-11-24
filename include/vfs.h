#ifndef VFS_H
#define VFS_H

#include <stdint.h>

/* CatOS VFS: a thin routing layer rather than a full vnode abstraction.
 *
 *   /        FAT32 on the IDE disk (read/write, persistent)
 *   /cd      ISO9660 on the ATAPI CD-ROM (read-only, the boot medium)
 *
 * Paths are matched against the mount table by prefix; everything else
 * falls through to the FAT layer.  This keeps the existing fs_* API (and
 * every CE program built against it) working unchanged while giving the
 * shell one entry point.
 */

#define VFS_MNT_CD   "/cd"

int  vfs_mount_cd(void);          /* 0 = mounted; -1 = no ISO found */
int  vfs_umount_cd(void);
int  vfs_cd_mounted(void);

/* 1 when `path` (NULL = cwd) resolves inside the CD mount */
int  vfs_is_cd(const char *path);

/* shell-facing helpers */
void vfs_list(const char *path);
int  vfs_cat(const char *path);
int  vfs_stat(const char *path, uint32_t *size, int *is_dir);
/* path lookup that also works for the CD (returns 1 when handled by ISO) */
int  vfs_exists(const char *path);

#endif

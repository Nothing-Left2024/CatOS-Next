#ifndef FS_H
#define FS_H

#include <stdint.h>

/*
 * CatOS file system API.  Backed by a real FAT32 volume on the IDE drive
 * (see fat.c).  This header only exposes the API used by the shell and
 * the nano editor; no on-disk structures leak through.
 */

#define FS_NAME_MAX     48      /* max path component incl. NUL */
/* The FAT32 volume itself has no per-file size cap: fat_write_file()
 * extends/truncates the cluster chain for arbitrary sizes, so CE programs
 * (compiler, assembler, linker, user apps) may write files of any size via
 * api->save().  FS_BUFFER_MAX only bounds the kernel's single in-memory
 * editor view (the nano editor opens one file at a time).  FS_DATA_MAX is
 * kept as a legacy alias for that editor buffer cap. */
#define FS_BUFFER_MAX   (128u * 1024u)
#define FS_DATA_MAX     FS_BUFFER_MAX
#define FS_PATH_MAX     160     /* max absolute path length */

#define FS_DIR  0
#define FS_FILE 1

/* open-file handle: a memory view of one file that can be edited and
 * written back to the FAT32 volume with fs_save().  Phase 2 replaced the
 * old single global buffer with a small pool: each fs_open_file() gets its
 * own slot+entry, so two editor windows no longer clobber each other.
 * Release a handle with fs_close_file() when done. */
#define FS_MAX_OPEN 4
typedef struct fs_entry {
    char     name[FS_NAME_MAX];
    uint8_t  type;             /* FS_DIR / FS_FILE */
    uint8_t  used;
    uint32_t cluster;          /* first FAT cluster on disk */
    uint32_t parent_cluster;   /* directory containing this entry */
    uint8_t  name83[11];       /* 8.3 name on disk */
    uint32_t size;             /* bytes used in data */
    char    *data;             /* shared static buffer, FS_BUFFER_MAX+1 bytes */
} fs_entry_t;

/* return codes shared by mkdir/touch/chdir/create */
#define FS_OK          0
#define FS_ERR_NOENT  -1   /* path / parent not found */
#define FS_ERR_NOTDIR -2   /* expected a directory */
#define FS_ERR_INVAL  -3   /* bad name (empty, "." "..", too long, bad chars) */
#define FS_ERR_FULL   -4   /* disk / entry pool exhausted */
#define FS_ERR_EXIST  -5   /* already exists */
#define FS_ERR_NOTEMPTY -6 /* directory has children (use rm -r) */
#define FS_ERR_NODEV  -7   /* /dev node has no mountable volume */

void       fs_init(void);                 /* probe FAT32 volume */
int        fs_fs_ready(void);             /* 1 when a FAT32 volume is mounted */
/* The shell mounts volumes directly with fat_mount_at() (mount N, disk N).
 * These keep the fs layer's "is there a volume" state in sync; without
 * them every file command kept reporting "no filesystem" after a manual
 * mount, which is what made `cd` look broken on SATA disks. */
/* Why fs_init() could not mount anything ("NTFS volume ...", "blank"). */
const char *fs_last_error(void);
void       fs_mount_done(void);           /* a volume is live at / */
void       fs_unmount(void);              /* disk switched / detached */
/* Mount the volume on the current disk, re-reading the partition table.
 * Called before every file command so a volume created (or a disk swapped)
 * after the boot probe is picked up automatically.  1 = mounted. */
int        fs_ensure_mounted(void);
/* Create a FAT32 volume + std dirs and mount it.  0 = ok, -1 = failed
 * (reason in fat_last_error()). */
int        fs_format(void);
/* Same on a chosen disk (format DISK / the installer).  Leaves that disk
 * selected and its fresh volume mounted.  0 = ok. */
int        fs_format_disk(int disk);
/* Mount the volume of `disk` (or one specific partition LBA) and make it
 * the root the shell sees.  0 = ok, -1 = nothing mountable there. */
int        fs_switch_disk(int disk);
int        fs_switch_volume(int disk, uint32_t start_lba);
int        fs_volume_disk(void);          /* disk the volume lives on, -1 */
const char *fs_volume_name(void);         /* "hd0p1" / "hd1" */
uint32_t   fs_cwd_index(void);   /* current directory cluster */
int        fs_chdir(const char *path);    /* empty path = root */
int        fs_mkdir(const char *path);
int        fs_touch(const char *path);    /* create empty file if absent */
void       fs_list(const char *path);     /* NULL = current dir */
void       fs_pwd(char *out, int outlen); /* absolute path of cwd */

/* editor helpers: operate on a resolved file entry */
fs_entry_t *fs_open_file(const char *path); /* resolves; NULL if absent/not file */
fs_entry_t *fs_create_file(const char *path);/* touch + resolve; NULL on failure */
void       fs_close_file(fs_entry_t *f);   /* release the handle's pool slot */
int        fs_open_count(void);            /* number of live handles (diagnostics) */
int        fs_file_size(const fs_entry_t *f);
int        fs_append_line(fs_entry_t *f, const char *line); /* 0 ok, -1 if full */
int        fs_line_count(const fs_entry_t *f);
int        fs_get_line(const fs_entry_t *f, int idx, char *out, int outlen);
int        fs_delete_line(fs_entry_t *f, int idx);           /* 0 ok, -1 bad idx */
void       fs_clear_file(fs_entry_t *f);
int        fs_save(fs_entry_t *f);        /* write memory view back to disk */

/* remove a file, or a directory (recursively when `recursive` is set) */
int        fs_remove(const char *path, int recursive);
/* copy a file; `dst` may name an existing directory */
int        fs_copy(const char *src, const char *dst);
/* rename a file or a directory (same volume).  Refuses to overwrite.
 * FAT32 has no atomic rename, so the entry is re-created under the new name
 * and pointed at the same cluster chain, then the old entry is unlinked. */
int        fs_rename(const char *src, const char *dst);
/* 1 = .ce executable that drives the CDE (GUI), 0 = console program,
 * -1 = not a readable .ce file.  The kind is baked into the header by
 * build_ce.sh (mkce.py) so a file manager can launch it correctly. */
int        fs_ce_kind(const char *path);
/* Resolve a CE program name to a readable path (N4: volume-aware lookup).
 * Order: existing path (absolute or relative to cwd), else current
 * directory's name.ce, else each $PATH directory in order, else /bin.
 * Returns 0 and writes the found path to out; -1 when nothing matches. */
int        fs_which(const char *name, char *out, int cap);
/* dump a file to the console */
int        fs_cat(const char *path);
/* volume usage in KiB (any pointer may be NULL) */
void       fs_statfs(uint32_t *total_kb, uint32_t *free_kb, uint32_t *cluster_bytes);

/* raw (non-editor) access, used by the CE loader and CE system calls */
typedef void (*fs_foreach_cb)(int is_dir, const char *name,
                              uint32_t size, void *ud);
int  fs_resolve_file(const char *path, uint32_t *cluster, uint32_t *size);
int  fs_foreach(const char *path, fs_foreach_cb cb, void *ud);
int  fs_read_text(const char *path, char *buf, int max);
int  fs_write_text(const char *path, const char *data, uint32_t size);
/* raw write of arbitrary-size data (no FS_DATA_MAX limit); skips if the
 * file already exists.  Used to install built-in .ce apps and docs. */
int  fs_write_raw(const char *path, const char *data, uint32_t size);
/* Display name the entry at `path` actually carries on disk (long name when
 * it has one, otherwise the 8.3 spelling).  Lets the installer notice that
 * a file sits under a truncated name -- e.g. "stacktes.ce" instead of
 * "stacktest.ce" -- and rewrite it with a proper long-name entry. */
int  fs_entry_name(const char *path, char *out, int max);

#endif

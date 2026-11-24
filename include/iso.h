#ifndef ISO_H
#define ISO_H

#include <stdint.h>

/* Read-only ISO9660 driver on top of the ATAPI CD reader.  Supports the
 * plain ISO9660 name space ("NAME.EXT;1" -> "name.ext", 8.3-ish) which is
 * what make_iso.py / grub-mkrescue produce.  Rock Ridge / Joliet are not
 * parsed yet. */

int  iso_init(void);                 /* 0 = a valid ISO9660 volume is present */
int  iso_ready(void);
void iso_info(char *out, int max);   /* volume id + root extent, for `mount` */

typedef void (*iso_cb)(int is_dir, const char *name, uint32_t size, void *ud);
/* list a directory ("/" for the root) */
int  iso_list(const char *path, iso_cb cb, void *ud);
/* resolve a path to its extent + size + type */
int  iso_resolve(const char *path, uint32_t *lba, uint32_t *size, int *is_dir);
/* read a file into buf (max bytes), returns bytes read or -1 */
int  iso_read(const char *path, char *buf, int max);

#endif

#ifndef DEVFS_H
#define DEVFS_H

#include <stdint.h>

/* /dev is a REAL FAT32 directory (created at boot so `ls /` shows it and
 * `cd /dev` works), but everything below it is a virtual character device
 * served by devfs.c.  src/fs.c routes paths below /dev here before touching
 * the FAT layer, so the shell, the CDE apps and CE programs all see the
 * same devices through the ordinary fs_* / CE API calls.
 *
 * Devices: null zero random full console tty0 version hostname uptime
 * meminfo.  `/dev/null` swallows writes, `/dev/full` always fails writes,
 * `console`/`tty0` echo to the console (and COM1), the rest are read-only.
 */
#define DEVFS_MOUNT "/dev"

int        devfs_is_dir(const char *abs);   /* abs is exactly "/dev" */
int        devfs_in(const char *abs);       /* abs is /dev or below it */
int        devfs_lookup(const char *abs);   /* device index, or -1 */
int        devfs_count(void);
const char *devfs_name(int i);
int        devfs_node_is_dir(int i);        /* /dev/hdN (enterable) */
uint32_t   devfs_size(int i);               /* reported size in bytes */
int        devfs_read(int i, char *buf, int max);
int        devfs_write(int i, const char *data, uint32_t size);

#endif

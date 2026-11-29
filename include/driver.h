#ifndef DRIVER_H
#define DRIVER_H

#include <stdint.h>

/* Driver model (Phase 9).
 *
 * Two kinds of driver live in the same table:
 *
 *   builtin  - compiled into the kernel (ata, ahci, net, input, ...).  They
 *              are listed so `drivers` shows the whole picture, and so a
 *              user driver can see which device names are taken.
 *
 *   user     - installed at runtime: a normal .ce process calls
 *              drv_register(name, kind, io_base, io_count) and is granted a
 *              port range.  Only that process may then use drv_inb/drv_outb,
 *              and the grant is dropped when it exits.
 *
 * The model is deliberately table-based (no loadable kernel objects): the
 * kernel stays a single binary, while "installing a driver" means dropping a
 * .ce into /bin and loading it with `drvload`.
 */

#define DRV_MAX        16
#define DRV_NAME_MAX   24
#define DRV_INFO_MAX   44
#define DRV_IO_MAX     8       /* ports a user driver may claim in one range */

#define DRV_KIND_BLOCK 1
#define DRV_KIND_NET   2
#define DRV_KIND_INPUT 3
#define DRV_KIND_CHAR  4
#define DRV_KIND_BUS   5

typedef struct {
    char     name[DRV_NAME_MAX];
    int      kind;
    int      builtin;          /* 1 = compiled in */
    int      owner_pid;        /* user drivers: owning process */
    int      io_base;
    int      io_count;
    char     info[DRV_INFO_MAX];
} drv_ent_t;

void driver_init(void);

/* Compile-time drivers: registered once at boot.  0 = ok. */
int  driver_register_builtin(const char *name, int kind, const char *info);

/* User drivers: called from the process that will own the ports.
 * 0 = ok, -1 = rejected (no pid, table full, duplicate name, bad range). */
int  driver_register_user(const char *name, int kind, int io_base, int io_count);

/* Drop every driver owned by a process (called when it exits). */
int  driver_unregister_pid(int pid);
/* Remove a user driver entry entirely (built-ins refuse). */
int  driver_remove(const char *name);

int             driver_count(void);
const drv_ent_t *driver_at(int i);

/* Port access for user drivers; both check the caller's granted range. */
int  driver_port_out(int pid, int port, int val, int width);
int  driver_port_in(int pid, int port, int width, int *out);

const char *driver_kind_name(int kind);

#endif

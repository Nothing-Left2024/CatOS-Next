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
/* Ports a user driver may claim in one range.  It used to be 8, which is
 * enough for a PIT or a PS/2 controller but not for a PCI audio chip: the
 * ES1371 register window alone is 0x40 bytes, so a user-mode audio driver
 * could never claim it.  64 is still a small slice of the 65536-port map. */
#define DRV_IO_MAX     64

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

/* Look up by name; 0 = found and outputs filled, -1 = no such driver. */
int  driver_info(const char *name, int *kind, int *owner,
                 int *io_base, int *io_count);

/* Unregister a driver on behalf of `pid`; only the owner may do this and
 * built-ins are never removable.  0 = removed. */
int  driver_unregister_owned(const char *name, int pid);

/* Persistence: /etc/drivers.conf holds one "path|name" line per installed
 * driver.  driver_install() records it, driver_uninstall() drops it, and
 * driver_autoload() runs them all at boot. */
int  driver_install(const char *path, const char *name);
int  driver_uninstall(const char *name);
int  driver_conf_count(void);
int  driver_conf_at(int i, const char **path, const char **name);
int  driver_autoload(void);
/* Name registered by the most recent driver process ("" if none).
 * drvinstall uses it to record what the program just installed,
 * which a table scan cannot tell from an entry that already existed. */
const char *driver_last_registered(void);

/* ---- device data channels (Phase 9c) --------------------------------
 * A registered driver may expose one data channel under its own name.
 * Programs read it as /dev/<name>; writes to /dev/<name> are readable by
 * the driver with driver_dev_pull(). */
int          driver_dev_attach(const char *name);
int          driver_dev_push(const char *name, const void *data, int n);
int          driver_dev_pull(const char *name, void *out, int n);
int          driver_dev_read(int i, char *buf, int max);
int          driver_dev_write(int i, const char *data, int n);
int          driver_dev_count(void);
const char  *driver_dev_name(int i);
void         driver_dev_release_pid(int pid);

/* ---- interrupt ownership (Phase 9d) --------------------------------
 * A driver claims a hardware IRQ line; the kernel counts events for it and
 * driver_irq_poll() drains that count.  Interrupt context never calls into
 * user space, so there is no re-entrancy or stack problem. */
int  driver_irq_claim(int irq);        /* 1..15 */
int  driver_irq_poll(int irq);         /* events since last call, -1 = not yours */
int  driver_irq_release(int irq);
void driver_irq_notify(int irq);       /* from the IRQ handler */
void driver_irq_drop_pid(int pid);
void driver_irq_stat(int irq, int *owner, uint32_t *count);
void driver_clear_last_registered(void);

#endif

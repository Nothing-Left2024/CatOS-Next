#ifndef CE_H
#define CE_H

#include <stdint.h>

/*
 * CE - CatOS Executable format.
 *
 * A .ce file is: 20-byte header + raw image (text + rodata + data,
 * i.e. objcopy -O binary of a freestanding i386 program).  The image is
 * loaded at CE_LOAD_BASE, the bss is zeroed right after it, the kernel
 * writes its system-call table pointer into the API slot, switches to a
 * kernel-owned stack and calls the entry point.
 *
 * CE programs are written in freestanding C, compiled with
 *   gcc -m32 -ffreestanding -fno-pic -fno-stack-protector \
 *       -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387
 * and linked with the linker script in extapp/ce.ld so that the entry
 * point ce_main() sits at image offset 0.  The entry point is called as
 *
 *     int ce_main(int argc, char **argv)
 *
 * so a program can read its command-line arguments: `run /bin/foo.ce a b`
 * gives argc=3, argv[1]="a", argv[2]="b" (argv[0] is the .ce path).
 * A legacy ce_main(void) also works: the two arguments are simply ignored.
 */

#define CE_MAGIC0 'C'
#define CE_MAGIC1 'E'
#define CE_MAGIC2 '0'
#define CE_MAGIC3 '1'

#define CE_LOAD_BASE 0x2000000u    /* 32 MiB: above the kernel image
                                      (kernel: 0x1000000 .. ~0x1500000) */
#define CE_MAX_IMAGE 0x40000u      /* 256 KiB maximum image size */
#define CE_MAX_BSS   0x80000u      /* 512 KiB maximum bss (bounded so a
                                      corrupt .ce can never zero huge areas) */

typedef struct {
    uint8_t  magic[4];     /* "CE01" */
    uint32_t entry;        /* entry offset inside the image (0 = start) */
    uint32_t bss_size;     /* bytes of zeroed bss after the image */
    uint32_t api_offset;   /* offset of the 4-byte API pointer slot */
    uint32_t image_size;   /* raw image bytes following the header */
} ce_header_t;

/* directory listing callback used by catos_api_t::ls */
typedef void (*ce_ls_cb)(int is_dir, const char *name, uint32_t size, void *ud);

/* system-call table.  The kernel installs a pointer to this table into
 * the CE image's API slot before calling the entry point. */
typedef struct catos_api {
    /* ---- console ---- */
    void   (*write)(const char *s);
    void   (*putc)(char c);
    void   (*cls)(void);
    /* ---- input ---- */
    int    (*readline)(char *buf, int max);
    /* ---- time ---- */
    void   (*time_str)(char *out);          /* "YYYY-MM-DD HH:MM:SS" */
    /* ---- filesystem ---- */
    int    (*fs_ready)(void);
    int    (*ls)(const char *path, ce_ls_cb cb, void *ud);
    int    (*touch)(const char *path);
    int    (*mkdir)(const char *path);
    int    (*cat)(const char *path, char *buf, int max);
    int    (*save)(const char *path, const char *data, uint32_t size);
    /* ---- memory ---- */
    void * (*alloc)(uint32_t size);
    void   (*free)(void *p);
    /* ---- misc ---- */
    void   (*exit)(int code);
    /* ---- beginner-friendly helpers (all NULL-safe / bounds-checked) ---- */
    void   (*print_int)(int v);          /* decimal, handles negatives */
    void   (*print_hex)(uint32_t v);     /* "0x" + 8 lowercase hex digits */
    void   (*set_fg)(int color);         /* foreground color 0..15 */
    void   (*delay)(uint32_t ms);        /* busy-wait (CPU loop) */
    int    (*atoi)(const char *s);       /* decimal string -> int (0 if bad) */
    int    (*strlen)(const char *s);
    int    (*strcmp)(const char *a, const char *b);
    void   (*strcpy)(char *d, const char *s);
    int    (*getch)(void);               /* blocking single key: ASCII or KB_* */
    int    (*file_exists)(const char *path);  /* 1 = exists (file or dir) */
    int    (*fsize)(const char *path);        /* file size, -1 if absent */
    /* ---- networking (AMD PCnet-PCI, QEMU user-net) ---- */
    int    (*net_init)(void);                 /* init NIC (idempotent) */
    int    (*net_up)(void);                   /* 1 when NIC is running */
    int    (*http_get)(const char *url, char *buf, int max);
    /*   HTTP GET; bytes copied (>=0) or error:
     *   -1 NIC down  -2 hostname  -3 connect  -4 http status
     *   -5 response  -6 send */
    /* ---- extended networking (UDP / DNS / ping) ---- */
    int    (*net_dns)(const char *host, char *ip_out);
    /*   resolve a hostname; fills ip_out like "10.0.2.2", 0 = ok, -1 = fail */
    int    (*net_udp_send)(const char *ip, int port, const char *data, int len);
    /*   send one UDP datagram (ip may be a hostname); 0 = ok, -1 = error */
    int    (*net_udp_recv)(char *ip, int *port, char *buf, int max);
    /*   one received datagram: src ip + port + payload; bytes, 0 = none */
    int    (*net_ping)(const char *ip);       /* ICMP echo; 0 = reply, -1 = fail */
    void   (*net_ip)(char *out);              /* our address, "10.0.2.15" */
    /* ---- process: run another CE program, pass args, get its exit code ---- */
    int    (*exec)(const char *path, int argc, char **argv);
    /*   loads /path (a .ce file) and runs it with the given argv
     *   (argv[0] = the .ce path), returning the child's exit code
     *   (its ce_main() return value or exit(code)); -1 = not found/load error.
     *   Each nesting level gets its own stack; the caller's image+bss, heap,
     *   argv snapshot and kernel context are saved and restored around the
     *   child, so nested calls are isolated and the caller survives intact. */

    /* ---- CDE graphics primitives (VGA mode 13h, 320x200 indexed color) ----
     * These are raw drawing calls; a normal GUI program should build widgets
     * through the cde_* desktop calls below.  Colors 0..15 match the VGA
     * palette (see gfx.h). */
    void   (*gfx_clear)(int color);
    void   (*gfx_pixel)(int x, int y, int color);
    void   (*gfx_line)(int x0, int y0, int x1, int y1, int color);
    void   (*gfx_rect)(int x, int y, int w, int h, int color);
    void   (*gfx_fill_rect)(int x, int y, int w, int h, int color);
    void   (*gfx_circle)(int cx, int cy, int r, int color);
    void   (*gfx_fill_circle)(int cx, int cy, int r, int color);
    void   (*gfx_text)(int x, int y, int color, const char *s);

    /* ---- polled PS/2 mouse ---- */
    int    (*mouse_x)(void);              /* absolute clamped X, 0..319 */
    int    (*mouse_y)(void);              /* absolute clamped Y, 0..199 */
    int    (*mouse_buttons)(void);         /* bit0 left, bit1 right, bit2 middle */

    /* ---- CDE desktop core: the kernel owns the desktop, widgets, cursor and
     * event queue; the GUI app only describes its UI and consumes events. ---- */
    int    (*cde_enter)(const char *title);   /* switch to mode 13h, init CDE */
    void   (*cde_exit)(void);                  /* leave desktop, restore text */
    int    (*cde_button)(int x, int y, int w, int h, const char *label, int tag);
    int    (*cde_list)(int x, int y, int w, int h, int tag);
    void   (*cde_list_items)(int id, const char **items, int n);
    int    (*cde_poll_event)(void *ev);       /* cde_event_t *; 1 = event, 0 = none */
    void   (*cde_redraw)(void);

    /* ---- API 2.4: mouse extras (works outside CDE too) ---- */
    int    (*mouse_dx)(void);                 /* movement since last poll */
    int    (*mouse_dy)(void);                 /* positive = down */
    int    (*mouse_left_clicked)(void);       /* 1 once per left press */
    /* ---- graphics extras ---- */
    int    (*gfx_text_width)(const char *s);  /* pixels for the 8-px font */
    int    (*gfx_text_height)(void);          /* 8 or 16 (VGA font) */
    void   (*gfx_hline)(int x, int y, int w, int color);
    void   (*gfx_vline)(int x, int y, int h, int color);
    /* ---- CDE extras ---- */
    int    (*cde_label)(int x, int y, const char *text, int color);
    /*   static text; returns the widget id (or -1).  Not clickable. */
    int    (*cde_checkbox)(int x, int y, int w, int h,
                           const char *label, int checked, int tag);
    /*   checkbox; its CDE_EVT_CLICK has ev.index = new state (0/1). */
    int    (*cde_checked)(int id);            /* current checkbox state */
    void   (*cde_progress)(int x, int y, int w, int h, int pct);  /* 0..100 */
    /* ---- system extras ---- */
    int    (*append)(const char *path, const char *data, int size);
    /*   append bytes to a file, creating it when absent; 0 = ok */
    int    (*random)(int max);                /* pseudo-random 0..max-1 */
    void   (*reboot)(void);                   /* reset the machine */

    /* ---- API 2.5: TCP sockets + monotonic time ---- */
    int    (*sock_open)(void);
    /*   allocate a connection slot; returns fd (0..3) or -1 */
    int    (*sock_connect)(int fd, const char *host, int port);
    /*   resolve + connect; 0 = established, -1 = failure/timeout */
    int    (*sock_send)(int fd, const char *buf, int len);
    /*   send up to 1460 bytes, waits for the previous ACK; len or -1 */
    int    (*sock_recv)(int fd, char *buf, int max);
    /*   buffered receive: >0 bytes, 0 = nothing yet, -1 = peer closed */
    int    (*sock_close)(int fd);
    /*   half-close: sends FIN and frees the slot */
    uint32_t (*ticks)(void);                  /* PIT ticks since boot (100 Hz) */

    /* ---- API 2.6: overlapping windows + bitmaps ---- */
    int      (*cde_win_create)(int x, int y, int cw, int ch,
                               const char *title, int tag);
    /*   client area cw x ch, frame added by the compositor; id or -1.
     *   Client areas are capped at 240x140, max CDE_MAX_WINS (3) windows. */
    void     (*cde_win_close)(int id);
    void     (*cde_win_move)(int id, int x, int y);
    void     (*cde_win_focus)(int id);
    int      (*cde_win_begin)(int id);
    /*   draw into the window's client buffer; (0,0) = client top-left */
    void     (*cde_win_end)(void);
    int      (*cde_win_count)(void);
    void     (*gfx_bitmap)(int x, int y, int w, int h, const uint8_t *pix);
    /*   raw 8bpp bitmap, one byte per pixel, row-major */
    void     (*gfx_flush)(void);
    /*   copy the dirty rectangles of the back buffer to video memory */

    /* ---- API 2.7: modern CDE controls ---- */
    int      (*cde_win_menubar)(int win, const char *titles);
    int      (*cde_win_menu_item)(int win, int menu, const char *label,
                                  int tag, int flags);
    void     (*cde_win_status)(int win, const char *text);
    int      (*cde_win_button)(int win, int x, int y, int w, int h,
                               const char *label, int tag);
    int      (*cde_win_label)(int win, int x, int y,
                              const char *text, int color);
    int      (*cde_win_check)(int win, int x, int y, int w, int h,
                              const char *label, int checked, int tag);
    int      (*cde_win_radio)(int win, int x, int y, int w, int h,
                              const char *label, int checked, int tag);
    int      (*cde_win_edit)(int win, int x, int y, int w, int h,
                             const char *text, int maxlen, int tag);
    int      (*cde_win_list)(int win, int x, int y, int w, int h, int tag);
    int      (*cde_win_progress)(int win, int x, int y, int w, int h, int pct);
    void     (*cde_win_group)(int win, int x, int y, int w, int h,
                              const char *label);
    void     (*cde_win_progress_value)(int id, int pct);
    int      (*cde_get_text)(int id, char *buf, int max);
    void     (*cde_set_text)(int id, const char *text);
    int      (*cde_focused_widget)(void);
    int      (*cde_win_resize)(int id, int cw, int ch);
    int      (*cde_win_maximize)(int id);
    int      (*cde_win_minimize)(int id);
    int      (*cde_win_is_maximized)(int id);
    int      (*cde_win_is_minimized)(int id);

    /* ---- API 2.8: desktop shell (wallpaper, icons, Start menu) ---- */
    void     (*cde_desktop_color)(int color);
    int      (*cde_desk_icon)(int x, int y, int kind,
                              const char *label, int tag);
    int      (*cde_start_button)(const char *label);
    void     (*cde_start_clear)(void);
    int      (*cde_start_item)(const char *label, int tag, int flags);
    int      (*cde_focused_win)(void);
    void     (*cde_list_select)(int id, int idx);
    void     (*cde_focus_widget)(int id);
    void     (*cde_list_scroll)(int id, int top);

    /* ---- API 2.9: filesystem operations for the desktop terminal ---- */
    int      (*fs_rm)(const char *path, int recursive);
    int      (*fs_cp)(const char *src, const char *dst);
    void     (*fs_statfs)(uint32_t *total_kb, uint32_t *free_kb);
    void     (*fs_pwd)(char *out, int max);

    /* ---- API 2.10: real shell inside the GUI terminal -------------- */
    /* cwd: directory to chdir into first (the terminal keeps its own cwd).
     * line: one command line.  out: captured console output, NUL-terminated.
     * Returns the number of bytes written.  Never blocks for a key. */
    int      (*sys_shell)(const char *cwd, const char *line,
                          char *out, int max);

    /* ---- API 2.11: mouse wheel + CDE preferences ------------------- */
    int      (*mouse_wheel)(void);
    void     (*mouse_set_speed)(int num, int den);
    void     (*cde_set_wheel_lines)(int n);
    int      (*cde_get_wheel_lines)(void);
    void     (*cde_set_taskbar_fold)(int mode);
    int      (*cde_get_taskbar_fold)(void);
    void     (*cde_set_desktop_color)(int color);
    int      (*cde_get_desktop_color)(void);
    int      (*cde_set_resolution)(int scale);
    int      (*cde_get_resolution)(void);
    int      (*cde_win_by_index)(int index);
    int      (*cde_wins_open_count)(void);
    void     (*cde_set_checked)(int id, int v);

    /* ---- API 2.12: rename, program kind, context menus, guest windows ---- */
    int      (*fs_rename)(const char *src, const char *dst);
    int      (*fs_ce_kind)(const char *path);
    int      (*cde_popup_start)(int x, int y);
    int      (*cde_popup_item)(const char *label, int tag, int flags);
    void     (*cde_popup_show)(void);
    void     (*cde_popup_close)(void);
    int      (*cde_guest_begin)(int cw, int ch, const char *title);
    void     (*cde_guest_end)(void);
    int      (*cde_guest_active)(void);
    void     (*cde_guest_pan)(int dx, int dy);
    void     (*cde_win_title)(int id, const char *title);

    /* ---- API 2.13: background jobs ---------------------------------
     * Start a program (or one shell command line) as its own process and
     * poll it from the event loop.  Nothing here blocks, which is what
     * keeps a terminal window alive while a program runs.
     *   cde_job_read  -> bytes copied (>=0), -1 when the job is gone
     *   cde_job_state -> 0 running, 1 finished, -1 no such job
     */
    int      (*cde_job_start)(const char *cwd, const char *path, const char *args);
    int      (*cde_job_shell)(const char *cwd, const char *cmdline);
    int      (*cde_job_read)(int job, char *buf, int cap);
    int      (*cde_job_write)(int job, const char *buf, int n);   /* stdin */
    int      (*cde_job_state)(int job);
    int      (*cde_job_exit)(int job);                            /* exit code */
    void     (*cde_job_close)(int job);                           /* kill + free */

    /* API 2.14: widget look + real power off */
    void     (*cde_widget_style)(int id, int style);
    void     (*cde_set_prompt)(int id, const char *text);
    void     (*poweroff)(void);                                   /* never returns */

    /* API 2.15: guest input ownership.  1 while a hosted program's window
     * is highlighted: the desktop must not touch shared CDE widgets then. */
    int      (*cde_guest_owns_input)(void);

    /* API 2.16: fd / pipe / signals (Phase 2).  Appended at the end so all
     * older .ce binaries keep their slot indices. */
    int      (*fd_open)(const char *path);          /* -> fd, -1 on error */
    int      (*fd_close)(int fd);
    int      (*fd_read)(int fd, char *buf, int max);
    int      (*fd_write)(int fd, const char *buf, int len);
    int      (*fd_dup2)(int oldfd, int newfd);
    int      (*fd_pipe)(int out[2]);                /* 0 = ok */
    int      (*fd_kill)(int pid, int sig);
    int      (*fd_signal)(int sig, void *handler);  /* returns old handler */

    /* API 2.17: fork (Phase 3b).  0 in the child, child pid in the parent. */
    int      (*fork)(void);

    /* API 2.18: driver model (Phase 9).
     *
     * KEEP THIS BLOCK IN SYNC WITH extapp/ce_abi.h.  There are two copies of
     * this struct (kernel side here, ring-3 side there) and they must agree
     * member for member: a .ce calls through slot indices, so a member that
     * exists only in the ring-3 header reads past the end of the kernel
     * table and lands on an ENOSYS stub (returns -1, no error message).
     * That is exactly how the first version of drv_register "silently
     * failed": the kernel table had 159 slots and the .ce expected 162. */
    int      (*drv_register)(const char *name, int kind, int io_base, int io_count);
    int      (*drv_outb)(int port, int val);
    int      (*drv_inb)(int port);

    /* API 2.19: user threads (Phase 10).  thread_create runs `entry(arg)`
     * on a new stack inside the SAME address space, so globals are shared.
     * thread_join blocks until it exits and returns its exit code. */
    int      (*thread_create)(void *entry, void *arg);
    int      (*thread_join)(int tid);

    /* API 2.20: complete driver API for programs.
     *
     * drv_list(index, buf, cap) enumerates the table: 1 = name filled,
     * 0 = end.  drv_info() reports what `drivers` shows.  drv_unregister()
     * removes a driver the caller owns.  drv_out/drv_in add 16/32-bit port
     * access next to the 8-bit helpers. */
    int      (*drv_list)(int index, char *name, int cap);
    int      (*drv_info)(const char *name, int *kind, int *owner,
                         int *io_base, int *io_count);
    int      (*drv_unregister)(const char *name);
    int      (*drv_out)(int port, int val, int width);
    int      (*drv_in)(int port, int width);

    /* API 2.21: driver data channels (Phase 9c).
     *
     * drv_attach(name) publishes /dev/<name> backed by a kernel ring.
     * drv_push() puts bytes where `cat /dev/<name>` will find them;
     * drv_pull() reads what a program wrote to /dev/<name>. */
    int      (*drv_attach)(const char *name);
    int      (*drv_push)(const char *name, const void *buf, int n);
    int      (*drv_pull)(const char *name, void *buf, int n);

    /* API 2.22: interrupts + sleeping (Phase 9d).
     *
     * drv_irq_claim(irq) asks the kernel to count that hardware line for
     * this process; drv_irq_poll(irq) returns how many fired since the last
     * call.  Interrupt context stays in the kernel -- the driver just polls,
     * so there is no user-space callback to get wrong.  sleep_ticks() lets a
     * resident driver idle for 10 ms per tick. */
    int      (*drv_irq_claim)(int irq);
    int      (*drv_irq_poll)(int irq);
    int      (*drv_irq_release)(int irq);
    void     (*sleep_ticks)(int n);

    /* API 2.23: hardware driver primitives (Phase 9e).  Kept in sync with
     * extapp/ce_abi.h; see that header for the per-call contract. */
    int      (*pci_conf_read)(int bus, int dev, int fn, int off);
    void     (*pci_conf_write)(int bus, int dev, int fn, int off, int val);
    unsigned int (*mmio_map)(unsigned int phys, int size);
    unsigned int (*virt_to_phys)(void *ptr);

    /* API 2.24: streamed file reads for user-mode drivers.  Unlike the
     * editor-view fd_open/fd_read (capped at 128 KB, no seek), these walk the
     * FAT32 cluster chain directly and handle files of any size.
     *   stream_open(path) -> handle >= 0, -1 on error
     *   stream_size(h)    -> total bytes, -1 on error
     *   stream_read(h,dst,len) -> bytes read (0 = EOF, -1 error), sequential
     *   stream_close(h)   -> release handle
     * Handles are per-process; order is strictly sequential (no seeking). */
    int      (*stream_open)(const char *path);
    int      (*stream_size)(int h);
    int      (*stream_read)(int h, void *dst, int len);
    void     (*stream_close)(int h);

    /* API 2.25: physically-contiguous DMA buffer.
     *
     * dma_alloc(size) returns a user pointer into a contiguous block of
     * physical RAM, or 0 on failure (size > 64 KiB).  Unlike alloc(), every
     * page of this buffer is physically adjacent, so the address
     * virt_to_phys() reports can be programmed straight into a device that
     * takes ONE base address for its DMA ring (ES1371 DAC1).  The buffer is
     * a per-run window: a second call re-maps the same pages, and the
     * contents do not survive a process restart.  Write PCM through the
     * returned pointer; there is no matching free (the window is reused). */
    unsigned int (*dma_alloc)(int size);

    /* API 2.26: desktop file icons + filesystem navigation helpers */
    void     (*cde_desk_clear)(void);
    int      (*fs_chdir)(const char *path);
    void     (*fs_volume_name)(char *out, int max);

    /* API 2.27: N3 demand-paged anonymous memory in the 1 GiB window.
     *   mmap(hint, len, prot, flags) -> user address (0 on failure).
     *   Ce_prot bits: 1=read 2=write.  flags bit0 = anonymous.
     *   Pages are zero-filled on first touch; munmap frees them. */
    unsigned int (*mmap)(unsigned int addr_hint, unsigned int len,
                         int prot, int flags);
    int      (*munmap)(unsigned int addr, unsigned int len);
    int      (*mprotect)(unsigned int addr, unsigned int len, int prot);

    /* API 2.28: volume-aware program lookup, environment, boot medium and
     * the two-column Start menu.  fs_which() resolves a program the same
     * way the shell does: explicit path, current directory's .ce first,
     * then $PATH, then /bin -- on the boot volume currently mounted. */
    int      (*fs_which)(const char *name, char *out, int max);
    int      (*env_get)(const char *name, char *out, int max);
    int      (*boot_medium)(void);   /* 0 unknown, 1 disk, 2 CD-ROM/RAM live */
    int      (*cde_start_item_icon)(const char *label, int tag, int icon,
                                    int flags);
    int      (*cde_start_side_item)(const char *label, int tag, int icon,
                                    int flags);
    void     (*cde_start_user)(const char *name);
    void     (*cde_start_shutdown)(const char *label, int tag);
    void     (*cde_start_programs)(const char *label, int tag);
    void     (*cde_start_search)(const char *hint);
    /* API 2.29: pinned taskbar launchers from /etc/taskbar/*.cl */
    void     (*cde_taskbar_clear)(void);
    int      (*cde_taskbar_item)(const char *label, int tag, int icon);
    /* API 2.30 (S0): universal Linux-syscall gateway.  nr is a Linux i386
     * __NR_* number, args points to 6 uint32_t words.  Returns >=0 or -errno.
     * New Linux/POSIX calls only extend the kernel table, never this ABI. */
    int      (*ce_syscall)(int nr, void *args);
} catos_api_t;

#define CE_PROT_READ   1
#define CE_PROT_WRITE  2
#define CE_MAP_ANON    1
#define CE_MAP_FIXED   0x10

/* Number of callable slots; used by the stub builder and as a compile-time
 * cross-check between the two headers (see ce.c). */
#define CE_API_SLOTS 203

/* install the API table (called once at boot) */
void ce_init(void);
/* runtime view of the table: used by the ring-3 syscall trampolines to
 * build one `mov eax,index; int 0x80; ret` stub per entry. */
void *ce_api_fn(int index);
int   ce_api_count(void);
#define CE_API_INDEX(field) ((int)(__builtin_offsetof(catos_api_t, field) / sizeof(void *)))

/* load a CE file (e.g. "/bin/hello.ce") from the FAT32 volume and run it;
 * argc/argv are the command-line arguments passed to ce_main().
 * On a paging-capable boot this spawns a ring-3 process and waits for it. */
int  ce_run(const char *path, int argc, char **argv);
/* Nested CE execution: saves the caller's image/bss/argv/heap, runs the
 * child, then restores everything.  Used by exec() and by the GUI terminal
 * so a program started from the desktop does not overwrite the desktop. */
int  ce_exec_nested(const char *path, int argc, char **argv);
/* Launch a child in a SEPARATE ring-3 address space and wait for it.
 * Used when a GUI (ring-3) app asks the shell to `run` a program: unlike
 * ce_exec_nested() this cannot overwrite the caller's code window. */
int  ce_run_nested(const char *path, int argc, char **argv);
/* run a CE program in ring 0 (the pre-v0.7 path): no isolation, but it
 * can be used to debug a program that trips over the user-mode boundary */
int  ce_run_ring0(const char *path, int argc, char **argv);
/* write the built-in CE apps and docs (compiled into the kernel image)
 * onto the FAT32 volume: the .ce files in /bin and the .TXT docs in
 * /appdevelop.  Skips files that already exist; safe to call after
 * format or at boot. */
void ce_install_builtins(void);
/* Optional progress hook for the GUI installer: called once per file with
 * (done, total, path).  Pass NULL to go back to silent installs. */
void ce_install_progress(void (*cb)(int done, int total, const char *path));

#endif

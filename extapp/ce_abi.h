#ifndef CE_ABI_H
#define CE_ABI_H

#include <stdint.h>

/*
 * CE ABI for CatOS applications.
 *
 * A CE program is a freestanding i386 binary with ce_main() at image
 * offset 0.  Before calling it the kernel:
 *   - loads the image at CE_LOAD_BASE (16 MiB),
 *   - zeroes bss_size bytes after the image,
 *   - writes the address of the system-call table into the 4-byte API
 *     slot at api_offset inside the image,
 *   - calls ce_main(argc, argv) with the command-line arguments from
 *     `run /bin/app.ce arg1 arg2 ...` (argv[0] is the .ce path).
 *
 * The header's `entry` field is always 0 (ce_main sits at image offset 0);
 * build_ce.sh stores the program kind in its high byte so a file manager
 * knows whether to give the program a terminal or a window: 0 = console,
 * 1 = GUI (it calls cde_enter() itself).  See fs_ce_kind().
 *
 * So a program starts with:
 *
 *     catos_api_t *__ce_api __attribute__((section(".ce_api")));
 *     __attribute__((section(".text.ce_entry")))
 *     int ce_main(int argc, char **argv) {
 *         CE_API()->write("hi\n");
 *         return 0;
 *     }
 *
 * and uses CE_API() (or the __ce_api global directly) for every system
 * call.  Link with extapp/ce.ld, extract with objcopy -O binary and
 * wrap with build/mkce.py.
 *
 * All functions return int: 0 = ok, negative = error, like fs.c codes.
 */

#define CE_LOAD_BASE 0x2000000u

typedef void (*ce_ls_cb)(int is_dir, const char *name, uint32_t size, void *ud);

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
    /* ---- beginner-friendly helpers (NULL-safe / bounds-checked) ---- */
    void   (*print_int)(int v);
    void   (*print_hex)(uint32_t v);
    void   (*set_fg)(int color);
    void   (*delay)(uint32_t ms);
    int    (*atoi)(const char *s);
    int    (*strlen)(const char *s);
    int    (*strcmp)(const char *a, const char *b);
    void   (*strcpy)(char *d, const char *s);
    int    (*getch)(void);
    int    (*file_exists)(const char *path);
    int    (*fsize)(const char *path);
    /* ---- networking (AMD PCnet-PCI, QEMU user-net) ---- */
    int    (*net_init)(void);                 /* init NIC (idempotent) */
    int    (*net_up)(void);                   /* 1 when NIC is running */
    int    (*http_get)(const char *url, char *buf, int max);
    /*   HTTP GET; bytes copied (>=0) or error:
     *   -1 NIC down  -2 hostname  -3 connect  -4 http status
     *   -5 response  -6 send */
    /* ---- extended networking (UDP / DNS / ping) ---- */
    int    (*net_dns)(const char *host, char *ip_out);
    int    (*net_udp_send)(const char *ip, int port, const char *data, int len);
    int    (*net_udp_recv)(char *ip, int *port, char *buf, int max);
    int    (*net_ping)(const char *ip);
    void   (*net_ip)(char *out);
    /* ---- process: run another CE program, pass args, get its exit code ----
     * Each nesting level gets its own stack; image/bss, heap, argv and kernel
     * context are saved/restored around the child, so nested calls isolate. */
    int    (*exec)(const char *path, int argc, char **argv);

    /* ---- CDE graphics primitives (VGA mode 13h, 320x200 indexed color) ---- */
    void   (*gfx_clear)(int color);
    void   (*gfx_pixel)(int x, int y, int color);
    void   (*gfx_line)(int x0, int y0, int x1, int y1, int color);
    void   (*gfx_rect)(int x, int y, int w, int h, int color);
    void   (*gfx_fill_rect)(int x, int y, int w, int h, int color);
    void   (*gfx_circle)(int cx, int cy, int r, int color);
    void   (*gfx_fill_circle)(int cx, int cy, int r, int color);
    void   (*gfx_text)(int x, int y, int color, const char *s);

    /* ---- polled PS/2 mouse ---- */
    int    (*mouse_x)(void);
    int    (*mouse_y)(void);
    int    (*mouse_buttons)(void);

    /* ---- CDE desktop core ---- */
    int    (*cde_enter)(const char *title);
    void   (*cde_exit)(void);
    int    (*cde_button)(int x, int y, int w, int h, const char *label, int tag);
    int    (*cde_list)(int x, int y, int w, int h, int tag);
    void   (*cde_list_items)(int id, const char **items, int n);
    int    (*cde_poll_event)(void *ev);
    void   (*cde_redraw)(void);

    /* ---- API 2.4: mouse extras (work outside CDE too) ---- */
    int    (*mouse_dx)(void);                 /* movement since last poll */
    int    (*mouse_dy)(void);                 /* positive = down */
    int    (*mouse_left_clicked)(void);       /* 1 once per left press */
    /* ---- graphics extras ---- */
    int    (*gfx_text_width)(const char *s);
    int    (*gfx_text_height)(void);
    void   (*gfx_hline)(int x, int y, int w, int color);
    void   (*gfx_vline)(int x, int y, int h, int color);
    /* ---- CDE extras ---- */
    int    (*cde_label)(int x, int y, const char *text, int color);
    int    (*cde_checkbox)(int x, int y, int w, int h,
                           const char *label, int checked, int tag);
    int    (*cde_checked)(int id);
    void   (*cde_progress)(int x, int y, int w, int h, int pct);
    /* ---- system extras ---- */
    int    (*append)(const char *path, const char *data, int size);
    int    (*random)(int max);
    void   (*reboot)(void);
    /* ---- API 2.5: TCP sockets + monotonic time ---- */
    int    (*sock_open)(void);
    int    (*sock_connect)(int fd, const char *host, int port);
    int    (*sock_send)(int fd, const char *buf, int len);
    int    (*sock_recv)(int fd, char *buf, int max);
    int    (*sock_close)(int fd);
    uint32_t (*ticks)(void);

    /* ---- API 2.6: overlapping windows + bitmaps ---- */
    int      (*cde_win_create)(int x, int y, int cw, int ch,
                               const char *title, int tag);
    void     (*cde_win_close)(int id);
    void     (*cde_win_move)(int id, int x, int y);
    void     (*cde_win_focus)(int id);
    int      (*cde_win_begin)(int id);
    void     (*cde_win_end)(void);
    int      (*cde_win_count)(void);
    void     (*gfx_bitmap)(int x, int y, int w, int h, const uint8_t *pix);
    void     (*gfx_flush)(void);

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
    int      (*sys_shell)(const char *cwd, const char *line,
                          char *out, int max);

    /* ---- API 2.11: mouse wheel + CDE preferences ------------------- */
    int      (*mouse_wheel)(void);            /* signed notches, cleared */
    void     (*mouse_set_speed)(int num, int den);
    void     (*cde_set_wheel_lines)(int n);
    int      (*cde_get_wheel_lines)(void);
    void     (*cde_set_taskbar_fold)(int mode);
    int      (*cde_get_taskbar_fold)(void);
    void     (*cde_set_desktop_color)(int color);
    int      (*cde_get_desktop_color)(void);
    int      (*cde_set_resolution)(int scale);/* 0 ok, -1 unsupported */
    int      (*cde_get_resolution)(void);     /* 1 or 2 */
	int      (*cde_win_by_index)(int index);  /* window id by taskbar slot */
	int      (*cde_wins_open_count)(void);    /* number of open windows */
    void     (*cde_set_checked)(int id, int v);

    /* ---- API 2.12: rename, program kind, context menus, guest windows ---- */
    int      (*fs_rename)(const char *src, const char *dst);
    int      (*fs_ce_kind)(const char *path); /* 1 GUI, 0 console, -1 not .ce */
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

    /* ---- API 2.14: widget look + real power off --------------------
     * cde_widget_style(id, CDE_STYLE_TERM) gives a list black paper with
     * green "catos:/$" prompt rows, and an edit box a black field whose
     * green prompt prefix is set with cde_set_prompt(). */
    void     (*cde_widget_style)(int id, int style);
    void     (*cde_set_prompt)(int id, const char *text);
    void     (*poweroff)(void);                                   /* never returns */

    /* ---- API 2.15: guest input ownership ---------------------------
     * 1 while a hosted program's window is highlighted.  The desktop must
     * stay off the shared CDE widgets in that frame. */
    int      (*cde_guest_owns_input)(void);

    /* ---- API 2.16: fd / pipe / signals (Phase 2) --------------------
     * Appended at the end so all older .ce binaries keep their slots. */
    int      (*fd_open)(const char *path);
    int      (*fd_close)(int fd);
    int      (*fd_read)(int fd, char *buf, int max);
    int      (*fd_write)(int fd, const char *buf, int len);
    int      (*fd_dup2)(int oldfd, int newfd);
    int      (*fd_pipe)(int out[2]);
    int      (*fd_kill)(int pid, int sig);
    int      (*fd_signal)(int sig, void *handler);

    /* ---- API 2.17: fork (Phase 3b) -------------------------------- */
    int      (*fork)(void);       /* 0 in child, pid in parent */

    /* ---- API 2.18: driver model (Phase 9) -------------------------
     * A .ce that wants to be a driver calls drv_register() once, declaring
     * the IO port range it needs; only then do drv_inb/drv_outb work, and
     * only for that process.  kind: 1 block, 2 net, 3 input, 4 char, 5 bus.
     * drv_register returns 0 on success. */
    int      (*drv_register)(const char *name, int kind, int io_base, int io_count);
    int      (*drv_outb)(int port, int val);
    int      (*drv_inb)(int port);          /* 0..255, -1 when not granted */

    /* ---- API 2.19: user threads (Phase 10) ------------------------
     * thread_create(entry, arg) starts entry(arg) on a fresh stack in this
     * same address space: globals, heap and fds are shared, exactly like
     * pthreads without the library.  Returns a tid (>0) or <0 on failure.
     * thread_join(tid) waits for it and returns its exit code. */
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

    /* ---- API 2.23: hardware driver primitives (Phase 9e) --------------
     * Everything a user-mode device driver needs, so a .ce can own its own
     * PCI hardware (e.g. a sound card) without kernel support for that
     * device.  Appended at the end: all older .ce binaries keep their slots.
     *
     * pci_conf_read/write: config space via CF8/CFC, no port claim needed.
     * mmio_map(phys,size): map a PCI memory BAR into a scratch VA in this
     *   process' window, uncacheable; returns the VA (0 on failure).
     * virt_to_phys(va): physical address of a user page (for bus-master DMA). */
    int      (*pci_conf_read)(int bus, int dev, int fn, int off);
    void     (*pci_conf_write)(int bus, int dev, int fn, int off, int val);
    unsigned int (*mmio_map)(unsigned int phys, int size);
    unsigned int (*virt_to_phys)(void *ptr);

    /* ---- API 2.24: streamed file reads for user-mode drivers ---------
     * fd_open/fd_read go through the 128 KB editor view and cannot stream a
     * real MP3.  These walk the FAT32 cluster chain directly (same reader
     * the kernel audio player uses) and handle files of any size.  Access
     * is strictly sequential from byte 0; handles are per-process.
     *   stream_open(path) -> handle >= 0, -1 on error
     *   stream_size(h)    -> total bytes
     *   stream_read(h,dst,len) -> bytes read (0 = EOF, -1 error)
     *   stream_close(h)   -> release handle */
    int      (*stream_open)(const char *path);
    int      (*stream_size)(int h);
    int      (*stream_read)(int h, void *dst, int len);
    void     (*stream_close)(int h);

    /* API 2.25: physically-contiguous DMA buffer (see include/ce.h).
     * Returns a user VA whose pages are physically adjacent, or 0. */
    unsigned int (*dma_alloc)(int size);

    /* API 2.26: desktop file icons + filesystem navigation helpers */
    void     (*cde_desk_clear)(void);
    int      (*fs_chdir)(const char *path);
    void     (*fs_volume_name)(char *out, int max);

    /* API 2.27: demand-paged anonymous memory in the 1 GiB window.
     * 1=read, 2=write; flags bit0 = anonymous. Returns 0 on failure. */
    unsigned int (*mmap)(unsigned int addr_hint, unsigned int len,
                         int prot, int flags);
    int      (*munmap)(unsigned int addr, unsigned int len);
    int      (*mprotect)(unsigned int addr, unsigned int len, int prot);

    /* API 2.28: volume-aware CE resolution, env, boot medium, rich Start
     * menu.  fs_which order: path -> cwd .ce -> $PATH dirs -> /bin. */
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
    /* API 2.30 (S0): universal Linux-syscall gateway. */
    int      (*ce_syscall)(int nr, void *args);
} catos_api_t;

#define CE_PROT_READ   1
#define CE_PROT_WRITE  2
#define CE_MAP_ANON    1
#define CE_MAP_FIXED   0x10

/* Start menu icon kinds for cde_start_item_icon / cde_start_side_item */
#ifndef CDE_START_ICON_PROGRAM
#define CDE_START_ICON_PROGRAM  0
#define CDE_START_ICON_COMPUTER 1
#define CDE_START_ICON_TERMINAL 2
#define CDE_START_ICON_EDITOR   3
#define CDE_START_ICON_FOLDER   4
#define CDE_START_ICON_SETTINGS 5
#define CDE_START_ICON_CALC     6
#define CDE_START_ICON_INFO     7
#define CDE_START_ICON_DOCS     8
#define CDE_START_ICON_PICTURES 9
#define CDE_START_ICON_MUSIC    10
#define CDE_START_ICON_GAMES    11
#define CDE_START_ICON_HELP     12
#define CDE_START_ICON_CONTROL  13
#define CDE_START_ICON_DEVICES  14
#define CDE_START_ICON_APP      15
#define CDE_START_ICON_MAX      15
#endif
#define CE_START_SIDE_MAX 8

/* Must match include/ce.h and CE_API_SLOTS; the kernel asserts this at
 * compile time so a forgotten member cannot fail silently at runtime. */
#define CE_ABI_SLOTS 203

/* the kernel overwrites this slot before entry; declare it in each app */
extern catos_api_t *__ce_api;
#define CE_API() (__ce_api)

#endif

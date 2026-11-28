#ifndef IPC_H
#define IPC_H

#include <stdint.h>

/* Phase 2: per-process file descriptors, pipes and signals.
 *
 * Design: "everything is a small integer".  Each process owns a bounded fd
 * table; fd 0/1/2 are console in/out/err.  A file fd points at a path (the
 * legacy single-buffer file API is still used underneath, one view per fd),
 * a pipe fd points at a shared ring buffer protected by a spinlock.
 *
 * The CE ABI gets these as appended API-2.16 entries so old .ce binaries
 * keep working unchanged.
 */

#define IPC_FD_MAX        8
#define STDIN_FD          0
#define STDOUT_FD         1
#define STDERR_FD         2

#define FD_FREE           0
#define FD_CONSOLE        1
#define FD_FILE           2
#define FD_PIPE           3

/* signals (subset) */
#define SIGKILL  9
#define SIGTERM 15
#define SIGINT   2

/* fd table operations (operate on the calling process) */
void     ipc_init(void);
int      ipc_open_file(const char *path, int write);  /* returns fd or -1 */
int      ipc_close(int fd);
int      ipc_read(int fd, char *buf, int max);
int      ipc_write(int fd, const char *buf, int len);
int      ipc_dup2(int oldfd, int newfd);
int      ipc_fd_kind(int fd);

/* pipe: returns two fds (read, write) via out[0], out[1].  0 = ok. */
int      ipc_pipe(int out[2]);

/* send a signal to a pid (0 = calling process).  0 = delivered. */
int      ipc_kill(int pid, int sig);
/* install a handler (0 = default).  Returns the old handler. */
typedef void (*sig_handler_t)(int);
sig_handler_t ipc_signal(int sig, sig_handler_t h);
/* deliver any pending signal for the current process; called from PIT. */
void     ipc_poll_signals(void);

/* selftest: pipe cascade + multi-open isolation + signals. */
int      ipc_selftest(void);

#endif

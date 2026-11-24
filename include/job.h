#ifndef JOB_H
#define JOB_H

/* Background jobs: a .ce program started by a windowed application and
 * watched without blocking it.
 *
 * A desktop program cannot call ce_run() to launch something: ce_run() waits
 * for the child and the whole desktop freezes with it.  A job wraps the same
 * process in a small record instead -- a pipe for its stdout and another for
 * its stdin -- so the shell can poll it from its event loop:
 *
 *     id = job_spawn(cwd, "/bin/calc.ce", "");
 *     ...   n = job_read_out(id, buf, sizeof buf);      (non-blocking)
 *           job_state(id) == 1  ->  job_exit_code(id), job_close(id)
 *
 * Output written by a job's process through api_write() is diverted into the
 * job buffer (job_write_out() decides by looking at the current pid), and
 * its api_readline() blocks on the job's input queue instead of the
 * keyboard.  That is what makes an interactive program usable inside a
 * window: the window feeds it with job_push_in().
 */

#define JOB_MAX 4

/* Start `path` as its own process and return a job id (>0), or a negative
 * proc_spawn() error.  `args` is split on spaces; argv[0] is the path. */
int  job_spawn(const char *cwd, const char *path, const char *args);

/* Same, but hands the program up to two verbatim arguments (no splitting):
 * used to pass a whole command line to /bin/sh.ce. */
int  job_spawn_two(const char *cwd, const char *path,
                   const char *a1, const char *a2);

/* Job id owned by `pid`, or 0 when that process was not started as a job. */
int  job_of_pid(int pid);

/* Job id of the calling process, or 0. */
int  job_self(void);

/* 1 when the text was consumed (the caller must not also print it). */
int  job_write_out(const char *s, int n);

/* Non-blocking read of pending output; bytes copied, -1 when the id is dead.
 * The buffer keeps whatever did not fit. */
int  job_read_out(int id, char *buf, int cap);

/* Queue bytes on the job's stdin.  Returns the number accepted. */
int  job_push_in(int id, const char *buf, int n);

/* Blocking line read for the job's own process (used by api_readline).
 * Returns the length, or -1 on end-of-input. */
int  job_read_line(int id, char *buf, int cap);

/* 0 = still running, 1 = finished, -1 = no such job. */
int  job_state(int id);

/* Exit code of a finished job (0 until job_state() reports 1). */
int  job_exit_code(int id);

/* Kill and release the job slot. */
void job_close(int id);

/* Close the input side (the program sees end-of-input). */
void job_close_input(int id);

#endif

/* job.c - the background-job layer (see include/job.h).
 *
 * Everything here is deliberately small and static: a job's buffers are
 * fixed-size arrays inside the record, so starting a program can never fail
 * because the heap is fragmented, and a job that is never reaped only costs
 * one slot.
 */
#include "job.h"
#include "proc.h"
#include "fs.h"

#define JOB_OUT_CAP 8192
#define JOB_IN_CAP  1024

typedef struct {
    int  used;
    int  pid;
    int  code;                 /* exit code once the process is a zombie */
    int  written;              /* job_state() saw the zombie */
    int  closed;               /* input side closed by the reader */
    int  dropped;              /* bytes lost because the pipe was full */
    int  out_len;
    char out[JOB_OUT_CAP];
    int  in_head, in_tail;
    char in[JOB_IN_CAP];
} job_t;

static job_t jobs[JOB_MAX];

static void jzero(void *d, int n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = 0;
}

static job_t *job_slot(int id) {
    if (id <= 0 || id > JOB_MAX) return 0;
    return jobs[id - 1].used ? &jobs[id - 1] : 0;
}

int job_of_pid(int pid) {
    if (pid <= 0) return 0;
    for (int i = 0; i < JOB_MAX; i++)
        if (jobs[i].used && jobs[i].pid == pid) return i + 1;
    return 0;
}

int job_self(void) { return job_of_pid(proc_current_pid()); }

static int job_alloc(int pid) {
    for (int i = 0; i < JOB_MAX; i++) {
        if (jobs[i].used) continue;
        jzero(&jobs[i], (int)sizeof(job_t));
        jobs[i].used = 1;
        jobs[i].pid = pid;
        return i + 1;
    }
    return -1;
}

static int spawn_ex(const char *cwd, const char *path, int argc, char **argv) {
    /* The child inherits the global cwd, which is all fs_*() takes; the
     * caller's own notion of a cwd lives in its window, so restore it. */
    char save[FS_PATH_MAX];
    fs_pwd(save, (int)sizeof(save));
    int moved = 0;
    if (cwd && *cwd) { fs_chdir(cwd); moved = 1; }

    int pid = proc_spawn(path, argc, argv);

    if (moved) fs_chdir(save);
    if (pid < 0) return pid;

    int id = job_alloc(pid);
    if (id < 0) {
        proc_kill(pid);
        proc_reap_pid(pid);
        return -3;
    }
    return id;
}

int job_spawn_two(const char *cwd, const char *path,
                  const char *a1, const char *a2) {
    if (!path || !*path) return -1;
    char *argv[3];
    argv[0] = (char *)path;
    argv[1] = (char *)(a1 ? a1 : "");
    argv[2] = (char *)(a2 ? a2 : "");
    int argc = a1 ? (a2 ? 3 : 2) : 1;
    return spawn_ex(cwd, path, argc, argv);
}

int job_spawn(const char *cwd, const char *path, const char *args) {
    if (!path || !*path) return -1;

    char abuf[256];
    char *argv[12];
    int argc = 0;
    argv[argc++] = (char *)path;
    if (args && *args) {
        const char *p = args;
        int n = 0;
        while (*p && argc < 12) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            argv[argc++] = &abuf[n];
            while (*p && *p != ' ' && *p != '\t' && n < (int)sizeof(abuf) - 1)
                abuf[n++] = *p++;
            abuf[n] = 0;
            n++;
        }
    }
    return spawn_ex(cwd, path, argc, argv);
}

int job_write_out(const char *s, int n) {
    if (!s || n <= 0) return 0;
    job_t *j = job_slot(job_self());
    if (!j) return 0;
    int room = JOB_OUT_CAP - j->out_len;
    if (room <= 0) { j->dropped += n; return 1; }
    int k = n < room ? n : room;
    for (int i = 0; i < k; i++) j->out[j->out_len + i] = s[i];
    j->out_len += k;
    if (k < n) j->dropped += n - k;
    return 1;
}

int job_read_out(int id, char *buf, int cap) {
    job_t *j = job_slot(id);
    if (!j || !buf || cap <= 0) return -1;
    int n = j->out_len;
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) buf[i] = j->out[i];
    if (n < j->out_len) {
        for (int i = n; i < j->out_len; i++) j->out[i - n] = j->out[i];
        j->out_len -= n;
    } else {
        j->out_len = 0;
    }
    return n;
}

int job_push_in(int id, const char *buf, int n) {
    job_t *j = job_slot(id);
    if (!j || !buf || n <= 0) return -1;
    int put = 0;
    for (int i = 0; i < n; i++) {
        int nx = (j->in_tail + 1) % JOB_IN_CAP;
        if (nx == j->in_head) break;              /* queue full */
        j->in[j->in_tail] = buf[i];
        j->in_tail = nx;
        put++;
    }
    return put;
}

int job_read_line(int id, char *buf, int cap) {
    job_t *j = job_slot(id);
    if (!j || !buf || cap < 2) return -1;
    int n = 0;
    for (;;) {
        while (j->in_head != j->in_tail) {
            char c = j->in[j->in_head];
            j->in_head = (j->in_head + 1) % JOB_IN_CAP;
            if (c == '\n') { buf[n] = 0; return n; }
            if (n < cap - 1) buf[n++] = c;
        }
        if (j->closed || !j->used) { buf[n] = 0; return n ? n : -1; }
        /* Sleep between polls instead of spinning: the desktop runs in
         * another task and is the one that feeds this queue. */
        __asm__ volatile ("sti; hlt; cli");
    }
}

int job_state(int id) {
    job_t *j = job_slot(id);
    if (!j) return -1;
    int code = 0;
    int r = proc_peek(j->pid, &code);
    if (r < 0) return 1;                 /* vanished: report as finished */
    if (r == 1) { j->code = code; j->written = 1; return 1; }
    return 0;
}

int job_exit_code(int id) {
    job_t *j = job_slot(id);
    return j ? j->code : -1;
}

void job_close_input(int id) {
    job_t *j = job_slot(id);
    if (j) j->closed = 1;
}

void job_close(int id) {
    job_t *j = job_slot(id);
    if (!j) return;
    int code = 0;
    if (proc_peek(j->pid, &code) == 0) proc_kill(j->pid);
    proc_reap_pid(j->pid);
    j->used = 0;
    j->pid = 0;
}

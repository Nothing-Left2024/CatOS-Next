/* sync.c - Phase 1 synchronization primitives.
 *
 * spinlock is a pure CAS loop; mutex/semaphore sleep through proc.c's
 * BLOCKED state and are woken by the owner.  A tiny wait-for-graph checker
 * reports AB-BA cycles instead of letting the system hang silently.
 */
#include "sync.h"
#include "proc.h"
#include "vga.h"
#include "io.h"

static volatile int lockdep_violations;

static void ser_puts(const char *s) {
    while (*s) {
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)*s++);
    }
}

static void ser_dec(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    char o[12]; int k = 0;
    while (n) o[k++] = b[--n];
    o[k] = 0;
    ser_puts(o);
}

/* ---------------- spinlock ---------------- */
void spin_init(spinlock_t *l, const char *name) {
    l->locked = 0; l->name = name;
}

int spin_trylock(spinlock_t *l) {
    return atomic_cas_u32(&l->locked, 0, 1) == 0;
}

void spin_lock(spinlock_t *l) {
    while (atomic_cas_u32(&l->locked, 0, 1) != 0) {
        __asm__ volatile ("pause");
    }
}

void spin_unlock(spinlock_t *l) {
    atomic_set_u32(&l->locked, 0);
}

/* ---------------- wait queue ---------------- */
void wq_init(waitqueue_t *q, const char *name) {
    for (int i = 0; i < SYNC_WAIT_MAX; i++) q->pids[i] = 0;
    q->name = name;
}

int wq_add(waitqueue_t *q, int pid) {
    if (pid <= 0) return -1;
    for (int i = 0; i < SYNC_WAIT_MAX; i++) {
        if (q->pids[i] == pid) return 0;      /* idempotent */
        if (q->pids[i] == 0) { q->pids[i] = pid; return 0; }
    }
    return -1;
}

int wq_remove(waitqueue_t *q, int pid) {
    for (int i = 0; i < SYNC_WAIT_MAX; i++) {
        if (q->pids[i] == pid) { q->pids[i] = 0; return 1; }
    }
    return 0;
}

int wq_wake_one(waitqueue_t *q) {
    for (int i = 0; i < SYNC_WAIT_MAX; i++) {
        int pid = q->pids[i];
        if (pid > 0) {
            q->pids[i] = 0;
            proc_unblock(pid);
            return pid;
        }
    }
    return 0;
}

/* ---------------- lockdep ---------------- */
/* wait_target[pid] = pid whose lock `pid` is sleeping on (0 = none).
 * Following the chain detects a cycle: A waits on B's mutex while B waits
 * on A's mutex. */
static int wait_cycle(int self, int owner) {
    int cur = owner;
    for (int i = 0; i < PROC_MAX && cur > 0; i++) {
        if (cur == self) return 1;
        cur = proc_get_wait_target(cur);
    }
    return 0;
}

void sync_lockdep_reset(void) { lockdep_violations = 0; }
int  sync_lockdep_violations(void) { return (int)lockdep_violations; }

void sync_lockdep_dump(void) {
    ser_puts("[lockdep] wait-for graph:\n");
    for (int pid = 1; pid < PROC_MAX; pid++) {
        int owner = proc_get_wait_target(pid);
        if (!owner) continue;
        ser_puts("  pid "); ser_dec((uint32_t)pid);
        ser_puts(" -> pid "); ser_dec((uint32_t)owner);
        ser_puts("\n");
    }
}

/* ---------------- mutex ---------------- */
void mutex_init(mutex_t *m, const char *name) {
    m->locked = 0; m->owner = 0; wq_init(&m->wq, name); m->name = name;
}

int mutex_trylock(mutex_t *m) {
    int pid = proc_current_pid();
    if (atomic_cas_u32(&m->locked, 0, 1) != 0) return 0;
    m->owner = pid;
    return 1;
}

void mutex_lock(mutex_t *m) {
    int pid = proc_current_pid();
    for (;;) {
        if (atomic_cas_u32(&m->locked, 0, 1) == 0) {
            m->owner = pid;
            proc_set_wait_target(pid, 0);
            return;
        }
        int owner = m->owner;
        if (owner > 0 && wait_cycle(pid, owner)) {
            lockdep_violations++;
            ser_puts("[lockdep] AB-BA deadlock detected on '");
            ser_puts(m->name ? m->name : "?");
            ser_puts("' (pid "); ser_dec((uint32_t)pid);
            ser_puts(" waits on "); ser_dec((uint32_t)owner);
            ser_puts(")\n");
            sync_lockdep_dump();
        }
        wq_add(&m->wq, pid);
        proc_set_wait_target(pid, owner);
        proc_block_current();
        wq_remove(&m->wq, pid);
    }
}

void mutex_unlock(mutex_t *m) {
    int pid = proc_current_pid();
    if (m->owner == pid) {
        m->owner = 0;
        proc_set_wait_target(pid, 0);
    }
    atomic_set_u32(&m->locked, 0);
    wq_wake_one(&m->wq);
}

/* ---------------- semaphore ---------------- */
void sem_init(semaphore_t *s, int value, const char *name) {
    s->count = value; mutex_init(&s->m, name); wq_init(&s->wq, name); s->name = name;
}

void sem_wait(semaphore_t *s) {
    int pid = proc_current_pid();
    for (;;) {
        mutex_lock(&s->m);
        if (s->count > 0) {
            s->count--;
            mutex_unlock(&s->m);
            return;
        }
        wq_add(&s->wq, pid);
        mutex_unlock(&s->m);
        proc_block_current();
        wq_remove(&s->wq, pid);
    }
}

void sem_post(semaphore_t *s) {
    mutex_lock(&s->m);
    s->count++;
    mutex_unlock(&s->m);
    wq_wake_one(&s->wq);
}

/* ---------------- selftest ---------------- */
#define SYNC_TEST_OPS   100000u
#define SYNC_MUTEX_OPS  200u

static mutex_t g_counter_lock = MUTEX_INIT("counter");
static spinlock_t g_spin_lock = SPINLOCK_INIT("spin");
static volatile uint32_t g_counter;
static volatile int g_threads_done;

static void spin_worker(void *arg) {
    uint32_t ops = (uint32_t)(uintptr_t)arg;
    for (uint32_t i = 0; i < ops; i++) {
        spin_lock(&g_spin_lock);
        g_counter++;
        spin_unlock(&g_spin_lock);
    }
    atomic_fetch_add_u32((volatile uint32_t *)&g_threads_done, 1);
}

static void mutex_worker(void *arg) {
    uint32_t ops = (uint32_t)(uintptr_t)arg;
    for (uint32_t i = 0; i < ops; i++) {
        mutex_lock(&g_counter_lock);
        g_counter++;
        mutex_unlock(&g_counter_lock);
    }
    atomic_fetch_add_u32((volatile uint32_t *)&g_threads_done, 1);
}

static void report(const char *name, int ok, uint32_t got, uint32_t want) {
    vga_set_fg(ok ? VGA_LIGHT_GREEN : VGA_LIGHT_RED);
    vga_write(ok ? "PASS " : "FAIL ");
    vga_write(name);
    vga_write(" got=");
    {
        char b[12]; int n = 0; uint32_t v = got;
        if (!v) b[n++] = '0';
        while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) vga_putc(b[--n]);
    }
    vga_write(" want=");
    {
        char b[12]; int n = 0; uint32_t v = want;
        if (!v) b[n++] = '0';
        while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) vga_putc(b[--n]);
    }
    vga_write("\n");
    vga_set_fg(VGA_WHITE);
    ser_puts(ok ? "[sync] PASS " : "[sync] FAIL ");
    ser_puts(name); ser_puts("\n");
}

int sync_selftest(void) {
    int a, b, rc = 0;
    uint32_t want;

    vga_write("\n[sync] Phase 1 selftest\n");
    ser_puts("[sync] selftest begin\n");

    /* 1. spinlock: two threads, exact count */
    g_counter = 0; g_threads_done = 0;
    sync_lockdep_reset();
    a = kthread_create(spin_worker, (void *)(uintptr_t)SYNC_TEST_OPS, "spin-a");
    b = kthread_create(spin_worker, (void *)(uintptr_t)SYNC_TEST_OPS, "spin-b");
    if (a < 0 || b < 0) {
        report("kthread_create", 0, 0, 2);
        return -1;
    }
    proc_wait(a); proc_wait(b);
    want = SYNC_TEST_OPS * 2;
    report("spinlock 200k increments", g_counter == want, g_counter, want);
    if (g_counter != want) rc = -1;

    /* 2. mutex: real contention (both threads sleep and are woken) */
    g_counter = 0; g_threads_done = 0;
    a = kthread_create(mutex_worker, (void *)(uintptr_t)SYNC_MUTEX_OPS, "mtx-a");
    b = kthread_create(mutex_worker, (void *)(uintptr_t)SYNC_MUTEX_OPS, "mtx-b");
    if (a < 0 || b < 0) {
        report("mutex kthread_create", 0, 0, 2);
        return -1;
    }
    proc_wait(a); proc_wait(b);
    want = SYNC_MUTEX_OPS * 2;
    report("mutex 400 increments", g_counter == want, g_counter, want);
    if (g_counter != want) rc = -1;

    /* 3. lockdep: construct a deliberate 1 -> 2 -> 1 wait cycle and check
     *    that the detector sees it.  No real deadlock is created. */
    sync_lockdep_reset();
    proc_set_wait_target(1, 2);
    proc_set_wait_target(2, 0);
    int cycle_absent = wait_cycle(1, 2);       /* 1 waits 2, 2 waits none */
    proc_set_wait_target(2, 1);
    int cycle_present = wait_cycle(1, 2);      /* 1 <-> 2 */
    proc_set_wait_target(1, 0);
    proc_set_wait_target(2, 0);
    report("lockdetects AB-BA", (!cycle_absent && cycle_present),
           (uint32_t)((cycle_absent ? 1 : 0) | (cycle_present ? 2 : 0)), 2);
    if (cycle_absent || !cycle_present) rc = -1;

    vga_write(rc == 0 ? "[sync] ALL PASS\n" : "[sync] FAILED\n");
    return rc;
}

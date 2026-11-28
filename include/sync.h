#ifndef SYNC_H
#define SYNC_H

#include <stdint.h>

/* Phase 1 synchronization primitives.
 *
 * Locking rules (see MODERN_OS_ROADMAP.md §5):
 *   - spinlock: short, non-sleeping critical sections only.  Never hold one
 *     across a blocking call; on SMP the owner may be preempted and the
 *     waiter would burn a full time slice (no deadlock, but wasted work).
 *   - mutex / semaphore: may sleep.  Only callable from task context with
 *     interrupts enabled; never from an IRQ handler.
 *   - lockdep: a tiny wait-for-graph checker catches AB-BA cycles between
 *     mutexes when SYNC_LOCKDEP is enabled (default on in selftests).
 */

#define SYNC_WAIT_MAX 8

/* ---------------- atomic operations ---------------- */
static inline uint32_t atomic_cas_u32(volatile uint32_t *p,
                                      uint32_t expected, uint32_t desired) {
    uint32_t prev;
    /* %1 is the memory operand; %0 is EAX (the implicit CMPXCHG accumulator
     * and our return value).  Locking a register destination is invalid. */
    __asm__ volatile ("lock cmpxchgl %2, %1"
                      : "=a" (prev), "+m" (*p)
                      : "r" (desired), "a" (expected)
                      : "memory");
    return prev;
}

static inline uint32_t atomic_fetch_add_u32(volatile uint32_t *p, uint32_t v) {
    return __sync_fetch_and_add(p, v);
}

static inline uint32_t atomic_fetch_sub_u32(volatile uint32_t *p, uint32_t v) {
    return __sync_fetch_and_sub(p, v);
}

static inline void atomic_set_u32(volatile uint32_t *p, uint32_t v) {
    __asm__ volatile ("movl %1, %0" : "=m" (*p) : "r" (v) : "memory");
}

/* ---------------- spinlock ---------------- */
typedef struct {
    volatile uint32_t locked;
    const char *name;
} spinlock_t;

#define SPINLOCK_INIT(n) { 0, (n) }

void spin_init(spinlock_t *l, const char *name);
int  spin_trylock(spinlock_t *l);
void spin_lock(spinlock_t *l);
void spin_unlock(spinlock_t *l);

/* ---------------- wait queue ---------------- */
/* A bounded PID list.  Waking a task only marks it READY; the normal PIT
 * scheduler decides when it actually runs. */
typedef struct {
    int pids[SYNC_WAIT_MAX];
    const char *name;
} waitqueue_t;

#define WAITQUEUE_INIT(n) { { 0 }, (n) }

void wq_init(waitqueue_t *q, const char *name);
int  wq_add(waitqueue_t *q, int pid);       /* 0 ok, -1 full */
int  wq_remove(waitqueue_t *q, int pid);    /* 1 removed, 0 absent */
int  wq_wake_one(waitqueue_t *q);           /* pid woken, 0 empty */

/* ---------------- mutex (may sleep) ---------------- */
typedef struct {
    volatile uint32_t locked;
    volatile int owner;                 /* pid of holder, 0 = free */
    waitqueue_t wq;
    const char *name;
} mutex_t;

#define MUTEX_INIT(n) { 0, 0, WAITQUEUE_INIT(n), (n) }

void mutex_init(mutex_t *m, const char *name);
int  mutex_trylock(mutex_t *m);             /* 1 acquired, 0 busy */
void mutex_lock(mutex_t *m);                /* sleeps while contended */
void mutex_unlock(mutex_t *m);

/* ---------------- semaphore (may sleep) ---------------- */
typedef struct {
    volatile int count;
    mutex_t m;
    waitqueue_t wq;
    const char *name;
} semaphore_t;

void sem_init(semaphore_t *s, int value, const char *name);
void sem_wait(semaphore_t *s);
void sem_post(semaphore_t *s);

/* ---------------- lockdep-style diagnostics ---------------- */
void sync_lockdep_reset(void);
int  sync_lockdep_violations(void);         /* cumulative AB-BA count */
void sync_lockdep_dump(void);               /* prints the wait-for graph */

/* Hooks into proc.c (implemented there).  Exposed here so sync.c does not
 * need to include the private process table. */
void proc_set_wait_target(int pid, int owner_pid);
int  proc_get_wait_target(int pid);

/* ---------------- Phase 1 selftest ---------------- */
/* Runs two kernel threads contending on one mutex (100000 increments each)
 * plus a deliberate AB-BA cycle to exercise lockdep.
 * Returns 0 on success, negative on failure.  Prints details to COM1/VGA. */
int sync_selftest(void);

#endif

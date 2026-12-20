/* dpc.c - ISR-deferred work queue (plan N1.6).
 *
 * The queue is a singly-linked FIFO of caller-owned dpc_t nodes.  Queueing
 * is safe from interrupt context: it only takes the irq_save/restore guard
 * and never calls the node body.  drain() runs each body in FIFO order and
 * records a counter for the originating IRQ. */
#include "dpc.h"
#include "io.h"

static dpc_t *dpc_head;
static dpc_t *dpc_tail;
static uint32_t dpc_total_runs;
static uint32_t dpc_irq_runs[16];

void dpc_init(void) {
    dpc_head = 0;
    dpc_tail = 0;
    dpc_total_runs = 0;
    for (int i = 0; i < 16; i++) dpc_irq_runs[i] = 0;
}

void dpc_queue_irq(int irq, dpc_t *d) {
    if (!d) return;
    uint32_t fl = irq_save();
    if (!d->queued) {
        d->queued = 1;
        d->irq = irq;
        d->next = 0;
        if (dpc_tail) dpc_tail->next = d;
        else          dpc_head = d;
        dpc_tail = d;
    }
    irq_restore(fl);
}

void dpc_queue(dpc_t *d) { dpc_queue_irq(-1, d); }

int dpc_pending(void) { return dpc_head != 0; }

void dpc_drain(void) {
    uint32_t fl = irq_save();
    dpc_t *p = dpc_head;
    dpc_head = 0;
    dpc_tail = 0;
    irq_restore(fl);

    while (p) {
        dpc_t *next = p->next;
        p->queued = 0;
        p->next = 0;
        if (p->fn) p->fn(p->arg);
        dpc_total_runs++;
        if (p->irq >= 0 && p->irq < 16) dpc_irq_runs[p->irq]++;
        p = next;
    }
}

uint32_t dpc_runs_total(void) { return dpc_total_runs; }

uint32_t dpc_runs_irq(int irq) {
    if (irq < 0 || irq >= 16) return 0;
    return dpc_irq_runs[irq];
}

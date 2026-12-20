#ifndef DPC_H
#define DPC_H

/* Deferred procedure calls (plan N1.6).
 *
 * ISRs do only the minimum: acknowledge the device and queue a DPC.  The
 * queued work runs after the LAPIC/PIC EOI with interrupts in their normal
 * state, so it may allocate, take spinlocks, etc.  One FIFO queue for now;
 * the API carries the originating IRQ for irqstat accounting. */
#include <stdint.h>

typedef struct dpc {
    struct dpc *next;
    void (*fn)(void *arg);
    void *arg;
    int   irq;      /* owning IRQ line, -1 = none */
    int   queued;
} dpc_t;

void dpc_init(void);
void dpc_queue(dpc_t *d);
void dpc_queue_irq(int irq, dpc_t *d);
int  dpc_pending(void);
void dpc_drain(void);
uint32_t dpc_runs_total(void);
uint32_t dpc_runs_irq(int irq);

#endif

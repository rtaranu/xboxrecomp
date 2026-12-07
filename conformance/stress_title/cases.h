/*
 * cases.h - the case groups and the worker harness they share
 */
#ifndef STRESS_CASES_H
#define STRESS_CASES_H

#include <stdint.h>

typedef uint32_t (*op_fn)(volatile void *word, uint32_t count, uint32_t arg);

typedef struct {
    op_fn fn;
    volatile void *word;
    uint32_t rounds;    /* total rounds, run in chunks so progress shows */
    uint32_t arg;
    int index;          /* this worker's progress slot */
    uint32_t misses;    /* summed return values */
} job_t;

/* Runs each job on its own thread at the given priority (a Win32 relative
 * value), all released together, and returns once every one has ended. */
void run_jobs(job_t *jobs, int n, int priority);

void cases_atomic(void);
void cases_who(void);
void cases_wake(void);
void cases_suspend(void);
void cases_lock(void);
void cases_irq(void);
void cases_io(void);
void cases_boost(void);

/* The vertical blank routine's run count, or NULL if it is not connected. */
volatile long *irq_vblank_counter(void);

#endif

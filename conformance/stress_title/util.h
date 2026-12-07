/*
 * util.h - what the case groups share: an ordered trace of who ran, thread
 * creation at a priority, and the priority calls on the thread object
 */
#ifndef STRESS_UTIL_H
#define STRESS_UTIL_H

#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

/* An exact trace: each step appends one letter, in the order the steps ran.
 * Appending takes no kernel call and no lock beyond one locked add. */
void trace_reset(void);
void trace(char step);
const char *trace_str(void);

/* A thread at the process base plus `increment` (KeSetBasePriorityThread,
 * as SetThreadPriority does). Created suspended, the priority set, then
 * resumed unless `suspended`. */
HANDLE spawn(LPTHREAD_START_ROUTINE fn, void *arg, LONG increment, int suspended);

/* The thread object behind a handle (its reference is dropped at once: the
 * handle keeps the thread alive). */
PKTHREAD kthread_of(HANDLE h);

/* The caller's own base priority increment; returns the old one. */
LONG set_self(LONG increment);

/* Waits for a thread and closes its handle. */
void join(HANDLE h);

/* The same with a limit, for a case that may hang: returns 0 and leaves the
 * handle open if the thread has not ended within `ms` (my limit, so one hang
 * does not hide the cases after it; never part of a result). */
int join_for(HANDLE h, DWORD ms);

/* Lets lower threads reach their waits: the caller blocks for a while. A
 * set-up step only, never part of a result. */
void settle(void);

#endif

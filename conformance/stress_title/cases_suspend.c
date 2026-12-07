/*
 * cases_suspend.c - suspend and resume
 *
 * The caller runs at +2 unless a case says otherwise, so a thread it makes
 * ready below it runs only when the caller blocks. Trace letters: 'a' a step
 * of the caller, 't' the other thread's step, others named in each case.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdio.h>

static HANDLE s_ev, s_self;
static volatile LONG s_count, s_stop;

static DWORD __stdcall wait_then_t(void *arg)
{
    (void)arg;
    WaitForSingleObject(s_ev, INFINITE);
    trace('t');
    return 0;
}

static DWORD __stdcall step_t(void *arg) { (void)arg; trace('t'); return 0; }

/* Suspend twice and resume three times: what each call returns. */
static void counts(void)
{
    s_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = spawn(wait_then_t, NULL, 0, 0);
    settle();
    DWORD s1 = SuspendThread(t), s2 = SuspendThread(t);
    DWORD r1 = ResumeThread(t), r2 = ResumeThread(t), r3 = ResumeThread(t);
    SetEvent(s_ev);
    join(t);
    CloseHandle(s_ev);
    report_line("suspend.counts", "exact", "s1=%lu s2=%lu r1=%lu r2=%lu r3=%lu",
                (unsigned long)s1, (unsigned long)s2, (unsigned long)r1,
                (unsigned long)r2, (unsigned long)r3);
}

/* A resume that comes before its suspend is not kept for it. */
static void resume_first(void)
{
    trace_reset();
    s_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = spawn(wait_then_t, NULL, 0, 0);
    settle();
    DWORD r0 = ResumeThread(t);
    DWORD s0 = SuspendThread(t);
    SetEvent(s_ev);
    settle();
    trace('a');
    ResumeThread(t);
    join(t);
    CloseHandle(s_ev);
    report_line("suspend.resume_first", "exact", "r0=%lu s0=%lu trace=%s",
                (unsigned long)r0, (unsigned long)s0, trace_str());
}

/* A thread created suspended runs nothing before its resume. */
static DWORD __stdcall count_once(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&s_count, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static void created_suspended(void)
{
    s_count = 0;
    HANDLE t = spawn(count_once, NULL, 1, 1);
    settle();
    LONG before = s_count;
    ResumeThread(t);
    join(t);
    report_line("suspend.created_suspended", "exact", "before=%ld after=%ld",
                (long)before, (long)s_count);
}

/* A lower thread that counts with no kernel call, suspended between two of
 * the caller's sleeps: it stops, and goes on after the resume. */
static DWORD __stdcall counter(void *arg)
{
    (void)arg;
    while (!s_stop)
        s_count++;
    return 0;
}

static void running_lower(void)
{
    s_count = 0;
    s_stop = 0;
    HANDLE t = spawn(counter, NULL, -1, 0);
    settle();
    LONG c0 = s_count;
    SuspendThread(t);
    settle();
    LONG c1 = s_count;
    settle();
    LONG c2 = s_count;
    ResumeThread(t);
    settle();
    LONG c3 = s_count;
    s_stop = 1;
    join(t);
    report_line("suspend.running_lower", "exact",
                "ran_before=%s stopped=%s ran_after=%s",
                c0 ? "yes" : "no", c1 == c2 ? "yes" : "no",
                c3 != c2 ? "yes" : "no");
}

/* A ready thread suspended before it ran. */
static void ready(void)
{
    trace_reset();
    HANDLE t = spawn(step_t, NULL, 0, 0);
    SuspendThread(t);
    settle();
    trace('a');
    ResumeThread(t);
    join(t);
    report_line("suspend.ready", "exact", "trace=%s", trace_str());
}

/* A waiting thread suspended, its wait satisfied while it is suspended. */
static void waiting(void)
{
    trace_reset();
    s_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = spawn(wait_then_t, NULL, 0, 0);
    settle();
    SuspendThread(t);
    SetEvent(s_ev);
    settle();
    trace('a');
    ResumeThread(t);
    join(t);
    CloseHandle(s_ev);
    report_line("suspend.waiting", "exact", "trace=%s", trace_str());
}

/* A thread (+3) that suspends itself: 's' before, 'r' after. */
static DWORD __stdcall self_suspender(void *arg)
{
    (void)arg;
    trace('s');
    SuspendThread(s_self);
    trace('r');
    return 0;
}

static void self(void)
{
    trace_reset();
    s_self = spawn(self_suspender, NULL, 3, 1);
    ResumeThread(s_self);
    settle();
    trace('a');
    DWORD r = ResumeThread(s_self);
    join(s_self);
    report_line("suspend.self", "exact", "resume_ret=%lu trace=%s",
                (unsigned long)r, trace_str());
}

/* --- a worker that suspends itself when its queue is empty, fed by a
 * thread that resumes it after every item --- */

#define FEED_ITEMS 20000u
#define RING 1024u

static volatile uint32_t s_head, s_tail, s_handled;
static uint8_t s_seen[FEED_ITEMS];
static uint32_t s_ring[RING];

static DWORD __stdcall fed_worker(void *arg)
{
    (void)arg;
    for (;;) {
        while (s_tail != s_head) {
            uint32_t item = s_ring[s_tail % RING];
            if (item < FEED_ITEMS)
                s_seen[item]++;
            s_tail++;
            s_handled++;
            g_progress[0] = s_handled;
        }
        if (s_handled >= FEED_ITEMS)
            return 0;
        SuspendThread(s_self);
    }
}

static void feeder(void)
{
    const char *name = "suspend.feeder";
    s_head = s_tail = s_handled = 0;
    for (uint32_t i = 0; i < FEED_ITEMS; i++)
        s_seen[i] = 0;
    case_begin(name, 1);
    set_self(0);
    s_self = spawn(fed_worker, NULL, 1, 1);    /* s_self set before it runs */
    ResumeThread(s_self);
    uint32_t found_suspended = 0, full_waits = 0;
    for (uint32_t i = 0; i < FEED_ITEMS; i++) {
        while (s_head - s_tail >= RING) {
            ResumeThread(s_self);
            Sleep(1);
            full_waits++;
        }
        s_ring[s_head % RING] = i;
        s_head++;
        if (ResumeThread(s_self))
            found_suspended++;
    }
    /* Drain: the last resume may land between the worker's empty check and
     * its suspend, as it can on the console; resume until it is done. */
    uint32_t drains = 0;
    while (s_handled < FEED_ITEMS && drains < 5000) {
        ResumeThread(s_self);
        Sleep(1);
        drains++;
    }
    int ended = join_for(s_self, 5000);
    set_self(2);
    case_end();
    uint32_t missing = 0, twice = 0;
    for (uint32_t i = 0; i < FEED_ITEMS; i++) {
        missing += s_seen[i] == 0;
        twice += s_seen[i] > 1;
    }
    int ok = ended && missing == 0 && twice == 0;
    report_line(name, "invariant",
                "%s handled=%lu missing=%lu twice=%lu ended=%d "
                "found_suspended=%lu full_waits=%lu drains=%lu",
                ok ? "ok" : "FAIL", (unsigned long)s_handled,
                (unsigned long)missing, (unsigned long)twice, ended,
                (unsigned long)found_suspended, (unsigned long)full_waits,
                (unsigned long)drains);
}

/* --- a thread suspended while it owns a critical section or a mutant ---
 * The owner 'h' takes it and waits for go; the other thread waits for it
 * and writes 'g' once in. The caller suspends the owner, sets go, sleeps
 * ('a'), resumes it; the owner writes 'l' before it lets go. */

static CRITICAL_SECTION s_cs;
static HANDLE s_mutant, s_go;
static int s_use_mutant;

static void take(void)
{
    if (s_use_mutant)
        WaitForSingleObject(s_mutant, INFINITE);
    else
        EnterCriticalSection(&s_cs);
}

static void give(void)
{
    if (s_use_mutant)
        ReleaseMutex(s_mutant);
    else
        LeaveCriticalSection(&s_cs);
}

static DWORD __stdcall owner(void *arg)
{
    (void)arg;
    take();
    trace('h');
    WaitForSingleObject(s_go, INFINITE);
    trace('l');
    give();
    return 0;
}

static DWORD __stdcall other(void *arg)
{
    (void)arg;
    take();
    trace('g');
    give();
    return 0;
}

static void owns(int use_mutant)
{
    trace_reset();
    s_use_mutant = use_mutant;
    InitializeCriticalSection(&s_cs);
    s_mutant = CreateMutexA(NULL, FALSE, NULL);
    s_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE o = spawn(owner, NULL, 0, 0);
    settle();
    HANDLE w = spawn(other, NULL, 0, 0);
    settle();
    SuspendThread(o);
    SetEvent(s_go);
    settle();
    trace('a');
    ResumeThread(o);
    int done = join_for(o, 5000) & join_for(w, 5000);
    CloseHandle(s_go);
    CloseHandle(s_mutant);
    report_line(use_mutant ? "suspend.owns_mutant" : "suspend.owns_critical_section",
                "exact", "trace=%s%s", trace_str(), done ? "" : " stalled");
}

void cases_suspend(void)
{
    LONG old = set_self(2);
    counts();
    resume_first();
    created_suspended();
    running_lower();
    ready();
    waiting();
    self();
    owns(0);
    owns(1);
    feeder();
    set_self(old);
}

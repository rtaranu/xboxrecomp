/*
 * cases_wake.c - wakes (guarantee 5)
 *
 * For each way of making a thread ready, a waiter above (+1), level with (0)
 * and below (-1) the caller, which runs at the base. The trace: 'a' before
 * the wake, 'b' after it (from DISPATCH_LEVEL: 'b' still raised, 'c' after
 * the lower), 't' when the woken thread runs, 'e' a thread that ends.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdio.h>

static const LONG PRIO[3] = {1, 0, -1};
static const char *const WHERE[3] = {"above", "level", "below"};

/* --- the objects the waiter waits on, one set per case --- */

static HANDLE s_h, s_h2;
static CRITICAL_SECTION s_cs;
static KEVENT s_kev;
static KSEMAPHORE s_ksem;

typedef struct {
    const char *name;
    void (*setup)(void);
    void (*wait)(void);         /* NULL: the waiter is created suspended */
    void (*wake)(void);
    void (*teardown)(void);
    int dispatch;               /* the wake is made at DISPATCH_LEVEL */
} way_t;

static const way_t *s_way;
static HANDLE s_waiter;

static DWORD __stdcall waiter(void *arg)
{
    (void)arg;
    if (s_way->wait)
        s_way->wait();
    trace('t');
    return 0;
}

/* Win32 objects, woken from PASSIVE_LEVEL. */
static void ev_auto_setup(void) { s_h = CreateEventA(NULL, FALSE, FALSE, NULL); }
static void ev_manual_setup(void) { s_h = CreateEventA(NULL, TRUE, FALSE, NULL); }
static void sem_setup(void) { s_h = CreateSemaphore(NULL, 0, 1, NULL); }
static void mutex_setup(void) { s_h = CreateMutexA(NULL, TRUE, NULL); }
static void close_h(void) { CloseHandle(s_h); }
static void wait_h(void) { WaitForSingleObject(s_h, INFINITE); }
static void wait_mutex(void) { WaitForSingleObject(s_h, INFINITE); ReleaseMutex(s_h); }
static void set_h(void) { SetEvent(s_h); }
static void pulse_h(void) { PulseEvent(s_h); }
static void release_sem(void) { ReleaseSemaphore(s_h, 1, NULL); }
static void release_mutex(void) { ReleaseMutex(s_h); }

static void cs_setup(void) { InitializeCriticalSection(&s_cs); EnterCriticalSection(&s_cs); }
static void cs_wait(void) { EnterCriticalSection(&s_cs); LeaveCriticalSection(&s_cs); }
static void cs_wake(void) { LeaveCriticalSection(&s_cs); }
static void cs_teardown(void) { DeleteCriticalSection(&s_cs); }

static void none(void) { }
static void resume_waiter(void) { ResumeThread(s_waiter); }

/* A thread that ends: the waiter waits on its handle; the wake resumes it
 * at +2, so it runs and ends inside the call. */
static DWORD __stdcall ender(void *arg) { (void)arg; trace('e'); return 0; }
static void end_setup(void) { s_h = spawn(ender, NULL, 2, 1); }
static void end_wake(void) { ResumeThread(s_h); }

/* Kernel objects, woken at DISPATCH_LEVEL. */
static void kev_sync_setup(void) { KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE); }
static void kev_notif_setup(void) { KeInitializeEvent(&s_kev, NotificationEvent, FALSE); }
static void ksem_setup(void) { KeInitializeSemaphore(&s_ksem, 0, 1); }
static void kev_wait(void) { KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL); }
static void ksem_wait(void) { KeWaitForSingleObject(&s_ksem, Executive, KernelMode, FALSE, NULL); }
static void kev_set(void) { KeSetEvent(&s_kev, 1, FALSE); }
static void kev_pulse(void) { KePulseEvent(&s_kev, 1, FALSE); }
static void ksem_release(void) { KeReleaseSemaphore(&s_ksem, 1, 1, FALSE); }

static const way_t WAYS[] = {
    {"set_auto",       ev_auto_setup,   wait_h,     set_h,         close_h,     0},
    {"set_manual",     ev_manual_setup, wait_h,     set_h,         close_h,     0},
    {"pulse",          ev_manual_setup, wait_h,     pulse_h,       close_h,     0},
    {"semaphore",      sem_setup,       wait_h,     release_sem,   close_h,     0},
    {"mutant",         mutex_setup,     wait_mutex, release_mutex, close_h,     0},
    {"critical_section", cs_setup,      cs_wait,    cs_wake,       cs_teardown, 0},
    {"resume",         none,            NULL,       resume_waiter, none,        0},
    {"thread_end",     end_setup,       wait_h,     end_wake,      close_h,     0},
    {"dpc_set_auto",   kev_sync_setup,  kev_wait,   kev_set,       none,        1},
    {"dpc_set_manual", kev_notif_setup, kev_wait,   kev_set,       none,        1},
    {"dpc_pulse",      kev_notif_setup, kev_wait,   kev_pulse,     none,        1},
    {"dpc_semaphore",  ksem_setup,      ksem_wait,  ksem_release,  none,        1},
};

static void one_way(const way_t *w, int where)
{
    char name[64];
    snprintf(name, sizeof name, "wake.%s.%s", w->name, WHERE[where]);
    trace_reset();
    s_way = w;
    w->setup();
    s_waiter = spawn(waiter, NULL, PRIO[where], w->wait == NULL);
    if (w->wait)
        settle();
    if (w->dispatch) {
        KIRQL old = KeRaiseIrqlToDpcLevel();
        trace('a');
        w->wake();
        trace('b');
        KfLowerIrql(old);
        trace('c');
    } else {
        trace('a');
        w->wake();
        trace('b');
    }
    join(s_waiter);
    w->teardown();
    report_line(name, "exact", "trace=%s", trace_str());
}

/* Creation: the caller moves itself so the new thread (at the base) is
 * above, level with or below it. */
static DWORD __stdcall step_t(void *arg) { (void)arg; trace('t'); return 0; }

static void create_case(int where)
{
    char name[64];
    snprintf(name, sizeof name, "wake.create.%s", WHERE[where]);
    trace_reset();
    set_self(-PRIO[where]);
    trace('a');
    HANDLE h = CreateThread(NULL, 0, step_t, NULL, 0, NULL);
    trace('b');
    join(h);
    set_self(0);
    report_line(name, "exact", "trace=%s", trace_str());
}

/* A timer that expires while the caller spins with no kernel call: does the
 * waiter run before the spin ends. */
static volatile int s_timer_ran;
static DWORD __stdcall timer_waiter(void *arg)
{
    (void)arg;
    WaitForSingleObject(s_h, INFINITE);
    s_timer_ran = 1;
    return 0;
}

static void timer_case(int where)
{
    char name[64];
    snprintf(name, sizeof name, "wake.timer.%s", WHERE[where]);
    NtCreateTimer(&s_h, NULL, NotificationTimer);
    s_timer_ran = 0;
    HANDLE h = spawn(timer_waiter, NULL, PRIO[where], 0);
    settle();
    LARGE_INTEGER due = {.QuadPart = -10 * 10000};      /* 10 ms */
    NtSetTimerEx(s_h, &due, NULL, KernelMode, NULL, FALSE, 0, NULL);
    DWORD t0 = KeTickCount;
    int seen = 0;
    while (KeTickCount - t0 < 60 && !seen)               /* past the due time */
        seen = s_timer_ran;
    join(h);
    CloseHandle(s_h);
    report_line(name, "exact", "ran_during_spin=%s", seen ? "yes" : "no");
}

/* --- several waiters on one object: who gets it first --- */

static DWORD __stdcall sem_taker(void *arg)
{
    WaitForSingleObject(s_h, INFINITE);
    trace((char)(intptr_t)arg);
    return 0;
}

/* x, y, z arrive in that order at the given priorities; the caller (+2)
 * releases one unit at a time and blocks after each. */
static void order_case(const char *name, LONG px, LONG py, LONG pz)
{
    trace_reset();
    set_self(2);
    s_h = CreateSemaphore(NULL, 0, 3, NULL);
    HANDLE x = spawn(sem_taker, (void *)'x', px, 0);
    settle();
    HANDLE y = spawn(sem_taker, (void *)'y', py, 0);
    settle();
    HANDLE z = spawn(sem_taker, (void *)'z', pz, 0);
    settle();
    for (int i = 0; i < 3; i++) {
        ReleaseSemaphore(s_h, 1, NULL);
        settle();
    }
    join(x);
    join(y);
    join(z);
    CloseHandle(s_h);
    set_self(0);
    report_line(name, "exact", "order=%s", trace_str());
}

/* --- wait for any and for all --- */

static const char *state(HANDLE h)
{
    return WaitForSingleObject(h, 0) == WAIT_OBJECT_0 ? "signaled" : "consumed";
}

static void wait_multiple(void)
{
    HANDLE e[2];
    e[0] = CreateEventA(NULL, FALSE, TRUE, NULL);
    e[1] = CreateEventA(NULL, FALSE, TRUE, NULL);
    DWORD r = WaitForMultipleObjects(2, e, FALSE, 0);
    const char *s0 = state(e[0]), *s1 = state(e[1]);
    report_line("wake.wait_any", "exact", "ret=%lu e0=%s e1=%s",
                (unsigned long)r, s0, s1);

    SetEvent(e[0]);
    SetEvent(e[1]);
    r = WaitForMultipleObjects(2, e, TRUE, 0);
    s0 = state(e[0]);
    s1 = state(e[1]);
    report_line("wake.wait_all", "exact", "ret=%lu e0=%s e1=%s",
                (unsigned long)r, s0, s1);

    ResetEvent(e[1]);
    SetEvent(e[0]);
    r = WaitForMultipleObjects(2, e, TRUE, 0);
    s0 = state(e[0]);
    report_line("wake.wait_all_one_missing", "exact", "ret=0x%lx e0=%s",
                (unsigned long)r, s0);
    CloseHandle(e[0]);
    CloseHandle(e[1]);
}

/* --- signal one object and wait on another in one call ---
 * The waiter (+1) wakes on the first and pulses the second, which reaches
 * only a thread already waiting: the caller gets it only if no step of the
 * waiter ran between its signal and its wait. */

static DWORD __stdcall pulser(void *arg)
{
    (void)arg;
    WaitForSingleObject(s_h, INFINITE);
    PulseEvent(s_h2);
    return 0;
}

static void signal_and_wait(int atomic)
{
    s_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_h2 = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE p = spawn(pulser, NULL, 1, 0);
    settle();
    LARGE_INTEGER to = {.QuadPart = -200 * 10000};
    NTSTATUS st;
    if (atomic) {
        st = NtSignalAndWaitForSingleObjectEx(s_h, s_h2, KernelMode, FALSE, &to);
    } else {
        SetEvent(s_h);
        st = NtWaitForSingleObjectEx(s_h2, KernelMode, FALSE, &to);
    }
    join(p);
    CloseHandle(s_h);
    CloseHandle(s_h2);
    report_line(atomic ? "wake.signal_and_wait" : "wake.signal_then_wait",
                "exact", "status=0x%08lx", (unsigned long)st);
}

/* --- zero and expiring timeouts; an event set before the wait --- */

static void zero_timeout(void)
{
    trace_reset();
    s_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    HANDLE t = spawn(step_t, NULL, 0, 0);
    trace('a');
    DWORD r = WaitForSingleObject(s_h, 0);
    trace('b');
    join(t);
    CloseHandle(s_h);
    report_line("wake.zero_timeout", "exact", "ret=0x%lx trace=%s",
                (unsigned long)r, trace_str());
}

static void timeout_expires(void)
{
    s_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    DWORD t0 = KeTickCount;
    DWORD r = WaitForSingleObject(s_h, 50);
    DWORD ticks = KeTickCount - t0;
    CloseHandle(s_h);
    report_line("wake.timeout_50ms", "measured", "ticks=%lu ret=0x%lx",
                (unsigned long)ticks, (unsigned long)r);
}

static void set_before_wait(void)
{
    s_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    SetEvent(s_h);
    DWORD r = WaitForSingleObject(s_h, 200);
    CloseHandle(s_h);
    report_line("wake.set_before_wait", "exact", "ret=0x%lx", (unsigned long)r);
}

void cases_wake(void)
{
    for (size_t i = 0; i < sizeof WAYS / sizeof WAYS[0]; i++)
        for (int where = 0; where < 3; where++)
            one_way(&WAYS[i], where);
    for (int where = 0; where < 3; where++)
        create_case(where);
    for (int where = 0; where < 3; where++)
        timer_case(where);
    order_case("wake.order_same_priority", 0, 0, 0);
    order_case("wake.order_rising_priority", -1, 0, 1);
    wait_multiple();
    signal_and_wait(1);
    signal_and_wait(0);
    zero_timeout();
    timeout_expires();
    set_before_wait();
}

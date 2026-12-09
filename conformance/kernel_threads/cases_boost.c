/*
 * cases_boost.c - does a priority boost order the wakes?
 *
 * Seven wake cases differ from the console run, and a boost is my guess at
 * why: a woken thread runs at its base plus the wake's increment for a
 * while, and a caller may still carry one from its own last wait. These
 * cases read the KTHREAD's Priority and BasePriority around each wait and
 * wake, and repeat the wakes with boosts disabled or a zero increment, so
 * the console's lines say whether a boost is what orders them.
 * Trace letters as in cases_wake.c: 'a' before the wake, 'b' after it,
 * 'c' after lowering from DISPATCH_LEVEL, 't' when the woken thread runs.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <hal/debug.h>
#include <stdio.h>

static DWORD __stdcall nothing(void *arg) { (void)arg; return 0; }
static DWORD __stdcall step_t(void *arg) { (void)arg; trace('t'); return 0; }

/* --- the caller's Priority right after each kind of wait --- */

enum { W_SLEEP, W_JOIN, W_EVENT, W_KEVENT0, W_KEVENT2, W_RESUME, W_COUNT };
static const char *const WAIT_NAME[W_COUNT] = {
    "sleep", "join", "event", "kevent0", "kevent2", "resume"};

static HANDLE s_meas, s_ev;
static KEVENT s_kev;
static volatile int s_pri;

/* A fresh thread at the base, boosts allowed: one wait, then its own
 * Priority before any other kernel call. */
static DWORD __stdcall measurer(void *arg)
{
    switch ((int)(intptr_t)arg) {
    case W_SLEEP:   Sleep(30); break;
    case W_JOIN:    join(spawn(nothing, NULL, -1, 0)); break;
    case W_EVENT:   WaitForSingleObject(s_ev, INFINITE); break;
    case W_KEVENT0:
    case W_KEVENT2: KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL); break;
    case W_RESUME:  SuspendThread(s_meas); break;
    }
    s_pri = KeGetCurrentThread()->Priority;
    return 0;
}

/* Below the measurer, so it runs once the measurer waits. */
static DWORD __stdcall waker(void *arg)
{
    switch ((int)(intptr_t)arg) {
    case W_EVENT:   SetEvent(s_ev); break;
    case W_KEVENT0: KeSetEvent(&s_kev, 0, FALSE); break;
    case W_KEVENT2: KeSetEvent(&s_kev, 2, FALSE); break;
    case W_RESUME:  ResumeThread(s_meas); break;
    }
    return 0;
}

static void after_wait(void)
{
    int pri[W_COUNT], base = -1;
    s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    for (int w = 0; w < W_COUNT; w++) {
        KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE);
        s_pri = -1;
        s_meas = spawn(measurer, (void *)(intptr_t)w, 0, 1);
        PKTHREAD k = kthread_of(s_meas);
        if (k) {
            KeSetDisableBoostThread(k, FALSE);
            base = k->BasePriority;
        }
        ResumeThread(s_meas);
        HANDLE h = spawn(waker, (void *)(intptr_t)w, -1, 0);
        join(s_meas);
        join(h);
        pri[w] = s_pri;
    }
    CloseHandle(s_ev);
    report_line("boost.after_wait", "exact",
                "base=%d %s=%d %s=%d %s=%d %s=%d %s=%d %s=%d", base,
                WAIT_NAME[0], pri[0], WAIT_NAME[1], pri[1], WAIT_NAME[2], pri[2],
                WAIT_NAME[3], pri[3], WAIT_NAME[4], pri[4], WAIT_NAME[5], pri[5]);
}

/* --- how a boost wears off: a thread woken with an increment of 4 spins
 * and notes each change of its Priority (alone, or with a thread at its
 * base ready) --- */

#define DECAY_TICKS 150
#define DECAY_MAX 8

static volatile int s_decay_stop;
static int s_decay_pri[DECAY_MAX];
static DWORD s_decay_at[DECAY_MAX];
static int s_decay_n;

static DWORD __stdcall decayer(void *arg)
{
    (void)arg;
    KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL);
    PKTHREAD me = KeGetCurrentThread();
    DWORD t0 = KeTickCount;
    int last = -1;
    s_decay_n = 0;
    while (KeTickCount - t0 < DECAY_TICKS) {
        int p = me->Priority;
        if (p != last && s_decay_n < DECAY_MAX) {
            s_decay_pri[s_decay_n] = p;
            s_decay_at[s_decay_n++] = KeTickCount - t0;
            last = p;
        }
        g_progress[0]++;
    }
    s_decay_stop = 1;
    return 0;
}

static DWORD __stdcall level_spinner(void *arg)
{
    (void)arg;
    while (!s_decay_stop)
        g_progress[1]++;
    return 0;
}

static void decay(const char *name, int with_spinner)
{
    char seq[8 * DECAY_MAX] = "", at[16 * DECAY_MAX] = "", *q;
    case_begin(name, 2);
    KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE);
    s_decay_stop = 0;
    HANDLE h = spawn(decayer, NULL, 0, 1);
    PKTHREAD k = kthread_of(h);
    if (k)
        KeSetDisableBoostThread(k, FALSE);
    ResumeThread(h);
    settle();
    HANDLE s = with_spinner ? spawn(level_spinner, NULL, 0, 0) : NULL;
    KeSetEvent(&s_kev, 4, FALSE);
    join(h);
    if (s)
        join(s);
    case_end();
    q = seq;
    for (int i = 0; i < s_decay_n; i++)
        q += sprintf(q, i ? ",%d" : "%d", s_decay_pri[i]);
    q = at;
    for (int i = 1; i < s_decay_n; i++)
        q += sprintf(q, "%sat%d=%lu", i > 1 ? " " : "", i, (unsigned long)s_decay_at[i]);
    report_line(name, "exact", "seq=%s", s_decay_n ? seq : "-");
    char mname[64];
    snprintf(mname, sizeof mname, "%s.ticks", name);
    report_line(mname, "measured", "%s", s_decay_n > 1 ? at : "none=0");
}

/* --- the caller's own boost: resume and create one above it --- */

/* Disables the caller's boosts and spins until a boost it carries has worn
 * off (my limit: 300 ticks). Returns whether Priority reached the base. */
static int drop_boost(PKTHREAD me)
{
    DWORD t0 = KeTickCount;
    while (me->Priority != me->BasePriority && KeTickCount - t0 < 300)
        ;
    return me->Priority == me->BasePriority;
}

/* As wake.resume.above / wake.create.above, the caller's last wait before
 * the wake a join on a thread that ends; with `noboost` the caller's boosts
 * are disabled first and any it carries has worn off. */
static void caller_case(const char *name, int create, int noboost)
{
    PKTHREAD me = KeGetCurrentThread();
    LONG old_disable = 0;
    const char *cleared = "-";
    if (noboost) {
        old_disable = KeSetDisableBoostThread(me, TRUE);
        cleared = drop_boost(me) ? "yes" : "no";
    }
    join(spawn(nothing, NULL, -1, 0));
    trace_reset();
    HANDLE h = NULL;
    if (create)
        set_self(-1);
    else
        h = spawn(step_t, NULL, 1, 1);
    int pri = me->Priority, base = me->BasePriority;
    trace('a');
    if (create)
        h = CreateThread(NULL, 0, step_t, NULL, 0, NULL);
    else
        ResumeThread(h);
    trace('b');
    join(h);
    if (create)
        set_self(0);
    if (noboost)
        KeSetDisableBoostThread(me, old_disable);
    report_line(name, "exact", "trace=%s caller_pri=%d caller_base=%d cleared=%s",
                trace_str(), pri, base, cleared);
}

/* --- the woken thread's boost: an event set for a waiter level with the
 * caller, at DISPATCH_LEVEL (as wake.dpc_set_auto.level) and at
 * PASSIVE_LEVEL, with boosts allowed or not and increments 0, 1, 2 --- */

static volatile int s_wpri;

static DWORD __stdcall kwaiter(void *arg)
{
    (void)arg;
    KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL);
    s_wpri = KeGetCurrentThread()->Priority;
    trace('t');
    return 0;
}

static void event_case(const char *name, int dispatch, int noboost, KPRIORITY inc)
{
    PKTHREAD me = KeGetCurrentThread();
    trace_reset();
    s_wpri = -1;
    KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE);
    HANDLE h = spawn(kwaiter, NULL, 0, 1);
    PKTHREAD k = kthread_of(h);
    if (k)
        KeSetDisableBoostThread(k, noboost ? TRUE : FALSE);
    ResumeThread(h);
    settle();
    int pri = me->Priority;
    if (dispatch) {
        KIRQL old = KeRaiseIrqlToDpcLevel();
        trace('a');
        KeSetEvent(&s_kev, inc, FALSE);
        trace('b');
        KfLowerIrql(old);
        trace('c');
    } else {
        trace('a');
        KeSetEvent(&s_kev, inc, FALSE);
        trace('b');
    }
    join(h);
    report_line(name, "exact", "trace=%s waiter_pri=%d caller_pri=%d",
                trace_str(), s_wpri, pri);
}

/* --- the Priority after blocking I/O and the output calls (v7) ---
 * The main thread carried a boost of 1 the waits of after_wait do not give
 * (boost.resume.above: caller_pri=9); its own result lines (a WriteFile, a
 * flush, DbgPrint, the screen) are what it does that a fresh thread does
 * not. My guess, which these read: an I/O completion boost. */

enum { IO_WRITE, IO_FLUSH, IO_READ, IO_DBGPRINT, IO_SCREEN, IO_COUNT };
static const char *const IO_NAME[IO_COUNT] = {
    "write", "flush", "read", "dbgprint", "screen"};
static HANDLE s_io;
static char s_io_buf[4096];

static DWORD __stdcall io_measurer(void *arg)
{
    DWORD n;
    IO_STATUS_BLOCK iosb;

    switch ((int)(intptr_t)arg) {
    case IO_WRITE:    WriteFile(s_io, s_io_buf, 64, &n, NULL); break;
    case IO_FLUSH:    NtFlushBuffersFile(s_io, &iosb); break;
    case IO_READ:     SetFilePointer(s_io, 0, NULL, FILE_BEGIN);
                      ReadFile(s_io, s_io_buf, 64, &n, NULL); break;
    case IO_DBGPRINT: DbgPrint("boost.after_io dbgprint"); break;
    case IO_SCREEN:   debugPrint("boost.after_io screen\n"); break;
    }
    s_pri = KeGetCurrentThread()->Priority;
    return 0;
}

static void after_io(void)
{
    int pri[IO_COUNT], main_pri = KeGetCurrentThread()->Priority;
    DWORD n;

    s_io = CreateFileA("E:\\TDATA\\kernel-threads\\io.bin", GENERIC_READ | GENERIC_WRITE,
                       0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s_io == INVALID_HANDLE_VALUE) {
        report_line("boost.after_io", "exact", "no file main=%d", main_pri);
        return;
    }
    WriteFile(s_io, s_io_buf, sizeof s_io_buf, &n, NULL);
    for (int w = 0; w < IO_COUNT; w++) {
        s_pri = -1;
        HANDLE h = spawn(io_measurer, (void *)(intptr_t)w, 0, 1);
        PKTHREAD k = kthread_of(h);
        if (k)
            KeSetDisableBoostThread(k, FALSE);
        ResumeThread(h);
        join(h);
        pri[w] = s_pri;
    }
    CloseHandle(s_io);
    report_line("boost.after_io", "exact", "main=%d %s=%d %s=%d %s=%d %s=%d %s=%d",
                main_pri, IO_NAME[0], pri[0], IO_NAME[1], pri[1], IO_NAME[2],
                pri[2], IO_NAME[3], pri[3], IO_NAME[4], pri[4]);
}

void cases_boost(void)
{
    after_wait();
    decay("boost.decay", 0);
    decay("boost.decay_shared", 1);
    caller_case("boost.resume.above", 0, 0);
    caller_case("boost.resume.above.caller_noboost", 0, 1);
    caller_case("boost.create.above", 1, 0);
    caller_case("boost.create.above.caller_noboost", 1, 1);
    event_case("boost.dpc_set.level.inc1", 1, 0, 1);
    event_case("boost.dpc_set.level.inc1.waiter_noboost", 1, 1, 1);
    event_case("boost.dpc_set.level.inc0", 1, 0, 0);
    event_case("boost.set.level.inc0", 0, 0, 0);
    event_case("boost.set.level.inc2", 0, 0, 2);
    event_case("boost.set.level.inc2.waiter_noboost", 0, 1, 2);
    after_io();
}

/*
 * cases_who.c - who runs (guarantees 2 and 3)
 *
 * Priorities are increments on the process base (8), as titles set them.
 * The main thread runs at the base unless a case says otherwise and puts
 * it back after.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdlib.h>

#define SPIN_ROUNDS (64u << 20)

/* --- a low thread never runs while a higher one spins --- */

static volatile uint32_t s_low_count;
static volatile int s_low_stop;
static volatile uint32_t s_low_before, s_low_after;
static volatile uint32_t s_sink;

static DWORD __stdcall low_counter(void *arg)
{
    (void)arg;
    while (!s_low_stop) {
        s_low_count++;
        g_progress[1] = s_low_count;
    }
    return 0;
}

static DWORD __stdcall high_spinner(void *arg)
{
    (void)arg;
    s_low_before = s_low_count;
    for (uint32_t i = 0; i < SPIN_ROUNDS; i++) {
        s_sink++;
        if ((i & 0xfffff) == 0)
            g_progress[0] = i >> 20;
    }
    s_low_after = s_low_count;
    return 0;
}

static void low_never_runs(void)
{
    const char *name = "who.low_never_runs";
    case_begin(name, 2);
    s_low_count = 0;
    s_low_stop = 0;
    HANDLE low = spawn(low_counter, NULL, -2, 0);
    HANDLE high = spawn(high_spinner, NULL, 2, 0);
    join(high);
    uint32_t during = s_low_after - s_low_before;
    s_low_stop = 1;
    join(low);
    case_end();
    if (during == 0)
        report_line(name, "invariant", "ok low_during_spin=0");
    else
        report_line(name, "invariant", "FAIL low_during_spin=%lu",
                    (unsigned long)during);
}

/* --- a lock made of raising one's own priority (the CRI middleware's
 * kind): three contenders and a thread that only spins --- */

#define CRI_ROUNDS 20000

static volatile uint32_t s_cri_a, s_cri_b, s_cri_inside, s_cri_bad;
static volatile int s_cri_done;

static void busy(int n)
{
    for (volatile int i = 0; i < n; i++)
        ;
}

static DWORD __stdcall cri_contender(void *arg)
{
    int me = (int)(intptr_t)arg;
    for (uint32_t r = 0; r < CRI_ROUNDS; r++) {
        set_self(7);                    /* to 15, the top of the range */
        if (s_cri_inside++ != 0)
            s_cri_bad++;
        if (s_cri_a != s_cri_b)
            s_cri_bad++;
        s_cri_a++;
        busy(40);
        s_cri_b++;
        s_cri_inside--;
        set_self(0);
        busy(40);
        g_progress[me] = r;
    }
    return 0;
}

static DWORD __stdcall cri_spinner(void *arg)
{
    (void)arg;
    while (!s_cri_done)
        g_progress[3]++;
    return 0;
}

static void cri_lock(void)
{
    const char *name = "who.raise_priority_lock";
    case_begin(name, 4);
    s_cri_a = s_cri_b = s_cri_inside = s_cri_bad = 0;
    s_cri_done = 0;
    HANDLE spin = spawn(cri_spinner, NULL, 0, 0);
    HANDLE c[3];
    for (int i = 0; i < 3; i++)
        c[i] = spawn(cri_contender, (void *)(intptr_t)i, 0, 0);
    for (int i = 0; i < 3; i++)
        join(c[i]);
    s_cri_done = 1;
    join(spin);
    case_end();
    uint32_t want = 3 * CRI_ROUNDS;
    if (s_cri_bad == 0 && s_cri_a == want && s_cri_b == want)
        report_line(name, "invariant", "ok together=0 total=%lu",
                    (unsigned long)want);
    else
        report_line(name, "invariant", "FAIL together=%lu a=%lu b=%lu want=%lu",
                    (unsigned long)s_cri_bad, (unsigned long)s_cri_a,
                    (unsigned long)s_cri_b, (unsigned long)want);
}

/* --- exact orders around one priority call --- */

static DWORD __stdcall step_b(void *arg) { (void)arg; trace('b'); return 0; }
static DWORD __stdcall step_c(void *arg) { (void)arg; trace('c'); return 0; }

/* The caller (+2) lowers itself below a ready thread (0): the other runs
 * before the call returns. */
static void lower_self(void)
{
    trace_reset();
    set_self(2);
    HANDLE b = spawn(step_b, NULL, 0, 0);
    trace('m');
    set_self(-2);
    trace('n');
    join(b);
    set_self(0);
    report_line("who.lower_self", "exact", "trace=%s", trace_str());
}

/* The caller (0) raises a ready thread (-2) above itself. */
static void raise_other(void)
{
    trace_reset();
    HANDLE b = spawn(step_b, NULL, -2, 0);
    trace('m');
    KeSetBasePriorityThread(kthread_of(b), 2);
    trace('n');
    join(b);
    report_line("who.raise_other", "exact", "trace=%s", trace_str());
}

/* Two threads (-1) wait on one event, b first; the caller (+2) moves c to
 * +1 while it waits, then sets the event and blocks: the order they run. */
static HANDLE s_ev;
static DWORD __stdcall wait_b(void *arg) { (void)arg; WaitForSingleObject(s_ev, INFINITE); trace('b'); return 0; }
static DWORD __stdcall wait_c(void *arg) { (void)arg; WaitForSingleObject(s_ev, INFINITE); trace('c'); return 0; }

static void prio_on_waiting(void)
{
    trace_reset();
    set_self(2);
    s_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE b = spawn(wait_b, NULL, -1, 0);
    settle();
    HANDLE c = spawn(wait_c, NULL, -1, 0);
    settle();
    KeSetBasePriorityThread(kthread_of(c), 1);
    trace('m');
    SetEvent(s_ev);
    trace('n');
    join(b);
    join(c);
    CloseHandle(s_ev);
    set_self(0);
    report_line("who.prio_on_waiting", "exact", "trace=%s", trace_str());
}

/* The same with two suspended threads, resumed b first. */
static void prio_on_suspended(void)
{
    trace_reset();
    set_self(2);
    HANDLE b = spawn(step_b, NULL, -1, 1);
    HANDLE c = spawn(step_c, NULL, -1, 1);
    KeSetBasePriorityThread(kthread_of(c), 1);
    trace('m');
    ResumeThread(b);
    ResumeThread(c);
    trace('n');
    join(b);
    join(c);
    set_self(0);
    report_line("who.prio_on_suspended", "exact", "trace=%s", trace_str());
}

/* What each priority call returns and what the thread object shows after
 * it, on a suspended thread that never runs until the end. */
static DWORD __stdcall nothing(void *arg) { (void)arg; return 0; }

static void readback(void)
{
    HANDLE h = spawn(nothing, NULL, 0, 1);
    PKTHREAD k = kthread_of(h);
    if (!k) {
        report_line("who.priority_readback", "exact", "no thread object");
        ResumeThread(h);
        join(h);
        return;
    }
    LONG q0 = KeQueryBasePriorityThread(k);
    int p0 = k->Priority, b0 = k->BasePriority;
    LONG o1 = KeSetBasePriorityThread(k, 2);
    LONG q1 = KeQueryBasePriorityThread(k);
    int p1 = k->Priority, b1 = k->BasePriority;
    LONG o2 = KeSetPriorityThread(k, 12);
    int p2 = k->Priority, b2 = k->BasePriority;
    KeBoostPriorityThread(k, 2);
    int p3 = k->Priority;
    LONG d0 = KeSetDisableBoostThread(k, TRUE);
    int d1 = k->DisableBoost;
    SetThreadPriority(h, THREAD_PRIORITY_LOWEST);
    LONG q4 = KeQueryBasePriorityThread(k);
    int p4 = k->Priority, b4 = k->BasePriority;
    report_line("who.priority_readback", "exact",
                "q0=%ld pri0=%d base0=%d setbase_old=%ld q1=%ld pri1=%d base1=%d "
                "setpri_old=%ld pri2=%d base2=%d boost_pri=%d disable_old=%ld "
                "disable=%d lowest_q=%ld lowest_pri=%d lowest_base=%d",
                (long)q0, p0, b0, (long)o1, (long)q1, p1, b1, (long)o2, p2, b2,
                p3, (long)d0, d1, (long)q4, p4, b4);
    ResumeThread(h);
    join(h);
}

/* --- equal priorities take turns: each turn's length in ticks --- */

#define TURNS 24

static volatile int s_owner;
static volatile DWORD s_turn_start;
static volatile int s_turns;
static DWORD s_len[TURNS];
static char s_order[TURNS + 1];
static volatile DWORD s_spin_begin;

static DWORD __stdcall turn_spinner(void *arg)
{
    int me = (int)(intptr_t)arg;
    while (s_turns < TURNS && KeTickCount - s_spin_begin < 5000) {
        if (s_owner != me) {
            DWORD now = KeTickCount;
            int t = s_turns;
            if (t < TURNS) {
                if (s_owner)
                    s_len[t] = now - s_turn_start;
                s_order[t] = (char)('A' + me - 1);
                s_turn_start = now;
                s_owner = me;
                s_turns = t + 1;
            }
        }
        g_progress[me - 1]++;
    }
    return 0;
}

static int cmp_dword(const void *a, const void *b)
{
    DWORD x = *(const DWORD *)a, y = *(const DWORD *)b;
    return x < y ? -1 : x > y;
}

static void spin_turns(const char *name, int n)
{
    case_begin(name, n);
    s_owner = 0;
    s_turns = 0;
    for (int i = 0; i < TURNS; i++) {
        s_len[i] = 0;
        s_order[i] = 0;
    }
    s_order[TURNS] = 0;
    set_self(2);
    HANDLE h[3];
    for (int i = 0; i < n; i++)
        h[i] = spawn(turn_spinner, (void *)(intptr_t)(i + 1), 0, 1);
    s_spin_begin = KeTickCount;
    for (int i = 0; i < n; i++)
        ResumeThread(h[i]);
    for (int i = 0; i < n; i++)
        join(h[i]);
    set_self(0);
    case_end();
    int turns = s_turns;
    /* The first turns start at the resumes; take the lengths after them. */
    DWORD len[TURNS];
    int m = 0;
    for (int i = n + 1; i < turns && i < TURNS; i++)
        len[m++] = s_len[i];
    qsort(len, (size_t)m, sizeof len[0], cmp_dword);
    if (turns < TURNS)
        report_line(name, "measured", "turns=%d starved order=%s", turns, s_order);
    else
        report_line(name, "measured", "turn_ticks=%lu order=%.12s",
                    m ? (unsigned long)len[m / 2] : 0ul, s_order);
}

/* --- a yield and a sleep of zero with a thread ready level and below --- */

static void yield_case(const char *name, LONG other, int sleep0)
{
    trace_reset();
    HANDLE b = spawn(step_b, NULL, other, 0);
    trace('m');
    if (sleep0)
        Sleep(0);
    else
        NtYieldExecution();
    trace('n');
    join(b);
    report_line(name, "exact", "trace=%s", trace_str());
}

/* --- a thread with boosts allowed, woken from a wait --- */

static KEVENT s_kev;
static volatile int s_boost_pri, s_boost_base;

static DWORD __stdcall boost_waiter(void *arg)
{
    (void)arg;
    KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL);
    PKTHREAD me = KeGetCurrentThread();
    s_boost_pri = me ? me->Priority : -1;
    s_boost_base = me ? me->BasePriority : -1;
    return 0;
}

static void boost(void)
{
    KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE);
    set_self(2);
    HANDLE h = spawn(boost_waiter, NULL, 0, 1);
    KeSetDisableBoostThread(kthread_of(h), FALSE);
    ResumeThread(h);
    settle();
    KeSetEvent(&s_kev, 2, FALSE);
    join(h);
    set_self(0);
    report_line("who.boost_on_wake", "exact", "pri=%d base=%d",
                s_boost_pri, s_boost_base);
}

void cases_who(void)
{
    low_never_runs();
    cri_lock();
    lower_self();
    raise_other();
    prio_on_waiting();
    prio_on_suspended();
    readback();
    spin_turns("who.turns_two", 2);
    spin_turns("who.turns_three", 3);
    yield_case("who.yield_level", 0, 0);
    yield_case("who.yield_below", -1, 0);
    yield_case("who.sleep0_level", 0, 1);
    yield_case("who.sleep0_below", -1, 1);
    boost();
}

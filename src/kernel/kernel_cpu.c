/*
 * kernel_cpu.c - guest threads on the one guest CPU.
 *
 * The console has one processor, and kernel_sched.c is its scheduler as
 * plain logic. This file puts host threads behind it: every guest thread
 * has a slot, and runs guest code only while the scheduler names it the
 * owner. docs/technical/one-guest-cpu.md has the design.
 *
 *  - A kernel call that cannot block keeps the CPU. One that can (the waits,
 *    sleeps, file I/O) gives it up for its length, and the caller is ready
 *    again when the call returns.
 *  - The owner hands over at a safe point: a loop back edge (the word
 *    RECOMP_BACK_EDGE reads), a kernel call's entry and return, an sti.
 *    Never while it holds the DISPATCH gate.
 *  - Suspend and resume are counts in the scheduler; no host thread is
 *    stopped.
 *  - A clock thread charges the owner's quantum while another thread is
 *    ready, and takes the CPU from an owner that has sat in one kernel call
 *    for CPU_TAKE_MS: a blocking call missing from the list costs latency
 *    and a log line, not a hang.
 *
 * Interrupt routines and DPCs run on the CPU too, with the DISPATCH gate off.
 * The IRQL and the interrupt flag are the CPU's (the owner's). A device
 * model posts its line: on an idle CPU its own thread holds the CPU and runs
 * the routine, and the DPCs it queued; otherwise the owner runs it at its
 * next safe point where the line's level is above the CPU's and interrupts
 * are on. A DPC runs where the IRQL drops below DISPATCH_LEVEL, before any
 * switch: at once when queued at PASSIVE_LEVEL. A device model's thread runs
 * no DPC (one may wait on that very thread): the timer thread takes the held
 * CPU over for them.
 *
 *  - A wait that is satisfied at once, or has a timeout of zero, keeps the
 *    CPU. A guest thread that signals an object waits for the threads it
 *    wakes to come back from their host waits, so a higher one runs before
 *    the signaller's next instruction, as on the console.
 *
 * This file's own limits: the quantum drains only while another thread is
 * ready; a thread woken by a device thread, by a thread's end or out of a
 * wait for all of several objects is ready when its host wait returns, not
 * at the instruction that woke it; a signal whose waiter does not wake (a
 * lost pulse, a wait that timed out at that moment) costs the signaller
 * CPU_SETTLE_MS milliseconds; a routine a guest thread runs inside a kernel call for
 * longer than CPU_TAKE_MS can lose the CPU under it.
 */
#include "kernel.h"
#include "kernel_sched.h"
#include "platform/host_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPU_TAKE_MS     3       /* in one kernel call this long: taken */
#define CPU_SITES       32      /* back-edge sites sampled in a window */
#define CPU_WAIT_MAX    8       /* objects of one wait a signal looks through */
#define CPU_SETTLE_MS   2       /* a signaller waits this long for its waiters
                                 * (RECOMP_CPU_SETTLE_MS) */

/* Where a member thread stands (t_st). */
enum { ST_NONE = 0, ST_RUN, ST_CALL, ST_OUT };

typedef struct {
    CONDITION_VARIABLE cv;      /* signalled when the slot becomes the owner */
    HANDLE h[2];                /* host handles the title may name it by */
    unsigned long tid;
    volatile LONG in_call;      /* 0, 1 in a kernel call with the CPU, 2 taken */
    volatile LONG calls;        /* kernel calls made: the clock's progress mark */
    uint32_t ordinal;           /* the call it is in */
    HANDLE wait[CPU_WAIT_MAX];  /* what its blocking wait is on */
    int wait_n;
    long wakes;                 /* times it came back from a blocking call */
    HANDLE woke_by;             /* what ended that wait, NULL: anything else */
    uint32_t obj;               /* its guest KTHREAD, 0: not known */
    int shown[3];               /* Priority, BasePriority, DisableBoost as
                                 * last written there (-1: not yet) */
} CpuThread;

/* KTHREAD offsets of what the scheduler mirrors (the Xbox kernel's layout). */
#define KTHREAD_PRIORITY        0x32
#define KTHREAD_BASE_PRIORITY   0x70
#define KTHREAD_DISABLE_BOOST   0x73

extern ptrdiff_t g_xbox_mem_offset;

static CRITICAL_SECTION s_lock;
static CONDITION_VARIABLE s_clock_cv;
static CONDITION_VARIABLE s_settle_cv;  /* a thread came back from a wait */
static CONDITION_VARIABLE s_dev_cv;     /* a device changed (device waits) */
static volatile LONG s_dev_waiters;
static long s_dev_gen;                  /* under s_lock */
static volatile LONG64 s_wait_mask;     /* a bit per object waited on */
static int s_settle_ms = CPU_SETTLE_MS;
static uint64_t s_hold_until;           /* a thread end's hold gives up */
static uint64_t s_hold_start;           /* and when it began */
static int s_dump;
static INIT_ONCE s_once = INIT_ONCE_STATIC_INIT;
static volatile LONG s_inited;          /* cpu_init has run */
static XSched s_s;
static CpuThread s_t[XSCHED_MAX_THREADS];
static int s_last_owner = XSCHED_NONE;
static int s_ready;                     /* threads that could run and do not */
static int s_clock_need;                /* the clock ticks: a thread is ready,
                                         * or the owner has a boost to wear off */
static volatile LONG s_attn;            /* a switch is due */
static int s_parked;                    /* the owner saw it at DISPATCH */
static int s_probe;                     /* the clock asks where the owner is */
static int s_evict = XSCHED_NONE;       /* suspended while it ran guest code */
static int s_clock_started;

static XBOX_THREAD_LOCAL int t_idp1;    /* slot + 1; 0: not a guest thread */
static XBOX_THREAD_LOCAL int t_st;
static XBOX_THREAD_LOCAL int t_io;     /* the call is file I/O: a boost on return */
static XBOX_THREAD_LOCAL HANDLE t_woke; /* the object that ended the host wait */
static XBOX_THREAD_LOCAL int t_holder; /* holds the idle CPU for a routine or DPCs */
static XBOX_THREAD_LOCAL int t_dpc_thread;  /* may run DPCs as an idle holder */
static int s_handoff;                   /* a device thread holds the idle CPU
                                         * with DPCs due: the timer thread
                                         * takes it over */

/* The window's figures (xbox_CpuStatsGet resets them). Under s_lock. */
static XboxCpuStats s_stats;
static struct { uint32_t va; long n; } s_sites[CPU_SITES];
static uint64_t s_window_ns;
static long s_take_logs, s_stall_logs;

static void word_set(void)
{
    InterlockedExchange((volatile LONG *)&g_xbox_guest_cpu_preempt,
                        (s_attn && !s_parked) || s_probe
                        || s_evict != XSCHED_NONE);
}

static DWORD WINAPI cpu_clock(LPVOID arg);

/* RECOMP_CPU_DUMP=1: every thread as the scheduler has it, with each
 * report and every five seconds. Under s_lock. */
static void cpu_dump(void)
{
    static const char *const names[] = { "free", "ready", "running", "waiting" };
    int i;

    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        if (s_s.th[i].state != XSCHED_FREE)
            fprintf(stderr, "  [CPU]   slot %d thread %lu: %s, priority %d,"
                    " suspend count %d, in call %ld (ordinal %u), waits on"
                    " %d, came back %ld times%s\n", i, s_t[i].tid,
                    names[s_s.th[i].state & 3], s_s.th[i].priority,
                    s_s.th[i].suspend, (long)s_t[i].in_call,
                    s_t[i].ordinal, s_t[i].wait_n, s_t[i].wakes,
                    s_evict == i ? ", evicted" : "");
    fflush(stderr);
}

static DWORD WINAPI cpu_dump_thread(LPVOID arg)
{
    (void)arg;
    for (;;) {
        Sleep(5000);
        EnterCriticalSection(&s_lock);
        fprintf(stderr, "  [CPU] threads:\n");
        cpu_dump();
        LeaveCriticalSection(&s_lock);
    }
}

static BOOL CALLBACK cpu_init(PINIT_ONCE o, PVOID p, PVOID *c)
{
    const char *e = getenv("RECOMP_CPU");
    int i;

    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&s_lock);
    InitializeConditionVariable(&s_clock_cv);
    InitializeConditionVariable(&s_settle_cv);
    InitializeConditionVariable(&s_dev_cv);
    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        InitializeConditionVariable(&s_t[i].cv);
    xsched_init(&s_s);
    s_window_ns = xbox_HostNowNs();
    if (getenv("RECOMP_CPU_SETTLE_MS"))
        s_settle_ms = atoi(getenv("RECOMP_CPU_SETTLE_MS"));
    s_dump = getenv("RECOMP_CPU_DUMP") && atoi(getenv("RECOMP_CPU_DUMP"));
    if (s_dump) {
        HANDLE th = CreateThread(NULL, 0, cpu_dump_thread, NULL, 0, NULL);

        if (th)
            CloseHandle(th);
    }
    /* RECOMP_CPU chose between this and guest threads running in parallel,
     * which is gone: an old command line says so once. */
    if (e && *e) {
        fprintf(stderr, "  [CPU] RECOMP_CPU=%s ignored: one guest CPU is the"
                " only model\n", e);
        fflush(stderr);
    }
    fprintf(stderr, "  [CPU] one guest CPU: guest threads take turns by"
            " priority, %d ms quantum\n", XSCHED_QUANTUM / XSCHED_TICK_CHARGE);
    fflush(stderr);
    InterlockedExchange(&s_inited, 1);
    return TRUE;
}

/* The CPU's state, made by whichever thread comes first: a guest thread
 * joining, a device model posting a line, the timer thread. */
static void cpu_ready(void)
{
    if (!s_inited)
        InitOnceExecuteOnce(&s_once, cpu_init, NULL, NULL);
}

/* Tests, after changing the environment and before any thread joined. */
void xbox_CpuReloadConfig(void)
{
    cpu_ready();
    if (getenv("RECOMP_CPU_SETTLE_MS"))
        s_settle_ms = atoi(getenv("RECOMP_CPU_SETTLE_MS"));
}

/* ── Under s_lock ────────────────────────────────────────── */

/* After any change to the scheduler: wake the new owner, publish whether a
 * switch is due, and start the clock when somebody waits. */
static void mirror(void)
{
    int i, k;

    for (i = 0; i < XSCHED_MAX_THREADS; i++) {
        static const uint32_t off[3] = {
            KTHREAD_PRIORITY, KTHREAD_BASE_PRIORITY, KTHREAD_DISABLE_BOOST };
        int v[3];

        if (!s_t[i].obj || s_s.th[i].state == XSCHED_FREE)
            continue;
        v[0] = s_s.th[i].priority;
        v[1] = s_s.th[i].base;
        v[2] = s_s.th[i].no_boost;
        for (k = 0; k < 3; k++)
            if (s_t[i].shown[k] != v[k]) {
                *(volatile uint8_t *)((uintptr_t)(s_t[i].obj + off[k])
                                      + g_xbox_mem_offset) = (uint8_t)v[k];
                s_t[i].shown[k] = v[k];
            }
    }
}

static void changed(void)
{
    int i, ready = 0, need;

    if (s_s.owner != s_last_owner) {
        s_last_owner = s_s.owner;
        s_parked = 0;
        s_probe = 0;            /* the question was for the old owner */
        if (s_s.owner != XSCHED_NONE) {
            s_stats.switches++;
            WakeAllConditionVariable(&s_t[s_s.owner].cv);
        }
    }
    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        if (s_s.th[i].state == XSCHED_READY && !s_s.th[i].suspend)
            ready++;
    if (!ready)
        s_probe = 0;
    InterlockedExchange((volatile LONG *)&g_xbox_guest_cpu_ready, ready > 0);
    InterlockedExchange(&s_attn, xsched_attention(&s_s));
    word_set();
    mirror();
    need = ready || s_s.held_for != XSCHED_NONE || (s_s.owner != XSCHED_NONE
                     && s_s.th[s_s.owner].priority > s_s.th[s_s.owner].base
                     && s_s.th[s_s.owner].base <= XSCHED_TOP_DYNAMIC);
    if (need && !s_clock_need)
        WakeAllConditionVariable(&s_clock_cv);
    s_ready = ready;
    s_clock_need = need;
    if (need && !s_clock_started) {
        HANDLE th = CreateThread(NULL, 0, cpu_clock, NULL, 0, NULL);
        s_clock_started = 1;
        if (th)
            CloseHandle(th);
    }
}

/* The switch word alone, after a change to the level or the flag. */
static void attn_update(void)
{
    InterlockedExchange(&s_attn, xsched_attention(&s_s));
    word_set();
}

/* The caller runs guest code on the CPU now: as its owner, or holding it
 * idle for a routine. */
static int holding(void)
{
    int me = t_idp1 - 1;

    return t_holder || (me >= 0 && s_s.owner == me && t_st != ST_OUT);
}

/* Wait until the scheduler names this slot the owner. */
static void wait_cpu(int me)
{
    uint64_t t0 = 0, now;
    int told = 0;

    while (s_s.owner != me) {
        if (!t0)
            t0 = xbox_HostNowNs();
        SleepConditionVariableCS(&s_t[me].cv, &s_lock, 250);
        if (s_s.owner == me || told || s_s.th[me].suspend
                || xbox_HostNowNs() - t0 < 1000000000ull)
            continue;
        told = 1;
        if (s_stall_logs++ < 20) {
            int o = s_s.owner;
            fprintf(stderr, "  [CPU] thread %lu has been ready for 1 s; the"
                    " CPU is with ", s_t[me].tid);
            if (o == XSCHED_NONE)
                fprintf(stderr, "nobody\n");
            else if (s_t[o].in_call)
                fprintf(stderr, "thread %lu (priority %d) in kernel ordinal"
                        " %u\n", s_t[o].tid, s_s.th[o].priority,
                        s_t[o].ordinal);
            else
                fprintf(stderr, "thread %lu (priority %d) in guest code\n",
                        s_t[o].tid, s_s.th[o].priority);
            fflush(stderr);
        }
    }
    if (t0) {
        long us;

        now = xbox_HostNowNs();
        us = (long)((now - t0) / 1000u);
        s_stats.waits++;
        s_stats.wait_us += us;
        if (us > s_stats.max_wait_us)
            s_stats.max_wait_us = us;
    }
    /* The CPU's level and flag are this thread's again. */
    xsched_raise(&s_s, xbox_IrqlCurrent());
    if (xbox_IrqIfSet())
        xsched_ints_on(&s_s);
    else
        xsched_ints_off(&s_s);
    attn_update();
}

/* The slot's blocking call is over, or the clock took the CPU from it: it
 * is ready, and runs when the scheduler says so. */
static void wait_mask_set(void);

static void hold_over(void);

static void come_back(int me)
{
    EnterCriticalSection(&s_lock);
    if (s_s.held_for == me)
        hold_over();
    s_t[me].woke_by = s_t[me].wait_n ? t_woke : NULL;
    t_woke = NULL;
    if (s_t[me].wait_n) {
        s_t[me].wait_n = 0;
        wait_mask_set();
    }
    s_t[me].wakes++;
    xsched_wake(&s_s, me);
    changed();
    WakeAllConditionVariable(&s_settle_cv);
    wait_cpu(me);
    LeaveCriticalSection(&s_lock);
}

/* An idle CPU is at PASSIVE_LEVEL with interrupts on. */
static void cpu_idle_state(void)
{
    xsched_raise(&s_s, 0);
    xsched_ints_on(&s_s);
}

static void give_up(int me)
{
    EnterCriticalSection(&s_lock);
    if (xsched_block(&s_s, me))
        cpu_idle_state();
    s_stats.blocks++;
    changed();
    LeaveCriticalSection(&s_lock);
}

/* Runs what the scheduler hands the CPU's holder until it hands nothing or
 * gives the CPU to a thread: routines and DPCs run here with s_lock let go,
 * on this host thread. Under s_lock. Returns 1 when the CPU went to a
 * thread. A holder that may not run DPCs (dpc_ok 0) leaves the held CPU to
 * the timer thread when they are next. */
static int run_due(int dpc_ok)
{
    int arg;

    for (;;) {
        XSchedAction a;

        if (!dpc_ok && xsched_peek(&s_s) == XSCHED_ACT_DPCS) {
            s_handoff = 1;
            changed();
            xbox_HostTimerWake();
            return 0;
        }
        a = xsched_next(&s_s, &arg);
        changed();
        if (a == XSCHED_ACT_ISR) {
            LeaveCriticalSection(&s_lock);
            xbox_IrqRunLine(arg);
            EnterCriticalSection(&s_lock);
            xsched_isr_done(&s_s);
            s_stats.isrs++;
        } else if (a == XSCHED_ACT_DPCS) {
            LeaveCriticalSection(&s_lock);
            xbox_IrqRunDpcs();
            EnterCriticalSection(&s_lock);
            xsched_dpcs_done(&s_s);
            s_stats.dpc_drains++;
        } else {
            return a == XSCHED_ACT_SWITCH;
        }
    }
}

/* A device or timer thread took the idle CPU (xsched_post, xsched_dpc_queue,
 * xsched_take_idle). Under s_lock. */
static void hold_idle(int dpc_ok)
{
    t_holder = 1;
    s_stats.idle_holds++;
    run_due(dpc_ok);
    t_holder = 0;
}

/* The owner at a safe point with something due. */
static void safe_point(int me, int kind)
{
    EnterCriticalSection(&s_lock);
    if (run_due(1)) {
        if (kind == XBOX_GUEST_CPU_PREEMPT)
            s_stats.preempts++;
        wait_cpu(me);
    }
    LeaveCriticalSection(&s_lock);
}

static void site_note(uint32_t va)
{
    int i, low = 0;

    for (i = 0; i < CPU_SITES; i++) {
        if (s_sites[i].n && s_sites[i].va == va) {
            s_sites[i].n++;
            return;
        }
        if (s_sites[i].n < s_sites[low].n)
            low = i;
    }
    s_sites[low].va = va;       /* the least seen makes room */
    s_sites[low].n = 1;
}

/* ── The clock ───────────────────────────────────────────── */

static DWORD WINAPI cpu_clock(LPVOID arg)
{
    uint64_t last = xbox_HostNowNs(), now, mark_ns = 0;
    int mark = XSCHED_NONE, o;
    LONG mark_calls = 0;

    (void)arg;
    EnterCriticalSection(&s_lock);
    for (;;) {
        if (!s_clock_need) {
            SleepConditionVariableCS(&s_clock_cv, &s_lock, INFINITE);
            last = xbox_HostNowNs();
            mark = XSCHED_NONE;
            continue;
        }
        SleepConditionVariableCS(&s_clock_cv, &s_lock, 1);
        now = xbox_HostNowNs();
        if (!s_clock_need)
            continue;
        if (s_s.held_for != XSCHED_NONE && now >= s_hold_until) {
            s_stats.end_misses++;
            hold_over();
            xsched_hold_end(&s_s);
            changed();
        }
        {
            int ms = (int)((now - last) / 1000000ull);

            last += (uint64_t)ms * 1000000ull;
            if (ms > 100)
                ms = 100;
            if (s_ready)
                s_stats.ready_ms += ms;
            while (ms-- > 0)
                xsched_tick(&s_s);
        }
        o = s_s.owner;
        if (!s_ready) {
            mark = XSCHED_NONE;     /* only a boost to wear off: nothing to take for */
        } else if (o != XSCHED_NONE && s_t[o].in_call == 1
                   && (s_s.irql >= XSCHED_DISPATCH_LEVEL || s_s.isr_depth
                       || s_s.in_dpc)) {
            mark = XSCHED_NONE;     /* in a routine or raised: never taken */
        } else if (o != XSCHED_NONE && s_t[o].in_call == 1) {
            s_stats.samples_call++;
            if (o != mark || s_t[o].calls != mark_calls) {
                mark = o;
                mark_calls = s_t[o].calls;
                mark_ns = now;
            } else if (now - mark_ns >= CPU_TAKE_MS * 1000000ull
                       && InterlockedCompareExchange(&s_t[o].in_call, 2, 1) == 1) {
                if (xsched_block(&s_s, o))
                    cpu_idle_state();
                s_stats.taken++;
                s_stats.taken_ordinal = s_t[o].ordinal;
                if (s_take_logs++ < 20) {
                    fprintf(stderr, "  [CPU] thread %lu sat %d ms in kernel"
                            " ordinal %u with a thread ready: the CPU moves on"
                            " (a blocking call the list misses?)\n",
                            s_t[o].tid, CPU_TAKE_MS, s_t[o].ordinal);
                    fflush(stderr);
                }
                mark = XSCHED_NONE;
            }
        } else if (o != XSCHED_NONE) {
            mark = XSCHED_NONE;
            s_probe = 1;        /* the owner's next back edge says where it is */
        }
        changed();
    }
}

/* ── Threads ─────────────────────────────────────────────── */

static void slot_reset(int id)
{
    s_t[id].h[0] = s_t[id].h[1] = NULL;
    s_t[id].tid = 0;
    s_t[id].in_call = 0;
    s_t[id].calls = 0;
    s_t[id].ordinal = 0;
    s_t[id].wait_n = 0;
    s_t[id].wakes = 0;
    s_t[id].woke_by = NULL;
    s_t[id].obj = 0;
    s_t[id].shown[0] = s_t[id].shown[1] = s_t[id].shown[2] = -1;
    if (s_evict == id)
        s_evict = XSCHED_NONE;
}

void xbox_CpuThreadObject(int id, uint32_t va)
{
    if (id < 0 || id >= XSCHED_MAX_THREADS || !va)
        return;
    EnterCriticalSection(&s_lock);
    s_t[id].obj = va;
    s_t[id].shown[0] = s_t[id].shown[1] = s_t[id].shown[2] = -1;
    mirror();
    LeaveCriticalSection(&s_lock);
}

/* The main thread's object is first known when it asks for it. */
void xbox_CpuThreadObjectSelf(uint32_t va)
{
    int me = t_idp1 - 1;

    if (me >= 0 && va && s_t[me].obj != va)
        xbox_CpuThreadObject(me, va);
}

static int slot_new(int suspended)
{
    int id = xsched_thread_create(&s_s, 0, suspended);

    if (id == XSCHED_NONE) {
        fprintf(stderr, "  [CPU] more than %d guest threads; stopping\n",
                XSCHED_MAX_THREADS);
        fflush(stderr);
        ExitProcess(1);
    }
    slot_reset(id);
    return id;
}

int xbox_CpuThreadCreate(int suspended)
{
    int id;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_new(suspended);
    changed();
    LeaveCriticalSection(&s_lock);
    return id;
}

void xbox_CpuThreadBind(int id, HANDLE h)
{
    if (id < 0 || id >= XSCHED_MAX_THREADS || !h)
        return;
    EnterCriticalSection(&s_lock);
    s_t[id].h[s_t[id].h[0] ? 1 : 0] = h;
#ifdef _WIN32
    /* Threads are found by id (slot_of), also before they have run. */
    if (!s_t[id].tid)
        s_t[id].tid = (unsigned long)GetThreadId(h);
#endif
    LeaveCriticalSection(&s_lock);
}

static int slot_of(HANDLE h);

void xbox_CpuThreadBindHandle(HANDLE known, HANDLE also)
{
    int id;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(known);
    if (id >= 0 && !s_t[id].h[1])
        s_t[id].h[1] = also;
    LeaveCriticalSection(&s_lock);
}

void xbox_CpuThreadAdopt(int id)
{
    if (id >= 0)
        t_idp1 = id + 1;
}

/* The thread never started: its slot goes back. */
void xbox_CpuThreadDrop(int id)
{
    if (id < 0)
        return;
    EnterCriticalSection(&s_lock);
    xsched_thread_exit(&s_s, id);
    slot_reset(id);
    changed();
    LeaveCriticalSection(&s_lock);
}

void xbox_CpuJoin(void)
{
    int me;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    if (!t_idp1)
        t_idp1 = slot_new(0) + 1;
    me = t_idp1 - 1;
    s_t[me].tid = (unsigned long)GetCurrentThreadId();
    changed();
    wait_cpu(me);
    LeaveCriticalSection(&s_lock);
    t_st = ST_RUN;
}

/* Under s_lock: a thread end's hold is over; its length is counted. */
static void hold_over(void)
{
    long us = (long)((xbox_HostNowNs() - s_hold_start) / 1000ull);

    s_stats.end_hold_us += us;
    if (us > s_stats.max_end_hold_us)
        s_stats.max_end_hold_us = us;
}

/* Under s_lock: the highest waiter on slot `id`'s thread, or NONE. A wait
 * for all of several objects is not recorded (wait_on), so is not found. */
static int end_waiter(int id)
{
    int i, k, best = XSCHED_NONE;

    for (i = 0; i < XSCHED_MAX_THREADS; i++) {
        if (i == id || s_s.th[i].state != XSCHED_WAITING)
            continue;
        for (k = 0; k < s_t[i].wait_n; k++) {
            HANDLE w = s_t[i].wait[k];
            int hit = w && (w == s_t[id].h[0] || w == s_t[id].h[1]);
#ifdef _WIN32
            if (!hit && w && s_t[id].tid)
                hit = (unsigned long)GetThreadId(w) == s_t[id].tid;
#endif
            if (hit)
                break;
        }
        if (k < s_t[i].wait_n
                && (best == XSCHED_NONE
                    || s_s.th[i].priority > s_s.th[best].priority))
            best = i;
    }
    return best;
}

/* On the console a thread's end makes its waiters ready at once, so one
 * above every ready thread runs next. Here a waiter is ready only once the
 * ending host thread has gone and its host wait has returned: the idle CPU
 * is kept for it (xsched_hold) until then, or the settle limit, after which
 * the clock lets it go. */
void xbox_CpuPart(void)
{
    int me = t_idp1 - 1, w = XSCHED_NONE, i, top = -1;

    if (me < 0)
        return;
    EnterCriticalSection(&s_lock);
    if (s_settle_ms > 0 && s_s.owner == me)
        w = end_waiter(me);
    if (w != XSCHED_NONE) {
        for (i = 0; i < XSCHED_MAX_THREADS; i++)
            if (s_s.th[i].state == XSCHED_READY && !s_s.th[i].suspend
                    && s_s.th[i].priority > top)
                top = s_s.th[i].priority;
        /* Level with the best ready thread, the console runs that one
         * first (wake.thread_end.level): no hold. */
        if (s_s.th[w].priority > top) {
            s_hold_start = xbox_HostNowNs();
            s_hold_until = s_hold_start + (uint64_t)s_settle_ms * 1000000ull;
            s_stats.end_holds++;
            xsched_hold(&s_s, w);
        }
    }
    xsched_thread_exit(&s_s, me);
    slot_reset(me);
    changed();
    LeaveCriticalSection(&s_lock);
    t_idp1 = 0;
    t_st = ST_NONE;
}

/* The slot a host handle names, or -1. Under s_lock. */
static int slot_of(HANDLE h)
{
    int i;

    if (h == GetCurrentThread())
        return t_idp1 - 1;
#ifdef _WIN32
    /* By thread, not by handle value: a title closes a living thread's
     * handle, and the value then names the next thread it creates. */
    {
        unsigned long tid = h ? (unsigned long)GetThreadId(h) : 0;

        for (i = 0; tid && i < XSCHED_MAX_THREADS; i++)
            if (s_s.th[i].state != XSCHED_FREE && s_t[i].tid == tid)
                return i;
        if (tid)
            return -1;
    }
#endif
    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        if (s_s.th[i].state != XSCHED_FREE
                && (s_t[i].h[0] == h || s_t[i].h[1] == h))
            return i;
    return -1;
}

int xbox_CpuSuspend(HANDLE h, unsigned long *prev)
{
    int id, me = t_idp1 - 1;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        /* The owner, suspended by a thread that has no CPU (one inside a
         * blocking call, a device thread): it is in guest code and stops at
         * its next safe point. */
        if (id != me && s_s.owner == id)
            s_evict = id;
        *prev = (unsigned long)xsched_suspend(&s_s, id);
        changed();
    }
    LeaveCriticalSection(&s_lock);
    if (id < 0)
        return 0;
    /* Suspending itself inside a call that kept the CPU: it has none now,
     * and the call's return waits for the resume. */
    if (id == me && t_st == ST_CALL) {
        InterlockedExchange(&s_t[me].in_call, 0);
        t_st = ST_OUT;
    }
    return 1;
}

int xbox_CpuResume(HANDLE h, unsigned long *prev)
{
    int id;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        *prev = (unsigned long)xsched_resume(&s_s, id);
        changed();
    }
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

int xbox_CpuSetPriority(HANDLE h, int relative, int *prev)
{
    int id;

    cpu_ready();
    /* A title's threads stay in the dynamic range, as the console's
     * KeSetBasePriorityThread keeps them. */
    if (relative > 15 - XSCHED_BASE_PRIORITY)
        relative = 15 - XSCHED_BASE_PRIORITY;
    if (relative < 1 - XSCHED_BASE_PRIORITY)
        relative = 1 - XSCHED_BASE_PRIORITY;
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        if (prev)
            *prev = s_s.th[id].base - XSCHED_BASE_PRIORITY;
        xsched_set_priority(&s_s, id, relative);
        changed();
    }
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

int xbox_CpuGetPriority(HANDLE h, int *relative)
{
    int id;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0)
        *relative = s_s.th[id].base - XSCHED_BASE_PRIORITY;
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

int xbox_CpuSetCurrentPriority(HANDLE h, int priority, int *prev)
{
    int id, old;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        old = xsched_set_current(&s_s, id, priority);
        if (prev)
            *prev = old;
        changed();
    }
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

int xbox_CpuSetNoBoost(HANDLE h, int disable, int *prev)
{
    int id, old;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        old = xsched_set_no_boost(&s_s, id, disable);
        if (prev)
            *prev = old;
        changed();
    }
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

int xbox_CpuBoost(HANDLE h, int increment)
{
    int id;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    id = slot_of(h);
    if (id >= 0) {
        xsched_boost(&s_s, id, increment);
        changed();
    }
    LeaveCriticalSection(&s_lock);
    return id >= 0;
}

/* ── Kernel calls and safe points ────────────────────────── */

/* The kernel calls that can block the caller. */
static int may_block(uint32_t ordinal)
{
    switch (ordinal) {
    /* The waits and the sleep decide for themselves (xbox_CpuWait,
     * xbox_CpuSleep): one that does not block keeps the CPU. */
    case 190: case 202:                 /* NtCreateFile, NtOpenFile */
    case 196: case 198: case 200:       /* NtDeviceIoControlFile, NtFlushBuffersFile, NtFsControlFile */
    case 207:                           /* NtQueryDirectoryFile */
    case 219: case 220:                 /* NtReadFile, NtReadFileScatter */
    case 223:                           /* NtRemoveIoCompletion */
    case 230:                           /* NtSignalAndWaitForSingleObjectEx */
    /* Not NtSuspendThread: the caller keeps the CPU while it suspends
     * another thread, and xbox_CpuSuspend sees to a suspend of itself. */
    case 236: case 237:                 /* NtWriteFile, NtWriteFileGather */
        return 1;
    default:
        return 0;
    }
}

/* File reads, writes and flushes end with a boost of 1 for the caller
 * (read on the console for a hard-disk file, a kernel_threads case; the
 * gather and scatter forms assumed alike). */
static int io_boosts(uint32_t ordinal)
{
    switch (ordinal) {
    case 198:                           /* NtFlushBuffersFile */
    case 219: case 220:                 /* NtReadFile, NtReadFileScatter */
    case 236: case 237:                 /* NtWriteFile, NtWriteFileGather */
        return 1;
    default:
        return 0;
    }
}

/* The caller lost the CPU while it ran guest code: wait for it here. */
static void evicted(int me)
{
    EnterCriticalSection(&s_lock);
    if (s_evict == me) {
        s_evict = XSCHED_NONE;
        word_set();
        wait_cpu(me);
    }
    LeaveCriticalSection(&s_lock);
}

int xbox_CpuRelease(int kind, uint32_t where)
{
    int me = t_idp1 - 1, raised;

    (void)kind;
    if (me < 0 || t_st != ST_RUN)
        return 0;
    if (s_evict == me)
        evicted(me);
    if (where == 258 /* PsTerminateSystemThread */) {
        xbox_CpuPart();
        return 0;
    }
    t_io = io_boosts(where);
    raised = xbox_IrqlThisThreadBlocksDpcs();
    if (!raised && where == 238 /* NtYieldExecution */) {
        EnterCriticalSection(&s_lock);
        xsched_yield_any(&s_s, me);
        changed();
        LeaveCriticalSection(&s_lock);
    }
    /* The scheduler weighs the level: a line above it runs even here. */
    if (s_attn)
        safe_point(me, XBOX_GUEST_CPU_KERNEL);
    if (!raised) {
        if (may_block(where)) {
            give_up(me);
            t_st = ST_OUT;
            return 1;
        }
    }
    s_t[me].ordinal = where;
    s_t[me].calls++;
    InterlockedExchange(&s_t[me].in_call, 1);
    t_st = ST_CALL;
    return 1;
}

void xbox_CpuAcquire(void)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st == ST_RUN || t_st == ST_NONE)
        return;
    if (t_st == ST_OUT || InterlockedExchange(&s_t[me].in_call, 0) == 2)
        come_back(me);
    t_st = ST_RUN;
    if (t_io) {
        t_io = 0;
        EnterCriticalSection(&s_lock);
        xsched_boost(&s_s, me, 1);
        changed();
        LeaveCriticalSection(&s_lock);
    }
    /* A DPC queued at PASSIVE_LEVEL runs here, before the caller's next
     * instruction; a lower's DPCs and held-off lines too. */
    if (s_attn)
        safe_point(me, XBOX_GUEST_CPU_KERNEL);
}

/* A bridge about to block on the host inside a call that kept the CPU (a
 * contended critical section: its holder needs the CPU to leave it). */
void xbox_CpuBlocked(void)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_CALL)
        return;
    if (InterlockedCompareExchange(&s_t[me].in_call, 0, 1) == 1)
        give_up(me);
    else
        InterlockedExchange(&s_t[me].in_call, 0);   /* taken already */
    t_st = ST_OUT;
}

/* ── Waits and the signals that end them ─────────────────── */

static unsigned wait_bit(HANDLE h)
{
    return (unsigned)((((uintptr_t)h >> 2) * 0x9E3779B1u) >> 26) & 63u;
}

/* Under s_lock: the bits of every object a member thread waits on, so a
 * signal on anything else costs one load. */
static void wait_mask_set(void)
{
    LONG64 m = 0;
    int i, k;

    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        for (k = 0; k < s_t[i].wait_n; k++)
            m |= (LONG64)1 << wait_bit(s_t[i].wait[k]);
    InterlockedExchange64(&s_wait_mask, m);
}

/* The caller is about to block on the host for these objects, inside a call
 * that kept the CPU. */
static void wait_on(const HANDLE *h, int n, int all)
{
    int me = t_idp1 - 1, k;

    if (me < 0 || t_st != ST_CALL)
        return;
    /* A wait for all of several objects ends on no single signal. */
    if (n > 0 && n <= CPU_WAIT_MAX && (!all || n == 1)) {
        EnterCriticalSection(&s_lock);
        for (k = 0; k < n; k++)
            s_t[me].wait[k] = h[k];
        s_t[me].wait_n = n;
        wait_mask_set();
        LeaveCriticalSection(&s_lock);
    }
    xbox_CpuBlocked();
}

void xbox_CpuBlockedOn(void *key)
{
    HANDLE h = (HANDLE)key;

    cpu_ready();
    t_woke = h;                         /* the lock's wait ends only on it */
    wait_on(&h, 1, 0);
}

static DWORD host_wait(const HANDLE *h, DWORD n, BOOL all, DWORD ms, BOOL alertable)
{
    return n == 1 ? WaitForSingleObjectEx(h[0], ms, alertable)
                  : WaitForMultipleObjectsEx(n, h, all, ms, alertable);
}

/* A guest wait. On the one CPU a wait that is satisfied already, or has a
 * timeout of zero, returns with the CPU kept, as the console's does; only a
 * wait that blocks gives it up. */
DWORD xbox_CpuWait(const HANDLE *h, DWORD n, BOOL all, DWORD ms, BOOL alertable)
{
    DWORD r;

    if (t_idp1 == 0 || t_st != ST_CALL || ms == 0
            || xbox_IrqlThisThreadBlocksDpcs())
        return host_wait(h, n, all, ms, alertable);
    r = host_wait(h, n, all, 0, alertable);
    if (r != WAIT_TIMEOUT)
        return r;
    wait_on(h, (int)n, all);
    r = host_wait(h, n, all, ms, alertable);
    t_woke = r - WAIT_OBJECT_0 < n ? h[r - WAIT_OBJECT_0]
           : r - WAIT_ABANDONED_0 < n ? h[r - WAIT_ABANDONED_0] : NULL;
    return r;
}

/* KeDelayExecutionThread. A sleep of zero offers the CPU to the caller's
 * priority or above and does not block. Returns 0 when the caller is not on
 * the one CPU and sleeps as it always did. */
int xbox_CpuSleep(int zero)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_CALL)
        return 0;
    if (!zero) {
        if (!xbox_IrqlThisThreadBlocksDpcs())
            xbox_CpuBlocked();
        return 0;
    }
    EnterCriticalSection(&s_lock);
    if (s_s.owner == me)
        xsched_yield(&s_s, me);
    changed();
    LeaveCriticalSection(&s_lock);
    return 1;
}

#ifdef _WIN32
/* Whether a set wakes every waiter (a notification event). Not an event, or
 * no answer: one waiter. */
static int event_wakes_all(HANDLE h)
{
    typedef LONG (NTAPI *query_fn)(HANDLE, int, void *, ULONG, ULONG *);
    static query_fn query;
    static int looked;
    struct { LONG type; LONG state; } info;

    if (!looked) {
        HMODULE nt = GetModuleHandleA("ntdll.dll");

        query = nt ? (query_fn)(void *)GetProcAddress(nt, "NtQueryEvent") : NULL;
        looked = 1;
    }
    return query && query(h, 0, &info, sizeof info, NULL) >= 0 && info.type == 0;
}
#else
static int event_wakes_all(HANDLE h) { (void)h; return 0; }
#endif

/* The waiters on `h` a host signal is about to wake, and their wake counts:
 * taken before the signal, since a woken thread may come back, and clear
 * its wait, before xbox_CpuSignalled runs. */
typedef struct {
    HANDLE h;
    int n, ids[XSCHED_MAX_THREADS];
    long marks[XSCHED_MAX_THREADS];
} SignalWaiters;

static XBOX_THREAD_LOCAL SignalWaiters t_sig;

/* Under s_lock: the threads other than me that wait on h. */
static void waiters_of(HANDLE h, int me, SignalWaiters *w)
{
    int i, k;

    w->h = h;
    w->n = 0;
    for (i = 0; i < XSCHED_MAX_THREADS; i++) {
        if (i == me || s_s.th[i].state != XSCHED_WAITING)
            continue;
        for (k = 0; k < s_t[i].wait_n; k++)
            if (s_t[i].wait[k] == h) {
                w->marks[w->n] = s_t[i].wakes;
                w->ids[w->n++] = i;
                break;
            }
    }
}

static int signal_counts(HANDLE h)
{
    return t_idp1 && h && (t_st == ST_CALL || t_st == ST_RUN);
}

/* Just before a host signal on h, which xbox_CpuSignalled follows. */
void xbox_CpuSignalBegin(HANDLE h)
{
    t_sig.h = NULL;
    if (!signal_counts(h) || !((s_wait_mask >> wait_bit(h)) & 1))
        return;
    EnterCriticalSection(&s_lock);
    waiters_of(h, t_idp1 - 1, &t_sig);
    LeaveCriticalSection(&s_lock);
}

/* A guest thread with the CPU has just signalled `h` on the host (an event
 * set or pulsed: count 0; a semaphore: the units released; a mutant or a
 * lock: 1). The threads this wakes are ready on the console before the
 * call returns; here each is ready when its host wait has returned, so wait
 * for as many as the signal can wake. Each that came back gets the wake's
 * `increment` as a boost (one that comes back after the wait gives up gets
 * none). A higher one then takes the CPU at the call's return. The waiters
 * are those xbox_CpuSignalBegin found before the signal. */
void xbox_CpuSignalled(HANDLE h, int count, int increment)
{
    int me = t_idp1 - 1, n, i, want, got, gone;
    int *ids;
    long *marks;
    SignalWaiters now;
    uint64_t until;

    if (!signal_counts(h))
        return;
    if (t_sig.h == h ? !t_sig.n : !((s_wait_mask >> wait_bit(h)) & 1)) {
        t_sig.h = NULL;
        return;
    }
    EnterCriticalSection(&s_lock);
    if (s_s.owner != me) {              /* the clock took the CPU: no order to keep */
        LeaveCriticalSection(&s_lock);
        t_sig.h = NULL;
        return;
    }
    if (t_sig.h != h)                   /* no Begin: those still waiting */
        waiters_of(h, me, &now);
    else
        now = t_sig;
    t_sig.h = NULL;
    n = now.n;
    ids = now.ids;
    marks = now.marks;
    if (n) {
        want = count > 0 ? count : event_wakes_all(h) ? n : 1;
        if (want > n)
            want = n;
        until = xbox_HostNowNs() + (uint64_t)s_settle_ms * 1000000ull;
        s_stats.settles++;
        for (;;) {
            /* One that came back for another reason (a timeout, another
             * object, an APC) was not woken by this signal. */
            for (got = 0, gone = 0, i = 0; i < n; i++)
                if (s_t[ids[i]].wakes != marks[i]) {
                    if (s_t[ids[i]].woke_by == h)
                        got++;
                    else
                        gone++;
                }
            if (got >= want || got >= n - gone)
                break;
            if (xbox_HostNowNs() >= until) {
                s_stats.settle_misses++;
                break;
            }
            SleepConditionVariableCS(&s_settle_cv, &s_lock, 1);
        }
        if (increment > 0) {
            for (i = 0; i < n; i++)
                if (s_t[ids[i]].wakes != marks[i] && s_t[ids[i]].woke_by == h)
                    xsched_boost(&s_s, ids[i], increment);
            changed();
        }
    }
    LeaveCriticalSection(&s_lock);
}

void xbox_CpuPreempt(uint32_t va)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_RUN)
        return;
    if (s_evict == me)
        evicted(me);
    if (s_probe) {
        EnterCriticalSection(&s_lock);
        if (s_probe) {
            s_probe = 0;
            s_stats.samples_guest++;
            site_note(va);
            word_set();
        }
        LeaveCriticalSection(&s_lock);
    }
    if (!s_attn)
        return;
    /* The scheduler weighs the level and the flag (s_attn says something
     * can run at them): a line above a raised level is taken here. */
    safe_point(me, XBOX_GUEST_CPU_PREEMPT);
}

/* An sti, or any other point outside a kernel call where something held
 * back may now run. */
void xbox_CpuSafePoint(void)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_RUN || !s_attn)
        return;
    safe_point(me, XBOX_GUEST_CPU_KERNEL);
}

/* ── Device waits (stage 5) ──────────────────────────────── */

/* The owner polls a device register our model answers slowly. On the
 * console the poll is short and lower threads wait it out; here it can
 * last a frame, so the owner gives the CPU to the best ready thread, lower
 * ones included, until the device's next change or 1 ms, then takes it back
 * by priority. Never raised, with interrupts off or holding the idle CPU. */
int xbox_CpuDeviceWait(uint32_t va)
{
    int me = t_idp1 - 1;
    uint64_t t0, until, now;
    long gen;

    (void)va;
    if (me < 0 || t_st != ST_RUN || t_holder)
        return 0;
    if (xbox_IrqlThisThreadBlocksDpcs() || !xbox_IrqIfSet())
        return 0;
    EnterCriticalSection(&s_lock);
    if (s_s.owner != me || !s_ready || s_evict == me) {
        LeaveCriticalSection(&s_lock);
        return 0;
    }
    gen = s_dev_gen;
    InterlockedIncrement(&s_dev_waiters);
    if (xsched_block(&s_s, me))
        cpu_idle_state();
    changed();
    t0 = xbox_HostNowNs();
    until = t0 + 1000000u;
    while (s_dev_gen == gen && (now = xbox_HostNowNs()) < until)
        SleepConditionVariableCS(&s_dev_cv, &s_lock,
                                 (DWORD)((until - now + 999999u) / 1000000u));
    InterlockedDecrement(&s_dev_waiters);
    s_stats.dev_waits++;
    s_stats.dev_wait_us += (long)((xbox_HostNowNs() - t0) / 1000u);
    xsched_wake(&s_s, me);
    changed();
    WakeAllConditionVariable(&s_settle_cv);
    wait_cpu(me);
    LeaveCriticalSection(&s_lock);
    return 1;
}

/* A device model changed what a device wait polls (the NV2A model: the
 * flush bit cleared, the read position moved). */
void xbox_CpuDeviceEvent(void)
{
    if (!InterlockedCompareExchange(&s_dev_waiters, 0, 0))
        return;                         /* nobody waits: the CPU is made */
    EnterCriticalSection(&s_lock);
    s_dev_gen++;
    WakeAllConditionVariable(&s_dev_cv);
    LeaveCriticalSection(&s_lock);
}

/* ── Interrupt level, lines and DPCs ─────────────────────── */

/* The caller's IRQL changed (kernel_hal.c). Only the CPU's holder's level
 * is the CPU's. A lower is looked at by the caller's next safe point: the
 * kernel call's return. */
void xbox_CpuIrql(int irql)
{
    if (!holding())
        return;
    EnterCriticalSection(&s_lock);
    xsched_raise(&s_s, irql);
    attn_update();
    LeaveCriticalSection(&s_lock);
}

/* cli and sti, and a popfd that changes IF. An sti is a safe point. */
void xbox_CpuInterrupts(int on)
{
    if (!holding())
        return;
    EnterCriticalSection(&s_lock);
    if (on)
        xsched_ints_on(&s_s);
    else
        xsched_ints_off(&s_s);
    attn_update();
    LeaveCriticalSection(&s_lock);
    if (on)
        xbox_CpuSafePoint();
}

/* A device line, its routine at `irql`. On an idle CPU this thread holds it
 * and runs the routine now; otherwise the owner (or the holder) does at its
 * next safe point. */
void xbox_CpuPost(int line, int irql)
{
    cpu_ready();
    EnterCriticalSection(&s_lock);
    if (xsched_post(&s_s, line, irql))
        hold_idle(t_dpc_thread);
    else
        changed();
    LeaveCriticalSection(&s_lock);
}

/* A DPC went on the queue (kernel_bridge.c). The holder drains it where its
 * level drops below DISPATCH_LEVEL; the timer thread on an idle CPU. Any
 * other thread leaves it to the timer thread. */
void xbox_CpuDpcQueued(void)
{
    int wake = 0;

    cpu_ready();
    EnterCriticalSection(&s_lock);
    if (holding() || t_dpc_thread) {
        if (xsched_dpc_queue(&s_s))
            hold_idle(1);
        else
            changed();
    } else {
        s_s.dpcs++;
        changed();
        wake = 1;
    }
    LeaveCriticalSection(&s_lock);
    if (wake)
        xbox_HostTimerWake();
}

/* The timer thread runs DPCs as an idle holder. */
void xbox_CpuMarkDpcThread(void)
{
    t_dpc_thread = 1;
}

/* The timer thread's pass: what a device thread handed over, or DPCs and
 * lines left for an idle CPU. */
void xbox_CpuIdleDeliver(void)
{
    cpu_ready();
    EnterCriticalSection(&s_lock);
    if (s_handoff) {
        s_handoff = 0;
        hold_idle(1);
    } else if ((s_s.dpcs || s_s.lines) && xsched_take_idle(&s_s)) {
        hold_idle(1);
    }
    LeaveCriticalSection(&s_lock);
}

/* Guest code a bridge runs on a guest thread inside a kernel call is thread
 * code: it runs with the CPU. The return says what the leave restores. */
int xbox_CpuEnterCallback(void)
{
    int me = t_idp1 - 1, was = t_st;

    if (me < 0 || (was != ST_CALL && was != ST_OUT))
        return 0;
    if (was == ST_OUT || InterlockedExchange(&s_t[me].in_call, 0) == 2)
        come_back(me);
    t_st = ST_RUN;
    return was;
}

void xbox_CpuLeaveCallback(int was)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_RUN)
        return;
    if (was == ST_CALL) {
        s_t[me].calls++;
        InterlockedExchange(&s_t[me].in_call, 1);
        t_st = ST_CALL;
    } else if (was == ST_OUT) {
        give_up(me);
        t_st = ST_OUT;
    }
}

int xbox_GuestHostCallEnter(void)
{
    int me = t_idp1 - 1;

    if (me < 0 || t_st != ST_RUN)
        return 0;
    give_up(me);
    t_st = ST_OUT;
    return 1;
}

void xbox_GuestHostCallLeave(int entered)
{
    if (!entered || t_st != ST_OUT)
        return;
    come_back(t_idp1 - 1);
    t_st = ST_RUN;
}

int xbox_CpuHeld(void)
{
    return t_st == ST_RUN;
}

/* ── Figures ─────────────────────────────────────────────── */

void xbox_CpuStatsGet(XboxCpuStats *out, int reset)
{
    cpu_ready();
    EnterCriticalSection(&s_lock);
    *out = s_stats;
    if (reset) {
        memset(&s_stats, 0, sizeof s_stats);
        memset(s_sites, 0, sizeof s_sites);
    }
    LeaveCriticalSection(&s_lock);
}

/* Beside the [NV2A] vblank line, once per 600 vblanks. */
void xbox_CpuReport(void)
{
    XboxCpuStats s;
    struct { uint32_t va; long n; } top[3];
    uint64_t now = xbox_HostNowNs();
    double secs;
    int i, j, threads = 0;

    memset(top, 0, sizeof top);
    EnterCriticalSection(&s_lock);
    s = s_stats;
    for (i = 0; i < CPU_SITES; i++)
        for (j = 0; j < 3; j++)
            if (s_sites[i].n > top[j].n) {
                memmove(&top[j + 1], &top[j], (size_t)(2 - j) * sizeof top[0]);
                top[j].va = s_sites[i].va;
                top[j].n = s_sites[i].n;
                break;
            }
    for (i = 0; i < XSCHED_MAX_THREADS; i++)
        threads += s_s.th[i].state != XSCHED_FREE;
    if (s_dump)
        cpu_dump();
    memset(&s_stats, 0, sizeof s_stats);
    memset(s_sites, 0, sizeof s_sites);
    secs = (double)(now - s_window_ns) / 1e9;
    s_window_ns = now;
    LeaveCriticalSection(&s_lock);
    if (secs <= 0)
        secs = 1;
    fprintf(stderr, "  [CPU] %d threads, %.0f switches/s (%ld at a back edge),"
            " %.0f blocking calls/s; waits for the CPU %ld, %.1f ms in all,"
            " longest %.2f ms; a thread ready %.0f ms/s; signals that waited"
            " for their waiters %ld (%ld in vain); thread ends that held the"
            " CPU for a waiter %ld (%ld in vain, %.2f ms in all, longest"
            " %.3f ms); taken %ld",
            threads, s.switches / secs, s.preempts, s.blocks / secs, s.waits,
            s.wait_us / 1000.0, s.max_wait_us / 1000.0, s.ready_ms / secs,
            s.settles, s.settle_misses, s.end_holds, s.end_misses,
            s.end_hold_us / 1000.0, s.max_end_hold_us / 1000.0, s.taken);
    if (s.taken)
        fprintf(stderr, " (last in ordinal %u)", s.taken_ordinal);
    fprintf(stderr, "; routines %.0f/s, DPC drains %.0f/s, idle CPU held"
            " %.0f/s; device waits %.0f/s, %.0f ms/s\n", s.isrs / secs,
            s.dpc_drains / secs, s.idle_holds / secs, s.dev_waits / secs,
            s.dev_wait_us / 1000.0 / secs);
    if (s.samples_guest + s.samples_call) {
        fprintf(stderr, "  [CPU] with a thread ready the owner was in a"
                " kernel call %ld ms, in guest code %ld ms",
                s.samples_call, s.samples_guest);
        for (j = 0; j < 3 && top[j].n; j++)
            fprintf(stderr, "%s back edge 0x%08X %ld", j ? "," : ":",
                    top[j].va, top[j].n);
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}

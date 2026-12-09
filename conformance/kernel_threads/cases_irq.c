/*
 * cases_irq.c - interrupt level, DPCs and interrupts (guarantee 4)
 *
 * The interrupt is a real one: the GPU's vertical blank, connected with
 * KeConnectInterrupt the way nxdk's own video library does (the title never
 * calls XVideoWaitForVBlank, which would connect nxdk's routine first).
 * Trace letters are named in each case.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdio.h>

#define NVREG(o) (*(volatile uint32_t *)(0xFD000000u + (o)))
#define PMC_INTR_EN_0   0x00000140u
#define PCRTC_INTR      0x00600100u
#define PCRTC_INTR_EN   0x00600140u
#define VBL_IRQ 3

static KINTERRUPT s_int;
static int s_connected;
static volatile LONG s_isr_count, s_isr_irql = -1;

/* What the routine does besides counting, set by the case running. */
static void (*volatile s_isr_hook)(void);

static BOOLEAN __stdcall vbl_isr(PKINTERRUPT interrupt, PVOID context)
{
    (void)interrupt;
    (void)context;
    if (!(NVREG(PCRTC_INTR) & 1))
        return FALSE;
    NVREG(PCRTC_INTR) = 1;          /* acknowledge */
    s_isr_count++;
    if (s_isr_irql < 0)
        s_isr_irql = KeGetCurrentIrql();
    void (*hook)(void) = s_isr_hook;
    if (hook)
        hook();
    return TRUE;
}

/* Waits, by the tick count, until the routine has run `n` more times.
 * Returns 0 if it has not within `ticks`. */
static int wait_vblanks(LONG n, DWORD ticks)
{
    LONG c0 = s_isr_count;
    DWORD t0 = KeTickCount;
    while (s_isr_count - c0 < n) {
        if (KeTickCount - t0 > ticks)
            return 0;
        Sleep(1);
    }
    return 1;
}

static KTIMER s_timer;
static KIRQL s_vbl_irql;

static void connect(void)
{
    KIRQL irql;
    ULONG vector = HalGetInterruptVector(VBL_IRQ, &irql);
    s_vbl_irql = irql;
    NVREG(PMC_INTR_EN_0) = 0;
    NVREG(PCRTC_INTR_EN) = 0;
    NVREG(PCRTC_INTR) = 1;
    KeInitializeInterrupt(&s_int, vbl_isr, NULL, vector, irql, LevelSensitive, TRUE);
    s_connected = KeConnectInterrupt(&s_int);
    NVREG(PMC_INTR_EN_0) = 1;       /* hardware interrupts */
    NVREG(PCRTC_INTR) = 1;
    NVREG(PCRTC_INTR_EN) = 1;       /* vertical blank */
    report_line("irq.connect", "exact", "connected=%d vector=%lu irql=%u",
                s_connected, (unsigned long)vector, (unsigned)irql);
}

/* --- the interrupt arrives; the levels each place reports --- */

static KDPC s_dpc_a, s_dpc_b, s_dpc_c;
static volatile LONG s_dpc_irql = -1;

static void __stdcall dpc_irql(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)ctx; (void)a1; (void)a2;
    s_dpc_irql = KeGetCurrentIrql();
}

static void delivered(void)
{
    DWORD t0 = KeTickCount;
    LONG c0 = s_isr_count;
    while (KeTickCount - t0 < 1000)
        Sleep(10);
    LONG n = s_isr_count - c0;
    report_line("irq.vblank_rate", "measured", "per_1000_ticks=%ld", (long)n);

    KIRQL passive = KeGetCurrentIrql();
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KIRQL raised = KeGetCurrentIrql();
    KfLowerIrql(old);
    KeInitializeDpc(&s_dpc_a, dpc_irql, NULL);
    old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    KfLowerIrql(old);
    settle();
    report_line("irq.irql_readback", "exact",
                "passive=%u raised=%u old=%u in_dpc=%ld in_isr=%ld",
                (unsigned)passive, (unsigned)raised, (unsigned)old,
                (long)s_dpc_irql, (long)s_isr_irql);
}

/* --- where a DPC runs against the caller's next step ---
 * 'd' the DPC (or '1', '2', '3'), 'a' the caller after the insert, 'b' after
 * it lowers, 'i' the interrupt routine. */

static void __stdcall dpc_trace(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)a1; (void)a2;
    trace((char)(intptr_t)ctx);
}

static void __stdcall dpc_queues_other(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)ctx; (void)a1; (void)a2;
    KeInsertQueueDpc(&s_dpc_b, NULL, NULL);
    trace('1');
}

static volatile LONG s_isr_queue;

static void isr_queues_dpc(void)
{
    if (s_isr_queue) {
        s_isr_queue = 0;
        trace('i');
        KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    }
}

static void dpc_where(void)
{
    KeInitializeDpc(&s_dpc_a, dpc_trace, (PVOID)(intptr_t)'d');

    trace_reset();
    KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    trace('a');
    settle();
    report_line("irq.dpc_from_passive", "exact", "trace=%s", trace_str());

    trace_reset();
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    trace('a');
    KfLowerIrql(old);
    trace('b');
    settle();
    report_line("irq.dpc_from_dispatch", "exact", "trace=%s", trace_str());

    trace_reset();
    KeInitializeDpc(&s_dpc_a, dpc_queues_other, NULL);
    KeInitializeDpc(&s_dpc_b, dpc_trace, (PVOID)(intptr_t)'2');
    old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    KfLowerIrql(old);
    trace('b');
    settle();
    report_line("irq.dpc_from_dpc", "exact", "trace=%s", trace_str());

    trace_reset();
    KeInitializeDpc(&s_dpc_a, dpc_trace, (PVOID)(intptr_t)'d');
    s_isr_hook = isr_queues_dpc;
    s_isr_queue = 1;
    int came = wait_vblanks(2, 500);
    s_isr_hook = NULL;
    settle();
    report_line("irq.dpc_from_isr", "exact", "trace=%s%s", trace_str(),
                came ? "" : " no_vblank");

    trace_reset();
    KeInitializeDpc(&s_dpc_a, dpc_trace, (PVOID)(intptr_t)'1');
    KeInitializeDpc(&s_dpc_b, dpc_trace, (PVOID)(intptr_t)'2');
    KeInitializeDpc(&s_dpc_c, dpc_trace, (PVOID)(intptr_t)'3');
    old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    KeInsertQueueDpc(&s_dpc_b, NULL, NULL);
    KeInsertQueueDpc(&s_dpc_c, NULL, NULL);
    KfLowerIrql(old);
    settle();
    report_line("irq.dpc_order", "exact", "trace=%s", trace_str());
}

/* --- a DPC queued twice, and one taken out before it runs --- */

static volatile LONG s_dpc_runs;

static void __stdcall dpc_count(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)ctx; (void)a1; (void)a2;
    s_dpc_runs++;
}

static void dpc_twice(void)
{
    KeInitializeDpc(&s_dpc_a, dpc_count, NULL);
    s_dpc_runs = 0;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    BOOLEAN q1 = KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    BOOLEAN q2 = KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    KfLowerIrql(old);
    settle();
    LONG twice = s_dpc_runs;

    s_dpc_runs = 0;
    old = KeRaiseIrqlToDpcLevel();
    BOOLEAN q3 = KeInsertQueueDpc(&s_dpc_a, NULL, NULL);
    BOOLEAN r1 = KeRemoveQueueDpc(&s_dpc_a);
    BOOLEAN r2 = KeRemoveQueueDpc(&s_dpc_a);
    KfLowerIrql(old);
    settle();
    report_line("irq.dpc_twice_and_removed", "exact",
                "insert=%u,%u runs=%ld insert=%u remove=%u,%u runs=%ld",
                q1, q2, (long)twice, q3, r1, r2, (long)s_dpc_runs);
}

/* --- timers with a DPC: one-shot, periodic, and a cancel racing the
 * expiry --- */


static void timers(void)
{
    KeInitializeDpc(&s_dpc_a, dpc_count, NULL);
    KeInitializeTimerEx(&s_timer, NotificationTimer);

    s_dpc_runs = 0;
    LARGE_INTEGER due = {.QuadPart = -20 * 10000};
    BOOLEAN set1 = KeSetTimer(&s_timer, due, &s_dpc_a);
    BOOLEAN set2 = KeSetTimer(&s_timer, due, &s_dpc_a);     /* re-set while set */
    Sleep(100);
    LONG oneshot = s_dpc_runs;
    report_line("irq.timer_oneshot", "exact", "set=%u,%u runs=%ld",
                set1, set2, (long)oneshot);

    s_dpc_runs = 0;
    due.QuadPart = -10 * 10000;
    DWORD t0 = KeTickCount;
    KeSetTimerEx(&s_timer, due, 10, &s_dpc_a);
    while (KeTickCount - t0 < 500)
        Sleep(10);
    BOOLEAN cancel = KeCancelTimer(&s_timer);
    LONG periodic = s_dpc_runs;
    Sleep(50);
    LONG after = s_dpc_runs - periodic;
    report_line("irq.timer_periodic", "measured", "runs_in_500_ticks=%ld", (long)periodic);
    report_line("irq.timer_cancel", "exact", "cancel=%u runs_after=%ld",
                cancel, (long)after);

    /* Cancel races the expiry: a cancel that says the timer was still set
     * must mean its DPC never runs. */
    LONG bad = 0, cancelled = 0;
    for (int i = 0; i < 200; i++) {
        s_dpc_runs = 0;
        due.QuadPart = -10000;      /* 1 ms */
        KeSetTimer(&s_timer, due, &s_dpc_a);
        for (volatile int spin = 0; spin < (i % 20) * 2000; spin++)
            ;
        BOOLEAN c = KeCancelTimer(&s_timer);
        Sleep(3);
        if (c) {
            cancelled++;
            if (s_dpc_runs)
                bad++;
        }
    }
    report_line("irq.timer_cancel_race", "invariant", "%s late_runs=%ld cancelled=%ld",
                bad ? "FAIL" : "ok", (long)bad, (long)cancelled);
}

/* --- routine, DPC, event, thread once per vertical blank --- */

static KDPC s_chain_dpc;
static KEVENT s_chain_ev;
static volatile LONG s_c_isr, s_c_dpc, s_c_thread, s_c_ahead, s_c_stop;

static void __stdcall chain_dpc(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)ctx; (void)a1; (void)a2;
    s_c_dpc++;
    KeSetEvent(&s_chain_ev, 0, FALSE);
}

static void chain_isr(void)
{
    s_c_isr++;
    KeInsertQueueDpc(&s_chain_dpc, NULL, NULL);
}

static DWORD __stdcall chain_thread(void *arg)
{
    (void)arg;
    while (!s_c_stop) {
        KeWaitForSingleObject(&s_chain_ev, Executive, KernelMode, FALSE, NULL);
        if (s_c_stop)
            break;
        s_c_thread++;
        if (s_c_thread > s_c_dpc)
            s_c_ahead++;
        g_progress[0] = s_c_thread;
    }
    return 0;
}

static void chain(void)
{
    const char *name = "irq.chain";
    s_c_isr = s_c_dpc = s_c_thread = s_c_ahead = s_c_stop = 0;
    KeInitializeDpc(&s_chain_dpc, chain_dpc, NULL);
    KeInitializeEvent(&s_chain_ev, SynchronizationEvent, FALSE);
    case_begin(name, 1);
    HANDLE t = spawn(chain_thread, NULL, 2, 0);
    s_isr_hook = chain_isr;
    int came = wait_vblanks(120, 4000);
    s_isr_hook = NULL;
    settle();
    LONG isr = s_c_isr, dpc = s_c_dpc, thr = s_c_thread;
    s_c_stop = 1;
    KeSetEvent(&s_chain_ev, 0, FALSE);
    join_for(t, 2000);
    case_end();
    int ok = came && isr == dpc && dpc == thr && !s_c_ahead;
    report_line(name, "invariant", "%s isr=%ld dpc=%ld thread=%ld ahead=%ld",
                ok ? "ok" : "FAIL", (long)isr, (long)dpc, (long)thr,
                (long)s_c_ahead);
}

/* --- a loop with no kernel call waiting for a word the routine sets --- */

static void isr_wait_loop(void)
{
    LONG c0 = s_isr_count;
    DWORD t0 = KeTickCount;
    while (s_isr_count - c0 < 3 && KeTickCount - t0 < 3000)
        ;
    report_line("irq.spin_for_isr", "exact", "ended=%s",
                s_isr_count - c0 >= 3 ? "yes" : "no");
}

/* --- levels against each other: a raise to the routine's own level holds
 * it off, one level below does not; the clock, above the routine's level,
 * ticks inside it; a DPC queued at a device level or inside the routine
 * waits for the level to drop below DISPATCH_LEVEL. The raised waits spin
 * on the tick count, since nothing may wait above DISPATCH_LEVEL. --- */

/* Routines run while raised; *at_lower, the ones that ran inside the lower
 * itself (a held-off line is taken there). */
static LONG raised_vblanks(KIRQL level, DWORD ticks, LONG *at_lower)
{
    KIRQL old = KfRaiseIrql(level);
    LONG c0 = s_isr_count;
    DWORD t0 = KeTickCount;
    while (KeTickCount - t0 < ticks)
        ;
    LONG c1 = s_isr_count;
    KfLowerIrql(old);
    *at_lower = s_isr_count - c1;
    return c1 - c0;
}

static volatile LONG s_clock_ticks = -1;

static void isr_spins(void)
{
    /* 5 ms by the performance counter, which the clock does not drive. */
    LARGE_INTEGER f, t0, t;
    DWORD k0 = KeTickCount;
    f.QuadPart = KeQueryPerformanceFrequency();
    t0.QuadPart = KeQueryPerformanceCounter();
    do
        t.QuadPart = KeQueryPerformanceCounter();
    while (t.QuadPart - t0.QuadPart < f.QuadPart / 200);
    s_clock_ticks = (LONG)(KeTickCount - k0);
    s_isr_hook = NULL;
}

static volatile LONG s_dpc_in_isr_irql = -1;

static void __stdcall dpc_trace_irql(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)a1; (void)a2;
    s_dpc_in_isr_irql = KeGetCurrentIrql();
    trace((char)(intptr_t)ctx);
}

static void isr_queues_then_returns(void)
{
    s_isr_hook = NULL;
    trace('i');
    KeInsertQueueDpc(&s_dpc_c, NULL, NULL);
    trace('r');
}

static void nesting(void)
{
    LONG own_lower, below_lower;
    LONG own = raised_vblanks(s_vbl_irql, 100, &own_lower);
    LONG below = raised_vblanks((KIRQL)(s_vbl_irql - 1), 100, &below_lower);
    (void)below_lower;
    report_line("irq.raise_masks", "exact", "at_own=%ld at_lower=%ld below=%s",
                (long)own, (long)own_lower, below > 0 ? "yes" : "no");

    s_clock_ticks = -1;
    s_isr_hook = isr_spins;
    wait_vblanks(2, 500);
    s_isr_hook = NULL;
    report_line("irq.clock_in_isr", "exact", "ticks_in_5ms=%s",
                s_clock_ticks < 0 ? "none_ran" : s_clock_ticks >= 3 ? "yes" : "no");

    /* 'i' the routine before the insert, 'r' after it, 'd' the DPC. */
    KeInitializeDpc(&s_dpc_c, dpc_trace_irql, (PVOID)(intptr_t)'d');
    trace_reset();
    s_dpc_in_isr_irql = -1;
    s_isr_hook = isr_queues_then_returns;
    wait_vblanks(2, 500);
    s_isr_hook = NULL;
    settle();
    report_line("irq.dpc_after_isr", "exact", "trace=%s dpc_irql=%ld",
                trace_str(), (long)s_dpc_in_isr_irql);

    /* 'a' after the insert at the routine's level, 'b' after the lower to
     * DISPATCH_LEVEL, 'c' after the lower to where the thread started. */
    trace_reset();
    KIRQL old = KfRaiseIrql(s_vbl_irql);
    KeInsertQueueDpc(&s_dpc_c, NULL, NULL);
    trace('a');
    KfLowerIrql(DISPATCH_LEVEL);
    trace('b');
    KfLowerIrql(old);
    trace('c');
    settle();
    report_line("irq.dpc_from_device_level", "exact", "trace=%s", trace_str());
}

/* --- data the routine also writes: cli/sti, pushfd/cli/popfd nested,
 * KeSynchronizeExecution. The thread's increment is a slow read-modify-
 * write, so a routine that runs inside it loses an update. --- */

static volatile LONG s_shared, s_isr_adds, s_thread_adds;

static void isr_adds(void)
{
    s_shared++;
    s_isr_adds++;
}

static void slow_add(void)
{
    LONG v = s_shared;
    for (volatile int i = 0; i < 200; i++)
        ;
    s_shared = v + 1;
    s_thread_adds++;
}

static uint32_t eflags(void)
{
    uint32_t f;
    __asm__ volatile("pushfl; popl %0" : "=r"(f));
    return f;
}

static BOOLEAN __stdcall sync_add(PVOID ctx)
{
    (void)ctx;
    slow_add();
    return TRUE;
}

static void shared_with_isr(int how)
{
    static const char *const NAME[3] = {"irq.cli_sti", "irq.pushfd_cli_popfd",
                                        "irq.synchronize_execution"};
    s_shared = s_isr_adds = s_thread_adds = 0;
    s_isr_hook = isr_adds;
    LONG c0 = s_isr_count;
    DWORD t0 = KeTickCount;
    while (s_isr_count - c0 < 60 && KeTickCount - t0 < 3000) {
        if (how == 0) {
            __asm__ volatile("cli");
            slow_add();
            __asm__ volatile("sti");
        } else if (how == 1) {
            __asm__ volatile("pushfl; cli");
            __asm__ volatile("pushfl; cli");
            slow_add();
            __asm__ volatile("popfl");
            __asm__ volatile("popfl");
        } else {
            KeSynchronizeExecution(&s_int, sync_add, NULL);
        }
    }
    s_isr_hook = NULL;
    settle();
    LONG want = s_isr_adds + s_thread_adds;
    report_line(NAME[how], "invariant", "%s shared=%ld want=%ld isr_adds=%ld",
                s_shared == want && s_isr_adds ? "ok" : "FAIL", (long)s_shared,
                (long)want, (long)s_isr_adds);
}

static void flag_restore(void)
{
    uint32_t f0 = eflags(), f1, f2, f3;
    __asm__ volatile("pushfl; cli");
    __asm__ volatile("pushfl; cli");
    f1 = eflags();
    __asm__ volatile("popfl");
    f2 = eflags();
    __asm__ volatile("popfl");
    f3 = eflags();
    report_line("irq.interrupt_flag", "exact", "start=%lu inner=%lu after_inner=%lu after_outer=%lu",
                (unsigned long)(f0 >> 9 & 1), (unsigned long)(f1 >> 9 & 1),
                (unsigned long)(f2 >> 9 & 1), (unsigned long)(f3 >> 9 & 1));
}

/* --- a list shared by a thread at DISPATCH_LEVEL and a DPC, both rotating
 * it; and one pushed lock-free by a thread at DISPATCH_LEVEL and emptied by
 * the routine --- */

#define LIST_N 16

static LIST_ENTRY s_list;
static LIST_ENTRY s_nodes[LIST_N];
static volatile LONG s_list_bad, s_list_dpcs;

static void rotate_and_check(void)
{
    PLIST_ENTRY e = RemoveHeadList(&s_list);
    for (volatile int i = 0; i < 50; i++)
        ;
    InsertTailList(&s_list, e);
    int n = 0;
    for (PLIST_ENTRY p = s_list.Flink; p != &s_list && n <= LIST_N; p = p->Flink, n++)
        if (p->Flink->Blink != p)
            s_list_bad++;
    if (n != LIST_N)
        s_list_bad++;
}

static void __stdcall list_dpc(PKDPC d, PVOID ctx, PVOID a1, PVOID a2)
{
    (void)d; (void)ctx; (void)a1; (void)a2;
    s_list_dpcs++;
    rotate_and_check();
}

static void dispatch_list(void)
{
    InitializeListHead(&s_list);
    for (int i = 0; i < LIST_N; i++)
        InsertTailList(&s_list, &s_nodes[i]);
    s_list_bad = s_list_dpcs = 0;
    KeInitializeDpc(&s_dpc_a, list_dpc, NULL);
    KeInitializeTimerEx(&s_timer, NotificationTimer);
    LARGE_INTEGER due = {.QuadPart = -10000};
    KeSetTimerEx(&s_timer, due, 1, &s_dpc_a);
    DWORD t0 = KeTickCount;
    while (KeTickCount - t0 < 500) {
        KIRQL old = KeRaiseIrqlToDpcLevel();
        rotate_and_check();
        KfLowerIrql(old);
    }
    KeCancelTimer(&s_timer);
    settle();
    report_line("irq.dispatch_list", "invariant", "%s broken=%ld dpcs=%ld",
                !s_list_bad && s_list_dpcs ? "ok" : "FAIL", (long)s_list_bad,
                (long)s_list_dpcs);
}

typedef struct node { struct node *next; } node_t;

#define PUSH_NODES 4096

static node_t s_push_nodes[PUSH_NODES];
static node_t *volatile s_push_head;
static volatile LONG s_popped;

static void isr_pops(void)
{
    node_t *n = __atomic_exchange_n(&s_push_head, NULL, __ATOMIC_SEQ_CST);
    for (; n; n = n->next)
        s_popped++;
}

static void isr_list(void)
{
    s_push_head = NULL;
    s_popped = 0;
    s_isr_hook = isr_pops;
    LONG pushed = 0;
    LONG c0 = s_isr_count;
    DWORD t0 = KeTickCount;
    while (s_isr_count - c0 < 60 && KeTickCount - t0 < 3000) {
        KIRQL old = KeRaiseIrqlToDpcLevel();
        for (int i = 0; i < 64; i++) {
            node_t *n = &s_push_nodes[pushed % PUSH_NODES];
            node_t *h = s_push_head;
            do
                n->next = h;
            while (!__atomic_compare_exchange_n(&s_push_head, &h, n, 0,
                                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
            pushed++;
        }
        KfLowerIrql(old);
        while (s_push_head && KeTickCount - t0 < 3000)
            Sleep(1);               /* let the routine empty it */
    }
    wait_vblanks(2, 500);
    s_isr_hook = NULL;
    report_line("irq.isr_list", "invariant", "%s pushed=%ld popped=%ld",
                pushed == s_popped && pushed ? "ok" : "FAIL", (long)pushed,
                (long)s_popped);
}

void cases_irq(void)
{
    connect();
    if (!s_connected)
        return;
    if (!wait_vblanks(5, 1000)) {
        report_line("irq.vblank", "invariant", "FAIL no vertical blank in 1000 ticks");
        return;
    }
    delivered();
    dpc_where();
    dpc_twice();
    timers();
    chain();
    isr_wait_loop();
    shared_with_isr(0);
    shared_with_isr(2);
    dispatch_list();
    isr_list();
    nesting();
    /* Last: pushfd/cli/popfd. The runtime's popfd does not restore the flag
     * cli took (README.md), and nothing after this would get an interrupt. */
    flag_restore();
    shared_with_isr(1);
    report_line("irq.after_popfd", "exact", "vblank_within_500_ticks=%s",
                wait_vblanks(2, 500) ? "yes" : "no");
    /* Gives the interrupts back for the cases after this group: the flag is
     * already set on the console, so this changes nothing there. */
    __asm__ volatile("sti");
}

volatile LONG *irq_vblank_counter(void)
{
    return s_connected ? &s_isr_count : NULL;
}

/*
 * ISRs and DPCs that stop the guest threads (kernel_hal.c,
 * RECOMP_IRQ_EXCLUSIVE; docs/technical/interrupt-exclusivity.md).
 *
 * The console's one CPU freezes every thread while an interrupt routine
 * runs, and XDK code builds on it. The reduced form of one such protocol
 * (D3D's patch list): a thread chains a record with a cmpxchg from 0 and
 * plants no interrupt of its own, trusting the pending routine to find it;
 * the routine reads the link and clears it with two plain moves. With the
 * thread running beside the routine, a cmpxchg between the two moves is a
 * record nobody handles.
 *  - without the switch, records are lost (the bug, recorded);
 *  - with it, none are, over a few seconds of routines as ISRs and as DPCs,
 *    and the thread both parks and gets on;
 *  - a thread with interrupts off (xbox_GuestInterruptsOff) is not stopped:
 *    the routine waits for its sti;
 *  - a thread that reaches no safe point: the routine waits
 *    RECOMP_IRQ_EXCLUSIVE_MS, then runs beside it;
 *  - with the guest CPU (RECOMP_GUEST_LOCK=1), a DPC that takes it ends,
 *    while the thread that held it stays parked (a watchdog fails the test
 *    instead of hanging it);
 *  - after more threads have started and ended than the table holds, a new
 *    one is still stopped;
 *  - the trace: a cli taken across a host call runs beside a routine that
 *    started during the call (recorded), and the trace names it.
 */
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "platform/host_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_setenv(const char *name, const char *v)
{
#ifdef _WIN32
    _putenv_s(name, v ? v : "");
#else
    if (v)
        setenv(name, v, 1);
    else
        unsetenv(name);
#endif
}

/* Provided by the generated title; nothing here calls a guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

extern RECOMP_TLS uint32_t g_esp;
extern ptrdiff_t g_xbox_mem_offset;

#define MS 1000000ull

static int failures;

static void check(int ok, const char *what)
{
    printf("  %-66s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok) failures++;
}

static void set_env(const char *name, const char *v)
{
    test_setenv(name, v);
    xbox_IrqReloadConfig();
}

/* What lifted code does at a loop back edge (RECOMP_BACK_EDGE). */
static void back_edge(void)
{
    if (g_xbox_guest_cpu_preempt)
        xbox_GuestCpuPreempt(0x1000u);
}

/* ── The protocol ─────────────────────────────────────────────────── */

static volatile LONG s_link;            /* 0: open; n: record n chained */
static volatile LONG s_chained, s_consumed, s_done;

static void routine(void)
{
    LONG x = s_link;                    /* mov eax, [link] */
    int i;

    for (i = 0; i < 64; i++)            /* the routine's work between */
        YieldProcessor();
    s_link = 0;                         /* mov [link], ... */
    if (x)
        s_consumed++;
}

/* A guest thread chaining records as fast as the routine takes them. */
static DWORD WINAPI chainer_main(LPVOID p)
{
    LONG i;

    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    for (i = 1; !s_done; i++) {
        back_edge();
        if (InterlockedCompareExchange(&s_link, i, 0) == 0) {
            InterlockedIncrement(&s_chained);
            while (s_link == i && !s_done)
                back_edge();
        }
    }
    xbox_GuestStateEnded();
    return 0;
}

/* One routine as a device model delivers an ISR (holding the gate it found
 * free) or as the timer thread drains a DPC (the bracket takes the gate). */
static void deliver(int isr, void (*fn)(void))
{
    int irql;

    if (isr) {
        if (!xbox_DispatchGateTryEnter())
            return;
        irql = xbox_IrqlEnterInterrupt(16);
        fn();
        xbox_IrqlLeaveInterrupt(irql);
        xbox_DispatchGateLeave();
    } else {
        irql = xbox_IrqlEnterInterrupt(DISPATCH_LEVEL);
        fn();
        xbox_IrqlLeaveInterrupt(irql);
    }
}

typedef struct { uint64_t ns; long runs; } Deliverer;

static DWORD WINAPI deliverer_main(LPVOID p)
{
    Deliverer *d = (Deliverer *)p;
    uint64_t end = xbox_HostNowNs() + d->ns;
    int i;

    g_fs_base = 0;
    g_esp = XBOX_WORKER_STACK_TOP(0);
    while (xbox_HostNowNs() < end) {
        deliver(d->runs & 1, routine);
        d->runs++;
        for (i = 0; i < 200; i++)       /* the thread's time between */
            YieldProcessor();
    }
    return 0;
}

static long race(uint64_t ns, long *runs)
{
    Deliverer d = { ns, 0 };
    HANDLE t, r;

    s_link = 0;
    s_chained = s_consumed = s_done = 0;
    t = CreateThread(NULL, 0, chainer_main, NULL, 0, NULL);
    r = CreateThread(NULL, 0, deliverer_main, &d, 0, NULL);
    WaitForSingleObject(r, INFINITE);
    s_done = 1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    CloseHandle(r);
    /* The last record may still be waiting for a routine. */
    if (s_link)
        s_consumed++;
    *runs = d.runs;
    return (long)(s_chained - s_consumed);
}

/* ── A thread with interrupts off ─────────────────────────────────── */

static volatile LONG s_in_cli, s_cli_ready, s_saw_cli, s_spinning, s_saw_spin;

static DWORD WINAPI cli_main(LPVOID p)
{
    uint64_t end;

    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    xbox_GuestInterruptsOff();
    s_in_cli = 1;
    s_cli_ready = 1;
    end = xbox_HostNowNs() + 30 * MS;
    while (xbox_HostNowNs() < end)
        back_edge();                    /* it does not park here */
    s_in_cli = 0;
    xbox_GuestInterruptsOn();
    while (!s_done)
        back_edge();
    xbox_GuestStateEnded();
    return 0;
}

static void cli_routine(void)
{
    s_saw_cli = s_in_cli;
}

/* A loop with no back edge: a host poll, or code lifted without them. */
static DWORD WINAPI spinner_main(LPVOID p)
{
    uint64_t end;

    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    s_spinning = 1;
    end = xbox_HostNowNs() + 200 * MS;
    while (xbox_HostNowNs() < end && !s_done)
        YieldProcessor();
    s_spinning = 0;
    xbox_GuestStateEnded();
    return 0;
}

static void spin_routine(void)
{
    s_saw_spin = s_spinning;
}

static void stopped_or_waited(void)
{
    HANDLE t;
    uint64_t t0;
    double ms;

    set_env("RECOMP_IRQ_EXCLUSIVE_MS", "500");
    s_done = s_cli_ready = 0;
    t = CreateThread(NULL, 0, cli_main, NULL, 0, NULL);
    while (!s_cli_ready)
        SwitchToThread();
    t0 = xbox_HostNowNs();
    deliver(0, cli_routine);
    ms = (double)(xbox_HostNowNs() - t0) / 1e6;
    s_done = 1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check(!s_saw_cli && ms >= 10.0,
          "interrupts off: the routine waits for the sti");

    set_env("RECOMP_IRQ_EXCLUSIVE_MS", "10");
    s_done = 0;
    s_spinning = 0;
    t = CreateThread(NULL, 0, spinner_main, NULL, 0, NULL);
    while (!s_spinning)
        SwitchToThread();
    t0 = xbox_HostNowNs();
    deliver(1, spin_routine);
    ms = (double)(xbox_HostNowNs() - t0) / 1e6;
    s_done = 1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check(s_saw_spin && ms >= 9.0 && ms < 150.0,
          "no safe point: the routine runs beside it after the wait");
    set_env("RECOMP_IRQ_EXCLUSIVE_MS", NULL);
}

/* ── With the guest CPU (RECOMP_GUEST_LOCK=1) ─────────────────────────
 *
 * A DPC that drains on a guest thread at its raise and calls
 * KeSynchronizeExecution: the bridge (kernel_bridge.c) enters the gate,
 * then takes the guest CPU for the routine (xbox_GuestCpuEnterCallback),
 * since it runs on a guest thread inside a kernel call that let the CPU
 * go. Meanwhile the other guest thread holds the CPU and loops on back
 * edges, so the stop parks it there. */

static volatile LONG s_holder_tid, s_holder_iters, s_sync_ran;
static volatile LONG s_iters_at_start, s_iters_at_end;

static DWORD WINAPI holder_main(LPVOID p)
{
    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    xbox_GuestCpuJoin();
    InterlockedExchange(&s_holder_tid, (LONG)GetCurrentThreadId());
    while (!s_done) {
        back_edge();
        InterlockedIncrement(&s_holder_iters);
    }
    xbox_GuestCpuPart();
    xbox_GuestStateEnded();
    return 0;
}

/* The DPC's routine: KeSynchronizeExecution's gate, then the CPU. */
static void sync_dpc(void)
{
    int took;

    s_iters_at_start = s_holder_iters;
    xbox_DispatchGateEnter();
    took = xbox_GuestCpuEnterCallback();
    s_sync_ran = 1;
    xbox_GuestCpuLeaveCallback(took);
    xbox_DispatchGateLeave();
    s_iters_at_end = s_holder_iters;
}

static DWORD WINAPI raiser_main(LPVOID p)
{
    int held;

    (void)p;
    g_fs_base = 0;
    g_esp = XBOX_WORKER_STACK_TOP(1);
    xbox_DpcMarkGuestThread();
    xbox_GuestCpuJoin();                /* the holder hands over at a back edge */
    /* A kernel call that does not block (KfRaiseIrql, 160): the thunk lets
     * the CPU go and brackets the call. */
    held = xbox_GuestCpuRelease(XBOX_GUEST_CPU_KERNEL, 160);
    xbox_GuestStateKernelEnter();
    while ((LONG)xbox_GuestCpuOwner() != s_holder_tid)
        SwitchToThread();               /* the holder has it back */
    deliver(0, sync_dpc);               /* the DPC drained at the raise */
    xbox_GuestStateKernelLeave();
    if (held)
        xbox_GuestCpuAcquire();
    xbox_GuestCpuPart();
    xbox_GuestStateEnded();
    return 0;
}

static void with_guest_cpu(void)
{
    HANDLE h, r;
    DWORD w;

    set_env("RECOMP_GUEST_LOCK", "1");
    xbox_GuestCpuReloadConfig();
    s_done = s_holder_tid = s_holder_iters = s_sync_ran = 0;
    h = CreateThread(NULL, 0, holder_main, NULL, 0, NULL);
    while (!s_holder_tid)
        SwitchToThread();
    r = CreateThread(NULL, 0, raiser_main, NULL, 0, NULL);
    w = WaitForSingleObject(r, 5000);
    if (w != WAIT_OBJECT_0) {
        /* The two threads wait on each other for good: no way back. */
        check(0, "guest CPU: a DPC that takes the CPU ends (hung 5 s)");
        printf("FAILED\n");
        fflush(stdout);
        ExitProcess(1);
    }
    check(s_sync_ran, "guest CPU: a DPC that takes the CPU ends");
    check(s_iters_at_start == s_iters_at_end,
          "guest CPU: the CPU holder stayed stopped for the routine");
    s_done = 1;
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    CloseHandle(r);
    set_env("RECOMP_GUEST_LOCK", NULL);
    xbox_GuestCpuReloadConfig();
}

/* ── Many threads over a run ──────────────────────────────────────────
 *
 * A title that starts a worker per level load and lets it end: each takes
 * a slot and gives it up at its end. Past the table's size of threads
 * ever started, a new thread must still be stopped. */

static DWORD WINAPI short_worker_main(LPVOID p)
{
    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    xbox_GuestStateEnded();
    return 0;
}

static void many_threads(void)
{
    long lost, runs;
    int i;

    for (i = 0; i < 80; i++) {
        HANDLE t = CreateThread(NULL, 0, short_worker_main, NULL, 0, NULL);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
    lost = race(2000 * MS, &runs);
    printf("    after 80 ended threads: %ld routines, %ld chained, %ld lost\n",
           runs, (long)s_chained, lost);
    check(lost == 0, "80 threads ended: a new one is still stopped");
}

/* ── The trace: a cli taken across a host call ────────────────────────
 *
 * A title's cli that waits on a host lock (interrupts off, then the wait
 * bracketed as a host call): while it waits, a routine counts the thread
 * as stopped and starts. Back from the call with interrupts still off, the
 * thread may not park, so it runs beside the routine. On the console the
 * routine could not have started inside the cli. Recorded, and the trace
 * must name it: seen at the routine's end, path host call, reason cli. */

static volatile LONG s_hc_ready, s_hc_leave, s_hc_running, s_hc_done;
static volatile LONG s_hc_beside;

static DWORD WINAPI cli_hostcall_main(LPVOID p)
{
    (void)p;
    g_fs_base = 0;
    xbox_DpcMarkGuestThread();
    xbox_GuestInterruptsOff();
    xbox_GuestHostCallEnter();          /* waiting on the title's lock */
    s_hc_ready = 1;
    while (!s_hc_leave)
        SwitchToThread();
    xbox_GuestHostCallLeave();
    s_hc_running = 1;
    while (!s_hc_done)
        back_edge();
    xbox_GuestInterruptsOn();
    xbox_GuestStateEnded();
    return 0;
}

static void hostcall_routine(void)
{
    uint64_t end = xbox_HostNowNs() + 1000 * MS;

    s_hc_leave = 1;                     /* the lock is free now */
    while (!s_hc_running && xbox_HostNowNs() < end)
        SwitchToThread();
    s_hc_beside = s_hc_running;
}

static void trace_cli_hostcall(void)
{
    HANDLE t;
    long before = xbox_IrqTraceBeside(1, 2, 1);

    s_hc_ready = s_hc_leave = s_hc_running = s_hc_done = 0;
    t = CreateThread(NULL, 0, cli_hostcall_main, NULL, 0, NULL);
    while (!s_hc_ready)
        SwitchToThread();
    deliver(0, hostcall_routine);
    s_hc_done = 1;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check(s_hc_beside,
          "cli across a host call: back from it, it runs beside (recorded)");
    check(xbox_IrqTraceBeside(1, 2, 1) == before + 1,
          "trace: seen at the routine's end, by host call, under cli");
}

int main(void)
{
    long lost, runs;

    g_fs_base = 0;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)calloc(
        XBOX_WORKER_STACK_COUNT, XBOX_WORKER_STACK_SIZE)
        - (ptrdiff_t)XBOX_WORKER_STACK_BASE;

    printf("irq_exclusive:\n");
    set_env("RECOMP_DISPATCH_GATE", "1");
    check(!xbox_IrqExclusiveOn(), "off by default");
    set_env("RECOMP_IRQ_EXCLUSIVE", "1");
    set_env("RECOMP_DISPATCH_GATE", "0");
    check(!xbox_IrqExclusiveOn(), "needs the gate");
    set_env("RECOMP_DISPATCH_GATE", "1");
    set_env("RECOMP_IRQ_EXCLUSIVE", "0");

    lost = race(2000 * MS, &runs);
    printf("    off: %ld routines, %ld records chained, %ld lost\n",
           runs, (long)s_chained, lost);
    check(lost > 0, "without the switch, records are lost");

    set_env("RECOMP_IRQ_EXCLUSIVE", "1");
    check(xbox_IrqExclusiveOn(), "RECOMP_IRQ_EXCLUSIVE=1 with the gate: on");
    lost = race(3000 * MS, &runs);
    printf("    on:  %ld routines, %ld records chained, %ld lost\n",
           runs, (long)s_chained, lost);
    check(lost == 0, "with it, none");
    check(s_chained > runs / 20, "and the thread gets on between routines");
    stopped_or_waited();
    with_guest_cpu();
    many_threads();
    trace_cli_hostcall();
    xbox_IrqRoutineReport();            /* opens the window */
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}

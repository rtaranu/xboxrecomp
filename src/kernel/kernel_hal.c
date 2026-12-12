/*
 * kernel_hal.c - Hardware Abstraction Layer
 *
 * Implements IRQL simulation, performance counters, system time,
 * processor stalls, bug checks, floating point state, and hardware stubs.
 *
 * The Xbox HAL provides low-level hardware access that doesn't exist on
 * a standard Windows PC. Most of these functions are either:
 *   - Directly mappable (perf counters, system time)
 *   - Simulated (IRQL tracking via TLS)
 *   - Stubbed (PCI access, SMC, interrupts)
 */

#include "kernel.h"
#include "kernel_missing.h"
#include "xbox_memory_layout.h"   /* RECOMP_TLS, g_fs_base */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/host_time.h"
#include "apu/apu_stats.h"
#if defined(_WIN32)
#include <intrin.h>
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#pragma intrinsic(_ReturnAddress)
#define IRQL_CALLER() _ReturnAddress()
#else
#define IRQL_CALLER() __builtin_return_address(0)
#endif

/* ============================================================================
 * IRQL Simulation
 *
 * Xbox uses IRQL (Interrupt Request Level) for synchronization:
 *   PASSIVE_LEVEL (0) - normal thread execution
 *   APC_LEVEL (1) - APC delivery
 *   DISPATCH_LEVEL (2) - scheduler/DPC level, no page faults allowed
 *
 * On Windows, we simulate IRQL with a thread-local variable. Raising to
 * DISPATCH_LEVEL doesn't actually prevent preemption, but the tracking
 * allows code that checks IRQL to function correctly.
 * ============================================================================ */

static XBOX_THREAD_LOCAL KIRQL g_current_irql = PASSIVE_LEVEL;

/* The current IRQL, where guest code reads it: KPCR.Irql, fs:[0x24].
 *
 * The XDK does not always ask the kernel. DirectSound's lock
 * (sub_002F4175 in Burnout 3) reads fs:[0x24] directly and skips its
 * critical section at raised IRQL, because a DPC must never block. Nothing
 * wrote that byte, so it read 0 everywhere: DirectSound's DPC took the
 * critical section, blocked against the thread that held it, and the title
 * froze with IRQL raised on the blocked thread. Every change of
 * g_current_irql is published here. */
extern RECOMP_TLS uint32_t g_fs_base;
/* The offset lifted code adds to every guest address; host code that reads
 * guest memory on its behalf uses the same one. */
extern ptrdiff_t g_xbox_mem_offset;

static void irql_publish(void)
{
    if (g_fs_base)
        *(volatile uint8_t *)((uintptr_t)g_xbox_mem_offset + g_fs_base
                              + 0x24) = (uint8_t)g_current_irql;
    /* The holder's level is the CPU's. */
    xbox_CpuIrql((int)g_current_irql);
}

/* How many threads are holding IRQL at or above DISPATCH_LEVEL.
 *
 * The level itself is per-thread, which is right for a guest that asks "what
 * is my IRQL". It is wrong for the question a device model has to answer:
 * raising IRQL on hardware masks the interrupt for the whole processor, and
 * the title raises it precisely to keep an ISR out of structures it is in the
 * middle of editing. With the level thread-local, a controller thread sees
 * PASSIVE_LEVEL, calls the ISR anyway, and the two race over exactly the
 * state the guest was protecting -- which surfaces as an intermittent fault
 * on a garbage pointer, far from the code that dropped it.
 *
 * A count rather than a flag, because several threads can be raised at once
 * and the last one out is what lets interrupts in again. */
static volatile LONG g_irql_raised_count = 0;

/* The raw depth, for callers that want to report it. A count that only ever
 * grows is a leak somewhere in the raise/lower pairs, and the number says so
 * where a yes/no cannot. */
int xbox_IrqlRaisedCount(void)
{
    return (int)InterlockedCompareExchange(&g_irql_raised_count, 0, 0);
}

static int  s_trace = -1;
static volatile LONG s_traced = 0;

/* Every crossing of the DISPATCH boundary, ever.
 *
 * The depth on its own cannot tell a leaked raise from a guest that is
 * genuinely sitting there: both read non-zero for as long as you look. A
 * count that stops moving says the first; one that races says the second.
 * That distinction is the whole difference between "the title is busy" and
 * "no device will ever get an interrupt again". */
static volatile LONG s_transitions = 0;

int xbox_IrqlTransitions(void)
{
    return (int)InterlockedCompareExchange(&s_transitions, 0, 0);
}

/* Which threads are holding the boundary up, and where they raised.
 *
 * A depth that stops changing has to be attributed to code, and the raise
 * that did it happened seconds earlier on a thread that has since gone
 * quiet -- there is nothing left to look at by the time anyone notices.
 * Keeping the caller's address per raised thread turns the number into a
 * name: these are host addresses inside the recompiled image, so nm resolves
 * them to the generated function, which is the guest function. */
#define IRQL_HOLDERS 8
static struct {
    volatile LONG tid;
    void *ra;
    uint32_t guest_ra, guest_esp;   /* the host ra only ever names the bridge */
} s_holders[IRQL_HOLDERS];
extern RECOMP_TLS uint32_t g_esp;

static void irql_holder_add(void *ra)
{
    LONG me = (LONG)GetCurrentThreadId();
    int i;

    for (i = 0; i < IRQL_HOLDERS; i++)
        if (InterlockedCompareExchange(&s_holders[i].tid, me, 0) == 0) {
            s_holders[i].ra = ra;
            s_holders[i].guest_esp = g_esp;
            s_holders[i].guest_ra = g_esp
                ? *(uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp) : 0;
            return;
        }
}

static void irql_holder_drop(void)
{
    LONG me = (LONG)GetCurrentThreadId();
    int i;

    for (i = 0; i < IRQL_HOLDERS; i++)
        if (InterlockedCompareExchange(&s_holders[i].tid, 0, me) == me)
            return;
}

void xbox_IrqlDumpHolders(void)
{
    int i;

    fprintf(stderr, "  [IRQLHOLD] depth=%d transitions=%d, raised threads:\n",
            xbox_IrqlRaisedCount(), xbox_IrqlTransitions());
    for (i = 0; i < IRQL_HOLDERS; i++) {
        LONG t = InterlockedCompareExchange(&s_holders[i].tid, 0, 0);
        if (t)
            fprintf(stderr, "  [IRQLHOLD]   tid %lu raised from host %p, "
                    "guest ret %08X (esp %08X)\n",
                    (unsigned long)t, s_holders[i].ra,
                    s_holders[i].guest_ra, s_holders[i].guest_esp);
    }
    fflush(stderr);
}

/* Whether this thread is in g_irql_raised_count. The count moves on this
 * flag, not on the edge alone, so a thread can never be counted twice or
 * taken off a count it was never on. */
static XBOX_THREAD_LOCAL int t_irql_counted;

/* ============================================================================
 * Device interrupts on the one guest CPU
 *
 * On the console an interrupt runs on the one CPU between two instructions
 * of whatever it interrupted, and that code is frozen until it returns.
 * The device models run on their own host threads, so a model posts its
 * line to the CPU (xbox_IrqPost), and the CPU's holder
 * runs the routine on its own thread at its next safe point where the
 * line's level is above the CPU's (kernel_cpu.c).
 * ============================================================================ */

static void (*volatile s_irq_run[XBOX_IRQ_LINES])(void);
static uint64_t s_irq_post_ns[XBOX_IRQ_LINES]; /* when the line was posted */
static XBOX_THREAD_LOCAL int t_in_isr;
static void (*s_irq_post_hook)(int line);
static XBOX_THREAD_LOCAL int t_in_dpc;
static const char *const s_irq_names[XBOX_IRQ_LINES] = { "vblank", "apu", "ohci", "pgraph" };

static struct {
    volatile LONG posted[XBOX_IRQ_LINES], on_holder[XBOX_IRQ_LINES],
                  max_wait_us[XBOX_IRQ_LINES];
} s_irq;

void xbox_IrqSetHandler(int line, void (*run)(void))
{
    if (line >= 0 && line < XBOX_IRQ_LINES)
        s_irq_run[line] = run;
}

void xbox_IrqSetPostHook(void (*hook)(int line))
{
    s_irq_post_hook = hook;
}

static void irq_note_wait(int line, uint64_t posted_ns)
{
    long us = (long)((xbox_HostNowNs() - posted_ns) / 1000u);
    LONG cur;

    while (us > (cur = s_irq.max_wait_us[line]))
        if (InterlockedCompareExchange(&s_irq.max_wait_us[line], us, cur) == cur)
            break;
}

/* The holder's recompiled register state. A safe point at a thunk sits
 * before the bridge reads its arguments, so everything the generated code
 * keeps in these across a call is put back. g_fs_base stays: the
 * routine runs on the holder's TIB, as on the console's one CPU (a device
 * model's thread as holder: see irq_release_point). */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp;
extern RECOMP_TLS uint32_t g_seh_ebp, g_eflags;
extern RECOMP_TLS int g_df, g_fp_top, g_fp_cmp;
extern RECOMP_TLS double g_fp_stack[8];
extern RECOMP_TLS uint16_t g_fp_control_word, g_fp_cc;
extern RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3;
extern RECOMP_TLS RecompXmm g_xmm4, g_xmm5, g_xmm6, g_xmm7;
extern RECOMP_TLS RecompMmx g_mm0, g_mm1, g_mm2, g_mm3;
extern RECOMP_TLS RecompMmx g_mm4, g_mm5, g_mm6, g_mm7;

typedef struct {
    uint32_t eax, ecx, edx, ebx, esi, edi, ebp, esp, seh_ebp, eflags;
    int df, fp_top, fp_cmp;
    double fp[8];
    uint16_t fp_cw, fp_cc;
    RecompXmm xmm[8];
    RecompMmx mm[8];
} IrqRegs;

static void irq_regs_save(IrqRegs *r)
{
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->ebx = g_ebx;
    r->esi = g_esi; r->edi = g_edi; r->ebp = g_ebp; r->esp = g_esp;
    r->seh_ebp = g_seh_ebp; r->eflags = g_eflags; r->df = g_df;
    r->fp_top = g_fp_top; r->fp_cmp = g_fp_cmp;
    memcpy(r->fp, g_fp_stack, sizeof r->fp);
    r->fp_cw = g_fp_control_word; r->fp_cc = g_fp_cc;
    r->xmm[0] = g_xmm0; r->xmm[1] = g_xmm1; r->xmm[2] = g_xmm2; r->xmm[3] = g_xmm3;
    r->xmm[4] = g_xmm4; r->xmm[5] = g_xmm5; r->xmm[6] = g_xmm6; r->xmm[7] = g_xmm7;
    r->mm[0] = g_mm0; r->mm[1] = g_mm1; r->mm[2] = g_mm2; r->mm[3] = g_mm3;
    r->mm[4] = g_mm4; r->mm[5] = g_mm5; r->mm[6] = g_mm6; r->mm[7] = g_mm7;
}

static void irq_regs_restore(const IrqRegs *r)
{
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_ebx = r->ebx;
    g_esi = r->esi; g_edi = r->edi; g_ebp = r->ebp; g_esp = r->esp;
    g_seh_ebp = r->seh_ebp; g_eflags = r->eflags; g_df = r->df;
    g_fp_top = r->fp_top; g_fp_cmp = r->fp_cmp;
    memcpy(g_fp_stack, r->fp, sizeof r->fp);
    g_fp_control_word = r->fp_cw; g_fp_cc = r->fp_cc;
    g_xmm0 = r->xmm[0]; g_xmm1 = r->xmm[1]; g_xmm2 = r->xmm[2]; g_xmm3 = r->xmm[3];
    g_xmm4 = r->xmm[4]; g_xmm5 = r->xmm[5]; g_xmm6 = r->xmm[6]; g_xmm7 = r->xmm[7];
    g_mm0 = r->mm[0]; g_mm1 = r->mm[1]; g_mm2 = r->mm[2]; g_mm3 = r->mm[3];
    g_mm4 = r->mm[4]; g_mm5 = r->mm[5]; g_mm6 = r->mm[6]; g_mm7 = r->mm[7];
}

/* Run one posted line here, on the holder. 0 when no worker stack was free
 * (the caller puts the bit back). */
static int irq_run_line(int line)
{
    void (*run)(void) = s_irq_run[line];
    IrqRegs saved;
    int slot, irql, was_in_isr;

    if (!run)
        return 1;                       /* nothing to run it with: dropped */
    slot = xbox_worker_stack_alloc();
    if (slot < 0) {
        static volatile LONG said;
        if (!InterlockedExchange(&said, 1)) {
            fprintf(stderr, "  [IRQ] no worker stack for the %s interrupt on "
                    "the holder; it stays pending\n", s_irq_names[line]);
            fflush(stderr);
        }
        return 0;
    }
    irq_note_wait(line, s_irq_post_ns[line]);
    irq_regs_save(&saved);
    g_esp = XBOX_WORKER_STACK_TOP(slot);
    g_eax = g_ecx = g_edx = g_ebx = g_esi = g_edi = 0;
    was_in_isr = t_in_isr;          /* a higher line nests */
    t_in_isr = 1;
    irql = xbox_IrqlEnterInterrupt(16);
    run();
    xbox_IrqlLeaveInterrupt(irql);
    t_in_isr = was_in_isr;
    irq_regs_restore(&saved);
    xbox_worker_stack_free(slot);
    InterlockedIncrement(&s_irq.on_holder[line]);
    return 1;
}

/* ── What the CPU's holder runs (kernel_cpu.c) ── */

/* A line the scheduler handed the holder. Its post time is the wait's
 * start; with no worker stack free it is dropped, and said once. */
void xbox_IrqRunLine(int line)
{
    if (line >= 0 && line < XBOX_IRQ_LINES)
        irq_run_line(line);
}

/* The DPC queue, on this thread's stack, the registers kept as around a
 * routine: the holder may be at a kernel call's entry. */
void xbox_IrqRunDpcs(void)
{
    IrqRegs saved;
    int was = t_in_dpc;

    irq_regs_save(&saved);
    t_in_dpc = 1;
    xbox_DpcDrainHere();
    t_in_dpc = was;
    irq_regs_restore(&saved);
}

/* IF in this thread's EFLAGS image. */
int xbox_IrqIfSet(void)
{
    return (g_eflags & 0x200u) != 0;
}

/* The bus level behind each line (the device models' own numbers), for the
 * IRQL its routine runs at. */
static const uint8_t s_line_bus[XBOX_IRQ_LINES] = { 3, 5, 1, 3 };
uint32_t xbox_GetConnectedInterrupt(uint32_t level);


/* A title's cli and sti. On the console nothing runs between them but the
 * thread itself. IF is the CPU's flag: no routine and no DPC runs while it
 * is clear, and what is posted meanwhile runs at the sti. The interrupt
 * flag is one bit, so the pair does not nest: it is IF in the thread's
 * EFLAGS image, which pushfd reports and popfd restores through this pair
 * (recomp_popfd). */
void xbox_GuestInterruptsOff(void)
{
    g_eflags &= ~0x200u;
    xbox_CpuInterrupts(0);
}

void xbox_GuestInterruptsOn(void)
{
    g_eflags |= 0x200u;
    xbox_CpuInterrupts(1);              /* a safe point */
}

/* A device model's interrupt, posted to the CPU: on an idle CPU this thread
 * runs the routine now, otherwise the owner does at its next safe point. */
void xbox_IrqPost(int line)
{
    if (s_irq_post_hook)
        s_irq_post_hook(line);
    s_irq_post_ns[line] = xbox_HostNowNs();
    InterlockedIncrement(&s_irq.posted[line]);
    xbox_CpuPost(line, xbox_InterruptIrql(
                     xbox_GetConnectedInterrupt(s_line_bus[line])));
}

void xbox_IrqStatsGet(XboxIrqStats *out, int reset)
{
    int i;

#define IRQ_TAKE(f) (reset ? InterlockedExchange(&(f), 0) : (f))
    for (i = 0; i < XBOX_IRQ_LINES; i++) {
        out->posted[i] = IRQ_TAKE(s_irq.posted[i]);
        out->on_holder[i] = IRQ_TAKE(s_irq.on_holder[i]);
        out->max_wait_us[i] = IRQ_TAKE(s_irq.max_wait_us[i]);
    }
#undef IRQ_TAKE
}

void xbox_IrqReport(void)
{
    XboxIrqStats s;
    long any = 0;
    int i;

    xbox_IrqStatsGet(&s, 1);
    for (i = 0; i < XBOX_IRQ_LINES; i++)
        any |= s.posted[i] | s.on_holder[i];
    if (!any)
        return;
    fprintf(stderr, "  [IRQ] posted vbl/apu/ohci %ld/%ld/%ld, run on holder"
            " %ld/%ld/%ld, longest wait %.2f/%.2f/%.2f ms\n",
            s.posted[0], s.posted[1], s.posted[2],
            s.on_holder[0], s.on_holder[1], s.on_holder[2],
            s.max_wait_us[0] / 1000.0, s.max_wait_us[1] / 1000.0,
            s.max_wait_us[2] / 1000.0);
    fflush(stderr);
}

static void irql_track(KIRQL old_level, KIRQL new_level, void *ra)
{
    int now = (new_level >= DISPATCH_LEVEL);
    int was = (old_level >= DISPATCH_LEVEL);
    LONG d;

    if (now == was)
        return;
    t_irql_counted = now;
    d = now ? InterlockedIncrement(&g_irql_raised_count)
            : InterlockedDecrement(&g_irql_raised_count);
    InterlockedIncrement(&s_transitions);
    if (now)
        irql_holder_add(ra);
    else
        irql_holder_drop();

    /* RECOMP_IRQL_TRACE prints the first few transitions. The pairing is what
     * matters: a raise to 2 followed by a lower from 2 nets out, and a lower
     * whose old level is not the level the raise set is a calling-convention
     * bug upstream of here, not a title doing something exotic. */
    if (s_trace < 0)
        s_trace = getenv("RECOMP_IRQL_TRACE") ? 1 : 0;
    if (s_trace && InterlockedIncrement(&s_traced) <= 20) {
        fprintf(stderr, "  [IRQL] tid %lu %s %d->%d depth=%ld\n",
                (unsigned long)GetCurrentThreadId(),
                now ? "raise" : "lower", old_level, new_level, (long)d);
        fflush(stderr);
    }
}

/* Bracket a host-delivered ISR or DPC.
 *
 * The kernel's interrupt and DPC dispatchers put the processor back at the
 * interrupted IRQL when the routine returns, whatever the routine left it at.
 * The host threads that deliver interrupts and drain DPCs here had no such
 * epilogue, so a routine that returned at DISPATCH_LEVEL left its thread
 * there and the global depth at one -- and every later USB interrupt then
 * sat out the forced-delivery timeout, a pad polled twice a second.
 *
 * They also run the routine at the level it expects -- DISPATCH_LEVEL for a
 * DPC, the device level for an ISR -- and code checks: see irql_publish. */
int xbox_IrqlEnterInterrupt(int level)
{
    int saved = (int)g_current_irql;
    if (g_current_irql != (KIRQL)level) {
        irql_track(g_current_irql, (KIRQL)level, IRQL_CALLER());
        g_current_irql = (KIRQL)level;
        irql_publish();
    }
    return saved;
}

void xbox_IrqlLeaveInterrupt(int saved)
{
    if (g_current_irql != (KIRQL)saved) {
        irql_track(g_current_irql, (KIRQL)saved, IRQL_CALLER());
        g_current_irql = (KIRQL)saved;
        irql_publish();
    }
}

/* Whether this thread is at DISPATCH_LEVEL or above: while it is, no DPC
 * can run. */
int xbox_IrqlThisThreadBlocksDpcs(void)
{
    return t_irql_counted || g_current_irql >= DISPATCH_LEVEL;
}

int xbox_IrqlCurrent(void)
{
    return (int)g_current_irql;
}

/* This thread's level, then every raised thread: a level left raised shows
 * here as a level with no raise of its own to explain it. */
void xbox_IrqlReportThread(void)
{
    fprintf(stderr, "  [IRQLHOLD] tid %lu: irql %d, counted %d\n",
            (unsigned long)GetCurrentThreadId(), (int)g_current_irql,
            t_irql_counted);
    xbox_IrqlDumpHolders();
}

/*
 * KfRaiseIrql - Raises IRQL to the specified level.
 * Returns the previous IRQL. Uses __fastcall (ECX = NewIrql).
 */
KIRQL __fastcall xbox_KfRaiseIrql(KIRQL NewIrql)
{
    KIRQL old = g_current_irql;

    if (NewIrql < old) {
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL,
            "KfRaiseIrql: attempt to lower IRQL from %d to %d (use KfLowerIrql)",
            old, NewIrql);
    }

    irql_track(old, NewIrql, IRQL_CALLER());
    g_current_irql = NewIrql;
    irql_publish();
    return old;
}

/*
 * KfLowerIrql - Lowers IRQL to the specified level.
 * Uses __fastcall (ECX = NewIrql).
 */
VOID __fastcall xbox_KfLowerIrql(KIRQL NewIrql)
{
    KIRQL old;

    if (NewIrql > g_current_irql) {
        /* A lower that would raise. The title's own pairs never do this;
         * one that does is restoring a level it read from somewhere other
         * than its matching raise. It is counted as a raise, and the depth
         * stays one too high: loud, because the symptom is a device going
         * quiet much later. */
        static volatile LONG n;
        if (InterlockedIncrement(&n) <= 20) {
            fprintf(stderr, "  [IRQLBUG] tid %lu KfLowerIrql(%d) while at %d"
                    " -- counted as a raise, depth is now stuck\n",
                    (unsigned long)GetCurrentThreadId(),
                    (int)NewIrql, (int)g_current_irql);
            fflush(stderr);
        }
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL,
            "KfLowerIrql: attempt to raise IRQL from %d to %d (use KfRaiseIrql)",
            g_current_irql, NewIrql);
    }

    old = g_current_irql;
    irql_track(old, NewIrql, IRQL_CALLER());
    g_current_irql = NewIrql;
    irql_publish();
}

/*
 * KeRaiseIrqlToDpcLevel - Convenience function to raise to DISPATCH_LEVEL.
 */
KIRQL __stdcall xbox_KeRaiseIrqlToDpcLevel(void)
{
    KIRQL old = g_current_irql;

    irql_track(old, DISPATCH_LEVEL, IRQL_CALLER());
    g_current_irql = DISPATCH_LEVEL;
    irql_publish();
    return old;
}

/* ============================================================================
 * KeTickCount
 *
 * Exported as a data pointer, not a function. The console's clock interrupt
 * adds one every millisecond.
 * ============================================================================ */

volatile ULONG xbox_KeTickCount = 0;

/* The kernel's start for this title. The console's kernel starts again at
 * each launch, so KeTickCount and KeInterruptTime read a few hundred ms in
 * the title's main (kernel lab, kernel 5101: 361 ms). Here the clocks start
 * at their first read, which kernel bridge init makes before the title
 * runs; a title that launches another XBE gets a new process and a new
 * start. */
static uint64_t s_boot_ns;
static LONGLONG s_boot_counts;          /* the host counter at that start */
static INIT_ONCE s_boot_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK take_boot_time(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    LARGE_INTEGER c;
    (void)once; (void)param; (void)ctx;
    QueryPerformanceCounter(&c);
    s_boot_counts = c.QuadPart;
    s_boot_ns = xbox_HostNowNs();
    return TRUE;
}

/* Whole milliseconds since that start at host time now_ns, as the console's
 * clock interrupt counts them: KeTickCount, and KeInterruptTime in 100 ns
 * units. now_ns must be read after the start is taken. */
static uint64_t ms_since_boot_at(uint64_t now_ns)
{
    return (now_ns - s_boot_ns) / 1000000ull;
}

static uint64_t ms_since_boot(void)
{
    InitOnceExecuteOnce(&s_boot_once, take_boot_time, NULL, NULL);
    return ms_since_boot_at(xbox_HostNowNs());
}

/* What KeTickCount reads now: whole milliseconds on the performance counter
 * (GetTickCount moves in 15.6 ms steps on Windows). */
ULONG xbox_TickCountNow(void)
{
    return (ULONG)ms_since_boot();
}

/* ============================================================================
 * Performance Counters
 *
 * The host's counter, counted from the kernel's start rather than the
 * host's boot (the console's counts from power-on, also well before the
 * title). It runs at the host's rate, which KeQueryPerformanceFrequency
 * reports: the console's is the 3.375 MHz ACPI timer (kernel lab v6), so a
 * title that hard-codes 3,375,000 Hz sees the wrong speed here.
 * ============================================================================ */

LARGE_INTEGER __stdcall xbox_KeQueryPerformanceCounter(void)
{
    LARGE_INTEGER counter;
    InitOnceExecuteOnce(&s_boot_once, take_boot_time, NULL, NULL);
    QueryPerformanceCounter(&counter);
    counter.QuadPart -= s_boot_counts;
    return counter;
}

LARGE_INTEGER __stdcall xbox_KeQueryPerformanceFrequency(void)
{
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    return freq;
}

/* ============================================================================
 * System Time
 *
 * KeQuerySystemTime returns the current time as a FILETIME (100ns since
 * January 1, 1601). Direct Win32 mapping.
 * ============================================================================ */

static LONGLONG s_time_anchor_100ns;
static uint64_t s_time_anchor_ns;
static INIT_ONCE s_time_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK anchor_system_time(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    FILETIME ft;
    (void)once; (void)param; (void)ctx;
    GetSystemTimeAsFileTime(&ft);
    s_time_anchor_ns = xbox_HostNowNs();
    s_time_anchor_100ns = ((LONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return TRUE;
}

/* The system time at host time now_ns, read after the anchor is taken. */
static LONGLONG system_time_at(uint64_t now_ns)
{
    return s_time_anchor_100ns + (LONGLONG)((now_ns - s_time_anchor_ns) / 100u);
}

VOID __stdcall xbox_KeQuerySystemTime(PLARGE_INTEGER CurrentTime)
{
    /* Anchored once to the wall clock, advanced by the performance counter.
     *
     * GetSystemTimeAsFileTime alone moves in steps of about 15.6 ms, the
     * host's scheduler tick. The console's clock is far finer, and a title
     * that busy-waits on this -- reading it until enough time has passed --
     * spins for the whole of each step instead of a few iterations.
     *
     * Measured on Shin Megami Tensei: Nine: one such wait called this
     * **11.8 million times in two seconds**, which is most of what the
     * title was doing at that moment, and it came out of the spin in a
     * state where it no longer polled the gamepad.
     *
     * The anchor keeps the absolute value right; the counter supplies the
     * resolution between ticks. */
    if (!CurrentTime)
        return;

    InitOnceExecuteOnce(&s_time_once, anchor_system_time, NULL, NULL);
    CurrentTime->QuadPart = system_time_at(xbox_HostNowNs());
}

/* KeTickCount, KeInterruptTime and KeSystemTime from one host clock
 * reading, so they agree as the console's clock interrupt leaves them. */
void xbox_KernelClocksNow(ULONG *tick_count, ULONGLONG *interrupt_time,
                          ULONGLONG *system_time)
{
    uint64_t now_ns, ms;

    InitOnceExecuteOnce(&s_boot_once, take_boot_time, NULL, NULL);
    InitOnceExecuteOnce(&s_time_once, anchor_system_time, NULL, NULL);
    now_ns = xbox_HostNowNs();
    ms = ms_since_boot_at(now_ns);
    *tick_count = (ULONG)ms;
    *interrupt_time = ms * 10000ull;
    *system_time = (ULONGLONG)system_time_at(now_ns);
}

/* ============================================================================
 * Processor Stall
 *
 * KeStallExecutionProcessor performs a busy-wait for the given number
 * of microseconds. Used for hardware timing (e.g., waiting for GPU).
 * ============================================================================ */

VOID __stdcall xbox_KeStallExecutionProcessor(ULONG MicroSeconds)
{
    LARGE_INTEGER freq, start, now;

    if (MicroSeconds == 0)
        return;
    /* A long stall holds whichever thread called it, often the timer
     * thread's DPCs: counted for the audio panel. */
    if (MicroSeconds >= 1000)
        apu_stats_event(APU_ST_DPC_STALL, (int32_t)MicroSeconds, 0);

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);

    LONGLONG target_counts = (freq.QuadPart * MicroSeconds) / 1000000;

    do {
        QueryPerformanceCounter(&now);
    } while ((now.QuadPart - start.QuadPart) < target_counts);
}

/* ============================================================================
 * Floating Point State
 *
 * Xbox kernel requires saving/restoring FP state when kernel code uses
 * floating point. On Windows user-mode this is handled automatically by
 * the OS, so these are no-ops.
 * ============================================================================ */

NTSTATUS __stdcall xbox_KeSaveFloatingPointState(PVOID FloatingPointState)
{
    (void)FloatingPointState;
    /* No-op: Windows user-mode preserves FP state across context switches */
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_KeRestoreFloatingPointState(PVOID FloatingPointState)
{
    (void)FloatingPointState;
    return STATUS_SUCCESS;
}

/* ============================================================================
 * Bug Check (Blue Screen of Death)
 *
 * KeBugCheck/KeBugCheckEx are the Xbox equivalent of BSOD. In our
 * recompilation, we log the error and terminate the process.
 * ============================================================================ */

VOID __stdcall xbox_KeBugCheck(ULONG BugCheckCode)
{
    xbox_log(XBOX_LOG_ERROR, XBOX_LOG_HAL,
        "*** KeBugCheck: code=0x%08X ***", BugCheckCode);
    fprintf(stderr, "[EXIT] KeBugCheck 0x%08X\n", (unsigned)BugCheckCode);

#ifdef _DEBUG
    DebugBreak();
#endif

    /* ExitProcess skips atexit. Guest code calls this, never from inside
     * the report's lock, so the summary's list write may take it. */
    xbox_missing_summary("bugcheck");
    ExitProcess(BugCheckCode);
}

VOID __stdcall xbox_KeBugCheckEx(
    ULONG BugCheckCode,
    ULONG_PTR Param1,
    ULONG_PTR Param2,
    ULONG_PTR Param3,
    ULONG_PTR Param4)
{
    xbox_log(XBOX_LOG_ERROR, XBOX_LOG_HAL,
        "*** KeBugCheckEx: code=0x%08X, params=(0x%p, 0x%p, 0x%p, 0x%p) ***",
        BugCheckCode, (void*)Param1, (void*)Param2, (void*)Param3, (void*)Param4);
    fprintf(stderr, "[EXIT] KeBugCheckEx 0x%08X\n", (unsigned)BugCheckCode);

#ifdef _DEBUG
    DebugBreak();
#endif

    /* ExitProcess skips atexit. Guest code calls this, never from inside
     * the report's lock, so the summary's list write may take it. */
    xbox_missing_summary("bugcheck");
    ExitProcess(BugCheckCode);
}

/* ============================================================================
 * HAL PCI Access
 *
 * HalReadWritePCISpace reads/writes PCI configuration space. The Xbox uses
 * this for GPU and southbridge setup. Not needed on Windows - stub it.
 * ============================================================================ */

VOID __stdcall xbox_HalReadWritePCISpace(
    ULONG BusNumber,
    ULONG SlotNumber,
    ULONG RegisterNumber,
    PVOID Buffer,
    ULONG Length,
    BOOLEAN WritePCISpace)
{
    (void)BusNumber;
    (void)SlotNumber;
    (void)RegisterNumber;
    (void)Length;
    (void)WritePCISpace;

    /* Return zeroed buffer for reads */
    if (!WritePCISpace && Buffer)
        memset(Buffer, 0, Length);

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_HAL,
        "HalReadWritePCISpace: bus=%u slot=%u reg=0x%X len=%u %s (stubbed)",
        BusNumber, SlotNumber, RegisterNumber, Length,
        WritePCISpace ? "WRITE" : "READ");
}

/* ============================================================================
 * HAL Firmware & Shutdown
 *
 * HalReturnToFirmware returns to the Xbox dashboard. For us, this means
 * exit the game cleanly.
 * ============================================================================ */

VOID __stdcall xbox_HalReturnToFirmware(ULONG Routine)
{
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_HAL,
        "HalReturnToFirmware: routine=%u (exiting)", Routine);
    /* stderr too: the kernel log file is rewritten on every run, so a title
     * that ends itself otherwise leaves no trace in the run's own log. */
    fprintf(stderr, "[EXIT] HalReturnToFirmware routine=%u\n", (unsigned)Routine);
    ExitProcess(0);
}

VOID __stdcall xbox_HalInitiateShutdown(void)
{
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_HAL, "HalInitiateShutdown (exiting)");
    fprintf(stderr, "[EXIT] HalInitiateShutdown\n");
    ExitProcess(0);
}

BOOLEAN __stdcall xbox_HalIsResetOrShutdownPending(void)
{
    return FALSE;
}

/* ============================================================================
 * SMC (System Management Controller)
 *
 * HalReadSMCTrayState reads the DVD tray state. No disc tray on PC.
 * ============================================================================ */

ULONG __stdcall xbox_HalReadSMCTrayState(PULONG TrayState, PULONG TrayStateChangeCount)
{
    /* Tray state: 0x10 = media detected (disc present) */
    if (TrayState)
        *TrayState = 0x10;
    if (TrayStateChangeCount)
        *TrayStateChangeCount = 0;
    return 0; /* Success */
}

/* ============================================================================
 * Software Interrupts
 *
 * Used for APC/DPC delivery on Xbox. Stubbed since we don't have real
 * interrupt-driven DPC delivery.
 * ============================================================================ */

VOID __stdcall xbox_HalClearSoftwareInterrupt(KIRQL RequestIrql)
{
    (void)RequestIrql;
}

VOID __stdcall xbox_HalRequestSoftwareInterrupt(KIRQL RequestIrql)
{
    (void)RequestIrql;
}

VOID __stdcall xbox_HalDisableSystemInterrupt(ULONG BusInterruptLevel, KIRQL Irql)
{
    (void)BusInterruptLevel;
    (void)Irql;
}

ULONG __stdcall xbox_HalGetInterruptVector(ULONG BusInterruptLevel, PKIRQL Irql)
{
    /* As the bridge answers (kernel_bridge.c): vector 0x30 plus the level,
     * IRQL 26 minus it. */
    if (Irql)
        *Irql = (KIRQL)(BusInterruptLevel <= 26 ? 26 - BusInterruptLevel : 0);
    return 0x30 + BusInterruptLevel;
}

/* ============================================================================
 * Interrupt Objects
 *
 * Used by DSOUND and other drivers for hardware interrupt handling.
 * Since we replace the audio/graphics subsystems entirely, these are stubs.
 * ============================================================================ */

VOID __stdcall xbox_KeInitializeInterrupt(
    PXBOX_KINTERRUPT Interrupt,
    PVOID ServiceRoutine,
    PVOID ServiceContext,
    ULONG Vector,
    KIRQL Irql,
    ULONG InterruptMode,
    BOOLEAN ShareVector)
{
    (void)Vector;
    (void)InterruptMode;
    (void)ShareVector;

    if (!Interrupt)
        return;

    Interrupt->ServiceRoutine = ServiceRoutine;
    Interrupt->ServiceContext = ServiceContext;
    Interrupt->Irql = Irql;
    Interrupt->Connected = FALSE;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
        "KeInitializeInterrupt: interrupt=%p, routine=%p, vector=%u",
        Interrupt, ServiceRoutine, Vector);
}

BOOLEAN __stdcall xbox_KeConnectInterrupt(PXBOX_KINTERRUPT Interrupt)
{
    if (!Interrupt)
        return FALSE;

    Interrupt->Connected = TRUE;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
        "KeConnectInterrupt: interrupt=%p (stubbed - no real HW interrupts)",
        Interrupt);

    return TRUE;
}

BOOLEAN __stdcall xbox_KeDisconnectInterrupt(PXBOX_KINTERRUPT Interrupt)
{
    BOOLEAN was_connected;

    if (!Interrupt)
        return FALSE;

    /* Returns the PREVIOUS connected state, not success. */
    was_connected = Interrupt->Connected;
    Interrupt->Connected = FALSE;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
        "KeDisconnectInterrupt: interrupt=%p was_connected=%d",
        Interrupt, (int)was_connected);

    return was_connected;
}

/* ============================================================================
 * Miscellaneous Port I/O Stubs
 * ============================================================================ */

VOID __stdcall xbox_WRITE_PORT_BUFFER_ULONG(PULONG Port, PULONG Buffer, ULONG Count)
{
    (void)Port;
    (void)Buffer;
    (void)Count;
}

VOID __stdcall xbox_WRITE_PORT_BUFFER_USHORT(PUSHORT Port, PUSHORT Buffer, ULONG Count)
{
    (void)Port;
    (void)Buffer;
    (void)Count;
}

/* ============================================================================
 * System Time (Set)
 *
 * NtSetSystemTime - we don't actually change the system clock, just log it.
 * ============================================================================ */

NTSTATUS __stdcall xbox_NtSetSystemTime(PLARGE_INTEGER SystemTime, PLARGE_INTEGER PreviousTime)
{
    if (PreviousTime)
        GetSystemTimeAsFileTime((LPFILETIME)PreviousTime);

    xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL,
        "NtSetSystemTime: ignored (not setting system clock)");

    return STATUS_SUCCESS;
}

/* ============================================================================
 * Display / AV
 *
 * These are declared in kernel.h for the thunk table but will be fully
 * implemented by the D3D replacement layer. We provide realistic AV pack
 * detection so games can query display capabilities (480p, 720p, widescreen).
 * ============================================================================ */

static ULONG g_av_saved_data_address = 0;
static ULONG g_av_display_mode = 0;

ULONG __stdcall xbox_AvGetSavedDataAddress(void)
{
    return g_av_saved_data_address;
}

VOID __stdcall xbox_AvSendTVEncoderOption(
    PVOID RegisterBase, ULONG Option, ULONG Param, PULONG Result)
{
    (void)RegisterBase;
    (void)Param;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
        "AvSendTVEncoderOption: option=0x%02X param=0x%X", Option, Param);

    if (!Result)
        return;

    switch (Option) {
    case AV_OPTION_QUERY_AVPACK:
        /* Pack type, video standard and refresh rate, in one word.
         *
         * D3D keys its display-mode table on all three: the row flags carry
         * the pack in 0x000000FF, the standard in 0x0000FF00 and the refresh
         * in 0x00C00000 (Half-Life 2's 640x480 60Hz row is 0x00480104).
         * Returning the pack alone left the standard as 0, which matches no
         * row, so the mode scan ran off the end of the table and device
         * creation failed with E_FAIL.
         *
         * HDTV pack keeps 480p/720p available to titles that offer them;
         * NTSC-M and 60Hz are the North American retail default, and match
         * the region reported by ExQueryNonVolatileSetting.
         *
         * The kernel ORs in the dashboard's video flags above the pack and
         * the standard (Cxbx-Reloaded's AvQueryAvCapabilities): D3D takes
         * which of 480p, 720p and 1080i it may use from this word, and a
         * title asking for a widescreen or HD mode the word lacks gets no
         * device. */
        {
            ULONG v = 0, type, len;
            if (xbox_ExQueryNonVolatileSetting(XC_VIDEO, &type, &v, sizeof v, &len) != STATUS_SUCCESS)
                v = 0;
            *Result = AV_PACK_HDTV
                    | (AV_STANDARD_NTSC_M << AV_STANDARD_SHIFT)
                    | AV_REFRESH_60Hz
                    | (v & ~0xFFFFu);
        }
        break;

    case AV_OPTION_QUERY_MODE:
        /* Return current display mode */
        *Result = g_av_display_mode;
        break;

    case AV_OPTION_QUERY_AV_CAPABILITIES:
        /* Report support for 480i, 480p, 720p, and widescreen */
        *Result = AV_FLAGS_HDTV_480i | AV_FLAGS_HDTV_480p
                | AV_FLAGS_HDTV_720p | AV_FLAGS_WIDESCREEN
                | AV_FLAGS_60Hz;
        break;

    case AV_OPTION_QUERY_ENCODER_TYPE:
        /* Conexant CX25871 (common in retail Xboxes) */
        *Result = 4;
        break;

    case AV_OPTION_QUERY_MODE_CAPS:
        /* Same as capabilities for our purposes */
        *Result = AV_FLAGS_HDTV_480i | AV_FLAGS_HDTV_480p
                | AV_FLAGS_HDTV_720p | AV_FLAGS_WIDESCREEN
                | AV_FLAGS_60Hz;
        break;

    /* Closed captions on: line 21 of an analogue picture, nothing here.
     * Not a mode set: only AvSetDisplayMode sets the mode. */
    case AV_OPTION_ENABLE_CC:
    case AV_OPTION_BLANK_SCREEN:
    case AV_OPTION_MACROVISION_MODE:
    case AV_OPTION_FLICKER_FILTER:
    case AV_OPTION_ZERO_MODE:
        *Result = 0;
        break;

    default:
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL,
            "AvSendTVEncoderOption: unknown option 0x%02X", Option);
        *Result = 0;
        break;
    }
}

VOID __stdcall xbox_AvSetSavedDataAddress(ULONG Address)
{
    g_av_saved_data_address = Address;
}

VOID __stdcall xbox_AvSetDisplayMode(
    PVOID RegisterBase, ULONG Step, ULONG Mode,
    ULONG Format, ULONG Pitch, ULONG FrameBuffer)
{
    (void)RegisterBase;
    (void)Step;
    (void)Format;
    (void)Pitch;
    (void)FrameBuffer;

    g_av_display_mode = Mode;

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_HAL,
        "AvSetDisplayMode: step=%u mode=0x%X format=0x%X pitch=%u fb=0x%X",
        Step, Mode, Format, Pitch, FrameBuffer);
}

/* Direct3D 8 has each mode twice in its table, and takes the one with this bit
 * when the title asks for widescreen (six titles' tables; one has been
 * seen to set it). */
#define AV_MODE_WIDE 0x10000000u

int xbox_DisplayIsWide(void) { return (g_av_display_mode & AV_MODE_WIDE) != 0; }

uint32_t xbox_DisplayMode(void) { return g_av_display_mode; }

/* ============================================================================
 * SMBus - HalReadSMBusValue / HalWriteSMBusValue
 *
 * The Xbox SMBus connects the CPU to the System Management Controller (SMC),
 * EEPROM, temperature sensor, and TV encoder. Games use these to detect
 * AV pack type, read EEPROM settings, and check hardware state.
 *
 * We simulate responses for the most commonly queried devices:
 *   - SMC (0x20): firmware version, tray state, AV pack, temperatures
 *   - EEPROM (0xA8): handled separately via ExQueryNonVolatileSetting
 *   - Temperature sensor (0x98): CPU/board temperatures
 * ============================================================================ */

NTSTATUS __stdcall xbox_HalReadSMBusValue(
    UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN ReadWordValue, PULONG DataValue)
{
    if (!DataValue)
        return STATUS_INVALID_PARAMETER;

    *DataValue = 0;

    switch (SlaveAddress) {
    case SMC_SLAVE_ADDRESS:  /* 0x20 - System Management Controller */
        switch (CommandCode) {
        case SMC_CMD_FIRMWARE_VER:
            /* "P01" = production SMC, return 'P' for first byte.
             * Games read version byte-by-byte: P(0x50), 0(0x30), 1(0x31) */
            *DataValue = 0x50; /* 'P' */
            break;
        case SMC_CMD_TRAY_STATE:
            /* 0x60 = media present, tray closed */
            *DataValue = 0x60;
            break;
        case SMC_CMD_AV_PACK:
            /* HDTV/Component pack */
            *DataValue = AV_PACK_HDTV;
            break;
        case SMC_CMD_CPU_TEMP:
            *DataValue = 40; /* 40 degrees C */
            break;
        case SMC_CMD_MB_TEMP:
            *DataValue = 35; /* 35 degrees C */
            break;
        case SMC_CMD_FAN_SPEED:
            *DataValue = 50; /* ~50% fan speed */
            break;
        case SMC_CMD_INTERRUPT_REASON:
            *DataValue = 0;  /* No pending interrupt */
            break;
        case SMC_CMD_ERROR_CODE:
            *DataValue = 0;  /* No error */
            break;
        default:
            xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
                "HalReadSMBusValue: SMC unknown cmd=0x%02X", CommandCode);
            break;
        }
        break;

    case TEMP_SLAVE_ADDRESS:  /* 0x98 - ADM1032 temperature sensor */
        /* CommandCode 0x00 = local temp, 0x01 = remote temp */
        if (CommandCode == 0x00)
            *DataValue = 35;  /* Board: 35C */
        else if (CommandCode == 0x01)
            *DataValue = 40;  /* CPU: 40C */
        else
            *DataValue = 30;
        break;

    case ENCODER_SLAVE_ADDRESS:  /* 0xD4 - TV encoder */
        /* Return 0 for most encoder register reads */
        *DataValue = 0;
        break;

    default:
        xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
            "HalReadSMBusValue: unknown slave=0x%02X cmd=0x%02X",
            SlaveAddress, CommandCode);
        break;
    }

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_HAL,
        "HalReadSMBusValue: slave=0x%02X cmd=0x%02X word=%d -> 0x%X",
        SlaveAddress, CommandCode, ReadWordValue, *DataValue);

    (void)ReadWordValue;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_HalWriteSMBusValue(
    UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN WriteWordValue, ULONG DataValue)
{
    (void)WriteWordValue;

    xbox_log(XBOX_LOG_TRACE, XBOX_LOG_HAL,
        "HalWriteSMBusValue: slave=0x%02X cmd=0x%02X word=%d val=0x%X (ignored)",
        SlaveAddress, CommandCode, WriteWordValue, DataValue);

    /* Writes to SMC (LED control, fan speed, etc.) are silently accepted */
    return STATUS_SUCCESS;
}

/* ============================================================================
 * HAL Data Exports
 *
 * Ordinals 40, 41 and 42 are variables, not functions. Games read them
 * directly through the thunk table, so the thunk must hand back the address
 * of real storage -- pointing these at a function is what produced garbage
 * disk metadata before.
 *
 * The strings are counted (Length/MaximumLength), not NUL-terminated, matching
 * the kernel's STRING type. Values describe the virtual disk we present; no
 * real hardware is queried.
 * ============================================================================ */

ULONG xbox_HalDiskCachePartitionCount = 3;

static char g_disk_model[]  = "XBOXRECOMP VIRTUAL HDD";
static char g_disk_serial[] = "XR0000000000";

XBOX_ANSI_STRING xbox_HalDiskModelNumber = {
    sizeof(g_disk_model) - 1,
    sizeof(g_disk_model) - 1,
    g_disk_model
};

XBOX_ANSI_STRING xbox_HalDiskSerialNumber = {
    sizeof(g_disk_serial) - 1,
    sizeof(g_disk_serial) - 1,
    g_disk_serial
};

/*
 * Video mode the SMC reported at boot. 0 lets title code fall back to querying
 * the AV pack, which we answer properly in AvGetSavedDataAddress/SMBus.
 */
ULONG xbox_HalBootSMCVideoMode = 0;

/*
 * IDE channel object. Real kernels export a device object for the ATA channel;
 * drivers only ever pass it back to us, so identity is all that is required.
 */
static ULONG g_idex_channel_data = 0x49444558; /* 'IDEX' */
PVOID xbox_IdexChannelObject = &g_idex_channel_data;

/* ============================================================================
 * Shutdown Notification
 * ============================================================================ */

VOID __stdcall xbox_HalRegisterShutdownNotification(
    PVOID ShutdownRegistration,
    BOOLEAN Register)
{
    /*
     * Registers a callback to run on reboot/shutdown. We never initiate an
     * Xbox-style shutdown -- HalReturnToFirmware terminates the process -- so
     * the callback would never fire. Recorded in the log so a title relying on
     * shutdown cleanup is visible rather than silently ignored.
     */
    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_HAL,
        "HalRegisterShutdownNotification: %s registration=%p (never invoked)",
        Register ? "register" : "unregister", ShutdownRegistration);
}

/* ============================================================================
 * Unknown Ordinal Stubs
 * ============================================================================ */

VOID __stdcall xbox_Unknown_8(void)
{
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL, "Unknown ordinal 8 called (stubbed)");
}

VOID __stdcall xbox_Unknown_23(void)
{
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL, "Unknown ordinal 23 called (stubbed)");
}

VOID __stdcall xbox_Unknown_42(void)
{
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL, "Unknown ordinal 42 called (stubbed)");
}

/* ============================================================================
 * Debug / Timing
 * ============================================================================ */

VOID __stdcall xbox_DbgBreakPoint(void)
{
    /*
     * Titles call this from assertion paths. Under a debugger this should
     * break; without one, raising a breakpoint exception would terminate the
     * process on a condition the title may well survive. Log loudly and
     * continue, and only actually break when a debugger is attached to catch it.
     */
    xbox_log(XBOX_LOG_WARN, XBOX_LOG_HAL, "DbgBreakPoint called by title");

    if (IsDebuggerPresent())
        DebugBreak();
}

ULONGLONG __stdcall xbox_KeQueryInterruptTime(void)
{
    /* 100 ns units since the kernel's start, in the clock interrupt's 1 ms
     * steps, on the same count as KeTickCount. */
    return (ULONGLONG)ms_since_boot() * 10000ULL;
}

/* ============================================================================
 * Time stamp counter
 *
 * Xbox's QueryPerformanceCounter is a bare `rdtsc`, and its
 * QueryPerformanceFrequency returns the CPU clock as a constant the title
 * compiles in: Half-Life 2's is 0x2BB5C755 (733,333,333 Hz) at 0x0059C6C7.
 * So a frame timer computes seconds as counter / 733333333.
 *
 * Returning the host's own TSC would make that division wrong by the ratio of
 * the two clocks -- a 3.5 GHz host would have the guest believe nearly five
 * seconds had passed for every real one. Scaling the host's performance
 * counter to the console's rate keeps the guest's arithmetic honest.
 *
 * Monotonic and shared by every thread, which is what a TSC is. The first
 * call establishes the origin so the counter starts near zero rather than at
 * whatever the host had been running for.
 * ========================================================================= */
#define XBOX_TSC_HZ 733333333ull

uint64_t xbox_ReadTimeStampCounter(void)
{
    static LARGE_INTEGER freq;
    static LARGE_INTEGER origin;
    LARGE_INTEGER now;

    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&origin);
        if (freq.QuadPart == 0)
            freq.QuadPart = 1;
    }
    QueryPerformanceCounter(&now);

    {
        uint64_t ticks = (uint64_t)(now.QuadPart - origin.QuadPart);
        /* Split the scaling so a long run cannot overflow: whole seconds
         * first, then the remainder. */
        uint64_t secs = ticks / (uint64_t)freq.QuadPart;
        uint64_t rem  = ticks % (uint64_t)freq.QuadPart;
        return secs * XBOX_TSC_HZ
             + (rem * XBOX_TSC_HZ) / (uint64_t)freq.QuadPart;
    }
}

/* =========================================================================
 * x86 port I/O
 *
 * The lifter turns `in`/`out` into these. The MCPX decodes I/O space: its
 * ACPI/PM block sits at 0x8000 and SMBus at 0xC000, and the kernel exports
 * cover SMBus, so a title touches ports directly only for the odd pin.
 *
 * 0x80C0 is the first GPIO register of the ACPI block. Bit 5 is the field pin
 * of the video encoder: D3D's vblank ISR stores !bit5 in [device+0x1DF8], and
 * D3DDevice_GetDisplayFieldStatus reports D3DFIELD_ODD while that is set.
 * Interlaced output alternates fields every vblank, so the pin follows the
 * parity of the vblank count. A constant answer says "odd field" for ever,
 * and the XDK's XMV player only starts its clock on an even one: Burnout 3's
 * EA intro waited on its loading screen indefinitely.
 *
 * The count is xbox_VblankCount, the one vblank count, bumped once per
 * vblank by the timer thread. Two regimes follow from it:
 *  - vblank-driven (RECOMP_VBLANK on, once the first vblank is counted): the
 *    pin is the count's parity and holds still between vblanks, however often
 *    it is read;
 *  - no vblanks (before the first one, or the whole run with RECOMP_VBLANK
 *    off): the count is 0, so the pin toggles on every read instead. A
 *    reader waiting for either field still sees it; nothing is implied
 *    about vblank delivery.
 *
 * Every other port reads 0 and is logged on first use, once per port.
 * ========================================================================= */
static int port_first_use(uint32_t port, int is_out)
{
    static uint32_t seen[32];
    static volatile LONG nseen;
    uint32_t key = (port & 0xFFFFu) | (is_out ? 0x10000u : 0u);
    LONG i, n = nseen;

    for (i = 0; i < n && i < 32; i++)
        if (seen[i] == key)
            return 0;
    i = InterlockedIncrement(&nseen) - 1;
    if (i < 32)
        seen[i] = key;
    return i < 32;
}

uint32_t xbox_PortIn(uint32_t port, int width)
{
    uint32_t v = 0;

    port &= 0xFFFFu;
    if (port == 0x80C0u) {
        static volatile LONG reads;
        uint32_t n = xbox_VblankCount();
        if (!n)
            n = (uint32_t)InterlockedIncrement(&reads);
        v = (n & 1u) << 5;
        return v;
    }
    if (port_first_use(port, 0)) {
        fprintf(stderr, "  [PORT] in%c 0x%04X -> 0 (not modelled)\n",
                width == 1 ? 'b' : width == 2 ? 'w' : 'd', port);
        fflush(stderr);
    }
    return v;
}

void xbox_PortOut(uint32_t port, uint32_t value, int width)
{
    port &= 0xFFFFu;
    if (port_first_use(port, 1)) {
        fprintf(stderr, "  [PORT] out%c 0x%04X = 0x%X (ignored)\n",
                width == 1 ? 'b' : width == 2 ? 'w' : 'd', port, value);
        fflush(stderr);
    }
}

/* =========================================================================
 * cpuid
 *
 * The Xbox CPU is a 733 MHz Coppermine-based Pentium III with MMX, FXSR and
 * SSE, and that is what is reported by default. Leaf 1 eax 0x683 is family
 * 6, model 8 (Coppermine), stepping 3: one of the Coppermine signatures in
 * Intel's Pentium III Processor Specification Update. Which stepping the
 * console ships is not documented, so software should key on family and
 * model only. The max basic leaf is 2 and there are no extended leaves.
 * Leaf 1's edx is the P3 feature set (FPU..CMOV, PAT, PSE-36, MMX, FXSR,
 * SSE).
 *
 * Leaf 2 gives the P6 TLB and 16 KB 4-way L1 descriptors (0x01-0x04, 0x08,
 * 0x0C). The L2 byte is 0, the null descriptor: the console's 128 KB L2 is
 * reported to be 8-way, and the SDM's 128 KB 32-byte-line descriptor (0x41)
 * says 4-way, so no L2 is described rather than a wrong one.
 *
 * A leaf above the maximum, extended ones included, returns the highest
 * basic leaf's data: Intel SDM vol. 2A, CPUID, "If a value entered for
 * CPUID.EAX is higher than the maximum input value for basic or extended
 * function for that processor then the data for the highest basic
 * information leaf is returned." So 0x80000000 reads eax 0x03020101, below
 * 0x80000001, which is how software learns there are no extended leaves.
 *
 * RECOMP_CPUID_NO_SIMD=1 is an opt-out for a title whose MMX or SSE paths
 * do not lift correctly: it clears MMX, FXSR and SSE together (bits 23-25),
 * so the title takes its scalar path. Masking only MMX would describe a CPU
 * with SSE but no MMX, which never existed: SSE's integer extensions use
 * the MMX registers, and FXSAVE/FXRSTOR arrived with SSE to save that state.
 * ========================================================================= */
void xbox_Cpuid(uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    static int no_simd = -1;

    if (no_simd < 0) {
        const char *e = getenv("RECOMP_CPUID_NO_SIMD");
        no_simd = e && *e && *e != '0';
    }
    (void)subleaf;
    out[0] = out[1] = out[2] = out[3] = 0;
    if (leaf > 2)
        leaf = 2;
    switch (leaf) {
    case 0:
        out[0] = 2;
        out[1] = 0x756E6547u;   /* "Genu" */
        out[3] = 0x49656E69u;   /* "ineI" */
        out[2] = 0x6C65746Eu;   /* "ntel" */
        break;
    case 1:
        out[0] = 0x00000683u;
        out[3] = 0x0383F9FFu;
        if (no_simd)
            out[3] &= ~0x03800000u;     /* MMX, FXSR, SSE */
        break;
    default:
        out[0] = 0x03020101u;
        out[3] = 0x0C040800u;   /* L1 D, DTLB 4M, L1 I, no L2 */
        break;
    }
}

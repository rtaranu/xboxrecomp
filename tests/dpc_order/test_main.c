/*
 * Device interrupts and the DPCs they queue on the one guest CPU
 * (kernel_cpu.c xbox_CpuPost and the safe points, kernel_hal.c
 * xbox_IrqPost, kernel_bridge.c xbox_DpcQueue and the thunk dispatch).
 *
 * On the console an interrupt runs on the one CPU between two instructions
 * of the thread it interrupts, when its level is above the CPU's, and a DPC
 * it queues runs when the level drops below DISPATCH_LEVEL, before the
 * thread resumes. DirectSound's ISR appends to the list its DPC drains with
 * no linked check because of that. Here a device thread posts the APU line
 * and the test's own thread, the CPU's owner, takes it at its safe points:
 * a loop back edge and a kernel call through the real thunk dispatch. Each
 * case orders its threads by waiting for the post to return, so it is
 * deterministic:
 *  - (a) at PASSIVE_LEVEL, the next back edge runs the routine and then its
 *    DPC, on the owner, the routine at 16 and the DPC at DISPATCH_LEVEL,
 *    with the owner's registers intact; the DPC got the routine's
 *    arguments and never ran inside it;
 *  - (b) at DISPATCH_LEVEL, the back edge runs the routine and not the DPC;
 *    the lower to PASSIVE runs the DPC before it returns;
 *  - (c) raised above the line's level, neither runs at a back edge; the
 *    lower to PASSIVE runs both before it returns;
 *  - (d) a routine that queues itself again runs twice in the same drain,
 *    and a KDPC queued twice is queued once.
 * A watchdog fails the test instead of hanging it.
 */
#include "kernel.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DPC_ROUTINE_VA 0x00001000u
typedef void (*recomp_func_t)(void);
static void dpc_routine(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va)
{
    return xbox_va == DPC_ROUTINE_VA ? dpc_routine : NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);

extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp, g_esp;
extern RECOMP_TLS RecompXmm g_xmm0;
extern ptrdiff_t g_xbox_mem_offset;

#define MEM32(va) (*(volatile uint32_t *)((uintptr_t)(va) + g_xbox_mem_offset))

#define GUEST_MEM  (16u * 1024 * 1024)
#define THUNK_VA   0x00010000u
#define KDPC_VA    0x00030000u

enum { K_RAISE, K_LOWER, K_COUNT };
static const uint32_t k_ordinals[K_COUNT] = {
    160,    /* KfRaiseIrql, fastcall */
    161,    /* KfLowerIrql, fastcall */
};

static int failures;

static void check(int ok, const char *what)
{
    printf("  %-66s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok)
        failures++;
}

static DWORD WINAPI watchdog(LPVOID p)
{
    (void)p;
    Sleep(30000);
    printf("dpc_order: watchdog, a case hung\nFAILED\n");
    fflush(stdout);
    ExitProcess(2);
    return 0;
}

/* A kernel call the way generated code makes one: the return address
 * pushed, ECX for the fastcall ones, through the thunk. Returns EAX. */
static uint32_t kcall(int k, uint32_t ecx)
{
    uint32_t esp0 = g_esp;
    recomp_func_t fn = recomp_lookup_kernel(MEM32(THUNK_VA + 4u * (uint32_t)k));

    g_esp -= 4;
    MEM32(g_esp) = 0xBEEF0000u | (uint32_t)k;
    g_ecx = ecx;
    fn();
    g_esp = esp0;
    return g_eax;
}

static void back_edge(uint32_t va)
{
    if (InterlockedCompareExchange((volatile LONG *)&g_xbox_guest_cpu_preempt, 0, 0))
        xbox_GuestCpuPreempt(va);
}

/* ── The routine and its DPC ─────────────────────────────── */

static unsigned long s_owner_tid;
static volatile LONG s_isr_runs, s_dpc_runs;
static unsigned long s_isr_tid, s_dpc_tid;
static int s_isr_irql, s_dpc_irql;
static int s_dpc_in_isr, s_in_isr;
static int s_requeue;                   /* (d): the routine queues itself once */

static void dpc_routine(void)
{
    InterlockedIncrement(&s_dpc_runs);
    s_dpc_tid = (unsigned long)GetCurrentThreadId();
    s_dpc_irql = xbox_IrqlCurrent();
    s_dpc_in_isr |= s_in_isr;
    if (s_requeue && s_dpc_runs == 1)
        xbox_DpcQueue(KDPC_VA, 7, 8);
    g_esp += 20;                        /* ret 16, and the dummy return */
}

static void apu_isr(void)
{
    s_in_isr = 1;
    InterlockedIncrement(&s_isr_runs);
    s_isr_tid = (unsigned long)GetCurrentThreadId();
    s_isr_irql = xbox_IrqlCurrent();
    xbox_DpcQueue(KDPC_VA, 1, 2);
    s_in_isr = 0;
}

static DWORD WINAPI device_post(LPVOID p)
{
    (void)p;
    xbox_IrqPost(XBOX_IRQ_APU);
    return 0;
}

/* The device model raises its line from its own thread; returns once the
 * post is made. */
static void post(void)
{
    HANDLE t = CreateThread(NULL, 0, device_post, NULL, 0, NULL);

    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}

static void reset(void)
{
    s_isr_runs = s_dpc_runs = 0;
    s_isr_tid = s_dpc_tid = 0;
    s_isr_irql = s_dpc_irql = -1;
    s_dpc_in_isr = 0;
    s_requeue = 0;
    MEM32(KDPC_VA + 20) = 0;
    MEM32(KDPC_VA + 24) = 0;
}

/* ── The cases ───────────────────────────────────────────── */

static void at_passive(void)
{
    RecompXmm x;
    int regs_ok;

    reset();
    post();
    check(s_isr_runs == 0,
          "(a) the line is posted to the owner, not run beside it");
    g_eax = 1; g_ecx = 2; g_edx = 3; g_ebx = 4; g_esi = 5; g_edi = 6; g_ebp = 7;
    memset(&g_xmm0, 0x5A, sizeof g_xmm0);
    x = g_xmm0;
    back_edge(0x2000);
    regs_ok = g_eax == 1 && g_ecx == 2 && g_edx == 3 && g_ebx == 4
              && g_esi == 5 && g_edi == 6 && g_ebp == 7
              && !memcmp(&g_xmm0, &x, sizeof x);
    check(s_isr_runs == 1 && s_isr_tid == s_owner_tid && s_isr_irql == 16,
          "(a) the back edge ran the routine on the owner, at 16");
    check(s_dpc_runs == 1 && s_dpc_tid == s_owner_tid
          && s_dpc_irql == DISPATCH_LEVEL,
          "(a) then its DPC, on the owner, at DISPATCH_LEVEL");
    check(!s_dpc_in_isr, "(a) the DPC never ran inside the routine");
    check(MEM32(KDPC_VA + 20) == 1 && MEM32(KDPC_VA + 24) == 2,
          "(a) the DPC got the routine's arguments");
    check(regs_ok, "(a) the owner's registers are intact");
    check(xbox_IrqlCurrent() == PASSIVE_LEVEL, "(a) the owner is back at PASSIVE_LEVEL");
}

static void at_dispatch(void)
{
    uint32_t old;

    reset();
    old = kcall(K_RAISE, DISPATCH_LEVEL);
    check(old == PASSIVE_LEVEL && xbox_IrqlCurrent() == DISPATCH_LEVEL,
          "(b) KfRaiseIrql to DISPATCH_LEVEL");
    post();
    back_edge(0x2010);
    check(s_isr_runs == 1 && s_isr_tid == s_owner_tid,
          "(b) the back edge ran the routine on the owner");
    check(s_dpc_runs == 0, "(b) not its DPC: the owner is at DISPATCH_LEVEL");
    kcall(K_LOWER, old);
    check(s_dpc_runs == 1 && s_dpc_tid == s_owner_tid && !s_dpc_in_isr,
          "(b) the lower to PASSIVE ran the DPC before it returned");
}

static void above_line(void)
{
    uint32_t old;

    reset();
    old = kcall(K_RAISE, 31);
    post();
    back_edge(0x2020);
    check(s_isr_runs == 0 && s_dpc_runs == 0,
          "(c) raised above the line: the back edge runs neither");
    kcall(K_LOWER, old);
    check(s_isr_runs == 1 && s_dpc_runs == 1 && s_dpc_tid == s_owner_tid,
          "(c) the lower to PASSIVE ran the routine, then its DPC");
}

static void requeue(void)
{
    uint32_t old;

    reset();
    s_requeue = 1;
    old = kcall(K_RAISE, DISPATCH_LEVEL);
    check(xbox_DpcQueue(KDPC_VA, 3, 4) == 1, "(d) a KDPC is queued");
    check(xbox_DpcQueue(KDPC_VA, 5, 6) == 0, "(d) a KDPC already queued is not queued again");
    kcall(K_LOWER, old);
    check(s_dpc_runs == 2, "(d) a routine that queues itself runs twice in one drain");
    check(MEM32(KDPC_VA + 20) == 7 && MEM32(KDPC_VA + 24) == 8,
          "(d) the second run got the second queue's arguments");
}

int main(void)
{
    uint8_t *mem;
    int slot, i;

    setvbuf(stdout, NULL, _IONBF, 0);
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    g_fs_base = 0;                      /* no KPCR: keep IRQL off guest memory */
    mem = VirtualAlloc(NULL, GUEST_MEM, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) {
        printf("guest memory stand-in not allocated\n");
        return 1;
    }
    g_xbox_mem_offset = (ptrdiff_t)mem;
    MEM32(KDPC_VA + 12) = DPC_ROUTINE_VA;      /* DeferredRoutine */
    MEM32(KDPC_VA + 16) = 0xC0FFEEu;           /* DeferredContext */
    for (i = 0; i < K_COUNT; i++)
        MEM32(THUNK_VA + 4u * (uint32_t)i) = 0x80000000u | k_ordinals[i];

    xbox_GuestCpuReloadConfig();
    xbox_kernel_set_thunk_address(THUNK_VA, K_COUNT);
    xbox_kernel_bridge_init();          /* this thread: the title's first */
    slot = xbox_worker_stack_alloc();
    g_esp = XBOX_WORKER_STACK_TOP(slot);
    s_owner_tid = (unsigned long)GetCurrentThreadId();
    xbox_IrqSetHandler(XBOX_IRQ_APU, apu_isr);

    printf("dpc_order:\n");
    check(xbox_GuestCpuHeld(), "this thread owns the CPU");
    at_passive();
    at_dispatch();
    above_line();
    requeue();

    xbox_IrqSetHandler(XBOX_IRQ_APU, NULL);
    xbox_worker_stack_free(slot);
    xbox_GuestCpuPart();
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}

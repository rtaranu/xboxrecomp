/*
 * kernel_guest_cpu.c - the guest CPU entry points.
 *
 * The Xbox has one CPU: two guest threads never run guest code at the same
 * instant, and titles lean on that without knowing it. The guest threads
 * take turns on one guest CPU (kernel_cpu.c); these are the entry points
 * the bridges, the thunk dispatch and lifted code call, and they lead
 * there.
 *
 * Lifted code reaches here from two macros (templates/runtime/recomp_types.h):
 * RECOMP_BACK_EDGE at every loop back edge (code lifted with
 * --back-edge-yield), when a switch is due, and RECOMP_POLL_EDGE at a poll
 * loop's back edge, when a switch is due or a thread is ready.
 */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Read by RECOMP_BACK_EDGE at every loop back edge of lifted code: a switch
 * is due, so the holder gives the CPU up at the edge (kernel_cpu.c sets it).
 * The one relaxed load the check costs is the price of a turn bounded
 * without a kernel call. */
int32_t g_xbox_guest_cpu_preempt;
/* Read by RECOMP_POLL_EDGE beside it: a thread is ready at any priority
 * (kernel_cpu.c sets it). */
int32_t g_xbox_guest_cpu_ready;

static int32_t preempt_get(void)
{
    return (int32_t)InterlockedCompareExchange(
        (volatile LONG *)&g_xbox_guest_cpu_preempt, 0, 0);
}

static XBOX_THREAD_LOCAL int t_guest;       /* this host thread runs a guest thread */

/* Tests, after changing the environment and before any thread joined. */
void xbox_GuestCpuReloadConfig(void)
{
    xbox_CpuReloadConfig();
}

/* ── The entry points (kernel.h) ─────────────────────────── */

void xbox_GuestCpuJoin(void)
{
    t_guest = 1;
    xbox_CpuJoin();
}

void xbox_GuestCpuPart(void)
{
    xbox_CpuPart();
    t_guest = 0;
}

int xbox_GuestCpuHeld(void)
{
    return xbox_CpuHeld();
}

int xbox_GuestCpuIsGuestThread(void)
{
    return t_guest;
}

int xbox_GuestCpuRelease(int kind, uint32_t where)
{
    return xbox_CpuRelease(kind, where);
}

void xbox_GuestCpuAcquire(void)
{
    xbox_CpuAcquire();
}

/* A bridge about to block on the host inside a kernel call that usually
 * does not (a contended critical section: the thread that holds it needs
 * the CPU to leave it). */
void xbox_GuestCpuBlocked(void)
{
    xbox_CpuBlocked();
}

/* A loop back edge with the preempt flag set. */
void xbox_GuestCpuPreempt(uint32_t va)
{
    xbox_CpuPreempt(va);
}

/* Each poll loop is logged once: the address it reads and whether it is a
 * device wait. */
#define POLL_SITES 256
static uint32_t s_poll_sites[POLL_SITES];
static SRWLOCK s_poll_lock = SRWLOCK_INIT;

static void poll_note(uint32_t va, uint32_t addr, const char *device)
{
    unsigned i, h = (va * 2654435761u) >> 24;
    int seen = 0;

    AcquireSRWLockShared(&s_poll_lock);
    for (i = 0; i < POLL_SITES; i++) {
        uint32_t v = s_poll_sites[(h + i) % POLL_SITES];
        if (v == va || !v) {
            seen = v == va;
            break;
        }
    }
    ReleaseSRWLockShared(&s_poll_lock);
    if (seen || i == POLL_SITES)
        return;
    AcquireSRWLockExclusive(&s_poll_lock);
    for (i = 0; i < POLL_SITES; i++) {
        uint32_t *v = &s_poll_sites[(h + i) % POLL_SITES];
        if (*v == va)
            break;
        if (!*v) {
            *v = va;
            fprintf(stderr, "  [CPU] poll loop 0x%08X reads 0x%08X: %s%s\n",
                    va, addr, device ? "a device wait, " : "not a device wait",
                    device ? device : "");
            fflush(stderr);
            break;
        }
    }
    ReleaseSRWLockExclusive(&s_poll_lock);
}

/* RECOMP_POLL_EDGE: a loop that only reads `addr` and compares. A poll of
 * a register the device model answers slowly gives the CPU to a ready
 * thread (xbox_CpuDeviceWait); every other poll is a plain back edge, at
 * strict priority, as the console runs it. */
void xbox_GuestCpuPoll(uint32_t va, uint32_t addr)
{
    const char *device = xbox_DevicePollName(addr);

    poll_note(va, addr, device);
    if (device && xbox_DevicePollSlowNow(addr) && xbox_CpuDeviceWait(va))
        return;
    if (preempt_get())
        xbox_GuestCpuPreempt(va);
}

/* Guest code a bridge runs on a guest thread (an unwind handler, a
 * KeSynchronizeExecution routine, a worker run inline) is thread code on
 * the console too, so it holds the CPU; the bridge let go of it at the
 * call. 1 when this took it, for the leave. */
int xbox_GuestCpuEnterCallback(void)
{
    return xbox_CpuEnterCallback();
}

void xbox_GuestCpuLeaveCallback(int took)
{
    xbox_CpuLeaveCallback(took);
}

/* Beside the [NV2A] vblank line, once per 600 vblanks. */
void xbox_GuestCpuReport(void)
{
    xbox_CpuReport();
}

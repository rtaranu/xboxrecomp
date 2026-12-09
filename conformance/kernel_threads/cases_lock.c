/*
 * cases_lock.c - locks and other objects
 *
 * Critical sections, mutants, semaphores, priority inversion, the kernel's
 * read-write lock and critical region, thread-local slots. The cases that
 * need an interrupt routine or a DPC (cli/sti, KeSynchronizeExecution, a
 * list shared with a DPC) are in the interrupt slice.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdio.h>
#include <threads.h>

static CRITICAL_SECTION s_cs;
static HANDLE s_h, s_go;
static volatile LONG s_inside, s_together, s_a, s_b, s_flag;

/* --- critical section: contention at mixed priorities, with recursion --- */

#define CS_THREADS 6
#define CS_ROUNDS 20000

static const LONG CS_PRIO[CS_THREADS] = {-2, -1, 0, 0, 1, 2};

static DWORD __stdcall cs_worker(void *arg)
{
    int index = (int)(intptr_t)arg;
    WaitForSingleObject(s_go, INFINITE);
    for (int i = 0; i < CS_ROUNDS; i++) {
        EnterCriticalSection(&s_cs);
        if ((i & 7) == 0)
            EnterCriticalSection(&s_cs);
        if (s_inside++)
            s_together++;
        s_a++;
        s_b++;
        s_inside--;
        if ((i & 7) == 0)
            LeaveCriticalSection(&s_cs);
        LeaveCriticalSection(&s_cs);
        if ((i & 1023) == 0)
            g_progress[index] = i;
    }
    g_progress[index] = CS_ROUNDS;
    return 0;
}

static void cs_contention(void)
{
    const char *name = "lock.cs_contention";
    HANDLE t[CS_THREADS];
    InitializeCriticalSection(&s_cs);
    s_inside = s_together = s_a = s_b = 0;
    s_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    case_begin(name, CS_THREADS);
    for (int i = 0; i < CS_THREADS; i++)
        t[i] = spawn(cs_worker, (void *)(intptr_t)i, CS_PRIO[i], 0);
    SetEvent(s_go);
    int ended = 1;
    for (int i = 0; i < CS_THREADS; i++)
        ended &= join_for(t[i], 30000);
    case_end();
    CloseHandle(s_go);
    LONG want = CS_THREADS * CS_ROUNDS;
    int ok = ended && !s_together && s_a == want && s_b == want;
    report_line(name, "invariant", "%s together=%ld a=%ld b=%ld want=%ld%s",
                ok ? "ok" : "FAIL", (long)s_together, (long)s_a, (long)s_b,
                (long)want, ended ? "" : " stalled");
}

/* --- critical section: recursion and try-enter from another thread --- */

static volatile LONG s_try;

static DWORD __stdcall try_once(void *arg)
{
    (void)arg;
    s_try = TryEnterCriticalSection(&s_cs) ? 1 : 0;
    if (s_try)
        LeaveCriticalSection(&s_cs);
    return 0;
}

static LONG try_from_other(void)
{
    s_try = -1;
    join(spawn(try_once, NULL, 0, 0));
    return s_try;
}

static void cs_recursion(void)
{
    InitializeCriticalSection(&s_cs);
    LONG free0 = try_from_other();
    EnterCriticalSection(&s_cs);
    LONG self = TryEnterCriticalSection(&s_cs) ? 1 : 0;   /* now held twice */
    EnterCriticalSection(&s_cs);                        /* three times */
    LONG held3 = try_from_other();
    LeaveCriticalSection(&s_cs);
    LONG held2 = try_from_other();
    LeaveCriticalSection(&s_cs);
    LONG held1 = try_from_other();
    LeaveCriticalSection(&s_cs);
    LONG held0 = try_from_other();
    report_line("lock.cs_recursion", "exact",
                "free=%ld self_try=%ld held3=%ld held2=%ld held1=%ld held0=%ld",
                (long)free0, (long)self, (long)held3, (long)held2,
                (long)held1, (long)held0);
}

/* --- critical section: the order waiters get it ---
 * The caller (+3) holds it; x (-1), y (+1), z (0) start waiting in that
 * order; the caller lets go and blocks. */

static DWORD __stdcall cs_take(void *arg)
{
    EnterCriticalSection(&s_cs);
    trace((char)(intptr_t)arg);
    LeaveCriticalSection(&s_cs);
    return 0;
}

static void cs_order(void)
{
    trace_reset();
    InitializeCriticalSection(&s_cs);
    LONG old = set_self(3);
    EnterCriticalSection(&s_cs);
    HANDLE x = spawn(cs_take, (void *)(intptr_t)'x', -1, 0);
    settle();
    HANDLE y = spawn(cs_take, (void *)(intptr_t)'y', 1, 0);
    settle();
    HANDLE z = spawn(cs_take, (void *)(intptr_t)'z', 0, 0);
    settle();
    LeaveCriticalSection(&s_cs);
    trace('a');
    join(x);
    join(y);
    join(z);
    set_self(old);
    report_line("lock.cs_order", "exact", "trace=%s", trace_str());
}

/* --- mutant: recursion, a release by a thread that does not own it, the
 * owner ending while it holds it --- */

static volatile NTSTATUS s_st;
static volatile LONG s_prev;

static DWORD __stdcall release_other(void *arg)
{
    (void)arg;
    LONG prev = 99;
    s_st = NtReleaseMutant(s_h, &prev);
    s_prev = prev;
    return 0;
}

static DWORD __stdcall take_and_end(void *arg)
{
    (void)arg;
    WaitForSingleObject(s_h, INFINITE);
    return 0;
}

static void mutant(void)
{
    HANDLE h;
    NTSTATUS c = NtCreateMutant(&h, NULL, TRUE);
    s_h = h;
    DWORD w1 = WaitForSingleObject(h, 0);           /* owned twice */
    LONG p1 = 99, p2 = 99, p3 = 99;
    NTSTATUS r1 = NtReleaseMutant(h, &p1);
    join(spawn(release_other, NULL, 0, 0));
    NTSTATUS ro = s_st;
    LONG po = s_prev;
    NTSTATUS r2 = NtReleaseMutant(h, &p2);
    NTSTATUS r3 = NtReleaseMutant(h, &p3);          /* no longer owned */
    report_line("lock.mutant_calls", "exact",
                "create=0x%lx wait=0x%lx rel1=0x%lx prev1=%ld other=0x%lx "
                "prev_other=%ld rel2=0x%lx prev2=%ld rel3=0x%lx prev3=%ld",
                (unsigned long)c, (unsigned long)w1, (unsigned long)r1,
                (long)p1, (unsigned long)ro, (long)po, (unsigned long)r2,
                (long)p2, (unsigned long)r3, (long)p3);

    join(spawn(take_and_end, NULL, 0, 0));
    DWORD wa = WaitForSingleObject(h, 0);
    NTSTATUS ra = NtReleaseMutant(h, NULL);
    CloseHandle(h);
    report_line("lock.mutant_abandoned", "exact", "wait=0x%lx release=0x%lx",
                (unsigned long)wa, (unsigned long)ra);
}

/* --- semaphore: up to its limit and past it --- */

static void semaphore(void)
{
    HANDLE h;
    NTSTATUS c = NtCreateSemaphore(&h, NULL, 0, 2);
    LONG p1 = 99, p2 = 99, p3 = 99, p4 = 99;
    NTSTATUS r1 = NtReleaseSemaphore(h, 1, &p1);
    NTSTATUS r2 = NtReleaseSemaphore(h, 1, &p2);
    NTSTATUS r3 = NtReleaseSemaphore(h, 1, &p3);    /* past the limit */
    DWORD w1 = WaitForSingleObject(h, 0);
    DWORD w2 = WaitForSingleObject(h, 0);
    DWORD w3 = WaitForSingleObject(h, 0);           /* empty */
    NTSTATUS r4 = NtReleaseSemaphore(h, 3, &p4);    /* past it in one call */
    DWORD w4 = WaitForSingleObject(h, 0);
    CloseHandle(h);
    report_line("lock.semaphore", "exact",
                "create=0x%lx rel1=0x%lx prev1=%ld rel2=0x%lx prev2=%ld "
                "rel3=0x%lx prev3=%ld waits=%lu,%lu,%lu rel4=0x%lx prev4=%ld wait4=%lu",
                (unsigned long)c, (unsigned long)r1, (long)p1,
                (unsigned long)r2, (long)p2, (unsigned long)r3, (long)p3,
                (unsigned long)w1, (unsigned long)w2, (unsigned long)w3,
                (unsigned long)r4, (long)p4, (unsigned long)w4);
}

/* --- priority inversion ---
 * low (-2) holds the lock and is ready; high (+2) waits for it; middle (0)
 * spins 300 ticks with no kernel call. Does low get to run and let go
 * during middle's spin? */

static volatile LONG s_low_left;

static DWORD __stdcall inv_low(void *arg)
{
    (void)arg;
    EnterCriticalSection(&s_cs);
    s_flag = 1;
    WaitForSingleObject(s_go, INFINITE);
    for (volatile int i = 0; i < 100000; i++)
        ;
    s_low_left = 1;
    LeaveCriticalSection(&s_cs);
    return 0;
}

static DWORD __stdcall inv_high(void *arg)
{
    (void)arg;
    EnterCriticalSection(&s_cs);
    LeaveCriticalSection(&s_cs);
    return 0;
}

static volatile LONG s_left_during;

static DWORD __stdcall inv_middle(void *arg)
{
    (void)arg;
    DWORD t0 = KeTickCount;
    while (KeTickCount - t0 < 300)
        ;
    s_left_during = s_low_left;
    return 0;
}

static void inversion(void)
{
    InitializeCriticalSection(&s_cs);
    s_flag = s_low_left = s_left_during = 0;
    s_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    LONG old = set_self(3);
    HANDLE l = spawn(inv_low, NULL, -2, 0);
    settle();
    HANDLE h = spawn(inv_high, NULL, 2, 0);
    settle();
    SetEvent(s_go);
    HANDLE m = spawn(inv_middle, NULL, 0, 0);
    int ended = join_for(m, 10000) & join_for(h, 10000) & join_for(l, 10000);
    set_self(old);
    CloseHandle(s_go);
    report_line("lock.inversion", "exact", "holder_ran_during_spin=%s%s",
                s_left_during ? "yes" : "no", ended ? "" : " stalled");
}

/* --- the kernel's read-write lock: readers together, a writer alone ---
 * Readers sleep inside now and then, so others can join them. */

#define RW_READERS 3
#define RW_ROUNDS 2000

static ERWLOCK s_rw;
static volatile LONG s_readers, s_writers, s_max_readers, s_bad;

static DWORD __stdcall rw_reader(void *arg)
{
    int index = (int)(intptr_t)arg;
    for (int i = 0; i < RW_ROUNDS; i++) {
        ExAcquireReadWriteLockShared(&s_rw);
        LONG n = __atomic_add_fetch(&s_readers, 1, __ATOMIC_SEQ_CST);
        if (n > s_max_readers)
            s_max_readers = n;
        if (s_writers)
            __atomic_fetch_add(&s_bad, 1, __ATOMIC_SEQ_CST);
        if ((i & 63) == 0)
            Sleep(1);
        __atomic_sub_fetch(&s_readers, 1, __ATOMIC_SEQ_CST);
        ExReleaseReadWriteLock(&s_rw);
        g_progress[index] = i + 1;
    }
    return 0;
}

static DWORD __stdcall rw_writer(void *arg)
{
    int index = (int)(intptr_t)arg;
    for (int i = 0; i < RW_ROUNDS; i++) {
        ExAcquireReadWriteLockExclusive(&s_rw);
        if (__atomic_add_fetch(&s_writers, 1, __ATOMIC_SEQ_CST) != 1 || s_readers)
            __atomic_fetch_add(&s_bad, 1, __ATOMIC_SEQ_CST);
        if ((i & 63) == 0)
            Sleep(1);
        __atomic_sub_fetch(&s_writers, 1, __ATOMIC_SEQ_CST);
        ExReleaseReadWriteLock(&s_rw);
        g_progress[index] = i + 1;
    }
    return 0;
}

static void rwlock(void)
{
    const char *name = "lock.read_write";
    HANDLE t[RW_READERS + 1];
    ExInitializeReadWriteLock(&s_rw);
    s_readers = s_writers = s_max_readers = s_bad = 0;
    case_begin(name, RW_READERS + 1);
    for (int i = 0; i < RW_READERS; i++)
        t[i] = spawn(rw_reader, (void *)(intptr_t)i, 0, 0);
    t[RW_READERS] = spawn(rw_writer, (void *)(intptr_t)RW_READERS, 0, 0);
    int ended = 1;
    for (int i = 0; i <= RW_READERS; i++)
        ended &= join_for(t[i], 30000);
    case_end();
    report_line(name, "invariant", "%s overlaps=%ld readers_together=%s%s",
                ended && !s_bad ? "ok" : "FAIL", (long)s_bad,
                s_max_readers > 1 ? "yes" : "no", ended ? "" : " stalled");
}

/* --- a critical region holds off a suspend ---
 * The thread (-1) enters a critical region ('e'), waits for go, writes 'w'
 * and leaves it ('l'). The caller suspends it during the wait, sets go,
 * sleeps ('a') and resumes it. */

static DWORD __stdcall region_thread(void *arg)
{
    (void)arg;
    KeEnterCriticalRegion();
    trace('e');
    WaitForSingleObject(s_go, INFINITE);
    trace('w');
    KeLeaveCriticalRegion();
    trace('l');
    return 0;
}

static void critical_region(void)
{
    trace_reset();
    s_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    LONG old = set_self(2);
    HANDLE t = spawn(region_thread, NULL, -1, 0);
    settle();
    SuspendThread(t);
    SetEvent(s_go);
    settle();
    trace('a');
    ResumeThread(t);
    int ended = join_for(t, 5000);
    set_self(old);
    CloseHandle(s_go);
    report_line("lock.critical_region_suspend", "exact", "trace=%s%s",
                trace_str(), ended ? "" : " stalled");
}

/* --- thread-local data under churn: three waves of threads, each writing
 * and reading back its own values with yields between ---
 * Compiler thread-locals (the per-thread TLS block the kernel lays out),
 * not TlsAlloc: nxdk's FlsAlloc finds a free slot with `rep bsf`, which the
 * translator does not lift yet (README.md). */

#define TLS_SLOTS 4
#define TLS_THREADS 8
#define TLS_ROUNDS 5000

static thread_local uint32_t t_slot[TLS_SLOTS];
static volatile LONG s_tls_bad;

static DWORD __stdcall tls_worker(void *arg)
{
    uint32_t me = (uint32_t)(intptr_t)arg;
    for (int s = 0; s < TLS_SLOTS; s++)
        if (t_slot[s] != 0)             /* a new thread's block starts zeroed */
            __atomic_fetch_add(&s_tls_bad, 1, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < TLS_ROUNDS; i++) {
        for (int s = 0; s < TLS_SLOTS; s++)
            t_slot[s] = me << 24 | s << 16 | (i & 0xffff);
        if ((i & 15) == 0)
            Sleep(0);
        for (int s = 0; s < TLS_SLOTS; s++)
            if (t_slot[s] != (me << 24 | s << 16 | (i & 0xffff)))
                __atomic_fetch_add(&s_tls_bad, 1, __ATOMIC_SEQ_CST);
    }
    return 0;
}

static void tls_churn(void)
{
    s_tls_bad = 0;
    int ended = 1;
    for (int wave = 0; wave < 3; wave++) {
        HANDLE t[TLS_THREADS];
        for (int i = 0; i < TLS_THREADS; i++)
            t[i] = spawn(tls_worker, (void *)(intptr_t)(wave * TLS_THREADS + i + 1),
                         0, 0);
        for (int i = 0; i < TLS_THREADS; i++)
            ended &= join_for(t[i], 30000);
    }
    report_line("lock.tls_churn", "invariant", "%s mismatches=%ld%s",
                ended && !s_tls_bad ? "ok" : "FAIL", (long)s_tls_bad,
                ended ? "" : " stalled");
}

void cases_lock(void)
{
    cs_contention();
    cs_recursion();
    cs_order();
    mutant();
    semaphore();
    inversion();
    rwlock();
    critical_region();
    tls_churn();
}

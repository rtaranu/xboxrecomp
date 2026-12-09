/*
 * cases_io.c - waits on a device, blocking calls, APCs
 *
 * A thread at +1 spins, stalls or reads while a thread at the base counts:
 * the cases report whether the lower one ran meanwhile, and how long the
 * spinner took in ticks. File cases use E:\TDATA\kernel-threads\io.bin.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

static volatile LONG s_count, s_stop;

static DWORD __stdcall counter(void *arg)
{
    (void)arg;
    while (!s_stop)
        s_count++;
    return 0;
}

/* Runs `fn` on a thread at +1 with a counter at the base, the caller (+2)
 * blocked in the join; reports whether the counter moved while it ran. */
typedef void (*body_fn)(void);
static body_fn s_body;
static volatile LONG s_during, s_ticks;

static DWORD __stdcall body_thread(void *arg)
{
    (void)arg;
    LONG c0 = s_count;
    DWORD t0 = KeTickCount;
    s_body();
    s_ticks = KeTickCount - t0;
    s_during = s_count - c0;
    return 0;
}

static void beside_counter(const char *name, body_fn body)
{
    s_count = s_stop = 0;
    s_body = body;
    LONG old = set_self(2);
    HANDLE c = spawn(counter, NULL, 0, 0);
    HANDLE b = spawn(body_thread, NULL, 1, 0);
    int ended = join_for(b, 20000);
    s_stop = 1;
    join_for(c, 5000);
    set_self(old);
    report_line(name, "exact", "lower_ran=%s%s", s_during ? "yes" : "no",
                ended ? "" : " stalled");
    char m[96];
    snprintf(m, sizeof m, "%s.ticks", name);
    report_line(m, "measured", "ticks=%ld", (long)s_ticks);
}

/* --- KickOff's shape: spin on a word the vblank routine bumps --- */

static volatile LONG *s_vbl;

static void spin_on_vblank(void)
{
    for (int i = 0; i < 30; i++) {
        LONG c = *s_vbl;
        DWORD t0 = KeTickCount;
        while (*s_vbl == c && KeTickCount - t0 < 200)
            ;
    }
}

static void stall_processor(void)
{
    for (int i = 0; i < 300; i++)
        KeStallExecutionProcessor(1000);
}

static void counter_busy_wait(void)
{
    LARGE_INTEGER f = {.QuadPart = KeQueryPerformanceFrequency()};
    for (int i = 0; i < 300; i++) {
        LARGE_INTEGER t0 = {.QuadPart = KeQueryPerformanceCounter()};
        while (KeQueryPerformanceCounter() - t0.QuadPart < f.QuadPart / 1000)
            ;
    }
}

/* --- D3D's KickOff: set the PFB flush bit, spin until the GPU clears it --- */

#define NVREG(o) (*(volatile uint32_t *)(0xFD000000u + (o)))
#define PFB_WBC 0x100410u
#define PFB_WBC_FLUSH 0x10000u

static volatile LONG s_kick_timeouts;
static LONGLONG s_kick_max;

static void kick_flush(void)
{
    s_kick_timeouts = 0;
    s_kick_max = 0;
    for (int i = 0; i < 1000 && s_kick_timeouts < 3; i++) {
        LONGLONG t0 = KeQueryPerformanceCounter();
        DWORD k0 = KeTickCount;
        NVREG(PFB_WBC) |= PFB_WBC_FLUSH;
        while (NVREG(PFB_WBC) & PFB_WBC_FLUSH)
            if (KeTickCount - k0 >= 100) {      /* never cleared */
                s_kick_timeouts++;
                break;
            }
        LONGLONG d = KeQueryPerformanceCounter() - t0;
        if (d > s_kick_max)
            s_kick_max = d;
    }
}

/* --- file reads: plain, with an event, with a completion routine --- */

#define IO_FILE "E:\\TDATA\\kernel-threads\\io.bin"
#define IO_CHUNK 65536u
#define IO_CHUNKS 128u          /* 8 MB */

static uint8_t s_buf[IO_CHUNK];
static volatile LONG s_bad;

static uint8_t pattern(uint32_t chunk, uint32_t i)
{
    return (uint8_t)(chunk * 31u + i * 7u + (i >> 8));
}

static int write_file(void)
{
    HANDLE f = CreateFileA(IO_FILE, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    for (uint32_t c = 0; c < IO_CHUNKS; c++) {
        for (uint32_t i = 0; i < IO_CHUNK; i++)
            s_buf[i] = pattern(c, i);
        DWORD n = 0;
        WriteFile(f, s_buf, IO_CHUNK, &n, NULL);
    }
    CloseHandle(f);
    return 1;
}

static void check_chunk(uint32_t c)
{
    for (uint32_t i = 0; i < IO_CHUNK; i += 509)
        if (s_buf[i] != pattern(c, i)) {
            s_bad++;
            return;
        }
}

static void read_plain(void)
{
    HANDLE f = CreateFileA(IO_FILE, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    for (uint32_t c = 0; c < IO_CHUNKS; c++) {
        DWORD n = 0;
        if (!ReadFile(f, s_buf, IO_CHUNK, &n, NULL) || n != IO_CHUNK)
            s_bad++;
        else
            check_chunk(c);
    }
    CloseHandle(f);
}

static volatile LONG s_apc_runs, s_apc_bad;

static void __stdcall read_done(PVOID ctx, PIO_STATUS_BLOCK iosb, ULONG reserved)
{
    (void)reserved;
    s_apc_runs++;
    if ((uint32_t)(uintptr_t)ctx != 0x5100 + (uint32_t)s_apc_runs - 1
            || iosb->Information != IO_CHUNK)
        s_apc_bad++;
}

static void reads_with_event_and_apc(void)
{
    HANDLE f = CreateFileA(IO_FILE, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at = {.QuadPart = 5 * IO_CHUNK};
    memset(&iosb, 0, sizeof iosb);
    NTSTATUS st = NtReadFile(f, ev, NULL, NULL, &iosb, s_buf, IO_CHUNK, &at);
    if (st == STATUS_PENDING)
        WaitForSingleObject(ev, 5000);
    DWORD ev_state = WaitForSingleObject(ev, 0);
    check_chunk(5);
    report_line("io.read_with_event", "exact",
                "status=0x%lx iosb=0x%lx info=%lu event=%s data=%s",
                (unsigned long)st, (unsigned long)iosb.Status,
                (unsigned long)iosb.Information,
                ev_state == WAIT_OBJECT_0 ? "set" : "clear",
                s_bad ? "bad" : "ok");

    /* Four reads with a completion routine; the routine runs in an
     * alertable wait, once per read. */
    s_apc_runs = s_apc_bad = 0;
    IO_STATUS_BLOCK io[4];
    NTSTATUS rs[4];
    for (int i = 0; i < 4; i++) {
        LARGE_INTEGER off = {.QuadPart = (LONGLONG)i * IO_CHUNK};
        memset(&io[i], 0, sizeof io[i]);
        rs[i] = NtReadFile(f, NULL, read_done, (PVOID)(uintptr_t)(0x5100 + i),
                           &io[i], s_buf, IO_CHUNK, &off);
    }
    LONG before = s_apc_runs;
    LARGE_INTEGER to = {.QuadPart = -50 * 10000};
    ResetEvent(ev);
    NTSTATUS w1 = NtWaitForSingleObjectEx(ev, UserMode, TRUE, &to);
    LONG after1 = s_apc_runs;
    NTSTATUS w2 = NtWaitForSingleObjectEx(ev, UserMode, TRUE, &to);
    LONG after2 = s_apc_runs;
    CloseHandle(ev);
    CloseHandle(f);
    report_line("io.read_with_apc", "exact",
                "status=0x%lx before_wait=%ld wait1=0x%lx after1=%ld wait2=0x%lx "
                "after2=%ld bad=%ld",
                (unsigned long)rs[0], (long)before, (unsigned long)w1,
                (long)after1, (unsigned long)w2, (long)after2, (long)s_apc_bad);
}

/* --- APCs queued to a thread: in an alertable wait, a plain wait, running ---
 * 'w' the thread back from its wait, 'r' the routine, 'a' the caller after
 * a settle. */

static HANDLE s_go;

static void __stdcall apc_routine(PVOID a1, PVOID a2, PVOID a3)
{
    (void)a2; (void)a3;
    trace((char)(uintptr_t)a1);
}

static volatile NTSTATUS s_wait_st;

static DWORD __stdcall alertable_waiter(void *arg)
{
    s_wait_st = NtWaitForSingleObjectEx(s_go, UserMode, arg != NULL, NULL);
    trace('w');
    if (arg != NULL && s_wait_st != STATUS_SUCCESS)
        NtWaitForSingleObjectEx(s_go, UserMode, FALSE, NULL);
    return 0;
}

static DWORD __stdcall running(void *arg)
{
    (void)arg;
    while (!s_stop)
        ;
    trace('w');
    SleepEx(0, TRUE);
    trace('s');
    return 0;
}

static void apc_case(const char *name, int how)
{
    trace_reset();
    s_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    s_stop = 0;
    s_wait_st = -1;
    HANDLE t = how == 2 ? spawn(running, NULL, -1, 0)
                        : spawn(alertable_waiter, how == 0 ? (void *)1 : NULL, 0, 0);
    settle();
    NTSTATUS q = NtQueueApcThread(t, apc_routine, (PVOID)'r', NULL, NULL);
    settle();
    trace('a');
    SetEvent(s_go);
    s_stop = 1;
    int ended = join_for(t, 5000);
    CloseHandle(s_go);
    report_line(name, "exact", "queue=0x%lx wait=0x%lx trace=%s%s",
                (unsigned long)q, (unsigned long)s_wait_st, trace_str(),
                ended ? "" : " stalled");
}

/* --- sleeps: 1 ms in a loop, and 0 --- */

static void sleeps(void)
{
    DWORD t0 = KeTickCount;
    for (int i = 0; i < 100; i++)
        Sleep(1);
    DWORD one = KeTickCount - t0;
    t0 = KeTickCount;
    for (int i = 0; i < 10000; i++)
        Sleep(0);
    DWORD zero = KeTickCount - t0;
    report_line("io.sleep_1ms", "measured", "ticks_per_100=%lu", (unsigned long)one);
    report_line("io.sleep_0", "measured", "ticks_per_10000=%lu", (unsigned long)zero);
}

void cases_io(void)
{
    s_vbl = irq_vblank_counter();
    if (s_vbl)
        beside_counter("io.spin_on_vblank_word", spin_on_vblank);
    beside_counter("io.stall_processor", stall_processor);
    beside_counter("io.counter_busy_wait", counter_busy_wait);
    beside_counter("io.kick_flush", kick_flush);
    report_line("io.kick_flush.cleared", "exact", "timeouts=%ld",
                (long)s_kick_timeouts);
    report_line("io.kick_flush.longest", "measured", "us=%ld",
                (long)(s_kick_max * 1000000 / KeQueryPerformanceFrequency()));

    s_bad = 0;
    if (!write_file()) {
        report_line("io.file", "invariant", "FAIL cannot create " IO_FILE);
    } else {
        beside_counter("io.read_plain", read_plain);
        report_line("io.read_plain.data", "invariant", "%s bad=%ld",
                    s_bad ? "FAIL" : "ok", (long)s_bad);
        reads_with_event_and_apc();
        DeleteFileA(IO_FILE);
    }

    apc_case("io.apc_alertable_wait", 0);
    apc_case("io.apc_plain_wait", 1);
    apc_case("io.apc_running", 2);
    sleeps();
}

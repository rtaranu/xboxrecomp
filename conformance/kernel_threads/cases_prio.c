/*
 * cases_prio.c - the main thread's own priority (v10)
 *
 * Eight cases differ from the console only by the main thread's priority:
 * the console's reads 8 on base 8 where ours reads 9, and after lowering
 * its base to 7 the console's reads 8 where ours reads 7. These cases read
 * the main thread's thread object around each thing it does: at start, after
 * each kind of I/O and output, after a result line, and while it lowers and
 * raises its base with and without a boost. They run last, so every earlier
 * line is as in v9.
 *
 * Every value is read into memory first and printed afterwards, since a
 * result line is itself I/O.
 */
#include "cases.h"
#include "report.h"
#include "util.h"

#include <hal/debug.h>
#include <stdio.h>

/* --- the main thread's state at a moment --- */

typedef struct {
    int pri, base, dec, disable, sat;
    long quantum;
    DWORD tick;
} snap_t;

static void snap(snap_t *s)
{
    PKTHREAD me = KeGetCurrentThread();
    s->pri = me->Priority;
    s->base = me->BasePriority;
    s->dec = me->PriorityDecrement;
    s->disable = me->DisableBoost;
    s->sat = me->Saturation;
    s->quantum = me->Quantum;
    s->tick = KeTickCount;
}

/* main.c's snapshots: 0 at entry, 1 after the results file opens, 2 after
 * the begin line. Reads only, no kernel call, so no earlier line moves. */
static snap_t s_start[3];

void prio_snap(int slot)
{
    if (slot >= 0 && slot < 3)
        snap(&s_start[slot]);
}

static void report_snap(const char *name, const snap_t *s)
{
    report_line(name, "exact", "pri=%d base=%d dec=%d disable=%d sat=%d",
                s->pri, s->base, s->dec, s->disable, s->sat);
}

/* Spins with no kernel call until Priority is back at the base (my limit:
 * 300 ticks). Returns the ticks it took, or -1 at the limit. */
#define DROP_LIMIT 300

static long spin_to_base(void)
{
    PKTHREAD me = KeGetCurrentThread();
    DWORD t0 = KeTickCount;
    while (me->Priority != me->BasePriority) {
        if (KeTickCount - t0 >= DROP_LIMIT)
            return -1;
    }
    return (long)(KeTickCount - t0);
}

/* --- after each kind of call the main thread makes --- */

enum { C_WRITE, C_FLUSH, C_READ, C_DBGPRINT, C_SCREEN, C_LINE, C_JOIN,
       C_SLEEP0, C_SLEEP1, C_COUNT };
static const char *const CALL_NAME[C_COUNT] = {
    "write", "flush", "read", "dbgprint", "screen", "line", "join",
    "sleep0", "sleep1"};

static HANDLE s_io;
static char s_io_buf[4096];

static DWORD __stdcall nothing(void *arg) { (void)arg; return 0; }

/* One call, as the main thread makes it. C_LINE is what a result line does
 * (report.c's emit), aimed at the probe file instead of the results file. */
static void do_call(int c)
{
    DWORD n;
    IO_STATUS_BLOCK iosb;

    switch (c) {
    case C_WRITE:    WriteFile(s_io, s_io_buf, 64, &n, NULL); break;
    case C_FLUSH:    NtFlushBuffersFile(s_io, &iosb); break;
    case C_READ:     SetFilePointer(s_io, 0, NULL, FILE_BEGIN);
                     ReadFile(s_io, s_io_buf, 64, &n, NULL); break;
    case C_DBGPRINT: DbgPrint("prio.call dbgprint"); break;
    case C_SCREEN:   debugPrint("prio.call screen\n"); break;
    case C_LINE:     WriteFile(s_io, "prio.call line", 14, &n, NULL);
                     WriteFile(s_io, "\r\n", 2, &n, NULL);
                     NtFlushBuffersFile(s_io, &iosb);
                     DbgPrint("prio.call line");
                     debugPrint("prio.call line\n");
                     break;
    case C_JOIN:     join(spawn(nothing, NULL, -1, 0)); break;
    case C_SLEEP0:   Sleep(0); break;
    case C_SLEEP1:   Sleep(1); break;
    }
}

typedef struct {
    long cleared;       /* ticks the boost took to wear off before the call */
    snap_t before, after;
    long drop;          /* ticks until the boost the call gave wore off */
} call_t;

static void after_calls(void)
{
    call_t r[C_COUNT];
    DWORD n;

    s_io = CreateFileA("E:\\TDATA\\kernel-threads\\prio.bin",
                       GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (s_io == INVALID_HANDLE_VALUE) {
        report_line("prio.call", "exact", "no file");
        return;
    }
    WriteFile(s_io, s_io_buf, sizeof s_io_buf, &n, NULL);
    for (int c = 0; c < C_COUNT; c++) {
        r[c].cleared = spin_to_base();
        snap(&r[c].before);
        do_call(c);
        snap(&r[c].after);
        r[c].drop = r[c].after.pri != r[c].after.base ? spin_to_base() : 0;
    }
    CloseHandle(s_io);

    char name[64];
    for (int c = 0; c < C_COUNT; c++) {
        const call_t *x = &r[c];
        snprintf(name, sizeof name, "prio.call.%s", CALL_NAME[c]);
        report_line(name, "exact",
                    "cleared=%s before=%d after=%d base=%d dec=%d disable=%d",
                    x->cleared < 0 ? "no" : "yes", x->before.pri, x->after.pri,
                    x->after.base, x->after.dec, x->after.disable);
        snprintf(name, sizeof name, "prio.call.%s.ticks", CALL_NAME[c]);
        report_line(name, "measured", "call=%lu drop=%ld q_before=%ld q_after=%ld",
                    (unsigned long)(x->after.tick - x->before.tick), x->drop,
                    x->before.quantum, x->after.quantum);
    }
}

/* --- a real result line: the main thread before and after one --- */

static void after_line(void)
{
    snap_t before, after;
    long cleared = spin_to_base();
    snap(&before);
    report_line("prio.line.before", "exact", "cleared=%s pri=%d base=%d",
                cleared < 0 ? "no" : "yes", before.pri, before.base);
    snap(&after);
    long drop = after.pri != after.base ? spin_to_base() : 0;
    report_line("prio.line.after", "exact", "pri=%d base=%d dec=%d",
                after.pri, after.base, after.dec);
    report_line("prio.line.after.ticks", "measured", "call=%lu drop=%ld",
                (unsigned long)(after.tick - before.tick), drop);
}

/* --- lowering and raising the base, boosted and not --- */

typedef struct { int pri, base; } pb_t;

static pb_t pb_now(PKTHREAD k)
{
    pb_t v = {k->Priority, k->BasePriority};
    return v;
}

/* The main thread: boosted by a write (as its result lines boost it), then
 * the base down one and back; then the same once the boost has worn off. */
static void main_base_moves(void)
{
    PKTHREAD me = KeGetCurrentThread();
    pb_t v[6];
    long cleared[2];
    DWORD n;

    HANDLE f = CreateFileA("E:\\TDATA\\kernel-threads\\prio.bin",
                           GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    cleared[0] = spin_to_base();
    if (f != INVALID_HANDLE_VALUE)
        WriteFile(f, s_io_buf, 64, &n, NULL);
    v[0] = pb_now(me);
    set_self(-1);
    v[1] = pb_now(me);
    set_self(0);
    v[2] = pb_now(me);
    cleared[1] = spin_to_base();
    v[3] = pb_now(me);
    set_self(-1);
    v[4] = pb_now(me);
    set_self(0);
    v[5] = pb_now(me);
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);

    report_line("prio.base.main_boosted", "exact",
                "cleared=%s write=%d/%d down=%d/%d back=%d/%d",
                cleared[0] < 0 ? "no" : "yes", v[0].pri, v[0].base,
                v[1].pri, v[1].base, v[2].pri, v[2].base);
    report_line("prio.base.main_plain", "exact",
                "cleared=%s start=%d/%d down=%d/%d back=%d/%d",
                cleared[1] < 0 ? "no" : "yes", v[3].pri, v[3].base,
                v[4].pri, v[4].base, v[5].pri, v[5].base);
}

/* A fresh thread at the base, boosts allowed, woken with an increment of 4
 * (12 on base 8), moves its own base: down one, back, up two, back. */
static KEVENT s_kev;
static pb_t s_fresh[5];

static DWORD __stdcall base_mover(void *arg)
{
    (void)arg;
    PKTHREAD me = KeGetCurrentThread();
    KeWaitForSingleObject(&s_kev, Executive, KernelMode, FALSE, NULL);
    s_fresh[0] = pb_now(me);
    set_self(-1);
    s_fresh[1] = pb_now(me);
    set_self(0);
    s_fresh[2] = pb_now(me);
    set_self(2);
    s_fresh[3] = pb_now(me);
    set_self(0);
    s_fresh[4] = pb_now(me);
    return 0;
}

static void fresh_base_moves(void)
{
    KeInitializeEvent(&s_kev, SynchronizationEvent, FALSE);
    HANDLE h = spawn(base_mover, NULL, 0, 1);
    PKTHREAD k = kthread_of(h);
    if (k)
        KeSetDisableBoostThread(k, FALSE);
    ResumeThread(h);
    settle();
    KeSetEvent(&s_kev, 4, FALSE);
    join(h);
    report_line("prio.base.fresh_boosted", "exact",
                "woken=%d/%d down=%d/%d back=%d/%d up2=%d/%d back=%d/%d",
                s_fresh[0].pri, s_fresh[0].base, s_fresh[1].pri, s_fresh[1].base,
                s_fresh[2].pri, s_fresh[2].base, s_fresh[3].pri, s_fresh[3].base,
                s_fresh[4].pri, s_fresh[4].base);
}

void cases_prio(void)
{
    snap_t now;
    snap(&now);
    report_snap("prio.main.entry", &s_start[0]);
    report_snap("prio.main.opened", &s_start[1]);
    report_snap("prio.main.begun", &s_start[2]);
    report_snap("prio.main.at_prio", &now);
    after_calls();
    after_line();
    main_base_moves();
    fresh_base_moves();
}

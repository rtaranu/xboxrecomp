/*
 * cases_atomic.c - one instruction is atomic (guarantee 1)
 *
 * Four threads of one priority run the same instruction on one word. On the
 * console one CPU runs one instruction at a time, so no update is lost with
 * or without a lock prefix: every total is exact and every thread always
 * finds its own bit as it left it.
 */
#include "cases.h"
#include "report.h"

#include <windows.h>

#define THREADS 4
#define ROUNDS  (8u << 20)

uint32_t op_inc(volatile void *, uint32_t, uint32_t);
uint32_t op_dec(volatile void *, uint32_t, uint32_t);
uint32_t op_add(volatile void *, uint32_t, uint32_t);
uint32_t op_sub(volatile void *, uint32_t, uint32_t);
uint32_t op_xadd(volatile void *, uint32_t, uint32_t);
uint32_t op_cmpxchg(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_inc(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_dec(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_add(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_sub(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_xadd(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_cmpxchg(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_cmpxchg8b(volatile void *, uint32_t, uint32_t);
uint32_t op_or_and(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_or_and(volatile void *, uint32_t, uint32_t);
uint32_t op_xor(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_xor(volatile void *, uint32_t, uint32_t);
uint32_t op_bts_btr(volatile void *, uint32_t, uint32_t);
uint32_t op_lock_bts_btr(volatile void *, uint32_t, uint32_t);
uint32_t op_xchg_lock(volatile void *, uint32_t, uint32_t);

static volatile uint32_t s_word __attribute__((aligned(64)));
static volatile uint64_t s_word64 __attribute__((aligned(64)));
static volatile uint32_t s_spin[3] __attribute__((aligned(64)));

static uint32_t run_all(const char *name, op_fn fn, volatile void *word,
                        int bitwise)
{
    job_t jobs[THREADS];
    case_begin(name, THREADS);
    for (int i = 0; i < THREADS; i++) {
        jobs[i].fn = fn;
        jobs[i].word = word;
        jobs[i].rounds = ROUNDS;
        jobs[i].arg = bitwise == 1 ? (1u << (i * 8)) : (uint32_t)(i * 8);
        jobs[i].index = i;
        jobs[i].misses = 0;
    }
    run_jobs(jobs, THREADS, THREAD_PRIORITY_NORMAL);
    case_end();
    uint32_t misses = 0;
    for (int i = 0; i < THREADS; i++)
        misses += jobs[i].misses;
    return misses;
}

static void count_case(const char *name, op_fn fn, int32_t step)
{
    s_word = 0;
    run_all(name, fn, &s_word, 0);
    uint32_t want = (uint32_t)step * THREADS * ROUNDS;
    uint32_t got = s_word;
    if (got == want)
        report_line(name, "invariant", "ok total=0x%08lx", (unsigned long)got);
    else
        report_line(name, "invariant", "FAIL total=0x%08lx want=0x%08lx",
                    (unsigned long)got, (unsigned long)want);
}

/* bitwise 1: arg is a mask, 2: arg is a bit number. */
static void bits_case(const char *name, op_fn fn, int bitwise)
{
    s_word = 0;
    uint32_t misses = run_all(name, fn, &s_word, bitwise);
    uint32_t left = s_word;
    if (misses == 0 && left == 0)
        report_line(name, "invariant", "ok misses=0 word=0");
    else
        report_line(name, "invariant", "FAIL misses=%lu word=0x%08lx",
                    (unsigned long)misses, (unsigned long)left);
}

static void cmpxchg8b_case(void)
{
    const char *name = "atomic.lock.cmpxchg8b";
    /* The low word starts near its top so the carry into the high word
     * happens during the run. */
    const uint64_t start = 0x00000000fff00000ull;
    s_word64 = start;
    run_all(name, op_lock_cmpxchg8b, &s_word64, 0);
    uint64_t want = start + (uint64_t)THREADS * ROUNDS;
    uint64_t got = s_word64;
    if (got == want)
        report_line(name, "invariant", "ok total=0x%08lx%08lx",
                    (unsigned long)(got >> 32), (unsigned long)got);
    else
        report_line(name, "invariant", "FAIL total=0x%08lx%08lx want=0x%08lx%08lx",
                    (unsigned long)(got >> 32), (unsigned long)got,
                    (unsigned long)(want >> 32), (unsigned long)want);
}

static void xchg_lock_case(void)
{
    const char *name = "atomic.xchg.spinlock";
    s_spin[0] = s_spin[1] = s_spin[2] = 0;
    uint32_t misses = run_all(name, op_xchg_lock, s_spin, 0);
    uint32_t want = THREADS * ROUNDS;
    if (misses == 0 && s_spin[0] == 0 && s_spin[1] == want && s_spin[2] == want)
        report_line(name, "invariant", "ok inside_together=0 total=0x%08lx",
                    (unsigned long)want);
    else
        report_line(name, "invariant",
                    "FAIL inside_together=%lu a=0x%08lx b=0x%08lx want=0x%08lx",
                    (unsigned long)misses, (unsigned long)s_spin[1],
                    (unsigned long)s_spin[2], (unsigned long)want);
}

void cases_atomic(void)
{
    count_case("atomic.plain.inc", op_inc, 1);
    count_case("atomic.plain.dec", op_dec, -1);
    count_case("atomic.plain.add", op_add, 3);
    count_case("atomic.plain.sub", op_sub, -3);
    count_case("atomic.plain.xadd", op_xadd, 1);
    count_case("atomic.plain.cmpxchg", op_cmpxchg, 1);
    bits_case("atomic.plain.or_and", op_or_and, 1);
    bits_case("atomic.plain.xor", op_xor, 1);
    bits_case("atomic.plain.bts_btr", op_bts_btr, 2);

    count_case("atomic.lock.inc", op_lock_inc, 1);
    count_case("atomic.lock.dec", op_lock_dec, -1);
    count_case("atomic.lock.add", op_lock_add, 3);
    count_case("atomic.lock.sub", op_lock_sub, -3);
    count_case("atomic.lock.xadd", op_lock_xadd, 1);
    count_case("atomic.lock.cmpxchg", op_lock_cmpxchg, 1);
    cmpxchg8b_case();
    bits_case("atomic.lock.or_and", op_lock_or_and, 1);
    bits_case("atomic.lock.xor", op_lock_xor, 1);
    bits_case("atomic.lock.bts_btr", op_lock_bts_btr, 2);
    xchg_lock_case();
}

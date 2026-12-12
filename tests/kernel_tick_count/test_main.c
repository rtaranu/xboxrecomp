/*
 * KeTickCount (xbox_TickCountNow) and KeInterruptTime
 * (xbox_KeQueryInterruptTime) count as the console's clock interrupt does:
 * 1 ms steps from the kernel's start for this title.
 *
 *   1. The first read is 0 or 1 ms: the clocks start at it.
 *   2. Read in a spin over 50 ms of the host's own clock, the tick count
 *      never goes back and takes at least 25 values (15.6 ms steps would
 *      give 4).
 *   3. The interrupt time is a whole number of milliseconds in 100 ns units,
 *      and the tick count's within one step.
 *   4. xbox_KernelClocksNow, what the three variables are published from,
 *      gives a tick count and interrupt time that agree exactly, and a
 *      system time between two KeQuerySystemTime calls around it.
 *   5. KeQueryPerformanceCounter counts from the same start: under a
 *      second of its own frequency here, and it never goes back.
 *
 * All hold under load: a spin taken off the CPU sees fewer values, and 25
 * of 50 leaves room for that.
 */
#include "kernel.h"
#include "platform/host_time.h"

#include <stdio.h>

typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

static int failures;

static void check(int ok, const char *what, long long got)
{
    printf("  %-60s %s", what, ok ? "PASS" : "FAIL");
    if (!ok) printf(" (got %lld)", got);
    putchar('\n');
    if (!ok) failures++;
}

int main(void)
{
    ULONG first = xbox_TickCountNow();
    uint64_t end = xbox_HostNowNs() + 50000000ull;
    ULONG last = first, now;
    int values = 1, backwards = 0;
    ULONGLONG it;
    long long diff;

    check(first <= 1, "starts at 0 ms", first);

    while (xbox_HostNowNs() < end) {
        now = xbox_TickCountNow();
        if ((LONG)(now - last) < 0)
            backwards++;
        else if (now != last)
            values++;
        last = now;
    }
    check(backwards == 0, "never goes back", backwards);
    check(values >= 25, "at least 25 values in 50 ms", values);
    printf("  (%d values)\n", values);

    it = xbox_KeQueryInterruptTime();
    now = xbox_TickCountNow();
    check(it % 10000 == 0, "interrupt time in whole ms", (long long)(it % 10000));
    diff = (long long)now - (long long)(it / 10000);
    check(diff >= 0 && diff <= 1, "interrupt time on the tick count", diff);

    {
        LARGE_INTEGER before, after;
        ULONG tick;
        ULONGLONG itime, stime;

        xbox_KeQuerySystemTime(&before);
        xbox_KernelClocksNow(&tick, &itime, &stime);
        xbox_KeQuerySystemTime(&after);
        check(itime == (ULONGLONG)tick * 10000ull,
              "one reading: interrupt time is the tick count",
              (long long)itime - (long long)tick * 10000);
        check((LONGLONG)stime >= before.QuadPart
                  && (LONGLONG)stime <= after.QuadPart,
              "one reading: system time between the calls around it",
              (long long)stime - before.QuadPart);
    }

    {
        LARGE_INTEGER p0 = xbox_KeQueryPerformanceCounter();
        LARGE_INTEGER p1 = xbox_KeQueryPerformanceCounter();
        LARGE_INTEGER f = xbox_KeQueryPerformanceFrequency();
        check(p0.QuadPart >= 0 && p0.QuadPart < f.QuadPart,
              "performance counter from the start: under 1 s",
              (long long)p0.QuadPart);
        check(p1.QuadPart >= p0.QuadPart, "performance counter never goes back",
              (long long)(p1.QuadPart - p0.QuadPart));
    }

    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}

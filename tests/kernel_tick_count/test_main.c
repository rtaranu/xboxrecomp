/*
 * KeTickCount's value (xbox_TickCountNow) moves in 1 ms steps, as the
 * console's clock interrupt adds them, on the epoch GetTickCount has:
 *
 *   1. Read in a spin over 50 ms of the host's own clock, it never goes
 *      back and takes at least 25 values (15.6 ms steps would give 4).
 *   2. It is within 100 ms of GetTickCount64.
 *
 * Both hold under load: a spin taken off the CPU sees fewer values, and 25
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
    uint64_t end = xbox_HostNowNs() + 50000000ull;
    ULONG last = xbox_TickCountNow(), now;
    int values = 1, backwards = 0;
    long long diff;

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

    diff = (LONG)(xbox_TickCountNow() - (ULONG)GetTickCount64());
    check(diff > -100 && diff < 100, "within 100 ms of GetTickCount64", diff);

    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}

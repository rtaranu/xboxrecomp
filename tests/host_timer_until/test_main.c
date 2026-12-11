/*
 * The timer thread's exact sleep (xbox_HostTimerSleepUntilNs).
 *
 * It never returns before its deadline unless a wake ends it, with and
 * without the polled stretch, including a stretch longer than the whole
 * wait; a deadline already past returns at once; and a wake ends it early,
 * whether it lands before the sleep or would land in the polled stretch.
 * How close to the deadline it returns is the host's business and is not
 * tested: only bounds a loaded machine keeps by seconds.
 */
#include "host_time.h"

#include <stdio.h>

#define MS 1000000ull

static int failures;

static void check(int ok, const char *what)
{
    printf("  %-62s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok) failures++;
}

int main(void)
{
    uint64_t t, d;

    printf("exact sleep\n");
    d = xbox_HostNowNs() + 20 * MS;
    xbox_HostTimerSleepUntilNs(d, 1 * MS);
    check(xbox_HostNowNs() >= d, "sleep, then poll: not back before the deadline");

    d = xbox_HostNowNs() + 20 * MS;
    xbox_HostTimerSleepUntilNs(d, 0);
    check(xbox_HostNowNs() >= d, "no polled stretch: not back before the deadline");

    d = xbox_HostNowNs() + 5 * MS;
    xbox_HostTimerSleepUntilNs(d, 50 * MS);
    check(xbox_HostNowNs() >= d, "polled all the way: not back before the deadline");

    t = xbox_HostNowNs();
    xbox_HostTimerSleepUntilNs(t - 1 * MS, 1 * MS);
    check(xbox_HostNowNs() - t < 2000 * MS, "a deadline already past returns at once");

    printf("wake\n");
    xbox_HostTimerWake();
    t = xbox_HostNowNs();
    xbox_HostTimerSleepUntilNs(t + 10000 * MS, 1 * MS);
    check(xbox_HostNowNs() - t < 5000 * MS, "a wake before the sleep ends it");

    xbox_HostTimerWake();
    t = xbox_HostNowNs();
    xbox_HostTimerSleepUntilNs(t + 10000 * MS, 20000 * MS);
    check(xbox_HostNowNs() - t < 5000 * MS, "a wake ends the polled stretch");

    d = xbox_HostNowNs() + 20 * MS;
    xbox_HostTimerSleepUntilNs(d, 1 * MS);
    check(xbox_HostNowNs() >= d, "the wake was taken: the next sleep is whole");

    /* A wake that ends the sleep as the polled stretch is about to start:
     * the sleep takes it, and the clock no longer tells it from the sleep's
     * own end. The sleep is 0 to 20 us here, in 50 ns steps, so some of the
     * rounds come back from it past the stretch's start. */
    {
        int i, late = 0;

        for (i = 0; i < 400; i++) {
            xbox_HostTimerWake();
            t = xbox_HostNowNs();
            xbox_HostTimerSleepUntilNs(t + 200 * MS + (uint64_t)i * 50, 200 * MS);
            late += xbox_HostNowNs() - t >= 100 * MS;
        }
        check(late == 0, "a wake at the polled stretch's start ends it");
    }

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}

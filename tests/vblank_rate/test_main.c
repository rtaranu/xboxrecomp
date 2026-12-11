/*
 * The vblank rate's rule (vblank_rate.c).
 *
 * The rate follows the display mode as a console's does: 60/1.001 Hz in
 * 480i and 480p, 60 Hz in 720p and 1080i, and still 60 in the modes nobody
 * measured (50 Hz, VGA). RECOMP_VBLANK_HZ replaces it when it is a rate from
 * 10 to 240, and RECOMP_VBLANK_SPIN_US is a whole number from 0 to 5000 or
 * the default. Then the schedule: exact over whole seconds, each gap within a
 * nanosecond of the period, no overflow on a long run, and what the rate is
 * for: a title that runs one 1/60 s step per 1/60 s on its clock gets a step
 * on every frame at 60/1.001 Hz.
 */
#include "vblank_rate.h"

#include <stdio.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("  %-62s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok) failures++;
}

static int is(XboxVblankRate r, uint32_t num, uint32_t den)
{
    return r.num == num && r.den == den;
}

static int ntsc(uint32_t mode) { return is(xbox_VblankRate(mode, NULL), 60000, 1001); }
static int sixty(uint32_t mode) { return is(xbox_VblankRate(mode, NULL), 60, 1); }

/* Gaps between vblanks 0..n: 1 when each is lo or lo + 1 ns. */
static int gaps(XboxVblankRate r, uint64_t n, uint64_t lo)
{
    uint64_t i, last = xbox_VblankDueNs(0, 0, r);

    for (i = 1; i <= n; i++) {
        uint64_t due = xbox_VblankDueNs(0, i, r);

        if (due - last != lo && due - last != lo + 1)
            return 0;
        last = due;
    }
    return 1;
}

int main(void)
{
    static const XboxVblankRate r5994 = { 60000, 1001 }, r60 = { 60, 1 };
    uint64_t i, steps = 0, none = 0, two = 0, more = 0;

    printf("vblank rate\n");
    check(ntsc(0), "no mode set yet: 60/1.001 Hz");
    check(ntsc(0x04010101) && ntsc(0x04020202) && ntsc(0x20010101),
          "480i, standard and SCART packs: 60/1.001 Hz");
    check(ntsc(0x0801010D) && ntsc(0x0802020E), "480i, HD pack: 60/1.001 Hz");
    check(ntsc(0x1801010D), "the widescreen bit does not change it");
    check(ntsc(0x88070701) && ntsc(0x88080801), "480p: 60/1.001 Hz");
    check(sixty(0x880B0A02), "720p: 60 Hz");
    check(sixty(0x880E0C03), "1080i: 60 Hz");
    check(sixty(0x44030307) && sixty(0x48030314) && sixty(0x60030307),
          "50 Hz modes, not measured: 60 Hz as before");
    check(sixty(0xC0060601), "VGA, not measured: 60 Hz as before");

    check(is(xbox_VblankRate(0x0801010D, "59.94"), 59940, 1000)
          && is(xbox_VblankRate(0x880B0A02, "59.94"), 59940, 1000),
          "RECOMP_VBLANK_HZ=59.94 in any mode");
    check(is(xbox_VblankRate(0, "50"), 50000, 1000)
          && is(xbox_VblankRate(0, "10"), 10000, 1000)
          && is(xbox_VblankRate(0, "240"), 240000, 1000),
          "RECOMP_VBLANK_HZ=50, 10, 240");
    check(is(xbox_VblankRate(0x880B0A02, ""), 60, 1)
          && is(xbox_VblankRate(0x880B0A02, "fast"), 60, 1)
          && is(xbox_VblankRate(0x880B0A02, "59.94Hz"), 60, 1)
          && is(xbox_VblankRate(0x880B0A02, "9.9"), 60, 1)
          && is(xbox_VblankRate(0x880B0A02, "241"), 60, 1),
          "empty, not a number or out of range: the mode's rate");

    printf("polled stretch\n");
    {
        int bad = 1, b[6];

        check(xbox_VblankSpinUs(NULL, &bad) == 750 && !bad
              && xbox_VblankSpinUs("", &bad) == 750 && !bad
              && xbox_VblankSpinUs(NULL, NULL) == 750,
              "RECOMP_VBLANK_SPIN_US unset or empty: 750");
        check(xbox_VblankSpinUs("0", &b[0]) == 0 && xbox_VblankSpinUs("300", &b[1]) == 300
              && xbox_VblankSpinUs("5000", &b[2]) == 5000 && !b[0] && !b[1] && !b[2],
              "0, 300, 5000: as given");
        check(xbox_VblankSpinUs("5001", &b[0]) == 750 && xbox_VblankSpinUs("750us", &b[1]) == 750
              && xbox_VblankSpinUs("off", &b[2]) == 750 && xbox_VblankSpinUs("-1", &b[3]) == 750
              && xbox_VblankSpinUs(" 5", &b[4]) == 750
              && xbox_VblankSpinUs("99999999999999999999", &b[5]) == 750
              && b[0] && b[1] && b[2] && b[3] && b[4] && b[5],
              "over 5000 or not a whole number: 750, and said");
    }

    printf("schedule\n");
    check(xbox_VblankDueNs(5, 0, r5994) == 5 && xbox_VblankDueNs(5, 0, r60) == 5,
          "vblank 0 is due at the start");
    check(xbox_VblankDueNs(7, 60, r60) == 7 + 1000000000ull, "60 Hz: 60 in one second");
    check(xbox_VblankDueNs(7, 60000, r5994) == 7 + 1001000000000ull,
          "60/1.001 Hz: 60000 in 1001 seconds");
    check(gaps(r60, 600, 16666666), "60 Hz: every gap 16.666666 or 16.666667 ms");
    check(gaps(r5994, 120000, 16683333), "60/1.001 Hz: every gap 16.683333 or 16.683334 ms");
    check(xbox_VblankDueNs(0, 60000ull * 5000000, r5994) == 1001000000000ull * 5000000
          && xbox_VblankDueNs(0, 60ull * 5000000000ull, r60) == 5000000000ull * 1000000000ull,
          "a run of 150 years does not overflow");

    /* A title's step counter: each frame it adds the time since the last
     * vblank and runs a step for each whole 1/60 s gathered. */
    {
        uint64_t acc = 0, last = 0;

        for (i = 1; i <= 60000; i++) {
            uint64_t due = xbox_VblankDueNs(0, i, r5994), n;

            acc += (due - last) * 60;       /* in 1/60 ns */
            n = acc / 1000000000ull;
            acc -= n * 1000000000ull;
            last = due;
            steps += n;
            none += n == 0;
            two += n == 2;
            more += n > 2;
        }
    }
    check(none == 0 && more == 0, "60/1.001 Hz: a 1/60 s step on every frame");
    check(steps == 60060 && two == 60, "and a second one every 1000 frames");

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}

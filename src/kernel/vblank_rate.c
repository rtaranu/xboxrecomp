/*
 * vblank_rate.c - see vblank_rate.h.
 */
#include "vblank_rate.h"

#include <stdlib.h>

/* The mode word, as far as the rate needs it: the top bit is set on the
 * progressive and HD modes, whose low byte then says which (1: 480p, 2: 720p,
 * 3: 1080i); the next bit is the 50 Hz modes, and with the top bit the VGA
 * ones. */
#define AV_MODE_HD     0x80000000u
#define AV_MODE_50HZ   0x40000000u
#define AV_MODE_480P   1u

XboxVblankRate xbox_VblankRate(uint32_t av_mode, const char *env)
{
    static const XboxVblankRate ntsc = { 60000, 1001 }, sixty = { 60, 1 };

    if (env && *env) {
        char *end;
        double hz = strtod(env, &end);

        if (!*end && hz >= 10.0 && hz <= 240.0) {
            XboxVblankRate r = { (uint32_t)(hz * 1000.0 + 0.5), 1000 };
            return r;
        }
    }
    if (av_mode & AV_MODE_HD)
        return !(av_mode & AV_MODE_50HZ) && (av_mode & 0xFFu) == AV_MODE_480P
               ? ntsc : sixty;
    /* 50 Hz is not measured: those modes keep the 60 Hz they always had. */
    return av_mode & AV_MODE_50HZ ? sixty : ntsc;
}

/* Whole seconds apart from the rest, so the product stays inside 64 bits
 * however long the schedule runs. */
uint64_t xbox_VblankDueNs(uint64_t t0_ns, uint64_t n, XboxVblankRate rate)
{
    uint64_t per = 1000000000ull * rate.den;

    return t0_ns + n / rate.num * per + n % rate.num * per / rate.num;
}

uint32_t xbox_VblankSpinUs(const char *env, int *bad)
{
    uint32_t us = 0;
    const char *p = env;

    if (bad)
        *bad = 0;
    if (!env || !*env)
        return XBOX_VBLANK_SPIN_US;
    /* Digits only: strtoul would take "-1", " 5" and "750us". */
    for (; *p >= '0' && *p <= '9' && us <= 5000; p++)
        us = us * 10 + (uint32_t)(*p - '0');
    if (!*p && us <= 5000)
        return us;
    if (bad)
        *bad = 1;
    return XBOX_VBLANK_SPIN_US;
}

/*
 * vblank_rate.h - the vblank rate of the display mode the title set.
 *
 * Measured on a console (v1.4, kernel 5101, HD AV pack) against its own
 * clocks, which run off the same source as the video clock:
 *
 *   480i, 480p    60/1.001 Hz (59.940060)
 *   720p, 1080i   60 Hz
 *
 * The difference matters to a title that steps its world by measured time:
 * one that runs a 1/60 s step for each 1/60 s on its clock gets one step per
 * frame at 59.94 Hz, and none or two on every few frames at exactly 60,
 * where the schedule's jitter decides which side of the step each frame
 * falls on.
 *
 * Pure: the mode word and the environment value come in as arguments, so
 * tests/vblank_rate drives it without a kernel.
 */
#ifndef XBOX_VBLANK_RATE_H
#define XBOX_VBLANK_RATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* num / den vblanks per second. */
typedef struct {
    uint32_t num, den;
} XboxVblankRate;

/* The rate for AvSetDisplayMode's mode word (0: none set yet). env is
 * RECOMP_VBLANK_HZ: a rate from 10 to 240 Hz, to three decimals, replaces
 * the mode's; NULL, empty or anything else leaves it. */
XboxVblankRate xbox_VblankRate(uint32_t av_mode, const char *env);

/* When vblank n of a schedule that started at t0_ns is due. */
uint64_t xbox_VblankDueNs(uint64_t t0_ns, uint64_t n, XboxVblankRate rate);

/* RECOMP_VBLANK_SPIN_US: how long before each vblank the timer thread polls
 * the clock, in microseconds, 0 to 5000 as a whole number; NULL or empty is
 * the default. Anything else is the default too, with *bad set (it may be
 * NULL), for the caller to say so. */
#define XBOX_VBLANK_SPIN_US 750u
uint32_t xbox_VblankSpinUs(const char *env, int *bad);

#ifdef __cplusplus
}
#endif

#endif

/*
 * Rumble mapping (rumble_map.h). The starts come from two Xbox "S" pads and
 * a Duke: by hand, the large motor starts reliably from rest near 30 % (now
 * and then from 25 %), the small one between about 16 and 25 % (default
 * 20 %). With k = 3.5 an Xbox One pad, which turns from about 1.2 %, only
 * turns at the top of the range below the start.
 */
#include "rumble_map.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static const float kStart[XBOX_RUMBLE_MOTORS] = { 30.0f, 20.0f };
static const char *const kEnv[XBOX_RUMBLE_MOTORS] = {
    "RECOMP_RUMBLE_MAP_LARGE", "RECOMP_RUMBLE_MAP_SMALL"
};
#define CURVE_DEFAULT 3.5f
#define CURVE_MIN     1.0f
#define CURVE_MAX     8.0f

/* Written by the menu's thread, read by the game's: single floats and ints,
 * where a reader seeing the old value for one call does no harm. */
static volatile float s_start[XBOX_RUMBLE_MOTORS], s_curve;
static volatile int   s_on, s_ready;
static volatile int   s_try;
static volatile float s_try_pct[XBOX_RUMBLE_MOTORS];
static volatile WORD  s_in[XBOX_RUMBLE_MOTORS], s_sent[XBOX_RUMBLE_MOTORS];

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static float env_float(const char *name, float def, float lo, float hi)
{
    const char *e = getenv(name);
    float v;

    if (!e)
        return def;
    if (sscanf(e, "%f", &v) != 1) {
        fprintf(stderr, "[RUMBLE] %s=%s: want a number\n", name, e);
        return def;
    }
    return clampf(v, lo, hi);
}

static void init(void)
{
    const char *e;
    int m;

    if (s_ready)
        return;
    for (m = 0; m < XBOX_RUMBLE_MOTORS; m++)
        s_start[m] = env_float(kEnv[m], kStart[m], 0.0f, 100.0f);
    s_curve = env_float("RECOMP_RUMBLE_CURVE", CURVE_DEFAULT, CURVE_MIN, CURVE_MAX);
    e = getenv("RECOMP_RUMBLE_MAP");
    s_on = e && atoi(e) != 0;
    s_ready = 1;
}

static WORD map(int m, WORD game)
{
    float p = game * (100.0f / 65535.0f), start = s_start[m];

    if (p >= start || start <= 0.0f)
        return game;
    return (WORD)(start * powf(p / start, s_curve) * 655.35f + 0.5f);
}

void xbox_RumbleMapApply(DWORD port, const XBOX_VIBRATION *game, XBOX_VIBRATION *out)
{
    WORD in[XBOX_RUMBLE_MOTORS];
    int m;

    init();
    in[XBOX_RUMBLE_LARGE] = game->wLeftMotorSpeed;
    in[XBOX_RUMBLE_SMALL] = game->wRightMotorSpeed;
    if (s_try && port == 0)
        for (m = 0; m < XBOX_RUMBLE_MOTORS; m++)
            in[m] = (WORD)(clampf(s_try_pct[m], 0.0f, 100.0f) * 655.35f + 0.5f);
    out->wLeftMotorSpeed  = s_on ? map(XBOX_RUMBLE_LARGE, in[XBOX_RUMBLE_LARGE]) : in[XBOX_RUMBLE_LARGE];
    out->wRightMotorSpeed = s_on ? map(XBOX_RUMBLE_SMALL, in[XBOX_RUMBLE_SMALL]) : in[XBOX_RUMBLE_SMALL];
    if (port == 0) {
        s_in[XBOX_RUMBLE_LARGE] = in[XBOX_RUMBLE_LARGE];
        s_in[XBOX_RUMBLE_SMALL] = in[XBOX_RUMBLE_SMALL];
        s_sent[XBOX_RUMBLE_LARGE] = out->wLeftMotorSpeed;
        s_sent[XBOX_RUMBLE_SMALL] = out->wRightMotorSpeed;
    }
}

int xbox_RumbleMapPresent(void) { return 1; }
int xbox_RumbleMapOn(void) { init(); return s_on; }
void xbox_RumbleMapSetOn(int on) { init(); s_on = on != 0; }
float xbox_RumbleMapStart(int motor) { init(); return s_start[motor]; }
float xbox_RumbleMapCurve(void) { init(); return s_curve; }

void xbox_RumbleMapSetStart(int motor, float percent)
{
    init();
    s_start[motor] = clampf(percent, 0.0f, 100.0f);
}

void xbox_RumbleMapSetCurve(float k)
{
    init();
    s_curve = clampf(k, CURVE_MIN, CURVE_MAX);
}

void xbox_RumbleMapDefaults(void)
{
    int m;

    init();
    for (m = 0; m < XBOX_RUMBLE_MOTORS; m++)
        s_start[m] = kStart[m];
    s_curve = CURVE_DEFAULT;
}

void xbox_RumbleMapLast(int motor, unsigned *in, unsigned *sent)
{
    *in = s_in[motor];
    *sent = s_sent[motor];
}

void xbox_RumbleMapTry(int on, float large, float small)
{
    XBOX_VIBRATION ignored = { 0, 0 };  /* the test's values replace it */

    if (!on && !s_try)
        return;
    s_try_pct[XBOX_RUMBLE_LARGE] = on ? large : 0.0f;
    s_try_pct[XBOX_RUMBLE_SMALL] = on ? small : 0.0f;
    s_try = 1;                          /* a stop is sent as a test of 0 */
    xbox_InputSetState(0, &ignored);
    s_try = on != 0;
}

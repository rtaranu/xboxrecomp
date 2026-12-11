/*
 * input_rumble_map test: see CMakeLists.txt.
 *
 * Below a motor's start (percent of full) the game's value becomes
 * start * (value / start)^k; from the start up it is sent unchanged. The
 * environment is set before the mapping's first call, which reads it once.
 */
#include "rumble_map.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail, g_checks;

#define CHECK(cond, ...) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                   printf(__VA_ARGS__); printf("\n"); } } while (0)

/* The pad: each send goes through the mapping, as the input backends do. */
static int g_sends;
static XBOX_VIBRATION g_pad;
DWORD xbox_InputSetState(DWORD port, const XBOX_VIBRATION *v)
{
    xbox_RumbleMapApply(port, v, &g_pad);
    g_sends++;
    return 0;
}
BOOL xbox_InputIsConnected(DWORD port) { (void)port; return 1; }

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    char s[96];
    snprintf(s, sizeof s, "%s=%s", name, value);
    _putenv(s);
#else
    setenv(name, value, 1);
#endif
}

static WORD word(double pct) { return (WORD)(pct * 655.35 + 0.5); }

/* The game's value on one motor through the mapping, on port 1 (the test
 * only touches port 0). */
static WORD through(int motor, WORD v)
{
    XBOX_VIBRATION in = { 0, 0 }, out;
    if (motor == XBOX_RUMBLE_LARGE) in.wLeftMotorSpeed = v; else in.wRightMotorSpeed = v;
    xbox_RumbleMapApply(1, &in, &out);
    return motor == XBOX_RUMBLE_LARGE ? out.wLeftMotorSpeed : out.wRightMotorSpeed;
}

static WORD expect(double start, double k, WORD v)
{
    double p = v * 100.0 / 65535.0;
    return p >= start ? v : (WORD)(start * pow(p / start, k) * 655.35 + 0.5);
}

static int close_to(WORD a, WORD b) { return a > b ? a - b <= 1 : b - a <= 1; }

static void env_settings(void)
{
    set_env("RECOMP_RUMBLE_MAP", "1");
    set_env("RECOMP_RUMBLE_CURVE", "2.5");
    set_env("RECOMP_RUMBLE_MAP_LARGE", "25");
    set_env("RECOMP_RUMBLE_MAP_SMALL", "not a number");
    CHECK(xbox_RumbleMapOn() == 1, "RECOMP_RUMBLE_MAP=1 turns it on");
    CHECK(xbox_RumbleMapCurve() == 2.5f, "curve from the environment: %g", xbox_RumbleMapCurve());
    CHECK(xbox_RumbleMapStart(XBOX_RUMBLE_LARGE) == 25.0f, "large start from the environment: %g",
          xbox_RumbleMapStart(XBOX_RUMBLE_LARGE));
    CHECK(xbox_RumbleMapStart(XBOX_RUMBLE_SMALL) == 20.0f,
          "a bad small start keeps the default: %g", xbox_RumbleMapStart(XBOX_RUMBLE_SMALL));
    xbox_RumbleMapDefaults();
    CHECK(xbox_RumbleMapStart(XBOX_RUMBLE_LARGE) == 30.0f
          && xbox_RumbleMapStart(XBOX_RUMBLE_SMALL) == 20.0f
          && xbox_RumbleMapCurve() == 3.5f, "defaults: 30 %%, 20 %%, curve 3.5");
}

/* One motor over the whole range: does it follow the formula, never fall
 * as the value rises, and never send more than the game asked for? */
static void sweep(int motor, double start)
{
    WORD last = 0;
    int ok = 1, rising = 1, below = 1;
    unsigned v;

    for (v = 0; v <= 65535; v += 7) {
        WORD out = through(motor, (WORD)v);
        ok &= close_to(out, expect(start, 3.5, (WORD)v));
        rising &= out >= last;
        below &= out <= v;
        last = out;
    }
    CHECK(ok, "motor %d follows start * (value / start)^k below its start", motor);
    CHECK(rising, "motor %d: a higher game value never sends less", motor);
    CHECK(below, "motor %d: never more than the game's value", motor);
}

static void curve(void)
{
    static const double starts[XBOX_RUMBLE_MOTORS] = { 30.0, 20.0 };
    WORD large20 = through(XBOX_RUMBLE_LARGE, word(20.0));
    int m;

    CHECK(through(XBOX_RUMBLE_LARGE, 0) == 0, "0 stays 0");
    CHECK(close_to(large20, expect(30.0, 3.5, word(20.0))),
          "large 20 %% at curve 3.5 gives about 7.3 %%: %u", large20);
    for (m = 0; m < XBOX_RUMBLE_MOTORS; m++) {
        sweep(m, starts[m]);
        CHECK(through(m, word(starts[m])) == word(starts[m]),
              "motor %d: its start passes unchanged", m);
        CHECK(through(m, 65535) == 65535, "motor %d: full passes unchanged", m);
    }
}

static void curve_limits(void)
{
    xbox_RumbleMapSetCurve(1.0f);
    CHECK(through(XBOX_RUMBLE_LARGE, word(10.0)) == word(10.0), "curve 1 changes nothing");
    xbox_RumbleMapSetCurve(20.0f);
    CHECK(xbox_RumbleMapCurve() == 8.0f, "the curve is held to 8: %g", xbox_RumbleMapCurve());
    xbox_RumbleMapSetCurve(0.0f);
    CHECK(xbox_RumbleMapCurve() == 1.0f, "the curve is held to 1: %g", xbox_RumbleMapCurve());
    xbox_RumbleMapSetStart(XBOX_RUMBLE_LARGE, 0.0f);
    CHECK(through(XBOX_RUMBLE_LARGE, word(5.0)) == word(5.0), "start 0 changes nothing");
    xbox_RumbleMapDefaults();

    xbox_RumbleMapSetOn(0);
    CHECK(through(XBOX_RUMBLE_LARGE, word(10.0)) == word(10.0), "off: values pass unchanged");
    xbox_RumbleMapSetOn(1);
}

static const XBOX_VIBRATION k_game = { 6554, 0 };     /* the game: large 10 % */

/* Starting a test, and the test while it runs. */
static void pad_test_on(int before)
{
    XBOX_VIBRATION out;
    unsigned in, sent;

    xbox_RumbleMapTry(1, 20.0f, 50.0f);
    CHECK(g_sends == before + 1, "starting a test sends at once");
    CHECK(close_to(g_pad.wLeftMotorSpeed, expect(30.0, 3.5, word(20.0)))
          && close_to(g_pad.wRightMotorSpeed, word(50.0)),
          "the test's values go through the mapping: %u %u",
          g_pad.wLeftMotorSpeed, g_pad.wRightMotorSpeed);
    xbox_RumbleMapLast(XBOX_RUMBLE_LARGE, &in, &sent);
    CHECK(in == word(20.0) && sent == g_pad.wLeftMotorSpeed,
          "the readout shows the test: %u -> %u", in, sent);

    xbox_RumbleMapApply(0, &k_game, &out);
    CHECK(out.wLeftMotorSpeed == g_pad.wLeftMotorSpeed,
          "during a test, pad 1 plays the test, not the game");
    CHECK(through(XBOX_RUMBLE_LARGE, word(50.0)) == word(50.0),
          "other pads keep the game's rumble");
}

static void pad_test(void)
{
    XBOX_VIBRATION out;
    int before;

    xbox_RumbleMapApply(0, &k_game, &out);
    before = g_sends;
    xbox_RumbleMapTry(0, 50.0f, 50.0f);
    CHECK(g_sends == before, "ending a test that is not on sends nothing");

    pad_test_on(before);

    xbox_RumbleMapTry(0, 20.0f, 50.0f);
    CHECK(g_sends == before + 2 && g_pad.wLeftMotorSpeed == 0 && g_pad.wRightMotorSpeed == 0,
          "ending a test sends 0");
    xbox_RumbleMapApply(0, &k_game, &out);
    CHECK(out.wLeftMotorSpeed == expect(30.0, 3.5, k_game.wLeftMotorSpeed),
          "after a test, the game's rumble is back");
}

int main(void)
{
    env_settings();
    curve();
    curve_limits();
    pad_test();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}

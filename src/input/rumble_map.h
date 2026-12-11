/*
 * Rumble mapping: makes a modern pad's motors answer the game's values more
 * like an original Xbox pad's. Those motors do not start below about a
 * quarter of full; under that they only hum, stalled. Modern motors turn
 * from much lower, so a game's weak values (meant as a hum) become a steady
 * rumble. Per motor, in percent of full, with start the original pad's
 * start point and k the curve:
 *
 *   below start   -> start * (game / start)^k
 *   start .. 100  -> unchanged
 *
 * Off unless RECOMP_RUMBLE_MAP=1. RECOMP_RUMBLE_CURVE sets k (default 3.5; a
 * pad slow to start, such as a wired Xbox 360 pad, wants about 2).
 * RECOMP_RUMBLE_MAP_LARGE and _SMALL set each motor's start (30 and 20).
 * The F1 menu's Rumble tab changes them live.
 */
#ifndef RUMBLE_MAP_H
#define RUMBLE_MAP_H

#include "xinput_xbox.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { XBOX_RUMBLE_LARGE, XBOX_RUMBLE_SMALL, XBOX_RUMBLE_MOTORS };

/* The input backends: the values to send for the game's on this port.
 * Records port 0's values for the menu. */
void  xbox_RumbleMapApply(DWORD port, const XBOX_VIBRATION *game, XBOX_VIBRATION *out);

/* The menu's side; 1 when this program has the mapping at all. */
int   xbox_RumbleMapPresent(void);
int   xbox_RumbleMapOn(void);
void  xbox_RumbleMapSetOn(int on);
float xbox_RumbleMapStart(int motor);
void  xbox_RumbleMapSetStart(int motor, float percent);
float xbox_RumbleMapCurve(void);
void  xbox_RumbleMapSetCurve(float k);
/* The starts and the curve back to their defaults. */
void  xbox_RumbleMapDefaults(void);
/* Port 0's last value in (the game's, or the test's) and the value sent,
 * per motor (0-65535). */
void  xbox_RumbleMapLast(int motor, unsigned *in, unsigned *sent);
/* A test by hand: while on, port 0 plays these values (percent) through
 * the mapping instead of the game's, sent at once. Turning it off sends 0;
 * the game's own rumble returns with its next value. */
void  xbox_RumbleMapTry(int on, float large, float small);

#ifdef __cplusplus
}
#endif
#endif

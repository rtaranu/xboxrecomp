/*
 * nv2a-replay's parts (docs/technical/nv2a-replay.md):
 *   runtime.c  guest memory, and what the executor asks of the runtime
 *   capture.c  the capture file: its records and its address tables
 *   play.c     one pass over the file; --skip; the walk and transform modes
 *   picture.c  the surface shown: its size, colour format and pictures
 *   watch.c    --watch: which draws made a region's pixels
 *   main.c     the options, and what is written after the passes
 */
#ifndef NV2A_REPLAY_H
#define NV2A_REPLAY_H

#include <stddef.h>
#include <stdint.h>

#include "nv2a_backend_batch.h"

/* ---- runtime.c ---------------------------------------------------------- */

extern uint8_t *g_mem;                  /* 4 GB of guest addresses */
extern uint32_t g_shown_va, g_shown_pitch;      /* the last flip's surface */
extern uint32_t g_flips;
extern int g_vulkan;                    /* --mode vulkan */

int replay_memory_init(void);
/* A REGS record: the register file as far as the capture saved it. */
void replay_regs(uint32_t offset, const uint8_t *from, uint32_t bytes);
double now_ms(void);

/* ---- capture.c ---------------------------------------------------------- */

#define CAPTURE_FIRST 8                 /* the first record, after the magic */

/* Reads the file and its address tables; 0 if it is not a capture. */
int capture_load(const char *path);
/* The record at `at`: its type and the offset of the next; 0 at the end. */
uint32_t capture_record(size_t at, size_t *next);
uint32_t capture_u32(size_t at);
const uint8_t *capture_at(size_t at);
/* The words from `at` on that are for `method`, at most `most`, as the
 * walker finds them; *next: the record after them. */
uint32_t capture_run(size_t at, uint32_t method, uint32_t *p, uint32_t most, size_t *next);
/* A DMA offset as it was when the frame was captured. */
int capture_resolve(uint32_t pa, uint32_t *va);
/* The largest clip sent by method 0x0200 (across) or 0x0204 (down). */
uint32_t capture_largest_clip(uint32_t method);

/* ---- play.c ------------------------------------------------------------- */

/* Frames count flips from the pass's start, draws SET_BEGIN_END from the
 * frame's: both from 0. */
typedef struct {
    void (*frame_start)(uint32_t frame);        /* before its first command */
    void (*frame_shown)(uint32_t frame);        /* its flip, before the timing goes on */
    void (*after_word)(void);
} PlayHooks;

extern uint32_t g_draw;                 /* the draw under way in this frame; ~0u none */
extern uint32_t g_batches, g_vertices;  /* walk and transform */

/* "frame:first[-last],...": draws to leave out; 0 if it does not parse. */
int play_skip(const char *list);
/* walk: the executor stops at batches; transform: and transforms them. */
void play_take_batches(int transform);
/* One pass. Returns the milliseconds its commands took, the ones that only
 * set the state up excluded (at the start, and after each gap where frames
 * were left out), and frame_shown's time too. */
double play(const PlayHooks *hooks, uint32_t *words);

/* ---- picture.c ---------------------------------------------------------- */

/* A draw or clear into t: its colour format and size, for the pictures. */
void picture_target(const Nv2aTarget *t);
/* The shown surface's colour format (SET_SURFACE_FORMAT's field), size in
 * memory's pixels and bytes a pixel. */
uint32_t picture_size(uint32_t *w, uint32_t *h, uint32_t *bytes);
const uint8_t *picture_row(uint32_t y);
int picture_write_bmp(const char *path, uint32_t w, uint32_t h, uint32_t format,
                      const uint8_t *base, size_t pitch);
/* The frame shown as a BMP: from guest memory, or full, from the card at the
 * drawing scale (vulkan; picture_card_size says its size). */
enum { PICTURE_SAVED, PICTURE_NONE, PICTURE_NOT_ON_CARD, PICTURE_NOT_WRITTEN };
int picture_save(const char *path, int full);
void picture_card_size(uint32_t *w, uint32_t *h, uint32_t *scale);
/* Says on stderr why picture_save's `got` is not a picture; 1 if it is. */
int picture_said(const char *path, int got);
/* --frames: the frame just shown as <prefix>NNNN.bmp; 0 if it could not be. */
int picture_frame(const char *prefix, uint32_t frame, int full);

/* ---- watch.c ------------------------------------------------------------ */

/* "x,y,w,h[,hex va]" and "n,..."; 0 if they do not parse. */
int watch_region_arg(const char *s);
int watch_frames_arg(const char *s);
int watch_on(void);
int watch_frames_given(void);
/* kind: 1 a draw, 2 a clear, 3 a blended draw. */
void watch_before(const Nv2aTarget *t, int kind);
void watch_after(void);
void watch_frame(uint32_t frame, int pass);
void watch_shown(void);
void watch_report(void);

#endif

/*
 * --watch x,y,w,h[,va]: in the --watch-frames of the last pass, the region's
 * colours after every draw and clear, read as the title would (on vulkan each
 * waits for the GPU), and the draw each pixel came from: the last without
 * blending, so a glow over everything does not hide it. In memory's pixels, as
 * --frames shows them; of the surface shown at the frame's end unless va says
 * which. Depths are not read: the card's stay on the card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(XBOXRECOMP_NV2A_VK)
#include "nv2a_vk.h"
#endif
#include "replay.h"

#define WATCH_FRAMES 16
#define WATCH_MOST 4096                         /* pixels across and down, x + w and y + h */
#define WATCH_BEFORE 0xFFFFFFFFu                /* a pixel's colour from before the frame, */
#define WATCH_CLEARED 0xFFFFFFFEu               /* or from a clear */
static uint32_t s_wx, s_wy, s_ww, s_wh, s_wva, s_watch;
static uint32_t s_wframe[WATCH_FRAMES], s_wframes;
static int s_watching = -1;                     /* the slot this frame fills; -1 none */

typedef struct {
    uint32_t draw;
    uint32_t changed;                           /* pixels since the last draw or clear there */
    uint32_t hash;                              /* of where they are and what they became */
} WatchDraw;

/* The region of a surface as last seen, and the draw behind each pixel. */
typedef struct {
    uint32_t color_va, bpp;
    uint8_t *color;
    uint32_t *from;
    WatchDraw *d;                               /* draws into it */
    uint32_t n, cap;
} WatchSurface;
#define WATCH_SURFACES 16
static WatchSurface s_wsurf[WATCH_SURFACES];
static uint32_t s_wsurf_n;
static WatchSurface s_wend[WATCH_FRAMES];       /* the watched one at each frame's end */

static Nv2aTarget s_wt;                         /* what the draw or clear in flight is into */
static int s_wt_kind;                           /* 1 a draw, 2 a clear, 3 a blended draw */
static uint8_t *s_wrows;

int watch_region_arg(const char *s)
{
    int n = sscanf(s, "%u,%u,%u,%u,%x", &s_wx, &s_wy, &s_ww, &s_wh, &s_wva);

    /* At most a surface's 4096 across and down: the region's sums stay in 32 bits. */
    s_watch = (n == 4 || n == 5) && s_ww && s_wh && s_wx < WATCH_MOST && s_wy < WATCH_MOST
              && s_ww <= WATCH_MOST - s_wx && s_wh <= WATCH_MOST - s_wy;
    return (int)s_watch;
}

int watch_frames_arg(const char *s)
{
    char *end;

    while (*s && s_wframes < WATCH_FRAMES) {
        s_wframe[s_wframes++] = (uint32_t)strtoul(s, &end, 10);
        if (end == s || (*end && *end != ','))
            return 0;
        s = *end ? end + 1 : end;
    }
    return s_wframes && !*s;
}

static void *watch_alloc(void *p, size_t bytes)
{
    p = realloc(p, bytes ? bytes : 1);
    if (!p)
        exit(2);
    return p;
}

/* The region of t's colour surface, packed, into out. */
static void watch_region(const Nv2aTarget *t, uint8_t *out)
{
    uint32_t y, bpp = t->bytes_per_pixel, pitch = t->color_pitch;
    uint32_t row = s_ww * bpp, from = s_wx * bpp;
    size_t bytes = (size_t)s_wh * pitch;

    memset(out, 0, (size_t)s_ww * s_wh * bpp);
    if (from >= pitch)
        return;
    if (from + row > pitch)
        row = pitch - from;
    s_wrows = (uint8_t *)watch_alloc(s_wrows, bytes);
#if defined(XBOXRECOMP_NV2A_VK)
    if (g_vulkan)
        nv2a_vk_peek(t->color_va + s_wy * pitch, (uint32_t)bytes, s_wrows);
    else
#endif
        memcpy(s_wrows, g_mem + t->color_va + (size_t)s_wy * pitch, bytes);
    for (y = 0; y < s_wh; y++)
        memcpy(out + (size_t)y * s_ww * bpp, s_wrows + (size_t)y * pitch + from, row);
}

/* t's colour surface as last seen; read now if it was not this frame. */
static WatchSurface *watch_surface(const Nv2aTarget *t)
{
    WatchSurface *s;
    uint32_t i, size = s_ww * s_wh;

    for (i = 0; i < s_wsurf_n; i++)
        if (s_wsurf[i].color_va == t->color_va)
            return &s_wsurf[i];
    s = &s_wsurf[s_wsurf_n < WATCH_SURFACES ? s_wsurf_n++ : WATCH_SURFACES - 1];
    s->color_va = t->color_va;
    s->bpp = t->bytes_per_pixel;
    s->n = 0;
    s->color = (uint8_t *)watch_alloc(s->color, (size_t)size * 4);
    s->from = (uint32_t *)watch_alloc(s->from, (size_t)size * 4);
    for (i = 0; i < size; i++)
        s->from[i] = WATCH_BEFORE;
    watch_region(t, s->color);
    return s;
}

/* From the capture hooks: a draw or clear is about to go into t. */
void watch_before(const Nv2aTarget *t, int kind)
{
    if (s_watching < 0 || !t || !t->color_va || (s_wva && t->color_va != s_wva)
        || t->bytes_per_pixel > 4 || ((t->format >> 8) & 0xF) == 2)    /* swizzled */
        return;
    s_wt = *t;
    s_wt_kind = kind;
    watch_surface(t);                           /* first seen this frame: before it */
}

static uint32_t fnv(uint32_t h, const uint8_t *p, size_t n)
{
    while (n--)
        h = (h ^ *p++) * 16777619u;
    return h;
}

/* After each word: what a draw or clear changed. */
void watch_after(void)
{
    static uint8_t *color;
    WatchSurface *s;
    uint32_t k, bpp = s_wt.bytes_per_pixel, size = s_ww * s_wh;
    WatchDraw d = { 0 };

    if (!s_wt_kind)
        return;
    s = watch_surface(&s_wt);
    color = (uint8_t *)watch_alloc(color, (size_t)size * 4);
    watch_region(&s_wt, color);
    d.draw = g_draw;
    d.hash = 2166136261u;
    for (k = 0; k < size; k++)
        if (memcmp(color + k * bpp, s->color + k * bpp, bpp)) {
            d.changed++;
            d.hash = fnv(fnv(d.hash, (const uint8_t *)&k, 4), color + k * bpp, bpp);
            if (s_wt_kind != 3)
                s->from[k] = s_wt_kind == 1 ? g_draw : WATCH_CLEARED;
        }
    memcpy(s->color, color, (size_t)size * bpp);
    if (s_wt_kind != 2 && d.changed) {
        if (s->n == s->cap) {
            s->cap = s->cap ? 2 * s->cap : 1024;
            s->d = (WatchDraw *)watch_alloc(s->d, s->cap * sizeof *s->d);
        }
        s->d[s->n++] = d;
    }
    s_wt_kind = 0;
}

/* A frame starts: whether it is watched, with nothing seen yet. */
void watch_frame(uint32_t frame, int pass)
{
    uint32_t i;

    s_watching = -1;
    s_wt_kind = 0;
    s_wsurf_n = 0;
    if (!s_watch || pass)
        return;
    for (i = 0; i < s_wframes; i++)
        if (s_wframe[i] == frame)
            s_watching = (int)i;
}

/* The frame's end: its watched surface kept, the one just shown by default. */
void watch_shown(void)
{
    WatchSurface *e;
    uint32_t i, va = s_wva ? s_wva : g_shown_va;

    if (s_watching < 0)
        return;
    e = &s_wend[s_watching];
    for (i = 0; i < s_wsurf_n; i++)
        if (s_wsurf[i].color_va == va) {
            WatchSurface *s = &s_wsurf[i];
            size_t size = (size_t)s_ww * s_wh;

            e->color_va = va;
            e->bpp = s->bpp;
            e->color = (uint8_t *)watch_alloc(e->color, size * 4);
            e->from = (uint32_t *)watch_alloc(e->from, size * 4);
            e->d = (WatchDraw *)watch_alloc(e->d, s->n * sizeof *e->d);
            memcpy(e->color, s->color, size * 4);
            memcpy(e->from, s->from, size * 4);
            memcpy(e->d, s->d, s->n * sizeof *e->d);
            e->n = s->n;
        }
    if (!e->color_va)
        e->color_va = ~0u;                      /* replayed, nothing drawn there */
}

static const WatchDraw *watch_draw(const WatchSurface *e, uint32_t draw)
{
    uint32_t i;

    for (i = 0; i < e->n; i++)
        if (e->d[i].draw == draw)
            return &e->d[i];
    return NULL;
}

static void watch_from(uint32_t draw)
{
    if (draw == WATCH_BEFORE)
        printf("before the frame");
    else if (draw == WATCH_CLEARED)
        printf("a clear");
    else
        printf("draw %u", draw);
}

/* Each later frame against the first: how many pixels end otherwise, which
 * draws they came from in each, and what those draws changed there. */
void watch_report(void)
{
    const WatchSurface *a = &s_wend[0];
    uint32_t i, k, size = s_ww * s_wh;

    printf("watch: %u x %u at %u,%u, frames", s_ww, s_wh, s_wx, s_wy);
    for (i = 0; i < s_wframes; i++)
        printf(" %u", s_wframe[i]);
    printf("\n");
    for (i = 0; i < s_wframes; i++)
        if (!s_wend[i].color_va || s_wend[i].color_va == ~0u) {
            printf("watch: frame %u: %s\n", s_wframe[i], s_wend[i].color_va
                   ? "no draw or clear into the watched surface" : "not replayed");
            return;
        }
    for (i = 1; i < s_wframes; i++) {
        const WatchSurface *b = &s_wend[i];
        struct { uint32_t a, b, n; } pair[32];
        uint32_t pairs = 0, differ = 0, j, m, bpp = a->bpp < b->bpp ? a->bpp : b->bpp;

        for (k = 0; k < size; k++) {
            if (!memcmp(a->color + k * a->bpp, b->color + k * b->bpp, bpp))
                continue;
            differ++;
            for (j = 0; j < pairs && (pair[j].a != a->from[k] || pair[j].b != b->from[k]); j++)
                ;
            if (j == pairs && pairs < 32) {
                pair[pairs].a = a->from[k];
                pair[pairs].b = b->from[k];
                pair[pairs++].n = 0;
            }
            if (j < pairs)
                pair[j].n++;
        }
        printf("watch: frame %u: %u of %u pixels end otherwise than in frame %u\n",
               s_wframe[i], differ, size, s_wframe[0]);
        for (j = 0; j < pairs; j++) {          /* the largest first */
            for (m = j + 1; m < pairs; m++)
                if (pair[m].n > pair[j].n) {
                    uint32_t ta = pair[j].a, tb = pair[j].b, tn = pair[j].n;
                    pair[j] = pair[m];
                    pair[m].a = ta, pair[m].b = tb, pair[m].n = tn;
                }
            if (j < 12) {
                printf("watch:   %6u px, drawn over last by ", pair[j].n);
                watch_from(pair[j].a);
                printf(" in frame %u, ", s_wframe[0]);
                watch_from(pair[j].b);
                printf(" in frame %u\n", s_wframe[i]);
            }
        }
        if (pairs > 12)
            printf("watch:   and %u more pairs of draws, a few pixels each\n", pairs - 12);
        if (pairs > 6)
            pairs = 6;
        for (j = 0; j < pairs; j++)             /* what those draws did in each */
            for (m = 0; m < 2; m++) {
                uint32_t draw = m ? pair[j].b : pair[j].a, q;
                const WatchDraw *da = watch_draw(a, draw), *db = watch_draw(b, draw);

                for (q = 0; q < j * 2 + m; q++)
                    if ((q & 1 ? pair[q / 2].b : pair[q / 2].a) == draw)
                        break;
                if (q < j * 2 + m || draw >= WATCH_CLEARED)
                    continue;                   /* said already, or not a draw */
                printf("watch:   draw %u changed %u px in frame %u, %u px in frame %u%s\n",
                       draw, da ? da->changed : 0, s_wframe[0], db ? db->changed : 0,
                       s_wframe[i], da && db && da->changed == db->changed
                       && da->hash == db->hash ? ", the same" : "");
            }
    }
}

int watch_on(void) { return (int)s_watch; }
int watch_frames_given(void) { return s_wframes != 0; }

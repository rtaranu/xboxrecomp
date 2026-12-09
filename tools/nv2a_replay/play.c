/*
 * One pass over the capture: each word to the executor as the walker gave
 * it, saved memory and registers put back where they were, flips and draws
 * counted, and --skip's draws left out.
 */
#include <stdlib.h>
#include <string.h>

#include "nv2a_capture.h"
#include "replay.h"

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern int nv2a_pb_exec_run(uint32_t method, const uint32_t *p, uint32_t n);
extern int nv2a_pb_exec_constant_word(uint32_t method, uint32_t param);

uint32_t g_draw;
uint32_t g_batches, g_vertices;

/* ---- walk and transform: the executor stops at batches ------------------ */

static int s_transform;
static uint32_t s_max;
static Nv2aVshOutput *s_out;

static int take_batch(const Nv2aRawBatch *b)
{
    g_batches++;
    g_vertices += b->index_count;
    if (s_transform) {
        if (b->index_count > s_max) {
            s_max = b->index_count;
            s_out = (Nv2aVshOutput *)realloc(s_out, s_max * sizeof *s_out);
            if (!s_out)
                exit(2);
        }
        nv2a_batch_transform(0, b->index_count, s_out);
    }
    return 1;
}

static int take_clear(const Nv2aTarget *t, const Nv2aRenderState *rs,
                      const Nv2aRawClear *c)
{
    (void)t; (void)rs; (void)c;
    return 1;
}

static const Nv2aBatchBackend s_taker = { NV2A_BATCH_VERSION, take_batch, take_clear };

void play_take_batches(int transform)
{
    s_transform = transform;
    nv2a_backend_register_batches(&s_taker);
}

/* ---- --skip ------------------------------------------------------------- */

#define SKIPS 64
static struct { uint32_t frame, first, last; } s_skip[SKIPS];   /* frame ~0u: every */
static uint32_t s_skips;

/* "frame:first[-last]" lists, comma-separated; frame may be '*'. */
int play_skip(const char *s)
{
    char *end;

    while (*s && s_skips < SKIPS) {
        uint32_t frame = ~0u, first, last;

        if (*s == '*')
            end = (char *)s + 1;
        else
            frame = (uint32_t)strtoul(s, &end, 10);
        if (end == s || *end != ':')
            return 0;
        s = end + 1;
        first = last = (uint32_t)strtoul(s, &end, 10);
        if (end == s)
            return 0;
        if (*end == '-') {
            s = end + 1;
            last = (uint32_t)strtoul(s, &end, 10);
            if (end == s || last < first)
                return 0;
        }
        s_skip[s_skips].frame = frame;
        s_skip[s_skips].first = first;
        s_skip[s_skips++].last = last;
        if (*end == ',')
            end++;
        else if (*end)
            return 0;
        s = end;
    }
    return !*s;
}

static int skipped(uint32_t frame, uint32_t draw)
{
    uint32_t i;

    for (i = 0; i < s_skips; i++)
        if ((s_skip[i].frame == ~0u || s_skip[i].frame == frame)
            && draw >= s_skip[i].first && draw <= s_skip[i].last)
            return 1;
    return 0;
}

/* ---- a pass ------------------------------------------------------------- */

double play(const PlayHooks *hooks, uint32_t *words)
{
    size_t at, next;
    uint32_t type, flips = g_flips;
    double spent = 0.0, from = now_ms();
    int setting_up = 0, skipping = 0;
    uint32_t first_flip = g_flips, frame = 0, draws = 0;

    *words = 0;
    g_draw = ~0u;
    hooks->frame_start(0);
    for (at = CAPTURE_FIRST; (type = capture_record(at, &next)) != 0; at = next) {
        if (g_flips != flips) {                 /* the frame just shown */
            spent += now_ms() - from;
            hooks->frame_shown(frame);
            from = now_ms();
            frame = g_flips - first_flip;
            draws = 0;
            g_draw = ~0u;
            hooks->frame_start(frame);
        }
        flips = g_flips;
        if (type == NV2A_CAPTURE_WORD && capture_u32(at + 4) == 0
            && capture_u32(at + 8) == 0x17FC) {
            if (capture_u32(at + 12)) {         /* a draw begins: numbered from 0 */
                g_draw = draws++;
                skipping = skipped(frame, g_draw);
            } else if (skipping) {
                skipping = 0;
                continue;
            }
        }
        if (skipping)                           /* --skip: up to its END */
            continue;
        if (type == NV2A_CAPTURE_WORD) {
            uint32_t subch = capture_u32(at + 4), method = capture_u32(at + 8);
            uint32_t param = capture_u32(at + 12), p[128], n;
            size_t after;

            if (subch == 0 && (method == 0x1800 || method == 0x1808 || method == 0x1818)
                && (n = capture_run(at, method, p, 128, &after)) > 1
                && nv2a_pb_exec_run(method, p, n)) {
                next = after;
                *words += setting_up ? 0 : n;
                continue;
            }
            if (!(subch == 0 && method >= 0x0B80u && method < 0x0C00u
                  && nv2a_pb_exec_constant_word(method, param)))
                nv2a_pb_exec_method(subch, method, param);
            hooks->after_word();
            *words += !setting_up;
        } else if (type == NV2A_CAPTURE_MEM) {
            if (!setting_up)
                spent += now_ms() - from;
            memcpy(g_mem + capture_u32(at + 4), capture_at(at + 12), capture_u32(at + 8));
            from = now_ms();
        } else if (type == NV2A_CAPTURE_REGS) {
            replay_regs(capture_u32(at + 4), capture_at(at + 12), capture_u32(at + 8));
        } else if (type == NV2A_CAPTURE_STATE_BEGIN) {
            spent += now_ms() - from;
            setting_up = 1;
        } else if (type == NV2A_CAPTURE_STATE_END && setting_up) {
            setting_up = 0;
            from = now_ms();
        } else if (type == NV2A_CAPTURE_STATE_END) {
            spent = 0.0;
            *words = 0;
            g_batches = g_vertices = 0;
            from = now_ms();
        }
    }
    spent += now_ms() - from;
    if (g_flips != flips)
        hooks->frame_shown(frame);
    return spent;
}

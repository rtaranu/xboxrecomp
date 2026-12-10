/* Depth past the clip limits, as a real console does it (the depth
 * title's v9 run, conformance/depth_title on the fork's depth-title
 * branch, console-hw-v9.txt):
 *
 *   - a flat quad at 16777215, the far plane, draws every pixel, LEQUAL
 *     over a buffer cleared to it;
 *   - one at 16777216 or 2e7 draws nothing, even with DEPTH_FUNC ALWAYS,
 *     under ZMIN_MAX_CONTROL 0 and CULL_NEAR_FAR (1);
 *   - under ZMIN_MAX_CONTROL 0x10 it draws, clamped to the limit;
 *   - the same at a clip window 1e6 .. 2e6.
 *
 * Limits never set (both 0) leave depth alone: the executor's own choice,
 * so a stream that never sends them draws as before.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"

#define W 64
#define H 64
#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define POS_AT    0x40000u
#define DIFF_AT   0x42000u
#define MEM_BYTES 0x50000u
static uint8_t s_mem[MEM_BYTES];

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
/* Memory model 2 is off here. */
int xbox_mem2_phys_to_guest(uint32_t pa, uint32_t *va) { (void)pa; (void)va; return 0; }
int xbox_mem2_arena_has(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
void xbox_RegisterTitleEvent(uint32_t guest_va) { (void)guest_va; }
void xbox_SetTitleEvent(uint32_t guest_va) { (void)guest_va; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }

#define LEQUAL 0x203u
#define EQUAL  0x202u
#define ALWAYS 0x207u

static int s_fails;

/* Clear depth to `zeta` (Z24 in bits 8-31). */
static void clear_depth(uint32_t zeta)
{
    m(0x1D8C, zeta);                               /* ZSTENCIL_CLEAR_VALUE */
    m(0x1D94, 0x03);                               /* CLEAR_SURFACE: Z and stencil */
}

/* The whole surface flat at `z` (corners off it), white; how many pixels
 * it drew. */
static int flat(float z, uint32_t func, int write)
{
    const float c[6][2] = { {-0.53f, -0.71f}, {W * 7.3f, 0.13f}, {W * 1.9f, H * 5.7f},
                            {-0.53f, -0.71f}, {W * 1.9f, H * 5.7f}, {-3.1f, H * 1.3f} };
    uint32_t i, k, p, white = 0xFFFFFFFFu;
    int n = 0;

    for (i = 0; i < 6; i++) {
        float v[3] = { c[i][0], c[i][1], z };
        memcpy(s_mem + POS_AT + 12u * i, v, 12);
        memcpy(s_mem + DIFF_AT + 4u * i, &white, 4);
    }
    memset(s_mem + COLOR_AT, 0, 4u * W * H);
    m(0x0354, func);                               /* DEPTH_FUNC */
    m(0x035C, write ? 1u : 0u);                    /* DEPTH_MASK */
    m(0x17FC, 5);                                  /* BEGIN_END: triangles */
    m(0x1810, 5u << 24);                           /* DRAW_ARRAYS: 6 from 0 */
    m(0x17FC, 0);
    for (k = 0; k < W * H; k++) {
        memcpy(&p, s_mem + COLOR_AT + 4u * k, 4);
        n += (p & 0xFFu) == 0xFFu;
    }
    return n;
}

static void expect(const char *what, int got, int want)
{
    printf("%-44s %4d of %d drawn (console %d)\n", what, got, W * H, want);
    if (got != want)
        s_fails++;
}

static void limits(float lo, float hi, uint32_t control)
{
    mf(0x0394, lo);                                /* SET_CLIP_MIN */
    mf(0x0398, hi);                                /* SET_CLIP_MAX */
    m(0x1D78, control);                            /* SET_ZMIN_MAX_CONTROL */
}

int main(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const uint32_t cull[2] = { 0, 1 };
    char name[64];
    int x, k;
#ifdef _WIN32
    _putenv("RECOMP_RASTER_THREADS=1");
#else
    setenv("RECOMP_RASTER_THREADS", "1", 1);
#endif
    m(0x0208, 0x0028);
    m(0x0200, (uint32_t)W << 16);
    m(0x0204, (uint32_t)H << 16);
    m(0x020C, ((W * 4u) << 16) | (W * 4u));
    m(0x0210, COLOR_AT);
    m(0x0214, ZETA_AT);
    m(0x0358, 0x01010101u);                        /* SET_COLOR_MASK: all */
    for (x = 0; x < 16; x++) mf(0x0680 + 4 * x, I[x]);
    m(0x1E94, 0);
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));
    m(0x1E60, 0); m(0x1E70, 0); m(0x0288, 4u); m(0x028C, 0x20u << 8);
    m(0x030C, 1);                                  /* DEPTH_TEST_ENABLE */

    for (k = 0; k < 2; k++) {
        const char *mode = k ? "cullnearfar" : "cull";
        limits(0.0f, 16777215.0f, cull[k]);
        clear_depth(0xFFFFFF00u);
        snprintf(name, sizeof name, "%s: far plane, lequal", mode);
        expect(name, flat(16777215.0f, LEQUAL, 0), W * H);
        snprintf(name, sizeof name, "%s: 16777214, always", mode);
        expect(name, flat(16777214.0f, ALWAYS, 0), W * H);
        snprintf(name, sizeof name, "%s: 16777216, always", mode);
        expect(name, flat(16777216.0f, ALWAYS, 0), 0);
        snprintf(name, sizeof name, "%s: 2e7, always", mode);
        expect(name, flat(2.0e7f, ALWAYS, 0), 0);
    }

    limits(0.0f, 16777215.0f, 0x10);
    clear_depth(0);
    expect("clamp: 16777216, always", flat(16777216.0f, ALWAYS, 1), W * H);
    expect("clamp: stored at the far plane (equal)", flat(16777215.0f, EQUAL, 0), W * H);

    limits(1000000.0f, 2000000.0f, 0);
    clear_depth(0);
    expect("window cull: 5e5, always", flat(500000.0f, ALWAYS, 0), 0);
    expect("window cull: 1.5e6, always", flat(1500000.0f, ALWAYS, 0), W * H);
    expect("window cull: 3e6, always", flat(3000000.0f, ALWAYS, 0), 0);
    limits(1000000.0f, 2000000.0f, 0x10);
    expect("window clamp: 5e5, always", flat(500000.0f, ALWAYS, 1), W * H);
    expect("window clamp: stored at 1e6 (equal)", flat(1000000.0f, EQUAL, 0), W * H);

    limits(0.0f, 0.0f, 0);
    clear_depth(0);
    printf("(limits never set: the executor's choice, not a console result)\n");
    expect("unset limits: 2e7, always", flat(2.0e7f, ALWAYS, 0), W * H);

    printf(s_fails ? "FAILED: %d\n" : "all passed\n", s_fails);
    return s_fails;
}

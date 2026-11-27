/* A quad at the far plane over a depth buffer cleared to it, on the software
 * rasteriser: depth test LEQUAL, every corner's z 0xFFFFFF, the clear value.
 * Every pixel passes on a GPU. The rasteriser's barycentrics do not sum to
 * exactly 1 in floats, so interpolated, z came out a step either side of the
 * plane and about half the pixels failed: a full-screen movie drawn so was
 * speckled with the clear colour. */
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

/* ---- vertex program words ---------------------------------------------- */
#define XYZW 0x1B
enum { V = 2, MOV = 1 };

/* mov o[out], v[vin] */
static void mov_out(uint32_t w[4], int vin, int out, int final)
{
    memset(w, 0, 16);
    w[1] = ((uint32_t)MOV << 21) | ((uint32_t)vin << 9) | XYZW;
    w[2] = (uint32_t)V << 26;
    w[3] = (0xFu << 12) | (1u << 11) | ((uint32_t)out << 3) | (uint32_t)final;
}

int main(void)
{
    /* Two triangles over the surface, corners off it on a slant so the
     * barycentrics are not round numbers. */
    static const float xy[6][2] = {
        {-3.25f, -2.5f}, {W + 5.5f, -1.75f}, {-2.5f, H + 4.25f},
        {W + 5.5f, -1.75f}, {W + 3.75f, H + 6.5f}, {-2.5f, H + 4.25f} };
    uint32_t prog[2][4], i, x, y, missed = 0;
    int k;

#ifdef _WIN32
    _putenv("RECOMP_RASTER_THREADS=1");
#else
    setenv("RECOMP_RASTER_THREADS", "1", 1);
#endif

    for (i = 0; i < 6; i++) {
        float pos[4] = { xy[i][0], xy[i][1], 16777215.0f, 1.0f };
        uint32_t col = 0xFF20C040u;
        memcpy(s_mem + POS_AT + 16u * i, pos, 16);
        memcpy(s_mem + DIFF_AT + 4u * i, &col, 4);
    }

    m(0x0208, 0x0028);                             /* SURFACE_FORMAT: A8R8G8B8, Z24S8 */
    m(0x0200, (uint32_t)W << 16);                  /* CLIP_HORIZONTAL */
    m(0x0204, (uint32_t)H << 16);                  /* CLIP_VERTICAL */
    m(0x020C, ((W * 4u) << 16) | (W * 4u));        /* SURFACE_PITCH */
    m(0x0210, COLOR_AT);                           /* SET_SURFACE_COLOR_OFFSET */
    m(0x0214, ZETA_AT);                            /* SET_SURFACE_ZETA_OFFSET */
    m(0x0358, 0x01010101u);                        /* SET_COLOR_MASK: all */
    m(0x1D8C, 0xFFFFFF00u);                        /* ZSTENCIL_CLEAR_VALUE: far */
    m(0x1D90, 0);                                  /* COLOR_CLEAR_VALUE: black */
    m(0x1D98, (uint32_t)W << 16);                  /* CLEAR_RECT_HORIZONTAL */
    m(0x1D9C, (uint32_t)H << 16);                  /* CLEAR_RECT_VERTICAL */
    m(0x1D94, 0xF3);                               /* CLEAR_SURFACE: colour, z, stencil */
    m(0x030C, 1);                                  /* DEPTH_TEST_ENABLE */
    m(0x0354, 0x203);                              /* DEPTH_FUNC: LEQUAL */
    m(0x035C, 0);                                  /* DEPTH_MASK: off */

    m(0x1E94, 2);                                  /* TRANSFORM_EXECUTION_MODE: program */
    m(0x1720, POS_AT);  m(0x1760, 2 | (4 << 4) | (16 << 8));       /* v0: float4 */
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));        /* v3: D3DCOLOR */
    mov_out(prog[0], 0, 0, 0);                     /* mov oPos, v0 */
    mov_out(prog[1], 3, 3, 1);                     /* mov oD0, v3 ; final */
    m(0x1E9C, 0);                                  /* _PROGRAM_LOAD: slot 0 */
    for (i = 0; i < 2; i++)
        for (k = 0; k < 4; k++)
            m(0x0B00 + 4u * (uint32_t)k, prog[i][k]);
    m(0x1EA0, 0);                                  /* _PROGRAM_START: slot 0 */

    m(0x17FC, 5);                                  /* BEGIN_END: triangles */
    m(0x1810, 5u << 24);                           /* DRAW_ARRAYS: 6 from 0 */
    m(0x17FC, 0);

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            uint32_t p;
            memcpy(&p, s_mem + COLOR_AT + 4u * (y * W + x), 4);
            missed += (p & 0xFFFFFFu) != 0x20C040u;
        }
    if (missed) {
        printf("FAIL: %u of %u pixels at the far plane failed LEQUAL\n", missed, W * H);
        return 1;
    }
    printf("nv2a flat depth: ok\n");
    return 0;
}

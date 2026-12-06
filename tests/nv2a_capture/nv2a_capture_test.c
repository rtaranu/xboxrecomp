/*
 * Captures a frame drawn by the CPU rasteriser and writes what it drew, for
 * nv2a-replay to draw again in a process that has nothing but the file.
 *
 * The frame leans on what a capture can lose: state set long before it, a
 * swizzled texture whose size comes from the format word, a vertex buffer the
 * title rewrites between two draws, vertices sent in the commands, a texture
 * the frame drew itself. The capture is taken with draws off, as under a host
 * renderer, after the same frame was drawn for comparison.
 *
 *   nv2a-capture-test <prefix>: <prefix>-0.nvcap and <prefix>.raw
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_capture.h"

#define MEM_BYTES 0x40000u
#define COLOR_AT  0x10000u
#define SMALL_AT  0x20000u
#define TEX_AT    0x30000u
#define POS_AT    0x32000u
#define UV_AT     0x33000u
#define ZETA_AT   0x38000u              /* a depth buffer, 16 bits */
#define W 64
#define H 48

static uint8_t s_mem[MEM_BYTES];

ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
/* Every other offset means an address it does not equal, as with memory
 * model 2: a replay that ignores what was resolved draws somewhere else. */
int xbox_mem2_phys_to_guest(uint32_t pa, uint32_t *va)
{
#if defined(CAPTURE_PAGES)
    if (pa >= 0x0F000000u && pa < 0x30000000u) {     /* resolved, never read */
        *va = pa + ((pa & ~0xFFFu) == 0x0F000000u && (pa & 0xFFFu) >= 0x800u
                    ? 0x00200000u : 0x00100000u);
        return 1;
    }
#endif
    if (pa < 0x01000000u || pa >= 0x01000000u + MEM_BYTES)
        return 0;
    *va = pa - 0x01000000u;
    return 1;
}
int xbox_mem2_arena_has(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
void xbox_RegisterTitleEvent(uint32_t guest_va) { (void)guest_va; }
void xbox_SetTitleEvent(uint32_t guest_va) { (void)guest_va; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
/* The object table: RAMHT's register (0: at RAMIN, 4 KB) and RAMIN. */
#define RAMIN 0x700000u
static uint32_t s_ramht_reg, s_ramin[0x100000 / 4];
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset)
{
    if (offset == 0x002210)
        return &s_ramht_reg;
    if (offset >= RAMIN && offset - RAMIN < sizeof s_ramin)
        return &s_ramin[(offset - RAMIN) / 4];
    return NULL;
}

static void object(uint32_t slot, uint32_t handle, uint32_t inst,
                   uint32_t w0, uint32_t w1, uint32_t w2)
{
    s_ramin[slot * 2] = handle;
    s_ramin[slot * 2 + 1] = 0x80000000u | (inst >> 4);
    s_ramin[inst / 4] = w0;
    s_ramin[inst / 4 + 1] = w1;
    s_ramin[inst / 4 + 2] = w2;
}

#define PIC_AT 0x34000u                 /* the CPU's picture a 2D copy reads */
static uint32_t pic(uint32_t x, uint32_t y) { return 0xFF000000u | y << 12 | x << 4 | 0x9; }

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);

static void method(uint32_t number, uint32_t value)
{
    nv2a_pb_exec_method(0, number, value);
}

static void method_float(uint32_t number, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    method(number, bits);
}

static void put_float(uint32_t address, float value)
{
    memcpy(s_mem + address, &value, sizeof value);
}

static void surface(uint32_t offset, uint32_t w, uint32_t h, uint32_t pitch)
{
    method(0x0200, w << 16);
    method(0x0204, h << 16);
    method(0x020C, pitch);
    method(0x0210, offset);
}

/* A quad in surface pixels through the composite matrix set below. */
static void put_quad(float x0, float y0, float x1, float y1)
{
    const float p[16] = { x0, y0, 0, 1,  x1, y0, 0, 1,  x1, y1, 0, 1,  x0, y1, 0, 1 };
    const float t[8]  = { 0, 0,  1, 0,  1, 1,  0, 1 };
    unsigned i;

    for (i = 0; i < 16; i++)
        put_float(POS_AT + 4 * i, p[i]);
    for (i = 0; i < 8; i++)
        put_float(UV_AT + 4 * i, t[i]);
}

static void draw_quad(void)
{
    method(0x17FC, 8);
    method(0x1810, 3u << 24);
    method(0x17FC, 0);
}

static void setup(void)
{
    static const float identity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    unsigned i;

    for (i = 0; i < 0x1000; i++)
        s_mem[TEX_AT + i] = (uint8_t)(i * 37 + 11);
    for (i = 0; i < W * 2 * H; i++)
        s_mem[ZETA_AT + i] = (uint8_t)(i * 29 + 3);
    method(0x0208, 0x0118);                          /* 32-bit, pitch */
    surface(0x01000000u + COLOR_AT, W, H, W * 4);
    for (i = 0; i < 16; i++)
        method_float(0x0680 + 4 * i, identity[i]);
    method(0x1E94, 0);
    method(0x1720, 0x01000000u + POS_AT);
    method(0x1760, 2 | (4 << 4) | (16 << 8));
    method(0x1720 + 4 * 9, 0x01000000u + UV_AT);
    method(0x1760 + 4 * 9, 2 | (2 << 4) | (8 << 8));
    /* The texture's size comes from the format word; the rectangle, sent
     * before it, is stale. */
    method(0x1B1C, (8u << 16) | 8u);
    method(0x1B00, 0x01000000u + TEX_AT);
    method(0x1B04, 0x28u | (0x06u << 8) | (1u << 16) | (5u << 20) | (5u << 24));
    method(0x1B08, 0x00010101u);
    method(0x1B14, 0x02062000u);
    method(0x1B0C, 0x4003FFC0u);
    /* 2D copies: bound here, before any capture, as a title binds them at
     * start; a DMA object over all of memory. */
    object(0, 0x11, 0x1000, 0x62, 0, 0);
    object(1, 0x10, 0x1010, 0x9F, 0, 0);
    object(2, 0x03, 0x1020, 0x3000u | 0x3D, MEM_BYTES - 1, 0x01000000u);
    nv2a_pb_exec_method(3, 0, 0x11);
    nv2a_pb_exec_method(2, 0, 0x10);
    nv2a_pb_exec_method(3, 0x184, 0x03);
    nv2a_pb_exec_method(3, 0x188, 0x03);
    nv2a_pb_exec_method(2, 0x2FC, 3);                /* SRCCOPY */
    for (i = 0; i < 8 * 4; i++) {
        uint32_t v = pic(i % 8, i / 8);
        memcpy(s_mem + PIC_AT + (i / 8) * 32 + 4 * (i % 8), &v, 4);
    }
}

/* The CPU's picture, 8 by 4, to (40, 2) of the frame. */
static void copy_picture(void)
{
    nv2a_pb_exec_method(3, 0x300, 0x0A);             /* A8R8G8B8 */
    nv2a_pb_exec_method(3, 0x304, (W * 4) << 16 | 32);
    nv2a_pb_exec_method(3, 0x308, PIC_AT);
    nv2a_pb_exec_method(3, 0x30C, COLOR_AT);
    nv2a_pb_exec_method(2, 0x300, 0);
    nv2a_pb_exec_method(2, 0x304, 2u << 16 | 40u);
    nv2a_pb_exec_method(2, 0x308, 4u << 16 | 8u);
}

static void frame(int salt)
{
    unsigned i, k;
    static const float tri[3][2] = { { 4, 30 }, { 20, 30 }, { 12, 46 } };

    /* A small target first, read back as a texture below. */
    surface(0x01000000u + SMALL_AT, 16, 16, 16 * 4);
    method(0x1D90, 0xFF00FF00u + (uint32_t)salt);
    method(0x1D94, 0xF0);
    put_quad(2, 2, 14, 14);
    draw_quad();

    surface(0x01000000u + COLOR_AT, W, H, W * 4);
    method(0x020C, (W * 2u) << 16 | W * 4u);         /* and a depth buffer, untested */
    method(0x0214, 0x01000000u + ZETA_AT);
    method(0x1D90, 0xFF203040u);
    method(0x1D94, 0xF0);
    put_quad(0, 0, 32, 24);
    draw_quad();
    put_quad(30, 10, 60, 40);                        /* the same buffer, rewritten */
    draw_quad();
    method(0x17FC, 5);                               /* vertices in the commands */
    for (i = 0; i < 3; i++) {
        for (k = 0; k < 2; k++)
            method_float(0x1818, tri[i][k]);
        method_float(0x1818, 0.0f);
        method_float(0x1818, 1.0f);
        method_float(0x1818, (float)(i & 1));
        method_float(0x1818, (float)(i >> 1));
    }
    method(0x17FC, 0);
    /* The small target as a linear texture. */
    method(0x1B00, 0x01000000u + SMALL_AT);
    method(0x1B04, 0x28u | (0x12u << 8) | (1u << 16));
    method(0x1B10, 64u << 16);
    method(0x1B1C, (16u << 16) | 16u);
    put_float(UV_AT + 8, 16); put_float(UV_AT + 16, 16); put_float(UV_AT + 20, 16);
    {
        const float p[8] = { 40, 40, 56, 40, 56, 47, 40, 47 };
        for (i = 0; i < 4; i++) {
            put_float(POS_AT + 16 * i, p[2 * i]);
            put_float(POS_AT + 16 * i + 4, p[2 * i + 1]);
        }
        put_float(UV_AT + 28, 16);
    }
    draw_quad();
    method(0x1B00, 0x01000000u + TEX_AT);
    method(0x1B1C, (8u << 16) | 8u);
    method(0x1B04, 0x28u | (0x06u << 8) | (1u << 16) | (5u << 20) | (5u << 24));
    copy_picture();
    method(0x0130, 0);                               /* FLIP_STALL */
}

/* Whether the capture holds the depth buffer's memory, as the title left it,
 * ahead of the second draw (the first into the frame with that buffer). */
static int zeta_saved_first(const char *path)
{
    static uint8_t want[W * 2 * H];
    uint32_t r[3], draws = 0, i;
    int after_state = 0, found = 0;
    FILE *f = fopen(path, "rb");

    for (i = 0; i < sizeof want; i++)
        want[i] = (uint8_t)(i * 29 + 3);
    if (!f || fseek(f, 8, SEEK_SET) != 0)
        return 0;
    while (!found && draws < 2 && fread(r, 4, 1, f) == 1) {
        if (r[0] == NV2A_CAPTURE_WORD) {
            if (fread(r, 4, 3, f) != 3)
                break;
            if (after_state && r[0] == 0 && r[1] == 0x17FC && r[2])
                draws++;
        } else if (r[0] == NV2A_CAPTURE_MEM || r[0] == NV2A_CAPTURE_REGS) {
            uint32_t kind = r[0];
            if (fread(r, 4, 2, f) != 2)
                break;
            if (kind == NV2A_CAPTURE_MEM && after_state && r[1] == sizeof want) {
                static uint8_t got[sizeof want];
                if (fread(got, 1, sizeof got, f) != sizeof got)
                    break;
                found = memcmp(got, want, sizeof want) == 0;
            } else if (fseek(f, (long)r[1], SEEK_CUR) != 0) {
                break;
            }
        } else if (r[0] == NV2A_CAPTURE_RESOLVE || r[0] == NV2A_CAPTURE_PAGE) {
            if (fread(r, 4, 2, f) != 2)
                break;
        } else if (r[0] == NV2A_CAPTURE_STATE_END) {
            after_state = 1;
        } else {
            break;
        }
    }
    fclose(f);
    return found;
}

#if defined(CAPTURE_PAGES)
/* Offsets the title resolved long before the capture: more pages than any
 * table of offsets kept, a few offsets in each, and one page whose second half
 * resolves elsewhere. */
#define PAGES_AT  0x10000000u
#define PAGES     70000u
#define PAGES_TO  0x00100000u           /* added to each one */
#define MIXED_AT  0x0F000000u           /* its second half: twice that */

static uint32_t s_page_seen[PAGES];
static uint32_t s_mixed_page, s_mixed_own;
#endif

#if defined(CAPTURE_EVERY) || defined(CAPTURE_PAGES)
/* How many records of `type` the file has; CAPTURE_PAGES also notes the
 * pages and offsets of the state it opens with. */
static unsigned records(const char *path, uint32_t type)
{
    uint32_t r[3];
    unsigned n = 0;
    int opening = 1;
    FILE *f = fopen(path, "rb");

    if (!f || fseek(f, 8, SEEK_SET) != 0)
        return 0;
    while (fread(r, 4, 1, f) == 1) {
        uint32_t kind = r[0];
        n += r[0] == type;
        opening &= r[0] != NV2A_CAPTURE_STATE_END;
        if (r[0] == NV2A_CAPTURE_WORD) {
            if (fread(r, 4, 3, f) != 3)
                break;
        } else if (r[0] == NV2A_CAPTURE_RESOLVE || r[0] == NV2A_CAPTURE_PAGE) {
            if (fread(r, 4, 2, f) != 2)
                break;
#if defined(CAPTURE_PAGES)
            if (!opening)
                continue;
            if (kind == NV2A_CAPTURE_PAGE && r[0] >= PAGES_AT
                && (r[0] - PAGES_AT) / 4096u < PAGES && r[1] == r[0] + PAGES_TO)
                s_page_seen[(r[0] - PAGES_AT) / 4096u]++;
            if (kind == NV2A_CAPTURE_PAGE && r[0] == MIXED_AT && r[1] == MIXED_AT + PAGES_TO)
                s_mixed_page++;
            if (kind == NV2A_CAPTURE_RESOLVE && r[0] == MIXED_AT + 0x900
                && r[1] == MIXED_AT + 0x900 + 2 * PAGES_TO)
                s_mixed_own++;
#else
            (void)kind;
#endif
        } else if (r[0] == NV2A_CAPTURE_MEM || r[0] == NV2A_CAPTURE_REGS) {
            if (fread(r, 4, 2, f) != 2 || fseek(f, (long)r[1], SEEK_CUR) != 0)
                break;
        } else if (r[0] != NV2A_CAPTURE_STATE_END && r[0] != NV2A_CAPTURE_STATE_BEGIN) {
            break;
        }
    }
    fclose(f);
    return n;
}
#endif

int main(int argc, char **argv)
{
    static uint8_t drawn[W * H * 4];
    char env[1200], go[1100];
    unsigned distinct = 0, i;
    FILE *f;

    if (argc < 2)
        return 2;
    snprintf(env, sizeof env, "RECOMP_FRAME_CAPTURE=%s", argv[1]);
#if defined(_WIN32)
    _putenv(env);
#else
    putenv(env);
#endif
    for (i = 0; i < 3; i++) {                        /* a new capture takes the first free number */
        snprintf(go, sizeof go, "%s-%u.nvcap", argv[1], i);
        remove(go);
    }
#if defined(CAPTURE_BOOT)
    /* From <prefix>.boot, as a relaunched title: from the first command, into
     * -1 since -0 is there. */
    snprintf(go, sizeof go, "%s.boot", argv[1]);
    f = fopen(go, "wb");
    if (!f)
        return 2;
    fclose(f);
    snprintf(go, sizeof go, "%s-0.nvcap", argv[1]);
    f = fopen(go, "wb");
    if (!f)
        return 2;
    fclose(f);
    nv2a_capture_init();
    setup();
    frame(2);
    memcpy(drawn, s_mem + COLOR_AT, sizeof drawn);
    snprintf(go, sizeof go, "%s.boot", argv[1]);
    f = fopen(go, "rb");
    if (f) {
        fprintf(stderr, "FAIL: %s is still there\n", go);
        return 1;
    }
    snprintf(go, sizeof go, "%s-0.nvcap", argv[1]);
    f = fopen(go, "rb");
    if (!f || fgetc(f) != EOF) {
        fprintf(stderr, "FAIL: %s was written over\n", go);
        return 1;
    }
    fclose(f);
    snprintf(env, sizeof env, "%s.raw", argv[1]);
    f = fopen(env, "wb");
    if (!f || fwrite(drawn, W * 4, H, f) != H)
        return 2;
    fclose(f);
    printf("captured from the start\n");
    return 0;
#elif defined(CAPTURE_EVERY)
    /* Two frames, one in every two, asked for as the renderer's key does: the
     * second one taken comes after a frame left out, which changed a texture
     * and the filtering. */
    {
        static char frames[] = "RECOMP_FRAME_CAPTURE_FRAMES=2";
        static char every[] = "RECOMP_FRAME_CAPTURE_EVERY=2";
#if defined(_WIN32)
        _putenv(frames);
        _putenv(every);
#else
        putenv(frames);
        putenv(every);
#endif
    }
    nv2a_capture_init();
    setup();
    frame(0);
    nv2a_capture_request();
    frame(1);                                        /* sees the request at its end */
    frame(2);                                        /* captured */
    for (i = 0; i < 0x1000; i++)
        s_mem[TEX_AT + i] = (uint8_t)(i * 53 + 7);
    method(0x1B14, 0x01012000u);                     /* nearest, both ways */
    frame(5);                                        /* left out */
    frame(4);                                        /* captured */
    memcpy(drawn, s_mem + COLOR_AT, sizeof drawn);
    frame(3);                                        /* after the end */
    snprintf(go, sizeof go, "%s-0.nvcap", argv[1]);
    if (records(go, NV2A_CAPTURE_STATE_BEGIN) != 1 || records(go, NV2A_CAPTURE_STATE_END) != 2) {
        fprintf(stderr, "FAIL: %s has not one gap\n", go);
        return 1;
    }
    snprintf(env, sizeof env, "%s.raw", argv[1]);
    f = fopen(env, "wb");
    if (!f || fwrite(drawn, W * 4, H, f) != H)
        return 2;
    fclose(f);
    printf("captured one in two\n");
    return 0;
#elif defined(CAPTURE_PAGES)
    nv2a_capture_init();
    setup();
    for (i = 0; i < PAGES; i++) {                   /* three offsets a page */
        method(0x1B00, PAGES_AT + i * 4096u + 0x10u);
        method(0x1B00, PAGES_AT + i * 4096u + 0x800u);
        method(0x1B00, PAGES_AT + i * 4096u + 0xFF0u);
    }
    method(0x1B00, MIXED_AT + 0x100);
    method(0x1B00, MIXED_AT + 0x900);
    method(0x1B00, 0x01000000u + TEX_AT);            /* the frame's texture again */
    frame(0);
    nv2a_capture_request();
    frame(1);                                        /* sees the request at its end */
    frame(2);                                        /* captured */
    memcpy(drawn, s_mem + COLOR_AT, sizeof drawn);
    frame(3);
    snprintf(go, sizeof go, "%s-0.nvcap", argv[1]);
    records(go, NV2A_CAPTURE_PAGE);
    for (i = 0; i < PAGES; i++)
        if (s_page_seen[i] != 1) {
            fprintf(stderr, "FAIL: page %u is in the capture's state %u times, not once\n",
                    i, s_page_seen[i]);
            return 1;
        }
    if (s_mixed_page != 1 || s_mixed_own != 1) {
        fprintf(stderr, "FAIL: the page that resolves two ways: page %u, own offset %u\n",
                s_mixed_page, s_mixed_own);
        return 1;
    }
    snprintf(env, sizeof env, "%s.raw", argv[1]);
    f = fopen(env, "wb");
    if (!f || fwrite(drawn, W * 4, H, f) != H)
        return 2;
    fclose(f);
    printf("captured %u pages resolved before it\n", PAGES);
    return 0;
#endif
    nv2a_capture_init();
    setup();
    frame(0);
    frame(2);
    memcpy(drawn, s_mem + COLOR_AT, sizeof drawn);
    {
        uint32_t v;
        memcpy(&v, drawn + (3 * W + 41) * 4, 4);
        if (v != pic(1, 1)) {
            fprintf(stderr, "FAIL: the 2D copy is not in the frame: %08X\n", v);
            return 1;
        }
    }
    snprintf(go, sizeof go, "%s.go", argv[1]);
    f = fopen(go, "wb");
    if (!f)
        return 2;
    fclose(f);
    frame(1);                                        /* sees .go at its end */
    frame(2);                                        /* captured */
    f = fopen(go, "rb");
    if (f) {
        fprintf(stderr, "FAIL: %s is still there\n", go);
        return 1;
    }
    frame(3);                                        /* must not be captured */
    snprintf(go, sizeof go, "%s-0.nvcap", argv[1]);
    if (!zeta_saved_first(go)) {
        fprintf(stderr, "FAIL: the depth buffer's memory is not saved before it is drawn\n");
        return 1;
    }
    for (i = 4; i < W * H * 4; i += 4)
        distinct += memcmp(drawn + i, drawn + i - 4, 4) != 0;
    if (distinct < 200) {
        fprintf(stderr, "FAIL: the frame is nearly flat (%u changes)\n", distinct);
        return 1;
    }
    snprintf(env, sizeof env, "%s.raw", argv[1]);
    f = fopen(env, "wb");
    if (!f || fwrite(drawn, W * 4, H, f) != H)
        return 2;
    fclose(f);
    printf("captured, %u changes\n", distinct);
    return 0;
}

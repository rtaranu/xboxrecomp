/*
 * Draws a captured frame again, offline, with the executor's own code
 * (RECOMP_FRAME_CAPTURE, src/kernel/nv2a_capture.c). How to use it:
 * docs/technical/nv2a-replay.md, or --help.
 *
 *   nv2a-replay <file.nvcap> [--mode draw|vulkan|transform|walk] [--repeat N]
 *               [--bmp out.bmp] [--bmp-full out.bmp] [--raw out.bin] [--expect in.bin]
 *               [--mem <hex va> <bytes> out.bin] [--frames prefix] [--frames-full prefix]
 *               [--skip frame:first[-last],...]
 *               [--watch x,y,w,h[,hex va] --watch-frames n,...]
 *
 * --mode says how far the executor goes, and so where its time goes:
 *   walk       every command, no vertices (a batch back end takes each batch)
 *   transform  the same, and every vertex is transformed on the CPU
 *   draw       everything: the CPU rasteriser, into the replay's own memory
 *   vulkan     everything: the Vulkan rasteriser (built with XBOXRECOMP_NV2A_VK)
 * The time printed covers the commands, not the copying of saved memory. Unless
 * RECOMP_NV2A_VK_COPYBACK=always, a vulkan pass ends before the GPU does: the mean, over
 * all but the first two, is the one to read.
 *
 * --bmp and --raw write the frame shown by the last flip, read in the colour
 * format it was drawn in (16-bit ones too); --expect compares it with a --raw
 * file and fails if a pixel differs. --mem writes guest memory as the last
 * pass left it (on vulkan, after the surfaces are stored): a target the frame
 * drew into and then sampled, for one. --frames writes every frame shown, as
 * <prefix>0000.bmp on, in one pass (on vulkan each waits for the GPU: not timed).
 *
 * To find the draws behind a picture: frames count flips from 0, draws
 * SET_BEGIN_END from 0 in each frame. --skip leaves those draws out (frame '*':
 * in every frame). --watch reads a region of memory's pixels after each draw in
 * the --watch-frames and says, for the pixels that end otherwise than in the
 * first of them, which draw each came from in each frame (colours only).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nv2a_backend_batch.h"
#include "nv2a_capture.h"
#if defined(XBOXRECOMP_NV2A_VK)
#include "nv2a_vk.h"
#endif
#include "nv2a_perf.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* ---- guest memory: 4 GB of addresses, pages appear as they are touched -- */

static uint8_t *s_mem;

#if defined(_WIN32)
/* The contiguous window is seen twice, as on the console (guest_guard.h), and
 * a third time at no guest address. */
#define WINDOW_BYTES 0x4000000u
static void *s_window, *s_tiled, *s_spare;

static void *reserve(uint8_t *at, SIZE_T bytes)
{
    return VirtualAlloc(at, bytes, MEM_RESERVE, PAGE_READWRITE);
}

static int map_views(HANDLE section)
{
    void *low, *middle, *high;

    s_mem = (uint8_t *)reserve(NULL, (SIZE_T)0x100000000ull);
    if (!s_mem || !section)
        return 0;
    VirtualFree(s_mem, 0, MEM_RELEASE);         /* nothing else runs yet */
    low = reserve(s_mem, 0x80000000u);
    s_window = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, 0, s_mem + 0x80000000u);
    middle = reserve(s_mem + 0x80000000u + WINDOW_BYTES, 0x70000000u - WINDOW_BYTES);
    s_tiled = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, 0, s_mem + 0xF0000000u);
    high = reserve(s_mem + 0xF0000000u + WINDOW_BYTES, 0x10000000u - WINDOW_BYTES);
    s_spare = MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    return low && s_window && middle && s_tiled && high && s_spare;
}

static LONG CALLBACK commit_on_touch(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    ULONG_PTR at;

    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    at = r->ExceptionInformation[1];
    if (at < (ULONG_PTR)s_mem || at >= (ULONG_PTR)s_mem + 0x100000000ull)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!VirtualAlloc((void *)(at & ~(ULONG_PTR)0xFFFF), 0x10000, MEM_COMMIT,
                      PAGE_READWRITE))
        return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

static int memory_init(void)
{
#if defined(_WIN32)
    if (!map_views(CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                      WINDOW_BYTES, NULL)))
        return 0;
    AddVectoredExceptionHandler(1, commit_on_touch);
#else
    s_mem = (uint8_t *)mmap(NULL, 0x100000000ull, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (s_mem == (uint8_t *)MAP_FAILED)
        s_mem = NULL;
#endif
    return s_mem != NULL;
}

/* ---- what the executor needs from the runtime --------------------------- */

typedef struct { uint32_t offset, va; } Resolved;
static Resolved *s_res, *s_page;        /* each sorted by offset */
static uint32_t s_res_count, s_page_count;

static int find(const Resolved *in, uint32_t n, uint32_t offset, uint32_t *va)
{
    uint32_t lo = 0, hi = n;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (in[mid].offset == offset) {
            *va = in[mid].va;
            return 1;
        }
        if (in[mid].offset < offset)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

static uint32_t s_shown_va, s_shown_pitch, s_flips;
static const char *s_frames;            /* --frames: where each shown frame goes */
static int s_frames_full;               /* --frames-full: at the drawing scale */
static int s_vulkan;

ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
int xbox_ContiguousViews(void **window, void **tiled, size_t *tiled_bytes,
                         void **spare, size_t *bytes)
{
#if defined(_WIN32)
    *window = s_window;
    *tiled = s_tiled;
    *spare = s_spare;
    *tiled_bytes = *bytes = WINDOW_BYTES;
    return 1;
#else
    (void)window; (void)tiled; (void)tiled_bytes; (void)spare; (void)bytes;
    return 0;
#endif
}
/* Every DMA offset means what it meant when the frame was captured: its own
 * record, or its page's. */
int xbox_mem2_phys_to_guest(uint32_t pa, uint32_t *va)
{
    if (find(s_res, s_res_count, pa, va))
        return 1;
    if (!find(s_page, s_page_count, pa & ~0xFFFu, va))
        return 0;
    *va += pa & 0xFFFu;
    return 1;
}
int xbox_mem2_arena_has(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 1; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch)
{
    s_shown_va = va;
    s_shown_pitch = pitch;
}
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_Nv2aFrameCounterFlip(void) { s_flips++; }
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
int xbox_DisplayIsWide(void) { return 0; }
void xbox_SetVideoWidescreen(int on) { (void)on; }
int xbox_FramebufferWindowFullscreen(int on) { (void)on; return 0; }
void *xbox_FramebufferWindowHandle(void) { return NULL; }
void xbox_FramebufferWindowSetExternal(int on) { (void)on; }
void xbox_FramebufferWindowOnKey(int (*fn)(unsigned key)) { (void)fn; }
void xbox_FramebufferWindowOnOpen(void (*fn)(void *hwnd)) { (void)fn; }
void xbox_FramebufferWindowOnInput(int (*fn)(unsigned message, uintptr_t w, intptr_t l)) { (void)fn; }
void xbox_InputSetOverlay(int on) { (void)on; }
void xbox_InputKeysClear(void) {}
void recomp_exit_hook_run(const char *why) { (void)why; }
int xbox_FramebufferOverlayState(void) { return 0; }
void xbox_FramebufferOverlay(uint32_t *rgb) { (void)rgb; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
void xbox_RegisterTitleEvent(uint32_t guest_va) { (void)guest_va; }
void xbox_SetTitleEvent(uint32_t guest_va) { (void)guest_va; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
/* The register file as far as the capture saved it (the object table); none
 * before its first REGS record, as in captures that have none. */
#define REG_BYTES 0x800000u
static uint32_t *s_regs;
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset)
{
    return s_regs && offset + 4 <= REG_BYTES ? &s_regs[offset / 4] : NULL;
}

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern int nv2a_pb_exec_run(uint32_t method, const uint32_t *p, uint32_t n);
extern int nv2a_pb_exec_constant_word(uint32_t method, uint32_t param);

/* ---- how far to go ------------------------------------------------------ */

static int s_transform;
static uint32_t s_batches, s_vertices, s_max;
static Nv2aVshOutput *s_out;

static int take_batch(const Nv2aRawBatch *b)
{
    s_batches++;
    s_vertices += b->index_count;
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

/* ---- the file ----------------------------------------------------------- */

static uint8_t *s_file;
static size_t s_size;

static uint32_t u32(size_t at)
{
    uint32_t v;
    memcpy(&v, s_file + at, 4);
    return v;
}

/* The record at `at`: its type and the offset of the next; 0 at the end. */
static uint32_t record(size_t at, size_t *next)
{
    uint32_t type;

    if (at + 4 > s_size)
        return 0;
    type = u32(at);
    switch (type) {
    case NV2A_CAPTURE_WORD:      *next = at + 16; break;
    case NV2A_CAPTURE_RESOLVE:
    case NV2A_CAPTURE_PAGE:      *next = at + 12; break;
    case NV2A_CAPTURE_STATE_END:
    case NV2A_CAPTURE_STATE_BEGIN: *next = at + 4; break;
    case NV2A_CAPTURE_MEM:
    case NV2A_CAPTURE_REGS:
        if (at + 12 > s_size)
            return 0;
        *next = at + 12 + (size_t)u32(at + 8);
        break;
    default:
        fprintf(stderr, "bad record %u at %zu\n", type, at);
        return 0;
    }
    return *next <= s_size ? type : 0;
}

static int by_offset(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t at, next;
    uint32_t type;
    long size;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    s_file = (uint8_t *)malloc(size > 0 ? (size_t)size : 1);
    s_size = s_file && size > 0 ? fread(s_file, 1, (size_t)size, f) : 0;
    fclose(f);
    if (s_size < 8 || memcmp(s_file, NV2A_CAPTURE_MAGIC, 8) != 0)
        return 0;
    for (at = 8; (type = record(at, &next)) != 0; at = next) {
        s_res_count += type == NV2A_CAPTURE_RESOLVE;
        s_page_count += type == NV2A_CAPTURE_PAGE;
    }
    s_res = malloc((s_res_count + 1) * sizeof *s_res);
    s_page = malloc((s_page_count + 1) * sizeof *s_page);
    if (!s_res || !s_page)
        return 0;
    s_res_count = s_page_count = 0;
    for (at = 8; (type = record(at, &next)) != 0; at = next) {
        Resolved *to = type == NV2A_CAPTURE_RESOLVE ? &s_res[s_res_count++]
                     : type == NV2A_CAPTURE_PAGE ? &s_page[s_page_count++] : NULL;
        if (to) {
            to->offset = u32(at + 4);
            to->va = u32(at + 8);
        }
    }
    qsort(s_res, s_res_count, sizeof *s_res, by_offset);
    qsort(s_page, s_page_count, sizeof *s_page, by_offset);
    return 1;
}

void xbox_HostSleepNs(uint64_t ns) { (void)ns; }
uint64_t xbox_HostNowNs(void)
{
#if defined(_WIN32)
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
#endif
}

static double now_ms(void) { return (double)xbox_HostNowNs() / 1e6; }

/* The words from here on that are for this method, as the walker finds them. */
static uint32_t run(size_t at, uint32_t method, uint32_t *p, uint32_t most, size_t *next)
{
    uint32_t n = 0;

    while (n < most && at + 16 <= s_size && u32(at) == NV2A_CAPTURE_WORD && u32(at + 4) == 0
           && u32(at + 8) == method) {
        p[n++] = u32(at + 12);
        at += 16;
    }
    *next = at;
    return n;
}

/* ---- --skip and --watch: draws by frame and number --------------------- */

/* Frames count flips from the pass's start, draws SET_BEGIN_END from the
 * frame's: both from 0, as --frames numbers its pictures. */
static uint32_t s_draw, s_passes;

#define SKIPS 64
static struct { uint32_t frame, first, last; } s_skip[SKIPS];   /* frame ~0u: every */
static uint32_t s_skips;

/* "frame:first[-last]" lists, comma-separated; frame may be '*'. */
static int parse_skip(const char *s)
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

/* --watch x,y,w,h[,va]: in the --watch-frames of the first pass, the region's
 * colours after every draw and clear, read as the title would (on vulkan each
 * waits for the GPU), and the draw each pixel came from: the last without
 * blending, so a glow over everything does not hide it. In memory's pixels, as
 * --frames shows them; of the surface shown at the frame's end unless va says
 * which. Depths are not read: the card's stay on the card. */
#define WATCH_FRAMES 16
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

static int parse_watch(const char *s)
{
    int n = sscanf(s, "%u,%u,%u,%u,%x", &s_wx, &s_wy, &s_ww, &s_wh, &s_wva);

    s_watch = (n == 4 || n == 5) && s_ww && s_wh;
    return s_watch;
}

static int parse_watch_frames(const char *s)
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
    if (s_vulkan)
        nv2a_vk_peek(t->color_va + s_wy * pitch, (uint32_t)bytes, s_wrows);
    else
#endif
        memcpy(s_wrows, s_mem + t->color_va + (size_t)s_wy * pitch, bytes);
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
static void watch_before(const Nv2aTarget *t, int kind)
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
static void watch_after(void)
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
    d.draw = s_draw;
    d.hash = 2166136261u;
    for (k = 0; k < size; k++)
        if (memcmp(color + k * bpp, s->color + k * bpp, bpp)) {
            d.changed++;
            d.hash = fnv(fnv(d.hash, (const uint8_t *)&k, 4), color + k * bpp, bpp);
            if (s_wt_kind != 3)
                s->from[k] = s_wt_kind == 1 ? s_draw : WATCH_CLEARED;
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
static void watch_frame(uint32_t frame)
{
    uint32_t i;

    s_watching = -1;
    s_wt_kind = 0;
    s_wsurf_n = 0;
    if (!s_watch || s_passes)
        return;
    for (i = 0; i < s_wframes; i++)
        if (s_wframe[i] == frame)
            s_watching = (int)i;
}

/* The frame's end: its watched surface kept, the one just shown by default. */
static void watch_shown(void)
{
    WatchSurface *e;
    uint32_t i, va = s_wva ? s_wva : s_shown_va;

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
static void watch_report(void)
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

/* One pass over the file. Returns the milliseconds its commands took, the
 * ones that only set the state up excluded (at the start, and after each
 * gap where frames were left out). */
static void frame_out(void);

static double play(uint32_t *words)
{
    size_t at, next;
    uint32_t type, flips = s_flips;
    double spent = 0.0, from = now_ms();
    int setting_up = 0, skipping = 0;
    uint32_t first_flip = s_flips, frame = 0, draws = 0;

    *words = 0;
    s_draw = ~0u;
    watch_frame(0);
    for (at = 8; (type = record(at, &next)) != 0; at = next) {
        if (s_flips != flips) {                 /* the frame just shown */
            watch_shown();
            if (s_frames) {
                spent += now_ms() - from;
                frame_out();
                from = now_ms();
            }
            frame = s_flips - first_flip;
            draws = 0;
            s_draw = ~0u;
            watch_frame(frame);
        }
        flips = s_flips;
        if (type == NV2A_CAPTURE_WORD && u32(at + 4) == 0 && u32(at + 8) == 0x17FC) {
            if (u32(at + 12)) {                 /* a draw begins: numbered from 0 */
                s_draw = draws++;
                skipping = skipped(frame, s_draw);
            } else if (skipping) {
                skipping = 0;
                continue;
            }
        }
        if (skipping)                           /* --skip: up to its END */
            continue;
        if (type == NV2A_CAPTURE_WORD) {
            uint32_t subch = u32(at + 4), method = u32(at + 8), param = u32(at + 12);
            uint32_t p[128], n;
            size_t after;

            if (subch == 0 && (method == 0x1800 || method == 0x1808 || method == 0x1818)
                && (n = run(at, method, p, 128, &after)) > 1 && nv2a_pb_exec_run(method, p, n)) {
                next = after;
                *words += setting_up ? 0 : n;
                continue;
            }
            if (!(subch == 0 && method >= 0x0B80u && method < 0x0C00u
                  && nv2a_pb_exec_constant_word(method, param)))
                nv2a_pb_exec_method(subch, method, param);
            watch_after();
            *words += !setting_up;
        } else if (type == NV2A_CAPTURE_MEM) {
            if (!setting_up)
                spent += now_ms() - from;
            memcpy(s_mem + u32(at + 4), s_file + at + 12, u32(at + 8));
            from = now_ms();
        } else if (type == NV2A_CAPTURE_REGS) {
            uint32_t off = u32(at + 4), n = u32(at + 8);

            if (!s_regs)
                s_regs = (uint32_t *)calloc(REG_BYTES / 4, 4);
            if (s_regs && off < REG_BYTES && n <= REG_BYTES - off)
                memcpy((uint8_t *)s_regs + off, s_file + at + 12, n);
        } else if (type == NV2A_CAPTURE_STATE_BEGIN) {
            spent += now_ms() - from;
            setting_up = 1;
        } else if (type == NV2A_CAPTURE_STATE_END && setting_up) {
            setting_up = 0;
            from = now_ms();
        } else if (type == NV2A_CAPTURE_STATE_END) {
            spent = 0.0;
            *words = 0;
            s_batches = s_vertices = 0;
            from = now_ms();
        }
    }
    if (s_flips != flips) {
        watch_shown();
        if (s_frames)
            frame_out();
    }
    s_watching = -1;
    s_passes++;
    return spent + (now_ms() - from);
}

/* The surface last shown, as 0xAARRGGBB. Its size is not part of a present:
 * the largest clip sent says it (method 0x0200 across, 0x0204 down); a row
 * can be longer than the picture. */
static uint32_t shown_clip(uint32_t method)
{
    size_t at, next;
    uint32_t type, n, most = 0;

    for (at = 8; (type = record(at, &next)) != 0; at = next)
        if (type == NV2A_CAPTURE_WORD && u32(at + 4) == 0 && u32(at + 8) == method) {
            n = (u32(at + 12) & 0xFFFF) + (u32(at + 12) >> 16);
            if (n > most)
                most = n;
        }
    return most;
}

static const uint8_t *shown_row(uint32_t y)
{
    return s_mem + s_shown_va + (size_t)y * s_shown_pitch;
}

/* The colour format of each surface drawn or cleared into, by its address,
 * from the executor's capture hooks: what the shown one's pixels are read
 * as. Installed only when a picture is asked for, so timings are as before. */
static struct { uint32_t va, format, w, h; } s_drawn[64];
static uint32_t s_drawn_n;

/* Its format, and the widest and highest clip sent for it: its size. */
static void note_target(const Nv2aTarget *t)
{
    uint32_t i, n = sizeof s_drawn / sizeof s_drawn[0], w, h;

    if (!t || !t->color_va)
        return;
    w = t->clip_x + t->clip_w;          /* in memory's pixels, as the rows are */
    h = t->clip_y + t->clip_h;
    for (i = 0; i < s_drawn_n && i < n && s_drawn[i].va != t->color_va; i++)
        ;
    if (i == s_drawn_n || i == n) {
        i = s_drawn_n++ % n;
        s_drawn[i].va = t->color_va;
        s_drawn[i].w = s_drawn[i].h = 0;
    }
    s_drawn[i].format = t->format & 0xF;
    if (w > s_drawn[i].w)
        s_drawn[i].w = w;
    if (h > s_drawn[i].h)
        s_drawn[i].h = h;
}

static void hook_word(uint32_t subch, uint32_t method, uint32_t param)
{
    (void)subch; (void)method; (void)param;
}
static void hook_resolved(uint32_t offset, uint32_t va) { (void)offset; (void)va; }
static void hook_batch(const Nv2aRawBatch *b)
{
    note_target(b->target);
    watch_before(b->target, b->regs[0x0304 / 4] & 1 ? 3 : 1);  /* SET_BLEND_ENABLE */
}
static void hook_clear(const Nv2aTarget *t)
{
    note_target(t);
    watch_before(t, 2);
}
static void hook_flip(void) {}
static int  hook_saving(void) { return 0; }
static const Nv2aCaptureHooks s_hooks = {
    hook_word, hook_resolved, hook_batch, hook_clear, hook_flip, NULL, hook_saving
};

/* The shown surface's colour format, SET_SURFACE_FORMAT's field: 1-2
 * X1R5G5B5, 3 R5G6B5, 4-8 32-bit (X8R8G8B8, X1A7R8G8B8, A8R8G8B8), 9 B8,
 * 10 G8B8; and its size. 0: never drawn into here, taken as 32-bit. */
static uint32_t shown_format(uint32_t *w, uint32_t *h)
{
    uint32_t i, n = sizeof s_drawn / sizeof s_drawn[0];

    for (i = 0; i < s_drawn_n && i < n; i++)
        if (s_drawn[i].va == s_shown_va) {
            *w = s_drawn[i].w;
            *h = s_drawn[i].h;
            return s_drawn[i].format;
        }
    *w = *h = 0;
    return 0;
}

static uint32_t format_bytes(uint32_t format)
{
    switch (format) {
    case 1: case 2: case 3: case 10: return 2;
    case 9:                          return 1;
    default:                         return 4;
    }
}

static uint8_t bits_up(uint32_t v, int bits)
{
    return (uint8_t)(bits == 5 ? (v << 3) | (v >> 2) : (v << 2) | (v >> 4));
}

/* Pixel x of a shown row as blue, green, red. */
static void shown_bgr(const uint8_t *row, uint32_t x, uint32_t format, uint8_t *bgr)
{
    uint32_t v;

    switch (format) {
    case 1: case 2:
        v = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
        bgr[0] = bits_up(v & 0x1F, 5);
        bgr[1] = bits_up((v >> 5) & 0x1F, 5);
        bgr[2] = bits_up((v >> 10) & 0x1F, 5);
        break;
    case 3:
        v = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
        bgr[0] = bits_up(v & 0x1F, 5);
        bgr[1] = bits_up((v >> 5) & 0x3F, 6);
        bgr[2] = bits_up((v >> 11) & 0x1F, 5);
        break;
    case 9:                                     /* one channel: as grey */
        bgr[0] = bgr[1] = bgr[2] = row[x];
        break;
    case 10:
        bgr[0] = row[2 * x];
        bgr[1] = row[2 * x + 1];
        bgr[2] = 0;
        break;
    default:
        memcpy(bgr, row + 4 * x, 3);
        break;
    }
}

/* Rows of pixels in `format`, `pitch` bytes apart from `base`, as a BMP. */
static int write_bmp(const char *path, uint32_t w, uint32_t h, uint32_t format,
                     const uint8_t *base, size_t pitch)
{
    uint8_t head[54] = { 'B', 'M' };
    uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * h, v, x, y;
    uint8_t *line = (uint8_t *)calloc(1, row);
    FILE *f = fopen(path, "wb");

    if (!f || !line)
        return 0;
    memcpy(head + 2, &size, 4);
    v = 54;  memcpy(head + 10, &v, 4);
    v = 40;  memcpy(head + 14, &v, 4);
    memcpy(head + 18, &w, 4);
    memcpy(head + 22, &h, 4);
    head[26] = 1;
    head[28] = 24;
    fwrite(head, 1, sizeof head, f);
    for (y = h; y-- > 0; ) {
        for (x = 0; x < w; x++)
            shown_bgr(base + (size_t)y * pitch, x, format, line + 3 * x);
        fwrite(line, 1, row, f);
    }
    free(line);
    return fclose(f) == 0;
}

/* The shown surface's size and colour format. */
static uint32_t shown_size(uint32_t *w, uint32_t *h, uint32_t *bytes)
{
    static uint32_t clip_w, clip_h;
    uint32_t format = shown_format(w, h);

    *bytes = format_bytes(format);
    if (!*h || !*w) {                   /* not drawn here: the largest clip sent */
        if (!clip_h) {
            clip_h = shown_clip(0x0204);
            clip_w = shown_clip(0x0200);
        }
        if (!*h)
            *h = clip_h;
        if (!*w)
            *w = clip_w;
    }
    if (!*w || *w > s_shown_pitch / *bytes)
        *w = s_shown_pitch / *bytes;
    return format;
}

/* --frames: <prefix>NNNN.bmp, numbered by flip from 0 across passes. */
static void frame_out(void)
{
    static unsigned n;
    char name[1024];
    uint32_t w, h, bytes, format;

#if defined(XBOXRECOMP_NV2A_VK)
    if (s_vulkan)
        nv2a_vk_store();
#endif
    format = shown_size(&w, &h, &bytes);
    snprintf(name, sizeof name, "%s%04u.bmp", s_frames, n++);
#if defined(XBOXRECOMP_NV2A_VK)
    if (s_vulkan && s_frames_full && s_shown_va && h) {  /* at the drawing scale */
        uint32_t fw, fh, fb, scale;
        uint8_t *full = nv2a_vk_read_scaled(s_shown_va, &fw, &fh, &fb, &scale);

        if (full && fb == bytes) {
            uint32_t cw = w * scale < fw ? w * scale : fw, ch = h * scale < fh ? h * scale : fh;

            if (!write_bmp(name, cw, ch, format, full, (size_t)fw * fb))
                fprintf(stderr, "cannot write %s\n", name);
            free(full);
            return;
        }
        free(full);
    }
#endif
    if (s_shown_va && h && !write_bmp(name, w, h, format, shown_row(0), s_shown_pitch))
        fprintf(stderr, "cannot write %s\n", name);
}

#define USAGE \
    "usage: nv2a-replay <file.nvcap> [--mode draw|vulkan|transform|walk] [--repeat N]\n" \
    "                   [--bmp out.bmp] [--bmp-full out.bmp] [--raw out.bin] [--expect in.bin]\n" \
    "                   [--mem <hex va> <bytes> out.bin] [--frames prefix] [--frames-full prefix]\n" \
    "                   [--skip frame:first[-last],...]\n" \
    "                   [--watch x,y,w,h[,hex va] --watch-frames n,...]\n"
#define HELP USAGE \
    "\nDraws a captured frame's commands again (docs/technical/nv2a-replay.md).\n\n" \
    "  --mode M            walk: commands only; transform: and vertices on the CPU;\n" \
    "                      draw: the CPU rasteriser (default); vulkan: the Vulkan one\n" \
    "  --repeat N          N passes, for timing; read the mean (all but the first two)\n" \
    "  --bmp F             the frame shown by the last flip, from guest memory\n" \
    "  --bmp-full F        the same at the drawing scale, from the card (vulkan)\n" \
    "  --raw F             that frame's pixels, raw; --expect F fails if one differs\n" \
    "  --mem VA BYTES F    guest memory at VA (hex) after the last pass\n" \
    "  --frames P          every frame shown, as P0000.bmp, P0001.bmp, ... (folder must exist)\n" \
    "  --frames-full P     the same at the drawing scale, from the card (vulkan)\n" \
    "  --skip F:A[-B],...  leave out draws A to B of frame F ('*': every frame); 64 at most\n" \
    "  --watch X,Y,W,H[,VA] --watch-frames N,...\n" \
    "                      which draws made each pixel of that region, in those frames\n" \
    "                      (16 at most), for the pixels that differ from the first\n\n" \
    "Frames count flips from 0, draws SET_BEGIN_END from 0 in each frame.\n" \
    "Exit: 0 done, 1 nothing shown or a pixel differs, 2 bad arguments or file,\n" \
    "77 no Vulkan. Build it from the toolkit the game was built with.\n"

int main(int argc, char **argv)
{
    const char *path = NULL, *mode = "draw", *bmp = NULL, *raw = NULL, *expect = NULL;
    const char *mem_out = NULL, *bmp_full = NULL;
    uint32_t mem_va = 0, mem_bytes = 0;
    int repeat = 1, i, status = 0;
    uint32_t words = 0, w, h, format, bytes;
    uint8_t *full = NULL;               /* --bmp-full's picture */
    uint32_t full_w = 0, full_h = 0, full_bytes = 0, scale = 1;
    double best = 0.0, sum = 0.0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            fputs(HELP, stdout);
            return 0;
        }
        if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bmp") && i + 1 < argc) bmp = argv[++i];
        else if (!strcmp(argv[i], "--bmp-full") && i + 1 < argc) bmp_full = argv[++i];
        else if (!strcmp(argv[i], "--raw") && i + 1 < argc) raw = argv[++i];
        else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) s_frames = argv[++i];
        else if (!strcmp(argv[i], "--frames-full") && i + 1 < argc) {
            s_frames = argv[++i];
            s_frames_full = 1;
        }
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc) {
            if (!parse_skip(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc) {
            if (!parse_watch(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--watch-frames") && i + 1 < argc) {
            if (!parse_watch_frames(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--mem") && i + 3 < argc) {
            mem_va = (uint32_t)strtoul(argv[i + 1], NULL, 16);
            mem_bytes = (uint32_t)strtoul(argv[i + 2], NULL, 0);
            mem_out = argv[i + 3];
            i += 3;
        }
        else if (!path) path = argv[i];
        else path = "";
    }
    if (!path || !*path || (strcmp(mode, "draw") && strcmp(mode, "transform")
                            && strcmp(mode, "vulkan") && strcmp(mode, "walk"))
        || !s_watch != !s_wframes) {
        fputs(USAGE "nv2a-replay --help: what each option does\n", stderr);
        return 2;
    }
    if (!memory_init() || !load(path)) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    if (!strcmp(mode, "vulkan")) {
#if defined(XBOXRECOMP_NV2A_VK)
        if (!nv2a_vk_init())
            return 77;                  /* no Vulkan here: a skipped test */
        s_vulkan = 1;
#else
        fprintf(stderr, "built without XBOXRECOMP_NV2A_VK\n");
        return 77;
#endif
    } else if (strcmp(mode, "draw")) {
        s_transform = !strcmp(mode, "transform");
        nv2a_backend_register_batches(&s_taker);
    }
    if (bmp_full && strcmp(mode, "vulkan")) {
        fprintf(stderr, "--bmp-full needs --mode vulkan\n");
        return 2;
    }
    if (bmp || bmp_full || raw || expect || s_frames || s_watch)
        nv2a_pb_exec_set_capture(&s_hooks);     /* the shown surface's format; targets */
    nv2a_perf_phase(NV2A_PERF_WORK);    /* RECOMP_PERF_LOG: there is no title */
    for (i = 0; i < repeat; i++) {
        double ms = play(&words);
        printf("%s pass %d: %.2f ms\n", mode, i + 1, ms);
        if (i == 0 || ms < best)
            best = ms;
        if (i > 1)
            sum += ms;
    }
#if defined(XBOXRECOMP_NV2A_VK)
    if (!strcmp(mode, "vulkan")) {
        double from = now_ms();

        Nv2aVkStats st;

        nv2a_vk_wait();
        sum += now_ms() - from;
        nv2a_vk_stats(&st);
        printf("vulkan: a pass: %.1f waits, %.1f surfaces back, %.1f touches\n",
               (double)st.flushes / repeat, (double)st.readbacks / repeat,
               (double)st.touches / repeat);
        printf("vulkan: a pass: %.1f copied on the card, %.1f placed, %.1f resolved,"
               " %.1f spread, %.1f surfaces up, %.1f textures up; gpu %.2f ms\n",
               (double)st.card_copies / repeat, (double)st.rearranged / repeat,
               (double)st.resolved / repeat, (double)st.spread / repeat,
               (double)st.surface_uploads / repeat, (double)st.texture_uploads / repeat,
               st.gpu_ms / repeat);
        for (i = 0; i < NV2A_VK_BACK_CAUSES; i++)       /* why, in all passes */
            if (st.back_by[i])
                printf("vulkan: back, %s: %u\n", nv2a_vk_back_name((unsigned)i), st.back_by[i]);
        for (i = 0; i < NV2A_VK_REFUSALS; i++)
            if (st.refused_by[i])
                printf("vulkan: refused, %s: %u\n", nv2a_vk_refusal_name((unsigned)i),
                       st.refused_by[i]);
        if (st.checked)                 /* RECOMP_NV2A_VK_CHECK */
            printf("vulkan: checked %u passes, %u not as through guest memory\n", st.checked,
                   st.check_differ);
        if (bmp_full && s_shown_va)     /* as drawn, before the store scales it down */
            full = nv2a_vk_read_scaled(s_shown_va, &full_w, &full_h, &full_bytes, &scale);
        nv2a_vk_store();                /* for shown_row() */
    }
#endif
    printf("%s: best %.2f ms, ", mode, best);
    if (repeat > 2)
        printf("mean %.2f ms, ", sum / (repeat - 2));
    printf("%u words, %u flips", words, s_flips);
    if (s_batches)
        printf(", %u batches, %u vertices", s_batches, s_vertices);
    printf("\n");
    if (s_watch)
        watch_report();
    if (mem_out) {
        FILE *f = fopen(mem_out, "wb");

        if (!f || fwrite(s_mem + mem_va, mem_bytes, 1, f) != 1)
            status = 1;
        if (f)
            fclose(f);
    }
    format = shown_size(&w, &h, &bytes);
    if (bmp || bmp_full || raw || expect)
        printf("shown 0x%08X, %u bytes a row, %u x %u, colour format %u (%u bytes a pixel)\n",
               s_shown_va, s_shown_pitch, w, h, format, bytes);
    if ((bmp || bmp_full || raw || expect) && (!s_shown_va || !h)) {
        fprintf(stderr, "nothing was shown\n");
        return 1;
    }
    if (bmp && !write_bmp(bmp, w, h, format, shown_row(0), s_shown_pitch))
        status = 1;
    if (bmp_full) {                     /* the same part of it, at the drawing scale */
        if (!full || full_bytes != bytes) {
            fprintf(stderr, "--bmp-full: the shown surface is not on the card\n");
            status = 1;
        } else {
            uint32_t fw = w * scale < full_w ? w * scale : full_w;
            uint32_t fh = h * scale < full_h ? h * scale : full_h;

            printf("full size %u x %u, scale %u\n", fw, fh, scale);
            if (!write_bmp(bmp_full, fw, fh, format, full, (size_t)full_w * full_bytes))
                status = 1;
        }
        free(full);
    }
    if (raw) {
        FILE *f = fopen(raw, "wb");
        uint32_t y;

        for (y = 0; y < h; y++)
            if (!f || fwrite(shown_row(y), s_shown_pitch, 1, f) != 1)
                status = 1;
        if (f)
            fclose(f);
    }
    if (expect) {
        FILE *f = fopen(expect, "rb");
        size_t n = (size_t)s_shown_pitch * h, k, bad = 0;
        uint8_t *want = (uint8_t *)malloc(n);

        if (!f || !want || fread(want, 1, n, f) != n) {
            fprintf(stderr, "cannot read %s\n", expect);
            return 2;
        }
        fclose(f);
        for (k = 0; k + bytes <= n; k += bytes)
            bad += memcmp(want + k, shown_row((uint32_t)(k / s_shown_pitch))
                          + k % s_shown_pitch, bytes) != 0;
        printf("%zu pixels differ\n", bad);
        status |= bad != 0;
    }
    return status;
}

/*
 * Guest memory, and what the executor and the renderer ask of the runtime:
 * the replay has no title, window or input, so most of it does nothing.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "replay.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

uint8_t *g_mem;
uint32_t g_shown_va, g_shown_pitch, g_flips;
int g_vulkan;

/* ---- guest memory: 4 GB of addresses, pages appear as they are touched -- */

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

    g_mem = (uint8_t *)reserve(NULL, (SIZE_T)0x100000000ull);
    if (!g_mem || !section)
        return 0;
    VirtualFree(g_mem, 0, MEM_RELEASE);         /* nothing else runs yet */
    low = reserve(g_mem, 0x80000000u);
    s_window = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, 0, g_mem + 0x80000000u);
    middle = reserve(g_mem + 0x80000000u + WINDOW_BYTES, 0x70000000u - WINDOW_BYTES);
    s_tiled = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, 0, g_mem + 0xF0000000u);
    high = reserve(g_mem + 0xF0000000u + WINDOW_BYTES, 0x10000000u - WINDOW_BYTES);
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
    if (at < (ULONG_PTR)g_mem || at >= (ULONG_PTR)g_mem + 0x100000000ull)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!VirtualAlloc((void *)(at & ~(ULONG_PTR)0xFFFF), 0x10000, MEM_COMMIT,
                      PAGE_READWRITE))
        return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

int replay_memory_init(void)
{
#if defined(_WIN32)
    if (!map_views(CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                      WINDOW_BYTES, NULL)))
        return 0;
    AddVectoredExceptionHandler(1, commit_on_touch);
#else
    g_mem = (uint8_t *)mmap(NULL, 0x100000000ull, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_mem == (uint8_t *)MAP_FAILED)
        g_mem = NULL;
#endif
    return g_mem != NULL;
}

ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)g_mem; }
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
/* Every DMA offset means what it meant when the frame was captured. */
int xbox_mem2_phys_to_guest(uint32_t pa, uint32_t *va) { return capture_resolve(pa, va); }
int xbox_mem2_arena_has(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 1; }

/* ---- the register file as far as the capture saved it (the object table);
 * none before its first REGS record, as in captures that have none -------- */

#define REG_BYTES 0x800000u
static uint32_t *s_regs;

volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset)
{
    return s_regs && offset + 4 <= REG_BYTES ? &s_regs[offset / 4] : NULL;
}

void replay_regs(uint32_t offset, const uint8_t *from, uint32_t bytes)
{
    if (!s_regs)
        s_regs = (uint32_t *)calloc(REG_BYTES / 4, 4);
    if (s_regs && offset < REG_BYTES && bytes <= REG_BYTES - offset)
        memcpy((uint8_t *)s_regs + offset, from, bytes);
}

/* ---- the display: only what was shown is kept -------------------------- */

void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch)
{
    g_shown_va = va;
    g_shown_pitch = pitch;
}
void xbox_Nv2aFrameCounterFlip(void) { g_flips++; }

/* ---- time --------------------------------------------------------------- */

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

double now_ms(void) { return (double)xbox_HostNowNs() / 1e6; }

/* ---- the rest does nothing here ---------------------------------------- */

void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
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
uint32_t nv2a_hook_palette_snapshot(uint8_t rgb[256 * 3]) { (void)rgb; return 0; }
void xbox_FramebufferOverlay(uint32_t *rgb) { (void)rgb; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
void xbox_RegisterTitleEvent(uint32_t guest_va) { (void)guest_va; }
void xbox_SetTitleEvent(uint32_t guest_va) { (void)guest_va; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }

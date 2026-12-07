/*
 * CreateSuspended.
 *
 * PsCreateSystemThreadEx with CreateSuspended set makes a thread that does
 * not run until its first resume. The bridge used to start every worker
 * running, so a title's parked helper (a spinner its lock code resumes only
 * while it wants one) ran from the moment it was made.
 *
 * Runs the real memory layout on the small synthetic XBE from
 * tools/conformance, so no title and no game files are needed.
 */
#include "kernel.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#define host_sleep_ms(ms) Sleep(ms)
#else
#include <unistd.h>
#define host_sleep_ms(ms) usleep((ms) * 1000)
#endif

/* A host sleep gives the guest CPU up, as a title's wait in a kernel call
 * does: the threads take turns on one CPU. */
static void idle_ms(int ms)
{
    int entered = xbox_GuestHostCallEnter();

    host_sleep_ms(ms);
    xbox_GuestHostCallLeave(entered);
}

typedef void (*recomp_func_t)(void);
static void worker_marks(void);
recomp_func_t recomp_lookup(uint32_t va);
recomp_func_t recomp_lookup(uint32_t va)
{
    return va == 0x00010000u ? worker_marks : NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t va);
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern RECOMP_TLS uint32_t g_eax, g_esp;

#define ORD_NTRESUME 224u
#define ORD_PSCREATE 255u

static uint32_t g_thunk, g_stack, g_handle, g_count;
static volatile int s_ran;

static uint32_t *G(uint32_t va)
{
    return (uint32_t *)((uintptr_t)va + xbox_GetMemoryOffset());
}

static void worker_marks(void)
{
    s_ran = 1;
    for (;;)
        idle_ms(1000);
}

static uint32_t kcall(uint32_t slot, const uint32_t *args, int n)
{
    uint32_t *sp = G(g_stack);
    int i;

    sp[0] = 0xBEEF0001u;
    for (i = 0; i < n; i++)
        sp[1 + i] = args[i];
    g_esp = g_stack;
    g_eax = 0xDEADBEEFu;
    recomp_lookup_kernel(*G(g_thunk + 4 * slot))();
    return g_eax;
}

/* PsCreateSystemThreadEx(ThreadHandle, ExtraSize, KStack, Tls, ThreadId,
 * ctx1, ctx2, CreateSuspended, DebugStack, StartRoutine), stdcall. */
static uint32_t spawn(uint32_t suspended)
{
    uint32_t args[10] = { g_handle, 0, 0, 0, 0, 0, 0, suspended, 0,
                          0x00010000u };

    *G(g_handle) = 0;
    kcall(0, args, 10);
    return *G(g_handle);
}

static int ran_within(int ms)
{
    int t;

    for (t = 0; t < ms && !s_ran; t += 5)
        idle_ms(5);
    return s_ran;
}

static unsigned char *load_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long n;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "tools/conformance/test.xbe";
    size_t xbe_len = 0;
    unsigned char *xbe;
    uint32_t h, resume[2], status;

    setvbuf(stdout, NULL, _IONBF, 0);
    xbe = load_file(path, &xbe_len);
    if (!xbe) {
        printf("cannot read %s -- run: python tools/conformance/mkxbe.py\n", path);
        return 2;
    }
    if (!xbox_MemoryLayoutInit(xbe, xbe_len)) {
        puts("xbox_MemoryLayoutInit failed");
        return 2;
    }

    g_thunk  = xbox_HeapAlloc(0x1000, 4096);
    g_stack  = xbox_HeapAlloc(0x1000, 4096);
    g_handle = xbox_HeapAlloc(0x1000, 4096);
    g_count  = g_handle + 16;
    *G(g_thunk)     = 0x80000000u | ORD_PSCREATE;
    *G(g_thunk + 4) = 0x80000000u | ORD_NTRESUME;
    *G(g_thunk + 8) = 0;
    xbox_kernel_set_thunk_address(g_thunk, 3);
    xbox_kernel_bridge_init();
    xbox_SetThreadMode(XBOX_THREAD_MODE_SPAWN);

    /* A thread made running runs. */
    if (!spawn(0) || !ran_within(5000)) {
        puts("a thread made running did not run FAIL");
        return 1;
    }

    /* One made suspended does not, however long it is left. */
    s_ran = 0;
    h = spawn(1);
    if (!h) {
        puts("suspended thread: no handle FAIL");
        return 1;
    }
    if (ran_within(300)) {
        puts("a thread made suspended ran before its resume FAIL");
        return 1;
    }

    /* Its first resume reports a count of one and starts it. */
    resume[0] = h;
    resume[1] = g_count;
    *G(g_count) = 0xFFFFFFFFu;
    status = kcall(1, resume, 2);
    if (status != 0 || *G(g_count) != 1) {
        printf("NtResumeThread: status 0x%08X, previous count %u FAIL\n",
               status, *G(g_count));
        return 1;
    }
    if (!ran_within(5000)) {
        puts("the resumed thread did not run FAIL");
        return 1;
    }
    puts("create-suspended PASS");
    fflush(stdout);
    fflush(stderr);
    _Exit(0);   /* the workers idle forever */
}

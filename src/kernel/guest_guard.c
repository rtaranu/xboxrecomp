/* Page protection over the contiguous window (guest_guard.h). */
#include "guest_guard.h"

#if defined(_WIN32)
#include <stdio.h>
#include <string.h>
#include "kernel.h"             /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"

#define PAGE       4096u
#define PAGES      (XBOX_CONTIG_SIZE / PAGE)
#define SLOTS      32
#define PATIENCE   2000u        /* ms: the owner is stuck, or gone */

/* A thread waiting. LEFT: it gave up; served all the same, as a write. */
enum { FREE, FILLING, POSTED, SERVING, DONE, LEFT };
typedef struct {
    volatile LONG state;
    GuestTouch touch;
    HANDLE done;                /* a semaphore */
} Slot;

static Slot s_slots[SLOTS];
static uint8_t *s_window, *s_tiled, *s_spare;
static size_t s_tiled_bytes;
static int (*s_serve)(const GuestTouch *t);
static volatile DWORD s_owner;
static volatile uint8_t s_level[PAGES];
static volatile LONG s_gave_up;

volatile long g_guest_guard_waiting;

static void protect(uint32_t page, uint32_t n, GuestGuard g)
{
    DWORD want = g == GUEST_OPEN ? PAGE_READWRITE
               : g == GUEST_READ_ONLY ? PAGE_READONLY : PAGE_NOACCESS, old;
    size_t at = (size_t)page * PAGE, bytes = (size_t)n * PAGE;

    VirtualProtect(s_window + at, bytes, want, &old);
    if (s_tiled && at < s_tiled_bytes)
        VirtualProtect(s_tiled + at, bytes < s_tiled_bytes - at ? bytes : s_tiled_bytes - at,
                       want, &old);
}

/* A handler that sees a level must find the protection no weaker than it, so
 * a level is raised before its pages and lowered after them. */
void guest_guard_set(uint32_t va, uint32_t bytes, GuestGuard g)
{
    uint32_t at = va - XBOX_CONTIG_BASE, page, end, from;

    if (!s_window || !bytes || at >= XBOX_CONTIG_SIZE)
        return;
    end = bytes > XBOX_CONTIG_SIZE - at ? PAGES : (at + bytes + PAGE - 1) / PAGE;
    for (page = at / PAGE; page < end; page = from) {
        uint8_t was = s_level[page];

        for (from = page; from < end && s_level[from] == was; from++)
            ;
        if (was == (uint8_t)g)
            continue;
        if ((uint8_t)g > was)
            memset((void *)&s_level[page], g, from - page);
        protect(page, from - page, g);
        if ((uint8_t)g < was)
            memset((void *)&s_level[page], g, from - page);
    }
}

static GuestGuard most(int write) { return write ? GUEST_OPEN : GUEST_READ_ONLY; }

/* All of it usable as the touch needs? */
static int allowed(const GuestTouch *t)
{
    uint32_t page = (t->va - XBOX_CONTIG_BASE) / PAGE;
    uint32_t last = (t->va - XBOX_CONTIG_BASE + t->bytes - 1) / PAGE;

    for (; page <= last; page++)
        if (s_level[page] > (uint8_t)most(t->write))
            return 0;
    return 1;
}

static void serve(const GuestTouch *t)
{
    static int said;

    if (allowed(t))
        return;
    if ((!s_serve(t) || !allowed(t)) && !said) {
        said = 1;
        fprintf(stderr, "[GUARD] guest 0x%08X opened without its pixels\n", t->va);
    }
    if (!allowed(t))
        guest_guard_set(t->va, t->bytes, most(t->write));
}

void guest_guard_poll(void)
{
    int i;

    if (!InterlockedExchange(&g_guest_guard_waiting, 0))
        return;
    for (i = 0; i < SLOTS; i++) {
        Slot *s = &s_slots[i];

        if (InterlockedCompareExchange(&s->state, SERVING, POSTED) == POSTED) {
            serve(&s->touch);
            InterlockedExchange(&s->state, DONE);
            ReleaseSemaphore(s->done, 1, NULL);
        } else if (InterlockedCompareExchange(&s->state, SERVING, LEFT) == LEFT) {
            s->touch.write = 1;
            s->touch.va = XBOX_CONTIG_BASE;     /* it opened everything */
            s->touch.bytes = XBOX_CONTIG_SIZE;
            s_serve(&s->touch);
            InterlockedExchange(&s->state, FREE);
            InterlockedExchange(&s_gave_up, 0);
        }
    }
}

/* Not the owner: ask it, and wait. */
static void ask(const GuestTouch *t)
{
    Slot *s = NULL;
    int i;

    while (!s) {
        for (i = 0; i < SLOTS && !s; i++)
            if (InterlockedCompareExchange(&s_slots[i].state, FILLING, FREE) == FREE)
                s = &s_slots[i];
        if (!s)
            Sleep(1);
    }
    s->touch = *t;
    InterlockedExchange(&s->state, POSTED);
    InterlockedExchange(&g_guest_guard_waiting, 1);
    while (WaitForSingleObject(s->done, PATIENCE) != WAIT_OBJECT_0) {
        if (InterlockedCompareExchange(&s->state, LEFT, POSTED) == POSTED) {
            /* Going on with old pixels beats not going on. */
            if (!InterlockedExchange(&s_gave_up, 1))
                fprintf(stderr, "[GUARD] guest 0x%08X: no answer in %u ms, all opened\n",
                        t->va, PATIENCE);
            protect(0, PAGES, GUEST_OPEN);
            memset((void *)s_level, GUEST_OPEN, sizeof s_level);
            return;
        }
    }
    InterlockedExchange(&s->state, FREE);
}

static void touch(const GuestTouch *t)
{
    if (GetCurrentThreadId() == s_owner)
        serve(t);
    else
        ask(t);
}

/* The program's own instruction that led to the fault: the C library's copies
 * are not in it. */
static uintptr_t program_code(uintptr_t at)
{
    void *frames[62];
    USHORT n, i;
    const char *base = (const char *)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)
        (base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    size_t size = nt->OptionalHeader.SizeOfImage;

    if (at - (uintptr_t)base < size)
        return at;
    n = CaptureStackBackTrace(0, 62, frames, NULL);
    for (i = 0; i < n && (uintptr_t)frames[i] != at; i++)
        ;
    for (; i < n; i++)
        if ((uintptr_t)frames[i] - (uintptr_t)base < size)
            return (uintptr_t)frames[i];
    return 0;
}

void guest_guard_name(uintptr_t code, char *out, size_t bytes)
{
    /* The title's crash reporter may have loaded the symbols. */
    typedef struct {                    /* SYMBOL_INFO */
        ULONG size, type;
        ULONG64 reserved[2];
        ULONG index, length;
        ULONG64 mod_base;
        ULONG flags;
        ULONG64 value, address;
        ULONG reg, scope, tag, name_len, max_name_len;
        char name[256];
    } Symbol;
    typedef BOOL (WINAPI *FromAddr)(HANDLE, DWORD64, PDWORD64, Symbol *);
    HMODULE dbghelp = GetModuleHandleA("dbghelp.dll");
    FromAddr from = dbghelp ? (FromAddr)(void *)GetProcAddress(dbghelp, "SymFromAddr") : NULL;
    DWORD64 off = 0;
    Symbol s;

    memset(&s, 0, sizeof s);
    s.size = (ULONG)offsetof(Symbol, name) + 1;
    s.size = (s.size + 7u) & ~7u;       /* sizeof(SYMBOL_INFO) */
    s.max_name_len = sizeof s.name - 1;
    if (!code)
        snprintf(out, bytes, "a system call, or unknown");
    else if (from && from(GetCurrentProcess(), code, &off, &s))
        snprintf(out, bytes, "%s + 0x%llx", s.name, (unsigned long long)off);
    else
        snprintf(out, bytes, "program + 0x%llx",
                 (unsigned long long)(code - (uintptr_t)GetModuleHandleA(NULL)));
}

static LONG CALLBACK fault(PEXCEPTION_POINTERS e)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    MEMORY_BASIC_INFORMATION m;
    DWORD error = GetLastError();
    uintptr_t at;
    size_t off;
    GuestTouch t;

    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2
        || r->ExceptionInformation[0] > 1)
        return EXCEPTION_CONTINUE_SEARCH;
    at = (uintptr_t)r->ExceptionInformation[1];
    if (at - (uintptr_t)s_window < XBOX_CONTIG_SIZE)
        off = at - (uintptr_t)s_window;
    else if (s_tiled && at - (uintptr_t)s_tiled < s_tiled_bytes)
        off = at - (uintptr_t)s_tiled;
    else
        return EXCEPTION_CONTINUE_SEARCH;
    t.va = XBOX_CONTIG_BASE + (uint32_t)off;
    t.bytes = 1;
    t.write = r->ExceptionInformation[0] == 1;
    t.code = 0;
    if (s_level[off / PAGE] > (uint8_t)most(t.write)) {
        t.code = program_code((uintptr_t)r->ExceptionAddress);
        touch(&t);
    } else if (!VirtualQuery((void *)at, &m, sizeof m)
               || !(m.Protect == PAGE_READWRITE
                    || (m.Protect == PAGE_READONLY && !t.write))) {
        return EXCEPTION_CONTINUE_SEARCH;       /* the title's own protection */
    }
    SetLastError(error);
    return EXCEPTION_CONTINUE_EXECUTION;
}

uint8_t *guest_guard_start(int (*serve_fn)(const GuestTouch *t))
{
    SYSTEM_INFO si;
    size_t bytes = 0;
    int i;

    if (s_spare)
        return s_spare;
    GetSystemInfo(&si);
    if (si.dwPageSize != PAGE
        || !xbox_ContiguousViews((void **)&s_window, (void **)&s_tiled, &s_tiled_bytes,
                                 (void **)&s_spare, &bytes)
        || bytes != XBOX_CONTIG_SIZE) {
        s_window = s_spare = NULL;
        return NULL;
    }
    for (i = 0; i < SLOTS; i++)
        s_slots[i].done = CreateSemaphoreA(NULL, 0, 1, NULL);
    s_serve = serve_fn;
    guest_guard_own();
    /* Late, so ahead of the title's crash reporter. */
    AddVectoredExceptionHandler(1, fault);
    return s_spare;
}

void guest_guard_own(void) { s_owner = GetCurrentThreadId(); }

void guest_guard_access(const void *p, size_t bytes, int write)
{
    uintptr_t at = (uintptr_t)p;
    size_t off, size;
    GuestTouch t;

    if (!s_spare || !bytes)
        return;
    if (at - (uintptr_t)s_window < XBOX_CONTIG_SIZE) {
        off = at - (uintptr_t)s_window;
        size = XBOX_CONTIG_SIZE;
    } else if (s_tiled && at - (uintptr_t)s_tiled < s_tiled_bytes) {
        off = at - (uintptr_t)s_tiled;
        size = s_tiled_bytes;
    } else {
        return;
    }
    t.va = XBOX_CONTIG_BASE + (uint32_t)off;
    t.bytes = (uint32_t)(bytes < size - off ? bytes : size - off);
    t.write = write;
    t.code = 0;
    if (!allowed(&t))
        touch(&t);
}

#else

volatile long g_guest_guard_waiting;

uint8_t *guest_guard_start(int (*serve_fn)(const GuestTouch *t))
{
    (void)serve_fn;
    return NULL;
}
void guest_guard_own(void) {}
void guest_guard_set(uint32_t va, uint32_t bytes, GuestGuard g)
{
    (void)va; (void)bytes; (void)g;
}
void guest_guard_poll(void) {}
void guest_guard_name(uintptr_t code, char *out, size_t bytes)
{
    (void)code;
    if (bytes)
        *out = 0;
}
void guest_guard_access(const void *p, size_t bytes, int write)
{
    (void)p; (void)bytes; (void)write;
}

#endif

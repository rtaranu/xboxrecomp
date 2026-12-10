/*
 * report.c - result lines and the watchdog
 */
#include "report.h"

#include <hal/debug.h>
#include <nxdk/mount.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

#define RESULTS_DIR  "E:\\TDATA\\kernel-threads"
#define RESULTS_MAX  999    /* results-1.txt to results-999.txt */

static HANDLE s_file = INVALID_HANDLE_VALUE;
static char s_name[32] = "none";
static CRITICAL_SECTION s_out_lock;

volatile uint32_t g_progress[KT_MAX_WORKERS];
static const char *volatile s_case;
static volatile int s_workers;

/* Since v11 the lines wait in memory until the cases are done. Writing a
 * line is file I/O, which boosts the writer, and drawing it on the screen
 * takes the console about 11 ticks of the writer's quantum: each case then
 * started from what printing the last one left behind (v10's prio.* cases).
 * Appending here is a memory copy only. The watchdog writes the buffer out
 * when it sees a stall, so a hang still keeps every finished line. */
#define BUF_SIZE (256u * 1024u)
static char s_buf[BUF_SIZE];
static uint32_t s_len;          /* bytes in the buffer */
static uint32_t s_written;      /* of them, in the file already */
static uint32_t s_shown;        /* of them, on the screen already */

/* The buffer's unwritten lines to the file, then to DbgPrint and the
 * screen (the watchdog's own lines were shown when it made them). Under
 * s_out_lock. */
static void flush_locked(void)
{
    if (s_file != INVALID_HANDLE_VALUE && s_written < s_len) {
        DWORD n;
        IO_STATUS_BLOCK iosb;
        WriteFile(s_file, s_buf + s_written, s_len - s_written, &n, NULL);
        NtFlushBuffersFile(s_file, &iosb);
        s_written = s_len;
    }
    while (s_shown < s_len) {
        char *line = s_buf + s_shown, *eol = memchr(line, '\r', s_len - s_shown);
        if (!eol)
            break;
        *eol = 0;
        if (strncmp(line, "WATCH", 5) != 0) {
            DbgPrint(line);
            debugPrint("%s\n", line);
        }
        *eol = '\r';
        s_shown = (uint32_t)(eol - s_buf) + 2;
    }
}

/* One line into the buffer; `now` also shows it at once (the watchdog's
 * lines, so a run's progress is visible). The runtime's DbgPrint logs its
 * format string as it is, so a line goes as the format and holds no '%'. */
static void emit(const char *line, int now)
{
    size_t n = strlen(line);
    EnterCriticalSection(&s_out_lock);
    if (s_len + n + 2 > BUF_SIZE)
        flush_locked();                 /* never with these cases: 256 KB */
    if (s_len + n + 2 <= BUF_SIZE) {
        memcpy(s_buf + s_len, line, n);
        memcpy(s_buf + s_len + n, "\r\n", 2);
        s_len += (uint32_t)n + 2;
    }
    if (now) {
        DbgPrint((PCHAR)line);
        debugPrint("%s\n", line);
    }
    LeaveCriticalSection(&s_out_lock);
}

void report_flush(void)
{
    EnterCriticalSection(&s_out_lock);
    flush_locked();
    LeaveCriticalSection(&s_out_lock);
}

void report_open(void)
{
    InitializeCriticalSection(&s_out_lock);
    /* Always our own link to the data partition: a recompiler that reports
     * E: as mounted without a link behind it once sent this file to the
     * host's own E: drive. */
    nxUnmountDrive('E');
    nxMountDrive('E', "\\Device\\Harddisk0\\Partition1\\");
    CreateDirectoryA("E:\\TDATA", NULL);
    CreateDirectoryA(RESULTS_DIR, NULL);
    /* Each run its own file, the first number not taken, so runs need no
     * renaming between them. Taken is asked of the file's attributes, not
     * read from CREATE_NEW's error: the recompiler's runtime answers a
     * create over an existing file with a generic failure. */
    for (int i = 1; i <= RESULTS_MAX; i++) {
        char path[64];
        snprintf(path, sizeof path, RESULTS_DIR "\\results-%d.txt", i);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
            continue;
        s_file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (s_file != INVALID_HANDLE_VALUE)
            snprintf(s_name, sizeof s_name, "results-%d.txt", i);
        break;
    }
    if (s_file == INVALID_HANDLE_VALUE)
        emit("KERNEL_THREADS no results file, screen and debug output only", 1);
}

const char *report_name(void)
{
    return s_name;
}

void report_close(void)
{
    report_flush();
    if (s_file != INVALID_HANDLE_VALUE) {
        CloseHandle(s_file);
        s_file = INVALID_HANDLE_VALUE;
    }
}

void report_line(const char *case_name, const char *kind, const char *fmt, ...)
{
    char line[256];
    int n = snprintf(line, sizeof line, "%s %s ", case_name, kind);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    for (char *p = line; *p; p++)
        if (*p == '%')
            *p = '?';
    emit(line, 0);
}

void case_begin(const char *case_name, int workers)
{
    for (int i = 0; i < KT_MAX_WORKERS; i++)
        g_progress[i] = 0;
    s_workers = workers;
    s_case = case_name;
}

void case_end(void)
{
    s_case = NULL;
}

const char *case_current(void)
{
    const char *c = s_case;
    return c ? c : "none";
}

/* Highest priority; wakes once a second. Not part of any result: it names
 * the case that hangs and shows which worker stopped counting. */
static DWORD __stdcall watchdog(void *arg)
{
    (void)arg;
    uint32_t last[KT_MAX_WORKERS] = {0};
    const char *last_case = NULL;
    int still = 0;
    for (;;) {
        Sleep(1000);
        const char *c = s_case;
        if (!c) {
            last_case = NULL;
            continue;
        }
        char line[256];
        int n = snprintf(line, sizeof line, "WATCH %s", c);
        int moved = 0;
        for (int i = 0; i < s_workers && i < KT_MAX_WORKERS; i++) {
            uint32_t p = g_progress[i];
            if (c == last_case && p != last[i])
                moved = 1;
            last[i] = p;
            n += snprintf(line + n, sizeof line - (size_t)n, " %lu",
                          (unsigned long)p);
        }
        still = (c == last_case && !moved) ? still + 1 : 0;
        last_case = c;
        if (still >= 5)
            snprintf(line + n, sizeof line - (size_t)n, " STALL %ds", still);
        emit(line, 1);
        if (still >= 5)
            report_flush();     /* a hang keeps every line so far */
    }
    return 0;
}

void watchdog_start(void)
{
    HANDLE h = CreateThread(NULL, 0, watchdog, NULL, CREATE_SUSPENDED, NULL);
    SetThreadPriority(h, THREAD_PRIORITY_TIME_CRITICAL);
    ResumeThread(h);
    CloseHandle(h);
}

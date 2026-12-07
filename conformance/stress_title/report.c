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

#define RESULTS_DIR  "E:\\TDATA\\stress-test"
#define RESULTS_PATH RESULTS_DIR "\\results.txt"

static HANDLE s_file = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION s_out_lock;

volatile uint32_t g_progress[STRESS_MAX_WORKERS];
static const char *volatile s_case;
static volatile int s_workers;

/* One line to every sink. The runtime's DbgPrint logs its format string as
 * it is, so the line goes as the format and must hold no '%'. */
static void emit(const char *line, int to_file)
{
    EnterCriticalSection(&s_out_lock);
    if (to_file && s_file != INVALID_HANDLE_VALUE) {
        DWORD n;
        WriteFile(s_file, line, (DWORD)strlen(line), &n, NULL);
        WriteFile(s_file, "\r\n", 2, &n, NULL);
        IO_STATUS_BLOCK iosb;
        NtFlushBuffersFile(s_file, &iosb);  /* a hang later keeps the line */
    }
    DbgPrint((PCHAR)line);
    debugPrint("%s\n", line);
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
    s_file = CreateFileA(RESULTS_PATH, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                         CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (s_file == INVALID_HANDLE_VALUE)
        emit("STRESS no results file, screen and debug output only", 0);
}

void report_close(void)
{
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
    emit(line, 1);
}

void case_begin(const char *case_name, int workers)
{
    for (int i = 0; i < STRESS_MAX_WORKERS; i++)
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
    uint32_t last[STRESS_MAX_WORKERS] = {0};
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
        for (int i = 0; i < s_workers && i < STRESS_MAX_WORKERS; i++) {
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

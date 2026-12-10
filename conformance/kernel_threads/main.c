/*
 * main.c - the one-guest-CPU kernel_threads title
 *
 * Runs every case in a fixed order and writes one line each (report.h).
 * The same XBE runs on the console's kernel and through the recompiler, and
 * the runs are compared with compare.py. See README.md.
 */
#include "cases.h"
#include "report.h"

#include <hal/debug.h>
#include <hal/video.h>
#include <hal/xbox.h>
#include <windows.h>

#define CHUNK 4096u
#define STALL_SECONDS 10

#include <stdio.h>

static HANDLE s_start;
static volatile uint32_t s_gen;   /* bumped when run_jobs gives up on a case */

static DWORD __stdcall job_thread(void *arg)
{
    job_t *j = arg;
    uint32_t gen = s_gen;
    HANDLE start = s_start;
    WaitForSingleObject(start, INFINITE);
    uint32_t misses = 0;
    for (uint32_t done = 0; done < j->rounds; done += CHUNK) {
        if (gen != s_gen)
            return 0;   /* run_jobs gave up on this case: touch nothing */
        uint32_t n = j->rounds - done < CHUNK ? j->rounds - done : CHUNK;
        misses += j->fn(j->word, n, j->arg);
        g_progress[j->index] = done / CHUNK + 1;
    }
    j->misses = misses;
    return 0;
}

void run_jobs(job_t *jobs, int n, int priority)
{
    HANDLE h[KT_MAX_WORKERS];
    s_start = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (int i = 0; i < n; i++) {
        h[i] = CreateThread(NULL, 0, job_thread, &jobs[i], CREATE_SUSPENDED, NULL);
        SetThreadPriority(h[i], priority);
        ResumeThread(h[i]);
    }
    SetEvent(s_start);

    /* Gives up once no worker has counted for STALL_SECONDS, so one stalled
     * case does not hide the ones after it (my choice, not a console
     * behaviour). The stalled workers' handles are left open. */
    uint32_t last = 0;
    int still = 0;
    while (WaitForMultipleObjects((DWORD)n, h, TRUE, 1000) == WAIT_TIMEOUT) {
        uint32_t sum = 0;
        for (int i = 0; i < n; i++)
            sum += g_progress[jobs[i].index];
        still = sum == last ? still + 1 : 0;
        last = sum;
        if (still < STALL_SECONDS)
            continue;
        char p[8 * KT_MAX_WORKERS + 1], *q = p;
        for (int i = 0; i < n; i++)
            q += sprintf(q, " %lu", (unsigned long)g_progress[jobs[i].index]);
        char name[80];
        snprintf(name, sizeof name, "%s.stalled", case_current());
        report_line(name, "invariant", "FAIL progress%s", p);
        s_gen++;
        return;
    }
    for (int i = 0; i < n; i++)
        CloseHandle(h[i]);
    CloseHandle(s_start);
}

int main(void)
{
    prio_snap(0);
    XVideoSetMode(640, 480, 32, REFRESH_DEFAULT);
    report_open();
    prio_snap(1);
    report_line("KERNEL_THREADS", "begin", "v11");
    prio_snap(2);
    watchdog_start();

    cases_atomic();
    cases_who();
    cases_wake();
    cases_suspend();
    cases_lock();
    cases_irq();
    cases_io();
    cases_boost();
    cases_prio();

    report_line("KERNEL_THREADS", "end", "v11");
    report_close();

    /* 5 s to read the screen, then a quick reboot to the dashboard (nxdk's
     * XLaunchXBE with no path), as the depth title does. A recompiled run
     * is ended at the end line before this. */
    debugPrint("Saved as %s. Back to the dashboard in 5 s.\n", report_name());
    Sleep(5000);
    XLaunchXBE(NULL);
    XReboot();                                  /* if the launch returned */
    for (;;)
        Sleep(1000);
    return 0;
}

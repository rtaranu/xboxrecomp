/*
 * report.h - result lines and the watchdog
 *
 * Every case writes one line, "<case> <kind> <payload>", to
 * E:\TDATA\stress-test\results.txt, to DbgPrint and to the screen. Kind is
 * exact (compared with the console run), invariant (the payload starts with
 * ok or FAIL, decided by the case itself) or measured (ticks, compared
 * within a range). Watchdog lines start with "WATCH"; they go to the same
 * sinks, as a running record, and are not compared.
 */
#ifndef STRESS_REPORT_H
#define STRESS_REPORT_H

#include <stdint.h>

#define STRESS_MAX_WORKERS 16

void report_open(void);
void report_close(void);
void report_line(const char *case_name, const char *kind, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* What the watchdog prints once a second: the running case and one progress
 * counter per worker, which the workers bump as they go. */
void case_begin(const char *case_name, int workers);
void case_end(void);
const char *case_current(void);
extern volatile uint32_t g_progress[STRESS_MAX_WORKERS];

void watchdog_start(void);

#endif

/*
 * report.h - result lines and the watchdog
 *
 * Every case writes one line, "<case> <kind> <payload>". Kind is exact
 * (compared with the console run), invariant (the payload starts with ok or
 * FAIL, decided by the case itself) or measured (ticks, compared within a
 * range). Since v11 the lines wait in memory and go to
 * E:\TDATA\kernel-threads\results-<n>.txt, DbgPrint and the screen only at
 * report_close, or when the watchdog sees a stall: writing them as they
 * came changed the main thread's boost and quantum (report.c). Watchdog
 * lines start with "WATCH"; they are shown at once, kept in the file as a
 * running record, and not compared.
 */
#ifndef KT_REPORT_H
#define KT_REPORT_H

#include <stdint.h>

#define KT_MAX_WORKERS 16

void report_open(void);
void report_close(void);     /* writes out the buffer first */
void report_flush(void);     /* the buffer to the file, DbgPrint and screen */
const char *report_name(void);  /* this run's file: results-<n>.txt, or none */
void report_line(const char *case_name, const char *kind, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* What the watchdog prints once a second: the running case and one progress
 * counter per worker, which the workers bump as they go. */
void case_begin(const char *case_name, int workers);
void case_end(void);
const char *case_current(void);
extern volatile uint32_t g_progress[KT_MAX_WORKERS];

void watchdog_start(void);

#endif

/*
 * What NtReleaseMutant and NtReleaseSemaphore return, as the console's kernel
 * does (the kernel_threads title's lock.mutant_calls and lock.semaphore):
 *
 *   1. A mutant owned twice: the first release reports -1, the second 0, a
 *      third (no longer owned) STATUS_MUTANT_NOT_OWNED. A free mutant's
 *      first take and release report 0.
 *   2. A semaphore of maximum 2: two releases succeed (previous 0, then 1);
 *      a third, and a release of 3 on an empty one, fail with
 *      STATUS_SEMAPHORE_LIMIT_EXCEEDED and change nothing.
 *
 * The calls are made directly on a host thread: no title, no memory layout.
 */
#include "kernel.h"

#include <stdio.h>

typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

#define NOT_OWNED       ((NTSTATUS)0xC0000046L)
#define LIMIT_EXCEEDED  ((NTSTATUS)0xC0000047L)

static int failures;

static void check(int ok, const char *what, long got)
{
    printf("  %-60s %s", what, ok ? "PASS" : "FAIL");
    if (!ok) printf(" (got %ld / 0x%lx)", got, (unsigned long)got);
    putchar('\n');
    if (!ok) failures++;
}

int main(void)
{
    HANDLE h;
    LONG prev;
    NTSTATUS st;

    setvbuf(stdout, NULL, _IONBF, 0);
    puts("NtReleaseMutant");
    st = xbox_NtCreateMutant(&h, NULL, TRUE);
    check(st == 0, "create owned", st);
    check(WaitForSingleObject(h, 0) == WAIT_OBJECT_0, "owned twice", 0);
    prev = 99;
    st = xbox_NtReleaseMutant(h, &prev);
    check(st == 0 && prev == -1, "1. first release: previous -1", prev);
    prev = 99;
    st = xbox_NtReleaseMutant(h, &prev);
    check(st == 0 && prev == 0, "   second release: previous 0", prev);
    prev = 99;
    st = xbox_NtReleaseMutant(h, &prev);
    check(st == NOT_OWNED && prev == 99, "   third: not owned, count untouched", st);
    check(WaitForSingleObject(h, 0) == WAIT_OBJECT_0, "   free again: taken", 0);
    prev = 99;
    st = xbox_NtReleaseMutant(h, &prev);
    check(st == 0 && prev == 0, "   taken once: previous 0", prev);
    CloseHandle(h);

    puts("NtReleaseSemaphore");
    st = xbox_NtCreateSemaphore(&h, NULL, 0, 2);
    check(st == 0, "create 0 of 2", st);
    prev = 99;
    st = xbox_NtReleaseSemaphore(h, 1, &prev);
    check(st == 0 && prev == 0, "2. release: previous 0", prev);
    prev = 99;
    st = xbox_NtReleaseSemaphore(h, 1, &prev);
    check(st == 0 && prev == 1, "   release: previous 1", prev);
    prev = 99;
    st = xbox_NtReleaseSemaphore(h, 1, &prev);
    check(st == LIMIT_EXCEEDED && prev == 99, "   past the limit: LIMIT_EXCEEDED", st);
    check(WaitForSingleObject(h, 0) == WAIT_OBJECT_0
          && WaitForSingleObject(h, 0) == WAIT_OBJECT_0
          && WaitForSingleObject(h, 0) == WAIT_TIMEOUT, "   the count stayed 2", 0);
    prev = 99;
    st = xbox_NtReleaseSemaphore(h, 3, &prev);
    check(st == LIMIT_EXCEEDED && prev == 99, "   3 on an empty one: LIMIT_EXCEEDED", st);
    check(WaitForSingleObject(h, 0) == WAIT_TIMEOUT, "   still empty", 0);
    CloseHandle(h);

    printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}

/*
 * util.c - trace, threads and priorities for the case groups
 */
#include "util.h"

#define TRACE_MAX 63

static char s_trace[TRACE_MAX + 1];
static volatile LONG s_trace_len;

void trace_reset(void)
{
    s_trace_len = 0;
    for (int i = 0; i <= TRACE_MAX; i++)
        s_trace[i] = 0;
}

void trace(char step)
{
    LONG at = __atomic_fetch_add(&s_trace_len, 1, __ATOMIC_SEQ_CST);
    if (at < TRACE_MAX)
        s_trace[at] = step;
}

const char *trace_str(void)
{
    return s_trace[0] ? s_trace : "-";
}

PKTHREAD kthread_of(HANDLE h)
{
    PETHREAD t = NULL;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(h, &PsThreadObjectType, (PVOID *)&t)) || !t)
        return NULL;
    ObfDereferenceObject(t);
    return &t->Tcb;
}

HANDLE spawn(LPTHREAD_START_ROUTINE fn, void *arg, LONG increment, int suspended)
{
    HANDLE h = CreateThread(NULL, 0, fn, arg, CREATE_SUSPENDED, NULL);
    PKTHREAD k = kthread_of(h);
    if (k)
        KeSetBasePriorityThread(k, increment);
    if (!suspended)
        ResumeThread(h);
    return h;
}

LONG set_self(LONG increment)
{
    return KeSetBasePriorityThread(KeGetCurrentThread(), increment);
}

void join(HANDLE h)
{
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
}

int join_for(HANDLE h, DWORD ms)
{
    if (WaitForSingleObject(h, ms) != WAIT_OBJECT_0)
        return 0;
    CloseHandle(h);
    return 1;
}

void settle(void)
{
    Sleep(30);
}

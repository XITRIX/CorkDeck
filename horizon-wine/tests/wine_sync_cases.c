/*
 * Selected Wine synchronization tests, assembled by wine_sync_cases.py.
 * Copyright 2005 Mike McCormack for CodeWeavers (kernel32/tests/sync.c)
 * Copyright 2020 Zebediah Figura (ntdll/tests/sync.c)
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <string.h>
#include <stdint.h>
typedef struct { int CurrentCount; unsigned char OwnedByCaller, AbandonedState; } probe_mutant_info;
#define MutantBasicInformation 0
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#define STATUS_SUCCESS 0
#define SynchronizationEvent 1
#define EventBasicInformation 0
typedef struct { int EventType; LONG EventState; } probe_event_info;
__declspec(dllimport) LONG WINAPI NtSetEvent(HANDLE,LONG *);
__declspec(dllimport) LONG WINAPI NtResetEvent(HANDLE,LONG *);
__declspec(dllimport) LONG WINAPI NtPulseEvent(HANDLE,LONG *);
__declspec(dllimport) LONG WINAPI NtQueryEvent(HANDLE,int,probe_event_info *,ULONG,ULONG *);
__declspec(dllimport) LONG WINAPI NtQueryMutant(HANDLE,int,void *,ULONG,ULONG *);
__declspec(dllimport) LONG WINAPI NtReleaseMutant(HANDLE,LONG *);
#define pNtSetEvent NtSetEvent
#define pNtResetEvent NtResetEvent
#define pNtPulseEvent NtPulseEvent
#define pNtQueryEvent NtQueryEvent
#else
#include "wine_sync_host.h"
/* WINE_MUTANT_CLIENT */
#endif
#define pNtQueryMutant NtQueryMutant
#define pNtReleaseMutant NtReleaseMutant

static HANDLE modify_handle(HANDLE h, DWORD bits)
{
    return (HANDLE)((uintptr_t)h | bits);
}

static unsigned probe_checks, probe_errors;
#define ok(expr, ...) do { ++probe_checks; if (!(expr)) { \
    if (++probe_errors <= 16) printf("FAIL line %d %s\n", __LINE__, #expr); \
} } while (0)

static void probe_event(void)
{
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    LONG status, prev_state = 0xdeadbeef;
    probe_event_info info;
    ok(event != NULL, "create event");
    /* WINE_EVENT */
    CloseHandle(event);
}

#ifdef _WIN32
static DWORD WINAPI own_and_exit(void *arg)
{
    return WaitForSingleObject(arg, 1000);
}
#endif

static void probe_mutant(void)
{
    HANDLE mutant = CreateMutexW(NULL, TRUE, NULL);
    probe_mutant_info info;
    LONG status, prev;
    DWORD ret;
    ULONG len;
    ok(mutant != NULL, "create mutex");
    /* WINE_MUTANT */
#ifdef _WIN32
    HANDLE worker = CreateThread(NULL, 0, own_and_exit, mutant, 0, NULL);
    DWORD code;
    ok(worker && WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0, "mutex owner exited");
    ok(GetExitCodeThread(worker, &code) && code == WAIT_OBJECT_0, "mutex acquired");
    CloseHandle(worker);
#else
    ok(!wait_for(8, ID(mutant), 0, 0), "worker owns mutex");
    abandon_mutexes(&threads[1].sync_thread);
#endif
    /* WINE_ABANDONED */
    ok(!pNtReleaseMutant(mutant, NULL), "release abandoned mutex");
    CloseHandle(mutant);
}

static void probe_signal(void)
{
    DWORD r;
    HANDLE event[2], semaphore[2];
    int i;
    /* WINE_SIGNAL */
}

static void probe_single(void)
{
    HANDLE signaled, nonsignaled, invalid;
    DWORD ret;
    /* WINE_SINGLE */
    CloseHandle(signaled);
    CloseHandle(nonsignaled);
}

static void probe_multiple(void)
{
    HANDLE maxevents[MAXIMUM_WAIT_OBJECTS];
    DWORD r;
    int i;
    /* WINE_MULTI */
    /* A closed last handle must not let an earlier auto-reset event
     * be consumed, or hide behind an earlier unsignaled event. */
    CloseHandle(maxevents[MAXIMUM_WAIT_OBJECTS-1]);
    SetEvent(maxevents[1]);
    ok(WaitForMultipleObjects(MAXIMUM_WAIT_OBJECTS, maxevents, FALSE, 0) == WAIT_FAILED, "bad handle");
    ok(GetLastError() == ERROR_INVALID_HANDLE, "wait-any status");
    ok(WaitForSingleObject(maxevents[1], 0) == WAIT_OBJECT_0, "signal preserved");
    ok(WaitForMultipleObjects(MAXIMUM_WAIT_OBJECTS, maxevents, TRUE, 0) == WAIT_FAILED, "bad handle");
    ok(GetLastError() == ERROR_INVALID_HANDLE, "wait-all status");
    for (i = 0; i < MAXIMUM_WAIT_OBJECTS-1; ++i) CloseHandle(maxevents[i]);
}

#ifdef _WIN32
static DWORD WINAPI finish_worker(void *arg)
{
    return WaitForSingleObject(arg, 5000) == WAIT_OBJECT_0 ? 42 : 1;
}

static void probe_exit(void)
{
    DWORD code = 0;
    HANDLE gate = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, finish_worker, gate, 0, NULL);
    ok(thread && gate, "create worker");
    ok(GetExitCodeThread(thread, &code) && code == STILL_ACTIVE, "worker running");
    SetEvent(gate);
    ok(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "worker signaled");
    ok(GetExitCodeThread(thread, &code) && code == 42, "worker exit code");
    CloseHandle(thread);
    CloseHandle(gate);
}

int main(void)
#else
static int run_wine_cases(void)
#endif
{
    probe_event();
    probe_mutant();
    probe_signal();
    probe_single();
    probe_multiple();
#ifdef _WIN32
    probe_exit();
#endif
    printf("wine-sync checks=%u failed=%u\n", probe_checks, probe_errors);
    return probe_errors != 0;
}

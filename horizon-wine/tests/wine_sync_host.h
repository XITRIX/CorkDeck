/* Use Wine's handle table and dispatch through the production handlers. */
typedef void *HANDLE;
typedef int LONG;
typedef unsigned DWORD;
typedef struct { int EventType; LONG EventState; } probe_event_info;
#define STATUS_SUCCESS 0
#define WAIT_OBJECT_0 0u
#define WAIT_FAILED (~0u)
#define WAIT_TIMEOUT HORIZON_STATUS_TIMEOUT
#define ERROR_INVALID_HANDLE 6
#define SynchronizationEvent 1
#define EventBasicInformation 0
#define ID(h) ((unsigned)(uintptr_t)(h))
static unsigned probe_error;
static DWORD GetLastError(void) { return probe_error; }

static void SetLastError(unsigned error) { probe_error = error; }

static HANDLE CreateEventW(void *sa, int manual, int state, const void *name)
{
    assert(!sa && !name);
    struct horizon_server_handle_entry *entry = horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    if (!entry) return NULL;
    entry->object->event.manual = manual;
    entry->object->event.signaled = state;
    return (HANDLE)(uintptr_t)entry->handle;
}

static HANDLE CreateSemaphoreW(void *sa, LONG initial, LONG maximum, const void *name)
{
    assert(!sa && !name && initial >= 0 && initial <= maximum);
    struct horizon_server_handle_entry *entry = horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_SEMAPHORE);
    if (!entry) return NULL;
    entry->object->semaphore.count = initial;
    entry->object->semaphore.max = maximum;
    return (HANDLE)(uintptr_t)entry->handle;
}
static int ReleaseSemaphore(HANDLE h, LONG count, LONG *previous)
{
    struct release_semaphore_request req = { .__header.req = REQ_release_semaphore,
                                             .handle = ID(h), .count = count };
    union { struct release_semaphore_reply reply; struct request_max_size frame; } out;
    if (call(4, &req, NULL, 0, &out, NULL)) return FALSE;
    if (previous) *previous = out.reply.prev_count;
    return TRUE;
}

static void CloseHandle(HANDLE h)
{
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked(ID(h));
    assert(entry && ID(h) > HORIZON_HANDLE_BASE);
    horizon_server_unlink_handle_locked(entry);
    free(entry);
}

static LONG probe_op(HANDLE h, int op, LONG *prev)
{
    struct event_op_request req = { .__header.req = REQ_event_op, .handle = ID(h), .op = op };
    union { struct event_op_reply reply; struct request_max_size frame; } out;
    LONG status = call(4, &req, NULL, 0, &out, NULL);
    if (!status && prev) *prev = out.reply.state;
    return status;
}
#define pNtSetEvent(h,p) probe_op(h,SET_EVENT,p)
#define pNtResetEvent(h,p) probe_op(h,RESET_EVENT,p)
#define pNtPulseEvent(h,p) probe_op(h,PULSE_EVENT,p)
#define SetEvent(h) (!pNtSetEvent(h,NULL))
#define ResetEvent(h) (!pNtResetEvent(h,NULL))

static LONG pNtQueryEvent(HANDLE h, int type, probe_event_info *info, unsigned size, void *len)
{
    struct query_event_request req = { .__header.req = REQ_query_event, .handle = ID(h) };
    union { struct query_event_reply reply; struct request_max_size frame; } out;
    LONG status = call(4, &req, NULL, 0, &out, NULL);
    assert(!type && size == sizeof(*info) && !len);
    info->EventType = !out.reply.manual_reset;
    info->EventState = out.reply.state;
    return status;
}

static DWORD probe_wait(int op, unsigned count, const HANDLE *list, DWORD timeout)
{
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; int op; unsigned handles[MAXIMUM_WAIT_OBJECTS]; } data = {0};
    struct select_request req = { .__header.req = REQ_select, .size = sizeof(int) + count * sizeof(unsigned) };
    struct request_max_size reply;
    assert(count <= MAXIMUM_WAIT_OBJECTS);
    if (timeout) req.timeout = -(clock_ticks() + 10000LL * timeout);
    req.__header.request_size = sizeof(data.apc) + req.size;
    data.op = op;
    for (unsigned i = 0; i < count; ++i) data.handles[i] = ID(list[i]);
    unsigned status = call(4, &req, &data, req.__header.request_size, &reply, NULL);
    if (status == HORIZON_STATUS_INVALID_HANDLE) probe_error = ERROR_INVALID_HANDLE;
    return status >> 30 == 3 ? WAIT_FAILED : status;
}
static DWORD WaitForMultipleObjects(unsigned count, const HANDLE *list, int all, DWORD timeout)
{
    return probe_wait(all ? SELECT_WAIT_ALL : SELECT_WAIT, count, list, timeout);
}
static DWORD WaitForSingleObject(HANDLE h, DWORD timeout)
{
    return WaitForMultipleObjects(1, &h, FALSE, timeout);
}
static DWORD SignalObjectAndWait(HANDLE signal, HANDLE wait, DWORD timeout, int alertable)
{
    const HANDLE list[] = { wait, signal };
    assert(!alertable);
    return probe_wait(SELECT_SIGNAL_AND_WAIT, 2, list, timeout);
}

static HANDLE CreateMutexW(void *sa, int owned, const void *name)
{
    assert(!sa && !name);
    struct horizon_server_handle_entry *entry = horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_MUTEX);
    if (!entry) return NULL;
    if (owned) do_grab(&entry->object->mutex, &threads[0].sync_thread);
    return (HANDLE)(uintptr_t)entry->handle;
}

/* Run the actual ntdll client conversions through the Horizon transport. */
typedef unsigned ULONG;
typedef int NTSTATUS, MUTANT_INFORMATION_CLASS;
typedef probe_mutant_info MUTANT_BASIC_INFORMATION;
#define WINAPI
#define WAIT_ABANDONED_0 HORIZON_STATUS_ABANDONED_WAIT_0
#define STATUS_INVALID_INFO_CLASS 0xc0000003u
#define STATUS_INFO_LENGTH_MISMATCH HORIZON_STATUS_INFO_LENGTH_MISMATCH
#define STATUS_NOT_IMPLEMENTED HORIZON_STATUS_NOT_IMPLEMENTED
#define FIXME(...) ((void)0)
#define inproc_query_mutex(h,info) STATUS_NOT_IMPLEMENTED
#define inproc_release_mutex(h,prev) STATUS_NOT_IMPLEMENTED
#define wine_server_obj_handle(h) ID(h)
#define SERVER_START_REQ(op) do { \
    struct op##_request request = { .__header.req = REQ_##op }, *req = &request; \
    union { struct op##_reply result; struct request_max_size frame; } server_reply; \
    struct op##_reply *reply = &server_reply.result;
#define wine_server_call(r) call(4, (r), NULL, 0, &server_reply, NULL)
#define SERVER_END_REQ } while (0)

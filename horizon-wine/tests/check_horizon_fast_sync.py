#!/usr/bin/env python3
"""Exercise direct synchronization dispatch with the production handlers."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from wine_protocol import declarations, wire_struct
from wine_sync_cases import cases

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
source = (root / "dlls/ntdll/unix/horizon.c").read_text()


def definition(name, struct=False):
    pattern = r"^struct " + name + r"\s*\{" if struct else r"^(?:static )?(?:inline )?(?:unsigned int|long long|int|void|struct horizon_server_object \*)\s*" + name + r"\([^;{]*\)\s*\{"
    match = re.search(pattern, source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[match.start():pos] + (";\n" if struct else "\n")


constants = declarations(root) + "\n".join(re.findall(r"^#define HORIZON_(?:STATUS_|SELECT_|SERVER_OBJECT_|SERVER_FIXED_MESSAGE_SIZE|APC_|CURRENT_(?:THREAD|PROCESS)_HANDLE).*", source, re.M))
constants += "\n" + "\n".join(re.findall(r"enum horizon_server_object_type\s*\{[^}]+\};", source))
types = wire_struct("select_request") + wire_struct("select_reply")
fixture = r'''
#define HORIZON_STANDALONE_SYNTAX
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "horizon_threads.h"
#define NX_WAIT_TRACE 1
#include "game_trace.h"
#include "wait_trace.h"
struct game_trace nx_game;
__thread int nx_game_owner;
__thread uint64_t nx_last_guest;
__thread unsigned nx_last_tid;
static struct nx_wait_edge last_edge;
void nx_worker_wait(unsigned tid,const struct nx_wait_edge *edge) { (void)tid; (void)edge; }
void nx_wait_submit(const struct nx_wait_edge *edge) { last_edge=*edge; }
#define armGetSystemTick() clock_ticks()
#define armTicksToNs(t) ((uint64_t)(t)*100)
#include "horizon_msg_queue.h"
#include "horizon_win_timers.h"
#include "horizon_completion.h"
#define TRUE 1
#define FALSE 0
#define TRACE(...) ((void)0)
#define min(a,b) ((a) < (b) ? (a) : (b))
#define HORIZON_SERVER_WAIT_SLICE 200000LL
#define HORIZON_SERVER_POLL_INTERVAL 10000LL
typedef struct { long long QuadPart; } LARGE_INTEGER;
struct horizon_user_apc { unsigned size; unsigned char call[64]; };
struct context_data { uint64_t regs[160]; };
#define max(a,b) ((a) > (b) ? (a) : (b))
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define SELECT_INTERRUPTIBLE 2
#define SELECT_COOPERATIVE_SUSPEND 4
#define STATUS_USER_APC HORIZON_STATUS_USER_APC
#define STATUS_KERNEL_APC HORIZON_STATUS_KERNEL_APC
#define STATUS_ABANDONED_WAIT_0 HORIZON_STATUS_ABANDONED_WAIT_0
#define STATUS_WAIT_0 0
#define STATUS_TIMEOUT HORIZON_STATUS_TIMEOUT
#define STATUS_OBJECT_TYPE_MISMATCH HORIZON_STATUS_OBJECT_TYPE_MISMATCH
#define STATUS_THREAD_WAS_SUSPENDED 0x40000001u
typedef unsigned long long client_ptr_t;
typedef long long abstime_t;
#include "horizon_wine_server.h"
#define STATUS_SUCCESS 0
#define STATUS_INVALID_HANDLE HORIZON_STATUS_INVALID_HANDLE
#define STATUS_HANDLE_NOT_CLOSABLE 0xc0000235u
#define HANDLE_FLAG_PROTECT_FROM_CLOSE 2
#define HANDLE_FLAG_INHERIT 1
#ifndef OBJ_INHERIT
#define OBJ_INHERIT 2
#endif
static struct process *fixture_owner(void);
#define HORIZON_REQUEST_OWNER() fixture_owner()
#include "horizon_wine_handles.h"
struct horizon_server_object {
    union { struct object wine; struct event_sync event; struct semaphore_sync semaphore;
            struct mutex_sync mutex; struct { struct object thread_header; struct thread sync_thread; }; };
    struct process *process;
    int file_fd, file_peer_fd;
    struct context_data *thread_contexts;
    unsigned thread_context_count, thread_context_valid, context_readers;
    int type, manual_reset, signaled;
    unsigned id;
    struct horizon_thread_state thread;
    struct horizon_server_object *thread_next;
    unsigned int event_creator, event_setter, event_resetter, event_sets, event_resets;
    union { struct horizon_user_apc *apc; struct horizon_user_apc *apc_first; };
    long long timer_when;
    unsigned timer_period;
    struct horizon_server_object *timer_next;
    int system_apc;
    unsigned queue_tid;
    struct horizon_server_object *wait_port;
    struct horizon_completion_queue completion;
    struct horizon_completion_msg wait_msg;
    int completion_closed, wait_has_msg;
};
''' + definition('horizon_server_handle_entry', True) + r'''
static struct horizon_server_handle_entry *horizon_server_handles;
struct horizon_server_connection {
    struct process *owner;
    int reply_fd;
    unsigned tid, pid;
    struct horizon_server_object *thread;
    void *direct_reply, *direct_data; const void *direct_contexts;
    size_t direct_size;
};
#define TEST_HANDLES 8
static struct horizon_server_object objects[TEST_HANDLES], threads[3];
static struct horizon_server_handle_entry handles[TEST_HANDLES];
static struct horizon_msgqs horizon_msg_queues;
static struct horizon_win_timers horizon_timers;
static struct horizon_server_object *horizon_server_threads = threads;
static __thread struct horizon_server_connection *horizon_server_current;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct process *fixture_owner(void) {
    return horizon_server_current ? horizon_server_current->owner : NULL;
}
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
#define horizon_server_objects_cond changed
static unsigned horizon_server_sleepers;
static unsigned wake_signals;
static int count_cond_signal(pthread_cond_t *cond) {
    wake_signals++;
    return pthread_cond_signal(cond);
}
#define pthread_cond_signal count_cond_signal
static int horizon_fast_sync_enabled = 1, pipe_replies;
typedef uint64_t u64;
volatile int wine_nx_quit_requested;
static long long clock_ticks(void) {
    struct timespec ts; assert(!clock_gettime(CLOCK_REALTIME, &ts));
    return (long long)ts.tv_sec * 10000000 + ts.tv_nsec / 100;
}
static void NtQueryPerformanceCounter(LARGE_INTEGER *n, void *f) { (void)f; n->QuadPart = clock_ticks(); }
static void NtQuerySystemTime(LARGE_INTEGER *n) { n->QuadPart = clock_ticks(); }
static unsigned long long horizon_server_timer_clock(void) { return clock_ticks() / 10000; }
static unsigned condvarWaitTimeout(pthread_cond_t *cond, pthread_mutex_t *mutex, u64 timeout) {
    long long deadline = clock_ticks() + timeout / 100;
    struct timespec ts = { deadline / 10000000, (deadline % 10000000) * 100 };
    int ret = pthread_cond_timedwait(cond, mutex, &ts);
    assert(!ret || ret == ETIMEDOUT);
    return ret ? 0xea01 : 0;
}
static void horizon_server_signal_changed_locked(void);
static void horizon_sync_notify_object_locked(struct horizon_server_object *o, int satisfy);
static unsigned destroyed;
static void horizon_server_free_object(struct horizon_server_object *o) {
    assert(!o->wine.refcount && !o->wine.handle_count && list_empty(&o->wine.wait_queue));
    if (o->type==HORIZON_SERVER_OBJECT_THREAD) assert(!o->sync_thread.binding);
    ++destroyed;
}
static int horizon_server_write_reply(int fd, const void *r, size_t s, const void *d, size_t ds) {
    (void)fd; (void)r; (void)s; (void)d; (void)ds; pipe_replies++; return 0;
}
'''
# Keep slots 1..7 for standalone payload tests. The Wine cases use the
# production handle table and server allocation/cleanup functions.
lookup = source.index('static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )\n{')
fixture += source[lookup:source.index('\n}', lookup)+3].replace(
    '    if (handle <= HORIZON_HANDLE_BASE)', '    if (handle && handle < TEST_HANDLES) return handles + handle;\n    if (handle <= HORIZON_HANDLE_BASE)')
start = source.index('static int horizon_server_link_handle_locked(')
fixture += source[start:source.index('static void horizon_server_unlink_timer_locked(', start)]
fixture += r'''
static unsigned horizon_server_find_typed_object_locked(unsigned h, int type, struct horizon_server_object **out) {
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked(h);
    if (!entry) return HORIZON_STATUS_INVALID_HANDLE;
    if (entry->object->type != type) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    *out = entry->object; return 0;
}
static struct horizon_server_object *horizon_server_find_handle_object_locked(unsigned h, int type) {
    (void)type;
    if (h == HORIZON_CURRENT_THREAD_HANDLE) return horizon_server_current->thread;
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked(h);
    return entry ? entry->object : NULL;
}
static struct horizon_server_object *horizon_server_get_thread_locked(unsigned h, unsigned *status) {
    (void)status; assert(h == HORIZON_CURRENT_THREAD_HANDLE); return horizon_server_current->thread;
}
static void horizon_server_refresh_wait_queue_locked(struct horizon_msgq *q) {
    horizon_msgq_update(q, horizon_win_timers_expired(&horizon_timers, q->tid, 0, 0, 0,
                        horizon_server_timer_clock(), 0) ? HORIZON_MSGQ_QS_TIMER : 0);
}
static void horizon_server_quit_check_locked(void);
static void horizon_report_user_apc(const char *w, unsigned t, unsigned s, unsigned st) {
    (void)w; (void)t; (void)s; (void)st;
}
static struct horizon_user_apc *horizon_server_take_user_apc_locked(struct horizon_server_object *t) {
    struct horizon_user_apc *a = t->apc; t->apc = NULL; return a;
}
static void horizon_server_async_result_locked(const struct select_request *r, const unsigned char *d, unsigned s) {
    (void)r; (void)d; (void)s;
}
static unsigned horizon_server_async_apc_locked(struct horizon_server_connection *c, unsigned char *call) {
    if (!c->thread->system_apc) return 0;
    c->thread->system_apc = 0; memset(call, 0x5a, HORIZON_APC_CALL_SIZE); return 7;
}
static struct { void *head; } horizon_asyncs = { (void *)1 };
#define HORIZON_ASYNC_STALE 1
static long long horizon_async_now(void) { return clock_ticks(); }
static void horizon_drop_process_asyncs_locked(unsigned pid) { (void)pid; }
static void *horizon_async_ready_for(const void *list, unsigned pid, unsigned tid, long long now, long long stale) {
    (void)pid; (void)list; (void)now; (void)stale;
    for (unsigned i = 0; i < 3; i++) if (threads[i].thread.tid == tid && threads[i].system_apc) return threads + i;
    return NULL;
}
'''
fixture += ''.join(definition(name, True) for name in (
    'horizon_sync_link', 'horizon_sync_waiter'))
fixture += r'''
static struct horizon_sync_waiter *horizon_sync_waiters;
static pthread_key_t horizon_sync_thread_key;
static pthread_once_t horizon_sync_thread_once = PTHREAD_ONCE_INIT;
static int horizon_sync_thread_key_valid;
static __thread struct horizon_server_object *horizon_sync_thread;
static struct horizon_server_object *horizon_server_timers;
static unsigned quit_checks;
static int horizon_process_ending;
static void horizon_server_quit_check_locked(void) {
    if (!wine_nx_quit_requested) return;
    for (struct horizon_sync_waiter *w = horizon_sync_waiters; w; w = w->next)
        assert(w->connection->thread != horizon_server_current->thread);
    quit_checks++;
    if (wine_nx_quit_requested == 2) {
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        pthread_exit(NULL);
    }
    wine_nx_quit_requested = 0;
}
'''
fixture += r'''
static char wait_line[192];
static void wine_nx_runtime_trace(const char *line) {
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    snprintf(wait_line,sizeof(wait_line),"%s",line);
}
'''
fixture += ''.join(definition(name) for name in (
    'horizon_mutex_owner_tid', 'horizon_describe_pending_wait', 'horizon_server_sleep_locked',
    'horizon_server_unlink_timer_locked', 'horizon_server_update_timers_locked',
    'horizon_sync_notify_legacy_locked', 'horizon_sync_notify_locked', 'horizon_sync_notify_async_locked',
    'horizon_server_sync_lock',
    'horizon_server_signal_changed_locked', 'horizon_wake_shutdown_waiters',
    'horizon_sync_release_thread', 'horizon_release_worker_sync',
    'horizon_sync_init_thread_key', 'horizon_sync_get_thread_locked'))
fixture = fixture.replace('&horizon_server_objects_cond.cond', '&horizon_server_objects_cond').replace(
    '&horizon_server_objects_mutex.normal', '&horizon_server_objects_mutex')
functions = definition("horizon_release_mutex_locked") + definition("horizon_signal_event_locked") + definition("horizon_release_semaphore_locked") + "".join(definition("horizon_server_" + name) for name in (
    "object_is_signaled", "consume_signal", "signal_object_locked", "wait_object_locked",
    "sync_reply", "handle_event_op", "handle_query_event", "handle_release_mutex", "handle_query_mutex",
    "handle_release_semaphore", "handle_query_semaphore", "select_wait",
    "select_status", "handle_polls_locked", "prepare_wait_locked", "select_signals"))
functions += '#include "horizon_wine_wait.h"\n'
functions += ''.join(definition('horizon_sync_' + name) for name in (
    'unqueue_locked', 'queue_locked', 'notify_object_locked', 'queue_timeout_locked', 'sleep_locked'))
functions += r'''
static unsigned horizon_server_close_object_handle_locked(unsigned h) {
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked(h);
    if (!entry) return HORIZON_STATUS_INVALID_HANDLE;
    horizon_server_unlink_handle_locked(entry);
    free(entry);
    return 0;
}
static long long horizon_server_now(void) { return clock_ticks(); }
#include "horizon_process_identity.h"
#include "horizon_wine_process.h"
'''
functions += '#undef HORIZON_STANDALONE_SYNTAX\n#define __SWITCH2__ 1\n' + definition('horizon_server_handle_select') + definition('horizon_server_sync_call')
functions = functions.replace('&waiter->cond.cond', '&waiter->cond').replace('&horizon_server_objects_mutex.normal', '&horizon_server_objects_mutex')
tests = r'''
static unsigned call(unsigned tid, const void *req, const void *data, unsigned size, void *reply, void *extra) {
    assert(horizon_server_sync_call(tid, req, data, size, reply, extra, NULL));
    assert(!horizon_server_current);
    return ((struct reply_header *)reply)->error;
}
static unsigned event(unsigned tid, unsigned h, unsigned op) {
    struct event_op_request r = { .__header.req = REQ_event_op, .handle = h, .op = op };
    unsigned char reply[64]; return call(tid, &r, NULL, 0, reply, NULL);
}
static unsigned wait_for(unsigned tid, unsigned h, long long timeout, int alertable) {
    struct select_request r = { .__header = { .req = REQ_select, .reply_size = 64 },
        .flags = alertable ? HORIZON_SELECT_ALERTABLE : 0, .timeout = timeout, .size = 8 };
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; horizon_select_wait_op op; } data = {0};
    unsigned char reply[64], extra[64];
    data.op.op = HORIZON_SELECT_WAIT; data.op.handles[0] = h;
    r.__header.request_size = HORIZON_APC_RESULT_SIZE + 8;
    unsigned status = call(tid, &r, &data, HORIZON_APC_RESULT_SIZE + 8, reply, extra);
    if (status == HORIZON_STATUS_KERNEL_APC) assert(extra[0] == 0x5a);
    if (status == HORIZON_STATUS_USER_APC) assert(extra[0] == 0x3c);
    return status;
}
static void *context_wait(void *arg) {
    unsigned count = (uintptr_t)arg & 3;
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; unsigned op, handle;
             struct context_data snapshots[2]; } data = { .op=HORIZON_SELECT_WAIT, .handle=1 };
    struct { unsigned char call[HORIZON_APC_CALL_SIZE]; struct context_data snapshots[2]; } extra = {0};
    struct select_request r = { .__header = { .req=REQ_select, .reply_size=sizeof(extra) },
        .timeout=INT64_MAX, .size=8 };
    struct select_reply reply;
    union { uint64_t align; unsigned char bytes[HORIZON_SERVER_FIXED_MESSAGE_SIZE]; } buffer;
    data.snapshots[count-1].regs[7] = 123;
    r.__header.request_size = HORIZON_APC_RESULT_SIZE + 8 + count*sizeof(struct context_data);
    if ((uintptr_t)arg & 4) {
        struct context_data separate[2] = {0};
        separate[count-1].regs[7] = 123;
        data.snapshots[count-1].regs[7] = 999;
        assert(!horizon_server_sync_call(8,&r,&data,HORIZON_APC_RESULT_SIZE+7,&buffer,&extra,separate));
        assert(horizon_server_sync_call(8,&r,&data,HORIZON_APC_RESULT_SIZE+8,&buffer,&extra,separate));
        assert(separate[count-1].regs[7] == 123);
    } else assert(!call(8,&r,&data,r.__header.request_size,&buffer,&extra));
    memcpy(&reply,&buffer,sizeof(reply));
    assert(reply.__header.reply_size == HORIZON_APC_CALL_SIZE + count*sizeof(struct context_data));
    assert(extra.snapshots[count-1].regs[7] == 456);
    return NULL;
}
static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 3000; i++) {
        assert(!wait_for(8, 1, -(clock_ticks() + 10000000), 0));
        assert(!event(8, 2, SET_EVENT));
    }
    return NULL;
}
struct wait_job { unsigned handle, second, status, tid; int all, alertable; long long timeout; };
static void *queued_wait(void *arg) {
    struct wait_job *job = arg;
    nx_game_owner = 1;
    unsigned tid = job->tid ? job->tid : 8;
    if (!job->second) job->status = wait_for(tid, job->handle, job->timeout, job->alertable);
    else {
        struct select_request r = { .__header = { .req = REQ_select, .request_size = HORIZON_APC_RESULT_SIZE + 12 },
            .size = 12, .timeout = job->timeout };
        struct { char apc[HORIZON_APC_RESULT_SIZE]; unsigned op, handles[2]; } d = {0};
        unsigned char reply[64];
        d.op = job->all ? HORIZON_SELECT_WAIT_ALL : HORIZON_SELECT_WAIT;
        d.handles[0] = job->handle; d.handles[1] = job->second;
        job->status = call(tid, &r, &d, sizeof(d), reply, NULL);
    }
    return NULL;
}
static void await_queue(unsigned count) {
    long long deadline = clock_ticks() + 10000000;
    for (;;) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        unsigned n = 0;
        for (struct horizon_sync_waiter *w = horizon_sync_waiters; w; w = w->next) {
            struct horizon_wait_binding *b=w->wine_thread->binding;
            assert(b && w==&b->waiter && w->links==b->links && !w->data);
            assert(w->request==&b->request && w->connection==&b->connection);
            assert(!w->connection->direct_reply && !w->connection->direct_contexts);
            n++;
        }
        if (n == count) return;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(clock_ticks() < deadline);
        usleep(100);
    }
}
static void set_locked(unsigned h) {
    horizon_signal_event_locked(objects + h);
}
static void init_fixture_object(struct horizon_server_object *o) {
    o->wine.refcount = 1;
    o->wine.ops = horizon_object_ops(HORIZON_SERVER_OBJECT_TIMER);
    list_init(&o->wine.wait_queue);
}
/* Keep the real queue and condition key off both client stacks. Reuse
 * after a completed wait must clear stale notifications and reply state. */
static void binding_tests(void) {
    struct horizon_server_object *object=horizon_new_object(HORIZON_SERVER_OBJECT_THREAD);
    assert(object && !object->sync_thread.binding);
    struct horizon_server_connection caller={.thread=object,.tid=44,.pid=76,.owner=&horizon_root_process};
    struct select_request req={.flags=HORIZON_SELECT_ALERTABLE,.timeout=INT64_MAX};
    struct horizon_sync_waiter pending={.connection=&caller,.request=&req};
    caller.direct_reply=&caller;
    caller.direct_contexts=&req;
    struct horizon_sync_waiter *w=horizon_bind_wait_locked(&object->sync_thread,&pending);
    assert(w && w->request!=&req && w->connection!=&caller);
    req.flags=0;
    caller.tid=48;
    assert(w->request->flags==HORIZON_SELECT_ALERTABLE && w->connection->tid==44);
    assert(!w->connection->direct_reply && !w->connection->direct_contexts);
    w->completed=w->notified=1;
    w->status=HORIZON_STATUS_TIMEOUT;
    assert(w==horizon_bind_wait_locked(&object->sync_thread,&pending));
    assert(!w->completed && !w->notified && !w->status);
    assert(!w->request->flags && w->connection->tid==48);
    unsigned before=destroyed;
    release_object(object);
    assert(destroyed==before+1);
    destroyed=before;
}
static void queued_tests(void) {
    pthread_t a, b;
    struct wait_job first = { .handle = 1, .timeout = INT64_MAX }, second = first;
    second.tid = 12;
    objects[1].event.signaled = objects[2].event.signaled = 0;
    objects[1].event.manual = 1;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    unsigned long long wakes = wake_signals;
    set_locked(2);
    assert(wake_signals == wakes && !horizon_sync_waiters->completed);
    set_locked(1);
    assert(horizon_sync_waiters->completed);
    objects[1].event.signaled = 0;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status);

    nx_last_tid=4; nx_last_guest=0x141234567;
    nx_game.rip=0x1411c497c;
    objects[1].event_creator=12;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1); pthread_mutex_unlock(&horizon_server_objects_mutex);
    usleep(20000);
    assert(!event(4,1,SET_EVENT));
    assert(!pthread_join(a,NULL) && !first.status);
    assert(last_edge.notifier==4 && last_edge.signal_rip==nx_last_guest);
    assert(last_edge.creator==12 && last_edge.rip==nx_game.rip && last_edge.handle==1);
    assert(!last_edge.status && last_edge.signal>=last_edge.start && last_edge.end>=last_edge.signal);
    objects[1].event.signaled=0;
    objects[1].event.manual = 0;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1); pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_create(&b, NULL, queued_wait, &second));
    await_queue(2);
    struct horizon_sync_waiter *head = horizon_sync_waiters->next;
    assert(head && head->wine_thread->wait);
    set_locked(1);
    assert(head->completed && !head->wine_thread->wait && !horizon_sync_waiters->completed && !objects[1].event.signaled);
    set_locked(1);
    assert(horizon_sync_waiters->completed && list_empty(&objects[1].wine.wait_queue) && !objects[1].event.signaled);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL) && !first.status && !second.status);

    objects[2].event.signaled = 0;
    first.second = 2; first.all = 1;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    set_locked(1);
    assert(!horizon_sync_waiters->completed && objects[1].event.signaled);
    set_locked(2);
    assert(horizon_sync_waiters->completed && !objects[1].event.signaled && !objects[2].event.signaled);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status);

    first.second = 0; first.handle = second.handle = 4;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    assert(!pthread_create(&b, NULL, queued_wait, &second));
    await_queue(2);
    assert(!horizon_release_semaphore_locked(objects + 4, 1, NULL));
    head = horizon_sync_waiters->next;
    assert(head->completed && !head->wine_thread->wait && !horizon_sync_waiters->completed && !objects[4].semaphore.count);
    assert(!horizon_release_semaphore_locked(objects + 4, 1, NULL));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL) && !first.status && !second.status);

    first.handle = 3;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    abandon_mutexes(&threads[0].sync_thread);
    assert(objects[3].mutex.owner == &threads[1].sync_thread && objects[3].mutex.count == 1);
    assert(do_release(&objects[3].mutex, &threads[1].sync_thread, 1));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_ABANDONED_WAIT_0);

    first.handle = 1; first.alertable = 1;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    threads[1].apc = calloc(1, sizeof(*threads[1].apc));
    threads[1].apc->size = 64; threads[1].apc->call[0] = 0x3c;
    set_locked(1);
    assert(!horizon_sync_waiters->completed && objects[1].event.signaled);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_USER_APC && objects[1].event.signaled);
    objects[1].event.signaled = 0;

    first.alertable = 0;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    horizon_sync_notify_async_locked();
    assert(!horizon_sync_waiters->notified);
    threads[1].system_apc = 1;
    horizon_sync_notify_async_locked();
    assert(horizon_sync_waiters->notified && !horizon_sync_waiters->completed);
    set_locked(1);
    assert(!horizon_sync_waiters->completed && objects[1].event.signaled);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_KERNEL_APC && objects[1].event.signaled);
    objects[1].event.signaled = 0;

    first.alertable = 0; first.timeout = -(clock_ticks() + 200000);
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_TIMEOUT);
    assert(!horizon_sync_waiters && list_empty(&objects[1].wine.wait_queue) && objects[1].wine.refcount == 1);

    /* A pending wait owns its object, not the original numeric handle.
     * Release both handles before the host waiter returns. */
    struct horizon_server_object *pinned = horizon_new_object(HORIZON_SERVER_OBJECT_EVENT);
    assert(pinned);
    struct type_descr *type = pinned->wine.ops->type;
    struct handle_table *table = horizon_process.handles;
    assert(table->entries && table->last == -1);
    unsigned original = alloc_entry(table, pinned, 0), duplicate = alloc_entry(table, pinned, 0);
    assert(original && duplicate && original != duplicate);
    release_object(pinned);
    assert(horizon_ref_count(pinned)==2 && horizon_handle_count(pinned)==2 && type->handle_count==2);
    handles[1].object = pinned;
    first.timeout = INT64_MAX;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    assert(horizon_ref_count(pinned)==3);
    assert(!close_handle(&horizon_process, original));
    assert(alloc_entry(table, objects + 1, 0) == original);
    handles[1].object = (void *)get_handle(&horizon_process, original)->ptr;
    assert(handles[1].object == objects + 1);
    assert(horizon_ref_count(pinned)==2 && horizon_handle_count(pinned)==1);
    pinned->event.signaled = 1;
    horizon_sync_notify_object_locked(pinned, 1);
    assert(horizon_sync_waiters->completed && !pinned->event.signaled && horizon_ref_count(pinned)==1);
    assert(!close_handle(&horizon_process, duplicate));
    assert(!close_handle(&horizon_process, original));
    assert(close_handle(&horizon_process, original) == STATUS_INVALID_HANDLE);
    assert(destroyed==1 && !type->obj_count && !type->handle_count);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status);

    /* The owner and waiter keep this mutex alive after its only handle
     * is recycled. Owner exit must still wake the original waiter. */
    pinned = horizon_new_object(HORIZON_SERVER_OBJECT_MUTEX);
    assert(pinned);
    type = pinned->wine.ops->type;
    original = alloc_entry(table, pinned, 0);
    assert(original);
    release_object(pinned);
    do_grab(&pinned->mutex, &threads[0].sync_thread);
    do_grab(&pinned->mutex, &threads[0].sync_thread);
    handles[3].object = pinned;
    first.handle = 3;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    assert(!close_handle(&horizon_process, original));
    assert(alloc_entry(table, objects + 3, 0) == original);
    handles[3].object = (void *)get_handle(&horizon_process, original)->ptr;
    assert(!horizon_handle_count(pinned) && horizon_ref_count(pinned) == 2);
    abandon_mutexes(&threads[0].sync_thread);
    assert(horizon_sync_waiters->completed && pinned->mutex.owner == &threads[1].sync_thread);
    assert(pinned->mutex.count == 1 && !pinned->mutex.abandoned && !objects[3].mutex.owner);
    assert(horizon_ref_count(pinned) == 1 && list_empty(&threads[0].sync_thread.mutex_list));
    assert(!close_handle(&horizon_process, original));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_ABANDONED_WAIT_0);
    abandon_mutexes(&threads[1].sync_thread);
    assert(destroyed == 2 && !type->obj_count && !type->handle_count);
    puts("Wine mutex owner exit after handle reuse and final owner cleanup passed");

    first.handle = 5; first.timeout = INT64_MAX;
    objects[5].type = HORIZON_SERVER_OBJECT_TIMER;
    objects[5].timer_when = clock_ticks() + 10000000;
    horizon_server_timers = &objects[5];
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    long long start = clock_ticks();
    objects[5].timer_when = start + 200000;
    horizon_sync_notify_object_locked(objects + 5, 0);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status);
    assert(clock_ticks() - start >= 200000 && clock_ticks() - start < 10000000);
    assert(!horizon_server_timers && !objects[5].signaled && objects[5].wine.refcount == 1);
    horizon_server_unlink_timer_locked(objects + 5);

    first.handle = 7;
    objects[7].type = HORIZON_SERVER_OBJECT_THREAD;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    objects[7].thread.terminated = 1;
    horizon_sync_notify_object_locked(objects + 7, 1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status && objects[7].wine.refcount == 1);

    first.handle = 1;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    wine_nx_quit_requested = 1;
    horizon_server_signal_changed_locked();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    for (;;) {
        await_queue(1);
        if (quit_checks) break;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        usleep(100);
    }
    assert(!wine_nx_quit_requested && objects[1].wine.refcount == 2);
    set_locked(1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !first.status && objects[1].wine.refcount == 1);

    first.handle = 7;
    objects[7].thread.terminated = 0;
    first.status = 0xdead;
    assert(!pthread_create(&a, NULL, queued_wait, &first));
    await_queue(1);
    wine_nx_quit_requested = 2;
    horizon_server_signal_changed_locked();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && first.status == 0xdead && !horizon_sync_waiters);
    assert(!objects[7].thread.terminated && objects[7].wine.refcount == 1 && list_empty(&objects[7].wine.wait_queue));
    assert(objects[1].wine.refcount == 1 && threads[1].wine.refcount == 1);
    wine_nx_quit_requested = 0;
    /* A real process exit cancels the caller's wait even if the worker
     * never signals and the shutdown notification loses the trylock. */
    for (int busy = 0; busy <= 1; ++busy) {
        assert(!pthread_create(&a, NULL, queued_wait, &first));
        await_queue(1);
        if (!busy) pthread_mutex_unlock(&horizon_server_objects_mutex);
        horizon_wake_shutdown_waiters();
        if (busy) pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(!pthread_join(a, NULL) && first.status == HORIZON_STATUS_PROCESS_IS_TERMINATING);
        assert(!objects[7].thread.terminated && objects[7].wine.refcount == 1 && list_empty(&objects[7].wine.wait_queue));
        assert(!horizon_sync_waiters && threads[1].wine.refcount == 1);
        assert(wait_for(4, 7, INT64_MAX, 0) == HORIZON_STATUS_PROCESS_IS_TERMINATING);
        horizon_process_ending = 0;
    }
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_server_signal_changed_locked();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    puts("Queued waits: unrelated signals, set/reset, FIFO auto-reset, wait-all, semaphore counts, mutex ownership, APC precedence, timer rearming and timeout cleanup passed");
}
static void message_io_tests(void) {
    pthread_t a, b;
    struct wait_job job = { .handle = 6, .timeout = INT64_MAX }, other = job;
    int created;
    struct horizon_msgq *q = horizon_msgq_get(&horizon_msg_queues, 8, &created);
    assert(q && created);
    objects[6].type = HORIZON_SERVER_OBJECT_MSG_QUEUE;
    objects[6].queue_tid = 8;
    q->wake_mask = HORIZON_MSGQ_QS_POSTMESSAGE;
    assert(!pthread_create(&a, NULL, queued_wait, &job));
    await_queue(1);
    unsigned long long wakes = wake_signals;
    set_locked(2);
    assert(wake_signals == wakes);
    horizon_msgq_post_quit(q, 0);
    horizon_sync_notify_object_locked(objects + 6, 0);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !job.status);
    q->quit_message = 0;

    q->wake_mask = HORIZON_MSGQ_QS_TIMER;
    unsigned long long id;
    assert(!pthread_create(&a, NULL, queued_wait, &job));
    await_queue(1);
    unsigned long long start = horizon_server_timer_clock();
    assert(!horizon_win_timers_set(&horizon_timers, 8, 0, 0x113, 0, 20, 0, start, &id));
    horizon_sync_notify_object_locked(objects + 6, 0);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !job.status);
    assert(horizon_server_timer_clock() >= start + 20);
    horizon_win_timers_drop(&horizon_timers, 8, 0);

    struct horizon_msgq_result result = { .has_deadline = 1, .deadline = horizon_server_timer_clock() + 25 };
    q->wake_mask = HORIZON_MSGQ_QS_SMRESULT;
    q->send_results = &result;
    assert(horizon_sync_queue_timeout_locked(8, 2500000) <= 250000);
    result.replied = 1;
    assert(horizon_sync_queue_timeout_locked(8, 2500000) == 2500000);
    q->send_results = NULL;
    horizon_msgq_destroy(&horizon_msg_queues, q);

    objects[5].type = HORIZON_SERVER_OBJECT_COMPLETION;
    objects[6].type = objects[7].type = HORIZON_SERVER_OBJECT_COMPLETION_WAIT;
    objects[6].wait_port = objects[7].wait_port = objects + 5;
    other.handle = 7; other.tid = 12;
    assert(!pthread_create(&a, NULL, queued_wait, &job));
    await_queue(1); pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_create(&b, NULL, queued_wait, &other));
    await_queue(2);
    assert(objects[5].wine.refcount == 3 && objects[6].wine.refcount == 2 && objects[7].wine.refcount == 2);
    assert(horizon_completion_add(&objects[5].completion, 11, 22, 0, 33));
    horizon_sync_notify_object_locked(objects + 5, 1);
    assert(objects[6].wait_has_msg && !objects[7].wait_has_msg && objects[5].completion.depth == 0);
    objects[5].completion_closed = 1;
    horizon_sync_notify_object_locked(objects + 5, 1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    assert(!job.status && other.status == HORIZON_STATUS_ABANDONED_WAIT_0);
    assert(objects[6].wait_msg.ckey == 11 && objects[6].wait_msg.information == 33);
    for (unsigned i = 5; i < 8; i++) {
        assert(objects[i].wine.refcount == 1 && list_empty(&objects[i].wine.wait_queue));
        memset(&objects[i], 0, sizeof(objects[i])); init_fixture_object(&objects[i]);
    }
    objects[2].event.signaled = 0;
    puts("Message/I/O waits: unrelated signals, queue wakeups, timer rearm, send deadlines, completion consumption and port closure passed");
}

static int run_wine_cases(void);
#include "wine_process_cases.h"
int main(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"--child")) return process_client();
    assert(argc==1);
    union { uint64_t align; unsigned char bytes[64]; } reply;
    for (unsigned i = 0; i < 3; i++) {
        init_fixture_object(threads + i);
        threads[i].thread.tid = (i+1)*4;
        list_init(&threads[i].sync_thread.mutex_list);
        if (i) threads[i-1].thread_next = threads + i;
    }
    for (unsigned i = 0; i < TEST_HANDLES; i++) init_fixture_object(&objects[i]);
    for (unsigned i = 0; i < 8; i++) handles[i].object = &objects[i];
    objects[1].type = objects[2].type = HORIZON_SERVER_OBJECT_EVENT;
    objects[1].wine.ops = objects[2].wine.ops = horizon_object_ops(HORIZON_SERVER_OBJECT_EVENT);
    objects[4].wine.ops = horizon_object_ops(HORIZON_SERVER_OBJECT_SEMAPHORE);
    objects[3].type = HORIZON_SERVER_OBJECT_MUTEX;
    unsigned words[5] = { HORIZON_SELECT_WAIT, 1 };
    horizon_describe_pending_wait(4,REQ_select,words);
    assert(strstr(wait_line,"kind=auto-event"));
    words[1] = 3;
    objects[3].wine.ops = horizon_object_ops(HORIZON_SERVER_OBJECT_MUTEX);
    do_grab(&objects[3].mutex, &threads[1].sync_thread);
    horizon_describe_pending_wait(4,REQ_select,words);
    assert(strstr(wait_line,"kind=mutex target_tid=8 signaled=0"));
    assert(do_release(&objects[3].mutex, &threads[1].sync_thread, 1));
    words[1] = 5;
    objects[5].type = HORIZON_SERVER_OBJECT_THREAD;
    objects[5].thread.tid = 128;
    horizon_describe_pending_wait(4,REQ_select,words);
    assert(strstr(wait_line,"kind=thread target_tid=128"));
    objects[5].type = objects[5].thread.tid = 0;
    objects[4].type = HORIZON_SERVER_OBJECT_SEMAPHORE; objects[4].semaphore.max = 2;
    struct query_event_request query = { .__header.req = REQ_query_event, .handle = 1 };
    horizon_fast_sync_enabled = 0;
    assert(!horizon_server_sync_call(4, &query, NULL, 0, &reply, NULL, NULL));
    horizon_fast_sync_enabled = 1;
    assert(!horizon_server_sync_call(999, &query, NULL, 0, &reply, NULL, NULL));
    query.__header.req = REQ_create_event;
    assert(!horizon_server_sync_call(4, &query, NULL, 0, &reply, NULL, NULL));
    query.__header.req = REQ_query_event;
    threads[0].thread.terminated = 1;
    assert(!horizon_server_sync_call(4, &query, NULL, 0, &reply, NULL, NULL));
    assert(threads[0].wine.refcount == 1);
    threads[0].thread.terminated = 0;
    for (unsigned split=0; split<=1; ++split) for (unsigned count=1; count<=2; ++count) {
        pthread_t ctx;
        threads[1].thread.started = 1;
        assert(!pthread_create(&ctx,NULL,context_wait,(void *)(uintptr_t)(count | (split<<2))));
        await_queue(1);
        threads[1].thread.suspend = 1;
        horizon_server_signal_changed_locked();
        long long deadline = clock_ticks() + 10000000;
        while (!threads[1].thread_context_valid) {
            pthread_mutex_unlock(&horizon_server_objects_mutex);
            usleep(100);
            pthread_mutex_lock(&horizon_server_objects_mutex);
            assert(clock_ticks() < deadline);
        }
        assert(horizon_sync_waiters && threads[1].thread_context_count == count);
        assert(horizon_sync_waiters->links[0].object == &objects[1]);
        handles[1].object = &objects[2];
        objects[1].event.signaled = 1;
        horizon_sync_notify_object_locked(&objects[1], 1);
        assert(objects[1].event.signaled && !horizon_sync_waiters->completed);
        assert(threads[1].thread_contexts[count-1].regs[7] == 123);
        threads[1].thread_contexts[count-1].regs[7] = 456;
        threads[1].thread.suspend = 0;
        horizon_server_signal_changed_locked();
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(!pthread_join(ctx,NULL));
        assert(!objects[1].event.signaled && !horizon_sync_waiters);
        handles[1].object = &objects[1];
        assert(!threads[1].thread_context_valid && !threads[1].thread_contexts);
        threads[1].thread.started = 0;
    }
    assert(!event(4, 1, SET_EVENT));
    assert(!call(4, &query, NULL, 0, &reply, NULL));
    assert(((struct query_event_reply *)&reply)->state == 1);
    assert(event(4, 1, -1) == HORIZON_STATUS_INVALID_PARAMETER);
    memcpy(&reply, &query, sizeof(query));
    assert(!call(4, &reply, NULL, 0, &reply, NULL));
    assert(((struct query_event_reply *)&reply)->state == 1);
    assert(!wait_for(4, 1, 0, 0));
    assert(wait_for(4, 1, 0, 0) == HORIZON_STATUS_TIMEOUT);
    assert(event(4, 7, SET_EVENT) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH);
    assert(event(4, 9, SET_EVENT) == HORIZON_STATUS_INVALID_HANDLE);
    objects[1].event.manual = 1;
    assert(!event(4, 1, SET_EVENT));
    assert(!wait_for(4, 1, 0, 0) && !wait_for(8, 1, 0, 0));
    assert(!event(4, 1, RESET_EVENT)); objects[1].event.manual = 0;
    assert(!wait_for(4, 3, 0, 0) && !wait_for(4, 3, 0, 0));
    assert(wait_for(8, 3, 0, 0) == HORIZON_STATUS_TIMEOUT);
    struct release_mutex_request mutex = { .__header.req = REQ_release_mutex, .handle = 3 };
    assert(call(8, &mutex, NULL, 0, &reply, NULL) == HORIZON_STATUS_MUTANT_NOT_OWNED);
    assert(!call(4, &mutex, NULL, 0, &reply, NULL));
    assert(!call(4, &mutex, NULL, 0, &reply, NULL));
    assert(!wait_for(8, 3, 0, 0));
    assert(!wait_for(8, 3, 0, 0));
    abandon_mutexes(&threads[0].sync_thread);
    assert(objects[3].mutex.count == 2);
    abandon_mutexes(&threads[1].sync_thread);
    assert(wait_for(4, 3, 0, 0) == HORIZON_STATUS_ABANDONED_WAIT_0);
    struct release_semaphore_request sem = { .__header.req = REQ_release_semaphore, .handle = 4, .count = 2 };
    assert(!call(4, &sem, NULL, 0, &reply, NULL));
    assert(!((struct release_semaphore_reply *)&reply)->prev_count);
    sem.count = ~0u;
    assert(call(4, &sem, NULL, 0, &reply, NULL) == HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED);
    assert(((struct release_semaphore_reply *)&reply)->prev_count == 2);
    sem.count = 2;
    assert(call(4, &sem, NULL, 0, &reply, NULL) == HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED);
    assert(!wait_for(4, 4, 0, 0) && !wait_for(8, 4, 0, 0));
    assert(wait_for(4, 4, 0, 0) == HORIZON_STATUS_TIMEOUT);
    threads[0].system_apc = 1;
    assert(wait_for(4, 1, 0, 0) == HORIZON_STATUS_KERNEL_APC);
    threads[0].apc = calloc(1, sizeof(*threads[0].apc));
    threads[0].apc->size = 64; threads[0].apc->call[0] = 0x3c;
    assert(wait_for(4, 1, 0, 0) == HORIZON_STATUS_TIMEOUT);
    assert(wait_for(4, 1, 0, 1) == HORIZON_STATUS_USER_APC);
    long long start = clock_ticks();
    assert(wait_for(4, 1, -(start + 200000), 0) == HORIZON_STATUS_TIMEOUT);
    assert(clock_ticks() - start >= 200000);
    struct select_request select = { .__header = { .req = REQ_select, .reply_size = 64 },
        .timeout = 0, .size = 12 };
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; unsigned op, handles[2]; } multi = {0};
    unsigned char extra[64];
    select.__header.request_size = HORIZON_APC_RESULT_SIZE + select.size;
    multi.op = HORIZON_SELECT_WAIT_ALL;
    handles[7].object = &objects[4];
    multi.handles[0] = 4;
    multi.handles[1] = 7;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_INVALID_PARAMETER);
    handles[7].object = &objects[7];
    /* Wine kernel32/test_WaitForMultipleObjects: a bad trailing handle
     * wins over a ready wait-any or an unsatisfied wait-all. */
    multi.op = HORIZON_SELECT_WAIT; multi.handles[0] = 1; multi.handles[1] = 99;
    assert(!event(4, 1, SET_EVENT));
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_INVALID_HANDLE);
    assert(objects[1].event.signaled);
    assert(!event(4, 1, RESET_EVENT));
    multi.op = HORIZON_SELECT_WAIT_ALL;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_INVALID_HANDLE);
    /* An invalid target must not take a pending APC, even after a polling source. */
    threads[0].system_apc = 1;
    objects[6].type = HORIZON_SERVER_OBJECT_MSG_QUEUE;
    multi.handles[0] = 6;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_INVALID_HANDLE);
    assert(threads[0].system_apc);
    threads[0].system_apc = 0;
    objects[6].type = 0;
    multi.op = 0x7fff;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_INVALID_PARAMETER);
    multi.op = HORIZON_SELECT_NONE;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_TIMEOUT);
    multi.op = HORIZON_SELECT_WAIT_ALL; multi.handles[0] = 1; multi.handles[1] = 2;
    assert(!event(4, 1, SET_EVENT));
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_TIMEOUT);
    assert(objects[1].event.signaled);
    assert(!event(4, 2, SET_EVENT));
    assert(!call(4, &select, &multi, select.__header.request_size, &reply, extra));
    assert(!objects[1].event.signaled && !objects[2].event.signaled);
    multi.op = HORIZON_SELECT_WAIT;
    assert(!event(4, 2, SET_EVENT));
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == 1);
    multi.op = HORIZON_SELECT_SIGNAL_AND_WAIT; multi.handles[0] = 2; multi.handles[1] = 1;
    threads[0].system_apc = 1;
    select.timeout = -(clock_ticks() + 10000000);
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_KERNEL_APC);
    assert(objects[1].event.signaled);
    assert(!event(4, 1, RESET_EVENT));
    select.flags = HORIZON_SELECT_ALERTABLE;
    threads[0].apc = calloc(1, sizeof(*threads[0].apc));
    threads[0].apc->size = 64;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_USER_APC);
    assert(objects[1].event.signaled);
    assert(!event(4, 1, RESET_EVENT));
    assert(!event(4, 2, SET_EVENT));
    threads[0].apc = calloc(1, sizeof(*threads[0].apc));
    threads[0].apc->size = 64;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_USER_APC);
    assert(objects[1].event.signaled && objects[2].event.signaled);
    assert(!event(4, 1, RESET_EVENT));
    select.flags = 0;
    assert(!event(4, 2, SET_EVENT));
    select.size = 8; select.__header.request_size = HORIZON_APC_RESULT_SIZE + select.size;
    assert(!horizon_server_select_signals(&select, (const void *)&multi, select.__header.request_size));
    multi.handles[0] = 6;
    int polls;
    objects[6].type = HORIZON_SERVER_OBJECT_MSG_QUEUE;
    assert(!horizon_server_prepare_wait_locked(&select, (const void *)&multi, select.__header.request_size, &polls) && polls);
    objects[6].type = 0;
    multi.handles[0] = 2;
    threads[0].system_apc = 1;
    assert(call(4, &select, &multi, select.__header.request_size, &reply, extra) == HORIZON_STATUS_KERNEL_APC);
    assert(objects[2].event.signaled);
    assert(!call(4, &select, &multi, select.__header.request_size, &reply, extra));
    assert(!objects[1].event.signaled && !objects[2].event.signaled);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, worker, NULL));
    for (int i = 0; i < 3000; i++) {
        assert(!event(4, 1, SET_EVENT));
        assert(!wait_for(4, 2, -(clock_ticks() + 10000000), 0));
    }
    assert(!pthread_join(thread, NULL));
    assert(!run_wine_cases());
    process_table_cases(argv[0]);
    assert(!horizon_server_handles && horizon_handles.last == -1);
    destroyed = 0;
    assert(wait_for(4, HORIZON_CURRENT_PROCESS_HANDLE, 0, 0) == HORIZON_STATUS_TIMEOUT);
    assert(wait_for(4, HORIZON_CURRENT_THREAD_HANDLE, 0, 0) == HORIZON_STATUS_TIMEOUT);
    struct horizon_server_handle_entry *process = horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_PROCESS);
    assert(process && wait_for(4, process->handle, 0, 0) == HORIZON_STATUS_TIMEOUT);
    horizon_server_unlink_handle_locked(process);
    free(process);
    assert(destroyed == 1);
    destroyed = 0;
    message_io_tests();
    binding_tests();
    queued_tests();
    assert(threads[0].wine.refcount == 2 && threads[1].wine.refcount == 1 && !pipe_replies);
    assert(!horizon_sync_waiters);
    for (unsigned i = 0; i < 8; i++) assert(objects[i].wine.refcount == 1 && list_empty(&objects[i].wine.wait_queue));
    struct horizon_server_connection standard = { .tid = 4, .thread = threads };
    horizon_server_current = &standard;
    assert(horizon_server_sync_call(4, &query, NULL, 0, &reply, NULL, NULL));
    assert(horizon_server_current == &standard);
    assert(!horizon_server_handle_query_event(&standard, (const unsigned char *)&query));
    assert(pipe_replies == 1);
    horizon_server_current = NULL;
    assert(!horizon_release_worker_sync());
    assert(!pthread_getspecific(horizon_sync_thread_key) && !horizon_sync_thread);
    assert(!horizon_release_worker_sync());
    assert(threads[0].wine.refcount == 1 && threads[1].wine.refcount == 1);
    for (unsigned i=0;i<sizeof(threads)/sizeof(threads[0]);i++)
        horizon_release_wait_binding(&threads[i].sync_thread);
    puts("Horizon direct sync: dispatch, events, mutexes, semaphores, APCs, deadlines and 6000 cross-thread waits passed");
}
'''
with tempfile.TemporaryDirectory(prefix="wine-nx-fast-sync-") as tmp:
    c, exe = Path(tmp) / "test.c", Path(tmp) / "test"
    subprocess.run([sys.executable, str(root / "horizon-wine/tools/wine_server_core.py"),
                    str(Path(tmp) / "wine_server_core.inc"), str(Path(tmp) / "wine_server_table.inc")], check=True)
    c.write_text(constants + "\n" + types + fixture + functions + tests + cases(root))
    for sanitizer in ("address,undefined", "thread"):
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-pthread", "-fsanitize=" + sanitizer,
                        "-I" + tmp, "-I" + str(root / "horizon-wine/tests"), "-I" + str(root / "dlls/ntdll/unix"), "-I" + str(root / "horizon-wine/source"), str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)

source = (root / "dlls/ntdll/unix/server.c").read_text()
client = r'''
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct thread_data { union { unsigned tid; struct { unsigned UniqueThread; } ClientId; }; };
static struct thread_data thread_data = { .tid = 42 };
#define NtCurrentTeb() get_thread_data()
#define HandleToULong(value) (value)
enum { REQ_select, REQ_event_op, REQ_query_event, REQ_release_mutex, REQ_query_mutex,
       REQ_release_semaphore, REQ_query_semaphore, REQ_other };
union apc_result { uint64_t words[8]; };
struct context_data { uint64_t regs[160]; };
union apc_call { uint64_t words[8]; };
struct request_header { unsigned req, request_size, reply_size; };
struct __server_request_info {
    union {
        union {
            struct request_header request_header;
            struct { struct request_header header; unsigned size; } select_request;
        } req;
        unsigned reply;
    } u;
    struct { void *ptr; unsigned size; } data[4];
    unsigned data_count;
    void *reply_data;
};
static int reads, calls, quitting, quit_calls;
static int horizon_fast_sync_enabled = 1;
volatile int wine_nx_quit_requested;
static jmp_buf quit_jump;
void wine_nx_quit_point(void) __attribute__((weak));
void wine_nx_quit_point(void) { quit_calls++; if (quitting) longjmp(quit_jump, 1); }
static struct thread_data *get_thread_data(void) {
    assert(!quitting); reads++; return &thread_data;
}
static int horizon_server_sync_call(unsigned tid, const void *r, const void *d,
                                    unsigned size, void *reply, void *extra, const void *contexts)
{
    const struct request_header *header = r;
    assert(tid == 42);
    if (header->req == REQ_select) {
        const struct __server_request_info *req = r;
        assert(size == 72 && contexts == req->data[2].ptr && size + req->data[2].size == header->request_size);
    } else assert(!contexts && size == header->request_size);
    (void)d; (void)extra; *(unsigned *)reply = 0; calls++;
    return 1;
}
'''
client_tests = r'''
int main(void)
{
    struct __server_request_info req = { .u.req.request_header.req = REQ_event_op };
    assert(horizon_sync_call(&req) && reads == 1 && calls == 1);
    req.u.req.request_header.req = REQ_other;
    assert(!horizon_sync_call(&req) && reads == 1);
    req.u.req.request_header.req = REQ_select;
    assert(!horizon_sync_call(&req) && reads == 1);
    req.u.req.request_header.req = REQ_event_op;
    req.u.req.request_header.request_size = 1025;
    assert(!horizon_sync_call(&req) && reads == 1);
    req.u.req.request_header.request_size = 1;
    assert(!horizon_sync_call(&req) && reads == 1);
    req.u.req.request_header.request_size = 0;
    wine_nx_quit_requested = 1;
    quitting = 1;
    if (!setjmp(quit_jump)) { horizon_sync_call(&req); assert(0); }
    assert(quit_calls == 1 && reads == 1 && calls == 1);
    horizon_fast_sync_enabled = 0;
    assert(!horizon_sync_call(&req) && quit_calls == 1 && reads == 1);
    horizon_fast_sync_enabled = 1;
    quitting = 0;
    assert(horizon_sync_call(&req) && quit_calls == 2 && reads == 2);
    wine_nx_quit_requested = 0;
    unsigned char payload[72 + 2*sizeof(struct context_data)] = {0}, out[sizeof(payload)];
    req.data_count = 3;
    req.data[0].ptr = payload; req.data[0].size = sizeof(union apc_result);
    req.data[1].ptr = payload+64; req.data[1].size = 8;
    req.data[2].ptr = payload+72;
    req.reply_data = out;
    req.u.req.select_request.size = 8;
    for (unsigned i=1; i<=2; ++i) {
        req.u.req.request_header.req = REQ_select;
        req.data[2].size = i*sizeof(struct context_data);
        req.u.req.request_header.request_size = 72+req.data[2].size;
        req.u.req.request_header.reply_size = sizeof(union apc_call)+req.data[2].size-1;
        assert(!horizon_sync_call(&req));
        req.u.req.request_header.reply_size++;
        assert(horizon_sync_call(&req));
        req.u.req.request_header.req = REQ_select;
        req.u.req.request_header.request_size--;
        req.data[2].size--;
        assert(!horizon_sync_call(&req));
    }
    puts("Horizon direct sync client: teardown before TEB access, cancelled quit, mode and payload bounds passed");
}
'''
with tempfile.TemporaryDirectory(prefix="wine-nx-sync-client-") as tmp:
    c, exe = Path(tmp) / "test.c", Path(tmp) / "test"
    c.write_text(client + definition("horizon_sync_call") + client_tests)
    subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)

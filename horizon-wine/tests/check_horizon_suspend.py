#!/usr/bin/env python3
from pathlib import Path
import os
import sys
import re
import subprocess
import tempfile
import runpy
from horizon_sync_fixture import legacy_sync_support

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(text, signature):
    start = text.index(signature)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


definitions = '\n'.join(re.findall(r'^#define HORIZON_(?:STATUS_|IMAGE_FILE_MACHINE_|APC_|SELECT_|SERVER_WAIT_SLICE|SERVER_POLL_INTERVAL)\w* .*', source, re.M))
definitions += '\n' + re.search(r'^typedef .* horizon_select_signal_and_wait_op;', source, re.M)[0]
fixture = r'''
#include <assert.h>
#include <errno.h>
#define grab_object(o) (++(o)->refs)
#define release_object(o) do { if (!--(o)->refs) horizon_server_free_object(o); } while (0)
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/server_protocol.h"
#include "horizon_threads.h"
volatile int wine_nx_quit_requested;
#define TRACE(...) ((void)0)
''' + definitions + '\n' + r'''
struct horizon_server_object {
    unsigned refs;
    struct horizon_thread_state thread;
    struct context_data *thread_contexts;
    unsigned thread_context_count, context_readers;
    int thread_context_valid;
};
struct horizon_server_connection { int reply_fd; struct horizon_server_object *thread; void *direct_reply; const void *direct_contexts; int wait_fd, pid, tid; };
struct horizon_user_apc { unsigned size; unsigned char call[HORIZON_APC_CALL_SIZE]; };
static struct horizon_server_object target;
static int capture_never_ready, close_during_capture, freed;
static unsigned long long fake_tick;
static long long test_wall_clock;
static int system_apc_ready;
static struct { unsigned Machine; } main_image_info;
static int is_arm64ec(void) { return main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64; }
static int horizon_uses_fex(void) { return 1; }
static unsigned int wine_nx_suspend_safe, wine_nx_suspend_fallback;
static unsigned int wine_nx_suspend_probes, wine_nx_suspend_late;
static int resume_during_grace, expire_grace, delayed_peer;
static int horizon_server_take_client_fd(unsigned *handle) { (void)handle; return 1; }
#include <unistd.h>
static unsigned long long horizon_interrupt_time(void) {
    if (capture_never_ready) fake_tick += 20000000ULL;
    return fake_tick;
}
static void horizon_trace(const char *fmt, ...) { (void)fmt; }
static void horizon_server_free_object(struct horizon_server_object *object) {
    assert(object == &target && !object->refs && object->thread.terminated);++freed;
}
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct { char reply[64]; _Alignas(8) char data[4096]; unsigned size; } replies[2];
static void horizon_server_signal_changed_locked(void) { pthread_cond_broadcast(&changed); }
static void horizon_server_sleep_locked(long long timeout) {
    if (delayed_peer) {
        assert(timeout==HORIZON_SERVER_WAIT_SLICE && wine_nx_suspend_probes==1);
        delayed_peer=0;
        fake_tick+=25000; /* unrelated wake after 2.5 ms */
        return;
    }
    if (resume_during_grace || expire_grace) {
        assert(target.refs == 2 && timeout == HORIZON_SERVER_WAIT_SLICE);
        if (resume_during_grace) target.thread.suspend=0;
        else fake_tick+=timeout;
        return;
    }
    if (close_during_capture) {
        assert(target.refs == 2);target.refs--;target.thread.terminated=1;return;
    }
    (void)timeout; assert(!pthread_cond_wait(&changed, &horizon_server_objects_mutex));
}
static void horizon_server_quit_check_locked(void) {}
static struct horizon_server_object *horizon_server_get_thread_locked(unsigned handle, unsigned *status) {
    *status = handle == 1 ? 0 : STATUS_INVALID_HANDLE;
    return handle == 1 ? &target : NULL;
}
static int horizon_server_write_reply(int fd, const void *reply, size_t size, const void *data, size_t data_size) {
    assert(size <= sizeof(replies[fd].reply) && data_size <= sizeof(replies[fd].data));
    memcpy(replies[fd].reply, reply, size);
    if (data_size) memcpy(replies[fd].data, data, data_size);
    replies[fd].size = data_size;
    return 0;
}
static int horizon_server_sync_reply(struct horizon_server_connection *c, const void *r, size_t s, const void *d, size_t n) {
    return horizon_server_write_reply(c->reply_fd, r, s, d, n);
}
static void horizon_server_async_result_locked(const void *r, const void *d, unsigned s) { (void)r; (void)d; (void)s; }
static unsigned horizon_server_prepare_wait_locked(const void *r, const void *d, unsigned s, int *polls) { (void)r; (void)d; (void)s; *polls = 0; return 0; }
static int horizon_server_select_signals(const void *r, const void *d, unsigned s) { (void)r; (void)d; (void)s; return 0; }
static unsigned horizon_server_wait_object_locked(unsigned h, int consume) { (void)h; (void)consume; assert(0); return 0; }
static unsigned horizon_server_signal_object_locked(unsigned h) { (void)h; assert(0); return 0; }
static unsigned horizon_server_async_apc_locked(void *c, void *d) {
    unsigned type=HORIZON_APC_ASYNC_IO;
    (void)c;if (!system_apc_ready) return 0;
    system_apc_ready=0;memcpy(d,&type,sizeof(type));return 42;
}
static struct horizon_user_apc *horizon_server_take_user_apc_locked(void *t) { (void)t; return NULL; }
static void horizon_report_user_apc(const char *m, unsigned tid, unsigned size, unsigned status) { (void)m; (void)tid; (void)size; (void)status; }
static void horizon_server_update_timers_locked(void) {}
static unsigned horizon_server_select_status(const void *r, const void *d, unsigned s) { (void)r; (void)d; (void)s; return STATUS_TIMEOUT; }
NTSTATUS WINAPI NtQueryPerformanceCounter(LARGE_INTEGER *n, LARGE_INTEGER *p) { (void)p; n->QuadPart = 0; return 0; }
NTSTATUS WINAPI NtQuerySystemTime(LARGE_INTEGER *n) { n->QuadPart = test_wall_clock; return 0; }
'''
fixture += legacy_sync_support(source)
fixture += runpy.run_path(str(root / 'horizon-wine/tools/wine_server_context.py'))['generate']()
fixture += 'static unsigned short horizon_process_machine = IMAGE_FILE_MACHINE_I386;\n'
fixture += block(source, 'static int horizon_server_write_status(')
sync = (root / 'dlls/ntdll/unix/sync.c').read_text()
fixture += r'''
static union tid_alert_entry { LONG futex; } alerts[8], *tid_alert_blocks[2]={alerts};
#define alert alerts[6]
#define TID_ALERT_BLOCK_SIZE 8
static struct { TEB *teb; } thread_data;
#define get_thread_data() (&thread_data)
''' + block((root / 'include/wine/server.h').read_text(), 'static inline obj_handle_t wine_server_obj_handle(')
fixture += block(sync, 'static unsigned int handle_to_index(') + r'''
static union tid_alert_entry *get_tid_alert_entry(HANDLE tid) {
    assert(HandleToULong(tid)==target.thread.tid);
    return &alert;
}
static pthread_mutex_t alert_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t alert_changed = PTHREAD_COND_INITIALIZER;
static int sleeping;
static void futex_wake_one(LONG *p) {
    assert(p==&alert.futex);
    pthread_mutex_lock(&alert_mutex);
    pthread_cond_signal(&alert_changed);
    pthread_mutex_unlock(&alert_mutex);
}
static void server_select(void *,unsigned,unsigned,int,void *,void *);
'''
start = sync.index('enum { HORIZON_ALERT_SIGNAL')
fixture += sync[start:sync.index('#endif', start)]
functions = '#define __SWITCH2__ 1\n' + block(source, 'static int horizon_thread_start_context(')
functions += '#undef __SWITCH2__\n' + '\n'.join(block(source, name) for name in (
    'static int horizon_server_handle_init_thread(',
    'static void horizon_server_set_suspend_doorbell_locked('))
functions += '#define __SWITCH2__ 1\n' + '\n'.join(block(source, name) for name in (
    'static int horizon_server_handle_resume_thread(',
    'static int horizon_server_handle_suspend_thread('))
functions += '\n'.join(block(source, name) for name in (
    'static unsigned int horizon_server_wait_thread_context_locked(',
    'static unsigned int horizon_request_live_context_locked(',
    'static int horizon_server_handle_get_thread_context('))
functions += '#undef __SWITCH2__\n' + '\n'.join(block(source, name) for name in (
    'static int horizon_server_handle_set_thread_context(',
    'static int horizon_server_handle_select('))
# Consume the actual server reply with ntdll's converter, including both
# halves of a WoW64 query. Floating-point translation is outside this test.
thread_source = (root / 'dlls/ntdll/unix/thread.c').read_text()
functions += r'''
#define __SWITCH__ 1
#define fpux_to_fpu(a,b) abort()
#define fpu_to_fpux(a,b) abort()
#define xstate_from_server(a,b) abort()
'''
functions += block(thread_source, 'static void exception_request_flags_from_server(')
functions += block(thread_source, 'static NTSTATUS context_from_server(')
functions += '#undef __SWITCH__\n'
tests = r'''
static unsigned interrupts;
void nx_native_worker(unsigned int tid, const char *step, uintptr_t value) {
    assert(tid==target.thread.tid && !value);
    if (!strcmp(step,"FEX suspend interrupt")) ++interrupts;
}
static struct horizon_server_connection control = {0}, client = {1, &target};
static ULONG doorbell;
static CHPE_V2_CPU_AREA_INFO area;
static TEB teb;
static NTSTATUS reply_status(void) { return ((struct reply_header *)replies[0].reply)->error; }
static void *select_thread(void *arg) {
    unsigned count = (uintptr_t)arg & 3;
    struct select_request request = {.__header.reply_size = 4096,
        .timeout = ((uintptr_t)arg & 4) ? 1 : 0};
    struct { char apc[HORIZON_APC_RESULT_SIZE]; struct context_data contexts[2]; } data = {0};
    data.contexts[0].machine = IMAGE_FILE_MACHINE_ARM64;
    data.contexts[0].flags = SERVER_CTX_CONTROL | SERVER_CTX_INTEGER;
    data.contexts[0].flags |= SERVER_CTX_EXEC_SPACE | SERVER_CTX_TLS;
    data.contexts[0].exec_space.space.space = EXEC_SPACE_SYSCALL;
    data.contexts[0].integer.arm64_regs.x19[10] = 0xaabb;
    data.contexts[0].integer.arm64_regs.x19[11] = 0xccdd;
    data.contexts[0].integer.arm64_regs.x0[0] = 0xabab;
    data.contexts[0].tls.arm64_x18 = 0xcc;
    data.contexts[0].ctl.arm64_regs.pc = 0x12345678;
    data.contexts[0].ctl.arm64_regs.sp = 0x87650000;
    data.contexts[1].machine = IMAGE_FILE_MACHINE_I386;
    data.contexts[1].flags = SERVER_CTX_CONTROL;
    data.contexts[1].ctl.i386_regs.eip = 0x12340000;
    assert(!horizon_server_handle_select(&client, (void *)&request, (void *)&data,
                                        HORIZON_APC_RESULT_SIZE + count * sizeof(struct context_data)));
    return NULL;
}
static void server_select(void *op,unsigned size,unsigned flags,int timeout,void *ctx,void *apc) {
    assert(!op && !size && flags==SELECT_INTERRUPTIBLE && !timeout && !ctx && !apc);
    select_thread((void *)1);
    errno=EINTR;
}
static void *syscall_worker(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&wine_nx_suspend_probes,__ATOMIC_ACQUIRE)) usleep(100);
    errno=EBUSY;
    horizon_suspend_checkpoint();
    assert(errno==EBUSY);
    return NULL;
}
static void *alert_worker(void *arg) {
    (void)arg;
    while (!horizon_take_alert(&alert.futex)) {
        pthread_mutex_lock(&alert_mutex);
        ++sleeping;
        pthread_cond_signal(&alert_changed);
        while (!__atomic_load_n(&alert.futex,__ATOMIC_ACQUIRE))
            pthread_cond_wait(&alert_changed,&alert_mutex);
        pthread_mutex_unlock(&alert_mutex);
    }
    return NULL;
}
static void wait_for_sleep(int count) {
    pthread_mutex_lock(&alert_mutex);
    while (sleeping<count) pthread_cond_wait(&alert_changed,&alert_mutex);
    pthread_mutex_unlock(&alert_mutex);
}
static void suspend(void) {
    struct suspend_thread_request request = {.handle = 1};
    assert(!horizon_server_handle_suspend_thread(&control, (void *)&request) && !reply_status());
}
static void resume(void) {
    struct resume_thread_request request = {.handle = 1};
    assert(!horizon_server_handle_resume_thread(&control, (void *)&request) && !reply_status());
}
int main(void) {
    pthread_t thread;
    struct get_thread_context_request get = {.__header.reply_size=2*sizeof(struct context_data), .handle = 1, .machine = IMAGE_FILE_MACHINE_ARM64,
                                                    .flags = SERVER_CTX_CONTROL};
    struct set_thread_context_request set = {.handle = 1};
    struct context_data update = {.machine = IMAGE_FILE_MACHINE_ARM64, .flags = SERVER_CTX_CONTROL};
    struct context_data *returned;
    struct init_thread_request init = {.wait_fd=-1, .teb=(uintptr_t)&teb, .entry=0x1234, .unix_tid=44};
    main_image_info.Machine = IMAGE_FILE_MACHINE_I386;
    client.reply_fd = client.wait_fd = -1;
    target.thread.suspend = 1;
    assert(!horizon_server_handle_init_thread(&client,(void *)&init));
    assert(((struct init_thread_reply *)replies[1].reply)->suspend);
    assert(target.thread.started && target.thread.entry==init.entry && target.thread.suspend==1);
    target.thread.suspend = 0;
    target.refs = 1;
    target.thread.teb = (uintptr_t)&teb;
    teb.ChpeV2CpuAreaInfo = &area;
    area.SuspendDoorbell = &doorbell;
    /* A suspended address waiter must answer GetContextThread, remain
     * parked until final resume, then keep waiting for a real alert. */
    target.thread.tid = 28;
    assert(!pthread_create(&thread,NULL,alert_worker,NULL));
    wait_for_sleep(1);
    /* A live read wakes an address wait temporarily. No synthetic alert,
     * register writeback or public suspend count may escape to the caller. */
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get) && !reply_status());
    returned = (void *)replies[0].data;
    assert(returned->ctl.arm64_regs.pc==0x12345678);
    wait_for_sleep(2);
    assert(!target.thread_context_valid && !target.context_readers && !target.thread.suspend);
    assert(!doorbell && !alert.futex && !replies[1].size && target.refs==1);
    suspend(); suspend();
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get) && !reply_status());
    returned = (void *)replies[0].data;
    assert(returned->ctl.arm64_regs.pc==0x12345678);
    resume();
    assert(target.thread_context_valid && doorbell);
    resume();
    wait_for_sleep(3);
    assert(!target.thread_context_valid && !doorbell);
    /* ARM64EC can stop a waiting target without an exception in FEX. */
    main_image_info.Machine=IMAGE_FILE_MACHINE_AMD64;
    suspend(); suspend();
    assert(target.thread_context_valid && !doorbell && target.refs==1);
    assert(wine_nx_suspend_safe==1 && !wine_nx_suspend_fallback);
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get) && !reply_status());
    resume();
    assert(target.thread_context_valid && !doorbell);
    resume();
    wait_for_sleep(4);
    assert(!target.thread_context_valid && !doorbell && !replies[1].size);
    __atomic_fetch_or(&alert.futex,HORIZON_ALERT_SIGNAL,__ATOMIC_SEQ_CST);
    futex_wake_one(&alert.futex);
    assert(!pthread_join(thread,NULL) && !alert.futex);
    /* A busy worker returns from a syscall after the old deadline. Only
     * the requested worker may stop and a real address alert must survive. */
    thread_data.teb=&teb;
    teb.Tib.StackBase=(void *)~(ULONG_PTR)0;
    alert.futex=HORIZON_ALERT_SUSPEND;
    teb.ClientId.UniqueThread=ULongToHandle(24);
    horizon_suspend_checkpoint();
    teb.ClientId.UniqueThread=ULongToHandle(36);
    horizon_suspend_checkpoint();
    teb.ClientId.UniqueThread=ULongToHandle(target.thread.tid);
    area.InSimulation=1;
    horizon_suspend_checkpoint();
    area.InSimulation=0;
    area.InSyscallCallback=1;
    horizon_suspend_checkpoint();
    area.InSyscallCallback=0;
    teb.WowTebOffset=0x2000;
    horizon_suspend_checkpoint();
    teb.WowTebOffset=0;
    alert.futex=HORIZON_ALERT_SIGNAL;
    horizon_suspend_checkpoint();
    assert(!wine_nx_suspend_boundary && !wine_nx_suspend_probes && !wine_nx_suspend_late);
    delayed_peer=1;
    assert(!pthread_create(&thread,NULL,syscall_worker,NULL));
    suspend();
    assert(target.thread_context_valid && !doorbell && !wine_nx_suspend_probes);
    assert(wine_nx_suspend_boundary==1 && wine_nx_suspend_safe==2 && wine_nx_suspend_late==1);
    resume();
    assert(!pthread_join(thread,NULL) && alert.futex==HORIZON_ALERT_SIGNAL && !interrupts);
    assert(horizon_take_alert(&alert.futex)==1 && !alert.futex);
    /* A peer executing translated code still gets a bounded interrupt.
     * A racing final resume must prevent a stale interrupt. */
    expire_grace=1;
    suspend();
    assert(doorbell && wine_nx_suspend_fallback==1 && target.refs==1);
    assert(interrupts==1 && !wine_nx_suspend_probes);
    resume();
    assert(!doorbell && !alert.futex);
    expire_grace=0; resume_during_grace=1;
    suspend();
    assert(!doorbell && wine_nx_suspend_fallback==1 && target.refs==1);
    assert(interrupts==1 && !wine_nx_suspend_probes);
    resume_during_grace=0;
    horizon_suspend_alert_wait(target.thread.tid,0);
    main_image_info.Machine=IMAGE_FILE_MACHINE_I386;
    for (unsigned count = 0; count <= 2; ++count) {
        suspend(); suspend();
        assert(doorbell == 1 && !target.thread_context_valid);
        assert(!pthread_create(&thread, NULL, select_thread, (void *)(uintptr_t)count));
        pthread_mutex_lock(&horizon_server_objects_mutex);
        while (!target.thread_context_valid) pthread_cond_wait(&changed, &horizon_server_objects_mutex);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(!horizon_server_handle_get_thread_context(&control, (void *)&get));
        assert(reply_status() == (count ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED));
        if (count) {
            returned = (void *)replies[0].data;
            assert(returned->ctl.arm64_regs.pc == 0x12345678);
            assert(returned->flags == SERVER_CTX_CONTROL);
            assert(!returned->integer.arm64_regs.x0[0] && returned->integer.arm64_regs.x19[10] == 0xaabb);
            assert(returned->integer.arm64_regs.x19[11] == 0xccdd && !returned->tls.arm64_x18);
            update.integer.arm64_regs.x19[10] = 0x11;
            update.integer.arm64_regs.x19[11] = 0x22;
            update.ctl.arm64_regs.pc = 0x22222222;
            assert(!horizon_server_handle_set_thread_context(&control, (void *)&set, (void *)&update, sizeof(update)));
            assert(!reply_status());
            if (count == 2) {
                struct context_data pair[2] = {update, {.machine = IMAGE_FILE_MACHINE_I386,
                                                     .flags = SERVER_CTX_CONTROL | SERVER_CTX_EXEC_SPACE}};
                get.machine = IMAGE_FILE_MACHINE_I386;
                assert(!horizon_server_handle_get_thread_context(&control, (void *)&get) && !reply_status());
                returned = (void *)replies[0].data;
                assert(returned->machine == IMAGE_FILE_MACHINE_I386 &&
                       returned->ctl.i386_regs.eip == 0x12340000 && returned->flags == SERVER_CTX_CONTROL);
                get.flags |= SERVER_CTX_EXEC_SPACE;
                get.native_flags = SERVER_CTX_EXEC_SPACE;
                assert(!horizon_server_handle_get_thread_context(&control, (void *)&get) && !reply_status());
                assert(replies[0].size == 2*sizeof(*returned));
                assert(returned[0].machine == IMAGE_FILE_MACHINE_ARM64 && returned[0].flags == SERVER_CTX_EXEC_SPACE);
                assert(returned[0].exec_space.space.space == EXEC_SPACE_SYSCALL && !returned[0].ctl.arm64_regs.pc);
                assert(returned[1].machine == IMAGE_FILE_MACHINE_I386 && returned[1].flags == SERVER_CTX_CONTROL);
                assert(returned[1].ctl.i386_regs.eip == 0x12340000);
                I386_CONTEXT wow = {.ContextFlags = CONTEXT_I386_CONTROL | CONTEXT_EXCEPTION_REQUEST |
                                                  CONTEXT_EXCEPTION_ACTIVE, .Eax = 0xfeed};
                assert(!context_from_server(&wow, returned, IMAGE_FILE_MACHINE_I386));
                assert(!context_from_server(&wow, returned + 1, IMAGE_FILE_MACHINE_I386));
                assert(wow.Eip == 0x12340000 && wow.Eax == 0xfeed);
                assert((wow.ContextFlags & (CONTEXT_EXCEPTION_ACTIVE | CONTEXT_EXCEPTION_REPORTING |
                         CONTEXT_SERVICE_ACTIVE)) == (CONTEXT_EXCEPTION_REPORTING | CONTEXT_SERVICE_ACTIVE));
                pair[1].ctl.i386_regs.eip = 0x33330000;
                pair[0].ctl.arm64_regs.pc = 0xdead;
                pair[0].flags |= SERVER_CTX_EXEC_SPACE;
                pair[1].machine = IMAGE_FILE_MACHINE_AMD64;
                assert(!horizon_server_handle_set_thread_context(&control,(void *)&set,(void *)pair,sizeof(pair)));
                assert(reply_status()==STATUS_INVALID_PARAMETER && target.thread_contexts[0].ctl.arm64_regs.pc==0x22222222);
                pair[1].machine = IMAGE_FILE_MACHINE_I386;
                assert(!horizon_server_handle_set_thread_context(&control,(void *)&set,(void *)pair,sizeof(pair)));
                assert(!reply_status() && target.thread_contexts[0].exec_space.space.space==EXEC_SPACE_SYSCALL);
                assert(!(target.thread_contexts[1].flags & SERVER_CTX_EXEC_SPACE));
                get.flags = SERVER_CTX_CONTROL;
                get.native_flags = 0;
                get.machine = IMAGE_FILE_MACHINE_ARM64;
            }
        }
        resume();
        assert(target.thread.suspend == 1 && doorbell && target.thread_context_valid);
        resume();
        assert(!doorbell && !pthread_join(thread, NULL));
        assert(!target.thread_contexts && !target.thread_context_valid && !target.thread_context_count);
        if (count) {
            assert(replies[1].size == HORIZON_APC_CALL_SIZE + count * sizeof(struct context_data));
            returned = (void *)(replies[1].data + HORIZON_APC_CALL_SIZE);
            assert(returned->ctl.arm64_regs.pc == 0x22222222);
            assert(returned->integer.arm64_regs.x0[0] == 0xabab);
            assert(returned->integer.arm64_regs.x19[10] == 0x11 && returned->integer.arm64_regs.x19[11] == 0x22);
            if (count == 2) assert(returned[1].ctl.i386_regs.eip == 0x33330000);
        }
    }
    /* Resume must not turn an ordinary timed wait into a successful signal. */
    get.__header.reply_size = sizeof(struct context_data);
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_INVALID_PARAMETER && !replies[0].size);
    get.__header.reply_size *= 2;
    test_wall_clock=2;suspend();
    assert(!pthread_create(&thread,NULL,select_thread,(void *)(uintptr_t)6));
    pthread_mutex_lock(&horizon_server_objects_mutex);
    while (!target.thread_context_valid) pthread_cond_wait(&changed,&horizon_server_objects_mutex);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    resume();assert(!pthread_join(thread,NULL));
    assert(((struct reply_header *)replies[1].reply)->error==STATUS_TIMEOUT);
    assert(!replies[1].size); /* no register writeback after a read-only stop */
    /* Suspension snapshots must not replace a queued system APC payload. */
    suspend();
    assert(!pthread_create(&thread,NULL,select_thread,(void *)(uintptr_t)6));
    pthread_mutex_lock(&horizon_server_objects_mutex);
    while (!target.thread_context_valid) pthread_cond_wait(&changed,&horizon_server_objects_mutex);
    target.thread_contexts[0].ctl.arm64_regs.pc=0x456789ab;
    system_apc_ready=1;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    resume();assert(!pthread_join(thread,NULL));
    assert(((struct reply_header *)replies[1].reply)->error==STATUS_KERNEL_APC);
    assert(*(unsigned *)replies[1].data==HORIZON_APC_ASYNC_IO);
    assert(replies[1].size==HORIZON_APC_CALL_SIZE+2*sizeof(struct context_data));
    returned=(void *)(replies[1].data+HORIZON_APC_CALL_SIZE);
    assert(returned->ctl.arm64_regs.pc==0x456789ab);
    test_wall_clock=0;
    /* Requesting a snapshot before guest initialization or for the wrong
     * architecture reports an explicit failure, never caller registers. */
    target.thread.suspend=1;target.thread.started=0;
    target.thread.is_system=1;
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_NOT_SUPPORTED && !replies[0].size && target.refs==1);
    target.thread.is_system=0;
    capture_never_ready=1;
    fake_tick=0;
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_NOT_SUPPORTED && fake_tick>=20000000ULL);
    target.thread.started=1;
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_NOT_SUPPORTED && !replies[0].size && target.refs==1);
    assert(!horizon_server_handle_set_thread_context(&control,(void *)&set,(void *)&update,sizeof(update)));
    assert(reply_status()==STATUS_NOT_SUPPORTED && target.refs==1);
    capture_never_ready=0;close_during_capture=1;
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_ACCESS_DENIED && !replies[0].size && freed==1);
    close_during_capture=0;target.refs=1;target.thread.terminated=0;target.thread.suspend=0;
    capture_never_ready=1;
    assert(!horizon_server_handle_get_thread_context(&control,(void *)&get));
    assert(reply_status()==STATUS_NOT_SUPPORTED && !replies[0].size);
    assert(!target.context_readers && !target.thread.suspend && !doorbell && !alert.futex && target.refs==1);
    capture_never_ready=0;
    suspend(); resume();
    select_thread((void *)1);
    assert(!target.thread_contexts && !target.thread_context_valid);
    puts("Horizon suspend: safe-point contexts, nested suspend/resume and unavailable contexts passed");
}
'''

server = (root / 'dlls/ntdll/unix/server.c').read_text()
continuation = block(server, 'NTSTATUS WINAPI NtContinueEx(')
guard = continuation[continuation.index('#ifdef __SWITCH__'):continuation.index('#endif') + len('#endif')]
resume_test = r'''
#include <assert.h>
#include <stdarg.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#define __SWITCH__
/* This fixture runs on x86-64 but exercises the ARM64 continuation guard. */
#define CONTEXT ARM64_NT_CONTEXT
static TEB teb;
#undef NtCurrentTeb
#define NtCurrentTeb() (&teb)
static int horizon_suspend_pending, waits;
static ULONG bell;
static int has_guest, marks;
void nx_crash_wow64_suspend(int resumed);
static BOOL is_arm64ec(void) { return !teb.WowTebOffset; }
static void *get_wow_context(CONTEXT *context) {
    return has_guest ? context : NULL;
}
static void wait_suspend(CONTEXT *context) {
    assert(!horizon_suspend_pending);
    assert(context->Pc == 0x12345678);
    context->Pc = 0x22345678;
    waits++;
}
static void resume_context(CONTEXT *context) {
''' + guard + r'''
}
void nx_crash_wow64_suspend(int resumed) {
    assert(marks == resumed && waits == 1 + resumed);
    marks++;
}
int main(void) {
    CHPE_V2_CPU_AREA_INFO area = {0};
    CONTEXT context = {.ContextFlags = CONTEXT_ARM64_FULL, .Pc = 0x12345678};
    teb.ChpeV2CpuAreaInfo = &area;
    resume_context(&context);
    assert(!waits);
    horizon_suspend_pending = 1;
    area.InSimulation = 1;
    resume_context(&context);
    assert(!waits && horizon_suspend_pending);
    area.InSimulation = 0;
    area.InSyscallCallback = 1;
    resume_context(&context);
    assert(!waits && horizon_suspend_pending);
    area.InSyscallCallback = 0;
    resume_context(&context);
    assert(waits == 1 && !horizon_suspend_pending && context.Pc == 0x22345678);
    resume_context(&context);
    assert(waits == 1);
    /* WoW64 can reach NtContinue on a syscall without a prior trap.
     * Only the server's final resume may consume the live request. */
    context.Pc = 0x12345678;
    teb.WowTebOffset = 0x2000;
    area.SuspendDoorbell = &bell;
    bell = 1;
    resume_context(&context);
    has_guest = 1;
    area.InSimulation = 1;
    resume_context(&context);
    area.InSimulation = 0;
    area.InSyscallCallback = 1;
    resume_context(&context);
    area.InSyscallCallback = 0;
    context.ContextFlags = CONTEXT_ARM64_CONTROL;
    resume_context(&context);
    context.ContextFlags = CONTEXT_ARM64_FULL;
    assert(waits == 1 && bell);
    resume_context(&context);
    assert(waits == 2 && bell && context.Pc == 0x22345678);
    bell = 0;
    resume_context(&context);
    teb.ChpeV2CpuAreaInfo = NULL;
    resume_context(&context);
    assert(waits == 2 && marks == 2);
}
'''

profile = (root / 'horizon-wine/source/thread_profile.c').read_text()
report_test = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#define NX_PROF_MAX_THREADS 2
#define NX_PROF_DEPTH 8
#define NX_PROF_LINE 1000
#define R_FAILED(rc) ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)
typedef unsigned Handle;
typedef int Result;
typedef struct { struct { uint64_t x; } pc; uint64_t sp, lr; } ThreadContext;
enum { ThreadActivity_Paused, ThreadActivity_Runnable };
static struct { Handle handle; unsigned tid; char kind; } registry[] = {{1, 4, 'w'}, {2, 8, 's'}};
static pthread_mutex_t profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned names, logs, paused, passive;
static int failure;
/* With snapshots off nothing is paused: only the waits the threads noted themselves are told. */
static int wine_nx_stall_snapshots_enabled = 1;
static void wine_nx_pending_wait_report(void) { assert(!paused); passive++; }
static Handle threadGetCurHandle(void) { return 99; }
static unsigned wine_nx_threads_other(void) { return 2; }
static Result svcSetThreadActivity(Handle handle, int activity) {
    (void)handle;
    if (activity == ThreadActivity_Paused) {
        if (failure == 1) return 1;
        assert(!paused); paused = 1;
    } else { assert(paused); paused = 0; }
    return 0;
}
static Result svcGetThreadContext3(ThreadContext *ctx, Handle handle) {
    (void)handle;
    assert(paused); *ctx = (ThreadContext){{0x12340000}, 0x20000, 0x12340000};
    return failure == 2;
}
static void svcSleepThread(unsigned long ns) { (void)ns; }
static unsigned walk_callers(const ThreadContext *ctx, uint64_t *callers) {
    assert(paused); callers[0] = ctx->lr; return 1;
}
static void name_address(uint64_t address, char *buf, size_t size) {
    assert(!paused && !pthread_mutex_trylock(&profile_mutex));
    pthread_mutex_unlock(&profile_mutex);
    snprintf(buf, size, "%lx", (unsigned long)address); names++;
}
static int appendf(char *line, int len, const char *fmt, ...) { (void)line; (void)fmt; return len; }
static void wine_nx_runtime_trace(const char *line) {
    (void)line;
    assert(!paused && !pthread_mutex_trylock(&profile_mutex));
    pthread_mutex_unlock(&profile_mutex); logs++;
}
''' + block(profile, 'void wine_nx_threads_report_stalled(') + r'''
int main(void) {
    for (failure = 0; failure < 3; ++failure) {
        wine_nx_threads_report_stalled();
        assert(!paused && !pthread_mutex_trylock(&profile_mutex));
        pthread_mutex_unlock(&profile_mutex);
    }
    assert(names == 4 && logs == 5 && !passive);
    wine_nx_stall_snapshots_enabled = 0;
    failure = 0;
    wine_nx_threads_report_stalled();
    assert(names == 4 && logs == 6 && passive == 1 && !paused);
}
'''

with tempfile.TemporaryDirectory(prefix='wine-nx-suspend-') as directory:
    path = Path(directory)
    (path / 'test.c').write_text(fixture + functions + tests)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', '/usr/bin/clang'), '-std=gnu11', '-g', '-O1',
                    '-fms-extensions', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                    '-fsanitize=address,undefined', *([] if sys.platform == 'darwin' else ['-no-pie']), '-fno-sanitize-recover=all', '-pthread', '-D__WINESRC__', '-D_WIN64',
                    '-I' + str(root / 'include'), '-I' + str(root / 'dlls/ntdll/unix'),
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True, timeout=30)
    for name, text in (('continue', resume_test), ('report', report_test)):
        (path / f'{name}.c').write_text(text)
        subprocess.run([os.environ.get('WINE_NX_HOST_CC', '/usr/bin/clang'), '-std=gnu11', '-g', '-O1',
                        '-fms-extensions', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', *([] if sys.platform == 'darwin' else ['-no-pie']), '-fno-sanitize-recover=all', '-pthread',
                        '-D__WINESRC__', '-D_WIN64', '-I' + str(root / 'include'),
                        str(path / f'{name}.c'), '-o', str(path / name)], check=True)
        subprocess.run([str(path / name)], check=True, timeout=30)
    print('FEX continuation and stall diagnostic lock boundaries passed')

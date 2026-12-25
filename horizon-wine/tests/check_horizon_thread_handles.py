#!/usr/bin/env python3
"""Exercise the Horizon request handlers used by FEX context initialization."""
from pathlib import Path
import os
from wine_handle_fixture import object_header, table
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(text, signature):
    start = text.index(signature)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


definitions = '\n'.join(re.findall(r'^#define HORIZON_(?:STATUS_|CURRENT_|PROCESS_)\w* .*', source, re.M))
structures = block(source, 'struct horizon_server_handle_entry\n') + ';'
fixture = r'''
#include <assert.h>
#define horizon_ref_count(o) ((o)->refs)
#define horizon_handle_count(o) ((o)->linked_handles)
#define grab_object(o) (++(o)->refs)
#define release_object(o) do { assert((o)->refs > 1); --(o)->refs; } while (0)
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "winternl.h"
#include "wine/server.h"
#include "horizon_threads.h"
#include "horizon_wow64.h"
#undef TRACE
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
''' + definitions + '\n' + block(source, 'enum horizon_server_object_type\n') + ';\n' + r'''
''' + object_header + r'''
#define HORIZON_PROCESS_REQUESTS
struct horizon_server_object {
    struct object wine;
    struct process *process;
    unsigned refs, id, mapping_access, file_access, linked_handles;
    int type, file_fd, file_peer_fd, completion_closed;
    struct horizon_server_object *thread_next;
    struct horizon_thread_state thread;
};
''' + structures + r'''
struct horizon_server_connection { int reply_fd; unsigned pid; struct horizon_server_object *thread; };
static struct horizon_server_connection connection, *horizon_server_current = &connection;
static struct horizon_server_object *horizon_server_threads;
static unsigned horizon_server_running_threads = 1;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_object *horizon_new_object(int type) {
    struct horizon_server_object *o = calloc(1,sizeof(*o));
    if (o) { o->refs=1; o->type=type; }
    return o;
}
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static ULONG_PTR horizon_get_system_affinity_mask(void) { return 7; }
static union generic_reply wire_reply;
static struct pe_image_info wire_image;
static int horizon_server_write_reply(int fd, const void *data, size_t size, const void *extra, size_t extra_size) {
    assert(fd == 0 && size <= sizeof(wire_reply) && extra_size <= sizeof(wire_image));
    if (extra_size) memcpy(&wire_image,extra,extra_size);
    memset(&wire_reply, 0, sizeof(wire_reply));
    memcpy(&wire_reply, data, size);
    return 0;
}
static int horizon_server_write_status(int fd, unsigned status) {
    struct reply_header reply = {status, 0};
    return horizon_server_write_reply(fd, &reply, sizeof(reply), NULL, 0);
}
static pthread_mutex_t fd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static void server_enter_uninterrupted_section(pthread_mutex_t *mutex, sigset_t *signals) {
    (void)signals; pthread_mutex_lock(mutex);
}
static void server_leave_uninterrupted_section(pthread_mutex_t *mutex, sigset_t *signals) {
    (void)signals; pthread_mutex_unlock(mutex);
}
static int remove_fd_from_cache(HANDLE handle) { assert(handle); return -1; }
static void close_inproc_sync(HANDLE handle) { assert(handle); }
static unsigned server_queue_process_apc(HANDLE handle, const union apc_call *call, union apc_result *result) {
    (void)handle; (void)call; (void)result; assert(0); return STATUS_NOT_IMPLEMENTED;
}
'''
fixture += table('/* payload lifetime belongs to the thread fixture */')
helpers = block(source, 'static unsigned int horizon_token_map_access(') + '\n' + '\n'.join(block(source, name) for name in (
    'static unsigned int horizon_link_read_access(',
    'static struct horizon_server_handle_entry *horizon_server_find_handle_locked(',
    'static int horizon_server_link_handle_locked(',
    'static void horizon_server_unlink_handle_locked(',
    'static struct horizon_server_handle_entry *horizon_server_create_handle_for_object_locked(',
    'static struct horizon_server_handle_entry *horizon_server_create_handle_locked(',
    'static unsigned int horizon_server_find_typed_object_locked(',
    'static struct horizon_server_object *horizon_server_get_thread_locked(',
    'static unsigned int horizon_process_map_access(',
    'static unsigned int horizon_check_process_access(',
    'static unsigned int horizon_check_process_query(',
    'unsigned int horizon_query_process_affinity(',
    'unsigned int horizon_process_snapshot(',
    'static unsigned int horizon_mapped_access(',
    'static unsigned int horizon_reported_access(',
    'static unsigned int horizon_server_duplicate_object_handle_locked(',
    'static int horizon_server_handle_set_handle_info(',
    'static struct horizon_server_object *horizon_server_find_handle_object_locked(',
    'static unsigned int horizon_server_compare_object_handles(',
    'static int horizon_server_handle_dup_handle(',
    'static int horizon_server_handle_compare_objects(',
    'static int horizon_server_handle_get_object_info(',
    'static int horizon_server_handle_open_thread(',
    'static int horizon_server_handle_open_process(',
    'static int horizon_server_handle_get_thread_info(',
    'static int horizon_server_handle_get_next_thread('))
fixture += r'''
static struct horizon_server_handle_entry *horizon_server_find_handle_locked(unsigned);
static struct horizon_server_handle_entry *horizon_server_create_handle_for_object_locked(struct horizon_server_object *);
#include "horizon_process_identity.h"
static void horizon_server_unlink_handle_locked(struct horizon_server_handle_entry *);
static unsigned int horizon_server_close_object_handle_locked(unsigned handle) {
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked(handle);
    if (!entry) return STATUS_INVALID_HANDLE;
    if (horizon_handle_flags_locked(handle,0,0) & HANDLE_FLAG_PROTECT_FROM_CLOSE)
        return STATUS_HANDLE_NOT_CLOSABLE;
    horizon_server_unlink_handle_locked(entry);
    free(entry);
    return 0;
}
'''
dispatch = r'''
unsigned int CDECL wine_server_call(void *ptr) {
    struct __server_request_info *req = ptr;
    const unsigned char *message = (const void *)&req->u.req;
    struct horizon_server_connection *connection = horizon_server_current;
    int status;
    switch (req->u.req.request_header.req) {
'''
for name in ('SET_HANDLE_INFO', 'DUP_HANDLE', 'COMPARE_OBJECTS', 'GET_OBJECT_INFO', 'OPEN_THREAD', 'GET_NEXT_THREAD', 'GET_PROCESS_INFO'):
    dispatch += re.search(r'        case REQ_' + name.lower() + r':\n.*?            break;', source, re.S)[0]
dispatch += r'''
    default: assert(0); return STATUS_NOT_IMPLEMENTED;
    }
    assert(!status);
    req->u.reply = wire_reply;
    return req->u.reply.reply_header.error;
}
'''
file_source = (root / 'dlls/ntdll/unix/file.c').read_text()
query = block(file_source, 'NTSTATUS WINAPI NtQueryObject(')
flags_query = query[query.index('    case ObjectHandleFlagInformation:'):]
query = query[:query.index('    case ObjectNameInformation:')] + flags_query[:flags_query.index('    default:')] + r'''
    default: return STATUS_NOT_IMPLEMENTED;
    }
    return status;
}
'''
query += block(file_source, 'NTSTATUS WINAPI NtSetInformationObject(')
server = (root / 'dlls/ntdll/unix/server.c').read_text()
ntcalls = '\n'.join(block(server, 'NTSTATUS WINAPI ' + name + '(') for name in ('NtDuplicateObject', 'NtCompareObjects'))
ntcalls += '\n' + block((root / 'dlls/ntdll/unix/thread.c').read_text(), 'NTSTATUS WINAPI NtGetNextThread(')
process = (root / 'dlls/ntdll/unix/process.c').read_text()
start = process.index('    case ProcessBasicInformation:')
history_start = process.index('static __thread struct', process.index('/* Correlate a failed OpenProcess'))
ntcalls += '\n' + process[history_start:process.index('} nx_process_history;', history_start)+len('} nx_process_history;')]
basic = process[start:process.index('        break;\n', process.index('len = sizeof(PROCESS_BASIC_INFORMATION);', start))] + '        break;\n'
affinity = process[process.index('    case ProcessAffinityMask:'):process.index('    case ProcessSessionInformation:')]
ntcalls += '\n' + block((root / 'dlls/ntdll/unix/unix_private.h').read_text(), 'static inline BOOL is_machine_64bit(')
ntcalls += r'''
#define __SWITCH__
#define __SWITCH2__
static TEB teb;
static PEB *peb;
#define NtCurrentTeb() (&teb)
#define is_old_wow64() 0
#define get_system_affinity_mask horizon_get_system_affinity_mask
NTSTATUS WINAPI NtQueryInformationProcess(HANDLE handle, PROCESSINFOCLASS class, void *info,
                                         ULONG size, ULONG *ret_len) {
    ULONG len = 0;
    NTSTATUS ret = 0;
    switch (class) {
''' + basic + affinity + r'''
    default: return STATUS_INVALID_INFO_CLASS;
    }
    if (ret_len) *ret_len = len;
    return ret;
}
#undef __SWITCH__
#undef __SWITCH2__
#undef get_system_affinity_mask
'''
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
contexts = '\n'.join(block(signal, name) for name in (
    'static NTSTATUS check_thread_context_access(',
    'NTSTATUS set_thread_wow64_context(', 'NTSTATUS get_thread_wow64_context('))
private = (root / 'dlls/ntdll/unix/unix_private.h').read_text()
contexts = block(private, 'static inline void set_context_exception_reporting_flags(') + '\n#define __SWITCH__\n' + contexts + '\n#undef __SWITCH__\n'
context_fixture = r'''
static WOW64_CPURESERVED cpu = {0, IMAGE_FILE_MACHINE_I386};
static I386_CONTEXT saved;
struct thread_data { TEB *teb; };
static struct thread_data thread_data = { &teb };
static struct thread_data *get_thread_data(void) { return &thread_data; }
static void *get_cpu_area(struct thread_data *data, USHORT machine) {
    assert(data == &thread_data && machine == IMAGE_FILE_MACHINE_I386); return &saved;
}
/* Remote snapshots are covered by check_wow64_thread_context.py. This fixture
 * exercises the real access and alias paths with no remote backend attached. */
#define horizon_trace(...) ((void)0)
static NTSTATUS get_thread_context(HANDLE handle, void *ctx, BOOL *self, USHORT machine) {
    (void)handle; (void)ctx; (void)self; (void)machine; return STATUS_NOT_IMPLEMENTED;
}
static NTSTATUS set_thread_context(HANDLE handle, const void *ctx, BOOL *self, USHORT machine) {
    (void)handle; (void)ctx; (void)self; (void)machine; return STATUS_NOT_IMPLEMENTED;
}
'''
tls_fixture = r'''
static unsigned tls_query_errors;
#define ERR(...) (++tls_query_errors)
#define GetProcessHeap() ((HANDLE)1)
static IMAGE_TLS_DIRECTORY test_tls_dir, *tls_dirs;
static UINT tls_module_count;
PVOID WINAPI RtlImageDirectoryEntryToData(HMODULE module, BOOL image, USHORT directory, ULONG *size) {
    (void)module; assert(image && directory == IMAGE_DIRECTORY_ENTRY_TLS);
    *size = sizeof(test_tls_dir); return &test_tls_dir;
}
PVOID WINAPI RtlAllocateHeap(HANDLE heap, ULONG flags, SIZE_T size) {
    assert(heap == GetProcessHeap()); return flags & HEAP_ZERO_MEMORY ? calloc(1, size) : malloc(size);
}
PVOID WINAPI RtlReAllocateHeap(HANDLE heap, ULONG flags, PVOID ptr, SIZE_T size) {
    void *result;
    assert(heap == GetProcessHeap() && flags == HEAP_ZERO_MEMORY);
    result = realloc(ptr, size);
    assert(result && size == tls_module_count * 2 * sizeof(*tls_dirs));
    memset((char *)result + size / 2, 0, size / 2);
    return result;
}
BOOLEAN WINAPI RtlFreeHeap(HANDLE heap, ULONG flags, PVOID ptr) {
    assert(heap == GetProcessHeap() && !flags); free(ptr); return TRUE;
}
NTSTATUS WINAPI NtClose(HANDLE handle) {
    return horizon_server_close_object_handle_locked(wine_server_obj_handle(handle));
}
NTSTATUS WINAPI NtQueryInformationThread(HANDLE handle, THREADINFOCLASS info_class, void *data, ULONG size, ULONG *ret_len) {
    struct get_thread_info_request request = {0};
    THREAD_BASIC_INFORMATION *info = data;
    assert(info_class == ThreadBasicInformation && size == sizeof(*info) && !ret_len);
    request.handle = wine_server_obj_handle(handle);
    assert(!horizon_server_handle_get_thread_info(&connection, (const void *)&request));
    if (wire_reply.reply_header.error) return wire_reply.reply_header.error;
    memset(info, 0, size);
    info->TebBaseAddress = wine_server_get_ptr(wire_reply.get_thread_info_reply.teb);
    info->ClientId.UniqueThread = ULongToHandle(wire_reply.get_thread_info_reply.tid);
    return 0;
}
'''
tls_fixture += block((root / 'dlls/ntdll/loader.c').read_text(), 'static BOOL alloc_tls_slot(')

# Run Wine's same-process duplication and flags cases through kernelbase,
# ntdll and server dispatch. Only replace file creation with the fixture.
kernelbase = (root / 'dlls/kernelbase/process.c').read_text()
duplicate = block((root / 'dlls/kernel32/tests/process.c').read_text(), 'static void test_DuplicateHandle(void)')
transfer = duplicate[duplicate.index('    r = DuplicateHandle(GetCurrentProcess(), f,'):duplicate.index('    DeleteFileA(file_name);')]
attrs = duplicate[duplicate.index('    ok(f != INVALID_HANDLE_VALUE, "Failed to open NUL'):duplicate.index('    r = DuplicateHandle(GetCurrentProcess(), GetCurrentProcess()', duplicate.index('/* Test DUPLICATE_SAME_ATTRIBUTES */'))]
assert transfer.count('ok(') >= 12 and attrs.count('ok(') >= 10
flag_tests = r'''
#define set_ntstatus(status) ((status) == STATUS_SUCCESS)
#define GetCurrentProcess() NtCurrentProcess()
#define CloseHandle(h) assert(!NtClose(h))
#define ok(test,...) do { assert(test); checks++; } while(0)
'''
flag_tests += '\n'.join(block(kernelbase, 'BOOL WINAPI DECLSPEC_HOTPATCH ' + name + '(')
                       for name in ('DuplicateHandle', 'GetHandleInformation', 'SetHandleInformation'))
flag_tests += r'''
static void test_wine_duplication(void) {
    struct horizon_server_object file = {.refs = 1, .type = HORIZON_SERVER_OBJECT_FILE};
    struct horizon_server_handle_entry *entry = horizon_server_create_handle_for_object_locked(&file);
    HANDLE f = wine_server_ptr_handle(entry->handle), fmin, out;
    DWORD info;
    BOOL r;
    unsigned checks = 0;
    horizon_inherit_handle_locked(entry->handle, OBJ_INHERIT);
    assert(GetHandleInformation(f, &info) && info == HANDLE_FLAG_INHERIT);
    assert(SetHandleInformation(f, HANDLE_FLAG_INHERIT, 0));
    assert(!GetHandleInformation((HANDLE)(uintptr_t)0x103, &info));
    assert(GetHandleInformation(NtCurrentProcess(), &info) && !info);
    assert(!SetHandleInformation(NtCurrentProcess(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
''' + transfer + r'''
    assert(file.refs == 1 && !file.linked_handles);
    entry = horizon_server_create_handle_for_object_locked(&file);
    f = wine_server_ptr_handle(entry->handle);
''' + attrs + r'''
    assert(file.refs == 1 && !file.linked_handles);
    printf("Wine kernel32/test_DuplicateHandle passed %u checks\n", checks);
}
#undef ok
#undef CloseHandle
#undef GetCurrentProcess
#undef set_ntstatus
'''
tests = r'''
static void test_process_snapshot(void) {
    struct horizon_server_object threads[5] = {0};
    struct horizon_server_object *saved = horizon_server_threads;
    WCHAR name[] = {'a','.','e','x','e',0};
    ULONG basic, extended, needed;
    SYSTEM_PROCESS_INFORMATION *p;
    SYSTEM_EXTENDED_THREAD_INFORMATION *ext;
    for (unsigned i=0; i<5; ++i) {
        horizon_thread_init(&threads[i].thread,4*(i+1),42,7,100+i);
        threads[i].thread_next=i ? &threads[i-1] : NULL;
    }
    threads[1].thread.teb=0x4560;
    threads[1].thread.entry=0x7890;
    threads[2].thread.terminated=1;
    threads[3].thread.is_system=1;
    threads[4].thread.pid=99;
    horizon_server_threads=&threads[4];
    assert(horizon_process_snapshot(42,name,5,FALSE,NULL,0,&basic)==HORIZON_STATUS_INFO_LENGTH_MISMATCH);
    assert(horizon_process_snapshot(42,name,5,TRUE,NULL,0,&extended)==HORIZON_STATUS_INFO_LENGTH_MISMATCH);
    assert(extended>basic && !(extended%8));
    p=malloc(extended); assert(p);
    assert(horizon_process_snapshot(42,name,5,TRUE,p,extended-1,&needed)==HORIZON_STATUS_INFO_LENGTH_MISMATCH);
    assert(needed==extended);
    assert(!horizon_process_snapshot(42,name,5,FALSE,p,basic,&needed));
    assert(needed==basic && p->dwThreadCount==2 && !p->NextEntryOffset && p->CreationTime.QuadPart==100);
    assert(p->UniqueProcessId==ULongToHandle(42) && p->ti[1].ClientId.UniqueThread==ULongToHandle(8));
    assert(!p->ParentProcessId);
    assert(p->ProcessName.Length==10 && !memcmp(p->ProcessName.Buffer,name,sizeof(name)));
    assert(!horizon_process_snapshot(42,name,5,TRUE,p,extended,&needed));
    assert(!p->ParentProcessId);
    ext=(void *)p->ti;
    assert(ext[1].TebBase==(void *)0x4560 && ext[1].Win32StartAddress==(void *)0x7890);
    assert(!memcmp(p->ProcessName.Buffer,name,sizeof(name)));
    free(p);
    horizon_server_threads=saved;
}
static void test_dynamic_tls(void) {
    struct horizon_server_object threads[4] = {0};
    struct horizon_server_object *saved_threads = horizon_server_threads;
    unsigned saved_pid = connection.pid;
    TEB tebs[3] = {0};
    void **old[2];
    const unsigned char initial[] = {0x52, 0x45, 0x33, 0x21};
    ULONG index = ~0u;
    LDR_DATA_TABLE_ENTRY module = {0};
    unsigned i, j;
    connection.pid = 1;
    tls_module_count = 1;
    tls_dirs = calloc(1, sizeof(*tls_dirs));
    for (i = 0; i < 4; ++i) {
        threads[i].type = HORIZON_SERVER_OBJECT_THREAD;
        threads[i].refs = 1;
        threads[i].thread.tid = 4 * (i + 1);
        threads[i].thread.pid = 1;
        threads[i].thread.teb = i < 3 ? (uintptr_t)&tebs[i] : 0xdead;
        threads[i].thread_next = i ? &threads[i - 1] : NULL;
        if (i < 2) tebs[i].ThreadLocalStoragePointer = calloc(1, sizeof(void *));
    }
    threads[3].thread.terminated = 1;
    horizon_server_threads = &threads[3];
    test_tls_dir.StartAddressOfRawData = (uintptr_t)initial;
    test_tls_dir.EndAddressOfRawData = (uintptr_t)initial + sizeof(initial);
    test_tls_dir.SizeOfZeroFill = 16;
    test_tls_dir.AddressOfIndex = (uintptr_t)&index;
    assert(alloc_tls_slot(&module) && index == 0);
    for (i = 0; i < 2; ++i) {
        old[i] = tebs[i].ThreadLocalStoragePointer;
        assert(!memcmp(old[i][0], initial, sizeof(initial)));
        for (j = 0; j < 16; ++j) assert(!((unsigned char *)old[i][0])[sizeof(initial) + j]);
    }
    assert(old[0][0] != old[1][0] && !tebs[2].ThreadLocalStoragePointer);
    assert(alloc_tls_slot(&module) && index == 1 && tls_module_count == 2);
    assert(!tls_query_errors); /* Dead retained objects must not reach TLS queries. */
    for (i = 0; i < 2; ++i) {
        void **slots = tebs[i].ThreadLocalStoragePointer;
        assert(slots != old[i] && slots[0] == old[i][0]);
        assert(!memcmp(slots[1], initial, sizeof(initial)) && slots[0] != slots[1]);
        free(slots[0]); free(slots[1]); free(slots); free(old[i]);
    }
    for (i = 0; i < 4; ++i) assert(threads[i].refs == 1);
    free(tls_dirs);
    horizon_server_threads = saved_threads;
    connection.pid = saved_pid;
}

static void test_next_thread(void) {
    struct horizon_server_object threads[4] = {0};
    struct horizon_server_object process = {.type = HORIZON_SERVER_OBJECT_PROCESS};
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *saved_threads = horizon_server_threads;
    unsigned pid = connection.pid;
    HANDLE next, previous = NULL, handles[2], process_handle;
    const unsigned live_indices[] = {0, 2};
    unsigned i;
    connection.pid = 1;
    for (i = 0; i < 4; i++) {
        threads[i].type = HORIZON_SERVER_OBJECT_THREAD;
        threads[i].refs = 1;
        threads[i].thread.tid = 4 * (i + 1);
        threads[i].thread.pid = 1;
        threads[i].thread_next = i ? &threads[i - 1] : NULL;
    }
    threads[3].thread.is_system = 1;
    threads[1].thread.terminated = 1;
    horizon_server_threads = &threads[3];
    /* A caller can retain an earlier handle after its thread exits. The
     * cursor remains valid, but the next result must be a live thread. */
    entry = horizon_server_create_handle_for_object_locked(&threads[1]);
    previous = wine_server_ptr_handle(entry->handle);
    assert(!NtGetNextThread(NtCurrentProcess(), previous, 0, 0, 0, &next));
    assert(horizon_server_find_handle_locked(wine_server_obj_handle(next))->object == &threads[2]);
    assert(!NtClose(next));
    assert(!NtGetNextThread(NtCurrentProcess(), previous, 0, 0, 1, &next));
    assert(horizon_server_find_handle_locked(wine_server_obj_handle(next))->object == &threads[0]);
    assert(!NtClose(next) && !NtClose(previous));
    assert(threads[1].refs == 1);
    previous = NULL;
    for (i = 0; i < 2; i++) {
        assert(!NtGetNextThread(NtCurrentProcess(), previous, THREAD_QUERY_INFORMATION, 0, 0, &next));
        entry = horizon_server_find_handle_locked(wine_server_obj_handle(next));
        assert(entry && entry->object == &threads[live_indices[i]]);
        assert(entry->access == (THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION));
        handles[i] = previous = next;
    }
    assert(NtGetNextThread(NtCurrentProcess(), previous, 0, 0, 0, &next) == STATUS_NO_MORE_ENTRIES && !next);
    previous = NULL;
    for (i = 2; i--;) {
        assert(!NtGetNextThread(NtCurrentProcess(), previous, 0, 0, 1, &next));
        entry = horizon_server_find_handle_locked(wine_server_obj_handle(next));
        assert(entry->object == &threads[live_indices[i]] && !entry->access);
        previous = handles[i];
        horizon_server_unlink_handle_locked(entry);
        free(entry);
    }
    assert(NtGetNextThread(NtCurrentProcess(), previous, 0, 0, 1, &next) == STATUS_NO_MORE_ENTRIES && !next);
    assert(NtGetNextThread(NtCurrentProcess(), 0, 0, 0, 2, &next) == STATUS_INVALID_PARAMETER);
    assert(NtGetNextThread((HANDLE)0xdead, 0, 0, 0, 0, &next) == STATUS_INVALID_HANDLE);
    assert(NtGetNextThread(handles[0], 0, 0, 0, 0, &next) == STATUS_OBJECT_TYPE_MISMATCH);
    assert(NtGetNextThread(NtCurrentProcess(), (HANDLE)0xdead, 0, 0, 0, &next) == STATUS_INVALID_HANDLE);
    entry = horizon_server_create_handle_for_object_locked(&process);
    process_handle = wine_server_ptr_handle(entry->handle);
    assert(NtGetNextThread(NtCurrentProcess(), process_handle, 0, 0, 0, &next) == STATUS_OBJECT_TYPE_MISMATCH);
    connection.pid = 2;
    assert(NtGetNextThread(process_handle, 0, 0, 0, 0, &next) == STATUS_NO_MORE_ENTRIES);
    horizon_server_unlink_handle_locked(entry);
    free(entry);
    for (i = 0; i < 2; i++) {
        entry = horizon_server_find_handle_locked(wine_server_obj_handle(handles[i]));
        horizon_server_unlink_handle_locked(entry);
        free(entry);
        assert(threads[live_indices[i]].refs == 1);
    }
    connection.pid = pid;
    horizon_server_threads = saved_threads;
}

static OBJECT_BASIC_INFORMATION query_info(HANDLE handle) {
    OBJECT_BASIC_INFORMATION info;
    ULONG size = 0;
    assert(!NtQueryObject(handle, ObjectBasicInformation, &info, sizeof(info), &size));
    assert(size == sizeof(info));
    return info;
}
static HANDLE duplicate(HANDLE handle, ACCESS_MASK access, ULONG options) {
    HANDLE result = NULL;
    assert(!NtDuplicateObject(NtCurrentProcess(), handle, NtCurrentProcess(), &result, access, 0, options));
    assert(result);
    return result;
}
static void test_process_affinity(void) {
    struct open_process_request request = {0};
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;
    const unsigned rights[] = {0, PROCESS_QUERY_INFORMATION, PROCESS_QUERY_LIMITED_INFORMATION,
                               GENERIC_READ, GENERIC_EXECUTE, MAXIMUM_ALLOWED};
    ULONG_PTR mask = 0;
    ULONG length = 0;
    unsigned saved_pid = connection.pid;
    unsigned handle;
    _Static_assert(sizeof(request) == sizeof(struct open_process_request), "process request size");
    assert(!horizon_query_process_affinity(HORIZON_CURRENT_PROCESS_HANDLE, &mask) && mask == 7);
    assert(!NtQueryInformationProcess(NtCurrentProcess(), ProcessAffinityMask, &mask, sizeof(mask), &length));
    assert(mask == 7 && length == sizeof(mask));
    assert(NtQueryInformationProcess(NtCurrentProcess(), ProcessAffinityMask, &mask, sizeof(mask) - 1,
                                     NULL) == STATUS_INFO_LENGTH_MISMATCH);
    assert(horizon_query_process_affinity(HORIZON_CURRENT_PROCESS_HANDLE, NULL) == HORIZON_STATUS_ACCESS_VIOLATION);
    assert(horizon_query_process_affinity(HORIZON_CURRENT_THREAD_HANDLE, &mask) == HORIZON_STATUS_INVALID_HANDLE);
    connection.pid = request.pid = horizon_root_process.id = 23;
    horizon_root_process.exit_code=STATUS_PENDING;
    horizon_root_process.affinity=7;
    horizon_root_process.peb=0x200000;
    horizon_root_process.base_priority=8;
    horizon_root_process.start_time=1234;
    horizon_root_process.machine=IMAGE_FILE_MACHINE_AMD64;
    horizon_root_process.session_id=1;
    teb.ClientId.UniqueProcess=ULongToHandle(23);
    PROCESS_BASIC_INFORMATION pbi={0};
    assert(!NtQueryInformationProcess(NtCurrentProcess(),ProcessBasicInformation,&pbi,sizeof(pbi),NULL));
    assert(pbi.UniqueProcessId==23 && nx_process_history.last_pid==23 && !nx_process_history.last_parent);
    assert(!pbi.InheritedFromUniqueProcessId && pbi.AffinityMask==7 && pbi.BasePriority==8);
    assert(pbi.ExitStatus==STATUS_PENDING && pbi.PebBaseAddress==(PEB *)0x200000);
    assert(NtQueryInformationProcess(NULL,ProcessBasicInformation,&pbi,sizeof(pbi),NULL)==STATUS_INVALID_HANDLE);
    struct horizon_server_handle_entry *event=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    object=event->object;
    assert(NtQueryInformationProcess(wine_server_ptr_handle(event->handle),ProcessBasicInformation,
                                     &pbi,sizeof(pbi),NULL)==STATUS_OBJECT_TYPE_MISMATCH);
    assert(!NtClose(wine_server_ptr_handle(event->handle)));
    free(object);
    for (unsigned i = 0; i < sizeof(rights) / sizeof(rights[0]); ++i) {
        request.access = rights[i];
        assert(!horizon_server_handle_open_process(&connection, (const void *)&request));
        assert(!wire_reply.reply_header.error);
        handle = wire_reply.open_process_reply.handle;
        assert(NtQueryInformationProcess(wine_server_ptr_handle(handle),ProcessBasicInformation,
                                         &pbi,sizeof(pbi),NULL)==(i ? STATUS_SUCCESS : STATUS_ACCESS_DENIED));
        mask = 0xcccccccc;
        assert(horizon_query_process_affinity(handle, &mask) == (i ? 0u : HORIZON_STATUS_ACCESS_DENIED));
        assert(mask == (i ? 7 : 0xcccccccc));
        entry = horizon_server_find_handle_locked(handle);
        object = entry->object;
        HANDLE alias = duplicate(wine_server_ptr_handle(handle), 0, DUPLICATE_SAME_ACCESS);
        assert(horizon_query_process_affinity(wine_server_obj_handle(alias), &mask) == (i ? 0u : HORIZON_STATUS_ACCESS_DENIED));
        assert(!NtClose(alias));
        assert(!NtClose(wine_server_ptr_handle(handle)));
        assert(horizon_query_process_affinity(handle, &mask) == HORIZON_STATUS_INVALID_HANDLE);
        assert(object==horizon_root_process.identity && object->refs==1);
    }
    request.pid++;
    assert(!horizon_server_handle_open_process(&connection, (const void *)&request));
    assert(wire_reply.reply_header.error == HORIZON_STATUS_INVALID_CID && !wire_reply.open_process_reply.handle);
    /* A root process has no parent handle to open. */
    request.pid = pbi.InheritedFromUniqueProcessId;
    request.access = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;
    assert(!horizon_server_handle_open_process(&connection, (const void *)&request));
    assert(wire_reply.reply_header.error == HORIZON_STATUS_INVALID_CID && !wire_reply.open_process_reply.handle);
    HANDLE alias = duplicate(NtCurrentProcess(), PROCESS_QUERY_INFORMATION, 0);
    handle = wine_server_obj_handle(alias);
    object = horizon_server_find_handle_locked(handle)->object;
    assert(!horizon_query_process_affinity(handle, &mask) && mask == 7);
    unsigned count = 0;
    for (unsigned bit = 1; bit && bit <= mask; bit = 1u << ++count) assert(count < 32);
    assert(count == 3);
    assert(object==horizon_root_process.identity);
    struct get_process_info_request info={.handle=handle};
    assert(!horizon_server_handle_get_process_info(&connection,(const void *)&info));
    assert(wire_reply.get_process_info_reply.pid==23 && wire_reply.get_process_info_reply.start_time==1234);
    assert(wire_reply.get_process_info_reply.session_id==1 && !wire_reply.get_process_info_reply.end_time);
    assert(!NtCompareObjects(alias,NtCurrentProcess()));
    struct process child={.id=27,.parent_id=23,.affinity=3,.exit_code=STATUS_PENDING,.peb=0x10000,
                          .start_time=5678,.session_id=1,.machine=IMAGE_FILE_MACHINE_I386};
    child.image_info.machine=child.machine;
    child.image_info.base=0x400000;
    child.image_info.entry_point=0x1000;
    horizon_root_process.next=&child;
    request.pid=child.id;
    request.access=PROCESS_VM_WRITE;
    assert(!horizon_server_handle_open_process(&connection,(const void *)&request));
    assert(wire_reply.reply_header.error==HORIZON_STATUS_ACCESS_DENIED && !wire_reply.open_process_reply.handle);
    request.access=PROCESS_QUERY_INFORMATION | SYNCHRONIZE;
    assert(!horizon_server_handle_open_process(&connection,(const void *)&request));
    assert(!wire_reply.reply_header.error);
    struct horizon_server_handle_entry *observer=horizon_server_find_handle_locked(wire_reply.open_process_reply.handle);
    assert(observer && observer->object!=object && (observer->access & PROCESS_QUERY_LIMITED_INFORMATION));
    HANDLE other=wine_server_ptr_handle(observer->handle);
    assert(!NtQueryInformationProcess(other,ProcessBasicInformation,&pbi,sizeof(pbi),NULL));
    assert(pbi.UniqueProcessId==27 && pbi.InheritedFromUniqueProcessId==23);
    assert(pbi.ExitStatus==STATUS_PENDING && pbi.PebBaseAddress==(PEB *)0x10000 && pbi.AffinityMask==3);
    info.handle=observer->handle;
    info.__header.reply_size=sizeof(wire_image);
    assert(!horizon_server_handle_get_process_info(&connection,(const void *)&info));
    assert(!wire_reply.reply_header.error && wire_reply.reply_header.reply_size==sizeof(wire_image));
    assert(wire_image.machine==IMAGE_FILE_MACHINE_I386 && wire_image.base==0x400000 && wire_image.entry_point==0x1000);
    child.exiting=1;
    assert(!horizon_server_handle_open_process(&connection,(const void *)&request));
    assert(wire_reply.reply_header.error==HORIZON_STATUS_INVALID_CID && !wire_reply.open_process_reply.handle);
    horizon_root_process.next=NULL;
    child.exit_code=42;
    child.end_time=6789;
    assert(!horizon_server_handle_get_process_info(&connection,(const void *)&info));
    assert(wire_reply.reply_header.error==HORIZON_STATUS_PROCESS_IS_TERMINATING && !wire_reply.reply_header.reply_size);
    assert(!NtQueryInformationProcess(other,ProcessBasicInformation,&pbi,sizeof(pbi),NULL));
    assert(pbi.ExitStatus==42 && pbi.UniqueProcessId==27 && pbi.InheritedFromUniqueProcessId==23);
    assert(!NtClose(other));
    assert(child.identity->refs==1);
    free(child.identity);
    assert(!NtClose(alias));
    assert(object->refs==1);
    free(object);
    horizon_root_process.identity=NULL;
    horizon_root_process.id=0;
    connection.pid = saved_pid;
}
int main(void) {
    struct horizon_server_object self = {.refs = 1, .type = HORIZON_SERVER_OBJECT_THREAD};
    struct horizon_server_object other = {.refs = 1, .type = HORIZON_SERVER_OBJECT_THREAD};
    struct horizon_server_object section = {.refs = 1, .type = HORIZON_SERVER_OBJECT_MAPPING,
                                            .mapping_access = SECTION_ALL_ACCESS};
    struct horizon_server_handle_entry *entry;
    struct open_thread_request open = {0};
    I386_CONTEXT ctx = {.ContextFlags = CONTEXT_I386_FULL};
    OBJECT_BASIC_INFORMATION info;
    HANDLE alias, read, write, clone, zero;
    ULONG size;
    {
        struct horizon_server_object file = {.refs=1, .type=HORIZON_SERVER_OBJECT_FILE, .file_access=FILE_READ_DATA};
        entry = horizon_server_create_handle_for_object_locked(&file);
        HANDLE h = wine_server_ptr_handle(entry->handle);
        info = query_info(h);
        assert(info.HandleCount==1 && info.PointerCount==3 && info.GrantedAccess==FILE_READ_DATA);
        assert(file.refs==2 && !NtClose(h) && file.refs==1);
    }
    for (unsigned i=0; i<4; ++i) {
        const int kinds[] = {HORIZON_SERVER_OBJECT_EVENT, HORIZON_SERVER_OBJECT_MUTEX,
                             HORIZON_SERVER_OBJECT_SEMAPHORE, HORIZON_SERVER_OBJECT_TIMER};
        struct horizon_server_object obj = {.refs=1, .type=kinds[i]};
        entry = horizon_server_create_handle_for_object_locked(&obj);
        entry->access = SYNCHRONIZE;
        HANDLE h = wine_server_ptr_handle(entry->handle);
        HANDLE copy = duplicate(h, 0, DUPLICATE_SAME_ACCESS);
        info = query_info(copy);
        assert(info.HandleCount==2 && info.GrantedAccess==SYNCHRONIZE);
        assert(!NtClose(h) && query_info(copy).HandleCount==1 && !NtClose(copy));
    }
    test_wine_duplication();
    test_process_snapshot();
    test_next_thread();
    test_dynamic_tls();
    test_process_affinity();
    assert(HORIZON_THREAD_ALL_ACCESS == THREAD_ALL_ACCESS);
    assert(horizon_thread_map_access(GENERIC_READ) == (STANDARD_RIGHTS_READ | THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION | THREAD_GET_CONTEXT));
    assert(horizon_thread_map_access(GENERIC_WRITE) == (STANDARD_RIGHTS_WRITE | THREAD_SET_LIMITED_INFORMATION | THREAD_SET_INFORMATION | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_TERMINATE | 4));
    assert(horizon_thread_map_access(GENERIC_EXECUTE) == (STANDARD_RIGHTS_EXECUTE | SYNCHRONIZE | THREAD_RESUME | THREAD_QUERY_LIMITED_INFORMATION));
    assert(horizon_thread_map_access(GENERIC_ALL) == THREAD_ALL_ACCESS);
    assert(horizon_thread_map_access(MAXIMUM_ALLOWED) == THREAD_ALL_ACCESS);
    assert(!horizon_thread_map_access(0));
    connection.thread = &self;
    horizon_server_threads = &self;
    self.thread.tid = 4;
    teb.TlsSlots[WOW64_TLS_CPURESERVED] = &cpu;
    saved.Esp = 0x016ffff0;
    saved.Eip = 0x011f5970;
    saved.SegCs = 0x23;
    saved.EFlags = 0x202;
    info = query_info(NtCurrentThread());
    assert(info.GrantedAccess == THREAD_ALL_ACCESS && info.PointerCount == 2 && !info.HandleCount);
    alias = duplicate(NtCurrentThread(), THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, 0);
    info = query_info(alias);
    assert(info.GrantedAccess == (THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT));
    assert(info.PointerCount == 3 && info.HandleCount == 1);
    assert(!NtCompareObjects(alias, NtCurrentThread()));
    assert(!NtCompareObjects(NtCurrentThread(), alias));
    assert(!NtCompareObjects(NtCurrentThread(), NtCurrentThread()));
    assert(!set_thread_wow64_context(alias, &saved, sizeof(saved)));
    assert(!get_thread_wow64_context(alias, &ctx, sizeof(ctx)));
    assert(ctx.Esp == saved.Esp && ctx.Eip == saved.Eip && ctx.EFlags == saved.EFlags);
    ctx.Eip += 16;
    assert(!set_thread_wow64_context(alias, &ctx, sizeof(ctx)) && saved.Eip == ctx.Eip);
    read = duplicate(alias, THREAD_GET_CONTEXT, 0);
    write = duplicate(alias, THREAD_SET_CONTEXT, 0);
    clone = duplicate(read, THREAD_ALL_ACCESS, DUPLICATE_SAME_ACCESS);
    zero = duplicate(alias, 0, 0);
    assert(query_info(read).GrantedAccess == THREAD_GET_CONTEXT);
    assert(query_info(clone).GrantedAccess == THREAD_GET_CONTEXT);
    assert(!query_info(zero).GrantedAccess);
    assert(!get_thread_wow64_context(read, &ctx, sizeof(ctx)));
    assert(set_thread_wow64_context(read, &ctx, sizeof(ctx)) == STATUS_ACCESS_DENIED);
    assert(!set_thread_wow64_context(write, &ctx, sizeof(ctx)));
    assert(get_thread_wow64_context(write, &ctx, sizeof(ctx)) == STATUS_ACCESS_DENIED);
    assert(get_thread_wow64_context(zero, &ctx, sizeof(ctx)) == STATUS_ACCESS_DENIED);
    assert(query_info(NtCurrentThread()).HandleCount == 5);
    open.tid = 4;
    open.access = GENERIC_READ;
    assert(!horizon_server_handle_open_thread(&connection, (const void *)&open));
    assert(!wire_reply.reply_header.error);
    assert(query_info(wine_server_ptr_handle(wire_reply.open_thread_reply.handle)).GrantedAccess == horizon_thread_map_access(GENERIC_READ));
    entry = horizon_server_create_handle_for_object_locked(&other);
    entry->access = THREAD_ALL_ACCESS;
    assert(NtCompareObjects(wine_server_ptr_handle(entry->handle), alias) == STATUS_NOT_SAME_OBJECT);
    assert(get_thread_wow64_context(wine_server_ptr_handle(entry->handle), &ctx, sizeof(ctx)) == STATUS_NOT_IMPLEMENTED);
    assert(NtQueryObject((HANDLE)0xdead, ObjectBasicInformation, &info, sizeof(info), &size) == STATUS_INVALID_HANDLE && !size);
    assert(NtQueryObject(alias, ObjectBasicInformation, &info, sizeof(info) - 1, &size) == STATUS_INFO_LENGTH_MISMATCH && !size);
    assert(NtCompareObjects((HANDLE)0xdead, (HANDLE)0xdead) == STATUS_INVALID_HANDLE);
    entry = horizon_server_create_handle_for_object_locked(&section);
    alias = wine_server_ptr_handle(entry->handle);
    info = query_info(alias);
    assert(info.HandleCount == 1 && info.PointerCount == 3 && info.GrantedAccess == SECTION_ALL_ACCESS);
    clone = duplicate(alias, 0, DUPLICATE_SAME_ACCESS);
    assert(!NtCompareObjects(alias, clone));
    assert(query_info(alias).HandleCount == 2);
    entry = horizon_server_find_handle_locked(wine_server_obj_handle(clone));
    horizon_server_unlink_handle_locked(entry);
    free(entry);
    assert(query_info(alias).HandleCount == 1);
    connection.thread = NULL;
    assert(NtQueryObject(NtCurrentThread(), ObjectBasicInformation, &info, sizeof(info), NULL) == STATUS_INVALID_HANDLE);
    while ((entry = horizon_server_handles)) {
        horizon_server_unlink_handle_locked(entry);
        free(entry);
    }
    assert(self.refs == 1 && other.refs == 1 && section.refs == 1);
    puts("Horizon thread handles: enumeration, dynamic DLL TLS, lifetime, duplication and context access passed");
}
'''
with tempfile.TemporaryDirectory(prefix='horizon-handles-') as directory:
    build = Path(directory)
    path = build / 'handles.c'
    path.write_text(fixture + helpers + dispatch + query + ntcalls + context_fixture + contexts + tls_fixture + flag_tests + tests)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', '/usr/bin/clang'), '-std=gnu11',
                    '-fms-extensions', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                    '-fsanitize=address,undefined', '-pthread', '-D__WINESRC__', '-D_WIN64',
                    '-I' + str(root / 'include'), '-I' + str(root / 'dlls/ntdll/unix'),
                    str(path), '-o', str(build / 'handles')], check=True)
    subprocess.run([str(build / 'handles')], check=True)

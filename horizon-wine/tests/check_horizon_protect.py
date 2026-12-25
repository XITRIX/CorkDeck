"""Check the real protection handler and local-process APC route with mock pages."""
from pathlib import Path
import tempfile
import subprocess

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
server = (unix / 'horizon.c').read_text()
vm = (unix / 'virtual.c').read_text()
apc = (unix / 'server.c').read_text()


def section(text, first, last):
    pos = text.index(first)
    return text[pos:text.index(last, pos)]


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/server_protocol.h"
#define __SWITCH2__ 1
#define HORIZON_SERVER_OBJECT_PROCESS 1
#define HORIZON_CURRENT_PROCESS_HANDLE 0xffffffffu
#define wine_server_client_ptr(p) ((uintptr_t)(p))
#define wine_server_get_ptr(p) ((void *)(uintptr_t)(p))
#define horizon_report_user_apc(...) ((void)0)
''' + r'''
static int horizon_process;
struct horizon_server_object { int type; struct { unsigned tid; } thread; int *process; };
struct horizon_server_handle_entry { struct horizon_server_object *object; unsigned access; };
struct horizon_server_connection { int reply_fd; struct horizon_server_object *thread; };
static struct horizon_server_object process_obj = {.type=1,.process=&horizon_process}, thread_obj = {2};
static struct horizon_server_handle_entry process_entry={&process_obj, PROCESS_QUERY_LIMITED_INFORMATION};
static struct horizon_server_handle_entry thread_entry={&thread_obj, PROCESS_VM_OPERATION};
static struct horizon_server_connection connection={0,&thread_obj};
static pthread_mutex_t horizon_server_objects_mutex=PTHREAD_MUTEX_INITIALIZER;
static struct queue_apc_reply wire;
static unsigned enqueued, mutations;
static struct horizon_server_handle_entry *horizon_server_find_handle_locked(unsigned h)
{
    return h==4 ? &process_entry : h==8 ? &thread_entry : NULL;
}
static struct horizon_server_object *horizon_server_get_thread_locked(unsigned h, unsigned *status)
{
    *status=h==8 ? 0 : STATUS_INVALID_HANDLE;
    return h==8 ? &thread_obj : NULL;
}
static unsigned horizon_server_queue_user_apc_locked(struct horizon_server_object *obj,
                                                     const unsigned char *data,unsigned len)
{
    assert(obj==&thread_obj && len==sizeof(union apc_call));
    ++enqueued;
    return 0;
}
static int horizon_server_write_reply(int fd,const void *buf,size_t len,const void *p,size_t n)
{
    assert(!fd && len==sizeof(wire) && !p && !n);
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    memcpy(&wire,buf,len);
    return 0;
}
''' + section(server, 'static int horizon_server_handle_queue_apc(', 'static int horizon_server_select_signals(') + r'''
static unsigned submit(unsigned handle,const union apc_call *call)
{
    struct queue_apc_request req = {.handle=handle};
    horizon_server_handle_queue_apc(&connection,(void *)&req,(void *)call,sizeof(*call));
    assert(!wire.handle && !!wire.self == !wire.__header.error);
    return wire.__header.error;
}
static unsigned server_queue_process_apc(HANDLE process,const union apc_call *call,union apc_result *result)
{
    unsigned status=submit((uintptr_t)process,call);
    void *addr;
    SIZE_T size;
    if (status) return status;
    switch(call->type)
    {
''' + section(apc, '    case APC_VIRTUAL_PROTECT:', '    case APC_VIRTUAL_FLUSH:') + r'''
    default: assert(0);
    }
    return 0;
}
#define TRACE(...) ((void)0)
#define page_mask 4095
#define ROUND_ADDR(a,m) ((char *)((uintptr_t)(a)&~(uintptr_t)(m)))
#define ROUND_SIZE(a,s,m) ((((uintptr_t)(a)&(m))+(s)+(m))&~(uintptr_t)(m))
#define server_enter_uninterrupted_section(m,s) ((void)0)
#define server_leave_uninterrupted_section(m,s) ((void)0)
#define VIRTUAL_DEBUG_DUMP_VIEW(v) ((void)0)
#define VPROT_COMMITTED 1
static TEB teb;
#undef NtCurrentTeb
#define NtCurrentTeb() (&teb)
static uintptr_t invalid[3];
static unsigned notifications;

struct file_view { unsigned protect; };
static struct file_view page={PAGE_READWRITE};
static struct file_view *find_view(char *addr,SIZE_T size)
{
    return addr==(char *)0x10000 && size==4096 ? &page : NULL;
}
static SIZE_T get_committed_size(struct file_view *v,char *a,SIZE_T n,BYTE *p,unsigned mask)
{
    *p=mask;
    return n;
}
#define get_win32_prot(flags,prot) (prot)
static NTSTATUS set_protection(struct file_view *v,char *a,SIZE_T n,ULONG prot)
{
    ++mutations;
    v->protect=prot;
    return 0;
}
''' + section(vm,'NTSTATUS WINAPI NtProtectVirtualMemory(', 'static struct file_view *get_memory_region_size(') + r'''
void nx_native_worker(unsigned int tid, const char *name, uintptr_t value)
{
    assert(!tid && name && notifications < 3);
    invalid[notifications++]=value;
}
int main(void)
{
    void *addr=(void *)0x10004;
    SIZE_T size=8;
    ULONG old=77;
    HANDLE real=(HANDLE)4;
    union apc_call call={0};
    assert(NtProtectVirtualMemory(real,&addr,&size,PAGE_READONLY,NULL)==STATUS_ACCESS_VIOLATION);
    assert(NtProtectVirtualMemory(real,NULL,&size,PAGE_READONLY,&old)==STATUS_ACCESS_VIOLATION);
    assert(NtProtectVirtualMemory(real,&addr,NULL,PAGE_READONLY,&old)==STATUS_ACCESS_VIOLATION);
    assert(NtProtectVirtualMemory(real,&addr,&size,PAGE_READONLY,&old)==STATUS_ACCESS_DENIED);
    assert(NtProtectVirtualMemory((HANDLE)8,&addr,&size,PAGE_READONLY,&old)==STATUS_OBJECT_TYPE_MISMATCH);
    assert(NtProtectVirtualMemory(NULL,&addr,&size,PAGE_READONLY,&old)==STATUS_INVALID_HANDLE);
    assert(!mutations && old==77 && addr==(void *)0x10004 && size==8);
    call.type=APC_VIRTUAL_QUERY;
    assert(!submit(4,&call));
    process_entry.access=PROCESS_VM_OPERATION;
    assert(submit(4,&call)==STATUS_ACCESS_DENIED);
    int other_process;
    process_obj.process=&other_process;
    assert(NtProtectVirtualMemory(real,&addr,&size,PAGE_READONLY,&old)==STATUS_NOT_SUPPORTED);
    assert(!mutations && old==77 && addr==(void *)0x10004 && size==8);
    process_obj.process=&horizon_process;
    assert(!NtProtectVirtualMemory(real,&addr,&size,PAGE_READONLY,&old));
    assert(addr==(void *)0x10000 && size==4096 && old==PAGE_READWRITE && mutations==1);
    assert(!NtProtectVirtualMemory(NtCurrentProcess(),&addr,&size,PAGE_READWRITE,&old));
    assert(old==PAGE_READONLY && mutations==2);
    addr=NULL;
    assert(NtProtectVirtualMemory(real,&addr,&size,PAGE_READONLY,&old)==STATUS_INVALID_PARAMETER);
    assert(mutations==2 && !enqueued);
    assert(notifications==3 && !invalid[0] && invalid[1]==4096 && invalid[2]==PAGE_READONLY);
    call.type=APC_USER;
    assert(!submit(8,&call) && enqueued==1);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-std=gnu11','-D__WINESRC__','-D_WIN64','-I'+str(root/'include'),
                    '-pthread','-fsanitize=address,undefined','-x','c','-','-o','test'],
                   cwd=d, input=fixture, text=True, check=True)
    subprocess.run(['./test'], cwd=d, check=True)

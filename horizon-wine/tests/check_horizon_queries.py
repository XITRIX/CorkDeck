"""Exercise the Horizon query handlers, real handle lifecycle and Wine wire layouts."""
from pathlib import Path
from wine_handle_fixture import object_header, table
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
source = (unix / 'horizon.c').read_text()
security = (unix / 'security.c').read_text()


def section(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


defines = '\n'.join(re.findall(r'^#define HORIZON_(?:STATUS_|CURRENT_|PROCESS_)\w* .*',
                               source, re.M))
fixture = r'''
#include <assert.h>
#define horizon_ref_count(o) ((o)->refs)
#define horizon_handle_count(o) ((o)->linked_handles)
#define release_object(o) do { assert((o)->refs > 1); --(o)->refs; } while (0)
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "winternl.h"
#include "wine/server_protocol.h"
#define __SWITCH2__ 1
''' + defines + '\n' + section(source, 'enum horizon_server_object_type\n', '#include "horizon_completion.h"') + section(
    source, 'struct horizon_server_handle_entry\n', 'static struct horizon_reg horizon_registry;') + r'''
struct horizon_server_connection { int reply_fd; unsigned pid; };
''' + object_header + r'''
struct horizon_server_object {
    struct object wine;
    unsigned id, refs, linked_handles, file_access, mapping_access;
    int type, file_fd, file_peer_fd, completion_closed;
};
static struct horizon_server_object *horizon_primary_token;
static struct horizon_server_object *horizon_new_object(int type) {
    struct horizon_server_object *o = calloc(1,sizeof(*o));
    if (o) { o->refs=1; o->type=type; }
    return o;
}
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_connection conn = {0, 76};
static union generic_reply response;
static _Alignas(8) unsigned char payload[4096];
static int horizon_server_write_reply(int fd, const void *buf, size_t n, const void *extra, size_t size)
{
    assert(!fd && n <= sizeof(response) && size <= sizeof(payload));
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    memset(&response,0,sizeof(response));
    memcpy(&response,buf,n);
    assert(response.reply_header.reply_size==size);
    if (size) memcpy(payload,extra,size);
    return 0;
}
static PEB process_peb, *peb = &process_peb;
typedef uint64_t u64;
#define R_FAILED(rc) ((rc)!=0)
#define InfoType_DebuggerAttached 8
#define INVALID_HANDLE 0
static int attached, fail_query;
static unsigned svcGetInfo(u64 *out, unsigned type, unsigned handle, unsigned sub)
{
    assert(type==8 && !handle && !sub);
    *out=attached;
    return fail_query;
}
''' + table('free(object);') + section(source, 'static struct horizon_server_handle_entry *horizon_server_find_handle_locked(',
              'static void horizon_server_unlink_timer_locked(') + section(
    source, 'static unsigned int horizon_check_process_query(', 'unsigned int horizon_query_process_affinity(') + section(
    source, 'unsigned int horizon_query_process_debug(', '\n#endif') + r'''
#define msg(p) ((const unsigned char *)(p))
#define err (response.reply_header.error)
#define SERVER_START_REQ(kind) { struct kind##_request request={0}, *req=&request; \
    struct kind##_reply *reply=&response.kind##_reply;
#define SERVER_END_REQ }
#define wine_server_obj_handle(h) ((unsigned)(uintptr_t)(h))
#define wine_server_set_reply(req,buf,len) ((req)->__header.reply_size=(len))
#define wine_server_call(req) (horizon_server_handle_token_privileges(&conn,msg(req)),err)
#define TRACE(...) ((void)0)
''' + section(security, 'NTSTATUS WINAPI NtQueryInformationToken(', '    case TokenUser:') + section(
    security, '    case TokenPrivileges:', '    case TokenOwner:') + r'''
    default: assert(0);
    }
    return status;
}
#undef wine_server_call
#define wine_server_call(req) (horizon_server_handle_adjust_token_privileges(&conn,msg(req)),err)
#define wine_server_add_data(req,buf,len) ((req)->__header.request_size=(len))
''' + section(security, 'NTSTATUS WINAPI NtAdjustPrivilegesToken(', '/*******') + r'''
static void check_empty_token(struct horizon_server_handle_entry *t)
{
    HANDLE token=(HANDLE)(uintptr_t)t->handle;
    TOKEN_PRIVILEGES wanted={.PrivilegeCount=1}, old={.PrivilegeCount=99};
    DWORD len=99, count=99;
    struct adjust_token_privileges_request malformed={.handle=t->handle};
    wanted.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
    assert(NtAdjustPrivilegesToken(token,FALSE,&wanted,0,NULL,NULL)==STATUS_ACCESS_DENIED);
    t->access=TOKEN_ADJUST_PRIVILEGES;
    assert(NtAdjustPrivilegesToken(token,FALSE,&wanted,sizeof(old),&old,&len)==STATUS_ACCESS_DENIED);
    assert(NtAdjustPrivilegesToken(token,FALSE,&wanted,0,NULL,NULL)==STATUS_NOT_ALL_ASSIGNED);
    assert(!NtAdjustPrivilegesToken(token,TRUE,NULL,0,NULL,NULL));
    t->access|=TOKEN_QUERY;
    old.PrivilegeCount=99;
    assert(NtAdjustPrivilegesToken(token,FALSE,&wanted,sizeof(old),&old,&len)==STATUS_NOT_ALL_ASSIGNED);
    assert(!old.PrivilegeCount && len==4 && !response.reply_header.reply_size);
    assert(!NtQueryInformationToken(token,TokenPrivileges,&count,4,&len) && !count);
    wanted.PrivilegeCount=0;
    assert(!NtAdjustPrivilegesToken(token,FALSE,&wanted,sizeof(old),&old,&len));
    assert(!old.PrivilegeCount && len==4);
    assert(NtAdjustPrivilegesToken(NULL,TRUE,NULL,0,NULL,NULL)==STATUS_INVALID_HANDLE);
    malformed.__header.request_size=sizeof(struct luid_attr)-1;
    horizon_server_handle_adjust_token_privileges(&conn,msg(&malformed));
    assert(err==STATUS_INVALID_PARAMETER);
    t->access=TOKEN_QUERY;
}
static void release(struct horizon_server_handle_entry *entry)
{
    horizon_server_unlink_handle_locked(entry);
    free(entry);
}
static void query_types(unsigned h, int all, unsigned size, unsigned status)
{
    struct get_object_type_request req = {.handle=h};
    req.__header.reply_size=size;
    horizon_server_handle_object_types(&conn,msg(&req),all);
    assert(err==status);
    if (status) assert(!response.reply_header.reply_size);
}
int main(void)
{
    struct horizon_server_handle_entry *f=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_FILE);
    struct horizon_server_handle_entry *alias=horizon_server_create_handle_for_object_locked(f->object);
    struct horizon_server_handle_entry *t=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_TOKEN);
    struct horizon_server_handle_entry *p=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_PROCESS);
    struct get_system_handles_request req={0};
    struct handle_info *handles=(void *)payload;
    struct object_type_info *type=(void *)payload;
    DWORD_PTR port=33;
    DWORD flags=0;
    ULONG n=0, count=99;
    HANDLE token=(HANDLE)(uintptr_t)t->handle;
    assert(horizon_mapped_access(HORIZON_SERVER_OBJECT_EVENT,GENERIC_ALL)==EVENT_ALL_ACCESS);
    assert(horizon_mapped_access(HORIZON_SERVER_OBJECT_MUTEX,MAXIMUM_ALLOWED)==MUTANT_ALL_ACCESS);
    assert(horizon_mapped_access(HORIZON_SERVER_OBJECT_SEMAPHORE,GENERIC_WRITE)==(READ_CONTROL|SEMAPHORE_MODIFY_STATE));
    f->object->file_access=FILE_READ_DATA;
    horizon_primary_token=t->object;
    assert(NtQueryInformationToken(token,TokenPrivileges,NULL,0,&n)==STATUS_BUFFER_TOO_SMALL && n==4);
    assert(NtQueryInformationToken(token,TokenPrivileges,&count,3,&n)==STATUS_BUFFER_TOO_SMALL && count==99);
    assert(NtQueryInformationToken(token,TokenPrivileges,NULL,4,&n)==STATUS_ACCESS_VIOLATION);
    assert(NtQueryInformationToken(token,TokenPrivileges,&count,4,&n)==STATUS_ACCESS_DENIED);
    t->access=TOKEN_QUERY;
    check_empty_token(t);
    assert(!NtQueryInformationToken(token,TokenPrivileges,&count,4,&n) && !count && n==4);
    assert(NtQueryInformationToken((HANDLE)(uintptr_t)f->handle,TokenPrivileges,&count,4,&n)==STATUS_OBJECT_TYPE_MISMATCH);
    assert(NtQueryInformationToken(NULL,TokenPrivileges,&count,4,&n)==STATUS_INVALID_HANDLE);
    assert(horizon_query_process_debug(p->handle,ProcessDebugPort,&port)==STATUS_ACCESS_DENIED && port==33);
    assert(horizon_query_process_debug(t->handle,ProcessDebugFlags,&flags)==STATUS_OBJECT_TYPE_MISMATCH);
    p->access=PROCESS_QUERY_LIMITED_INFORMATION;
    assert(!horizon_query_process_debug(p->handle,ProcessDebugPort,&port) && !port);
    attached=1;
    assert(!horizon_query_process_debug(HORIZON_CURRENT_PROCESS_HANDLE,ProcessDebugPort,&port) && port==~(DWORD_PTR)0);
    attached=0; peb->BeingDebugged=1;
    assert(!horizon_query_process_debug(p->handle,ProcessDebugPort,&port) && port==~(DWORD_PTR)0);
    fail_query=1;
    assert(horizon_query_process_debug(p->handle,ProcessDebugPort,&port)==STATUS_UNSUCCESSFUL);
    assert(!horizon_query_process_debug(p->handle,ProcessDebugFlags,&flags) && flags==1);
    assert(!horizon_handle_flags_locked(alias->handle,~0u,HANDLE_FLAG_PROTECT_FROM_CLOSE | HANDLE_FLAG_INHERIT));
    assert(!horizon_handle_flags_locked(t->handle,~0u,HANDLE_FLAG_INHERIT));
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(err==STATUS_BUFFER_TOO_SMALL && response.get_system_handles_reply.count==4 && !response.reply_header.reply_size);
    req.__header.reply_size=4*sizeof(*handles);
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(!err && response.reply_header.reply_size==req.__header.reply_size);
    assert(handles[0].owner==76 && handles[0].handle==f->handle && handles[1].handle==alias->handle);
    assert(handles[1].access==FILE_READ_DATA && handles[2].access==TOKEN_QUERY);
    assert(!handles[0].attributes && handles[1].attributes==(OBJ_PROTECT_CLOSE|OBJ_INHERIT));
    assert(handles[2].attributes==OBJ_INHERIT && handles[2].type==horizon_query_type_index(HORIZON_SERVER_OBJECT_TOKEN));
    assert(horizon_handle_flags_locked(alias->handle,~0u,0)==(HANDLE_FLAG_PROTECT_FROM_CLOSE|HANDLE_FLAG_INHERIT));
    unsigned file_type=handles[0].type;
    query_types(0,1,1,STATUS_BUFFER_OVERFLOW);
    query_types(0,1,32*(sizeof(*type)+32),0);
    unsigned pos=0;
    for (int i=0;i<response.get_object_types_reply.count;i++)
    {
        struct object_type_info *item=(void *)(payload+pos);
        assert(item->index==(unsigned)i && item->name_len && !(item->name_len&1));
        if (item->index==file_type)
        {
            assert(item->handle_count==2 && item->obj_count==1 && item->valid_access==FILE_ALL_ACCESS);
            assert(item->name_len==8 && !memcmp(item+1,"F\0i\0l\0e\0",8));
        }
        pos+=sizeof(*item)+((item->name_len+3)&~3u);
    }
    assert(pos==response.reply_header.reply_size);
    query_types(HORIZON_CURRENT_PROCESS_HANDLE,0,128,0);
    assert(type->mapping.all==PROCESS_ALL_ACCESS);
    query_types(0,0,128,STATUS_INVALID_HANDLE);
    release(alias);
    struct horizon_server_handle_entry *reused=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    reused->access=EVENT_ALL_ACCESS;
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(!err && handles[1].handle==reused->handle && handles[1].access==EVENT_ALL_ACCESS);
    assert(handles[1].type==horizon_query_type_index(HORIZON_SERVER_OBJECT_EVENT) && !handles[1].attributes);
    assert(handles[2].handle==t->handle && handles[3].handle==p->handle);
    release(reused);
    query_types(f->handle,0,128,0);
    assert(type->handle_count==1 && type->handle_max==2 && type->obj_count==1 && type->obj_max==1);
    release(f); release(p); release(t);
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(!err && !response.get_system_handles_reply.count && !response.reply_header.reply_size);
    assert(!horizon_type_counts[file_type].obj_count && !horizon_type_counts[file_type].handle_count);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc', '-std=gnu11', '-D__WINESRC__', '-D_WIN64', '-I'+str(root/'include'),
                    '-I'+str(unix), '-pthread', '-fsanitize=address,undefined', '-x', 'c', '-',
                    '-o', 'test'], cwd=d, input=fixture, text=True, check=True)
    subprocess.run(['./test'], cwd=d, check=True)

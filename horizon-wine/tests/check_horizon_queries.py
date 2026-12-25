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
                               source + (unix / 'horizon_private.h').read_text(), re.M))
fixture = r'''
#include <assert.h>
#define horizon_ref_count(o) ((o)->refs)
#define horizon_handle_count(o) ((o)->linked_handles)
#define release_object(o) do { assert((o)->refs > 1); --(o)->refs; } while (0)
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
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
    struct process *process;
    unsigned id, refs, linked_handles, file_access, mapping_access;
    int type, file_fd, file_peer_fd, completion_closed;
};
static struct horizon_server_object *horizon_primary_token;
static struct process horizon_root_process;
static struct horizon_server_object *horizon_new_object(int type) {
    struct horizon_server_object *o = calloc(1,sizeof(*o));
    if (o) { o->refs=1; o->type=type; o->process=&horizon_root_process; }
    return o;
}
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_connection conn = {0, 76};
static struct process *request_owner;
#define HORIZON_REQUEST_OWNER() request_owner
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
    source, 'static unsigned int horizon_check_process_access(', 'unsigned int horizon_query_process_affinity(') + section(
    source, 'unsigned int horizon_query_process_debug(', '\n#endif') + r'''
static const char readable[]="mapped";
static unsigned reads;
static void wine_nx_runtime_trace(const char *s) { assert(!strstr(s,readable)); }
static SIZE_T virtual_uninterrupted_read_memory(const void *src, void *dest, SIZE_T n)
{
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    ++reads;
    if(src!=readable) return 0;
    if(n>sizeof(readable)) n=sizeof(readable);
    memcpy(dest,src,n);
    return n;
}
''' + section(source, 'static WCHAR horizon_process_image[', '\n#endif') + r'''
#define msg(p) ((const unsigned char *)(p))
#define err (response.reply_header.error)
#define SERVER_START_REQ(kind) { struct kind##_request request={0}, *req=&request; \
    struct kind##_reply *reply=&response.kind##_reply;
#define SERVER_END_REQ }
#define wine_server_obj_handle(h) ((unsigned)(uintptr_t)(h))
static void *reply_ptr;
#define wine_server_set_reply(req,buf,len) (reply_ptr=(buf),(req)->__header.reply_size=(len))
static unsigned query_groups(const struct get_token_groups_request *req)
{
    horizon_server_handle_token_groups(&conn,msg(req));
    if (response.reply_header.reply_size) {
        assert(response.reply_header.reply_size<=req->__header.reply_size);
        memcpy(reply_ptr,payload,response.reply_header.reply_size);
    }
    return err;
}
#define wine_server_call(req) (class==TokenPrivileges ? (horizon_server_handle_token_privileges(&conn,msg(req)),err) : \
                              query_groups((const struct get_token_groups_request *)(req)))
#define TRACE(...) ((void)0)
''' + section(security, 'NTSTATUS WINAPI NtQueryInformationToken(', '    case TokenUser:') + section(
    security, '    case TokenGroups:', '    case TokenPrimaryGroup:') + section(
    security, '    case TokenPrivileges:', '    case TokenOwner:') + r'''
    default: assert(0);
    }
    return status;
}
#undef wine_server_call
static void check_groups(struct horizon_server_handle_entry *t)
{
    _Alignas(8) unsigned char storage[512];
    TOKEN_GROUPS *groups=(void *)storage;
    HANDLE token=(HANDLE)(uintptr_t)t->handle;
    ULONG n=0, size=0;
    t->access=0;
    assert(NtQueryInformationToken(token,TokenGroups,NULL,0,&n)==STATUS_ACCESS_DENIED && !n);
    assert(NtQueryInformationToken(NULL,TokenGroups,NULL,0,&n)==STATUS_INVALID_HANDLE && !n);
    t->access=TOKEN_QUERY;
    assert(NtQueryInformationToken(token,TokenGroups,NULL,0,&size)==STATUS_BUFFER_TOO_SMALL);
    assert(size==offsetof(TOKEN_GROUPS,Groups[7])+112);
    memset(storage,0xcc,sizeof(storage));
    assert(NtQueryInformationToken(token,TokenGroups,groups,size-1,&n)==STATUS_BUFFER_TOO_SMALL && n==size);
    assert(storage[0]==0xcc);
    assert(NtQueryInformationToken(token,TokenGroups,NULL,size,&n)==STATUS_ACCESS_VIOLATION);
    assert(!NtQueryInformationToken(token,TokenGroups,groups,size,&n) && n==size);
    assert(groups->GroupCount==7 && storage[size]==0xcc);
    unsigned char *p=(unsigned char *)&groups->Groups[7];
    for (unsigned i=0;i<groups->GroupCount;i++) {
        SID *sid=groups->Groups[i].Sid;
        assert((void *)sid==p && sid->Revision==1 && (groups->Groups[i].Attributes & SE_GROUP_ENABLED));
        if (i==4) assert(sid->SubAuthorityCount==5 && sid->SubAuthority[4]==DOMAIN_GROUP_RID_USERS);
        if (i==5) assert(sid->SubAuthorityCount==2 && sid->SubAuthority[1]==DOMAIN_ALIAS_RID_USERS);
        p+=offsetof(SID,SubAuthority[sid->SubAuthorityCount]);
    }
    assert(p==storage+size);
    assert(!NtQueryInformationToken((HANDLE)(intptr_t)-4,TokenLogonSid,groups,sizeof(storage),&n));
    assert(groups->GroupCount==1 && n==offsetof(TOKEN_GROUPS,Groups[1])+20);
    assert((groups->Groups[0].Attributes & SE_GROUP_LOGON_ID)==SE_GROUP_LOGON_ID);
    assert(((SID *)groups->Groups[0].Sid)->SubAuthority[0]==SECURITY_LOGON_IDS_RID);
    puts("Token group sizing, access checks, SID packing and logon filtering passed");
}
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
static void check_process(struct horizon_server_handle_entry *p, unsigned other)
{
    WCHAR original[]={'\\','?','?','\\','C',':','\\',0x2122,'\\','a','.','e','x','e'};
    WCHAR path[sizeof(original)/sizeof(WCHAR)];
    memcpy(path,original,sizeof(path));
    UNICODE_STRING nt={sizeof(path),sizeof(path),path};
    struct get_process_image_name_request q={.handle=p->handle,.win32=1};
    struct read_process_memory_request r={.handle=p->handle,.addr=(uintptr_t)readable};
    unsigned winlen=sizeof(original)-4*sizeof(WCHAR);
#define image() horizon_server_handle_get_process_image_name(&conn,msg(&q))
#define read_mem() horizon_server_handle_read_process_memory(&conn,msg(&r))
    horizon_record_process_image(&nt);
    memset(path,0,sizeof(path)); /* guest changes must not affect the saved name */
    image(); assert(err==STATUS_ACCESS_DENIED);
    q.handle=other;
    image(); assert(err==STATUS_OBJECT_TYPE_MISMATCH);
    q.handle=HORIZON_CURRENT_PROCESS_HANDLE;
    q.__header.reply_size=winlen-1;
    image(); assert(err==STATUS_BUFFER_TOO_SMALL && !response.reply_header.reply_size);
    assert(response.get_process_image_name_reply.len==winlen);
    q.handle=p->handle;
    p->access=PROCESS_QUERY_LIMITED_INFORMATION;
    q.__header.reply_size=winlen;
    image(); assert(!err && response.reply_header.reply_size==winlen && !memcmp(payload,original+4,winlen));
    q.pid=conn.pid+1;
    image(); assert(err==STATUS_INVALID_CID);
    q.pid=conn.pid; q.handle=0; q.win32=0; q.__header.reply_size=sizeof(original);
    image(); assert(!err && response.reply_header.reply_size==sizeof(original) && !memcmp(payload,original,sizeof(original)));
    r.__header.reply_size=sizeof(readable);
    read_mem(); assert(err==STATUS_ACCESS_DENIED && !reads);
    r.handle=other;
    read_mem(); assert(err==STATUS_OBJECT_TYPE_MISMATCH && !reads);
    r.handle=0;
    read_mem(); assert(err==STATUS_INVALID_HANDLE && !reads);
    r.handle=p->handle;
    p->access=PROCESS_VM_READ;
    read_mem(); assert(!err && reads==1 && response.reply_header.reply_size==sizeof(readable));
    assert(!memcmp(payload,readable,sizeof(readable)));
    r.__header.reply_size++;
    read_mem(); assert(err==STATUS_PARTIAL_COPY && reads==2 && !response.reply_header.reply_size);
    r.addr=UINTPTR_MAX;
    read_mem(); assert(err==STATUS_PARTIAL_COPY && reads==2 && !response.reply_header.reply_size);
    r.__header.reply_size=0;
    read_mem(); assert(!err && reads==2 && !response.reply_header.reply_size);
    p->access=0;
#undef image
#undef read_mem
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
    check_process(p,t->handle);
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
    check_groups(t);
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
    /* A second process can reuse the same numeric slot with a different
     * object type and access mask. Both rows must survive enumeration. */
    struct handle_table child_table={.count=32,.last=-1};
    struct process child={.handles=&child_table,.id=80,.parent_id=76};
    horizon_root_process.next=request_owner=&child;
    assert(horizon_find_process_locked(80)==&child);
    struct horizon_server_handle_entry *other=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT);
    assert(other && other->handle==f->handle);
    other->access=EVENT_MODIFY_STATE;
    request_owner=NULL;
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(err==STATUS_BUFFER_TOO_SMALL && response.get_system_handles_reply.count==5);
    req.__header.reply_size=5*sizeof(*handles);
    horizon_server_handle_system_handles(&conn,msg(&req));
    assert(!err && handles[0].owner==76 && handles[4].owner==80);
    assert(handles[0].handle==handles[4].handle && handles[4].access==EVENT_MODIFY_STATE);
    assert(handles[4].type==horizon_query_type_index(HORIZON_SERVER_OBJECT_EVENT));
    request_owner=&child;
    release(other);
    horizon_root_process.next=request_owner=NULL;
    free(child_table.entries);
    req.__header.reply_size=4*sizeof(*handles);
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

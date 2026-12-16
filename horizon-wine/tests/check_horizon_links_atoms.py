"""Exercise Horizon object directories, named objects, links and global atoms."""
from pathlib import Path
import tempfile
import subprocess

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
source = (unix / 'horizon.c').read_text()


def section(first, last):
    start = source.index(first)
    return source[start:source.index(last, start)]


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#define __SWITCH2__ 1
#include "horizon_runtime_paths.h"
#include "horizon_object_dirs.h"
#define HORIZON_STATUS_ACCESS_DENIED STATUS_ACCESS_DENIED
#define HORIZON_STATUS_INVALID_HANDLE STATUS_INVALID_HANDLE
#define HORIZON_STATUS_INVALID_PARAMETER STATUS_INVALID_PARAMETER
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH STATUS_OBJECT_TYPE_MISMATCH
#define HORIZON_STATUS_OBJECT_NAME_NOT_FOUND STATUS_OBJECT_NAME_NOT_FOUND
#define HORIZON_STATUS_OBJECT_NAME_EXISTS STATUS_OBJECT_NAME_EXISTS
#define HORIZON_STATUS_NO_MEMORY STATUS_NO_MEMORY
#define HORIZON_STATUS_SUCCESS STATUS_SUCCESS
#define horizon_trace(...) ((void)0)
#include "horizon_atoms.h"
WCHAR horizon_atom_lower(WCHAR c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    return c == 0x00c5 ? 0x00e5 : c;
}
struct horizon_server_connection { int reply_fd; };
struct horizon_server_object {
    int type, directory;
    const char *link_target;
    unsigned rootdir, global_name, name_len;
    unsigned char *name;
};
struct horizon_server_handle_entry {
    unsigned handle, access;
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *next;
};
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_connection conn;
static struct horizon_server_object objects[48];
static struct horizon_server_handle_entry handles[48];
static unsigned used;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static union generic_reply reply;
static WCHAR payload[256];
static int reports;
static void wine_nx_runtime_trace(const char *line)
{
    static const char *expected[] = {
        "[NT-LINK] missing_drives=D other_misses=6 dropped=0",
        "[NT-LINK-MISS] count=1 namespace=BaseNamedObjects name=C:",
        "[NT-LINK-MISS] count=1 namespace=other name=<empty>",
        "[NT-LINK-MISS] count=2 namespace=DosDevices name=Other",
        "[NT-LINK-MISS] count=1 namespace=Device name=Bad?Name",
        "[NT-LINK-MISS] count=1 namespace=other name=Leaf"
    };
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(reports < (int)ARRAY_SIZE(expected) && !strcmp(line,expected[reports]));
    ++reports;
}
static int FindDevice(const char *s) { return !strcmp(s,"ums2:") ? 0 : -1; }
static struct horizon_server_handle_entry *horizon_server_find_handle_locked(unsigned h)
{
    return h && h <= used ? &handles[h-1] : NULL;
}
static struct horizon_server_handle_entry *horizon_server_create_handle_locked(int type)
{
    unsigned i = used++;
    assert(i < ARRAY_SIZE(handles));
    objects[i].type = type;
    handles[i] = (struct horizon_server_handle_entry){i+1, 0, &objects[i],horizon_server_handles};
    horizon_server_handles = &handles[i];
    return &handles[i];
}
static struct horizon_server_handle_entry *horizon_server_create_handle_for_object_locked(struct horizon_server_object *obj)
{
    struct horizon_server_handle_entry *entry=horizon_server_create_handle_locked(obj->type);
    entry->object=obj;
    return entry;
}
static unsigned horizon_mapped_access(int type,unsigned a) { (void)type; return a; }
static void horizon_inherit_handle_locked(unsigned h, unsigned a) { (void)h; (void)a; }
static void horizon_server_unlink_handle_locked(struct horizon_server_handle_entry *entry) { assert(0); }
static int horizon_server_write_reply(int fd, const void *buf, size_t n, const void *extra, size_t len)
{
    assert(!fd && n <= sizeof(reply) && len <= sizeof(payload));
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    memset(&reply,0,sizeof(reply));
    memcpy(&reply,buf,n);
    assert(reply.reply_header.reply_size == len);
    if (len) memcpy(payload,extra,len);
    return 0;
}
static int horizon_server_write_status(int fd, unsigned status)
{
    struct reply_header hdr = {status,0};
    return horizon_server_write_reply(fd,&hdr,sizeof(hdr),NULL,0);
}
''' + section('enum horizon_server_object_type\n','#include "horizon_completion.h"') + section(
    'struct horizon_object_name\n','C_ASSERT( offsetof(struct create_named_pipe_request') + section(
    'static unsigned int horizon_server_parse_object_attributes(', 'static unsigned int horizon_server_object_attributes_size(') + section(
    'static int horizon_utf16_name_equals( const unsigned char *,', 'static unsigned int horizon_server_create_object_handle(') + section(
    'static int horizon_server_handle_open_named_object(', 'static unsigned int horizon_drive_mask(') + section(
    'static unsigned int horizon_link_read_access(', 'static unsigned int horizon_token_map_access(') + section(
    'static unsigned char horizon_ascii_tolower(', 'static int horizon_utf16_name_equals_ascii(') + section(
    'static unsigned int horizon_drive_mask(', '/* NtQueryDirectoryObject */') + section(
    'static int horizon_server_handle_atoms(', 'static unsigned int horizon_server_create_winstation_locked(') + r'''
''' + section('struct horizon_window_property\n','struct horizon_input_message\n') + section(
    'struct horizon_user_class\n','\n};') + r'''
};
#define TRACE(...) ((void)0)
static struct horizon_user_class *horizon_classes;
static struct horizon_user_window { struct horizon_window_property *properties; } win;
static struct horizon_user_window *horizon_server_find_window_locked(unsigned hwnd) { return hwnd == 1 ? &win : NULL; }
static shared_object_t shared;
static unsigned horizon_server_alloc_shared_object_locked(size_t size, struct obj_locator *loc)
{
    assert(size <= sizeof(class_shm_t));
    loc->id = 1;
    loc->offset = 0;
    return 0;
}
static shared_object_t *horizon_server_shared_object_locked(struct obj_locator loc) { return &shared; }
static unsigned horizon_server_flush_session_range_locked(size_t offset, size_t size) { return 0; }
''' + section('static struct horizon_window_property *horizon_server_find_window_property_locked(',
              'static int horizon_server_handle_get_window_properties(') + section(
    'static struct horizon_user_class *horizon_server_find_class_locked(', 'static int horizon_server_is_desktop_class(') + section(
    'static unsigned int horizon_utf16_from_ascii(', '\n}') + '\n}\n' + section(
    'static unsigned int horizon_server_class_name_from_request_locked(', 'static unsigned int horizon_server_class_private_size(') + r'''
#define error_code (reply.reply_header.error)
#define msg(ptr) ((const unsigned char *)(ptr))
static unsigned wide(WCHAR *out, const char *name)
{
    assert(strlen(name)<96);
    for (unsigned i=0;name[i];i++) out[i]=name[i];
    return 2*strlen(name);
}
static unsigned directory(unsigned root, const char *name, unsigned expected)
{
    struct open_directory_request req={.rootdir=root};
    WCHAR buf[96];
    horizon_server_handle_open_directory(&conn,msg(&req),msg(buf),wide(buf,name));
    assert(error_code==expected);
    return reply.open_directory_reply.handle;
}
static struct horizon_server_object *named(int create,int type,unsigned root,const char *label,
                                           unsigned flags,unsigned expected)
{
    struct { struct object_attributes attr; WCHAR text[96]; } buf={0};
    buf.attr.rootdir=root;
    buf.attr.attributes=flags;
    buf.attr.name_len=wide(buf.text,label);
    if (create)
    {
        struct horizon_object_name name;
        struct horizon_server_handle_entry *entry;
        assert(!horizon_server_parse_object_attributes(msg(&buf),sizeof(buf.attr)+buf.attr.name_len,&name));
        pthread_mutex_lock(&horizon_server_objects_mutex);
        unsigned status=horizon_server_create_named_object_handle_locked(type,&name,&entry);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(status==expected);
        return entry ? entry->object : NULL;
    }
    struct open_event_request req={.rootdir=root,.attributes=flags};
    horizon_server_handle_open_named_object(&conn,msg(&req),msg(buf.text),buf.attr.name_len,type);
    assert(error_code==expected);
    unsigned h=reply.open_event_reply.handle;
    assert(!!h==!expected);
    return h ? horizon_server_find_handle_locked(h)->object : NULL;
}
static unsigned open_link(unsigned root, unsigned access, const char *name, unsigned expected)
{
    struct open_symlink_request req = {.rootdir=root, .access=access};
    WCHAR w[64];
    for (unsigned i=0; name[i]; ++i) w[i]=name[i];
    horizon_server_handle_open_symlink(&conn,msg(&req),msg(w),2*strlen(name));
    assert(error_code == expected);
    assert(!!reply.open_symlink_reply.handle == !expected);
    return reply.open_symlink_reply.handle;
}
static void query(unsigned h, unsigned limit, unsigned expected, const char *name)
{
    struct query_symlink_request req = {.handle=h};
    req.__header.reply_size = limit;
    horizon_server_handle_query_symlink(&conn,msg(&req));
    assert(error_code == expected && reply.query_symlink_reply.total == 2*strlen(name));
    assert(reply.reply_header.reply_size == (expected ? 0 : 2*strlen(name)));
    if (!expected) for (unsigned i=0; name[i]; ++i) assert(payload[i]==name[i]);
}
static void atom_request(int op, const void *name, unsigned len)
{
    union generic_request req = {0};
    req.request_header.req = op;
    req.request_header.request_size = len;
    horizon_server_handle_atoms(&conn,msg(&req),name,len);
}
static unsigned atom(char c, int add, unsigned expected)
{
    WCHAR name[] = {c,'x'};
    atom_request(add ? REQ_add_atom : REQ_find_atom,name,sizeof(name));
    assert(error_code == expected);
    return reply.add_atom_reply.atom;
}
static void drop(unsigned id, unsigned expected)
{
    struct delete_atom_request req = {.__header.req=REQ_delete_atom,.atom=id};
    horizon_server_handle_atoms(&conn,msg(&req),NULL,0);
    assert(error_code == expected);
}
int main(void)
{
    assert(REQ_add_atom==107 && REQ_find_atom==109);
    struct horizon_server_handle_entry *dir = horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_DIRECTORY);
    dir->object->directory = HORIZON_OBJECT_DIR_DOS_DEVICES;
    unsigned c = open_link(0,1,"\\DosDevices\\c:",0);
    const char *target = "\\??\\unixsdmc:\\switch\\wine\\drive_c";
    query(c,2,STATUS_BUFFER_TOO_SMALL,target);
    query(c,2*strlen(target),0,target);
    query(open_link(dir->handle,0x80000000,"F:",0),64,0,"\\??\\unixums2:");
    query(open_link(0,1,"\\GLOBAL??\\Z:",0),64,0,"\\??\\unixsdmc:");
    query(open_link(0,1,"\\DosDevices",0),6,0,"\\??");
    query(open_link(0,1,"\\DosDevices\\GLOBAL",0),4,STATUS_BUFFER_TOO_SMALL,"\\??");
    query(open_link(dir->handle,1,"Global",0),6,0,"\\??");
    query(open_link(0,1,"\\??\\globalroot",0),0,0,"");
    query(open_link(0,1,"\\??\\GlObAl\\c:",0),128,0,target);
    query(open_link(dir->handle,1,"Global\\c:",0),128,0,target);
    query(open_link(0,1,"\\GLOBAL??\\pipe",0),64,0,"\\Device\\NamedPipe");
    query(open_link(dir->handle,1,"PIPE",0),64,0,"\\Device\\NamedPipe");
    unsigned char listing[512];
    unsigned size, count, total;
    assert(!horizon_object_dir_entries(HORIZON_OBJECT_DIR_DOS_DEVICES,horizon_drive_mask(),0,~0u,
                                       sizeof(listing),listing,&size,&count,&total));
    assert(count==6 && size==244 && total==196);
    assert(!memcmp(listing+3*36+8,"G\0l\0o\0b\0a\0l\0",12));
    assert(!horizon_object_dir_entries(HORIZON_OBJECT_DIR_DOS_DEVICES,horizon_drive_mask(),5,1,
                                       sizeof(listing),listing,&size,&count,&total));
    assert(count==1 && size==40 && !memcmp(listing+8,"P\0I\0P\0E\0",8));
    query(open_link(0,0,"\\??\\C:",0),64,STATUS_ACCESS_DENIED,"");
    query(dir->handle,64,STATUS_OBJECT_TYPE_MISMATCH,"");
    query(99,64,STATUS_INVALID_HANDLE,"");
    open_link(0,1,"\\??\\D:",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"\\DosDevices\\Global\\D:",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"\\BaseNamedObjects\\C:",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"\\??\\Other",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(dir->handle,1,"Other",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"\\Device\\Bad\nName",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,1,"\\Private\\Parent\\Leaf",STATUS_OBJECT_NAME_NOT_FOUND);
    open_link(0,2,"\\??\\C:",STATUS_ACCESS_DENIED);
    open_link(c,1,"Z:",STATUS_OBJECT_TYPE_MISMATCH);
    open_link(99,1,"Z:",STATUS_INVALID_HANDLE);
    wine_nx_report_startup_links();
    assert(reports==6);
    /* A full table still counts known names. Unknown nested paths never
     * expose their parent components, even when the leaf is too long. */
    WCHAR long_leaf[140];
    for (unsigned i=0; i<ARRAY_SIZE(long_leaf); ++i) long_leaf[i]='X';
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_note_link_miss_locked("other",msg(long_leaf),sizeof(long_leaf));
    assert(strstr(horizon_link_misses[5].label,"..."));
    for (unsigned i=0;i<11;++i)
    {
        WCHAR letter='a'+i;
        horizon_note_link_miss_locked("other",msg(&letter),sizeof(letter));
    }
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    open_link(dir->handle,1,"Other",STATUS_OBJECT_NAME_NOT_FOUND);
    assert(horizon_dropped_link_misses==1 && horizon_link_misses[2].count==3);
    unsigned local=directory(0,"\\Sessions\\1\\BaseNamedObjects",0);
    unsigned global=directory(local,"Global",0);
    unsigned local2=directory(local,"Local",0);
    directory(0,"\\Sessions\\99\\BaseNamedObjects",STATUS_OBJECT_NAME_NOT_FOUND);
    directory(c,"Local",STATUS_OBJECT_TYPE_MISMATCH);
    query(open_link(local,1,"Local",0),128,0,"\\Sessions\\1\\BaseNamedObjects");
    query(open_link(local,1,"Global",0),128,0,"\\BaseNamedObjects");
    query(open_link(global,1,"Local",0),128,0,"\\BaseNamedObjects");
    int event=HORIZON_SERVER_OBJECT_EVENT, mutex=HORIZON_SERVER_OBJECT_MUTEX;
    struct horizon_server_object *a_local=named(1,event,local,"Ready",0,0);
    assert(named(0,event,local2,"Local\\Ready",0,0)==a_local);
    assert(named(0,event,0,"\\Sessions\\1\\BaseNamedObjects\\Ready",0,0)==a_local);
    assert(!named(0,event,local,"ready",0,STATUS_OBJECT_NAME_NOT_FOUND));
    assert(named(0,event,local,"ready",OBJ_CASE_INSENSITIVE,0)==a_local);
    assert(!named(0,mutex,local,"Ready",0,STATUS_OBJECT_TYPE_MISMATCH));
    assert(!named(0,event,global,"Ready",0,STATUS_OBJECT_NAME_NOT_FOUND));
    struct horizon_server_object *a_global=named(1,mutex,local,"Global\\Ready",0,0);
    assert(a_global!=a_local && named(0,mutex,global,"Ready",0,0)==a_global);
    assert(named(0,mutex,0,"\\BaseNamedObjects\\Ready",0,0)==a_global);
    assert(named(1,mutex,global,"ready",OBJ_CASE_INSENSITIVE,STATUS_OBJECT_NAME_EXISTS)==a_global);
    assert(named(0,event,0,"Ready",0,0)==a_local);
    free(a_local->name);
    free(a_global->name);
    WCHAR system[] = {'S','y','s','t','e','m'};
    atom_request(REQ_find_atom,system,sizeof(system));
    assert(!error_code && reply.find_atom_reply.atom == 0xc009);
    WCHAR number[] = {'#','1','2','3'};
    atom_request(REQ_add_atom,number,sizeof(number));
    assert(!error_code && reply.add_atom_reply.atom == 123);
    WCHAR user[] = {'U','S','E','R','3','2'};
    atom_request(REQ_add_user_atom,user,sizeof(user));
    assert(!error_code && reply.add_user_atom_reply.atom == 0xc001);
    struct get_user_atom_name_request lookup = {.__header.req=REQ_get_user_atom_name,
                                                .__header.reply_size=sizeof(user),.atom=0xc001};
    horizon_server_handle_atoms(&conn,msg(&lookup),NULL,0);
    assert(!error_code && reply.get_user_atom_name_reply.total == sizeof(user));
    assert(!memcmp(payload,user,sizeof(user)));
    atom_request(REQ_find_atom,user,sizeof(user));
    assert(error_code == STATUS_OBJECT_NAME_NOT_FOUND);
    WCHAR upper[] = {0xc5}, lower[] = {0xe5};
    unsigned id, ref;
    assert(!horizon_user_atom(upper,2,1,&id) && id > 0xc001);
    assert(!horizon_grab_user_atom(id,&ref) && ref == id);
    horizon_release_user_atom(id);
    assert(!horizon_user_atom(lower,2,0,&ref) && ref == id);
    horizon_release_user_atom(id);
    assert(horizon_user_atom(lower,2,0,&ref) == STATUS_OBJECT_NAME_NOT_FOUND);
    /* Repeated registration and property updates must not leak atom references. */
    struct { struct class_info info; WCHAR name[4]; } desc = {.name={'T','e','s','t'}};
    struct create_class_request create = {0};
    struct destroy_class_request destroy = {0};
    horizon_server_handle_create_class(&conn,msg(&create),msg(&desc),sizeof(desc));
    assert(!error_code && reply.create_class_reply.atom >= 0xc001);
    destroy.atom = reply.create_class_reply.atom;
    horizon_server_handle_create_class(&conn,msg(&create),msg(&desc),sizeof(desc));
    assert(error_code == 0xc0010582u);
    struct set_window_property_request set = {.window=1,.data=42};
    struct get_window_property_request get = {.window=1,.atom=destroy.atom};
    horizon_server_handle_set_window_property(&conn,msg(&set),msg(desc.name),sizeof(desc.name));
    assert(!error_code);
    set.data = 55;
    horizon_server_handle_set_window_property(&conn,msg(&set),msg(desc.name),sizeof(desc.name));
    assert(!error_code);
    horizon_server_handle_destroy_class(&conn,msg(&destroy),NULL,0);
    assert(!error_code && !horizon_classes);
    assert(!horizon_user_atom(desc.name,sizeof(desc.name),0,&ref) && ref == get.atom);
    get.atom += 0x10000;
    horizon_server_handle_get_window_property(&conn,msg(&get),NULL,0,0);
    assert(!error_code && !reply.get_window_property_reply.data);
    get.atom = destroy.atom;
    horizon_server_handle_get_window_property(&conn,msg(&get),NULL,0,1);
    assert(!error_code && reply.get_window_property_reply.data == 55 && !win.properties);
    assert(horizon_user_atom(desc.name,sizeof(desc.name),0,&ref) == STATUS_OBJECT_NAME_NOT_FOUND);
    assert(!atom('a',0,STATUS_OBJECT_NAME_NOT_FOUND));
    unsigned a=atom('A',1,0), b=atom('B',1,0);
    assert(a==0xc018 && b==a+1 && atom('a',1,0)==a && atom('a',0,0)==a);
    struct get_atom_information_request info = {.__header.req=REQ_get_atom_information,.atom=a};
    info.__header.reply_size = 2;
    horizon_server_handle_atoms(&conn,msg(&info),NULL,0);
    assert(!error_code && reply.get_atom_information_reply.total==4 && reply.reply_header.reply_size==2);
    assert(reply.get_atom_information_reply.count==2 && !reply.get_atom_information_reply.pinned && payload[0]=='A');
    drop(a,0);
    assert(atom('a',0,0)==a);
    drop(a,0);
    drop(a,STATUS_INVALID_HANDLE);
    horizon_server_handle_atoms(&conn,msg(&info),NULL,0);
    assert(error_code==STATUS_INVALID_HANDLE);
    assert(!atom('a',0,STATUS_OBJECT_NAME_NOT_FOUND) && atom('c',1,0)==a && atom('B',0,0)==b);
    drop(b,0);
    drop(a,0);
    drop(0xc000,STATUS_INVALID_HANDLE);
    atom_request(REQ_add_atom,NULL,0);
    assert(error_code==STATUS_OBJECT_NAME_INVALID);
    atom_request(REQ_add_atom,msg("x"),1);
    assert(error_code==STATUS_INVALID_PARAMETER);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['python3',root/'horizon-wine/tools/wine_server_atom.py',Path(d)/'wine_server_atom.inc'],check=True)
    subprocess.run(['cc', '-I'+d, str(unix/'horizon_atoms.c'), '-fno-sanitize-recover=all', '-std=gnu11', '-D__WINESRC__', '-D_WIN64', '-I'+str(root/'include'),
                    '-I'+str(unix), '-pthread', '-fsanitize=address,undefined', '-x', 'c', '-',
                    '-o', 'test'], cwd=d, input=fixture, text=True, check=True)
    subprocess.run(['./test'], cwd=d, check=True)

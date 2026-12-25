#!/usr/bin/env python3
"""Exercise the actual Wine client and Horizon server for mapped filenames."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
server = (unix / 'horizon.c').read_text()
vm = (unix / 'virtual.c').read_text()
wire = (root / 'include/wine/server_protocol.h').read_text()


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


fixture = r'''
#include <assert.h>
#define grab_object(o) (++(o)->refs)
#define release_object(o) do { if (!--(o)->refs) horizon_server_free_object(o); } while (0)
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include "horizon_runtime_paths.h"
#define __SWITCH2__ 1
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
typedef uint16_t WCHAR;
typedef unsigned int data_size_t, obj_handle_t, HANDLE;
typedef uint64_t client_ptr_t;
typedef size_t SIZE_T;
typedef const void *LPCVOID;
typedef struct { struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } SectionFileName; } MEMORY_SECTION_NAME;
enum { STATUS_SUCCESS, STATUS_BUFFER_OVERFLOW, STATUS_INVALID_HANDLE, STATUS_ACCESS_DENIED,
       STATUS_INVALID_ADDRESS, STATUS_OBJECT_TYPE_MISMATCH, STATUS_FILE_INVALID, STATUS_NO_MEMORY,
       STATUS_NAME_TOO_LONG, STATUS_ACCESS_VIOLATION, STATUS_INFO_LENGTH_MISMATCH, STATUS_NOT_SUPPORTED };
#define PROCESS_QUERY_INFORMATION 0x400
#define HORIZON_CURRENT_PROCESS_HANDLE 0xffffffffu
#define HORIZON_SERVER_OBJECT_PROCESS 1
struct horizon_server_connection { unsigned pid; int reply_fd; };
static int horizon_process, other_process;
struct horizon_server_object { int type, refs; char *file_name; int *process; };
struct horizon_server_handle_entry { struct horizon_server_object *object; unsigned access; };
static struct horizon_server_object process = { .type = HORIZON_SERVER_OBJECT_PROCESS, .process = &horizon_process };
static struct horizon_server_handle_entry handle = { &process, PROCESS_QUERY_INFORMATION };
static struct horizon_server_handle_entry *horizon_server_find_handle_locked(unsigned h)
{ return h == 42 ? &handle : NULL; }
static void horizon_server_free_object(struct horizon_server_object *obj) { (void)obj; abort(); }
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned ntdll_umbstowcs(const char *src, unsigned len, WCHAR *out, unsigned cap)
{
    unsigned n = 0;
    assert(len <= cap);
    for (unsigned i = 0; i < len; ++i)
    {
        if ((unsigned char)src[i] == 0xc3 && i+1 < len && (unsigned char)src[i+1] == 0xa9)
            out[n++] = 0xe9, i++;
        else out[n++] = (unsigned char)src[i];
    }
    return n;
}
''' + section(wire, 'struct request_header\n', 'struct request_max_size\n') + section(
    wire, 'struct get_mapping_filename_request\n', 'struct thread_info\n') + r'''
static struct get_mapping_filename_reply result;
static void *output;
static int horizon_server_write_reply(int fd, const void *reply, size_t size, const void *data, size_t bytes)
{
    assert(fd == 7 && size == sizeof(result));
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    memcpy(&result, reply, size);
    assert(result.__header.reply_size == bytes);
    if (result.__header.error) assert(!bytes);
    if (bytes) memcpy(output, data, bytes);
    return 0;
}
''' + section(server, 'struct horizon_image_view\n', '/* Keep the identity of the open file') + section(
    server, 'static unsigned int horizon_mapping_nt_name(', '\n#endif') + r'''
static struct horizon_server_connection connection = { 12, 7 };
static unsigned call(struct get_mapping_filename_request *request)
{
    assert(!horizon_server_handle_get_mapping_filename(&connection, (unsigned char *)request));
    return result.__header.error;
}
#define SERVER_START_REQ(x) { struct get_mapping_filename_request request = {0}, *req = &request; \
    struct get_mapping_filename_reply *reply = &result;
#define SERVER_END_REQ }
#define wine_server_set_reply(req,buf,len) (output=(buf), (req)->__header.reply_size=(len))
#define wine_server_call(req) call(req)
#define wine_server_obj_handle(h) (h)
#define wine_server_client_ptr(p) ((uintptr_t)(p))
''' + section(vm, 'static unsigned int get_memory_section_name(', 'static unsigned int get_memory_image_info(') + r'''
static struct { MEMORY_SECTION_NAME info; WCHAR data[256]; } buf;
static size_t needed;
static unsigned query(unsigned h, uintptr_t addr, size_t len)
{
    memset(&buf, 0x55, sizeof(buf));
    return get_memory_section_name(h, (void *)addr, &buf.info, len, &needed);
}
static void check_path(uintptr_t addr, const WCHAR *expected, size_t bytes)
{
    size_t size = sizeof(buf.info) + bytes;
    assert(query(42,addr,0) == STATUS_INFO_LENGTH_MISMATCH && needed == size);
    assert(query(42,addr,size-1) == STATUS_BUFFER_OVERFLOW && needed == size);
    assert(buf.data[0] == 0x5555);
    assert(!query(HORIZON_CURRENT_PROCESS_HANDLE,addr,size) && needed == size);
    assert(buf.info.SectionFileName.Buffer == buf.data);
    assert(buf.info.SectionFileName.Length == bytes-2 && buf.info.SectionFileName.MaximumLength == bytes);
    assert(!memcmp(buf.data,expected,bytes) && buf.data[bytes/2] == 0x5555);
}
#define CHECK(addr,path) check_path(addr,u##path,sizeof(u##path))
int main(void)
{
    struct horizon_image_view *v = calloc(1,sizeof(*v));
    struct horizon_server_object live = { .refs = 2, .file_name = "ums4:/Dir/Game.exe" };
    v->pid = 12;
    v->base = 0x7fcc0000;
    v->size = 0x5000;
    v->path = strdup(WINE_NX_RUNTIME_DRIVE_C "/windows/system32/crypt32.dll");
    horizon_image_views = v;
    CHECK(v->base,"\\??\\C:\\windows\\system32\\crypt32.dll");
    CHECK(v->base+v->size-1,"\\??\\C:\\windows\\system32\\crypt32.dll");
    assert(query(42,v->base-1,sizeof(buf)) == STATUS_INVALID_ADDRESS);
    assert(query(42,v->base+v->size,sizeof(buf)) == STATUS_INVALID_ADDRESS);
    assert(query(9,v->base,sizeof(buf)) == STATUS_INVALID_HANDLE);
    process.process = &other_process;
    assert(query(42,v->base,sizeof(buf)) == STATUS_NOT_SUPPORTED);
    process.process = &horizon_process;
    handle.access = 0x1000;
    assert(query(42,v->base,sizeof(buf)) == STATUS_ACCESS_DENIED);
    handle.access = PROCESS_QUERY_INFORMATION;
    process.type = 0;
    assert(query(42,v->base,sizeof(buf)) == STATUS_OBJECT_TYPE_MISMATCH);
    process.type = HORIZON_SERVER_OBJECT_PROCESS;
    v->pid++;
    assert(query(42,v->base,sizeof(buf)) == STATUS_INVALID_ADDRESS);
    v->pid--;
    free(v->path);
    v->path = strdup(WINE_NX_RUNTIME_DRIVE_C "2/caf\xc3\xa9.dat");
    v->data_file = 1;
    assert(horizon_server_find_image_view_locked(12,v->base) == v);
    CHECK(v->base+32,"\\??\\Z:\\switch\\wine\\drive_c2\\caf\u00e9.dat");
    free(v->path);
    v->path = malloc(33001);
    memset(v->path, 'x', 33000);
    memcpy(v->path, "sdmc:/", 6);
    v->path[33000] = 0;
    assert(query(42,v->base,sizeof(buf)) == STATUS_NAME_TOO_LONG);
    v->data_file = 0;
    v->mapping = &live;
    CHECK(v->base,"\\??\\H:\\Dir\\Game.exe");
    live.file_name = NULL;
    assert(query(42,v->base,sizeof(buf)) == STATUS_FILE_INVALID);
    horizon_server_remove_image_view_locked(12,v->base);
    assert(live.refs == 1 && query(42,0x7fcc0000,sizeof(buf)) == STATUS_INVALID_ADDRESS);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'mapping.c'
    exe = Path(tmp) / 'mapping'
    source.write_text(fixture)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(unix),
                    '-fsanitize=address,undefined', str(source), '-pthread', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('Mapped filename client/server checks passed')

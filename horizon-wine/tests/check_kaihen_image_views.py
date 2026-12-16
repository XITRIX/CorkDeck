"""Exercise the Horizon image-view ownership code with real host descriptors."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/horizon.c").read_text()
start = source.index("struct horizon_image_view\n{")
end = source.index("static int horizon_server_handle_map_image_view", start)
section = source.index("/* Fileless sections track")
handler = source[section:source.index("static int horizon_server_handle_map_view(", section)]
fixture = r"""
#include <assert.h>
#define grab_object(o) (++(o)->refs)
#define release_object(o) do { if (!--(o)->refs) horizon_server_free_object(o); } while (0)
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#define WINE_NX_KAIHEN_VM 1
static int guest = 1;
static int horizon_uses_kaihen_guest_vm(void) { return guest; }
static int horizon_unix_path_equal(const char *a,const char *b) { return !strcasecmp(a,b); }
struct horizon_server_object {
    int refs, file_fd, name_len;
    struct { int shared; } pe;
    char *file_name;
};
static void horizon_server_free_object(struct horizon_server_object *obj) {
    assert(!obj->refs);
    assert(!close(obj->file_fd));
    free(obj->file_name);
    free(obj);
}
#include <pthread.h>
#define __SWITCH2__ 1
#define HORIZON_STATUS_SUCCESS 0u
#define HORIZON_STATUS_NOT_SAME_DEVICE 0xc00000d4u
#define HORIZON_STATUS_NOT_MAPPED_VIEW 0xc0000019u
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
struct horizon_session_view { unsigned long long base; struct horizon_session_view *next; };
static struct horizon_session_view *horizon_session_views;
struct is_same_mapping_request { unsigned long long base1, base2; };
struct horizon_server_connection { unsigned pid; int reply_fd; };
static unsigned int response;
static int horizon_server_write_status(int fd,unsigned int status) { response=status; return 0; }
static void wine_nx_runtime_trace(const char *msg) { assert(strstr(msg,"mapping comparison")); }
""" + source[start:end] + handler + r"""
static unsigned int compare(unsigned long long first, unsigned long long second) {
    struct horizon_server_connection conn = {0};
    struct is_same_mapping_request req = {first,second};
    assert(!horizon_server_handle_is_same_mapping(&conn,(const unsigned char *)&req));
    return response;
}
static struct horizon_image_view *add(unsigned base, const char *path, int shared, int named) {
    struct horizon_server_object *o = calloc(1,sizeof(*o));
    struct horizon_image_view *v = calloc(1,sizeof(*v));
    o->file_fd = open(path,O_CREAT|O_RDONLY,0600);
    assert(o->file_fd >= 0);
    o->file_name = strdup(path);
    o->refs=1;
    o->pe.shared=shared;
    o->name_len=named;
    v->base=base;
    v->next=horizon_image_views;
    horizon_image_views=v;
    horizon_image_retain_identity(v,o);
    if (!--o->refs) horizon_server_free_object(o);
    return v;
}
int main(void) {
    struct horizon_image_view *a=add(1,"a",0,0);
    assert(!a->mapping && !link("a","alias"));
    assert(horizon_server_same_image_file_locked(a,add(2,"alias",0,0)));
    assert(!horizon_server_same_image_file_locked(a,add(3,"other",0,0)));
    /* Wine's test_NtAreMappedFilesTheSame: an image may be compared with
     * a data mapping of its file, but the reverse order is different. */
    struct horizon_image_view *data=add(513,"alias",0,0);
    data->data_file=1;
    assert(horizon_server_find_image_view_locked(0,513)==data);
    assert(!horizon_server_find_image_view_locked(1,513));
    assert(horizon_server_same_image_file_locked(a,data));
    assert(!horizon_server_same_image_file_locked(data,a));
    assert(!horizon_server_same_image_file_locked(horizon_server_find_image_view_locked(0,3),data));
    struct horizon_section_view section = {.base=514};
    struct horizon_session_view session = {.base=515};
    horizon_section_views=&section;
    horizon_session_views=&session;
    assert(compare(1,513)==HORIZON_STATUS_SUCCESS);
    assert(compare(513,1)==HORIZON_STATUS_NOT_SAME_DEVICE);
    assert(compare(1,3)==HORIZON_STATUS_NOT_SAME_DEVICE);
    assert(compare(1,514)==HORIZON_STATUS_NOT_SAME_DEVICE);
    assert(compare(515,1)==HORIZON_STATUS_NOT_SAME_DEVICE);
    assert(compare(514,515)==HORIZON_STATUS_NOT_SAME_DEVICE);
    assert(compare(516,1)==HORIZON_STATUS_NOT_MAPPED_VIEW);
    horizon_session_views=NULL;
    horizon_section_views=NULL;
    horizon_server_remove_image_view_locked(0,513);
    assert(compare(1,513)==HORIZON_STATUS_NOT_MAPPED_VIEW);
    assert(!horizon_server_find_image_view_locked(0,513));
    /* Reusing the same path for a different file must not match a live view. */
    assert(!rename("a","old"));
    assert(!horizon_server_same_image_file_locked(a,add(514,"a",0,0)));
    horizon_server_remove_image_view_locked(0,514);
    assert(!rename("old","a"));
    assert(add(4,"a",1,0)->mapping);
    assert(add(5,"a",0,1)->mapping);
    guest=0;
    assert(horizon_server_same_image_file_locked(a,add(6,"a",0,0)));
    assert(horizon_server_find_image_view_locked(0,6)->mapping);
    guest=1;
    for(unsigned i=7;i<=512;i++) assert(!add(i,"a",0,0)->mapping);
    for(unsigned i=1;i<=512;i++) horizon_server_remove_image_view_locked(0,i);
    assert(!horizon_image_views);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-x", "c", "-", "-o", "views"],
                   input=fixture, text=True, cwd=work, check=True)
    subprocess.run(["./views"], cwd=work, check=True)
print("512 views: identity, alias, shared, named, legacy and unmap checks passed")

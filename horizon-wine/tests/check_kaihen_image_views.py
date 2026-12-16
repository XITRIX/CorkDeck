"""Exercise the Horizon image-view ownership code with real host descriptors."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/horizon.c").read_text()
start = source.index("struct horizon_image_view\n{")
end = source.index("static int horizon_server_handle_map_image_view", start)
fixture = r"""
#include <assert.h>
#include <stdlib.h>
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
    int refs, file_fd, mapping_shared_file, name_len;
    char *file_name;
};
static void horizon_server_free_object(struct horizon_server_object *obj) {
    assert(!obj->refs);
    assert(!close(obj->file_fd));
    free(obj->file_name);
    free(obj);
}
""" + source[start:end] + r"""
static struct horizon_image_view *add(unsigned base, const char *path, int shared, int named) {
    struct horizon_server_object *o = calloc(1,sizeof(*o));
    struct horizon_image_view *v = calloc(1,sizeof(*v));
    o->file_fd = open(path,O_CREAT|O_RDONLY,0600);
    assert(o->file_fd >= 0);
    o->file_name = strdup(path);
    o->refs=1;
    o->mapping_shared_file=shared;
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

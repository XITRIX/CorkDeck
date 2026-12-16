"""Verify Wine's actual path and builtin selection functions on an offline layout."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/loader.c").read_text()
def function(signature):
    start = source.index(signature)
    return source[start:source.index("\n}",start)+2]

fixture = r"""
#include <sys/stat.h>
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#define __SWITCH2__ 1
#define max(a,b) ((a)>(b)?(a):(b))
#define FALSE 0
#define TRACE(...) ((void)0)
typedef int BOOL, NTSTATUS, SECTION_IMAGE_INFORMATION;
typedef size_t SIZE_T, ULONG_PTR;
typedef unsigned short USHORT;
enum loadorder { LO_DEFAULT, LO_NATIVE, LO_NATIVE_BUILTIN, LO_DISABLED, LO_BUILTIN, LO_BUILTIN_NATIVE };
enum {STATUS_DLL_NOT_FOUND=1, STATUS_IMAGE_ALREADY_LOADED, STATUS_NOT_SUPPORTED,
      IMAGE_FILE_MACHINE_ARM64, IMAGE_FILE_MACHINE_AMD64};
struct pe_mapping_info {
    struct { int wine_builtin,wine_fakedll,is_hybrid,machine; } image;
    int nt_name,exp_name;
};
static const char **dll_paths,*dll_dir="lib/wine",*build_dir;
static size_t dll_path_maxlen;
static int current_machine=IMAGE_FILE_MACHINE_ARM64,lookups;
static enum loadorder order;
#define get_load_order(...) order
#define is_system_dir_path(...) 1
#define find_builtin_dll(...) (lookups++,STATUS_DLL_NOT_FOUND)
""" + function("static void set_dll_path(void)") + "\n" + function("NTSTATUS load_builtin( struct pe_mapping_info") + r"""
static int load(int real,int fake,enum loadorder requested) {
    struct pe_mapping_info info={{real,fake,1,IMAGE_FILE_MACHINE_ARM64}};
    order=requested;
    return load_builtin(&info,0,NULL,NULL,NULL,0,0,0);
}
int main(void) {
    unsetenv("WINEDLLPATH");
    set_dll_path();
    assert(!dll_paths[0]);
    assert(load(1,0,LO_DEFAULT)==STATUS_IMAGE_ALREADY_LOADED);
    assert(load(1,0,LO_NATIVE)==STATUS_DLL_NOT_FOUND);
    assert(load(1,0,LO_DISABLED)==STATUS_DLL_NOT_FOUND && !lookups);
    assert(load(0,1,LO_DEFAULT)==STATUS_DLL_NOT_FOUND && lookups==1);
    free(dll_paths);
    setenv("WINEDLLPATH","custom",1);
    set_dll_path();
    assert(!strcmp(dll_paths[0],"custom") && !dll_paths[1]);
    assert(load(1,0,LO_DEFAULT)==STATUS_IMAGE_ALREADY_LOADED && lookups==2);
    free((void*)dll_paths[0]); free(dll_paths);
    unsetenv("WINEDLLPATH");
    assert(!mkdir("lib",0700) && !mkdir("lib/wine",0700));
    set_dll_path();
    assert(dll_paths[0]==dll_dir && !dll_paths[1]);
    assert(load(1,0,LO_DEFAULT)==STATUS_IMAGE_ALREADY_LOADED && lookups==3);
    free(dll_paths);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc","-fsanitize=address,undefined","-x","c","-","-o","paths"],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(["./paths"],cwd=work,check=True)
print("Offline, alternate, custom, disabled, native-only and fake DLL checks passed")

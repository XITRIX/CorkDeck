"""Exercise the WoW64 legacy guest execute policy against native mapping stubs."""
from pathlib import Path
import tempfile, subprocess
source = (Path(__file__).resolve().parents[2] / 'dlls/ntdll/unix/virtual.c').read_text()
a = source.index('void virtual_set_force_exec( BOOL enable )')
b = source.index('\n}', a)+2
fixture = r'''
#include <assert.h>
#include <signal.h>
#define __SWITCH__ 1
#define __SWITCH2__ 1
#define WINE_NX_KAIHEN_VM 1
#define IMAGE_FILE_MACHINE_I386 0x14c
#define VPROT_COMMITTED 1
typedef int BOOL;
typedef unsigned char BYTE;
struct file_view { void *base; int size; } single;
static struct { int Machine; } main_image_info;
static int force_exec_prot, guest, changed;
static int horizon_uses_kaihen_guest_vm(void) { return guest; }
static void (*wine_nx_runtime_trace)(const char *);
#define server_enter_uninterrupted_section(a,b) ((void)(b))
#define server_leave_uninterrupted_section(a,b) ((void)(b))
#define horizon_lock_session_views() ((void)0)
#define horizon_unlock_session_views() ((void)0)
#define WINE_RB_FOR_EACH_ENTRY(v,t,ty,e) for(v=&single;v;v=0)
#define is_view_valloc(v) 0
#define mprotect_range(a,b,c,d) ((void)(c),changed++)
''' + source[a:b] + r'''
int main(void) {
    guest=1;
    main_image_info.Machine=IMAGE_FILE_MACHINE_I386;
    virtual_set_force_exec(1);
    assert(!force_exec_prot && !changed);
    guest=0;
    virtual_set_force_exec(1);
    assert(force_exec_prot && changed==1);
    virtual_set_force_exec(0);
    guest=1;
    main_image_info.Machine=0xaa64;
    virtual_set_force_exec(1);
    assert(force_exec_prot && changed==3);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-x','c','-','-o','policy'],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./policy'],cwd=d,check=True)

# Model a multi-page kaiHEN image. A single page cannot switch between
# native execution and data access, even if the PE section is writable.
def function(signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]

fixture = r'''
#include <assert.h>
#include <stddef.h>
#define __SWITCH__ 1
#define TRACE(...) ((void)0)
typedef unsigned char BYTE;
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
''' + source[source.index('#define VPROT_READ '):source.index('/* Conversion from VPROT_')] + r'''
struct file_view { unsigned int protect; };
static struct file_view mapping;
static int force_exec_prot, current;
static struct file_view *find_view(void *base, size_t size) { return &mapping; }
static int mprotect(void *base, size_t size, int prot) {
    if ((current ^ prot) & PROT_EXEC) return -1;
    current = prot;
    return 0;
}
typedef unsigned long SIZE_T, ULONG_PTR;
typedef unsigned int ULONG;
typedef int BOOL;
#define FALSE 0
#define IMAGE_FILE_MACHINE_I386 0x14c
static struct { int Machine; } main_image_info;
static int guest_vm = 1;
static int horizon_uses_kaihen_guest_vm(void) { return guest_vm; }
int wine_nx_fex_active __attribute__((weak)) = 1;
''' + function('static BOOL is_i386_private_allocation(') + function('static int get_unix_prot(') + function('static inline int mprotect_exec(') + r'''
int main(void) {
    int rx = get_unix_prot(VPROT_READ | VPROT_EXEC | VPROT_COMMITTED);
    int rw = get_unix_prot(VPROT_READ | VPROT_WRITE | VPROT_COMMITTED);
    assert(rx == (PROT_READ | PROT_EXEC));
    int rwx = get_unix_prot(VPROT_READ | VPROT_WRITE | VPROT_EXEC | VPROT_COMMITTED);
    main_image_info.Machine = IMAGE_FILE_MACHINE_I386;
    assert(is_i386_private_allocation(NULL,0x10000,0x7fffffff,0));
    assert(is_i386_private_allocation((void *)0xfb80000,0x10000,0,0));
    assert(!is_i386_private_allocation(NULL,0x10000,0,0));
    assert(!is_i386_private_allocation(NULL,0x10000,0x7fffffff,1));
    assert(!is_i386_private_allocation((void *)0xfffff000,0x2000,0,0));
    assert(!is_i386_private_allocation((void *)0x100000000ull,4096,0,0));
    main_image_info.Machine = 0xaa64;
    assert(!is_i386_private_allocation(NULL,0x10000,0x7fffffff,0));
    main_image_info.Machine = IMAGE_FILE_MACHINE_I386;
    wine_nx_fex_active = 0;
    assert(!is_i386_private_allocation(NULL,0x10000,0x7fffffff,0));
    wine_nx_fex_active = 1;
    current = rw;
    assert(mprotect_exec((void *)0xfb81000,4096,rwx)==-1);
    mapping.protect = VPROT_I386_GUEST;
    assert(!mprotect_exec((void *)0xfb81000,4096,rwx) && current==rw);
    assert(!mprotect_exec((void *)0xfb81000,4096,rw) && current==rw);
    for (force_exec_prot=0; force_exec_prot<=1; ++force_exec_prot) {
        assert(!mprotect_exec(NULL,4096,rx) && current==PROT_READ);
        assert(!mprotect_exec(NULL,4096,rw) && current==(PROT_READ|PROT_WRITE));
        assert(!mprotect_exec(NULL,4096,rx) && current==PROT_READ);
        assert(!mprotect_exec(NULL,4096,PROT_NONE) && current==PROT_NONE);
    }
    force_exec_prot=0;
    mapping.protect=VPROT_ARM64EC;
    assert(mprotect_exec(NULL,4096,rx)==-1);
    current=rx;
    assert(!mprotect_exec(NULL,4096,rx) && current==rx);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-D__SWITCH2__','-DWINE_NX_FEX','-DWINE_NX_KAIHEN_VM',
                    '-x','c','-','-o','iat'],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./iat'],cwd=d,check=True)
print("WoW64 private page RW/RWX/RW, import page restore and native execute isolation passed")

"""A rejected Switch 2 decommit must leave Wine's page metadata alone."""
from pathlib import Path
import tempfile
import subprocess

src = Path(__file__).resolve().parents[2] / "dlls/ntdll/unix"
text = (src / "virtual.c").read_text()
limit = next(line for line in (src / "horizon_private.h").read_text().splitlines()
             if line.startswith("#define HORIZON_DECOMMIT_LIMIT "))
start = text.index("static NTSTATUS decommit_pages(")
body = text[start:text.index("\n}", start)+2]
fixture = limit + r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef int NTSTATUS;
struct file_view {size_t size; unsigned protect;};
typedef int BOOL;
#define VPROT_SYSTEM 2
#define VPROT_ARM64EC 4
#define VPROT_WRITEWATCH 8
#define host_page_size 4096
#define is_view_valloc(v) 1
#define horizon_uses_kaihen_guest_vm() 1
#define STATUS_SUCCESS 0
#define STATUS_UNABLE_TO_FREE_VM 1
#define MAP_FAILED ((void *)-1)
#define PROT_NONE 0
#define VPROT_COMMITTED 1
#define host_page_mask ((uintptr_t)4095)
#define ROUND_SIZE(a,b,m) (((uintptr_t)(b)+(m)) & ~(m))
#define ROUND_ADDR(a,m) ((char *)((uintptr_t)(a) & ~(m)))
static int fail, changed, registered;
#ifdef WINE_NX_KAIHEN_VM
static int large, subpage_calls;
static char *first, *last;
static int get_page_vprot(char *p) {
    return !large || (p >= first && p < last) ? VPROT_COMMITTED : 0;
}
static int horizon_decommit_subpage(char *p, size_t n) {
    if (!large) return 0;
    assert(p == first && n == 0x1631000);
    subpage_calls++;
    return 1;
}
#endif
static void *anon_mmap_fixed(char *start, size_t size, int prot, int flags) {
    assert(start == (char *)0x235c0000 && size == 0x70000 && !prot && !flags);
    return fail ? MAP_FAILED : start;
}
#define set_page_vprot_bits(a,b,c,d) (++changed)
#define kernel_writewatch_register_range(a,b,c) (++registered)
''' + body + r'''
int main(void) {
    struct file_view view = {.size=0x80000};
    fail = 1;
    assert(decommit_pages(&view, (char *)0x235c0000, 0x70000) == STATUS_UNABLE_TO_FREE_VM);
    assert(!changed && !registered);
    fail = 0;
    assert(decommit_pages(&view, (char *)0x235c0000, 0x70000) == STATUS_SUCCESS);
    assert(changed == 1 && registered == 1);

#ifdef WINE_NX_KAIHEN_VM
    static char region[0x1633000] __attribute__((aligned(4096)));
    view.size = sizeof(region);
    large = 1;
    first = region + 4096;
    last = region + sizeof(region) - 4096;
    assert(decommit_pages(&view,region,0) == STATUS_SUCCESS);
    assert(changed == 2 && registered == 2 && subpage_calls == 1);
    /* Repeating the release of an already uncommitted view needs no host call. */
    last = first;
    assert(decommit_pages(&view,region,0) == STATUS_SUCCESS);
    assert(changed == 3 && registered == 2 && subpage_calls == 1);
#endif
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'decommit'
    for defines in ([], ['-DWINE_NX_KAIHEN_VM']):
        subprocess.run(['cc', '-std=gnu11', '-D__SWITCH2__', *defines, '-Wall', '-Wextra', '-Werror',
                        '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
        subprocess.run([exe], check=True)

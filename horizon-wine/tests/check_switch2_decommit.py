"""A rejected Switch 2 decommit must leave Wine's page metadata alone."""
from pathlib import Path
import tempfile
import subprocess

text = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/virtual.c").read_text()
start = text.index("static NTSTATUS decommit_pages(")
body = text[start:text.index("\n}", start)+2]
fixture = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef int NTSTATUS;
struct file_view {size_t size;};
#define STATUS_SUCCESS 0
#define STATUS_UNABLE_TO_FREE_VM 1
#define MAP_FAILED ((void *)-1)
#define PROT_NONE 0
#define VPROT_COMMITTED 1
#define host_page_mask ((uintptr_t)4095)
#define ROUND_SIZE(a,b,m) (((uintptr_t)(b)+(m)) & ~(m))
#define ROUND_ADDR(a,m) ((char *)((uintptr_t)(a) & ~(m)))
static int fail, changed, registered;
static void *anon_mmap_fixed(char *start, size_t size, int prot, int flags) {
    assert(start == (char *)0x235c0000 && size == 0x70000 && !prot && !flags);
    return fail ? MAP_FAILED : start;
}
#define set_page_vprot_bits(a,b,c,d) (++changed)
#define kernel_writewatch_register_range(a,b,c) (++registered)
''' + body + r'''
int main(void) {
    struct file_view view = {0x80000};
    fail = 1;
    assert(decommit_pages(&view, (char *)0x235c0000, 0x70000) == STATUS_UNABLE_TO_FREE_VM);
    assert(!changed && !registered);
    fail = 0;
    assert(decommit_pages(&view, (char *)0x235c0000, 0x70000) == STATUS_SUCCESS);
    assert(changed == 1 && registered == 1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'decommit'
    subprocess.run(['cc', '-std=gnu11', '-D__SWITCH2__', '-Wall', '-Wextra', '-Werror',
                    '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)

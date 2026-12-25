#!/usr/bin/env python3
"""Exercise CPU-mode routing and bounds in FEX's code-map registration."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/virtual.c').read_text()
start = source.index('NTSTATUS wine_nx_set_fex_code_range(')
end = source.index('\n}\n', start) + 3
helper = source.index('static NTSTATUS commit_arm64ec_map(')
function = source[helper:source.index('\n}\n', helper)+3] + source[start:end]
replace = source.index('    if (alloc_type & MEM_REPLACE_PLACEHOLDER)', source.index('static NTSTATUS map_view('))
replace_end = source.index('    if (limit_high && limit_low >= limit_high)', replace)
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <pthread.h>
typedef int NTSTATUS, BOOL;
typedef uintptr_t ULONG_PTR, SIZE_T;
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER 1
#define STATUS_INVALID_ADDRESS 2
#define STATUS_NO_MEMORY 3
#define STATUS_CONFLICTING_ADDRESSES 4
#define MEM_REPLACE_PLACEHOLDER 1
#define VPROT_FREE_PLACEHOLDER 8
#define VPROT_PLACEHOLDER 16
#define VPROT_WRITEWATCH 32
#define TRACE(...)
#define kernel_writewatch_register_range(...) assert(0)
#define reset_write_watches(...) assert(0)
#define VPROT_READ 1
#define VPROT_WRITE 2
#define VPROT_COMMITTED 4
#define ROUND_ADDR(a,b) ((void *)((uintptr_t)(a) & ~(b)))
#define ROUND_SIZE(a,b,c) (((b) + ((a) & (c)) + (c)) & ~(c))
static const SIZE_T page_mask = 4095, page_shift = 12;
static struct file_view { void *base; SIZE_T size; unsigned protect; } view, *arm64ec_view;
static struct file_view *find_view(void *base, SIZE_T size)
{ assert(base == view.base && !size); return &view; }
static _Alignas(4096) unsigned char bitmap[4096];
static pthread_mutex_t virtual_mutex = PTHREAD_MUTEX_INITIALIZER;
static int arm64ec, locks, commits, marked, cleared, commit_ok = 1;
static int is_arm64ec(void) { return arm64ec; }
static void server_enter_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{ (void)s; assert(!pthread_mutex_lock(m)); locks++; }
static void server_leave_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{ (void)s; assert(locks); locks--; assert(!pthread_mutex_unlock(m)); }
static int set_vprot(struct file_view *v, void *b, SIZE_T s, int prot)
{
    assert(v == &view && b == bitmap && s == sizeof(bitmap) && prot == 7);
    commits++;
    return commit_ok;
}
static void set_arm64ec_range(void *b, SIZE_T s) { assert(b && s); marked++; }
static void clear_arm64ec_range(void *b, SIZE_T s) { assert(b && s); cleared++; }
'''
tests = r'''
static NTSTATUS replace_placeholder(struct file_view **view_ret, void *base, SIZE_T size,
                                    unsigned alloc_type, unsigned vprot)
{
''' + source[replace:replace_end] + r'''
    return STATUS_INVALID_PARAMETER;
}
int main(void)
{
    void *code = (void *)0x100000;
    assert(wine_nx_set_fex_code_range(code, 4096, 1) == STATUS_SUCCESS);
    assert(wine_nx_set_fex_code_range(code, 4096, 0) == STATUS_SUCCESS);
    assert(!commits && !marked && !cleared && !locks);
    assert(wine_nx_set_fex_code_range(code, 0, 1) == STATUS_INVALID_PARAMETER);
    assert(wine_nx_set_fex_code_range((void *)1, 4096, 1) == STATUS_INVALID_PARAMETER);
    assert(wine_nx_set_fex_code_range(code, 1, 1) == STATUS_INVALID_PARAMETER);
    assert(wine_nx_set_fex_code_range((void *)(UINTPTR_MAX - 4095), 8192, 1) == STATUS_INVALID_PARAMETER);
    arm64ec = 1;
    assert(wine_nx_set_fex_code_range(code, 4096, 1) == STATUS_INVALID_ADDRESS);
    view.base = bitmap; view.size = sizeof(bitmap); arm64ec_view = &view;
    assert(wine_nx_set_fex_code_range(code, 8192, 1) == STATUS_SUCCESS);
    assert(wine_nx_set_fex_code_range(code, 8192, 0) == STATUS_SUCCESS);
    assert(commits == 2 && marked == 1 && cleared == 1 && !locks);
    /* The last executable page ends exactly at the end of the bitmap. */
    assert(commit_arm64ec_map((void *)0x7fff000, 4096) == STATUS_SUCCESS);
    assert(commit_arm64ec_map((void *)0x7fff000, 4097) == STATUS_INVALID_ADDRESS);
    assert(commit_arm64ec_map((void *)(UINTPTR_MAX-4095), 8192) == STATUS_INVALID_ADDRESS);
    assert(commit_arm64ec_map(code, 0) == STATUS_INVALID_ADDRESS);
    assert(commits == 3);
    commit_ok = 0;
    assert(commit_arm64ec_map(code, 4096) == STATUS_NO_MEMORY);
    assert(wine_nx_set_fex_code_range(code, 4096, 1) == STATUS_NO_MEMORY);
    assert(marked == 1 && !locks);
    assert(wine_nx_set_fex_code_range((void *)0x8000000, 4096, 1) == STATUS_INVALID_ADDRESS);
    /* A failed host protection change must leave a retryable placeholder. */
    struct file_view *result = NULL;
    view.protect = VPROT_PLACEHOLDER | VPROT_FREE_PLACEHOLDER;
    assert(replace_placeholder(&result, bitmap, sizeof(bitmap), MEM_REPLACE_PLACEHOLDER, 7) == STATUS_NO_MEMORY);
    assert(!result && view.protect == (VPROT_PLACEHOLDER | VPROT_FREE_PLACEHOLDER));
    commit_ok = 1;
    assert(replace_placeholder(&result, bitmap, sizeof(bitmap), MEM_REPLACE_PLACEHOLDER, 7) == STATUS_SUCCESS);
    assert(result == &view && view.protect == (VPROT_PLACEHOLDER | 7));
    puts("FEX memory: WoW64, ARM64EC registration, bounds, failed commits and placeholder retry passed");
}
'''
with tempfile.TemporaryDirectory(prefix='fex-memory-') as directory:
    path = Path(directory)
    (path / 'memory.c').write_text(fixture + function + tests)
    cc = os.environ.get('WINE_NX_HOST_CC', '/usr/bin/clang')
    subprocess.run([cc, '-Wall', '-Wextra', '-Werror', '-pthread', '-fsanitize=address,undefined',
                    str(path / 'memory.c'), '-o', str(path / 'memory')], check=True)
    subprocess.run([str(path / 'memory')], check=True)

#!/usr/bin/env python3
"""Exercise Wine's actual bounded mmap probe with native mappings.

Wine's free-range tree can contain libnx stacks/JIT mappings it does not know
about. Wine must exhaustively search its bounded guest address space for a
usable aligned gap and stop immediately on errors other than EEXIST.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/virtual.c').read_text()


def block(text, marker):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


fixture = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __SWITCH__ 1
#define __SWITCH2__ 1
#define WINE_NX_KAIHEN_VM 1
struct range_entry { void *base, *end; };
static struct range_entry horizon_free_range_exclusions[2];
static unsigned int horizon_free_range_exclusion_count;
typedef int BOOL;
typedef uintptr_t UINT_PTR;
typedef uintptr_t ULONG_PTR;
#define TRUE 1
#define FALSE 0
#define MAP_FAILED ((void *)-1)
#define STATUS_NO_MEMORY 1
#define TRACE(...) ((void)0)
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define min(a,b) ((size_t)(a)<(size_t)(b)?(a):(b))
static const uintptr_t granularity_mask = 0xffff;
static uintptr_t gap_start, gap_end;
static int probes, fail_errno;
static void *anon_mmap_tryfixed(void *ptr, size_t size, int prot, int flags)
{
    uintptr_t addr = (uintptr_t)ptr;
    (void)prot; (void)flags;
    probes++;
    if (!fail_errno && addr >= gap_start && addr <= gap_end && size <= gap_end - addr)
        return ptr;
    errno = fail_errno ? fail_errno : EEXIST;
    return MAP_FAILED;
}
'''
fixture += block(source, 'static const struct range_entry *horizon_excluded_range(') + '\n'
fixture += block(source, 'static void* try_map_free_area(') + '\n'
fixture += r'''
typedef int NTSTATUS;
#define STATUS_INVALID_PARAMETER 2
#define STATUS_CONFLICTING_ADDRESSES 3
#define STATUS_SUCCESS 0
#define host_page_mask 4095UL
#define ROUND_SIZE(base, size, mask) (((size) + (mask)) & ~(mask))
#define LIST_FOR_EACH_ENTRY(ptr, head, type, field) for ((ptr) = NULL; (ptr); )
#define unmap_area(ptr,size) ((void)0)
#define anon_mmap_fixed anon_mmap_tryfixed
struct reserved_area { char *base; size_t size; };
static void *address_space_start = (void *)0x08000000;
static char *working_set_limit = (char *)0x80000000;
static int kaihen = 1;
static int horizon_uses_kaihen_guest_vm(void) { return kaihen; }
struct wine_rb_entry { struct wine_rb_entry *left, *right; };
struct file_view { struct wine_rb_entry entry; void *base; size_t size; };
static struct { struct wine_rb_entry *root; } views_tree;
#define WINE_RB_ENTRY_VALUE(node,type,field) ((type *)(node))
static int find_view_range(void *base, size_t size)
{
    struct file_view *v = (struct file_view *)views_tree.root;
    return v && (uintptr_t)base < (uintptr_t)v->base + v->size &&
           (uintptr_t)base + size > (uintptr_t)v->base;
}
'''
fixture += block(source, 'static NTSTATUS map_fixed_area(') + '\n'
fixture += block(source, 'static struct file_view *get_memory_region_size(') + '\n'
fixture += r'''
#define IMAGE_FILE_MACHINE_I386 0x14c
#define IMAGE_FILE_LARGE_ADDRESS_AWARE 0x20
#define PROT_READ 1
#define PROT_WRITE 2
#define is_win64 1
#define is_wow64() 1
#define use_aslr() 0
#define limit_4g 0x100000000ULL
#define limit_2g 0x80000000ULL
#define mmap_is_in_reserved_area(a,b) 1
#define free_reserved_memory(a,b) ((void)0)
#define reserve_area(a,b) ((void)0)
static struct { int Machine, ImageCharacteristics; } main_image_info = { IMAGE_FILE_MACHINE_I386, 0 };
static void *main_module = (void *)0xdfa0000;
static char *address_space_limit = (char *)0x8000000000ULL, *user_space_limit;
static uintptr_t user_space_wow_limit;
static void (*wine_nx_runtime_trace)(const char *);
'''
fixture += block(source, 'static void set_large_address_space(') + '\n'
fixture += r'''
/* Simulate one Wine-free range containing mappings owned by libnx. The real
 * probe below discovers the occupied addresses through mmap's EEXIST result. */
static void *search(void *base, void *end, size_t size, BOOL top_down)
{
    ptrdiff_t step = granularity_mask + 1;
    void *start = (void *)(((uintptr_t)base + granularity_mask) & ~granularity_mask);
    if (top_down)
    {
        step = -step;
        start = (void *)(((uintptr_t)end - size) & ~granularity_mask);
    }
    BOOL exhausted = FALSE;
    void *out = try_map_free_area(base, end, step, start, size, 0, &exhausted);
    assert(exhausted == (fail_errno == ENOSPC));
    return out;
}
int main(void)
{
    const size_t request = 60032u * 1024; /* race-load reservation from the log */
    void *out;
    char *start, *end;
    BOOL reserved;
    struct file_view runtime = { .base = address_space_start, .size = 0x5f98000 };
    /* Replay both kinds of conflict with a host that would allow any probe. */
    gap_start = 0;
    gap_end = 0x80000000;
    /* Wine's first TEB setup runs after the host has supplied its lower
     * bound. Test both a DOS-sized gap and a higher host boundary. */
    address_space_start = (void *)0x10000;
    set_large_address_space();
    assert(address_space_start == (void *)0x110000 && probes == 1);
    probes = 0;
    address_space_start = runtime.base;
    set_large_address_space();
    assert(address_space_start == runtime.base && !probes);
    assert(user_space_wow_limit == limit_2g - 1);
    assert(!get_memory_region_size((char *)0x110000,&start,&end,&reserved));
    assert(reserved && end == runtime.base);
    assert(map_fixed_area((void *)0x110000,0x1000,0) == STATUS_CONFLICTING_ADDRESSES);
    assert(map_fixed_area((void *)0x7fff000,0x1000,0) == STATUS_CONFLICTING_ADDRESSES);
    assert(!probes);
    assert(!get_memory_region_size((char *)0x10000,&start,&end,&reserved));
    assert(reserved && end == address_space_start);
    assert(!get_memory_region_size(address_space_start,&start,&end,&reserved));
    assert(!reserved && start == address_space_start);
    views_tree.root = &runtime.entry;
    assert(map_fixed_area((void *)0x10000,0x1000,0) == STATUS_CONFLICTING_ADDRESSES);
    assert(map_fixed_area((void *)0xcd70000,0x1000,0) == STATUS_CONFLICTING_ADDRESSES);
    assert(!probes);
    assert(get_memory_region_size((char *)0xcd70000,&start,&end,&reserved) == &runtime);
    assert(!map_fixed_area((void *)0xdfa0000,0x1000,0) && probes == 1);
    /* A real view below the bound takes precedence over a gap. */
    runtime.base = (void *)0x400000;
    assert(get_memory_region_size((char *)0x400001,&start,&end,&reserved) == &runtime);
    assert(!get_memory_region_size((char *)0x10000,&start,&end,&reserved));
    assert(reserved && end == runtime.base);
    views_tree.root = NULL;
    kaihen = 0;
    assert(!map_fixed_area((void *)0x10000,0x1000,0) && probes == 2);
    assert(!get_memory_region_size((char *)0x10000,&start,&end,&reserved) && !reserved);
    kaihen = 1;
    probes = 0;
    /* Only a bounded 64 MiB gap accepts the request. */
    gap_start = 0x05000000;
    gap_end = gap_start + 0x04000000;
    out = search((void *)0x10000, (void *)0x40000000, request, FALSE);
    assert((uintptr_t)out == gap_start && probes > 1);
    probes = 0;
    out = search((void *)0x10000, (void *)0x40000000, request, TRUE);
    assert((uintptr_t)out >= gap_start && (uintptr_t)out + request <= gap_end);
    assert(probes > 1);
    /* The search must obey the caller's bounds and must not fabricate memory
     * when the remaining gap is too small or mmap fails for another reason. */
    probes = 0;
    assert(!search((void *)0x10000, (void *)gap_start, request, FALSE));
    gap_end = gap_start + request - 0x1000;
    assert(!search((void *)0x10000, (void *)0x10000000, request, FALSE));
    fail_errno = ENOMEM;
    probes = 0;
    assert(!search((void *)0x10000, (void *)0x10000000, request, FALSE));
    assert(probes == 1);
    /* A full kaiHEN table must stop the 16 MiB top-down scan immediately. */
    fail_errno = ENOSPC;
    probes = 0;
    assert(!search((void *)0x10000, (void *)0x7ff2600000ULL, 0x1000000, TRUE));
    assert(probes == 1);
    /* Fast path: a directly available range needs one probe. */
    fail_errno = 0;
    gap_end = gap_start + request;
    probes = 0;
    assert(search((void *)gap_start, (void *)gap_end, request, FALSE) == (void *)gap_start);
    assert(probes == 1);
    /* On the affected console the 12 GiB heap started at 0xeba00000.
     * Low memory has system views, but the high portion only has exclusions. */
    horizon_free_range_exclusions[0]=(struct range_entry){(void *)0x100000000ULL,(void *)0x3eba00000ULL};
    horizon_free_range_exclusion_count=1;
    gap_start=0x100000000ULL; gap_end=0x400000000ULL; probes=0;
    assert(search((void *)gap_start,(void *)gap_end,65536,FALSE)==(void *)0x3eba00000ULL);
    assert(probes==1);
    probes=0;
    assert(!search((void *)gap_start,(void *)0x3eba00000ULL,65536,FALSE) && !probes);
    assert(!search((void *)gap_start,(void *)0x3eba00000ULL,65536,TRUE) && !probes);
    assert(!horizon_excluded_range((void *)0xffff0000ULL,65536));
    assert(horizon_excluded_range((void *)0xffff0000ULL,65537));
    assert(!horizon_excluded_range((void *)0x3eba00000ULL,65536));
    /* Adjacent unaligned exclusions in both directions. */
    horizon_free_range_exclusions[0]=(struct range_entry){(void *)0x120001000ULL,(void *)0x130001000ULL};
    horizon_free_range_exclusions[1]=(struct range_entry){(void *)0x130001000ULL,(void *)0x140002000ULL};
    horizon_free_range_exclusion_count=2;
    assert(search((void *)0x120000000ULL,(void *)gap_end,131072,FALSE)==(void *)0x140010000ULL);
    assert(search((void *)gap_start,(void *)0x140010000ULL,131072,TRUE)==(void *)0x11ffe0000ULL);
    assert(probes==2);
    puts("Horizon VA search: exhaustive aligned gap search, bounds and ENOMEM termination passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'va_search.c'
    exe = Path(tmp) / 'va_search'
    c.write_text(fixture)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(c), '-o', str(exe)], check=True)
    env = os.environ.copy()
    env['ASAN_OPTIONS'] = 'halt_on_error=1'
    env['UBSAN_OPTIONS'] = 'halt_on_error=1'
    subprocess.run([str(exe)], check=True, env=env)

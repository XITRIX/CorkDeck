#!/usr/bin/env python3
"""Run horizon.c's protect_range_locked against stand-ins for everything it
maps with, and check that committing part of a reservation maps a run of pages
once. Horizon shares 20000 memory blocks between all applications, and a
mapping a page ran svcMapProcessCodeMemory out of them on hardware, after which
every commit failed and Fallout New Vegas retried for ever on one core."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
s = (root / 'dlls/ntdll/unix/horizon.c').read_text()
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
route = virtual.index('            if (type == MEM_COMMIT && protect == PAGE_READWRITE && size == KH_STRIDE')
prepare = virtual[route:virtual.index('#endif', route)]


def function(name):
    m = re.search('^' + re.escape(name) + r'[^;{]*?\)\s*\n\{', s, re.M | re.S)
    assert m, name
    i = m.end()
    depth = 1
    while depth:
        depth += (s[i] == '{') - (s[i] == '}')
        i += 1
    return s[m.start():i] + '\n'


fixture = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_mman.h"

typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define horizon_trace(...) ((void)0)
#define HORIZON_POOL_PAGE 4096
#define HORIZON_POOL_ARENA ((size_t)2 * 1048576)

enum horizon_section_state { SECTION_NONE, SECTION_ALIASED, SECTION_HOLE, SECTION_ANCHOR, SECTION_NATIVE };
struct horizon_backing { struct { int detached; } swap; int swap_excluded; };
static struct horizon_backing backing;
struct horizon_mapping
{
    void *addr;
    size_t size;
    int prot;
    struct horizon_backing *backing;
    void *section, *file;
    unsigned char section_state;
    void *reservation;    /* set while the range is only reserved */
    int swap_managed, swap_excluded;
};

#define MAPS 1024
static struct horizon_mapping maps[MAPS];
static unsigned int map_count;
static unsigned int maps_made, protects;
static char *last_map_addr;
static size_t last_map_size;
static int last_map_prot;

/* The lowest mapping that overlaps, as the real tree walk returns. */
static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    char *start = addr, *end = start + size;
    struct horizon_mapping *found = NULL;
    unsigned int i;

    for (i = 0; i < map_count; i++)
    {
        if ((char *)maps[i].addr >= end || start >= (char *)maps[i].addr + maps[i].size) continue;
        if (!found || maps[i].addr < found->addr) found = &maps[i];
    }
    return found;
}

static struct horizon_mapping *add_map( char *addr, size_t size, int prot, void *reservation )
{
    assert( map_count < MAPS );
    maps[map_count] = (struct horizon_mapping){ .addr = addr, .size = size, .prot = prot,
        .backing = reservation ? NULL : &backing, .reservation = reservation };
    return &maps[map_count++];
}

static void drop_map( struct horizon_mapping *m )
{
    *m = maps[--map_count];
}

/* The commit itself: one call for the whole chunk, mapped inaccessible. */
static int reject_group;
static size_t reject_span;
static int temporary_pressure;
static int tight_prefix;
static int replace_reservation_mapping( struct horizon_mapping *m, char *start, size_t size,
                                        int prot, BOOL map_range )
{
    char *m_start = m->addr, *m_end = m_start + m->size;  /* void * converts */
    void *reservation = m->reservation;

    assert( prot == PROT_NONE && map_range );
    if (tight_prefix && start < (char *)0xa078e0000ULL && size > 0x8000) { errno = tight_prefix; return -1; }
    if (temporary_pressure && maps_made == 1 && size > 0x10000) { errno = ENOMEM; return -1; }
    if (reject_span && size >= reject_span) { errno = ENOMEM; return -1; }
    if (reject_group && size > 0x10000) { errno = reject_group; return -1; }
    maps_made++;
    last_map_addr = start;
    last_map_size = size;
    last_map_prot = prot;
    drop_map( m );
    if (m_start < start) add_map( m_start, start - m_start, PROT_NONE, reservation );
    if (start + size < m_end) add_map( start + size, m_end - start - size, PROT_NONE, reservation );
    add_map( start, size, prot, NULL );
    return 0;
}

/* Taking part of a mapped range back is only a protection change. */
static struct horizon_mapping *split_backing_mapping_metadata( struct horizon_mapping *m,
                                                               char *start, size_t size )
{
    char *m_start = m->addr, *m_end = m_start + m->size;
    int prot = m->prot;

    if (m_start == start && m->size == size) return m;
    drop_map( m );
    if (m_start < start) add_map( m_start, start - m_start, prot, NULL );
    if (start + size < m_end) add_map( start + size, m_end - start - size, prot, NULL );
    return add_map( start, size, prot, NULL );
}

static int protect_code_mapping( struct horizon_mapping *m, int prot )
{
    protects++;
    m->prot = prot;
    return 0;
}

static int protect_section_range( struct horizon_mapping *m, char *start, size_t size, int prot )
{ (void)m; (void)start; (void)size; (void)prot; abort(); }
static int protect_reservation_mapping( struct horizon_mapping *m, char *start, size_t size, int prot )
{
    assert( start == m->addr && size == m->size );
    m->prot = prot;
    return 0;
}
#ifdef WINE_NX_SWAP_POC
static int swap_active;
static int horizon_swap_enabled(void) { return swap_active; }
static int swap_restore_locked( struct horizon_backing *b ) { (void)b; abort(); }
#endif

static size_t first_chunk, anonymous_max, anonymous_bytes, allocation_limit = SIZE_MAX, rollback_size;
static unsigned int anonymous_maps, oversized_attempts, fail_after, failed_attempts;
static unsigned int recover_after;
static int injected_errno = EIO;
static int map_backing_at( void *addr, size_t size, int prot, int fd, off_t offset, int flags, int map_errno )
{
    (void)addr; (void)prot; (void)fd; (void)offset; (void)flags; (void)map_errno;
    if (fail_after && anonymous_maps == fail_after) { ++failed_attempts; errno = injected_errno; return -1; }
    if (size > allocation_limit) { oversized_attempts++; errno = ENOMEM; return -1; }
    if (!anonymous_maps) first_chunk = size;
    anonymous_max = max( anonymous_max, size );
    anonymous_bytes += size;
    anonymous_maps++;
    if (recover_after && anonymous_maps == recover_after) allocation_limit = SIZE_MAX;
    return 0;
}
static int unmap_range_locked( void *addr, size_t size )
{ (void)addr; rollback_size = size; return 0; }
'''

fixture += '#ifdef WINE_NX_KAIHEN_VM\nstatic BOOL kaihen_guest_vm = TRUE; static unsigned wine_nx_health_maps, wine_nx_health_unmaps;\n'
fixture += 'static unsigned high_exact_views, anon_regrows, half_commits, wow64_commit_groups;\n'
fixture += 'static BOOL many; static BOOL horizon_many_small_views(void) { return many; }\n'
fixture += '#define pthread_mutex_lock(m) ((void)0)\n#define pthread_mutex_unlock(m) ((void)0)\n'
fixture += 'BOOL horizon_small_view_pressure(void);\n'
fixture += function('void horizon_prepare_guest_commit(')
fixture += function('static BOOL back_reserved_tail(')
fixture += function('BOOL horizon_back_guarded_stack(')
fixture += '#undef pthread_mutex_lock\n#undef pthread_mutex_unlock\n'
fixture += function('static BOOL kaihen_heap_pressure(')
fixture += function('static int get_effective_horizon_prot(')
fixture += function('BOOL horizon_small_view_pressure(')
fixture += function('static BOOL kaihen_split_data(')
fixture += function('static BOOL chunk_anonymous_mapping(')
fixture += '#endif\n'
fixture += function('static int protect_range_locked(')
fixture += function('static int map_anonymous_chunks(')
fixture += function('static int map_anonymous_backings(')
fixture += r"""
#ifdef WINE_NX_KAIHEN_VM
typedef int VirtmemReservation;
static int locked, native_lock, reserved, refuse;
static uintptr_t gap_addr;
static size_t wanted;
#define pthread_mutex_lock(p) assert(!locked++)
#define pthread_mutex_unlock(p) assert(locked--==1)
static void virtmemLock(void) {assert(locked && !native_lock++);}
static void virtmemUnlock(void) {assert(native_lock--==1);}
static void *virtmemFindCodeMemory(size_t n,size_t guard){
    assert(native_lock && n==wanted+65536 && guard==4096);
    return (void *)gap_addr;
}
static VirtmemReservation *reserve_fixed_range_locked(void *addr,size_t n){
    assert(native_lock && !reserved && n==wanted);
    assert((uintptr_t)addr==((gap_addr+65535)&~65535ULL));
    if(refuse)return NULL;
    reserved=1;return &reserved;
}
static void remove_reservation(VirtmemReservation *r){
    assert(locked && !native_lock && r==&reserved && reserved);reserved=0;
}
""" + function('void *horizon_alloc_aligned_data(') + '#endif\n'


fixture += r'''
#define RW (PROT_READ | PROT_WRITE)

static int prot_at( char *addr )
{
    struct horizon_mapping *m = find_overlap_mapping( addr, 1 );
    return m ? m->prot : -1;
}

static int reserved_at( char *addr )
{
    struct horizon_mapping *m = find_overlap_mapping( addr, 1 );
    return m && m->reservation != NULL;
}

#ifdef WINE_NX_KAIHEN_VM
struct file_view { char *base; size_t size; unsigned protect; };
enum { MEM_COMMIT=4096, PAGE_READWRITE=4, KH_STRIDE=65536, KH_EMU_STACK=1048576,
       VPROT_I386_GUEST=4096, VPROT_READ=1, VPROT_WRITE=2, VPROT_COMMITTED=32, page_size=4096 };
static unsigned get_page_vprot(char *page) { return prot_at(page)==RW ? VPROT_COMMITTED : 0; }
static void prepare_commit(struct file_view *view, char *base, size_t size, unsigned type, unsigned protect)
{
''' + prepare + r'''
}
#endif

static void anonymous_chunks( int prot, int flags, size_t expected )
{
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( (void *)0x60000000, 16 * 1048576, prot, flags, EINVAL ) );
    assert( anonymous_max == expected && anonymous_bytes == 16 * 1048576 );
    if (allocation_limit == SIZE_MAX) assert( anonymous_maps == 16 * 1048576 / expected );
}

int main(void)
{
    char *base = (char *)0x40000000;
    char *small = (char *)0x50000000;

#ifdef WINE_NX_KAIHEN_VM
    /* A redundant commit inside an image must not make it impossible to
     * remap that image as a unit later, even after many small requests. */
    add_map( base, 0x100000, RW, NULL );
    for (unsigned i = 0; i < 256; ++i)
        assert( !protect_range_locked( base + i * 4096, 4096, RW ) );
    assert( map_count == 1 && !protects );
    assert( !protect_range_locked( base + 4096, 4096, PROT_READ ) );
    assert( map_count == 3 && protects == 1 && prot_at(base + 4096) == PROT_READ );
    assert( !protect_range_locked( base, 3 * 4096, RW ) );
    assert( protects == 2 && prot_at(base + 4096) == RW );
    map_count = protects = 0;
    /* Replay both RenderThread sizes at all page offsets. Only the exact
     * request is backed, even when physical allocations must be split. */
    for (unsigned i=0;i<32;i++)
    {
        gap_addr=0x2a39800000ULL+(i%16)*4096;
        wanted=i<16 ? 0x6c1000 : 0x94c000;
        for (int fragment=0;fragment<2;fragment++)
        {
            anonymous_maps=anonymous_bytes=anonymous_max=oversized_attempts=0;
            allocation_limit=fragment?0x400000:SIZE_MAX;
            void *addr=horizon_alloc_aligned_data(wanted,0x8000000000ULL);
            assert((uintptr_t)addr==((gap_addr+65535)&~65535ULL));
            assert(!locked && !native_lock && !reserved && anonymous_bytes==wanted);
            assert(fragment ? anonymous_maps>1 && anonymous_max<=allocation_limit : anonymous_maps==1);
        }
    }
    anonymous_maps=anonymous_bytes=anonymous_max=oversized_attempts=0;
    assert(horizon_alloc_aligned_data(wanted,gap_addr+wanted)==MAP_FAILED);
    refuse=1;
    assert(horizon_alloc_aligned_data(wanted,UINTPTR_MAX)==MAP_FAILED && !reserved && !anonymous_maps);
    refuse=0;
    fail_after=1; injected_errno=ENOSPC;
    assert(horizon_alloc_aligned_data(wanted,UINTPTR_MAX)==MAP_FAILED && errno==ENOSPC);
    assert(rollback_size==first_chunk && !reserved && !locked && !native_lock);
    allocation_limit=SIZE_MAX; fail_after=0; injected_errno=EIO;
    anonymous_maps=anonymous_bytes=anonymous_max=oversized_attempts=rollback_size=failed_attempts=0;
    /* Adjacent 64 KiB commits in a UE bin share one backing, with no
     * access to the next unit until its own commit. */
    char *bin = (char *)0x7400000000ULL;
    wine_nx_health_maps = 32767;
    /* Private pools may grow earlier than trimmable heap mappings. */
    wine_nx_health_unmaps = wine_nx_health_maps - 191;
    assert( !horizon_small_view_pressure() && !kaihen_heap_pressure() );
    --wine_nx_health_unmaps;
    assert( horizon_small_view_pressure() && !kaihen_heap_pressure() );
    kaihen_guest_vm = FALSE;
    assert( !horizon_small_view_pressure() );
    kaihen_guest_vm = TRUE;
    /* A burst of thousands of pooled views must not delay grouping until
     * the loader has filled the image table. Check both conditions. */
    wine_nx_health_unmaps = wine_nx_health_maps - 1023;
    many = TRUE;
    assert( !kaihen_heap_pressure() );
    --wine_nx_health_unmaps;
    assert( kaihen_heap_pressure() );
    many = FALSE;
    assert( !kaihen_heap_pressure() );
    /* Replay adjacent 64 KiB commits inside a WoW64 data reservation.
     * The final release unit must stay independent. The uncommitted suffix
     * is backed but remains inaccessible until each Wine commit. */
    char *guest = (char *)0x33040000;
    add_map( guest, 18 * 65536, PROT_NONE, (void *)1 );
    for (unsigned i=0; i<18; ++i)
    {
        char *unit = guest + i * 65536;
        horizon_prepare_guest_commit( unit, (18-i)*65536 );
        assert( prot_at( unit ) == PROT_NONE );
        assert( !protect_range_locked( unit, 65536, RW ) );
        assert( prot_at( unit ) == RW );
        if (i<17) assert( prot_at( unit + 65536 ) == PROT_NONE );
        if (i<16) assert( reserved_at( guest + 17 * 65536 ) );
        assert( maps_made == (i<8 ? 1 : i<16 ? 2 : i-13) );
    }
    assert(wow64_commit_groups == 2);
    map_count = maps_made = 0;
    for (unsigned mode=0; mode<7; ++mode)
    {
        struct horizon_mapping *m = add_map(guest, 0x200000, PROT_NONE, (void *)1);
        if (mode == 0) m->file=(void *)1;
        if (mode == 1) m->section=(void *)1;
        if (mode == 2) m->prot=RW;
        if (mode == 3) reject_group=ENOMEM;
        if (mode == 4) wine_nx_health_unmaps=wine_nx_health_maps;
        horizon_prepare_guest_commit(guest+(mode==5 ? 4096 : 0), mode==6 ? 0x20000 : 0x200000);
        assert(!maps_made && reserved_at(guest));
        if (mode == 3) assert(!protect_range_locked(guest,65536,RW) && maps_made==1 && last_map_size==65536);
        wine_nx_health_unmaps=wine_nx_health_maps-1024;
        map_count=maps_made=reject_group=0;
    }
    assert(wow64_commit_groups == 2);
    add_map(guest, 0x30000, PROT_NONE, (void *)1);
    add_map(guest+0x30000, 0x10000, RW, NULL);
    horizon_prepare_guest_commit(guest,0x100000);
    assert(maps_made==1 && last_map_size==0x30000 && prot_at(guest+0x30000)==RW);
    map_count=maps_made=0;
    /* A 41,472 KiB private RW reservation from the device report, filled
     * with synthetic sequential commits through Wine's selection logic. */
    struct file_view arena = { (char *)0x12010000, 41472u*1024, 0x1003 };
    add_map(arena.base,arena.size,PROT_NONE,(void *)1);
    for (size_t off=0; off<arena.size; off+=KH_STRIDE)
    {
        char *unit=arena.base+off;
        if (off==KH_STRIDE)
        {
            prepare_commit(&arena,unit,KH_STRIDE,MEM_COMMIT,0x40);
            prepare_commit(&arena,unit,4096,MEM_COMMIT,PAGE_READWRITE);
            arena.protect=3;
            prepare_commit(&arena,unit,KH_STRIDE,MEM_COMMIT,PAGE_READWRITE);
            arena.protect=0x1003;
            assert(maps_made==1);
        }
        prepare_commit(&arena,unit,KH_STRIDE,MEM_COMMIT,PAGE_READWRITE);
        assert(prot_at(unit)==PROT_NONE);
        assert(!protect_range_locked(unit,KH_STRIDE,RW) && prot_at(unit)==RW);
        if (!off) assert(last_map_size==KH_STRIDE);
    }
    assert(maps_made==83 && last_map_size==KH_STRIDE);
    printf("WoW64 sequential commits: 648 units in %u images\n",maps_made);
    map_count=maps_made=0;
    /* Guarded ARM64EC workers. Keep the two inaccessible pages, as well
     * as the still-reserved bottom of a larger stack. */
    char *stack = (char *)0x86a00000;
    for (int large=0; large<2; ++large)
    {
        size_t reserve = large ? 0x400000 : 0x100000;
        size_t commit = large ? 0x100000 : 0xfe000;
        char *first = stack + reserve - commit;
        map_count = maps_made = 0;
        add_map( stack, reserve, PROT_NONE, (void *)1 );
        assert( horizon_back_guarded_stack( stack, reserve, commit ) );
        assert( maps_made == 1 && last_map_size == 0x100000 && last_map_prot == PROT_NONE );
        assert( !horizon_back_guarded_stack( stack, reserve, commit ) );
        assert( !protect_range_locked( first, commit, RW ) );
        assert( !protect_range_locked( first - 4096, 4096, PROT_NONE ) );
        assert( maps_made == 1 && prot_at( first ) == RW && prot_at( first - 4096 ) == PROT_NONE );
        assert( prot_at( stack ) == PROT_NONE && reserved_at( stack ) == large );
        assert( prot_at( stack + reserve - 1 ) == RW );
    }
    map_count = maps_made = 0;
    add_map( stack, 0x100000, PROT_NONE, (void *)1 );
    reject_group = ENOMEM;
    assert( !horizon_back_guarded_stack( stack, 0x100000, 0xfe000 ) && reserved_at( stack ) );
    assert( !protect_range_locked( stack+8192, 0xfe000, RW ) && maps_made == 16 );
    assert( prot_at( stack+4096 ) == PROT_NONE && prot_at( stack+8192 ) == RW );
    reject_group = 0;
    map_count = maps_made = 0;
    wine_nx_health_unmaps = wine_nx_health_maps - 1535;
    assert( !kaihen_heap_pressure() );
    --wine_nx_health_unmaps;
    assert( horizon_small_view_pressure() && kaihen_heap_pressure() );
    /* Tekken's top-down allocation has no alignment padding. Check both
     * the contiguous case and fragmentation into exact 2 MiB backings. */
    int exact_flags = MAP_FIXED_NOREPLACE | MAP_PRIVATE | MAP_ANON;
    for (unsigned fragmented = 0; fragmented <= 1; ++fragmented)
    {
        allocation_limit = fragmented ? HORIZON_POOL_ARENA : SIZE_MAX;
        anonymous_maps = anonymous_bytes = anonymous_max = 0;
        assert( !map_anonymous_backings( (void *)0x7fc57f0000ULL, 0x1000000, RW, exact_flags, EEXIST ) );
        assert( anonymous_bytes == 0x1000000 && anonymous_maps == (fragmented ? 8 : 1) );
        assert( first_chunk == (fragmented ? HORIZON_POOL_ARENA : 0x1000000) );
    }
    assert( high_exact_views == 2 && !anon_regrows );
    /* A transient 32 KiB cap formerly cost 261 slots for this request. */
    recover_after = 4;
    allocation_limit = HORIZON_ANON_RETRY_MIN;
    anonymous_maps = anonymous_bytes = anonymous_max = 0;
    assert( !map_anonymous_chunks( (void *)0x28d210000ULL, 0x821000, RW, MAP_PRIVATE, EINVAL, TRUE ) );
    assert( first_chunk == HORIZON_ANON_RETRY_MIN && anonymous_bytes == 0x821000 );
    assert( anonymous_maps < 32 && anonymous_max >= 0x100000 && anon_regrows > 0 );
    printf("Anonymous recovery: %u mappings for 0x821000 bytes\n", anonymous_maps);
    recover_after = 0;
    /* A permanent slot refusal must release the complete successful prefix. */
    anonymous_maps = anonymous_bytes = anonymous_max = failed_attempts = rollback_size = 0;
    allocation_limit = HORIZON_POOL_ARENA;
    fail_after = 3; injected_errno = ENOSPC;
    assert( map_anonymous_backings( (void *)0x7fc57f0000ULL, 0x1000000, RW, exact_flags, EEXIST ) == -1 );
    assert( failed_attempts == 1 && rollback_size == 3 * HORIZON_POOL_ARENA && errno == ENOSPC );
    assert( high_exact_views == 2 );
    allocation_limit = SIZE_MAX; fail_after = 0; injected_errno = EIO;
    anonymous_maps = anonymous_bytes = anonymous_max = failed_attempts = rollback_size = 0;
    add_map( bin, 0x40000000, PROT_NONE, (void *)1 );
    for (unsigned int i = 0; i < 32; ++i)
    {
        char *unit = bin + i * 0x10000;
        assert( prot_at( unit ) == PROT_NONE );
        assert( !protect_range_locked( unit, 0x10000, RW ) );
        assert( maps_made == 1 && last_map_size == 0x200000 && last_map_prot == PROT_NONE );
        assert( prot_at( unit ) == RW && prot_at( unit + 0x10000 ) == PROT_NONE );
    }
    assert( reserved_at( bin + 0x200000 ) );
    assert( !protect_range_locked( bin + 0x3fff0000, 0x1000, RW ) );
    assert( last_map_size == 0x10000 && last_map_addr == bin + 0x3fff0000 );
    map_count = maps_made = 0;
    /* A large unaligned commit formerly consumed the last slot for
     * only its prefix and failed before the remainder could be mapped. */
    char *large = (char *)0x6fd89e0000ULL;
    add_map( large, 0xc00000, PROT_NONE, (void *)1 );
    reject_group = ENOSPC;
    assert( protect_range_locked( large + 0x2000, 0xb7e000, RW ) && errno == ENOSPC );
    assert( !maps_made && reserved_at( large ) && reserved_at( large + 0xb7f000 ) );
    reject_group = 0;
    assert( !protect_range_locked( large + 0x2000, 0xb7e000, RW ) );
    assert( maps_made == 1 && last_map_size == 0xb80000 && last_map_addr == large );
    assert( prot_at( large + 0x1000 ) == PROT_NONE && prot_at( large + 0x2000 ) == RW );
    assert( prot_at( large + 0xb7f000 ) == RW && reserved_at( large + 0xb80000 ) );
    map_count = maps_made = 0;
    add_map( large, 0xc00000, PROT_NONE, (void *)1 );
    reject_span = 0xb80000;
    assert( !protect_range_locked( large + 0x2000, 0xb7e000, RW ) );
    assert( maps_made == 2 && last_map_size == 0xb70000 && last_map_addr == large + 0x10000 );
    assert( prot_at( large ) == PROT_NONE && prot_at( large + 0x2000 ) == RW );
    assert( prot_at( large + 0xb7f000 ) == RW && reserved_at( large + 0xb80000 ) );
    /* Both the combined allocation and its 0xb70000 aligned tail fail.
     * Every requested page must survive a fragmented host heap. */
    for (size_t limit = 0x200000; limit >= 0x80000; limit /= 2)
    {
        map_count = maps_made = 0;
        add_map( large, 0xc00000, PROT_NONE, (void *)1 );
        reject_span = limit + 1;
        assert( !protect_range_locked( large + 0x2000, 0xb7e000, RW ) );
        assert( maps_made == 1 + (0xb70000 + limit - 1) / limit );
        assert( prot_at( large + 0x1000 ) == PROT_NONE && reserved_at( large + 0xb80000 ) );
        for (size_t off = 0x2000; off < 0xb80000; off += 4096)
            assert( prot_at( large + off ) == RW );
    }
    reject_span = 0;
    map_count = maps_made = 0;
    /* One small hole must not lock the entire 11.5 MiB tail to 64 KiB. */
    temporary_pressure = 1;
    reject_span = 0xb80000;
    add_map( large, 0xc00000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( large + 0x2000, 0xb7e000, RW ) );
    assert( maps_made < 28 && last_map_size > 0x10000 );
    assert( prot_at( large + 0x1000 ) == PROT_NONE && reserved_at( large + 0xb80000 ) );
    for (size_t off=0x2000; off<0xb80000; off+=4096) assert( prot_at( large+off ) == RW );
    printf("Temporary fragmentation: %u mappings for 0xb7e000 bytes\n", maps_made);
    temporary_pressure = reject_span = 0;
    map_count = maps_made = 0;
    /* 2664, Polaris. Even the 64 KiB prefix retry failed. Leave the
     * first two pages inaccessible, then recover larger backing runs. */
    char *polaris = (char *)0xa078d0000ULL;
    add_map( polaris, 0xc00000, PROT_NONE, (void *)1 );
    tight_prefix = ENOSPC;
    assert( protect_range_locked( polaris + 0x2000, 0xb7e000, RW ) && errno == ENOSPC && !maps_made );
    tight_prefix = ENOMEM;
    assert( !protect_range_locked( polaris + 0x2000, 0xb7e000, RW ) );
    assert( prot_at( polaris + 0x1000 ) == PROT_NONE && reserved_at( polaris + 0xb80000 ) );
    for (size_t off=0x2000; off<0xb80000; off+=4096) assert( prot_at( polaris+off ) == RW );
    assert( maps_made == 3 && last_map_size == 0xb70000 );
    assert( half_commits == 1 );
    map_count = maps_made = tight_prefix = 0;
    /* Sustained pressure and a request starting in the second half. */
    add_map( polaris, 0x2000000, PROT_NONE, (void *)1 );
    reject_span = 0x8001;
    assert( !protect_range_locked( polaris + 0x9000, 0x77000, RW ) );
    assert( maps_made == 15 && reserved_at( polaris + 0x7000 ) );
    assert( prot_at( polaris + 0x8000 ) == PROT_NONE && reserved_at( polaris + 0x80000 ) );
    for (size_t off=0x9000; off<0x80000; off+=4096) assert( prot_at( polaris+off ) == RW );
    map_count = maps_made = reject_span = 0;
    /* A speculative 2 MiB or 256 KiB group must not fail a smaller commit. */
    for (unsigned i = 0; i < 2; ++i)
    {
        char *base = i ? bin : (char *)0xb8000000;
        add_map( base, 0x4000000, PROT_NONE, (void *)1 );
        reject_group = ENOMEM;
        assert( !protect_range_locked( base + 0x1000, 0x1000, RW ) );
        assert( maps_made == 1 && last_map_size == 0x10000 );
        assert( prot_at( base ) == PROT_NONE && prot_at( base+0x1000 ) == RW );
        assert( prot_at( base+0x2000 ) == PROT_NONE && reserved_at( base+0x10000 ) );
        map_count = maps_made = reject_group = 0;
    }
    /* Replay the high commit that exhausted kaiHEN at 3581 images.
     * An 11-unit tail must need two images and never expose its suffix. */
    char *tail = (char *)0x992130000ULL;
    add_map( tail, 0xb1000, PROT_NONE, (void *)1 );
    for (unsigned i = 0; i < 11; i++)
    {
        char *unit = tail + i * 0x10000;
        assert( !protect_range_locked( unit, 0x10000, RW ) );
        assert( maps_made == (i < 8 ? 1 : 2) );
        assert( last_map_size == (i < 8 ? 0x80000 : 0x30000) );
        assert( prot_at( unit ) == RW && prot_at( unit + 0x10000 ) == PROT_NONE );
    }
    assert( reserved_at( tail + 0xb0000 ) );
    map_count = maps_made = 0;
    add_map( tail, 0xb0000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( tail, 0x1000, RW ) && last_map_size == 0x10000 );
    map_count = maps_made = 0;
    add_map( tail, 0xb0000, PROT_NONE, (void *)1 );
    reject_group = ENOSPC;
    assert( protect_range_locked( tail, 0x10000, RW ) && reserved_at( tail ) && !maps_made );
    reject_group = ENOMEM;
    assert( !protect_range_locked( tail, 0x10000, RW ) && last_map_size == 0x10000 );
    assert( reserved_at( tail + 0x10000 ) );
    reject_group = 0;
    map_count = maps_made = 0;
    /* The end-of-round worker committed one page at 0x9cf40000.
     * Four adjacent allocation units should use one image, with the
     * other pages inaccessible until individually committed. */
    char *round_heap = (char *)0x9cf40000;
    add_map( round_heap, 0x80000, PROT_NONE, (void *)1 );
    for (unsigned int i = 0; i < 4; ++i)
    {
        char *page = round_heap + i * 0x10000;
        assert( prot_at( page ) == PROT_NONE );
        assert( !protect_range_locked( page, 0x1000, RW ) );
        assert( maps_made == 1 && last_map_size == 0x40000 && last_map_prot == PROT_NONE );
        assert( prot_at( page ) == RW && prot_at( page + 0x1000 ) == PROT_NONE );
    }
    assert( reserved_at( round_heap + 0x40000 ) );
    map_count = maps_made = 0;
    /* Small reservations and runs at the 4 GiB edge retain their boundaries. */
    add_map( round_heap, 0x20000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( round_heap, 0x1000, RW ) && last_map_size == 0x10000 );
    map_count = maps_made = 0;
    add_map( (char *)0xffff0000ULL, 0x80000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( (char *)0xffff0000ULL, 0x1000, RW ) && last_map_size == 0x10000 );
    map_count = maps_made = 0;
    /* The failed score-screen commit was 0x50000 at 0xb9a50000. */
    char *score = (char *)0xb9a50000;
    for (size_t len = 0x30000; len <= 0x50000; len += 0x10000)
    {
        add_map( score, 0x1000000, PROT_NONE, (void *)1 );
        assert( !protect_range_locked( score, len, RW ) );
        assert( maps_made == 1 && last_map_addr == score && last_map_size == len );
        assert( prot_at( score + len - 1 ) == RW && reserved_at( score + len ) );
        map_count = maps_made = 0;
        anonymous_max = anonymous_bytes = anonymous_maps = 0;
        assert( !map_anonymous_backings( score, len, RW, MAP_PRIVATE, EINVAL ) );
        assert( first_chunk == len && anonymous_maps == 1 && anonymous_bytes == len );
    }
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    /* Round two requested 1 MiB and 0x1d0000 runs. Unaligned
     * allocations and Wine heaps must still have a releasable tail. */
    assert( !map_anonymous_backings( (void *)0x9f1e0000, 0x100000, RW, MAP_PRIVATE, EINVAL ) );
    assert( anonymous_maps == 1 && first_chunk == 0x100000 );
    add_map( (char *)0xa0170000, 0x200000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( (char *)0xa0170000, 0x1d0000, RW ) );
    assert( maps_made == 1 && last_map_size == 0x1d0000 && reserved_at( (char *)0xa0340000 ) );
    map_count = maps_made = 0;
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( score, 0x1a000, RW, MAP_PRIVATE, EINVAL ) );
    assert( anonymous_maps == 2 && first_chunk == 0x10000 );
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( (void *)0x23650000, 0x40000, RW, MAP_PRIVATE, EINVAL ) );
    assert( anonymous_maps == 2 && first_chunk == 0x10000 );
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( score, 0x40000, RW, MAP_SHARED, EINVAL ) && anonymous_maps == 4 );
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( score, 0x40000, PROT_READ, MAP_PRIVATE, EINVAL ) && anonymous_maps == 4 );
    wine_nx_health_unmaps = 31767;
    for (unsigned i=0;i<2;i++)
    {
        char *addr = (char *)(uintptr_t)(i ? 0x849c0000 : 0x847f0000);
        size_t length = i ? 0xa0000 : 0xb0000;
        anonymous_max = anonymous_bytes = anonymous_maps = 0;
        assert( !map_anonymous_backings( addr, length, RW, MAP_PRIVATE, EINVAL ) );
        assert( anonymous_max == 0x10000 && anonymous_bytes == length );
        map_count = maps_made = 0;
        add_map( addr, length, PROT_NONE, (void *)1 );
        assert( !protect_range_locked( addr, length, RW ) );
        assert( maps_made == length / 0x10000 );
        for (size_t j=0;j<length;j+=0x10000)
            assert( find_overlap_mapping( addr+j, 1 )->size == 0x10000 );
    }
    map_count = maps_made = 0;
    /* Wreckfest at 9 percent. Keep the early small commits independent
     * and coalesce the later asset heap inside its own reservation. */
    char *early = (char *)0x85e30000, *late = (char *)0xab230000;
    add_map( early, 0x80000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( early, 0x1000, RW ) && last_map_size == 0x10000 );
    map_count = maps_made = 0;
    wine_nx_health_unmaps = 30000;
    add_map( late, 0x80000, PROT_NONE, (void *)1 );
    for (unsigned i=0; i<4; i++)
    {
        char *unit = late + 0x10000*i;
        assert( !protect_range_locked( unit, 0x1000, RW ) );
        assert( maps_made == 1 && last_map_size == 0x40000 );
        assert( prot_at( unit ) == RW && prot_at( unit+0x1000 ) == PROT_NONE );
    }
    assert( reserved_at( late+0x40000 ) );
    anonymous_max = anonymous_bytes = anonymous_maps = 0;
    assert( !map_anonymous_backings( (void *)0xabf00000, 0x20000, RW, MAP_PRIVATE, EINVAL ) );
    assert( anonymous_maps == 1 && first_chunk == 0x20000 );
    map_count = maps_made = 0;
    wine_nx_health_unmaps = wine_nx_health_maps;
    assert( !kaihen_heap_pressure() );
    add_map( bin, 0x40000000, PROT_NONE, (void *)1 );
    assert( !protect_range_locked( bin, 0x1000, RW ) && last_map_size == 0x10000 );
    map_count = maps_made = 0;
    /* Each observed release kept the first 64 KiB of a larger allocation. */
    const uintptr_t starts[] = {0x23650000, 0x23740000, 0x237d0000};
    const size_t lengths[] = {0x40000, 0x30000, 0x40000};
    for (unsigned int i = 0; i < 3; i++)
    {
        char *addr = (char *)starts[i];
        size_t length = lengths[i];
        assert( chunk_anonymous_mapping( length, RW ) );
        anonymous_max = anonymous_bytes = anonymous_maps = 0;
        assert( !map_anonymous_backings( addr, length, RW, MAP_PRIVATE, EINVAL ) );
        assert( anonymous_max == 0x10000 && anonymous_bytes == length && anonymous_maps == length / 0x10000 );
        map_count = maps_made = 0;
        add_map( addr, length, PROT_NONE, (void *)1 );
        assert( !protect_range_locked( addr, length, RW ) );
        assert( maps_made == length / 0x10000 );
        for (size_t j = 0; j < length; j += 0x10000)
        {
            struct horizon_mapping *m = find_overlap_mapping( addr + j, 1 );
            assert( m && m->addr == addr + j && m->size == 0x10000 && m->prot == RW );
        }
    }
    map_count = 0;
    assert( !chunk_anonymous_mapping( 0x40000, PROT_EXEC | PROT_READ ) );
    /* Regression: Wine released 0x235c0000+0x70000 from a 512 KiB heap.
     * Each tail must be a whole image without splitting large buffers
     * into a separate image for every 64 KiB. */
    for (size_t length = 0x80000; length <= 0x1000000; length *= 2)
    {
        char *addr = (char *)0x235b0000;
        assert( chunk_anonymous_mapping( length, RW ) );
        anonymous_max = anonymous_bytes = anonymous_maps = 0;
        assert( !map_anonymous_backings( addr, length, RW, MAP_PRIVATE, EINVAL ) );
        assert( first_chunk == 0x10000 && anonymous_max == length - first_chunk );
        assert( anonymous_bytes == length && anonymous_maps == 2 );
        map_count = maps_made = 0;
        add_map( addr, length, PROT_NONE, (void *)1 );
        assert( !protect_range_locked( addr, length, RW ) );
        assert( maps_made == 2 && last_map_addr == addr + 0x10000 && last_map_size == length - 0x10000 );
        assert( find_overlap_mapping( addr, 1 )->size == 0x10000 );
    }
    map_count = 0;
    anonymous_maps = rollback_size = 0;
    fail_after = 1;
    assert( map_anonymous_backings( base, 0x80000, RW, MAP_PRIVATE, EINVAL ) == -1 );
    assert( errno == EIO && rollback_size == 0x10000 );
    /* Reproduce the 16 MiB request with one remaining kaiHEN slot.
     * Roll back the first 64 KiB without subdividing the refused tail. */
    anonymous_maps = rollback_size = failed_attempts = 0;
    injected_errno = ENOSPC;
    assert( map_anonymous_backings( (void *)0x7ff15f0000ULL, 0x1000000, RW, MAP_PRIVATE, EEXIST ) == -1 );
    assert( errno == ENOSPC && rollback_size == 0x10000 && failed_attempts == 1 );
    injected_errno = EIO;
    fail_after = 0;
    kaihen_guest_vm = FALSE;
    assert( !chunk_anonymous_mapping( 0x40000, RW ) );
    kaihen_guest_vm = TRUE;
#endif

    /* A page commit maps the 64 KB chunk around it, inaccessible, and then
     * raises only the page asked for. */
    add_map( base, 0x200000, PROT_NONE, (void *)1 );
    maps_made = protects = 0;
    assert( !protect_range_locked( base + 0x35000, 0x1000, RW ) );
    assert( maps_made == 1 && last_map_addr == base + 0x30000 && last_map_size == HORIZON_COMMIT_CHUNK );
    assert( last_map_prot == PROT_NONE );
    assert( prot_at( base + 0x35000 ) == RW );
    assert( prot_at( base + 0x30000 ) == PROT_NONE && prot_at( base + 0x3f000 ) == PROT_NONE );
    assert( protects == 1 );
    /* Outside the chunk nothing was committed. */
    assert( reserved_at( base ) && reserved_at( base + 0x40000 ) );

    /* The next page in the same chunk maps nothing new. */
    maps_made = protects = 0;
    assert( !protect_range_locked( base + 0x36000, 0x1000, RW ) );
    assert( !maps_made && protects == 1 && prot_at( base + 0x36000 ) == RW );
    assert( prot_at( base + 0x35000 ) == RW && prot_at( base + 0x37000 ) == PROT_NONE );

    /* A commit crossing the chunk takes both chunks, still one mapping each. */
    maps_made = protects = 0;
    assert( !protect_range_locked( base + 0x3f000, 0x2000, RW ) );
    assert( maps_made == 1 && last_map_addr == base + 0x40000 && last_map_size == HORIZON_COMMIT_CHUNK );
    assert( prot_at( base + 0x3f000 ) == RW && prot_at( base + 0x40000 ) == RW );
    assert( prot_at( base + 0x41000 ) == PROT_NONE && reserved_at( base + 0x50000 ) );

    /* A reservation smaller than a chunk is mapped whole, once. */
    map_count = 0;
    add_map( small, 0x8000, PROT_NONE, (void *)1 );
    maps_made = protects = 0;
    assert( !protect_range_locked( small + 0x2000, 0x1000, RW ) );
    assert( maps_made == 1 && last_map_addr == small && last_map_size == 0x8000 );
    assert( prot_at( small + 0x2000 ) == RW && prot_at( small ) == PROT_NONE );
    maps_made = 0;
    assert( !protect_range_locked( small + 0x7000, 0x1000, RW ) );
    assert( !maps_made && prot_at( small + 0x7000 ) == RW );

    /* Asking for PROT_NONE over a reservation still commits nothing. */
    map_count = 0;
    add_map( base, 0x200000, PROT_NONE, (void *)1 );
    maps_made = 0;
    assert( !protect_range_locked( base + 0x35000, 0x1000, PROT_NONE ) );
    assert( !maps_made && reserved_at( base + 0x35000 ) );

#ifdef WINE_NX_SWAP_POC
    swap_active = 1;
    anonymous_chunks( RW, MAP_PRIVATE, HORIZON_POOL_ARENA );
    /* Executable and shared allocations cannot be paged out. */
    anonymous_chunks( RW | PROT_EXEC, MAP_PRIVATE, 16 * 1048576 );
    anonymous_chunks( PROT_READ | PROT_EXEC, MAP_PRIVATE, 16 * 1048576 );
    anonymous_chunks( RW, MAP_SHARED, 16 * 1048576 );
    for (unsigned int kind = 0; kind < 4; kind++)
    {
        int prot = kind == 2 ? RW | PROT_EXEC : RW;
        struct horizon_mapping *m;
        map_count = maps_made = 0;
        m = add_map( base, 16 * 1048576, PROT_NONE, (void *)1 );
        m->swap_managed = kind != 0;
        m->swap_excluded = kind == 1;
        assert( !protect_range_locked( base, 16 * 1048576, prot ) );
        if (kind == 3) assert( !maps_made && reserved_at( base ) && prot_at( base ) == RW );
        else assert( maps_made == 1 && last_map_size == 16 * 1048576 && prot_at( base ) == prot );
    }
    swap_active = 0;
#endif
#ifdef WINE_NX_KAIHEN_VM
    /* The baseline checks below also apply when the backend is disabled. */
    kaihen_guest_vm = FALSE;
#endif
    anonymous_chunks( RW, MAP_PRIVATE, 16 * 1048576 );
    anonymous_chunks( RW | PROT_EXEC, MAP_PRIVATE, 16 * 1048576 );
    allocation_limit = 4 * 1048576;
    anonymous_chunks( RW | PROT_EXEC, MAP_PRIVATE, allocation_limit );
    allocation_limit = HORIZON_ANON_RETRY_MIN;
    oversized_attempts = 0;
    anonymous_chunks( RW, MAP_PRIVATE, allocation_limit );
    assert( anonymous_maps == 16 * 1048576 / allocation_limit && oversized_attempts == 9 );
    anonymous_maps = rollback_size = 0;
    assert( map_anonymous_backings( base, 16 * 1048576, RW | PROT_EXEC, MAP_PRIVATE, EINVAL ) == -1 );
    assert( errno == ENOMEM && !anonymous_maps && !rollback_size );
    allocation_limit = 4 * 1048576;
    fail_after = 1;
    anonymous_maps = rollback_size = 0;
    assert( map_anonymous_backings( base, 16 * 1048576, RW | PROT_EXEC, MAP_PRIVATE, EINVAL ) == -1 );
    assert( errno == EIO && rollback_size == allocation_limit );

    puts( "Commit chunks: one mapping a chunk, uncommitted pages inaccessible, "
          "pageable limits, native allocation sizes and rollback passed" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'commit_chunks.c'
    c.write_text(fixture)
    exe = Path(tmp) / 'commit_chunks'
    for defines in ([], ['-DWINE_NX_SWAP_POC'], ['-DWINE_NX_KAIHEN_VM']):
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer', *defines,
                        '-I' + str(root / 'dlls/ntdll/unix'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

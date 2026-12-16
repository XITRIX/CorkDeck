/* Model a heap which can supply page alignment but not 2 MiB alignment. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static int reject_arena;
static void *page_alloc(size_t alignment, size_t size)
{
    if (alignment > 4096 || (reject_arena && size >= 2097152)) return NULL;
    return aligned_alloc(alignment, size);
}
static void *plain_alloc(size_t size)
{
    if (reject_arena == 2 && size < 2097152) return aligned_alloc(4096, size);
    if (reject_arena) return NULL;
    return malloc(size);
}
#define WINE_NX_KAIHEN_VM 1
#define aligned_alloc page_alloc
#define malloc plain_alloc
#include "../../dlls/ntdll/unix/horizon_pool.h"
#undef aligned_alloc
#undef malloc

int main(void)
{
    struct horizon_page_pool pool = {0};
    unsigned char *views[1024];
    const size_t unit = 65536;
    for (unsigned i = 0; i < 1024; ++i)
    {
        views[i] = horizon_pages_alloc_any(&pool, unit);
        assert(views[i] && !((uintptr_t)views[i] % 4096));
        memset(views[i], i % 251, unit);
    }
    assert(pool.active_arenas == 32 && pool.hits == 1024 && !pool.shared);
    for (unsigned i = 0; i < 1024; i += 2)
        assert(horizon_pages_free(&pool, views[i], unit));
    for (unsigned i = 0; i < 1024; i += 2)
    {
        views[i] = horizon_pages_alloc_any(&pool, unit);
        assert(views[i]);
        memset(views[i], i % 251, unit);
    }
    assert(pool.active_arenas == 32 && !pool.shared);
    assert(!horizon_pages_alloc_dedicated(&pool, unit));
    reject_arena = 1;
    void *direct = horizon_pages_alloc_any(&pool, unit);
    assert(direct && pool.shared == 1 && !horizon_pages_free(&pool, direct, unit));
    free(direct);
    for (unsigned i = 0; i < 1024; ++i)
    {
        assert(views[i][0] == i % 251 && views[i][unit - 1] == i % 251);
        assert(horizon_pages_free(&pool, views[i], unit));
    }
    horizon_pages_trim(&pool);
    assert(!pool.active_arenas && !pool.arenas);
    reject_arena = 2;
    unsigned long long before = pool.blocks;
    direct = horizon_pages_alloc_any(&pool, 0x82000);
    assert(direct && pool.blocks == before + 1 && !pool.active_arenas);
    assert(!horizon_pages_free(&pool, direct, 0x82000));
    free(direct);
    reject_arena = 0;
    size_t bytes = HORIZON_POOL_ARENA + 4096;
    direct = horizon_pages_alloc_any(&pool, bytes);
    assert(direct && !((uintptr_t)direct % 4096));
    memset(direct, 0x7d, bytes);
    assert(!horizon_pages_free(&pool, direct, bytes));
    free(direct);
    assert(!horizon_pages_alloc_any(&pool, SIZE_MAX & ~(size_t)4095));
    puts("1024 live 64 KiB allocations in 32 arenas, reuse, isolation and direct fallback passed");
}

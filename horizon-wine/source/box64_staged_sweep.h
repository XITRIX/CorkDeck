/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Included by wow64_box64_dynarec.c. The writer has excluded all DynaRun
 * chains, gate creation and guest invalidation. Do not call into Wine, wait
 * for a mutex or allocate memory while dispatchers are paused. */
static uintptr_t *jump_table_entry(uintptr_t addr, int create);

static void staged_unlink(uintptr_t guest, uintptr_t start, size_t size)
{
    uintptr_t *cell = jump_table_entry(guest, 0);
    /* Includes dirty jmpnext entries. A newer translation at this guest
     * address may own the cell already, including a former SEP. */
    if (*cell - start < size) *cell = (uintptr_t)native_next;
}

static int recycle_cold(void)
{
    static unsigned cursor;
    static uint32_t victims[512];
    unsigned count = 0;
    unsigned long long bytes = 0, start = nx_now_ns();
    uint32_t tick = __atomic_load_n(&recycle_tick, __ATOMIC_RELAXED);

    if (!arena_count || !my_context || pthread_mutex_trylock(&arena_mutex)) return 0;
    /* Scan one arena per attempt. Collect offsets before coalescing any
     * holes, since freeing a chunk can also remove the next header. */
    struct nx_arena *a = &arenas[cursor++ % arena_count];
    for (uint32_t off = 0; off < a->alloc.size && count < 512; )
    {
        struct code_chunk *c = code_chunk_at(&a->alloc, off);
        uint32_t payload = off + CODE_ARENA_HEADER;
        off += c->size;
        if (c->free || !c->next_free || a->rx + payload == flags_code) continue;
        dynablock_t *db = chunk_block(a, payload);
        if (!db || db->actual_block != a->rx + payload || !db->x64_size ||
            (!db->gone && (!db->done || tick - c->next_free < (unsigned)box64env.dynarec_purge_age)))
            continue;
        victims[count++] = payload;
    }
    if (count)
    {
        wine_nx_code_gate.swept_base = (uintptr_t)a->rx;
        wine_nx_code_gate.swept_size = wine_nx_code_gate.legacy ? 0 : a->alloc.size;
        /* Box64's deferred-free ring contains pointers into RW allocations.
         * Forget the entire ring before returning any of them to the bins.
         * Other retired chunks remain discoverable by their gone flag. */
        memset(my_context->db_zombie, 0, sizeof(my_context->db_zombie));
        my_context->db_zombie_count = my_context->db_zombie_head = 0;
        for (unsigned i = 0; i < count; ++i)
        {
            uint32_t payload = victims[i];
            dynablock_t *db = chunk_block(a, payload);
            uint32_t size = code_chunk_at(&a->alloc, payload - CODE_ARENA_HEADER)->size - CODE_ARENA_HEADER;
            uintptr_t rx = (uintptr_t)db->actual_block, guest = (uintptr_t)db->x64_addr;
            staged_unlink(guest, rx, size);
            for (int j = 0; j < db->sep_size; ++j)
                staged_unlink(guest + db->sep[j].x64_offs, rx, size);
            if (a->starts) a->starts[payload / 128] &= ~(1u << (payload / 16 & 7));
            bytes += size;
            code_arena_free(&a->alloc, payload);
        }
        __atomic_sub_fetch(&wine_nx_box64_dynarec_bytes, bytes, __ATOMIC_RELAXED);
        __atomic_store_n(&arenas_full, 0, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&arena_mutex);
    __atomic_add_fetch(&wine_nx_box64_purges, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&wine_nx_box64_purged_blocks, count, __ATOMIC_RELAXED);
    __atomic_add_fetch(&wine_nx_box64_purged_bytes, bytes, __ATOMIC_RELAXED);
    __atomic_add_fetch(&wine_nx_box64_purge_ns, nx_now_ns() - start, __ATOMIC_RELAXED);
    return count != 0;
}

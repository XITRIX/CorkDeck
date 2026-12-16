/* FEX publishes each live span once. Keep the sampler's index independent
 * of arena address order and never allocate while holding hot_lock. */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define HOT_BLOCKS 524288
#define HOT_BUCKETS 16384
#define HOT_SPAN 65536u

/* Slots are one-based. The last bucket holds unusually large translations. */
struct hot_block { uintptr_t rx; uint32_t size, next; };
struct hot_index {
    struct hot_block slots[HOT_BLOCKS];
    unsigned heads[HOT_BUCKETS + 1];
    unsigned count, free_head, lost;
};

static inline unsigned hot_bucket(uintptr_t page)
{
    return (page ^ (page >> 14)) & (HOT_BUCKETS - 1);
}

static inline void hot_insert(struct hot_index *index, uintptr_t rx, size_t size)
{
    if (!size || size > UINT32_MAX || rx > UINTPTR_MAX - (size - 1) || index->count == HOT_BLOCKS) {
        ++index->lost;
        return;
    }
    unsigned id = index->free_head ? index->free_head : index->count + 1;
    struct hot_block *b = &index->slots[id - 1];
    unsigned bucket = size > HOT_SPAN ? HOT_BUCKETS : hot_bucket(rx / HOT_SPAN);
    if (index->free_head) index->free_head = b->next;
    *b = (struct hot_block){rx, (uint32_t)size, index->heads[bucket]};
    index->heads[bucket] = id;
    ++index->count;
}

static inline const struct hot_block *hot_lookup(const struct hot_index *index, uintptr_t pc)
{
    /* A short span covering pc starts in this page or its predecessor. */
    uintptr_t page = pc / HOT_SPAN;
    unsigned buckets[] = {hot_bucket(page), hot_bucket(page - 1), HOT_BUCKETS};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned id = index->heads[buckets[i]]; id; ) {
            const struct hot_block *b = &index->slots[id - 1];
            if (pc - b->rx < b->size) return b;
            id = b->next;
        }
    }
    return NULL;
}

static inline void hot_remove_bucket(struct hot_index *index, unsigned bucket, uintptr_t rx, size_t size)
{
    unsigned *link = &index->heads[bucket];
    while (*link) {
        unsigned id = *link;
        struct hot_block *b = &index->slots[id - 1];
        if (b->rx - rx < size) {
            *link = b->next;
            b->next = index->free_head;
            index->free_head = id;
            --index->count;
        } else link = &b->next;
    }
}

static inline void hot_remove(struct hot_index *index, uintptr_t rx, size_t size)
{
    /* Release always covers a complete JIT mapping, including every
     * translation starting in it. Preserve collisions from other mappings. */
    if (!size || rx > UINTPTR_MAX - (size - 1)) return;
    uintptr_t last = (rx + (size - 1)) / HOT_SPAN;
    for (uintptr_t page = rx / HOT_SPAN; page <= last; ++page)
        hot_remove_bucket(index, hot_bucket(page), rx, size);
    hot_remove_bucket(index, HOT_BUCKETS, rx, size);
}

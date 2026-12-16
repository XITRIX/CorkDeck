/* Private to one Box64 execution thread. Slots refer to Box64's permanent
 * jump-table cells, never to the lifetime of a dynablock descriptor. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum { NX_LINK_COUNT = 4096, NX_LINK_BUDGET = 256, NX_DISPATCH_LIMIT = 32768 };
struct nx_link_entry {
    uintptr_t guest, target;
    const uintptr_t *cell;
    uintptr_t reserved;
};
struct nx_link_table {
    uint64_t remaining, returns;
    struct nx_link_entry entries[NX_LINK_COUNT][2];
    uint64_t pending_hits, pending_returns;
    unsigned generation, granted;
};

/* A longer native chain must still return by the outer dispatch limit.
 * Account for the upcoming dispatch itself, including on the last refill. */
static inline void nx_link_refill(struct nx_link_table *links, unsigned dispatched, unsigned budget)
{
    unsigned left = dispatched < NX_DISPATCH_LIMIT ? NX_DISPATCH_LIMIT - dispatched : 0;
    links->granted = left < budget ? left : budget;
    links->remaining = links->granted;
}

_Static_assert(sizeof(struct nx_link_entry)==32 &&
               offsetof(struct nx_link_table,returns)==8 && offsetof(struct nx_link_table,entries)==16 &&
               offsetof(struct nx_link_entry,cell)==16 && NX_LINK_COUNT==4096,
               "Box64 link assembly layout");
static inline void nx_link_record(struct nx_link_table *table, uintptr_t guest,
                                  uintptr_t target, const uintptr_t *cell)
{
    if (!guest || !target || __atomic_load_n(cell,__ATOMIC_ACQUIRE)!=target) return;
    size_t i=(guest ^ (guest>>12)) & (NX_LINK_COUNT-1);
    /* A miss on a colliding branch should not force both branches back
     * through the dispatcher on every iteration. Refreshes keep the peer. */
    if (table->entries[i][0].guest != guest)
        table->entries[i][1] = table->entries[i][0];
    table->entries[i][0]=(struct nx_link_entry){guest,target,cell,0};
}

extern int wine_nx_box64_links_enabled;
extern unsigned long long wine_nx_box64_link_hits, wine_nx_box64_return_hits;

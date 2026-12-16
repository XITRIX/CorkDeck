/* SPDX-License-Identifier: LGPL-2.1-or-later
 * One writer at a time under Wine's object lock. Never block a waiter or
 * call a logger from that lock. The flusher takes a copy before formatting. */
#include "wait_trace.h"
#include "single_report.h"
enum { EDGE_HISTORY = 512 };
static struct nx_wait_edge edges[EDGE_HISTORY];
static unsigned edge_head, edge_busy;
void nx_wait_submit(const struct nx_wait_edge *edge)
{
    single_edge(edge);
    if (edge->end-edge->start<10000000) return;
    if (__atomic_exchange_n(&edge_busy, 1, __ATOMIC_ACQUIRE)) return;
    edges[edge_head++ % EDGE_HISTORY] = *edge;
    __atomic_store_n(&edge_busy, 0, __ATOMIC_RELEASE);
}

static void edge_report(uint64_t begin, uint64_t end, unsigned long long frame, void (*trace)(const char *))
{
    struct nx_wait_edge top[4] = {0};
    uint64_t overlap[4] = {0};
    char line[448];
    if (__atomic_exchange_n(&edge_busy, 1, __ATOMIC_ACQUIRE)) return;
    for (unsigned i=0; i<EDGE_HISTORY; i++) {
        struct nx_wait_edge e=edges[i];
        if (e.start>=end || e.end<=begin) continue;
        uint64_t span=(e.end<end?e.end:end)-(e.start>begin?e.start:begin);
        for (unsigned j=0; j<4; j++) if (span>overlap[j]) {
            struct nx_wait_edge old=top[j];
            uint64_t n=overlap[j];
            top[j]=e; overlap[j]=span; e=old; span=n;
        }
    }
    __atomic_store_n(&edge_busy, 0, __ATOMIC_RELEASE);
    for (unsigned j=0; j<4 && overlap[j]; j++) {
        const struct nx_wait_edge *e=&top[j];
        snprintf(line,sizeof(line),"[WAIT-EDGE] frame=%llu handle=%x id=%u kind=%s owner=%u creator=%u "
                 "last_setter=%u sets=%u notifier=%u guest_rip=%llx notifier_rip=%llx status=%x "
                 "wait_us=%llu overlap_us=%llu wake_us=%lld",frame,e->handle,e->id,e->kind,e->owner,e->creator,
                 e->setter,e->sets,e->notifier,(unsigned long long)e->rip,(unsigned long long)e->signal_rip,e->status,
                 (unsigned long long)(e->end-e->start)/1000,(unsigned long long)overlap[j]/1000,
                 e->signal ? (long long)(e->end-e->signal)/1000 : -1LL);
        trace(line);
    }
}

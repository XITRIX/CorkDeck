/* SPDX-License-Identifier: LGPL-2.1-or-later
 * All times in Wine 100 ns units. Never synthesize readiness, suppress a
 * driver read, force a queue flush or change result/availability flags. */
#pragma once
#include <stdint.h>
struct nx_poll {
    uint64_t device,pool,start,last,submit,next_yield;
    unsigned first,count,flags,polls;
};
struct nx_poll_result { uint64_t span; unsigned yield,closed,submits,polls; };
static inline struct nx_poll_result nx_poll_step(struct nx_poll *s,uint64_t device,uint64_t pool,
    unsigned first,unsigned count,unsigned flags,int result,uint64_t now,uint64_t submit)
{
    struct nx_poll_result r={0};
    if (s->polls && (s->device!=device || s->pool!=pool || s->first!=first ||
        s->count!=count || s->flags!=flags || now-s->last>50000)) s->polls=0;
    if (result!=1 || (flags&2)) { /* VK_NOT_READY / VK_QUERY_RESULT_WAIT_BIT */
        if (s->polls) {
            r.closed=1;
            r.span=now-s->start;
            r.polls=s->polls;
            r.submits=(unsigned)(submit-s->submit);
        }
        s->polls=0;
        return r;
    }
    if (!s->polls)
        *s=(struct nx_poll){.device=device,.pool=pool,.first=first,.count=count,.flags=flags,
            .start=now,.submit=submit,.next_yield=now+1000};
    s->last=now;
    r.span=now-s->start;
    r.polls=++s->polls;
    r.submits=(unsigned)(submit-s->submit);
    /* Allow the submission worker to run after sustained identical misses.
     * Space further yields out, even when the polling loop is very fast. */
    if (!(s->polls&63) && now>=s->next_yield) {
        s->next_yield=now+2500;
        r.yield=1;
    }
    return r;
}

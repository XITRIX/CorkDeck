/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * winevulkan's unix side (dlls/winevulkan/vulkan.c and vulkan_thunks.c) is linked
 * into runtimes built with mesa-switch, with its tables renamed; the x86 unix
 * call gate calls the WoW64 table only below this size. */
#include "../../dlls/winevulkan/vulkan_loader.h"

const unsigned int wine_nx_winevulkan_wow64_unix_count = unix_count;

#ifdef __SWITCH2__
#include <stdio.h>
#include "vk_poll.h"
#include "wait_trace.h"
extern unsigned long long horizon_interrupt_time(void);
extern void svcSleepThread(int64_t);
static __thread struct nx_poll poll_state;
static uint64_t calls,misses,blocking,failures,driver_time,max_driver,yields,finished;
static uint64_t submits,submit_time,submit_errors,fast[3];
static unsigned peak_busy;
static struct { uint64_t span,pool; unsigned first,polls,tid,submits,flags; } peak;
#define VK_ADD(x,v) __atomic_add_fetch(&(x),(v),__ATOMIC_RELAXED)
#define VK_READ(x) __atomic_load_n(&(x),__ATOMIC_RELAXED)
/* Publish only complete groups per thread to keep shared counter writes
 * out of the steady-state descriptor path. Counts may trail by 255/thread. */
static __thread unsigned desc_local[2];
static uint64_t desc_calls[2], submit_slow, submit_5ms, submit_peak;
void nx_vk_descriptor_note(unsigned ordinary)
{
    if (++desc_local[ordinary]==256) {
        desc_local[ordinary]=0;
        VK_ADD(desc_calls[ordinary],256);
    }
}
void nx_vk_submit_done(uint64_t start,int status)
{
    uint64_t elapsed=horizon_interrupt_time()-start, old=VK_READ(submit_peak);
    VK_ADD(submit_time,elapsed);
    if (elapsed>=10000) VK_ADD(submit_slow,1);
    if (elapsed>=50000) VK_ADD(submit_5ms,1);
    while (old<elapsed && !__atomic_compare_exchange_n(&submit_peak,&old,elapsed,1,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    if (!status) VK_ADD(submits,1);
    else VK_ADD(submit_errors,1);
}
void nx_vk_query_done(struct vkGetQueryPoolResults_params *p,unsigned long long start)
{
    uint64_t now=horizon_interrupt_time(), elapsed=now-start, old=VK_READ(max_driver);
    while (old<elapsed && !__atomic_compare_exchange_n(&max_driver,&old,elapsed,1,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    VK_ADD(calls,1);
    VK_ADD(driver_time,elapsed);
    if (p->result==VK_NOT_READY) VK_ADD(misses,1);
    if (p->result<0) VK_ADD(failures,1);
    if (p->flags&VK_QUERY_RESULT_WAIT_BIT) VK_ADD(blocking,1);
    struct nx_poll_result r=nx_poll_step(&poll_state,(uintptr_t)p->device,(uint64_t)p->queryPool,
        p->firstQuery,p->queryCount,p->flags,p->result,now,VK_READ(submits));
    if (r.closed) VK_ADD(finished,1);
    if ((r.closed || r.yield) && !__atomic_exchange_n(&peak_busy,1,__ATOMIC_ACQUIRE)) {
        if (r.span>peak.span) {
            peak.span=r.span; peak.pool=(uint64_t)p->queryPool; peak.first=p->firstQuery;
            peak.polls=r.polls; peak.tid=nx_last_tid; peak.submits=r.submits; peak.flags=p->flags;
        }
        __atomic_store_n(&peak_busy,0,__ATOMIC_RELEASE);
    }
    if (r.yield) { VK_ADD(yields,1); svcSleepThread(-1); }
}
void nx_vk_report(void (*trace)(const char *))
{
    if (__atomic_exchange_n(&peak_busy,1,__ATOMIC_ACQUIRE)) return;
    __typeof__(peak) top=peak;
    peak.span=0;
    __atomic_store_n(&peak_busy,0,__ATOMIC_RELEASE);
    char line[480];
#define VK_NUM(x) ((unsigned long long)VK_READ(x))
    snprintf(line,sizeof(line),"[VK-QUERY] calls=%llu not_ready=%llu wait=%llu errors=%llu driver_us=%llu max_us=%llu "
        "yields=%llu closed=%llu fast_query=%llu fast_fence=%llu fast_event=%llu submits=%llu submit_us=%llu submit_errors=%llu",
        VK_NUM(calls),VK_NUM(misses),VK_NUM(blocking),VK_NUM(failures),VK_NUM(driver_time)/10,VK_NUM(max_driver)/10,
        VK_NUM(yields),VK_NUM(finished),VK_NUM(fast[0]),VK_NUM(fast[1]),VK_NUM(fast[2]),
        VK_NUM(submits),VK_NUM(submit_time)/10,VK_NUM(submit_errors));
    trace(line);
    snprintf(line,sizeof(line),"[VK-DESC] direct_templates=%llu ordinary_calls=%llu submit_ge1ms=%llu submit_ge5ms=%llu interval_max_us=%llu",
        VK_NUM(desc_calls[0]),VK_NUM(desc_calls[1]),VK_NUM(submit_slow),VK_NUM(submit_5ms),
        (unsigned long long)__atomic_exchange_n(&submit_peak,0,__ATOMIC_RELAXED)/10);
    trace(line);
    if (top.span) {
        snprintf(line,sizeof(line),"[VK-POLL] tid=%u pool=%llx first=%u flags=%x polls=%u span_us=%llu concurrent_submits=%u",
            top.tid,(unsigned long long)top.pool,top.first,top.flags,top.polls,(unsigned long long)top.span/10,top.submits);
        trace(line);
    }
}

/* Preserve Wine's handle unwrapping and its selected driver. The element
 * indices come from the same generated headers as the Unix dispatch table. */
int nx_vk_dispatch(unsigned op,const uint64_t a[8])
{
    VK_ADD(fast[op],1);
    if (!op) {
        struct vkGetQueryPoolResults_params p={.device=(VkDevice)a[0],.queryPool=(VkQueryPool)a[1],
            .firstQuery=a[2],.queryCount=a[3],.dataSize=a[4],.pData=(void *)a[5],.stride=a[6],.flags=a[7]};
        if (__wine_unix_call_funcs[unix_vkGetQueryPoolResults](&p)) return VK_ERROR_UNKNOWN;
        return p.result;
    }
    if (op==1) {
        struct vkGetFenceStatus_params p={.device=(VkDevice)a[0],.fence=(VkFence)a[1]};
        if (__wine_unix_call_funcs[unix_vkGetFenceStatus](&p)) return VK_ERROR_UNKNOWN;
        return p.result;
    }
    struct vkGetEventStatus_params p={.device=(VkDevice)a[0],.event=(VkEvent)a[1]};
    if (__wine_unix_call_funcs[unix_vkGetEventStatus](&p)) return VK_ERROR_UNKNOWN;
    return p.result;
}
#endif

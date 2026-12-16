/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Called only at a native stop after Box64 has materialized guest registers.
 * Pinned ARM64EC ucrtbase 6021e65a3088. Match mapped code, not import names. */
#pragma once
#include "wait_trace.h"
extern int wine_nx_jit_data_page(uintptr_t, int);
static uintptr_t crt_base;
static unsigned crt_seen, crt_mismatch;
static const unsigned crt_offset[]={0xf8db8,0xf9fa4,0xfa5b0};
static const unsigned char crt_code[][16]={
    {0x7b,4,0,0x14,0x8d,0xee,2,0,0xff,0x83,1,0xd1,0xf3,0x2b,0,0xf9},
    {0xc2,0x2d,0,0xb4,8,0,1,0xcb,0x1f,1,2,0xeb,0x62,8,0,0x54},
    {0xe8,0xc3,0,0xb2,0x29,0x1c,0,0x12,0x5f,0x40,0,0xf1,0x28,0x7d,8,0x9b}
};
void nx_crt_map(uintptr_t base, size_t size)
{
    if (size==0x1f0000) __atomic_store_n(&crt_base,base,__ATOMIC_RELEASE);
}
static inline int mem_range(uintptr_t,size_t,uintptr_t,int);
#include "box64_runtime_calls.h"
#ifdef WINE_NX_VULKAN
#include "box64_vk_calls.h"
#endif
void nx_crt_unmap(uintptr_t base)
{
    leaf_unmap(base);
#ifdef WINE_NX_VULKAN
    vk_unmap(base);
#endif
    if (__atomic_load_n(&crt_base,__ATOMIC_RELAXED)==base)
        __atomic_compare_exchange_n(&crt_base,&base,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}

struct mem_stats {
    uint64_t ops[3], bytes, tiny, small, fast, fallback, caller, length;
    uint64_t samples, ticks;
    unsigned tid;
};
static struct mem_stats mem_workers[256];
static __thread struct mem_stats *mem_slot;
static inline void mem_note(unsigned op, size_t n, uintptr_t caller, int fast)
{
    unsigned tid=nx_last_tid;
    if (!tid) return;
    struct mem_stats *s=mem_slot;
    if (!s || __atomic_load_n(&s->tid,__ATOMIC_RELAXED)!=tid) {
        s=NULL;
        for (unsigned j=0;j<256;j++) {
            struct mem_stats *p=&mem_workers[((tid>>2)+j)&255];
            unsigned id=0;
            if (__atomic_compare_exchange_n(&p->tid,&id,tid,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED) || id==tid) {
                s=p;
                break;
            }
        }
        if (!s) return;
        mem_slot=s;
    }
    /* Wine TIDs are unique among live threads. Only this worker writes. */
#define INC(field,n) __atomic_store_n(&s->field,__atomic_load_n(&s->field,__ATOMIC_RELAXED)+(n),__ATOMIC_RELAXED)
    INC(ops[op],1);
    if (fast) INC(fast,1);
    else INC(fallback,1);
    INC(bytes,n);
    if (n<=64) INC(tiny,1);
    else if (n<=1024) INC(small,1);
#undef INC
    __atomic_store_n(&s->caller,caller,__ATOMIC_RELAXED);
    __atomic_store_n(&s->length,n,__ATOMIC_RELAXED);
}

/* Single periodic flusher. Report the three busiest workers by interval
 * call count. The caller and length are last observations, not averages. */
void nx_mem_report(void (*trace)(const char *))
{
    leaf_report(trace);
    static uint64_t prev[256];
    static uintptr_t old_base;
    static unsigned old_seen, old_mismatch;
    uintptr_t base=__atomic_load_n(&crt_base,__ATOMIC_ACQUIRE);
    unsigned seen=__atomic_load_n(&crt_seen,__ATOMIC_RELAXED);
    unsigned mismatch=__atomic_load_n(&crt_mismatch,__ATOMIC_RELAXED);
    if (base!=old_base || seen!=old_seen || mismatch!=old_mismatch) {
        char msg[128];
        snprintf(msg,sizeof(msg),"[CRT-GATE] base=%llx seen_mask=%x mismatch_mask=%x",
            (unsigned long long)base,seen,mismatch);
        trace(msg);
        old_base=base; old_seen=seen; old_mismatch=mismatch;
    }
    struct mem_stats *top[3]={0};
    uint64_t delta[3]={0};
#define GET(x) __atomic_load_n(&s->x,__ATOMIC_RELAXED)
    for (unsigned j=0;j<256;j++) {
        struct mem_stats *s=mem_workers+j;
        if (!GET(tid)) continue;
        uint64_t total=GET(fast)+GET(fallback), d=total-prev[j];
        prev[j]=total;
        for (unsigned k=0;k<3 && d;k++) if (d>delta[k]) {
            struct mem_stats *old=top[k];
            uint64_t v=delta[k];
            top[k]=s; delta[k]=d; s=old; d=v;
        }
    }
    for (unsigned k=0;k<3 && top[k];k++) {
        struct mem_stats *s=top[k];
        char msg[448];
#define NUM(x) (unsigned long long)GET(x)
        snprintf(msg,sizeof(msg),"[CRT-MEM] tid=%u interval_calls=%llu copy=%llu move=%llu set=%llu "
            "bytes=%llu le64=%llu from65to1024=%llu fast=%llu fallback=%llu last_return=%llx last_size=%llu samples=%llu sample_ns=%llu",
            GET(tid),(unsigned long long)delta[k],NUM(ops[0]),NUM(ops[1]),NUM(ops[2]),NUM(bytes),
            NUM(tiny),NUM(small),NUM(fast),NUM(fallback),NUM(caller),NUM(length),NUM(samples),(unsigned long long)armTicksToNs(GET(ticks)));
        trace(msg);
#undef NUM
    }
#undef GET
}

static inline int mem_range(uintptr_t p,size_t n,uintptr_t limit,int write)
{
    if (!n) return 1;
    if (p<65536 || p>=limit || n>limit-p) return 0;
    uintptr_t last=(p+n-1)&~(uintptr_t)4095;
    for (uintptr_t page=p&~(uintptr_t)4095;;page+=4096) {
        if (!wine_nx_jit_data_page(page,write)) return 0;
        if (page==last) return 1;
    }
}

static inline int mem_inline(struct nx_engine *engine,uintptr_t pc)
{
    uintptr_t base=__atomic_load_n(&crt_base,__ATOMIC_ACQUIRE);
    if (!base || pc-base<crt_offset[0] || pc-base>crt_offset[2]) return 0;
    unsigned op=0;
    while (op<3 && pc-base!=crt_offset[op]) op++;
    if (op==3) return 0;
    if (memcmp((const void *)pc,crt_code[op],16)) {
        __atomic_fetch_or(&crt_mismatch,1u<<op,__ATOMIC_RELAXED);
        return 0;
    }
    if (!(__atomic_load_n(&crt_seen,__ATOMIC_RELAXED)&(1u<<op)))
        __atomic_fetch_or(&crt_seen,1u<<op,__ATOMIC_RELAXED);
    static __thread unsigned cadence;
    uint64_t start=(cadence++&255) ? 0 : armGetSystemTick();
    x64emu_t *emu=&engine->emu;
    uintptr_t sp=emu->regs[_SP].q[0], dst=emu->regs[_CX].q[0], src=emu->regs[_DX].q[0];
    uintptr_t ret=0, limit=engine->address_limit;
    size_t n=emu->regs[_R8].q[0];
    if (engine->previous || engine->completion || (emu->eflags.x64&0x100) ||
        (sp&7) || !mem_range(sp,8,limit,0)) goto fallback;
    memcpy(&ret,(void *)sp,8);
    if (ret<65536 || ret>=limit || amd64_stop_address(engine,ret) ||
        n>16384 || !mem_range(dst,n,limit,1) || (op!=2 && !mem_range(src,n,limit,0)) ||
        (n && dst<sp+8 && dst+n>sp)) goto fallback;
    if (n) {
        if (op==2) memset((void *)dst,(int)(unsigned char)src,n);
        else memmove((void *)dst,(const void *)src,n);
    }
    emu->regs[_AX].q[0]=dst;
    emu->regs[_SP].q[0]=sp+8;
    emu->ip.q[0]=ret;
    uint64_t elapsed=start ? armGetSystemTick()-start : 0;
    mem_note(op,n,ret,1);
    if (start && mem_slot && __atomic_load_n(&mem_slot->tid,__ATOMIC_RELAXED)==nx_last_tid) {
        __atomic_add_fetch(&mem_slot->ticks,elapsed,__ATOMIC_RELAXED);
        __atomic_add_fetch(&mem_slot->samples,1,__ATOMIC_RELAXED);
    }
    return 1;
fallback:
    mem_note(op,n,ret,0);
    return 0;
}

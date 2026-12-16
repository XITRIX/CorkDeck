/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <assert.h>
#include <string.h>
#include "../source/vk_poll.h"

enum { _SP,_AX,_CX,_DX,_R8,_R9 };
typedef struct {
    struct { uint64_t q[1]; } regs[6],ip;
    struct { uint64_t x64; } eflags;
} x64emu_t;
static struct nx_engine {
    unsigned previous,completion,native_fpcr,links;
    uintptr_t address_limit;
    x64emu_t emu;
} engine,*active_engine=&engine;
static unsigned mock_fpcr=7,pinned=1,expected,calls;
static int result, wine_nx_box64_recycle_enabled=1;
static uint64_t stack[10],data;
static unsigned char pe[0xf0000];
#define __builtin_aarch64_get_fpcr() mock_fpcr
#define __builtin_aarch64_set_fpcr(x) (mock_fpcr=(x))
static void wine_nx_box64_unpin(void) { assert(pinned); pinned=0; }
static void pin_dispatch(unsigned links) { assert(!pinned && links==42); pinned=1; }
static int mem_range(uintptr_t p,size_t n,uintptr_t limit,int write)
{
    return p<limit && (write ? p==(uintptr_t)&data && n==8 : p==(uintptr_t)stack && n<=sizeof stack);
}
static int amd64_stop_address(struct nx_engine *e,uintptr_t p) { return p==65536; }
int nx_vk_dispatch(unsigned op,const uint64_t *a)
{
    assert(!active_engine && !pinned && mock_fpcr==13 && op==expected);
    assert(a[0]==1 && a[1]==2);
    if (!op) assert(a[2]==3 && a[3]==1 && a[4]==8 && a[5]==(uintptr_t)&data && a[6]==8 && !a[7]);
    calls++;
    return result;
}
#include "../source/box64_vk_calls.h"
int main(void)
{
    struct nx_poll s={0};
    for (unsigned i=1;i<=192;i++) {
        struct nx_poll_result r=nx_poll_step(&s,1,2,3,1,0,1,i*20,5);
        assert(r.polls==i && r.yield==(i==64 || i==192));
    }
    struct nx_poll_result r=nx_poll_step(&s,1,2,3,1,0,0,4000,7);
    assert(r.closed && r.polls==192 && r.submits==2 && !s.polls);
    assert(nx_poll_step(&s,1,2,3,1,0,1,5000,7).polls==1);
    assert(nx_poll_step(&s,1,2,4,1,0,1,5020,7).polls==1);
    assert(nx_poll_step(&s,1,2,4,1,0,1,60000,7).polls==1);
    assert(nx_poll_step(&s,1,2,4,1,0,-4,60020,7).closed && !s.polls);
    assert(!nx_poll_step(&s,1,2,4,1,2,1,60040,7).yield && !s.polls);

    const unsigned offset[]={0x4366c,0x40228,0x401a4};
    const uint32_t words[][7]={
        {0xd10143ff,0xf90023fe,0xb0000268,0xa90087e0,0x52804fc1,0xf9412d00,0x29030fe2},
        {0xd100c3ff,0xf90013fe,0x90000288,0xa90087e0,0x910023e2,0xf9412d08,0x52804301},
        {0xd100c3ff,0xf90013fe,0x90000288,0xa90087e0,0x910023e2,0xf9412d08,0x528042e1}
    };
    uintptr_t base=(uintptr_t)pe;
    nx_vk_map(base,sizeof pe);
    engine.address_limit=UINTPTR_MAX; engine.native_fpcr=13; engine.links=42;
    x64emu_t *e=&engine.emu;
    e->regs[_CX].q[0]=1; e->regs[_DX].q[0]=2; e->regs[_R8].q[0]=3; e->regs[_R9].q[0]=1;
    stack[0]=0x123456; stack[5]=stack[7]=8; stack[6]=(uintptr_t)&data;
    for (expected=0;expected<3;expected++) {
        uintptr_t pc=base+offset[expected];
        e->regs[_SP].q[0]=(uintptr_t)stack;
        assert(!vk_inline(&engine,pc));
        memcpy(pe+offset[expected],words[expected],sizeof words[0]);
        if (!expected) {
            stack[8]=2; assert(!vk_inline(&engine,pc)); stack[8]=0;
            engine.previous=1; assert(!vk_inline(&engine,pc)); engine.previous=0;
        }
        for (result=-4;result<=1;result++) {
            e->regs[_SP].q[0]=(uintptr_t)stack;
            assert(vk_inline(&engine,pc) && pinned && mock_fpcr==7 && active_engine==&engine);
            assert(e->regs[_AX].q[0]==(uint32_t)result && e->ip.q[0]==stack[0]);
            assert(e->regs[_SP].q[0]==(uintptr_t)(stack+1));
        }
    }
    vk_unmap(base);
    e->regs[_SP].q[0]=(uintptr_t)stack;
    assert(!vk_inline(&engine,base+offset[0]) && calls==18);
}

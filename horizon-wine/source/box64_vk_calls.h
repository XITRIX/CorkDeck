/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Verified ARM64EC winevulkan entrypoints. Only poll-style calls bypass the
 * PE transition. The Windows x64 stack stores argument 5 at RSP + 40. */
static uintptr_t vk_pe;
extern int nx_vk_dispatch(unsigned,const uint64_t *);
void nx_vk_map(uintptr_t base,size_t size)
{
    if (size==0xf0000) __atomic_store_n(&vk_pe,base,__ATOMIC_RELEASE);
}
static void vk_unmap(uintptr_t base)
{
    if (__atomic_load_n(&vk_pe,__ATOMIC_RELAXED)==base)
        __atomic_compare_exchange_n(&vk_pe,&base,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}
static inline int vk_inline(struct nx_engine *engine,uintptr_t pc)
{
    uintptr_t base=__atomic_load_n(&vk_pe,__ATOMIC_ACQUIRE);
    if (!base || engine->previous || engine->completion) return 0;
    unsigned op;
    switch (pc-base) {
    case 0x4366c: op=0; break;
    case 0x40228: op=1; break;
    case 0x401a4: op=2; break;
    default: return 0;
    }
    static const uint32_t sig[][7]={
        {0xd10143ff,0xf90023fe,0xb0000268,0xa90087e0,0x52804fc1,0xf9412d00,0x29030fe2},
        {0xd100c3ff,0xf90013fe,0x90000288,0xa90087e0,0x910023e2,0xf9412d08,0x52804301},
        {0xd100c3ff,0xf90013fe,0x90000288,0xa90087e0,0x910023e2,0xf9412d08,0x528042e1}
    };
    x64emu_t *emu=&engine->emu;
    uintptr_t sp=emu->regs[_SP].q[0],ret,limit=engine->address_limit;
    if ((emu->eflags.x64&0x100) || (sp&7) || !mem_range(sp,op ? 8 : 72,limit,0) ||
        memcmp((const void *)pc,sig[op],sizeof(sig[op]))) return 0;
    memcpy(&ret,(void *)sp,8);
    if (ret<65536 || ret>=limit || amd64_stop_address(engine,ret)) return 0;
    uint64_t a[8]={emu->regs[_CX].q[0],emu->regs[_DX].q[0],emu->regs[_R8].q[0],emu->regs[_R9].q[0]};
    if (!a[0] || !a[1]) return 0;
    if (!op) {
        memcpy(a+4,(void *)(sp+40),32);
        if ((a[7]&2) || !a[4] || a[4]>16384 || !mem_range(a[5],a[4],limit,1) ||
            (a[5]<sp+72 && a[5]+a[4]>sp)) return 0;
    }
    /* At this boundary native continuations have unwound. Let recycling
     * proceed while the driver runs and reacquire a current link table. */
    unsigned fpcr=__builtin_aarch64_get_fpcr();
    if (wine_nx_box64_recycle_enabled) wine_nx_box64_unpin();
    active_engine=NULL;
    if (fpcr!=engine->native_fpcr) __builtin_aarch64_set_fpcr(engine->native_fpcr);
    int result=nx_vk_dispatch(op,a);
    __builtin_aarch64_set_fpcr(fpcr);
    active_engine=engine;
    pin_dispatch(engine->links);
    emu->regs[_AX].q[0]=(uint32_t)result;
    emu->regs[_SP].q[0]=sp+8;
    emu->ip.q[0]=ret;
    return 1;
}

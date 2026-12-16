/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Native ARM64EC leaf calls. No Wine callbacks or locks inside the pinned
 * dispatcher. Unknown DLLs, expansion TLS slots and unusual frames go to Wine. */
static uintptr_t nx_kbase, nx_ntbase, nx_k32base;
enum { LEAF_ERROR_GET=6, LEAF_ERROR_SET, LEAF_FLS, LEAF_TID, LEAF_TICK64, LEAF_TICK32, LEAF_COUNT };
extern uint64_t wine_nx_leaf_ticks(void);
static uint64_t leaf_counts[LEAF_COUNT];
static __thread unsigned leaf_pending[LEAF_COUNT];
extern unsigned long long horizon_interrupt_time(void);
void nx_leaf_map(uintptr_t base,size_t size,int kernel)
{
    if (kernel==2) {
        if (size==0x110000) __atomic_store_n(&nx_k32base,base,__ATOMIC_RELEASE);
        return;
    }
    if (size==(kernel ? 0x3c0000 : 0x1c0000))
        __atomic_store_n(kernel ? &nx_kbase : &nx_ntbase,base,__ATOMIC_RELEASE);
}
static void leaf_unmap(uintptr_t base)
{
    uintptr_t expected=base;
    if (__atomic_load_n(&nx_k32base,__ATOMIC_RELAXED)==base)
        __atomic_compare_exchange_n(&nx_k32base,&expected,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    expected=base;
    if (__atomic_load_n(&nx_kbase,__ATOMIC_RELAXED)==base)
        __atomic_compare_exchange_n(&nx_kbase,&expected,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    expected=base;
    if (__atomic_load_n(&nx_ntbase,__ATOMIC_RELAXED)==base)
        __atomic_compare_exchange_n(&nx_ntbase,&expected,0,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}
static void leaf_report(void (*trace)(const char *))
{
    static uint64_t last[LEAF_COUNT];
    uint64_t now[LEAF_COUNT];
    for (unsigned j=0;j<LEAF_COUNT;j++) now[j]=__atomic_load_n(&leaf_counts[j],__ATOMIC_RELAXED);
    if (!memcmp(last,now,sizeof(now))) return;
    memcpy(last,now,sizeof(now));
    char msg[192];
    snprintf(msg,sizeof(msg),"[NATIVE-LEAF] batched_tls=%llu qpc=%llu frequency=%llu cs_enter=%llu cs_leave=%llu srw_enter=%llu",
        (unsigned long long)now[0],(unsigned long long)now[1],(unsigned long long)now[2],
        (unsigned long long)now[3],(unsigned long long)now[4],(unsigned long long)now[5]);
    trace(msg);
    snprintf(msg,sizeof(msg),"[NATIVE-TEB] get_error=%llu set_error=%llu fls=%llu thread_id=%llu ticks64=%llu ticks32=%llu",
        (unsigned long long)now[6],(unsigned long long)now[7],(unsigned long long)now[8],
        (unsigned long long)now[9],(unsigned long long)now[10],(unsigned long long)now[11]);
    trace(msg);
}
static inline int leaf_inline(struct nx_engine *engine,uintptr_t pc)
{
    static const uint32_t sig[][4]={
        {0x7100fc1f,0xb9006a5f,0x54000088,0x8b204e48},
        {0xf81f0ffe,0xaa1f03e1,0x94004d60,0x52800020},
        {0x5292d009,0xaa0003e8,0x52800020,0x72a01309},
        {0xf81f0ff3,0xf90007fe,0xf9401008,0xb4000588},
        {0xd10083ff,0xf9000bf3,0xf9000ffe,0xb9400c08},
        {0xd100c3ff,0xa90153f3,0xa9027bf5,0xaa0003f3},
        {0xb9406a40,0xd65f03c0,0x0000c505,0xd10103ff},
        {0xb9006a40,0xd65f03c0,0x00051d75,0xf81f0ffe},
        {0xf81f0ffe,0xf0000468,0x910023e1,0xf943b508},
        {0xb9404a40,0xd65f03c0,0x0000aec5,0},
        {0xf00002e8,0xf9412108,0xb9432509,0xb943210a},
        {0xf00002e8,0xf9412108,0xb9432100,0xd65f03c0}
    };
    uintptr_t kb=__atomic_load_n(&nx_kbase,__ATOMIC_ACQUIRE);
    unsigned op;
    if (kb && pc-kb==0xe3524) op=0;
    else if (kb && pc-kb==0xe23ec) op=LEAF_ERROR_GET;
    else if (kb && pc-kb==0xe3c30) op=LEAF_FLS;
    else {
        uintptr_t nt=__atomic_load_n(&nx_ntbase,__ATOMIC_ACQUIRE);
        if (!nt) return 0;
        if (pc-nt==0xd9c68) op=1;
        else if (pc-nt==0xd9c84) op=2;
        else if (pc-nt==0xd077c) op=3;
        else if (pc-nt==0xd0984) op=4;
        else if (pc-nt==0xd0cc4) op=5;
        else if (pc-nt==0x967cc) op=LEAF_ERROR_SET;
        else {
            uintptr_t k32=__atomic_load_n(&nx_k32base,__ATOMIC_ACQUIRE);
            if (!k32) return 0;
            if (pc-k32==0x5405c) op=LEAF_TID;
            else if (pc-k32==0x51848) op=LEAF_TICK64;
            else if (pc-k32==0x51870) op=LEAF_TICK32;
            else return 0;
        }
    }
    x64emu_t *emu=&engine->emu;
    uintptr_t sp=emu->regs[_SP].q[0],arg=emu->regs[_CX].q[0],ret,result;
    if (engine->previous || engine->completion || (emu->eflags.x64&0x100) ||
        (sp&7) || !mem_range(sp,8,engine->address_limit,0) ||
        memcmp((const void *)pc,sig[op],op==LEAF_TID ? 12 : 16)) return 0;
    memcpy(&ret,(void *)sp,8);
    if (ret<65536 || ret>=engine->address_limit || amd64_stop_address(engine,ret)) return 0;
    if (op>=LEAF_ERROR_GET) {
        TEB *teb=(TEB *)engine->gs_base;
        if (!teb || teb!=NtCurrentTeb()) return 0;
        if (op==LEAF_ERROR_GET) result=teb->LastErrorValue;
        else if (op==LEAF_ERROR_SET) {
            teb->LastErrorValue=(uint32_t)arg;
            result=arg; /* the pinned setter stores w0 and returns with x0 intact */
        } else if (op==LEAF_TID) result=(uint32_t)(uintptr_t)teb->ClientId.UniqueThread;
        else if (op==LEAF_FLS) {
            /* Only Wine's first 16-slot chunk. Reload it on every call:
             * a fiber switch changes the current TEB's FlsSlots. */
            unsigned index=(uint32_t)arg;
            TEB_FLS_DATA *fls=teb->FlsSlots;
            if (!index || index>=16 || !fls || ((uintptr_t)fls&7) ||
                !mem_range((uintptr_t)fls,sizeof(*fls),engine->address_limit,0)) return 0;
            void **chunk=fls->fls_data_chunks[0];
            if (!chunk || ((uintptr_t)chunk&7) ||
                !mem_range((uintptr_t)chunk,(index+2)*sizeof(void *),engine->address_limit,0)) return 0;
            result=(uintptr_t)chunk[index+1];
            teb->LastErrorValue=0;
        } else {
            result=wine_nx_leaf_ticks();
            if (result==UINT64_MAX) return 0;
            if (op==LEAF_TICK32) result=(uint32_t)result;
        }
    } else if (!op) {
        TEB *teb=(TEB *)engine->gs_base;
        unsigned index=(unsigned)arg;
        if (!teb || teb!=NtCurrentTeb() || index>=64) return 0;
        teb->LastErrorValue=0;
        result=(uintptr_t)teb->TlsSlots[index];
    } else if (op>=3) {
        size_t size=op==5 ? 8 : sizeof(RTL_CRITICAL_SECTION);
        TEB *teb=(TEB *)engine->gs_base;
        if (!teb || teb!=NtCurrentTeb() || (arg&7) ||
            !mem_range(arg,size,engine->address_limit,1) || (arg<sp+8 && arg+size>sp)) return 0;
        if (op==5) {
            /* Wine's low bit denotes exclusive ownership, high half counts
             * owners. Shared waiters are invisible, so release stays in Wine. */
            uint32_t zero=0;
            if (!__atomic_compare_exchange_n((uint32_t *)arg,&zero,0x10001,0,
                                              __ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST)) return 0;
        } else {
            RTL_CRITICAL_SECTION *cs=(RTL_CRITICAL_SECTION *)arg;
            void *owner=teb->ClientId.UniqueThread;
            if (!owner) return 0;
            if (op==3) {
                int32_t expected=-1;
                if (__atomic_compare_exchange_n(&cs->LockCount,&expected,0,0,
                                                 __ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST)) {
                    cs->OwningThread=owner;
                    cs->RecursionCount=1;
                } else {
                    if (__atomic_load_n(&cs->OwningThread,__ATOMIC_RELAXED)!=owner ||
                        cs->RecursionCount<=0 || cs->RecursionCount==INT32_MAX ||
                        expected<0 || expected==INT32_MAX ||
                        !__atomic_compare_exchange_n(&cs->LockCount,&expected,expected+1,0,
                                                     __ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST)) return 0;
                    cs->RecursionCount++;
                }
            } else if (cs->OwningThread==owner && cs->RecursionCount>1) {
                /* A recursive leave retains ownership even with waiters. */
                if (__atomic_load_n(&cs->LockCount,__ATOMIC_ACQUIRE)<cs->RecursionCount-1) return 0;
                cs->RecursionCount--;
                __atomic_sub_fetch(&cs->LockCount,1,__ATOMIC_SEQ_CST);
            } else {
                int32_t expected=0;
                if (cs->OwningThread!=owner || cs->RecursionCount!=1 ||
                    __atomic_load_n(&cs->LockCount,__ATOMIC_ACQUIRE)!=0) return 0;
                cs->RecursionCount=0;
                cs->OwningThread=NULL;
                if (!__atomic_compare_exchange_n(&cs->LockCount,&expected,-1,0,
                                                   __ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST)) {
                    /* A waiter arrived. We still own the section. Restore
                     * the entry state so Wine performs its wake exactly once. */
                    cs->OwningThread=owner;
                    cs->RecursionCount=1;
                    return 0;
                }
            }
        }
        result=0;
    } else {
        if ((arg&7) || arg==sp || !mem_range(arg,8,engine->address_limit,1)) return 0;
        uint64_t value=op==1 ? horizon_interrupt_time() : 10000000;
        memcpy((void *)arg,&value,8);
        result=1;
    }
    emu->regs[_AX].q[0]=result;
    emu->regs[_SP].q[0]=sp+8;
    emu->ip.q[0]=ret;
    if (++leaf_pending[op]==256) {
        __atomic_add_fetch(&leaf_counts[op],256,__ATOMIC_RELAXED);
        leaf_pending[op]=0;
    }
    return 1;
}

/* Included by thread_profile.c to share its registry, sampling lock and clock.
 * The sampler owns the counters. Only immutable image copies and live FEX
 * publication ranges cross threads. No symbol resolution while paused. */
#include "hot_profile.h"
#include "hot_core.h"
#include "hot_blocks.h"
#include "crash_recorder.h"
#include <stdlib.h>
#include <stdatomic.h>

#define HOT_IMAGES 384
#define HOT_RANGES 524288
struct hot_module {
    char name[96];
    uintptr_t base;
    size_t size;
    struct hot_function *func;
    unsigned count;
};
/* Diagnostic subgroups only. Never dereference a sampled register. */
struct hot_sync_site {
    uintptr_t key;
    unsigned samples, tid;
    uint64_t ticks;
};
struct hot_state {
    struct hot_sync_site sync[3][2][64];
    unsigned sync_overflow[3][2];
    struct hot_table tables[2][2];
    struct hot_index blocks;
    struct hot_module images[HOT_IMAGES];
    struct hot_function ranges[HOT_RANGES];
    char *names;
    unsigned used, nimages, missed, bad_pc, no_ranges;
    uint64_t started, marker;
    unsigned failed_resume, last_error, jit_samples, block_only;
};
static struct hot_state *hot;
static pthread_mutex_t hot_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int hot_game;


static int hot_init(void)
{
    FILE *f = fopen(NX_HOT_SYMBOLS, "rb");
    if (!f) return 0;
    uint32_t head[5];
    if (fread(head,1,sizeof head,f)!=sizeof head || memcmp(head,"H501",4) ||
        head[1]!=(uintptr_t)wine_nx_profile_start-runtime_base ||
        head[2]!=(uintptr_t)nx_hot_publish-runtime_base ||
        !head[3] || head[3]>150000 || !head[4] || head[4]>(8u<<20)) goto bad;
    hot = calloc(1,sizeof *hot);
    if (!hot) goto bad;
    hot->names = malloc(head[4]);
    if (!hot->names || fread(hot->ranges,sizeof(*hot->ranges),head[3],f)!=head[3] ||
        fread(hot->names,1,head[4],f)!=head[4] || hot->names[head[4]-1]) goto bad;
    for (unsigned i=0;i<head[3];i++)
        if (hot->ranges[i].name>=head[4] || (i && hot->ranges[i].begin<=hot->ranges[i-1].begin)) goto bad;
    fclose(f);
    hot->images[0]=(struct hot_module){"CorkDeck",runtime_base,runtime_end-runtime_base,hot->ranges,head[3]};
    hot->used=head[3];
    hot->nimages=1;
    hot->started=armGetSystemTick();
    atomic_store(&hot_active,1);
    wine_nx_runtime_trace("[HOT50] loading started, hold L3 + R3 to start gameplay");
    return 1;
bad:
    fclose(f);
    if (hot) { free(hot->names); free(hot); hot=NULL; }
    wine_nx_runtime_trace("[HOT50] missing memory, invalid or mismatched symbol index");
    return -1;
}

void nx_hot_buttons(int both)
{
    static int held;
    if (!atomic_load(&hot_active) || atomic_load(&hot_game)) return;
    if (!both) { held=0; return; }
    if (++held==3) {
        hot->marker=armGetSystemTick();
        atomic_store(&hot_game,1);
        wine_nx_runtime_trace("[HOT50] gameplay started");
    }
}

/* Query complete spans before reading optional PE metadata. */
static int hot_readable(uintptr_t addr, size_t size)
{
    while (size) {
        MemoryInfo info;
        if (!readable(addr,&info)) return 0;
        size_t chunk=info.size-(addr-info.addr);
        if (!chunk) return 0;
        if (chunk>=size) return 1;
        addr+=chunk;
        size-=chunk;
    }
    return 1;
}

void nx_hot_image(const char *name, uintptr_t base, size_t size)
{
    if (!atomic_load(&hot_active) || !name || !base || !size) return;
    const char *leaf=name;
    for (const char *p=name; *p; ++p) if (*p=='/' || *p=='\\') leaf=p+1;
    struct hot_module m={.base=base,.size=size};
    for (unsigned i=0;i<sizeof m.name-1 && leaf[i];i++) m.name[i]=(unsigned char)leaf[i]<32?'_':leaf[i];
    unsigned stride=0, count=0;
    const uint8_t *pdata=NULL;
    if (size>=64 && hot_readable(base,64) && !memcmp((void*)base,"MZ",2)) {
        uint32_t off=hot_u32((void*)(base+60));
        if (size>=168 && off<=size-168 && hot_readable(base+off,168)) {
            const uint8_t *nt=(const uint8_t *)(base+off);
            unsigned machine=hot_u32(nt+4)&65535;
            if (hot_u32(nt)==0x4550 && (hot_u32(nt+24)&65535)==0x20b && hot_u32(nt+132)>=4) {
                unsigned rva=hot_u32(nt+160), bytes=hot_u32(nt+164);
                stride=machine==0x8664 ? 12 : (machine==0xaa64 || machine==0xa641 || machine==0xa64e) ? 8 : 0;
                if (stride && rva && rva<size && bytes<=size-rva && bytes/stride<=HOT_RANGES &&
                    hot_readable(base+rva,bytes)) {
                    pdata=(const uint8_t *)(base+rva);
                    count=bytes/stride;
                }
            }
        }
    }
    pthread_mutex_lock(&hot_lock);
    for (unsigned i=1;i<hot->nimages;i++) {
        if (hot->images[i].base==base && hot->images[i].size==size &&
            !strcmp(hot->images[i].name,m.name) && hot->images[i].count) {
            pthread_mutex_unlock(&hot_lock);
            return;
        }
    }
    if (hot->nimages<HOT_IMAGES) {
        m.func=hot->ranges+hot->used;
        if (count<=HOT_RANGES-hot->used) for (unsigned i=0;i<count;i++) {
            const uint8_t *p=pdata+i*stride;
            unsigned begin=hot_u32(p), end=hot_u32(p+4);
            if (!begin || begin>=size || (m.count && begin<=m.func[m.count-1].begin)) continue;
            if (stride==8) {
                unsigned words=0;
                if (end&3) words=(end>>2)&2047;
                else if (end && end<=size-4 && hot_readable(base+end,4))
                    words=hot_u32((void*)(base+end))&0x3ffff;
                end=begin+4*words;
            }
            if (begin<end && end<=size) m.func[m.count++]=(struct hot_function){begin,end,0};
        }
        if (!m.count) ++hot->no_ranges;
        hot->used+=m.count;
        hot->images[hot->nimages++]=m;
    } else ++hot->no_ranges;
    pthread_mutex_unlock(&hot_lock);
}

/* Release removes entries before the executable mapping can disappear. */
void nx_hot_publish(uintptr_t rx, size_t size)
{
    if (!atomic_load(&hot_active)) return;
    pthread_mutex_lock(&hot_lock);
    hot_insert(&hot->blocks,rx,size);
    pthread_mutex_unlock(&hot_lock);
}
void nx_hot_release(uintptr_t rx, size_t size)
{
    if (!atomic_load(&hot_active)) return;
    pthread_mutex_lock(&hot_lock);
    hot_remove(&hot->blocks,rx,size);
    pthread_mutex_unlock(&hot_lock);
}

enum { HOT_NATIVE, HOT_PE, HOT_FEX, HOT_BOX, HOT_FEX_RUNTIME };
static void hot_sync_sample(const char *name, uintptr_t lr, uintptr_t x0,
                            uint64_t ticks, unsigned tid, unsigned phase)
{
    unsigned kind;
    uintptr_t key;
    if (!strcmp(name,"native_mem_sync")) {
        kind=0;
        key=in_runtime(lr) && lr>=runtime_base+4 ? lr-4-runtime_base : 0;
    } else if (!strcmp(name,"mutexUnlock")) {
        kind=1;
        key=x0; /* probable mutex address on libounce's fast path */
    } else return;
    if (phase && armTicksToNs(armGetSystemTick()-hot->marker)>=20000000000ULL) phase=2;
    for (unsigned i=0;i<64;i++) {
        struct hot_sync_site *site=&hot->sync[phase][kind][i];
        if (site->samples && site->key!=key) continue;
        if (!site->samples) { site->key=key; site->tid=tid; }
        site->samples++;
        site->ticks+=ticks;
        return;
    }
    hot->sync_overflow[phase][kind]++;
}

static void hot_sample(uintptr_t pc, uintptr_t lr, uint64_t ticks, unsigned tid, int phase, int box, uintptr_t x0, Handle handle, uintptr_t sp, uint32_t esp_sample, uint64_t return_sp)
{
    uintptr_t host_pc=pc;
    int wait=0, precise=0;
    struct hot_site s={.caller=lr,.tid=tid,.type=box?HOT_BOX:HOT_PE};
    if (!pc) { ++hot->bad_pc; return; }
    if (!box && in_runtime(pc)) {
        s.type=HOT_NATIVE;
        if (pc>=runtime_base+4 && !(pc&3)) {
            int svc=nx_prof_svc_at(*(const uint32_t*)pc,*(const uint32_t*)(pc-4));
            if (svc==0x0b || svc==0x18 || svc==0x1a || svc==0x1c || svc==0x21 || svc==0x34) {
                wait=1;
                if (in_runtime(lr) && lr>=runtime_base+4) pc=lr-4;
            }
        }
    }
    if (!wait && !ticks) return;
    pthread_mutex_lock(&hot_lock);
    if (!box && s.type!=HOT_NATIVE) {
        const struct hot_block *b=hot_lookup(&hot->blocks,pc);
        if (b) {
            uintptr_t guest=hot_rip((const uint8_t*)b->rx,b->size,pc-b->rx,&precise);
            if (guest) {
                pc=guest;
                s.type=HOT_FEX;
                ++hot->jit_samples;
                if (!precise) ++hot->block_only;
            } else {
                s.type=HOT_FEX_RUNTIME;
                s.example=pc-b->rx;
                s.start=s.example&~63u;
                s.approximate=1;
            }
        }
    }
    if (!box && handle==nx_game.handle)
        nx_crash_execution(handle,tid,host_pc,lr,sp,s.type==HOT_FEX ? pc : 0,precise,esp_sample,return_sp);
    else if (!box)
        nx_crash_worker_execution(handle,tid,host_pc,lr,sp,s.type==HOT_FEX ? pc : 0,precise,esp_sample,return_sp);
    unsigned i=hot->nimages;
    if (s.type!=HOT_FEX_RUNTIME) {
        while (i && pc-hot->images[i-1].base>=hot->images[i-1].size) i--;
        if (!i) { ++hot->bad_pc; pthread_mutex_unlock(&hot_lock); return; }
        s.image=--i;
        const struct hot_module *m=hot->images+i;
        s.example=pc-m->base;
        const struct hot_function *fn=hot_find(m->func,m->count,s.example);
        s.start=fn?fn->begin:s.example&~63u;
        s.approximate=!fn;
        if (!i && fn && !wait && s.type==HOT_NATIVE)
            hot_sync_sample(hot->names+fn->name,lr,x0,ticks,tid,phase);
    }
    pthread_mutex_unlock(&hot_lock);
    s.weight=wait?1:ticks;
    hot_add(&hot->tables[phase][wait],s);
}

/* Only the sampler writes reports, outside both registry locks. */
static void hot_report(int final)
{
    static const char *const source[]={"native","PE","FEX","Box64","FEX-stub"};
    const struct hot_site *top[HOT_TOP];
    int game=atomic_load(&hot_game);
    FILE *f=fopen(NX_HOT_LOG,"w");
    if (!f) { wine_nx_runtime_trace("[HOT50] cannot open report"); return; }
    pthread_mutex_lock(&hot_lock);
    unsigned blocks=hot->blocks.count, lost=hot->blocks.lost, modules=hot->nimages, missing=hot->no_ranges;
    pthread_mutex_unlock(&hot_lock);
    fprintf(f,"# HOT50 v1 final=%d ms=%llu gameplay_ms=%llu modules=%u no_ranges=%u blocks=%u lost_blocks=%u jit_samples=%u block_only=%u unmapped=%u missed=%u resume_errors=%u last_rc=%x\n",
            final,(unsigned long long)(armTicksToNs(armGetSystemTick()-hot->started)/1000000),
            game?(unsigned long long)(armTicksToNs(hot->marker-hot->started)/1000000):0,
            modules,missing,blocks,lost,hot->jit_samples,hot->block_only,hot->bad_pc,hot->missed,hot->failed_resume,hot->last_error);
    fprintf(f,"phase\tmetric\trank\tpercent\tsamples\test_cpu_us\tbackend\tmodule\tfunction_rva\tresolution\tname\texample_rva\texample_tid\texample_lr\n");
    for (unsigned phase=0;phase<2;phase++) for (unsigned w=0;w<2;w++) {
        const struct hot_table *t=&hot->tables[phase][w];
        const char *label=phase?"gameplay":"loading", *kind=w?"wait":"cpu";
        unsigned n=hot_top(t,top);
        fprintf(f,"# %s %s samples=%u dropped=%u\n",label,kind,t->samples,t->dropped);
        for (unsigned rank=0;rank<n;rank++) {
            const struct hot_site *s=top[rank];
            const struct hot_module *m=hot->images+s->image;
            const char *name="-";
            if (!s->image && !s->approximate) {
                const struct hot_function *fn=hot_find(m->func,m->count,s->start);
                if (fn) name=hot->names+fn->name;
            }
            fprintf(f,"%s\t%s\t%u\t%.3f\t%u\t%llu\t%s\t%s\t0x%x\t%s\t%s\t0x%x\t%u\t0x%llx\n",
                    label,kind,rank+1,100.0*s->weight/t->total,s->count,
                    w?0ULL:(unsigned long long)(armTicksToNs(s->weight)/1000),source[s->type],
                    s->type==HOT_FEX_RUNTIME?"dispatcher":m->name,s->start,
                    s->approximate?"region64":"function",name,s->example,s->tid,(unsigned long long)s->caller);
        }
    }
    for (unsigned phase=0;phase<3;phase++) for (unsigned kind=0;kind<2;kind++) {
        const char *label=phase==0?"loading":phase==1?"first20":"later";
        const char *metric=kind?"mutexUnlock_x0":"native_mem_sync_caller_rva";
        for (unsigned i=0;i<64;i++) {
            const struct hot_sync_site *site=&hot->sync[phase][kind][i];
            if (!site->samples) break;
            fprintf(f,"# sync %s %s=0x%llx samples=%u est_cpu_us=%llu example_tid=%u\n",
                    label,metric,(unsigned long long)site->key,site->samples,
                    (unsigned long long)(armTicksToNs(site->ticks)/1000),site->tid);
        }
        if (hot->sync_overflow[phase][kind])
            fprintf(f,"# sync %s %s overflow=%u\n",label,metric,hot->sync_overflow[phase][kind]);
    }
    if (fclose(f)) wine_nx_runtime_trace("[HOT50] report flush failed");
}

/* Do not dereference stacks or take runtime locks while a target is stopped.
 * Sample CPU deltas only within one short interval. Never charge time spent
 * writing a report or sleeping the console to the next observed function. */
static void hot_sampler(void)
{
    uint64_t last=armGetSystemTick(), saved=last;
    unsigned previous_phase=0, random=314159;
    hot_report(0);
    while (!(&wine_nx_quit_requested && wine_nx_quit_requested) && atomic_load(&hot_active)) {
        random=random*1664525u+1013904223u;
        svcSleepThread(4000000+(random>>12)*2);
        unsigned phase=atomic_load(&hot_game);
        uint64_t now=armGetSystemTick();
        int reset=phase!=previous_phase || armTicksToNs(now-last)>20000000;
        last=now;
        if (phase!=previous_phase || armTicksToNs(now-saved)>=30000000000ULL) {
            hot_report(0);
            saved=now;
            previous_phase=phase;
            reset=1;
        }
        for (unsigned i=0;i<NX_PROF_TARGETS;i++) {
            pthread_mutex_lock(&profile_mutex);
            Handle h=targets[i].handle;
            unsigned tid=targets[i].tid;
            if (!h || h==threadGetCurHandle()) { pthread_mutex_unlock(&profile_mutex); continue; }
            uint64_t ticks=thread_ticks(h), before=hot_prev[i];
            hot_prev[i]=ticks;
            uint64_t delta=(!reset && before && ticks>before)?ticks-before:0;
            ThreadContext ctx;
            Result rc=svcSetThreadActivity(h,ThreadActivity_Paused);
            if (R_SUCCEEDED(rc)) {
                for (int attempt=0;attempt<4;attempt++) {
                    rc=svcGetThreadContext3(&ctx,h);
                    if (R_SUCCEEDED(rc)) break;
                    svcSleepThread(0);
                }
                Result resume=svcSetThreadActivity(h,ThreadActivity_Runnable);
                if (R_FAILED(resume)) {
                    ++hot->failed_resume;
                    hot->last_error=resume;
                    for (int retry=0;retry<3 && R_FAILED(resume);retry++)
                        resume=svcSetThreadActivity(h,ThreadActivity_Runnable);
                    if (R_FAILED(resume)) targets[i].handle=0;
                }
            }
            pthread_mutex_unlock(&profile_mutex);
            if (R_FAILED(rc)) { hot->last_error=rc; ++hot->missed; continue; }
            uintptr_t guest=0;
            extern int wine_nx_fex_active __attribute__((weak));
            int box=(!&wine_nx_fex_active || !wine_nx_fex_active) && wine_nx_box64_pc_to_x86 && wine_nx_box64_pc_to_x86(ctx.pc.x,&guest);
            /* FEX 2612 x32 ESP is W8 and REG_CALLRET_SP is X25. Never dereference either. */
            hot_sample(box?guest:ctx.pc.x,ctx.lr,delta,tid,phase,box,ctx.cpu_gprs[0].x,h,ctx.sp,(uint32_t)ctx.cpu_gprs[8].x,ctx.cpu_gprs[25].x);
        }
    }
    hot_report(1);
}

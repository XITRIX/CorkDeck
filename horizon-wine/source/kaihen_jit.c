/* Compile once at image load, publish once via libounce, then share read-only.
 * No writable RX alias, live patching or block reuse is required. */
#include <switch.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "kaihen_jit.h"
#include "kaihen_mixed.h"

extern void wine_nx_runtime_trace(const char *);
enum { SLOTS = 32768, CAPACITY = 4 * 1024 * 1024 };
struct block {
    uintptr_t pc;
    unsigned int offset;
    uint8_t bytes, count, original[NX_SSE_BYTES];
    struct nx_inputs inputs;
    struct nx_exit exit;
    uint8_t mixed;
};
static struct block blocks[SLOTS];
static unsigned mixed_blocks;
static Jit arena;
static int created;
static uint8_t *rx;
static unsigned int used, compiled;
static atomic_uint published;
static __thread int synchronized;
static atomic_ullong hits, translated, replayed;
static atomic_ullong scalar_instructions, data_fallbacks, mixed_instructions;
static __thread unsigned int local_hits, local_ins, local_scalar, local_fallbacks, local_mixed;
uint8_t nx_jit_candidates[65536];

static unsigned int slot(uintptr_t pc)
{
    return ((pc >> 12) ^ pc) & (SLOTS - 1);
}

static void report(const char *state, Result rc)
{
    char line[320];
    snprintf(line,sizeof(line),"[KJIT] %s rc=%#x blocks=%u mixed=%u bytes=%u batches_of_256=%llu translated_lower_bound=%llu replays=%llu scalar_ins=%llu data_fallbacks=%llu mixed_ins=%llu",
             state,(unsigned)rc,compiled,mixed_blocks,used,atomic_load(&hits),atomic_load(&translated),atomic_load(&replayed),
             atomic_load(&scalar_instructions),atomic_load(&data_fallbacks),atomic_load(&mixed_instructions));
    wine_nx_runtime_trace(line);
}

unsigned int nx_jit_blocks(void)
{
    return atomic_load_explicit(&published,memory_order_acquire);
}

unsigned long long nx_jit_translated(void)
{
    return atomic_load_explicit(&translated,memory_order_relaxed);
}

void nx_jit_report(void)
{
    if (nx_jit_blocks()) report("active",0);
}

int nx_jit_stop(void)
{
    if (!created) return 1;
    atomic_store(&published,0);
    rx = NULL;
    memset(nx_jit_candidates,0,sizeof(nx_jit_candidates));
    Result rc = jitClose(&arena);
    report("close",rc);
    if (R_SUCCEEDED(rc)) created = 0;
    return R_SUCCEEDED(rc);
}

typedef int (*fragment_fn)(void *, const uint32_t *);
static unsigned int emit(uint8_t *rw, const struct nx_fragment *f)
{
    uint32_t bti = 0xd503245f; /* bti c */
    unsigned int offset = used;
    memcpy(rw+used,&bti,sizeof(bti));
    used += sizeof(bti);
    memcpy(rw+used,f->code,f->words*4);
    used += f->words*4;
    return offset;
}

/* Prioritize loop entries and both successors of short branches. Candidate
 * bytes need not be instruction boundaries until Box64 actually reaches them. */
static struct block *lookup(uintptr_t pc)
{
    unsigned h=slot(pc);
    for (unsigned i=0;i<8;i++) {
        struct block *b=&blocks[(h+i)&(SLOTS-1)];
        if (!b->pc || b->pc==pc) return b;
    }
    return NULL;
}

static unsigned prepare_mixed(uint8_t *rw, const uint8_t *p, size_t span, unsigned minimum)
{
    struct nx_mixed f;
    struct block *b=lookup((uintptr_t)p);
    if (!b || b->pc || nx_compile_mixed(p,span,&f)<minimum || used+4*f.words>CAPACITY) return 0;
    b->pc=(uintptr_t)p;
    b->offset=used;
    memcpy(rw+used,f.code,4*f.words);
    used+=4*f.words;
    b->mixed=1;
    b->exit=f.exit;
    b->bytes=f.bytes;
    b->count=f.count;
    memcpy(b->original,p,f.bytes);
    ++mixed_blocks;
    ++compiled;
    return f.bytes;
}

void nx_jit_start(const void *text, size_t size)
{
    const uint8_t *p = text;
    struct nx_fragment f;
    static const uint8_t probe[] = {0x0f,0x28,0xc1, 0xf3,0x0f,0x58,0xc1, 0xf3,0x0f,0x59,0xc1};
    float test[8][4] __attribute__((aligned(16))) = {{0},{3,4,5,6}};
    if (created || !p || !size) return;
    if (size > 4 * 1024 * 1024) size = 4 * 1024 * 1024;
    Result rc = jitCreate(&arena,CAPACITY);
    if (R_FAILED(rc)) { report("jitCreate failed; interpreter",rc); return; }
    created = 1;
    uint8_t *rw = jitGetRwAddr(&arena), *exec = jitGetRxAddr(&arena);
    if (!rw || !exec || rw == exec || rw == arena.src_addr) { report("no split buffer",0); goto fail; }
    memset(rw,0,CAPACITY);
    memset(blocks,0,sizeof(blocks));
    used = compiled = mixed_blocks = 0;
    synchronized = 0;
    if (!nx_compile_sse(probe,sizeof(probe),&f)) goto fail;
    emit(rw,&f);
    for (unsigned pass=0; pass<3; ++pass)
    for (size_t pos = 0; pos < size && used + sizeof(f) <= CAPACITY; ) {
        uintptr_t pc = (uintptr_t)(p+pos);
        size_t span = 4096 - (pc & 4095);
        if (span > size-pos) span = size-pos;
        MemoryInfo info;
        u32 page;
        if (R_FAILED(svcQueryMemory(&info,&page,pc)) || !(info.perm & Perm_R) ||
            info.addr > pc || info.size < span || pc-info.addr > info.size-span) {
            pos += span;
            continue;
        }
        size_t end = pos+span;
        if (!pass) {
            for (size_t i=pos;i+1<end && used<CAPACITY;i++) {
                if ((p[i]&0xf0)!=0x70 && p[i]!=0xeb) {
                    if (i+6<=end && p[i]==15 && (p[i+1]&0xf0)==0x80) {
                        int32_t delta;
                        memcpy(&delta,p+i+2,4);
                        size_t near_target=i+6+delta;
                        if (near_target>=pos && near_target<end) prepare_mixed(rw,p+near_target,end-near_target,2);
                        if (i+6<end) prepare_mixed(rw,p+i+6,end-i-6,2);
                    }
                    continue;
                }
                size_t target=i+2+(int8_t)p[i+1];
                if (target>=pos && target<end) prepare_mixed(rw,p+target,end-target,2);
                if (p[i]!=0xeb && i+2<end) prepare_mixed(rw,p+i+2,end-i-2,2);
            }
            pos=end;
            continue;
        }
        while (pos < end && used + sizeof(f) <= CAPACITY) {
            pc = (uintptr_t)(p+pos);
            struct block *b = lookup(pc);
            if (!b || b->pc) { ++pos; continue; }
            if (pass==2) {
                unsigned length=prepare_mixed(rw,p+pos,end-pos,5);
                pos+=length?length:1;
                continue;
            }
            if ((p[pos] != 0x0f && p[pos] != 0xf3 && (p[pos] & 0xf0) != 0x40) || b->pc ||
                !nx_compile_sse(p+pos,end-pos,&f)) { ++pos; continue; }
            b->inputs.count = f.inputs.count;
            b->inputs.store = f.inputs.store;
            memcpy(b->inputs.op,f.inputs.op,f.inputs.count * sizeof(*f.inputs.op));
            b->offset = emit(rw,&f);
            b->pc = pc;
            b->bytes = f.bytes;
            b->count = f.instructions;
            memcpy(b->original,p+pos,f.bytes);
            ++compiled;
            pos += f.bytes;
        }
    }
    if (!compiled) { report("no fragments",0); goto fail; }
    rc = jitTransitionToExecutable(&arena);
    if (R_FAILED(rc)) { report("publish failed; interpreter",rc); goto fail; }
    armICacheInvalidate(exec,used);
    if (memcmp(exec,rw,used) || !((fragment_fn)exec)(test,NULL) ||
        test[0][0] != 18 || test[0][1] != 4 || test[0][2] != 5 || test[0][3] != 6) {
        report("self-test failed; interpreter",0);
        goto fail;
    }
    rx = exec;
    for (unsigned int i=0; i<SLOTS; ++i)
        if (blocks[i].pc) nx_jit_candidates[blocks[i].pc & 65535] = 1;
    atomic_store_explicit(&published,compiled,memory_order_release);
    report("published; self-test passed",0);
    return;
fail:
    nx_jit_stop();
}

extern int wine_nx_jit_data_page(uintptr_t addr, int write);

static inline uint64_t guest_reg(const void *regs, unsigned int index)
{
    uint64_t value;
    memcpy(&value,(const uint8_t *)regs + index*8,8);
    return value;
}

static inline void account(unsigned count)
{
    local_ins += count;
    if (++local_hits == 256) {
        atomic_fetch_add_explicit(&hits,1,memory_order_relaxed);
        atomic_fetch_add_explicit(&translated,local_ins,memory_order_relaxed);
        atomic_fetch_add_explicit(&scalar_instructions,local_scalar,memory_order_relaxed);
        atomic_fetch_add_explicit(&mixed_instructions,local_mixed,memory_order_relaxed);
        local_ins = local_hits = local_scalar = local_mixed = 0;
    }
}

unsigned int nx_jit_run(uintptr_t pc, void *xmm, const void *regs, uintptr_t limit,
                        uint64_t budget, unsigned int *bytes)
{
    const struct block *b = lookup(pc);
    if (!nx_jit_blocks() || !b || b->mixed || b->pc != pc || budget < b->count || memcmp((const void *)pc,b->original,b->bytes)) return 0;
    if (!synchronized) {
        armICacheInvalidate(rx,used);
        synchronized = 1;
    }
    uint32_t inputs[NX_SSE_MAX];
    uintptr_t output = 0;
    for (unsigned int i = 0; i < b->inputs.count; ++i) {
        const struct nx_operand *op = &b->inputs.op[i];
        uint64_t addr = guest_reg(regs,op->base);
        if (op->index == NX_GPR_VALUE) { inputs[i] = (uint32_t)addr; continue; }
        if (op->index != NX_NO_REG) addr += guest_reg(regs,op->index) << op->shift;
        addr += op->disp;
        int store = b->inputs.store && i+1 == b->inputs.count;
        if (addr < 65536 || addr >= limit || limit-addr < 4 || (addr & 4095) > 4092 ||
            !wine_nx_jit_data_page(addr,store)) {
            if (++local_fallbacks == 256) {
                atomic_fetch_add_explicit(&data_fallbacks,256,memory_order_relaxed);
                local_fallbacks = 0;
            }
            return 0;
        }
        if (store) output = addr;
        else memcpy(&inputs[i],(const void *)addr,4);
    }
    if (!((fragment_fn)(rx+b->offset))(xmm,inputs)) {
        atomic_fetch_add_explicit(&replayed,1,memory_order_relaxed);
        return 0;
    }
    if (output) memcpy((void *)output,(const uint8_t *)xmm + 16*(b->inputs.store-1),4);
    if (b->inputs.count) local_scalar += b->count;
    account(b->count);
    *bytes = b->bytes;
    return b->count;
}

extern uint8_t **wine_nx_jit_pages(uintptr_t *limit);
typedef int (*mixed_fn)(void *,void *,uint8_t **,uintptr_t,uint64_t *);

/* Chain only within the validated code page. Bound work between Box64
 * instruction gates, including the last partial slice before a timeout. */
unsigned nx_jit_chain(uintptr_t pc, void *xmm, void *regs, uintptr_t limit,
                      uint64_t budget, uintptr_t *next, uint32_t *flags)
{
    unsigned done=0;
    uint8_t **pages=NULL;
    uintptr_t start=pc;
    *flags=UINT32_MAX;
    if (!nx_jit_blocks()) return 0;
    while (done<256 && done<budget && !((pc^start)>>12)) {
        const struct block *b=lookup(pc);
        if (!b || b->pc!=pc || b->count>budget-done) break;
        if (!b->mixed) {
            unsigned bytes;
            unsigned count=nx_jit_run(pc,xmm,regs,limit,budget-done,&bytes);
            if (!count) break;
            done+=count;
            pc+=bytes;
            continue;
        }
        if (memcmp((const void *)pc,b->original,b->bytes)) break;
        if (!pages) {
            pages=wine_nx_jit_pages(&limit);
            if (!pages || limit<65536) break;
            if (!synchronized) {
                armICacheInvalidate(rx,used);
                synchronized=1;
            }
        }
        uint64_t operands[2];
        if (!((mixed_fn)(rx+b->offset))(regs,xmm,pages,limit,operands)) {
            if (++local_fallbacks==256) {
                atomic_fetch_add_explicit(&data_fallbacks,256,memory_order_relaxed);
                local_fallbacks=0;
            }
            break;
        }
        if (b->exit.width) *flags=nx_flags(operands[0],operands[1],b->exit);
        pc+=b->bytes;
        if (nx_taken(b->exit.branch,*flags)) pc+=b->exit.delta;
        done+=b->count;
        local_mixed+=b->count;
        account(b->count);
    }
    *next=pc;
    return done;
}

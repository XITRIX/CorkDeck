/* Host fixture for the actual native-stop handler. */
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
enum { _SP,_AX,_CX,_DX,_R8 };
struct reg { uint64_t q[1]; };
typedef struct { struct reg regs[5],ip; struct { unsigned x64; } eflags; } x64emu_t;
struct nx_engine { x64emu_t emu; uintptr_t address_limit,completion,previous,gs_base; };
static uintptr_t denied,native;
static int amd64_stop_address(struct nx_engine *e,uintptr_t pc) { return pc==native; }
int wine_nx_jit_data_page(uintptr_t page,int write) { return page!=denied; }
__thread unsigned nx_last_tid=132;
static uint64_t armGetSystemTick(void) { static uint64_t t; return ++t; }
static uint64_t armTicksToNs(uint64_t t) { return t*50; }
typedef struct { void *debug; int32_t LockCount,RecursionCount; void *OwningThread,*sema; uintptr_t SpinCount; } RTL_CRITICAL_SECTION;
typedef struct { void *links[2]; void **fls_data_chunks[8]; } TEB_FLS_DATA;
static uint64_t ticks=UINT64_C(0x100000005);
uint64_t wine_nx_leaf_ticks(void) { return ticks; }
typedef struct { TEB_FLS_DATA *FlsSlots; struct { void *UniqueThread; } ClientId; unsigned LastErrorValue; void *TlsSlots[64]; } TEB;
static TEB teb;
static TEB *NtCurrentTeb(void) { return &teb; }
unsigned long long horizon_interrupt_time(void) { return 12345678; }
#include "../source/box64_memops.h"
static unsigned char image[0x1f0000], buf[32768] __attribute__((aligned(4096)));
static struct nx_engine e;
static uintptr_t stack[8];
static int invoke(unsigned op,uintptr_t dst,uintptr_t src,size_t n)
{
    uintptr_t pc=(uintptr_t)image+crt_offset[op];
    x64emu_t *x=&e.emu;
    x->regs[_SP].q[0]=(uintptr_t)stack;
    x->regs[_CX].q[0]=dst; x->regs[_DX].q[0]=src; x->regs[_R8].q[0]=n;
    x->ip.q[0]=pc;
    int fast=mem_inline(&e,pc);
    assert(x->ip.q[0]==(fast?stack[0]:pc));
    assert(x->regs[_SP].q[0]==(uintptr_t)stack+8*fast);
    if (fast) assert(x->regs[_AX].q[0]==dst);
    return fast;
}
static unsigned lines;
static void check(const char *msg) {
    if (strstr(msg,"[CRT-GATE]")) {
        assert(strstr(msg,"seen_mask=7 mismatch_mask=1"));
        return;
    }
    assert(strstr(msg,"[CRT-MEM] tid="));
    if (strstr(msg,"tid=132 ")) assert(strstr(msg,"fast=4 ") && strstr(msg,"samples=1 sample_ns=50"));
    lines++;
}
int main(void)
{
    e.address_limit=UINTPTR_MAX;
    stack[0]=0x1412b8359;
    uintptr_t p=(uintptr_t)buf;
    nx_crt_map((uintptr_t)image,sizeof(image));
    assert(!invoke(0,p,p,1));
    for (unsigned j=0;j<3;j++) memcpy(image+crt_offset[j],crt_code[j],16);
    assert(invoke(2,p,0x1ab,16384));
    assert(buf[16383]==0xab && !buf[16384]);
    assert(invoke(0,p+16384,p,16384) && !memcmp(buf,buf+16384,16384));
    for (int j=0;j<32;j++) buf[j]=j;
    assert(invoke(1,p+1,p,31) && buf[31]==30 && buf[2]==1);
    assert(invoke(0,0,0,0));
    denied=p+4096;
    assert(!invoke(2,p+4095,0,2) && buf[4095]==0xab);
    assert(!invoke(0,p,p+4095,2));
    denied=0;
    assert(!invoke(0,p,p,16385) && !invoke(0,UINTPTR_MAX-3,p,8));
    assert(!invoke(2,(uintptr_t)stack,0,1));
    e.completion=1; assert(!invoke(0,p,p,1)); e.completion=0;
    e.previous=1; assert(!invoke(0,p,p,1)); e.previous=0;
    e.emu.eflags.x64=256; assert(!invoke(0,p,p,1)); e.emu.eflags.x64=0;
    native=stack[0]; assert(!invoke(0,p,p,1)); native=0;
    nx_last_tid=80; assert(invoke(1,p,p,1));
    nx_mem_report(check); nx_mem_report(check); assert(lines==2);
    nx_leaf_map((uintptr_t)image,0x3c0000,1);
    nx_leaf_map((uintptr_t)image,0x1c0000,0);
    uint32_t tls[]={0x7100fc1f,0xb9006a5f,0x54000088,0x8b204e48};
    uint32_t qpc[]={0xf81f0ffe,0xaa1f03e1,0x94004d60,0x52800020};
    uint32_t freq[]={0x5292d009,0xaa0003e8,0x52800020,0x72a01309};
    uintptr_t base=(uintptr_t)image;
    memcpy(image+0xe3524,tls,16);
    memcpy(image+0xd9c68,qpc,16);
    memcpy(image+0xd9c84,freq,16);
    e.gs_base=(uintptr_t)&teb;
    teb.LastErrorValue=99; teb.TlsSlots[63]=buf;
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    e.emu.regs[_CX].q[0]=64;
    assert(!leaf_inline(&e,base+0xe3524) && teb.LastErrorValue==99);
    e.emu.regs[_CX].q[0]=63;
    assert(leaf_inline(&e,base+0xe3524) && !teb.LastErrorValue && e.emu.regs[_AX].q[0]==p);
    assert(e.emu.ip.q[0]==stack[0] && e.emu.regs[_SP].q[0]==(uintptr_t)stack+8);
    uint64_t counter=0;
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    e.emu.regs[_CX].q[0]=(uintptr_t)&counter;
    denied=(uintptr_t)&counter&~(uintptr_t)4095;
    assert(!leaf_inline(&e,base+0xd9c68) && !counter);
    denied=0;
    assert(leaf_inline(&e,base+0xd9c68) && counter==12345678 && e.emu.regs[_AX].q[0]==1);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    assert(leaf_inline(&e,base+0xd9c84) && counter==10000000);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    image[0xd9c68]^=1;
    assert(!leaf_inline(&e,base+0xd9c68));
    uint32_t enter[]={0xf81f0ff3,0xf90007fe,0xf9401008,0xb4000588};
    uint32_t leave[]={0xd10083ff,0xf9000bf3,0xf9000ffe,0xb9400c08};
    uint32_t srw[]={0xd100c3ff,0xa90153f3,0xa9027bf5,0xaa0003f3};
    memcpy(image+0xd077c,enter,16); memcpy(image+0xd0984,leave,16); memcpy(image+0xd0cc4,srw,16);
    RTL_CRITICAL_SECTION cs={.LockCount=-1};
    teb.ClientId.UniqueThread=(void *)132;
    e.emu.regs[_CX].q[0]=(uintptr_t)&cs;
    assert(leaf_inline(&e,base+0xd077c) && cs.OwningThread==(void *)132 && cs.RecursionCount==1 && !cs.LockCount);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    assert(leaf_inline(&e,base+0xd077c) && cs.RecursionCount==2 && cs.LockCount==1);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    cs.LockCount=2; /* a waiter arrived during recursion */
    assert(leaf_inline(&e,base+0xd0984) && cs.RecursionCount==1 && cs.LockCount==1);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    cs.OwningThread=(void *)7;
    assert(!leaf_inline(&e,base+0xd077c) && cs.RecursionCount==1 && cs.LockCount==1);
    cs.OwningThread=(void *)132;
    assert(!leaf_inline(&e,base+0xd0984) && cs.OwningThread==(void *)132 && cs.RecursionCount==1);
    cs.LockCount=0;
    assert(leaf_inline(&e,base+0xd0984) && !cs.OwningThread && !cs.RecursionCount && cs.LockCount==-1);
    e.emu.regs[_SP].q[0]=(uintptr_t)stack;
    uint64_t lock=2;
    e.emu.regs[_CX].q[0]=(uintptr_t)&lock;
    assert(!leaf_inline(&e,base+0xd0cc4) && lock==2);
    lock=0;
    assert(leaf_inline(&e,base+0xd0cc4) && lock==0x10001);
    nx_leaf_map(base,0x110000,2);
    uint32_t get[]={0xb9406a40,0xd65f03c0,0x0000c505,0xd10103ff};
    uint32_t set[]={0xb9006a40,0xd65f03c0,0x00051d75,0xf81f0ffe};
    uint32_t fls[]={0xf81f0ffe,0xf0000468,0x910023e1,0xf943b508};
    uint32_t tid[]={0xb9404a40,0xd65f03c0,0x0000aec5};
    uint32_t tick64[]={0xf00002e8,0xf9412108,0xb9432509,0xb943210a};
    uint32_t tick32[]={0xf00002e8,0xf9412108,0xb9432100,0xd65f03c0};
    memcpy(image+0xe23ec,get,16); memcpy(image+0x967cc,set,16);
    memcpy(image+0xe3c30,fls,16); memcpy(image+0x5405c,tid,12);
    memcpy(image+0x51848,tick64,16); memcpy(image+0x51870,tick32,16);
#define RUN(off,arg) (e.emu.regs[_SP].q[0]=(uintptr_t)stack,e.emu.regs[_CX].q[0]=(arg),leaf_inline(&e,base+(off)))
#define AX e.emu.regs[_AX].q[0]
    assert(RUN(0x967cc,UINT64_C(0x1000000ff)) && teb.LastErrorValue==255);
    assert(RUN(0xe23ec,0) && AX==255);
    assert(RUN(0x5405c,0) && AX==132);
    assert(RUN(0x51848,0) && AX==ticks);
    assert(RUN(0x51870,0) && AX==5);
    ticks=UINT64_MAX; assert(!RUN(0x51848,0));
    assert(!RUN(0xe3c30,3) && teb.LastErrorValue==255);
    TEB_FLS_DATA fiber={0}, other={0};
    void *slots[17]={0}, *other_slots[17]={0};
    fiber.fls_data_chunks[0]=slots; other.fls_data_chunks[0]=other_slots;
    teb.FlsSlots=&fiber; slots[4]=buf;
    assert(!RUN(0xe3c30,0) && !RUN(0xe3c30,16) && teb.LastErrorValue==255);
    assert(RUN(0xe3c30,3) && AX==p && !teb.LastErrorValue);
    teb.FlsSlots=&other;
    assert(RUN(0xe3c30,3) && !AX);
    image[0xe3c30]^=1; assert(!RUN(0xe3c30,3));
    nx_crt_unmap((uintptr_t)image);
    assert(!RUN(0x5405c,0) && !RUN(0xe23ec,0));
    assert(!leaf_inline(&e,base+0xd9c84));
    assert(!invoke(0,p,p,1));
    puts("Memory gates, overlap, return state, page boundaries, worker deltas and fallbacks passed");
}

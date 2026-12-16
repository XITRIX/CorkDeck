"""Test staging, rollback and guest validation without executable test pages."""
from pathlib import Path
import tempfile, subprocess, sys
root = Path(__file__).resolve().parents[1]
src = (root/'source/kaihen_jit.c').read_text().replace('#include <switch.h>', '')
src = src.replace('((fragment_fn)exec)(test,NULL)', 'mock_probe(test)').replace('((fragment_fn)(rx+b->offset))(xmm,inputs)', 'mock_run(xmm,inputs)')
fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
typedef unsigned int Result, u32;
typedef struct { uintptr_t addr; size_t size; int perm; } MemoryInfo;
typedef struct { void *src_addr; } Jit;
#define R_FAILED(rc) ((rc)!=0)
#define R_SUCCEEDED(rc) ((rc)==0)
#define Perm_R 1
static uint8_t staging[4194304], executable[4194304];
static int mode,closed,called,synced;
static int jitCreate(Jit *j,size_t n) { assert(n==sizeof(staging)); return mode==1; }
static void *jitGetRwAddr(Jit *j) { return staging; }
static void *jitGetRxAddr(Jit *j) { return executable; }
static Result jitTransitionToExecutable(Jit *j) {
    memcpy(executable,staging,sizeof(staging));
    if(mode==3) executable[0]^=1;
    return mode==2;
}
static Result jitClose(Jit *j) { ++closed; return mode==5; }
static void armICacheInvalidate(void *ptr,size_t size) { synced++; }
static Result svcQueryMemory(MemoryInfo *m,u32 *page,uintptr_t pc) {
    *m=(MemoryInfo){pc&~4095ULL,4096,Perm_R}; return 0;
}
static int mock_probe(float test[8][4]) {
    memcpy(test[0],test[1],16); test[0][0]=18; return mode!=4;
}
uint8_t **wine_nx_jit_pages(uintptr_t *limit) { return NULL; }
static int writable, replay;
int wine_nx_jit_data_page(uintptr_t addr,int write) { return !write || writable; }
static int mock_run(void *ptr,const uint32_t *args) {
    called++;
    if (ptr) {
        assert(args[0]==123 && args[1]==456);
        if (replay) return 0;
        *(uint32_t *)ptr=789;
    }
    return 1;
}
void wine_nx_runtime_trace(const char *msg) { puts(msg); }
''' + src + r'''
int main(int argc,char **argv) {
    static uint8_t input[8192] __attribute__((aligned(4096)))={0x0f,0x28,0xc1,0xf3,0x0f,0x58,0xc1,0xf3,0x0f,0x59,0xc1};
    unsigned bytes=0;
    uintptr_t pc=(uintptr_t)input;
    memcpy(input+4090,input,11);
    mode=atoi(argv[1]);
    if(argc==3) {
        FILE *file=fopen(argv[2],"rb"); assert(file);
        void *text=aligned_alloc(4096,4194304);
        size_t size=fread(text,1,4194304,file);
        nx_jit_start(text,size);
        assert(rx && compiled>0);
        for(unsigned i=0;i<SLOTS;i++) if(blocks[i].pc)
            printf("offset=%lx size=%d\n",(unsigned long)(blocks[i].pc-(uintptr_t)text),blocks[i].bytes);
        free(text); fclose(file); return 0;
    }
    if (mode==6) {
        static uint32_t data[1024] __attribute__((aligned(4096)))={123,456,0};
        uint64_t regs[16]={(uintptr_t)data,1};
        uint32_t xmm[64]={0};
        uint8_t mem[]={0xf3,0x0f,0x10,0x00,0xf3,0x0f,0x58,0x04,0x88,0xf3,0x0f,0x11,0x40,8};
        memcpy(input,mem,sizeof(mem));
        nx_jit_start(input,sizeof(mem));
        assert(compiled==1);
        assert(!nx_jit_run(pc,xmm,regs,UINTPTR_MAX,3,&bytes) && !called);
        writable=1;
        assert(!nx_jit_run(pc,xmm,regs,regs[0]+11,3,&bytes) && !called);
        regs[0]+=4095;
        assert(!nx_jit_run(pc,xmm,regs,UINTPTR_MAX,3,&bytes) && !called);
        regs[0]-=4095;
        replay=1;
        assert(!nx_jit_run(pc,xmm,regs,UINTPTR_MAX,3,&bytes) && called==1 && !data[2]);
        replay=0;
        assert(nx_jit_run(pc,xmm,regs,UINTPTR_MAX,3,&bytes)==3 && data[2]==789 && bytes==sizeof(mem));
        assert(nx_jit_stop());
        return 0;
    }
    nx_jit_start(input,sizeof(input));
    if(mode>0 && mode<5) {
        assert(!rx && !nx_jit_candidates[pc&65535] && closed==(mode!=1));
        return 0;
    }
    assert(compiled==1 && rx && nx_jit_candidates[pc&65535]);
    assert(!nx_jit_run(pc,NULL,NULL,UINTPTR_MAX,2,&bytes));
    input[1]^=1;
    assert(!nx_jit_run(pc,NULL,NULL,UINTPTR_MAX,3,&bytes) && !called);
    input[1]^=1;
    assert(nx_jit_run(pc,NULL,NULL,UINTPTR_MAX,3,&bytes)==3 && bytes==11 && synced==2);
    assert(nx_jit_run(pc,NULL,NULL,UINTPTR_MAX,3,&bytes)==3 && synced==2);
    assert(nx_jit_stop()==(mode!=5));
    assert(!nx_jit_candidates[pc&65535] && !rx && closed==1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'lifecycle'
    subprocess.run(['cc','-I',root/'source','-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    for i in range(7):
        subprocess.run([exe,str(i)],check=True,stdout=subprocess.DEVNULL)
    print('JIT publication, fallback, page boundaries, source changes, budget and shutdown passed',flush=True)
    if len(sys.argv)>1:
        subprocess.run([exe,'0',sys.argv[1]],check=True)

"""Run generated mixed blocks as ordinary linked ARM64 functions."""
from pathlib import Path
import platform
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
generate = r'''
#include "kaihen_mixed.h"
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
static void emit(const char *name,const unsigned char *p,unsigned len,unsigned expected) {
    struct nx_mixed f;
    for (unsigned i=0;i<len;i++)
        if (nx_compile_mixed(p,i,&f)) assert(f.bytes<=i);
    assert(nx_compile_mixed(p,len,&f)==expected && f.bytes==len);
    printf(".text\n.p2align 2\n.globl " PREFIX "%s\n" PREFIX "%s:\n",name,name);
    for (unsigned i=0;i<f.words;i++) printf(".long 0x%08x\n",f.code[i]);
}
int main(void) {
    unsigned char scale[]={
        0x4c,0x8b,0x43,0xf8, /* mov r8,[rbx-8] */
        0x48,0x63,0xd1, /* movsxd rdx,ecx */
        0xf3,0x45,0x0f,0x10,0x34,0x90, /* movss xmm14,[r8+rdx*4] */
        0xf3,0x44,0x0f,0x59,0x37, /* mulss xmm14,[rdi] */
        0xf3,0x44,0x0f,0x11,0x34,0x96, /* movss [rsi+rdx*4],xmm14 */
        0x48,0x83,0xc1,1, /* add rcx,1 */
        0x49,0x39,0xcd, /* cmp r13,rcx */
        0x75,0xdf};
    emit("scale",scale,sizeof(scale),8);
    unsigned char math[]={
        0x45,0x01,0xda, /* add r10d,r11d */
        0x44,0x29,0xf2, /* sub edx,r14d */
        0x49,0x8d,0x7c,0x4a,0xf0, /* lea rdi,[r10+rcx*2-16] */
        0x0f,0x57,0xc0,0xf3,0x41,0x0f,0x2a,0xc2,
        0xf3,0x0f,0x5e,0xc1,0x66,0x0f,0x7e,0xc0,
        0x66,0x41,0x89,0x07, /* mov [r15],ax */
        0x81,0xf8,0x01,0x00,0x00,0x80,0x7f,4};
    emit("math",math,sizeof(math),10);
    unsigned char cond[]={
        0x31,0xd2, 0x45,0x39,0xe7, 0x44,0x0f,0x44,0xff, 0x0f,0x94,0xc2,
        0x41,0x01,0xd5, 0x48,0x85,0xc9, 0x74,0x20};
    emit("cond",cond,sizeof(cond),7);
    unsigned char floats[]={
        0xf3,0x0f,0x11,0x06, 0xf3,0x0f,0x11,0x0f, 0x48,0x83,0xc0,1,
        0x48,0x39,0xc3, 0x75,0x02};
    emit("floats",floats,sizeof(floats),5);
    unsigned char ordered[]={0x0f,0x2f,0xc1, 0x0f,0x97,0xc0, 0x76,0x08};
    emit("ordered",ordered,sizeof(ordered),3);
    unsigned char fuzz[128];
    struct nx_mixed f;
    for (unsigned i=0;i<50000;i++) {
        for (unsigned j=0;j<sizeof(fuzz);j++) fuzz[j]=rand();
        if (nx_compile_mixed(fuzz,sizeof(fuzz),&f)) assert(f.words<=768 && f.bytes<=120);
    }
}
'''
verify = r'''
#include "kaihen_mixed.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
extern int scale(uint64_t *,float (*)[4],uint8_t **,uintptr_t,uint64_t *);
extern int math(uint64_t *,float (*)[4],uint8_t **,uintptr_t,uint64_t *);
extern int cond(uint64_t *,float (*)[4],uint8_t **,uintptr_t,uint64_t *);
extern int floats(uint64_t *,float (*)[4],uint8_t **,uintptr_t,uint64_t *);
extern int ordered(uint64_t *,float (*)[4],uint8_t **,uintptr_t,uint64_t *);
static uint8_t *table[65536], page[1<<20];
static unsigned char data[4096] __attribute__((aligned(4096)));
int main(void) {
    uintptr_t base=(uintptr_t)data;
    table[base>>32]=page;
    uint8_t *prot=&page[(base>>12)&0xfffff];
    float *src=(float *)(data+32), *dst=(float *)(data+2048);
    *(uintptr_t *)data=(uintptr_t)src;
    uint64_t g[16]={0}, saved[16], a[2];
    float v[16][4]={0}, old[16][4];
    g[3]=base+8; g[6]=(uintptr_t)dst; g[7]=base+16; g[13]=200;
    *(float *)(data+16)=2.5;
    for (unsigned i=0;i<200;i++) {
        src[i]=i-30.5;
        *prot=0x23;
        assert(scale(g,v,table,base+4096,a));
        assert(dst[i]==src[i]*2.5f && v[14][0]==dst[i] && !v[14][1]);
        assert(g[1]==i+1 && g[2]==i && g[8]==(uintptr_t)src && a[0]==200 && a[1]==i+1);
        assert(nx_taken(6,nx_flags(a[0],a[1],(struct nx_exit){.width=8}))==(i!=199));
    }
    for (unsigned i=0;i<7;i++) {
        *prot=0x23;
        table[base>>32]=page;
        g[6]=(uintptr_t)dst; src[200]=1;
        uintptr_t limit=base+4096;
        if (i==0) *prot=0x21;
        if (i==1) *prot=0x27;
        if (i==2) limit=base+2048+800+3;
        if (i==3) g[6]=base+4094-800;
        if (i==4) src[200]=NAN;
        if (i==5) table[base>>32]=NULL;
        if (i==6) g[6]=0;
        memcpy(saved,g,sizeof(g)); memcpy(old,v,sizeof(v));
        assert(!scale(g,v,table,limit,a));
        assert(!memcmp(saved,g,sizeof(g)) && !memcmp(old,v,sizeof(v)) && !dst[200]);
    }
    *prot=0x23;
    for (unsigned i=0;i<10000;i++) {
        uint32_t x=rand(), y=rand(), sum=x+y, bits;
        float result=(float)(int32_t)sum / 3.0f;
        memcpy(&bits,&result,4);
        g[10]=x; g[11]=y; g[2]=y; g[14]=x; g[15]=base; v[1][0]=3;
        assert(math(g,v,table,base+4096,a));
        assert(g[10]==sum && g[2]==y-x && g[7]==(uint64_t)sum+384);
        assert(g[0]==bits && *(uint16_t *)data==(uint16_t)bits && a[0]==bits);
        assert((uint32_t)a[1]==0x80000001u);
        for (unsigned add=0;add<2;add++) {
            uint32_t f=nx_flags(x,y,(struct nx_exit){.width=4,.add=add});
            uint32_t r=add?x+y:x-y;
            int64_t full=(int64_t)(int32_t)x+(add?(int64_t)(int32_t)y:-(int64_t)(int32_t)y);
            assert(!!(f&2048)==(full!= (int32_t)r) && !!(f&128)==(r>>31));
            assert(!!(f&16)==(add?(x%16+y%16>=16):(x%16<y%16)));
            if (!add) {
                assert(nx_taken(16,f)==((int32_t)x>(int32_t)y));
                assert(nx_taken(3,f)==(x<y));
            }
        }
    }
    for (unsigned i=0;i<100;i++) {
        g[12]=50; g[15]=i; g[7]=19; g[13]=5; g[1]=i;
        assert(cond(g,v,table,base+4096,a));
        assert(g[2]==(i==50) && g[15]==(i==50?19:i) && g[13]==5+(i==50));
        assert(a[0]==i && !a[1]);
        g[0]=0x1234; v[0][0]=i; v[1][0]=50;
        assert(ordered(g,v,table,base+4096,a));
        assert(g[0]==0x1200+(i>50) && a[0]==(i>50) && a[1]==(i<50));
        g[6]=base+128; g[7]=base+132;
        *(float *)(data+128)=-1;
        assert(!floats(g,v,table,base+134,a) && *(float *)(data+128)==-1);
        assert(floats(g,v,table,base+4096,a));
        assert(*(float *)(data+128)==i && *(float *)(data+132)==50);
    }
    puts("Mixed ARM64 loops, flags, memory guards and rollback passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    prefix = '_' if platform.system() == 'Darwin' else ''
    (t/'gen.c').write_text(generate)
    (t/'check.c').write_text(verify)
    cc = ['cc','-I',root/'source','-fsanitize=address,undefined','-O1']
    subprocess.run([*cc,'-DPREFIX="'+prefix+'"',t/'gen.c','-o',t/'gen'],check=True)
    (t/'code.s').write_bytes(subprocess.check_output([t/'gen']))
    if platform.machine() in ('arm64','aarch64'):
        subprocess.run([*cc,t/'check.c',t/'code.s','-o',t/'check'],check=True)
        subprocess.run([t/'check'],check=True)

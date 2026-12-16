"""Execute the emitter's output in statically linked AArch64 test functions."""
from pathlib import Path
import platform
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
generate = r'''
#include "kaihen_sse.h"
#include <stdio.h>
#include <assert.h>
static void emit(unsigned n, const uint8_t *input, size_t size) {
    struct nx_fragment f;
    assert(nx_compile_sse(input,size,&f) && f.words <= NX_SSE_WORDS && f.bytes == size);
    printf(".p2align 4\n.globl %sfrag%u\n%sfrag%u:\n",PREFIX,n,PREFIX,n);
    for (unsigned i=0;i<f.words;i++) printf(".long 0x%08x\n",f.code[i]);
}
int main(void) {
    struct nx_fragment f;
    uint8_t invalid[] = {0x0f,0x28,0xc0, 0x0f,0x28,0xc1, 0xf3,0x0f,0x58,0x04};
    for(size_t n=0;n<=sizeof(invalid);n++) assert(!nx_compile_sse(invalid,n,&f));
    invalid[9]=0xc2;
    assert(nx_compile_sse(invalid,10,&f)==3);
    invalid[8]=0x5f;
    assert(!nx_compile_sse(invalid,10,&f));
    puts(".text");
    for(unsigned n=0;n<128;n++) {
        uint8_t buf[48]; unsigned pos=0;
        for(unsigned j=0;j<12;j++) {
            unsigned k=(n+j)%7, dst=(n+3*j)%8, src=(n/8+5*j)%8;
            if(k>=3) buf[pos++]=0xf3;
            buf[pos++]=0x0f;
            buf[pos++]=(uint8_t[]){0x28,0x10,0x57,0x10,0x58,0x59,0x5c}[k];
            buf[pos++]=0xc0|(dst<<3)|src;
        }
        emit(n,buf,pos);
    }
    uint8_t probe[]={0x0f,0x28,0xc1, 0xf3,0x0f,0x58,0xc1, 0xf3,0x0f,0x59,0xc1};
    emit(128,probe,sizeof(probe));
    uint8_t mixed[] = {
        0xf3,0x47,0x0f,0x10,0x74,0x8a,0xf0, /* movss xmm14,[r10+4*r9-16] */
        0xf3,0x44,0x0f,0x59,0x70,0x14,      /* mulss xmm14,[rax+20] */
        0x45,0x0f,0x28,0xfe,                 /* movaps xmm15,xmm14 */
        0xf3,0x45,0x0f,0x2a,0xc3,           /* cvtsi2ss xmm8,r11d */
        0xf3,0x45,0x0f,0x5e,0xf8,           /* divss xmm15,xmm8 */
        0xf3,0x44,0x0f,0x58,0xf9,           /* addss xmm15,xmm1 */
        0xf3,0x44,0x0f,0x11,0xbc,0x1f,0x00,0x01,0,0 /* movss [rdi+rbx+256],xmm15 */
    };
    for (size_t i=0;i<sizeof(mixed);i++) {
        nx_compile_sse(mixed,i,&f);
        assert(!f.inputs.store && f.bytes<=i);
    }
    assert(nx_compile_sse(mixed,sizeof(mixed),&f)==7 && f.inputs.count==4 && f.inputs.store==16);
    struct nx_operand *o=f.inputs.op;
    assert(o[0].base==10 && o[0].index==9 && o[0].shift==2 && o[0].disp==-16);
    assert(o[1].base==0 && o[1].index==NX_NO_REG && o[1].disp==20);
    assert(o[2].base==11 && o[2].index==NX_GPR_VALUE);
    assert(o[3].base==7 && o[3].index==3 && !o[3].shift && o[3].disp==256);
    emit(129,mixed,sizeof(mixed));
}
'''
verify = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
typedef union { float f[4]; uint32_t u[4]; } xmm;
''' + ''.join('extern int frag%d(void*);\n'%n for n in range(129)) + '''
static int (*functions[])(void*)={''' + ','.join('frag%d'%n for n in range(129)) + r'''};
int main(void) {
    extern int frag129(void *, const void *);
    for(int i=-512;i<512;i++) {
        xmm a[16],expected[16];
        memset(a,0x55,sizeof(a));
        a[1].f[0]=i/32.f;
        memcpy(expected,a,sizeof(a));
        union {float f; int v;} in[3]={{.f=i/16.f},{.f=i/7.f},{.v=i}};
        expected[14]=(xmm){.f={in[0].f*in[1].f}};
        expected[8].f[0]=(float)i;
        if(i) expected[15]=(xmm){.f={expected[14].f[0]/(float)i + a[1].f[0]}};
        else memcpy(expected,a,sizeof(a));
        assert(frag129(a,in)==(i!=0));
        assert(!memcmp(a,expected,sizeof(a)));
    }
    puts("1024 indexed scalar and high-register comparisons passed");
    xmm orig[8],ref[8],got[8];
    unsigned replay=0;
    for(unsigned n=0;n<128;n++) for(unsigned seed=0;seed<64;seed++) {
        for(unsigned i=0;i<8;i++) for(unsigned j=0;j<4;j++)
            orig[i].f[j]=((int)(seed*19+i*11+j)%97-48)/8.f;
        if(!seed) orig[n%8].f[0]=NAN;
        memcpy(got,orig,sizeof(got));
        memcpy(ref,orig,sizeof(ref));
        int ok=1;
        for(unsigned j=0;j<12 && ok;j++) {
            unsigned k=(n+j)%7;
            xmm *d=&ref[(n+3*j)%8], *s=&ref[(n/8+5*j)%8];
            switch(k) {
            case 0: case 1: *d=*s; break;
            case 2: for(int i=0;i<4;i++) d->u[i]^=s->u[i]; break;
            case 3: d->u[0]=s->u[0]; break;
            case 4: d->f[0]+=s->f[0]; break;
            case 5: d->f[0]*=s->f[0]; break;
            case 6: d->f[0]-=s->f[0]; break;
            }
            if(k>=4 && isnan(d->f[0])) ok=0;
        }
        assert(functions[n](got)==ok);
        assert(!memcmp(got,ok?ref:orig,sizeof(got)));
        replay+=!ok;
    }
    assert(replay);
    orig[1].f[0]=3; orig[1].f[1]=7;
    assert(frag128(orig) && orig[0].f[0]==18 && orig[0].f[1]==7);
    printf("8192 ARM64 comparisons passed, including %u replay cases\n", replay);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    prefix = '_' if platform.system() == 'Darwin' else ''
    (tmp/'generate.c').write_text(generate)
    subprocess.run(['cc','-I',root/'source','-DPREFIX="'+prefix+'"','-fsanitize=address,undefined',
                    tmp/'generate.c','-o',tmp/'generate'],check=True)
    (tmp/'blocks.s').write_bytes(subprocess.check_output([tmp/'generate']))
    if platform.machine() not in ('arm64','aarch64'):
        print('Decoder passed. Native execution requires ARM64.')
    else:
        (tmp/'test.c').write_text(verify)
        subprocess.run(['cc','-O2','-ffp-contract=off',tmp/'blocks.s',tmp/'test.c','-o',tmp/'test'],check=True)
        subprocess.run([tmp/'test'],check=True)

"""Model disjoint libounce staging and executable memory, including failed publications."""
from pathlib import Path
import tempfile, subprocess, os

root = Path(__file__).resolve().parents[1]
mock = r'''
#include <sys/mman.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define R_FAILED(x) ((x)!=0)
typedef struct { size_t size; void *src_addr,*rx_addr,*rw_addr; } Jit;
static int fail_publish, fail_close, wrong_alias, bad_copy;
static int jitCreate(Jit *j, size_t size) {
    j->size=size;
    j->rx_addr=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    j->rw_addr=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    assert(j->rx_addr!=MAP_FAILED && j->rw_addr!=MAP_FAILED);
    j->src_addr=wrong_alias?j->rw_addr:NULL;
    return 0;
}
static void *jitGetRwAddr(Jit *j){return j->rw_addr;}
static void *jitGetRxAddr(Jit *j){return j->rx_addr;}
static int jitClose(Jit *j){
    if(fail_close) return 1;
    return munmap(j->rx_addr,j->size) || munmap(j->rw_addr,j->size);
}
static int kaihenPublishJitAlias(Jit *j,size_t off,const void *src,size_t n){
    if(fail_publish) return 1;
    assert(src==(char*)j->rw_addr+off && n<=j->size-off);
    assert(!mprotect(j->rx_addr,j->size,PROT_READ|PROT_WRITE));
    memcpy((char*)j->rx_addr+off,src,n);
    if(bad_copy) ((char*)j->rx_addr)[off]^=1;
    assert(!mprotect(j->rx_addr,j->size,PROT_READ|PROT_EXEC));
    return 0;
}
static void armICacheInvalidate(void *p,size_t n){__builtin___clear_cache(p,(char*)p+n);}
'''
test = r'''
#include "fex_jit.c"
int main(void) {
    void *a,*b,*x,*y;
#if defined(__arm64__) || defined(__aarch64__)
    assert(!wine_nx_fex_jit_probe());
#endif
    wrong_alias=1;
    assert(wine_nx_fex_jit_create(4096,&a,&x));
    wrong_alias=0;
    assert(!wine_nx_fex_jit_create(4096,&a,&x));
    assert(!wine_nx_fex_jit_create(4096,&b,&y));
    assert(a!=x && b!=y && b==(char*)a+4096);
    memset(y,42,4096);
    assert(wine_nx_fex_jit_flush((char*)b+4092,8)==EINVAL);
    assert(wine_nx_fex_jit_flush((char*)b+1,8)==EINVAL);
    assert(wine_nx_fex_jit_flush(y,64)==EINVAL);
    fail_publish=1;
    assert(wine_nx_fex_jit_flush(b,64)==EIO);
    fail_publish=0;bad_copy=1;
    assert(wine_nx_fex_jit_flush(b,64)==EIO);
    bad_copy=0;
    assert(!wine_nx_fex_jit_flush(b,64) && !memcmp(b,y,64));
    memset(y,0,64);
    assert(*(unsigned char*)b==42);
    assert(wine_nx_fex_jit_flush((char*)b+48,32)==EBUSY);
    assert(!wine_nx_fex_jit_flush((char*)b+64,16));
    assert(!wine_nx_fex_jit_close(a));
    assert(wine_nx_fex_jit_flush(a,16)==EINVAL);
    fail_close=1;
    assert(wine_nx_fex_jit_close(b)==EIO);
    fail_close=0;
    assert(!wine_nx_fex_jit_release());
}
'''
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    (d/'switch.h').write_text('#include <assert.h>\n'+mock)
    (d/'kaihen.h').touch()
    (d/'test.c').write_text(test)
    subprocess.run([os.environ.get('CC','cc'),'-g','-pthread','-Wall','-Werror',
                    '-fsanitize=address,undefined','-D__SWITCH__','-D__SWITCH2__',
                    '-I',tmp,'-I',str(root/'source'),str(d/'test.c'),'-o',str(d/'test')],check=True)
    subprocess.run([d/'test'],check=True)
print('kaiHEN FEX staging, alias rejection, bounds, overlap, readback and cleanup passed')

# Optional ARM64 host execution of the actual patched FEX emitter.
if os.environ.get('WINE_NX_FEX_DIR'):
    import platform
    src = Path(os.environ['WINE_NX_FEX_DIR'])
    if platform.machine() not in ('arm64','aarch64'):
        raise SystemExit('Run the FEX emitter fixture on ARM64')
    with tempfile.TemporaryDirectory() as tmp:
        d=Path(tmp)
        (d/'switch.h').write_text('#include <assert.h>\n'+mock)
        (d/'kaihen.h').touch()
        flags=[]
        if platform.system()=='Darwin':
            (d/'malloc.h').write_text('#include <malloc/malloc.h>\n')
            flags=['-DMADV_HUGEPAGE=0','-DMADV_NOHUGEPAGE=0']
        subprocess.run([os.environ.get('CC','cc'),'-D__SWITCH__','-D__SWITCH2__','-I',tmp,
                        '-c',root/'source/fex_jit.c','-o',d/'jit.o'],check=True)
        subprocess.run([os.environ.get('CXX','c++'),'-std=c++20','-O1','-pthread','-DFEX_HORIZON',
                        '-DFMT_HEADER_ONLY','-DNX_TEST_STAGED',*flags,'-I',tmp,'-I',src/'CodeEmitter',
                        '-I',src/'FEXCore/include','-I',src/'FEXHeaderUtils','-I',src/'External/fmt/include',
                        root/'tests/fex_emitter.cpp',d/'jit.o','-o',d/'emitter'],check=True)
        subprocess.run([d/'emitter'],check=True)

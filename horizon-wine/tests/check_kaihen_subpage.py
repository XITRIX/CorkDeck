"""Exercise the actual subpage path with a mock kaiHEN permission operation."""
from pathlib import Path
import tempfile, subprocess
src=Path(__file__).resolve().parents[2]/'dlls/ntdll/unix'
source=(src/'horizon.c').read_text()
limit=next(line for line in (src/'horizon_private.h').read_text().splitlines()
           if line.startswith('#define HORIZON_DECOMMIT_LIMIT '))
start=source.index('BOOL horizon_decommit_subpage(')
body=source[start:source.index('\n}',start)+2]
fixture=limit+r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/mman.h>
typedef int BOOL;
enum { FALSE, TRUE, SECTION_NONE=0 };
static int kaihen_guest_vm=1,fail,fragmented;
static pthread_mutex_t mapping_mutex=PTHREAD_MUTEX_INITIALIZER;
#define Perm_None 0
#define R_FAILED(rc) ((rc)!=0)
static unsigned char pages[0x1800000] __attribute__((aligned(4096)));
struct horizon_backing { void *code_addr; size_t size; int fd,write_back; } backing={pages,0x40000,-1,0};
struct horizon_mapping { void *addr; size_t size; struct horizon_backing *backing;
    int reservation,section_state,file,prot; } m[384], fragments[4097];
static struct horizon_mapping *find_overlap_mapping(void *p,size_t n){
    if(fragmented) return &fragments[((unsigned char*)p-pages)/4096];
    return &m[((unsigned char*)p-pages)/65536];
}
static struct horizon_mapping *split_backing_mapping_metadata(struct horizon_mapping *a,void *b,size_t n){
    a->addr=b;a->size=n;return a;
}
static int svcSetMemoryPermission(void *p,size_t n,int prot){
    assert(prot==Perm_None);
    for(size_t i=0;i<n;++i)assert(!((unsigned char*)p)[i]);
    return fail;
}
'''+body+r'''
int main(void){
    unsigned char *start=pages+65536;
    size_t n=3*65536;
    memset(pages,42,sizeof pages);
    for(int i=0;i<384;i++)m[i]=(struct horizon_mapping){pages+65536*i,65536,&backing,0,0,0,PROT_READ|PROT_WRITE};
    assert(!horizon_decommit_subpage(pages,0x40000));
    assert(!horizon_decommit_subpage(start+1,n));
    assert(!horizon_decommit_subpage(start,0));
    assert(!horizon_decommit_subpage(pages,0x4001000));
    backing.fd=9;assert(!horizon_decommit_subpage(start,n));backing.fd=-1;
    m[2].prot=PROT_READ;assert(!horizon_decommit_subpage(start,n));m[2].prot|=PROT_WRITE;
    m[2].addr=pages+135168;assert(!horizon_decommit_subpage(start,n));m[2].addr=pages+131072;
    fail=1;assert(!horizon_decommit_subpage(start,n));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==42);
    fail=0;assert(horizon_decommit_subpage(start,n));
    for(int i=1;i<4;i++)assert(m[i].prot==PROT_NONE);
    assert(m[0].prot==(PROT_READ|PROT_WRITE));
    assert(horizon_decommit_subpage(pages+4096,4096));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==(((i>=65536 && i<0x40000) || (i>=4096 && i<8192))?0:42));
    backing.size=sizeof pages;
    memset(pages,42,sizeof pages);
    m[0].addr=pages;m[0].size=65536;
    for(int i=0;i<384;i++)m[i].prot=PROT_READ|PROT_WRITE;
    fail=1;assert(!horizon_decommit_subpage(pages+4096,0x1000000));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==42);
    fail=0;assert(horizon_decommit_subpage(pages+4096,0x1000000));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==((i<4096||i>=0x1001000)?42:0));

    /* A large private decommit starting one page into a shared image.
     * Logical mappings can be much larger than one hardware page. */
    memset(pages,42,sizeof pages);
    for(int i=0;i<384;i++)m[i]=(struct horizon_mapping){pages+65536*i,65536,&backing,0,0,0,PROT_READ|PROT_WRITE};
    /* Crossing the entry bound must fail before any change, even though
     * the byte count is within the rollback limit. */
    fragmented=1;
    for(int i=0;i<4097;i++)fragments[i]=(struct horizon_mapping){pages+4096*i,4096,&backing,0,0,0,PROT_READ|PROT_WRITE};
    assert(!horizon_decommit_subpage(pages,4097*4096));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==42);
    fragmented=0;
    n=0x1631000;
    fail=1;assert(!horizon_decommit_subpage(pages+4096,n));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==42);
    for(int i=0;i<384;i++)assert(m[i].prot==(PROT_READ|PROT_WRITE));
    fail=0;assert(horizon_decommit_subpage(pages+4096,n));
    for(size_t i=0;i<sizeof pages;i++)assert(pages[i]==((i<4096||i>=4096+n)?42:0));
    for(int i=0;i<384;i++)assert(m[i].prot==((size_t)i*65536<4096+n?PROT_NONE:PROT_READ|PROT_WRITE));
}
'''
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'check'
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)

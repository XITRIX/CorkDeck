"""Run Wine's small-view allocator with mock Horizon permissions and failure injection."""
import subprocess,tempfile
from pathlib import Path
src=Path(__file__).resolve().parents[2]/'dlls/ntdll/unix'
virtual=(src/'virtual.c').read_text()
i=virtual.index('static NTSTATUS remove_pages_from_view(')
split=virtual[i:virtual.index('\n}',i)+2]
start=virtual.index("            else if (!base && (vprot & VPROT_I386_GUEST)")
route=virtual[start:virtual.index("#endif",start)]
fixture=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uintptr_t ULONG_PTR;
typedef int BOOL;
typedef unsigned NTSTATUS;
#define STATUS_NO_MEMORY 2
#define ERR(...) ((void)0)
#define VIRTUAL_DEBUG_DUMP_VIEW(v) ((void)0)
enum { FALSE, TRUE, PROT_NONE=0, PROT_READ=1, PROT_WRITE=2, VPROT_COMMITTED=32, VPROT_SYSTEM=512, SEC_COMMIT=8192,
       STATUS_UNABLE_TO_FREE_VM=1, STATUS_SUCCESS=0 };
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(x[0]))
struct file_view { void *base; size_t size; unsigned protect; };
#define min(a,b) ((a)<(b)?(a):(b))
static void *user_space_limit=(void*)0x200000000ULL, *host_addr_space_limit=(void*)0x180000000ULL;
static int low_full, high_full, high_attempts, protections;
static void *address_space_start=(void *)0x10000;
static ULONG_PTR expected_end;
static int pressure,fail_back,fail_create,fail_protect,views,images;
static BOOL horizon_small_view_pressure(void){return pressure;}
static void *map_reserved_area(void *a,void *b,size_t size,int top,int prot,size_t align){
    if (expected_end) {
        assert(a==address_space_start && (ULONG_PTR)b==expected_end && size<=expected_end-(ULONG_PTR)a);
    } else assert((ULONG_PTR)a==0x80000000 && (ULONG_PTR)b==0x100000000ULL);
    if(low_full)return NULL;
    void *p=NULL; assert(!top && !prot && align==65535);
    assert(!posix_memalign(&p,65536,size));memset(p,0,size);images++;return p;
}
static void *map_free_area(void *a,void *b,size_t size,int top,int prot,size_t align){
    assert((uintptr_t)a==0x100000000ULL && b==host_addr_space_limit);
    assert(!top && !prot && align==65535);
    high_attempts++;
    if(high_full)return NULL;
    void *p=NULL; assert(!posix_memalign(&p,65536,size));memset(p,0,size);images++;return p;
}
static BOOL horizon_back_small_views(void *p,size_t n){return !fail_back || (fail_back==2 && n==1048576) || (fail_back==3 && n<=2097152);}
static struct file_view *registry[10000];
static void register_view(struct file_view *v){assert(views<10000);registry[views++]=v;}
static void unregister_view(struct file_view *v){
    for(int i=0;i<views;i++)if(registry[i]==v){registry[i]=registry[--views];return;}
    abort();
}
static struct file_view *find_view(const void *p,size_t size){
    for(int i=0;i<views;i++)if(registry[i]->base==p)return registry[i];
    return NULL;
}
static int create_view(struct file_view **v,void *p,size_t n,unsigned prot){
    if(fail_create && views==5)return 1;
    *v=malloc(sizeof(**v));**v=(struct file_view){p,n,prot};register_view(*v);return 0;
}
static struct file_view *last_split;

static struct file_view *alloc_view(void){return last_split=fail_create?NULL:malloc(sizeof(*last_split));}
static void free_view(struct file_view *v){free(v);}
static void unmap_area(void *p,size_t n){assert(n<=4194304 && n%65536==0);images--;free(p);}
static int mprotect(void *p,size_t n,int prot){++protections;assert(n && n<=1048576 && n%4096==0 && (prot==3 || !prot));return fail_protect;}
static void set_page_vprot(void *p,size_t n,unsigned prot){assert(n && n<=1048576 && n%4096==0);}
static void (*wine_nx_runtime_trace)(const char*);
''' + split + r'''
#include "kaihen_small_views.h"
enum { MEM_RESERVE=0x2000, MEM_COMMIT=0x1000, VPROT_I386_GUEST=0x1000, PAGE_READWRITE=4 };
static struct file_view *allocate(void *base,size_t size,unsigned type,unsigned protect,
                                  ULONG_PTR limit_low,ULONG_PTR limit_high,ULONG_PTR align,unsigned vprot) {
    struct file_view *view=NULL;
    unsigned status=STATUS_NO_MEMORY;
    if (0) {}
''' + route + r'''
    return status==STATUS_SUCCESS ? view : NULL;
}
static int release(struct file_view *v,unsigned *status){
    return kh_release_view(v,v->base,v->size,status);
}
int main(void){
    struct file_view *v[80],*next;
    unsigned status;
    assert(!kh_alloc_view(&next,4096,35));
    pressure=fail_back=1;assert(!kh_alloc_view(&next,4096,35));fail_back=0;
    fail_create=1;assert(!kh_alloc_view(&next,4096,35));fail_create=0;
    fail_protect=1;assert(!kh_alloc_view(&next,4096,35));fail_protect=0;
    assert(!images && !views && !kh_views && !kh_active);
    for(int i=0;i<80;i++){
        assert(kh_alloc_view(v+i,4096,35));
        assert(!((uintptr_t)v[i]->base%65536) && v[i]->size==4096);
        memset(v[i]->base,i+1,4096);
    }
    assert(images==5 && kh_views==80);
    fail_protect=1;assert(release(v[2],&status) && status && kh_views==80);fail_protect=0;
    assert(release(v[2],&status) && !status && kh_views==79);
    assert(v[2]->protect==(VPROT_SYSTEM|SEC_COMMIT));
    assert(kh_alloc_view(&next,4096,35) && next==v[2]);
    for(int j=0;j<4096;j++)assert(!((unsigned char*)next->base)[j]);
    for(int i=0;i<80;i++){
        int n=(i*17)%80;
        assert(((unsigned char*)v[n]->base)[4095]==(n==2?0:n+1));
        assert(release(v[n],&status) && !status);
    }
    assert(!kh_views && !kh_active && !images && !views);
    assert(!kh_alloc_view(&next,0,35) && !kh_alloc_view(&next,65537,35));
    for(int i=0;i<80;i++){
        size_t size=4096*(16-i%16);
        assert(kh_alloc_view(v+i,size,35) && v[i]->size==size);
        memset(v[i]->base,i+1,size);
    }
    assert(images==5 && kh_views==80);
    char *start=v[0]->base;
    fail_create=1;
    assert(kh_release_view(v[0],start+4096,4096,&status) && status==STATUS_NO_MEMORY);
    fail_create=0;fail_protect=1;
    assert(kh_release_view(v[0],start+4096,4096,&status) && status==STATUS_UNABLE_TO_FREE_VM);
    fail_protect=0;
    assert(v[0]->size==65536 && views==80);
    assert(kh_release_view(v[0],start+4096,4096,&status) && !status);
    struct file_view *right=last_split;
    assert(views==81 && right->base==start+8192 && right->size==57344);
    assert(release(v[0],&status) && !status && kh_views==80);
    assert(kh_release_view(right,start+8192,4096,&status) && !status);
    assert(kh_release_view(right,start+61440,4096,&status) && !status);
    assert(right->base==start+12288 && right->size==49152);
    assert(release(right,&status) && !status && kh_views==79);
    assert(kh_alloc_view(v,65536,35) && v[0]->base==start);
    for(int j=0;j<65536;j++) assert(!start[j]);
    for(int i=0;i<80;i++){
        if(i)assert(((unsigned char*)v[i]->base)[v[i]->size-1]==i+1);
        assert(release(v[i],&status) && !status);
    }
    assert(!images && !views && !kh_views && !kh_active);
    /* Medium allocations during loading share an image before 1024 views. */
    struct file_view *startup[128], *pair[2];
    for(int i=0;i<128;i++)assert(kh_alloc_view(startup+i,4096,35));
    int start_images=images;
    for(int i=0;i<2;i++)assert(kh_alloc_view(pair+i,0x31000,35));
    assert(images==start_images+1);
    for(int i=0;i<2;i++)assert(release(pair[i],&status) && !status);
    for(int i=0;i<128;i++)assert(release(startup[i],&status) && !status);
    assert(!images && !views && !kh_views && !kh_active);
    /* Replay the last VKD3D burst, including a failed large image and reuse of bit 63. */
    struct file_view *burst[6080];
    for(int i=0;i<6080;i++){
        size_t length=i<3269?4096:i<3570?16384:65536;
        fail_back = (i==1024) ? 2 : 0;
        assert(kh_alloc_view(burst+i,length,35));
        assert(horizon_many_small_views()==(i>=2047));
        if(i==1024)assert(images==65 && views==1040);
        if(i==5055)assert(images==128);
        assert(burst[i]->size==length);
    }
    assert(images==144 && kh_views==6080);
    memset(burst[1103]->base,0xab,4096);
    assert(release(burst[1103],&status) && !status);
    assert(kh_alloc_view(&next,4096,35) && next==burst[1103]);
    assert(!((unsigned char*)next->base)[0]);
    struct file_view *medium[620];
    int before=images;
    fail_back=1;
    assert(!kh_alloc_view(&next,0x4b000,35) && images==before);
    fail_back=3;
    assert(kh_alloc_view(&next,0x50000,35) && images==before+1);
    assert(release(next,&status) && !status && images==before);
    fail_back=0;
    for(int i=0;i<620;i++){
        size_t bytes = i<2 ? 0x4b000 : (2+i%7)*65536-(i%8)*4096;
        assert(kh_alloc_view(medium+i,bytes,35));
        assert(medium[i]->size==bytes);
    }
    printf("620 synthetic medium views used %d images\n",images-before);
    assert(kh_medium==620 && images-before<60);
    char *m=medium[0]->base;
    memset(m,0x76,0x4b000);
    memset(medium[1]->base,0x61,0x4b000);
    fail_create=1;
    assert(kh_release_view(medium[0],m+65536,65536,&status) && status==STATUS_NO_MEMORY);
    fail_create=0;
    fail_protect=1;
    assert(kh_release_view(medium[0],m+65536,65536,&status) && status==STATUS_UNABLE_TO_FREE_VM);
    fail_protect=0;
    assert(kh_release_view(medium[0],m+65536,65536,&status) && !status);
    right=last_split;
    assert(find_view(m+65536,0)->protect==(VPROT_SYSTEM|SEC_COMMIT));
    assert(release(medium[0],&status) && !status);
    assert(kh_release_view(right,m+0x20000,4096,&status) && !status);
    assert(kh_release_view(right,m+0x49000,8192,&status) && !status);
    assert(release(right,&status) && !status);
    assert(kh_alloc_view(medium,0x50000,35) && medium[0]->base==m);
    for(int i=0;i<0x50000;i++)assert(!m[i]);
    for(int i=0;i<0x4b000;i++)assert(((char*)medium[1]->base)[i]==0x61);
    for(int i=0;i<620;i++)assert(release(medium[i],&status) && !status);
    assert(!kh_medium && images==before);
    for(int i=6079;i>=0;i--) assert(release(burst[i],&status) && !status);
    assert(!images && !views && !kh_views && !kh_active);
    assert(!high_attempts);
    low_full=1;
    user_space_limit=(void*)0x100000000ULL;
    assert(!kh_alloc_view(&next,65536,35) && !high_attempts);
    user_space_limit=(void*)0x200000000ULL;
    high_full=1;
    assert(!kh_alloc_view(&next,65536,35) && high_attempts==1);
    high_full=0;fail_back=1;
    assert(!kh_alloc_view(&next,65536,35) && !images && !views);
    fail_back=0;
    for(int i=0;i<1024;i++)assert(kh_alloc_view(burst+i,65536,35));
    size_t sizes[]={0x10000,0x40000,0x3c000,0x3c000};
    for(int i=0;i<4;i++)assert(kh_alloc_view(medium+i,sizes[i],35));
    assert(images==66 && kh_high_created==66);
    for(int i=0;i<4;i++)assert(release(medium[i],&status) && !status);
    for(int i=0;i<1024;i++)assert(release(burst[i],&status) && !status);
    assert(!images && !views && !kh_views && !kh_active);
    low_full=0;
    int attempts=high_attempts;
    struct file_view *stacks[16];
    for(int i=0;i<16;i++){
        assert(kh_alloc_view(stacks+i,KH_EMU_STACK,35));
        memset(stacks[i]->base,i+1,KH_EMU_STACK);
    }
    assert(images==4 && high_attempts==attempts+4);
    assert(release(stacks[1],&status) && !status);
    assert(kh_alloc_view(&next,KH_EMU_STACK,35) && next==stacks[1]);
    for(int i=0;i<16;i++){
        assert(((unsigned char*)stacks[i]->base)[KH_EMU_STACK-1]==(i==1?0:i+1));
        assert(release(stacks[i],&status) && !status);
    }
    assert(!images && !views && !kh_views && !kh_active && !kh_medium && !horizon_many_small_views());
    /* WoW64 sets an inclusive upper limit even on automatic placement.
     * Simulate the low and large-address-aware address spaces without
     * returning a native slab or moving above the supplied limit. */
    const ULONG_PTR low=0x7fff0000, large=0xffff0000;
    const unsigned rw=0x1003, committed=rw|VPROT_COMMITTED;
    assert(!kh_alloc_bounded_view(&next,65536,rw,0x20000));
    expected_end=low;
    low_full=1;
    attempts=high_attempts;
    assert(!kh_alloc_bounded_view(&next,65536,rw,low) && high_attempts==attempts);
    low_full=0;
    fail_back=1;
    assert(!kh_alloc_bounded_view(&next,65536,committed,low) && !images && !views);
    fail_back=0;
    assert(!allocate((void*)0x24dd0000,65536,0x3000,4,0,low-1,0,committed));
    assert(!allocate(NULL,65536,0x3000,4,65536,low-1,0,committed));
    assert(!allocate(NULL,65536,0x3000,4,0,low-1,65536,committed));
    assert(!allocate(NULL,65536,0x3000,4,0,low-1,0,35)); /* native */
    assert(!allocate(NULL,65536,0x3000,0x40,0,low-1,0,committed)); /* executable */
    assert(!allocate(NULL,65536,0x103000,4,0,low-1,0,committed)); /* top-down */
    assert(!images && !views);
    int initial=protections;
    v[0]=allocate(NULL,0x40000,MEM_RESERVE,4,0,low-1,0,rw);
    assert(v[0] && protections==initial);
    assert(v[0]->protect==rw && v[0]->size==0x40000);
    memset(v[0]->base,0xac,0x40000); /* simulate later commit and writes */
    v[1]=allocate(NULL,0x40000,MEM_COMMIT,4,0,low-1,0,committed);
    assert(v[1] && images==1);
    memset(v[1]->base,0xba,0x40000);
    assert(release(v[0],&status) && !status);
    initial=protections;
    assert(kh_alloc_bounded_view(v+2,0x40000,rw,low) && protections==initial);
    assert(v[2]!=v[0] && !((char*)v[2]->base)[0]);
    assert(kh_alloc_bounded_view(&next,0x40000,committed,low) && next==v[0]);
    for(int i=0;i<0x40000;i++) {
        assert(!((char*)next->base)[i]);
        assert(((unsigned char*)v[1]->base)[i]==0xba);
    }
    expected_end=large;
    v[3]=allocate(NULL,0x40000,MEM_COMMIT|MEM_RESERVE,4,0,large-1,0,committed);
    assert(v[3] && images==2);
    expected_end=0;
    assert(kh_alloc_view(v+4,KH_EMU_STACK,35) && images==3);
    expected_end=low;
    assert(kh_alloc_bounded_view(v+5,KH_EMU_STACK,rw,low) && images==4);
    assert(!kh_alloc_bounded_view(&next,KH_EMU_STACK+4096,committed,low));
    for(int i=0;i<6;i++)assert(release(v[i],&status) && !status);
    assert(!images && !views && !kh_views && !kh_active);
    /* Mixed fresh reservations and commits under sustained map pressure. */
    for(int i=0;i<538;i++)
        assert(kh_alloc_bounded_view(burst+i,0x30000,i%2?rw:committed,low));
    assert(images==54);
    for(int i=0;i<538;i++)assert(release(burst[i],&status) && !status);
    assert(!images && !views && !kh_views && !kh_active && !kh_medium);
    puts("WoW64 limits, reserve isolation, clean reuse and 538 views in 54 images passed");
    puts("Mixed 4-64 KiB views, split release, zero reuse, isolation and rollback passed");
}
'''
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'test'
    subprocess.run(['cc','-I',src,'-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)

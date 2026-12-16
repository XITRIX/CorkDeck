"""Exercise the actual cache with a temporary SD directory and distinct RW/RX buffers."""
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
src = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#define sha256CalculateHash(out,p,n) CC_SHA256(p,n,out)
#define hmacSha256CalculateMac(out,k,z,p,n) CCHmac(kCCHmacAlgSHA256,k,z,p,n,out)
#else
#include <openssl/hmac.h>
#include <openssl/sha.h>
#define sha256CalculateHash(out,p,n) SHA256(p,n,out)
#define hmacSha256CalculateMac(out,k,z,p,n) HMAC(EVP_sha256(),k,z,p,n,out,NULL)
#endif
#include "dynablock_private.h"
#define DC_ROOT "."
static unsigned char dll[4096] __attribute__((aligned(4096))), moved[4096] __attribute__((aligned(4096)));
static unsigned char guest[4096] __attribute__((aligned(4096)));
static unsigned char rw[2048] __attribute__((aligned(16))), rx[2048] __attribute__((aligned(16)));
static uintptr_t dc_candidate, jmptbl_oom_entry, cells[2];
static int generation;
static uintptr_t *jump_table_entry(uintptr_t target,int create) {
    assert(create && target==(uintptr_t)guest+3);
    return generation<0 ? &jmptbl_oom_entry : &cells[generation];
}
static void randomGet(void *p,size_t n) { memset(p,99,n); }
static void native_next(void) {}
static uint32_t X31_hash_code(void *p,int n) { return ((unsigned char*)p)[0]+n; }
static void *DynarecMapExecutableAddress(void *p) {return rx+((unsigned char*)p-rw);}
static uintptr_t AllocDynarecMap(uintptr_t pc,size_t size,int fresh) {
    assert((pc==(uintptr_t)guest || pc==(uintptr_t)dll || pc==(uintptr_t)moved) && size==112+sizeof(dynablock_t));
    return (uintptr_t)(rw+512);
}
static unsigned published;
static int wine_nx_box64_publish(void *p, size_t n) {
    assert(p==rw+512);
    memcpy(rx+512,p,n);
    published++; return 1;
}
static void wine_nx_box64_note_block_size(size_t n) { assert(n==5); }
static int lock_value, rx_ok, registrations;
static void addLockAddress(uintptr_t a) { assert(a==(uintptr_t)guest+4300); registrations++; }
static int nx_lock_query(uintptr_t addr) {
    assert(addr==(uintptr_t)guest+4300);
    return lock_value;
}
int wine_nx_jit_code_page(uintptr_t addr) { return rx_ok; }
#include "box64_disk_cache.h"
static void reload(void) {
    free(dc_data); free(dc_index);
    dc_loaded=dc_used=dc_added=0;
    dc_open();
}
int main(void) {
    dc_key.base=(uintptr_t)guest;
    dc_key.length=sizeof(guest);
    dc_key.image_base=(uintptr_t)guest;
    dc_key.span=8192;
    assert(!dc_pages((uintptr_t)guest+4094,5));
    rx_ok=1;
    assert(dc_pages((uintptr_t)guest+4094,5));
    dc_symbols[92]=0x1234;
    dc_open();
    assert(dc_data && !dc_loaded);
    dynablock_t *b=(void *)(rw+112);
    b->actual_block=rx; b->block=rx+8; b->table64=rw+32;
    b->x64_addr=guest; b->x64_readaddr=(uintptr_t)guest;
    b->x64_size=5; b->native_size=24; b->table64size=2;
    b->size=112+sizeof(*b); b->isize=1; b->hash=5;
    b->instsize=(void *)(rw+80); b->jmpnext=rx+56;
    uint64_t *table=b->table64;
    table[0]=0xdeadbeef; table[1]=(uintptr_t)guest+42;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1));
    nx_cache_record(b);
    assert(!dc_added);
    table[0]=dc_symbols[92];
    b->sep_size=1;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1));
    nx_cache_record(b);
    assert(!dc_added);
    b->sep=(void *)(rw+92);
    b->sep[0]=(sep_t){.nat_offs=16,.x64_offs=3,.active=1};
    memcpy(rw+16,&b,sizeof(b));
    b->prefixsize=4;
    b->callret_size=1;
    b->callrets=(void *)(rw+88);
    b->callrets[0].offs=20;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1));
    dc_note_lock((uintptr_t)guest+4300,0);
    dc_note_lock((uintptr_t)guest+4300,0);
    assert(dc_nlocks==1);
    table[1]=nx_cache_cell((uintptr_t)guest+3);
    nx_cache_record(b);
    generation++;
    assert(dc_added==1 && dc_save());
    dc_symbols[92]=0x6767;
    reload();
    assert(dc_loaded==1);
    assert(!nx_cache_lookup((uintptr_t)guest,1,0));
    guest[3]=11;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1) && !published);
    guest[3]=0;
    dc_symbols[92]=0;
    reload(); assert(!dc_loaded);
    dc_symbols[92]=0x6767;
    reload(); assert(dc_loaded==1);
    lock_value=1;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1) && !published);
    lock_value=0;
    generation=-1;
    assert(!nx_cache_lookup((uintptr_t)guest,1,1) && !published);
    generation=1;
    dynablock_t *c=nx_cache_lookup((uintptr_t)guest,1,1);
    assert(c && c!=b && published==1 && c->block==rx+520 && c->actual_block==rx+512);
    assert(c->jmpnext==rx+568 && c->instsize==(void *)(rw+592));
    assert(*(dynablock_t**)(rx+512)==c && *(dynablock_t**)(rx+560)==c);
    assert(*(void**)(rx+584)==native_next && *(uint64_t*)(rx+544)==0x6767);
    assert(*(uint64_t*)(rx+552)==(uintptr_t)&cells[1]);
    assert(c->prefixsize==4 && c->callret_size==1 && c->callrets[0].offs==20);
    assert(c->sep_size==1 && !c->sep[0].active && *(dynablock_t**)(rx+528)==c);
    struct dc_record *disk=(void *)(dc_data+sizeof(struct dc_header));
    assert(!((uint64_t*)(disk+1))[2]);
    disk->nlocks=DC_ADDS|1;
    assert(dc_valid(disk,dc_used-sizeof(struct dc_header)));
    assert(nx_cache_lookup((uintptr_t)guest,1,1) && registrations==1);
    dc_candidate=(uintptr_t)guest;
    dc_note_add((uintptr_t)guest+4300);
    dc_note_lock((uintptr_t)guest+4300,1);
    assert(!dc_candidate);
    disk->entries=UINT32_MAX;
    assert(!dc_valid(disk,dc_used-sizeof(struct dc_header)));
    dc_key.options[0]++;
    reload(); assert(!dc_loaded);
    dc_key.options[0]--;
    reload(); assert(dc_loaded);
    dc_data[dc_used-1]^=1;
    assert(!dc_parse(dc_used));
    reload(); assert(dc_loaded);
    uintptr_t module=(uintptr_t)dll;
    nx_cache_dll_map(module,sizeof(dll),module,sizeof(dll));
    assert(!nx_cache_lookup(module,1,1) && dc_candidate==module);
    b->x64_addr=dll; b->x64_readaddr=module;
    table[0]=dc_symbols[92]; table[1]=module+20;
    uintptr_t start=0;
    assert(dc_compile_region(module,&start)==sizeof(dll) && start==module);
    b->relocs=b+1; b->relocsize=4; b->size+=4;
    *(uint32_t*)b->relocs=4;
    nx_cache_record(b);
    assert(!dc_dll_added && !nx_cache_lookup(module,1,1) && dc_candidate==module);
    *(uint32_t*)b->relocs=(1u<<16)|2u;
    nx_cache_record(b);
    assert(dc_dll_added==1 && dc_save());
    reload(); assert(dc_loaded==2 && dc_dll_loaded==1);
    assert(nx_cache_lookup((uintptr_t)guest,1,1) && !dc_dll_hits);
    assert(nx_cache_lookup(module,1,1) && dc_dll_hits==1);
    assert(*(uint64_t*)(rx+552)==module+20);
    rx_ok=0;
    assert(!nx_cache_lookup(module,1,1) && !dc_candidate);
    rx_ok=1;
    nx_cache_dll_unmap(module);
    assert(!nx_cache_lookup(module,1,1) && !dc_candidate);
    uintptr_t other=(uintptr_t)moved;
    nx_cache_dll_map(other,sizeof(moved),other,sizeof(moved));
    c=nx_cache_lookup(other,1,1);
    assert(c && c->x64_addr==moved && *(uint64_t*)(rx+552)==other+20 && dc_rebased==1);
    dll[256]=42;
    nx_cache_dll_map(module,sizeof(dll),module,sizeof(dll));
    assert(!nx_cache_lookup(module,1,1) && dc_candidate==module);
    assert(dc_dll_hits==2);
    struct dc_record *r=(void *)(dc_data+sizeof(struct dc_header));
    r->literals=UINT32_MAX;
    assert(dc_save());
    reload(); assert(!dc_loaded);
    assert(!dc_parse(2) && !dc_parse(DC_CAP+1));
    free(dc_data); free(dc_index);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'test'
    import sys
    subprocess.run(['cc','-I',root/'source','-I',root/'vendor/box64/src/dynarec',
                    '-O2','-fsanitize=address,undefined','-x','c','-','-o',exe]
                   + ([] if sys.platform == 'darwin' else ['-lcrypto']),input=src,text=True,check=True)
    subprocess.run([exe],cwd=tmp,check=True)
print('DLL rebase, unload, content change, EXE isolation, cold save, warm rebind, split aliases, unknown literals, guest and settings changes, MAC and bounds passed')

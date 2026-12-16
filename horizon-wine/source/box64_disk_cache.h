/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Private to wow64_box64_dynarec.c. The translator lock serializes lookup
 * and recording. Never serialize a live arena, DB pointer or link cell.
 * Cache only matched image code and known literal types. */
#pragma once
#include <fcntl.h>
#include <unistd.h>
#define DC_DLL_CAP (16u << 20)
#define DC_CAP ((32u << 20)+DC_DLL_CAP)
#define DC_DLLS 24
#define DC_SLOTS (1u << 17)
#define DC_MAX_BLOCK (64u << 10)
#ifndef DC_ROOT
#define DC_ROOT "sdmc:/switch/wine"
#endif
struct dc_key {
    uint64_t base, length, image_base, span;
    unsigned char runtime[32], image[32], options[32];
};
struct dc_header {
    unsigned char mac[32];
    struct dc_key key, dll[DC_DLLS];
};
struct dc_record {
    uint32_t offset, size, native, literals, guest, instructions, arch, arch_size;
    uint32_t prefix, calls, ncalls, entries, nentries, nlocks;
    uint32_t locks[6], module, reserved;
    unsigned char digest[32];
};
static struct dc_key dc_key;
static unsigned char *dc_data;
static uint32_t *dc_index;
static uint32_t dc_used, dc_disk_end, dc_loaded, dc_added, dc_hits, dc_rejected;
static char dc_path[192];
static unsigned char dc_secret[32];
enum { DC_SYMBOLS=160 };
static uintptr_t dc_symbols[DC_SYMBOLS];
extern int wine_nx_jit_code_page(uintptr_t);
/* Mapping runs under virtual_mutex, never the translator lock. Publish
 * immutable descriptors once. Do not recycle an unloaded slot under a reader.
 * Disk slots are assigned separately under the compiler lock, in any order. */
struct dc_mapping { struct dc_key key; unsigned active; };
static struct dc_mapping dc_maps[64];
static unsigned dc_rebased;
static unsigned dc_map_count, dc_dll_added, dc_dll_hits, dc_dll_loaded, dc_dll_bytes;
static __thread unsigned dc_module;
static __thread const struct dc_mapping *dc_mapping;
static const struct dc_key *dc_region(unsigned module)
{
    return module ? &((struct dc_header *)dc_data)->dll[module-1] : &dc_key;
}
void nx_cache_dll_map(uintptr_t image,size_t span,uintptr_t base,size_t length)
{
    unsigned i=__atomic_load_n(&dc_map_count,__ATOMIC_RELAXED);
    if (i>=64 || !image || !length || length>(32u<<20) || span>0x7fffffff ||
        base-image>=span || length>span-(base-image)) return;
    struct dc_mapping *m=dc_maps+i;
    m->key=(struct dc_key){.base=base,.length=length,.image_base=image,.span=span};
    sha256CalculateHash(m->key.image,(void *)base,length);
    __atomic_store_n(&m->active,1,__ATOMIC_RELEASE);
    __atomic_store_n(&dc_map_count,i+1,__ATOMIC_RELEASE);
}
void nx_cache_dll_unmap(uintptr_t image)
{
    unsigned n=__atomic_load_n(&dc_map_count,__ATOMIC_ACQUIRE);
    for (unsigned i=0;i<n;i++) if (dc_maps[i].key.image_base==image)
        __atomic_store_n(&dc_maps[i].active,0,__ATOMIC_RELEASE);
}
unsigned nx_cache_dll_stats(unsigned *loaded,unsigned *hits,unsigned *added,unsigned *rebased)
{
    *rebased=__atomic_load_n(&dc_rebased,__ATOMIC_RELAXED);
    *loaded=__atomic_load_n(&dc_dll_loaded,__ATOMIC_RELAXED);
    *hits=__atomic_load_n(&dc_dll_hits,__ATOMIC_RELAXED);
    *added=__atomic_load_n(&dc_dll_added,__ATOMIC_RELAXED);
    return __atomic_load_n(&dc_map_count,__ATOMIC_ACQUIRE);
}
static int dc_select(uintptr_t pc)
{
    dc_module=0;
    dc_mapping=NULL;
    if (pc-dc_key.base<dc_key.length) return 1;
    unsigned n=__atomic_load_n(&dc_map_count,__ATOMIC_ACQUIRE);
    for (unsigned i=0;i<n;i++) {
        const struct dc_mapping *m=dc_maps+i;
        if (pc-m->key.base>=m->key.length || !__atomic_load_n(&m->active,__ATOMIC_ACQUIRE)) continue;
        if (!wine_nx_jit_code_page(pc)) return 0;
        struct dc_header *header=(void *)dc_data;
        unsigned empty=DC_DLLS;
        for (unsigned j=0;j<DC_DLLS;j++) {
            if (!header->dll[j].length) { if (empty==DC_DLLS) empty=j; continue; }
            const struct dc_key *old=&header->dll[j];
            if (old->span==m->key.span && old->length==m->key.length &&
                old->base-old->image_base==m->key.base-m->key.image_base &&
                !memcmp(old->image,m->key.image,sizeof(old->image))) {
                dc_module=j+1; dc_mapping=m; return 1;
            }
        }
        if (empty==DC_DLLS) return 0;
        header->dll[empty]=m->key;
        dc_module=empty+1; dc_mapping=m;
        return 1;
    }
    return 0;
}

/* Only the mapped DLL currently being emitted can request Box64's
 * relocatable instruction forms. File and loader emulation stay unchanged. */
static size_t dc_compile_region(uintptr_t pc,uintptr_t *start)
{
    if (!dc_candidate || dc_candidate!=pc || !dc_mapping) return 0;
    if (start) *start=dc_mapping->key.image_base;
    return dc_mapping->key.span;
}
static const struct dc_key *dc_live(void)
{
    return dc_mapping ? &dc_mapping->key : &dc_key;
}
#define DC_RVA (UINT64_C(1)<<62)
static __thread uint32_t dc_locks[6], dc_nlocks, dc_adds;
#define DC_ADDS 0x80000000u
/* Only pure, idempotent lock registrations can be replayed. Mixed reads
 * and writes would need the original interleaving and are excluded. */
static void dc_note_add(uintptr_t addr)
{
    uintptr_t off=addr-dc_live()->image_base;
    if (off>=dc_live()->span || (dc_nlocks && !dc_adds)) { dc_candidate=0; return; }
    dc_adds=DC_ADDS;
    for (unsigned i=0;i<dc_nlocks;i++) if (dc_locks[i]==off) return;
    if (dc_nlocks==6) dc_candidate=0;
    else dc_locks[dc_nlocks++]=off;
}

/* The compiler consults the current lock set for RIP-relative operands.
 * Store the observed decisions and require them to match on reload.
 */
static void dc_note_lock(uintptr_t addr, int locked)
{
    uintptr_t off=addr-dc_live()->image_base;
    if (dc_adds || off>=dc_live()->span) { dc_candidate=0; return; }
    uint32_t token=(uint32_t)off|((uint32_t)!!locked<<31);
    for (unsigned i=0;i<dc_nlocks;i++) if (dc_locks[i]==token) return;
    if (dc_nlocks==6) dc_candidate=0;
    else dc_locks[dc_nlocks++]=token;
}

/* The first page passed the normal dispatch gate. Never hash across
 * another page unless Wine still reports ordinary readable RX code. */
static int dc_pages(uintptr_t pc, size_t size)
{
    for (uintptr_t next=(pc|4095)+1;next<pc+size;next+=4096)
        if (!wine_nx_jit_code_page(next)) return 0;
    return 1;
}


/* Only used by explicit TABLE64_ CALL emitters. Other process-local
 * references still invalidate the whole candidate. */
#define DC_CELL (UINT64_C(1)<<63)
static __thread struct { uintptr_t cell, target; } dc_cells[32];
static __thread unsigned dc_ncells;
uintptr_t nx_cache_cell(uintptr_t target)
{
    uintptr_t cell=(uintptr_t)jump_table_entry(target,1);
    if (cell==(uintptr_t)&jmptbl_oom_entry) dc_candidate=0;
    if (!dc_candidate) return cell;
    for (unsigned i=0;i<dc_ncells;i++) if (dc_cells[i].cell==cell) return cell;
    if (!cell || target-dc_live()->base>=dc_live()->length || dc_ncells==32) dc_candidate=0;
    else {
        dc_cells[dc_ncells].cell=cell;
        dc_cells[dc_ncells++].target=target;
    }
    return cell;
}

static uint32_t dc_slot(uint32_t offset,unsigned module)
{
    uint32_t i = ((offset ^ (module*0x85ebca6bu)) * 2654435761u) >> 15;
    for (unsigned n=0; n<32; n++, i=(i+1)&(DC_SLOTS-1)) {
        uint32_t pos=dc_index[i];
        const struct dc_record *r=(const void *)(dc_data+pos);
        if (!pos || (r->offset==offset && r->module==module)) return i;
    }
    return DC_SLOTS;
}

/* Data excludes the DB at the end of the allocation. Rebuild that DB
 * rather than trusting serialized pointer fields. ARM64 JMPNEXT is 32B. */
static int dc_valid(const struct dc_record *r, size_t remaining)
{
    if (remaining<sizeof(*r) || r->module>DC_DLLS) return 0;
    const struct dc_key *key=dc_region(r->module);
    if (r->size > remaining-sizeof(*r) ||
        r->size > DC_MAX_BLOCK || (r->size & 7) || !r->native || (r->native & 7) ||
        !r->guest || !r->instructions || r->instructions > r->guest ||
        r->offset >= key->length || r->guest > key->length-r->offset ||
        r->guest > 16384 || (r->nlocks&~DC_ADDS)>6) return 0;
    for (unsigned i=0;i<(r->nlocks&~DC_ADDS);i++)
        if ((r->locks[i]&0x7fffffff)>=key->span || (r->nlocks&r->locks[i]&DC_ADDS)) return 0;
    uint64_t table=8ull+r->native, stub=table+8ull*r->literals;
    if (stub+32+r->instructions > r->size || r->arch > r->size ||
        r->arch_size > r->size-r->arch || (r->arch_size && r->arch < stub+32+r->instructions)) return 0;
    uint64_t min=r->arch_size ? r->arch+r->arch_size : stub+32+r->instructions;
    if (r->prefix>r->native || (r->prefix&3)) return 0;
    const unsigned char *data=(const unsigned char *)(r+1);
    if (r->ncalls) {
        uint64_t end=r->calls+(uint64_t)r->ncalls*sizeof(callret_t);
        if (r->calls<min || (r->calls&3) || end>r->size) return 0;
        const callret_t *a=(const void *)(data+r->calls);
        for (unsigned i=0;i<r->ncalls;i++)
            if ((a[i].offs&3) || a[i].offs>r->native-4) return 0;
        min=end;
    }
    if (r->nentries) {
        if (r->entries<min || (r->entries&3) ||
            r->entries+(uint64_t)r->nentries*sizeof(sep_t)>r->size) return 0;
        const sep_t *a=(const void *)(data+r->entries);
        for (unsigned i=0;i<r->nentries;i++)
            if (a[i].nat_offs<8 || (a[i].nat_offs&3) || a[i].nat_offs>=r->native ||
                a[i].x64_offs>=r->guest) return 0;
    }
    const uint64_t *v=(const uint64_t *)((const unsigned char *)(r+1)+table);
    for (unsigned j=0; j<r->literals; j++)
        if (v[j]<DC_SYMBOLS) {
            if (v[j] && !dc_symbols[v[j]]) return 0;
        } else if (v[j]-DC_CELL>=key->length &&
                   (r->module ? v[j]-DC_RVA>=key->span : v[j]-key->image_base>=key->span)) return 0;
    return 1;
}

static void dc_mac(unsigned char out[32], uint32_t length)
{
    hmacSha256CalculateMac(out,dc_secret,sizeof(dc_secret),dc_data+32,length-32);
}

static int dc_parse(uint32_t length)
{
    unsigned char digest[32];
    if (length<sizeof(struct dc_header) || length>DC_CAP) return 0;
    dc_mac(digest,length);
    if (memcmp(dc_data,digest,32) || memcmp(dc_data+32,&dc_key,sizeof(dc_key))) return 0;
    unsigned dll_bytes=0, dll_loaded=0;
    uint32_t pos=sizeof(struct dc_header);
    while (pos<length) {
        struct dc_record *r=(void *)(dc_data+pos);
        if (!dc_valid(r,length-pos)) return 0;
        if (r->module) { dll_loaded++; dll_bytes+=sizeof(*r)+r->size; }
        uint32_t i=dc_slot(r->offset,r->module);
        if (i==DC_SLOTS || dc_index[i]) return 0;
        dc_index[i]=pos;
        pos+=sizeof(*r)+r->size;
        dc_loaded++;
    }
    if (dll_bytes>DC_DLL_CAP) return 0;
    dc_dll_bytes=dll_bytes;
    __atomic_store_n(&dc_dll_loaded,dll_loaded,__ATOMIC_RELAXED);
    return 1;
}

static int dc_read_key(void)
{
    /* The installation directory (including this key) has the same trust
     * boundary as the NRO. Never accept keys from a game or cache file. */
    const char *path=DC_ROOT "/.box64-cache-key";
    FILE *f=fopen(path,"rb");
    if (f) {
        int ok=fread(dc_secret,1,sizeof(dc_secret),f)==sizeof(dc_secret) && fgetc(f)==EOF && !ferror(f);
        fclose(f);
        return ok;
    }
    randomGet(dc_secret,sizeof(dc_secret));
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
    if (fd<0) return 0;
    int ok=write(fd,dc_secret,sizeof(dc_secret))==(ssize_t)sizeof(dc_secret);
    return close(fd)==0 && ok;
}

static void dc_open(void)
{
    if (!dc_key.length || !dc_read_key()) return;
    dc_index=calloc(DC_SLOTS,sizeof(*dc_index));
    dc_data=malloc(DC_CAP);
    if (!dc_index || !dc_data) {
        free(dc_index); free(dc_data); dc_index=NULL; dc_data=NULL;
        return;
    }
    snprintf(dc_path,sizeof(dc_path),DC_ROOT "/box64-%02x%02x%02x%02x%02x%02x%02x%02x.bin",
        dc_key.image[0],dc_key.image[1],dc_key.image[2],dc_key.image[3],
        dc_key.image[4],dc_key.image[5],dc_key.image[6],dc_key.image[7]);
    FILE *f=fopen(dc_path,"rb");
    if (f) {
        size_t n=fread(dc_data,1,DC_CAP,f);
        int ok=fgetc(f)==EOF && !ferror(f);
        fclose(f);
        if (ok && dc_parse(n)) { dc_disk_end=dc_used=n; return; }
        memset(dc_index,0,DC_SLOTS*sizeof(*dc_index));
        dc_loaded=0;
        __atomic_add_fetch(&dc_rejected,1,__ATOMIC_RELAXED);
    }
    memset(dc_data,0,sizeof(struct dc_header));
    dc_dll_bytes=0;
    __atomic_store_n(&dc_dll_loaded,0,__ATOMIC_RELAXED);
    memcpy(dc_data+32,&dc_key,sizeof(dc_key));
    dc_disk_end=dc_used=sizeof(struct dc_header);
}

static int dc_save(void)
{
    char tmp[208];
    snprintf(tmp,sizeof(tmp),"%s.tmp",dc_path);
    FILE *f=fopen(tmp,"wb");
    if (!f) return 0;
    unsigned char digest[32];
    dc_mac(digest,dc_used);
    memcpy(dc_data,digest,32);
    int ok=fwrite(dc_data,1,dc_used,f)==dc_used;
    if (fclose(f) || !ok) { remove(tmp); return 0; }
    if (!rename(tmp,dc_path)) return 1;
    /* Some SD filesystems cannot replace an existing destination. */
    char old[208];
    snprintf(old,sizeof(old),"%s.old",dc_path);
    if (rename(dc_path,old)) { remove(tmp); return 0; }
    if (rename(tmp,dc_path)) { rename(old,dc_path); remove(tmp); return 0; }
    remove(old);
    return 1;
}

void nx_cache_record(dynablock_t *b)
{
    uintptr_t pc=dc_candidate;
    if (!pc) return;
    const struct dc_key *key=dc_live();
    dc_candidate=0;
    if (dc_mapping && (!__atomic_load_n(&dc_mapping->active,__ATOMIC_ACQUIRE) ||
        !wine_nx_jit_code_page(pc))) return;
    if (pc!=(uintptr_t)b->x64_addr || pc!=b->x64_readaddr || b->is32bits ||
        b->dirty || b->always_test || b->autocrc || b->gone || b->sep_size<0 || b->callret_size<0 ||
        (!dc_module && b->relocsize) || b->size <= (int)sizeof(*b) ||
        b->size > (int)DC_MAX_BLOCK || !b->x64_size || b->x64_size>16384 || !dc_pages(pc,b->x64_size) ||
        b->x64_size>key->length-(pc-key->base)) return;
    /* Box64 appends pass-3 relocation records after the DB. Strip the
     * entire reserved tail, including unused pass-2 capacity. */
    if (!b->table64 || b->native_size>(size_t)b->size) return;
    unsigned char *base=(unsigned char *)b->table64-8-b->native_size;
    size_t bytes=(uintptr_t)b-(uintptr_t)base;
    if (bytes>(size_t)b->size-sizeof(*b) || (bytes&7)) return;
    if (dc_module) {
        if (b->relocs!=(void *)(b+1) || (b->relocsize&3) ||
            b->relocsize>b->size-sizeof(*b)-bytes) return;
        /* Pinned dynacache_reloc.c types 1 and 2 are constants and
         * in-image addresses. Reject cancellation and unhandled pairs. */
        const uint32_t *rel=b->relocs;
        for (size_t j=0;j<b->relocsize/4;j++)
            if (((rel[j]&255)!=1 && (rel[j]&255)!=2) || (rel[j]>>16)>=b->table64size) return;
    }
    if ((b->sep_size && (uintptr_t)b->sep-(uintptr_t)base>=bytes) ||
        (b->callret_size && (uintptr_t)b->callrets-(uintptr_t)base>=bytes)) return;
    if (DynarecMapExecutableAddress(base)!=b->actual_block ||
        (unsigned char *)b->block!=(unsigned char *)b->actual_block+8 ||
        b->table64!=base+8+b->native_size || b->table64size>bytes/8 ||
        b->native_size>bytes || 8+b->native_size+8*b->table64size+32>bytes ||
        b->instsize!=(instsize_t *)(base+8+b->native_size+8*b->table64size+32) ||
        (unsigned char *)b->jmpnext!=(unsigned char *)b->actual_block+16+b->native_size+8*b->table64size ||
        dc_used+sizeof(struct dc_record)+bytes>DC_CAP) return;
    if (dc_module && dc_dll_bytes+sizeof(struct dc_record)+bytes>DC_DLL_CAP) return;
    uint32_t slot=dc_slot(pc-key->base,dc_module);
    if (slot==DC_SLOTS || dc_index[slot]) return;
    struct dc_record *r=(void *)(dc_data+dc_used);
    *r=(struct dc_record){ .module=dc_module,.offset=pc-key->base,.size=bytes,.native=b->native_size,
        .literals=b->table64size,.guest=b->x64_size,.instructions=b->isize,
        .prefix=b->prefixsize,.ncalls=b->callret_size,.nentries=b->sep_size,
        .calls=b->callret_size ? (uintptr_t)b->callrets-(uintptr_t)base : 0,
        .entries=b->sep_size ? (uintptr_t)b->sep-(uintptr_t)base : 0,
        .arch=b->arch_size ? (uintptr_t)b->arch-(uintptr_t)base : 0,.arch_size=b->arch_size };
    r->nlocks=dc_nlocks|dc_adds;
    memcpy(r->locks,dc_locks,dc_nlocks*sizeof(*dc_locks));
    unsigned char *out=(void *)(r+1);
    memcpy(out,base,bytes);
    uint64_t *table=(void *)(out+8+r->native);
    for (unsigned j=0; j<r->literals; j++) {
        if (table[j]-key->image_base<key->span) {
            if (dc_module) {
                /* No guessing based on the numeric value of a literal. */
                const uint32_t *rel=b->relocs;
                size_t k=0;
                while (k<b->relocsize/4 && rel[k]!=((j<<16)|2u)) k++;
                if (k==b->relocsize/4) return;
                table[j]=DC_RVA+(table[j]-key->image_base);
            }
            continue;
        }
        unsigned k=0;
        while (k<DC_SYMBOLS && table[j]!=dc_symbols[k]) ++k;
        if (k<DC_SYMBOLS) { table[j]=k; continue; }
        for (k=0;k<dc_ncells;k++) if (dc_cells[k].cell==table[j]) break;
        if (k==dc_ncells) return;
        table[j]=DC_CELL+(dc_cells[k].target-key->base);
    }
    if (!dc_valid(r,sizeof(*r)+bytes)) return;
    sep_t *entries=(void *)(out+r->entries);
    for (unsigned j=0;j<r->nentries;j++) {
        /* Each entry has a hidden DB pointer immediately before its code. */
        unsigned char *ptr=out+entries[j].nat_offs;
        if (memcmp(ptr,&b,sizeof(b))) return;
        memset(ptr,0,sizeof(b));
        entries[j].active=0;
    }
    memset(out,0,8);
    memset(table+r->literals,0,8);
    memset(table+r->literals+3,0,8);
    if (X31_hash_code((void *)pc,r->guest)!=b->hash) return;
    sha256CalculateHash(r->digest,(void *)pc,r->guest);
    dc_index[slot]=dc_used;
    dc_used+=sizeof(*r)+bytes;
    if (dc_module) {
        dc_dll_bytes+=sizeof(*r)+bytes;
        __atomic_add_fetch(&dc_dll_added,1,__ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&dc_added,1,__ATOMIC_RELAXED);
}

dynablock_t *nx_cache_lookup(uintptr_t pc, int is_new, int eligible)
{
    dc_candidate=0;
    dc_ncells=dc_nlocks=dc_adds=0;
    if (!eligible || !dc_data || !dc_select(pc)) return NULL;
    const struct dc_key *key=dc_live();
    uint32_t slot=dc_slot(pc-key->base,dc_module);
    if (slot==DC_SLOTS) return NULL;
    if (!dc_index[slot]) { dc_candidate=pc; return NULL; }
    /* Never credit a retranslation in this session as a disk hit. */
    if (dc_index[slot]>=dc_disk_end) return NULL;
    const struct dc_record *r=(void *)(dc_data+dc_index[slot]);
    unsigned char digest[32];
    if (!dc_pages(pc,r->guest)) return NULL;
    for (unsigned i=0;!(r->nlocks&DC_ADDS) && i<r->nlocks;i++) {
        uint32_t token=r->locks[i];
        if (nx_lock_query(key->image_base+(token&0x7fffffff))!=(int)(token>>31)) return NULL;
    }
    sha256CalculateHash(digest,(void *)pc,r->guest);
    if (memcmp(digest,r->digest,32)) {
        __atomic_add_fetch(&dc_rejected,1,__ATOMIC_RELAXED);
        return NULL;
    }
    /* Allocate link cells before reserving staging space. Do not bind a
     * cached continuation to the common allocation-failure sentinel. */
    const uint64_t *saved=(const void *)((const unsigned char *)(r+1)+8+r->native);
    for (unsigned j=0;j<r->literals;j++) if (saved[j]&DC_CELL) {
        uintptr_t *cell=jump_table_entry(key->base+(saved[j]-DC_CELL),1);
        if (!cell || cell==&jmptbl_oom_entry) return NULL;
    }
    unsigned char *p=(void *)AllocDynarecMap(pc,r->size+sizeof(dynablock_t),is_new);
    if (!p) return NULL;
    memcpy(p,r+1,r->size);
    dynablock_t *b=(void *)(p+r->size);
    memset(b,0,sizeof(*b));
    b->actual_block=p;
    b->block=p+8;
    b->x64_addr=(void *)pc;
    b->x64_readaddr=pc;
    b->x64_size=r->guest;
    b->native_size=r->native;
    b->size=r->size+sizeof(*b);
    b->hash=X31_hash_code((void *)pc,r->guest);
    b->isize=r->instructions;
    b->arch_size=r->arch_size;
    b->arch=r->arch_size ? p+r->arch : NULL;
    b->prefixsize=r->prefix;
    b->callret_size=r->ncalls;
    b->callrets=r->ncalls ? (void *)(p+r->calls) : NULL;
    b->sep_size=r->nentries;
    b->sep=r->nentries ? (void *)(p+r->entries) : NULL;
    for (unsigned j=0;j<r->nentries;j++) memcpy(p+b->sep[j].nat_offs,&b,sizeof(b));
    b->table64size=r->literals;
    uint64_t *table=b->table64=p+8+r->native;
    for (unsigned j=0;j<r->literals;j++)
        if (table[j]<DC_SYMBOLS) table[j]=dc_symbols[table[j]];
        else if (table[j]&DC_CELL)
            table[j]=(uintptr_t)jump_table_entry(key->base+(table[j]-DC_CELL),1);
        else if (dc_module) table[j]=key->image_base+(table[j]-DC_RVA);
    void **stub=(void **)(table+r->literals);
    *(dynablock_t **)p=b;
    stub[0]=b;
    stub[3]=native_next;
    b->jmpnext=stub+1;
    b->instsize=(void *)(stub+4);
    wine_nx_box64_note_block_size(b->x64_size);
    if (!wine_nx_box64_publish(p,b->size)) return NULL;
    if (r->nlocks&DC_ADDS)
        for (unsigned i=0;i<(r->nlocks&~DC_ADDS);i++)
            addLockAddress(key->image_base+r->locks[i]);
    b->actual_block=DynarecMapExecutableAddress(p);
    b->block=DynarecMapExecutableAddress(b->block);
    b->jmpnext=DynarecMapExecutableAddress(b->jmpnext);
    if (dc_module) {
        if (dc_region(dc_module)->image_base!=key->image_base)
            __atomic_add_fetch(&dc_rebased,1,__ATOMIC_RELAXED);
        __atomic_add_fetch(&dc_dll_hits,1,__ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&dc_hits,1,__ATOMIC_RELAXED);
    return b;
}

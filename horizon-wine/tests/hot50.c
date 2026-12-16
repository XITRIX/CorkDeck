/* Host fixture. cc -fsanitize=address,undefined tests/hot50.c -o /tmp/hot50 */
#include <assert.h>
#include "../source/diagnostics/hot_core.h"
#include "../source/diagnostics/hot_blocks.h"
static struct hot_table tables[2];
static struct hot_index blocks;

static void test_blocks(void)
{
    const uintptr_t base = 0xc68000000ULL, span = HOT_SPAN;
    const uintptr_t collision = base ^ ((HOT_BUCKETS + 1) * span);
    assert(hot_bucket(base/span) == hot_bucket(collision/span));
    hot_insert(&blocks,collision,24);
    hot_insert(&blocks,base+span-4,span);
    hot_insert(&blocks,base+3*span,3*span+16);
    hot_insert(&blocks,base,32);
    assert(!hot_lookup(&blocks,base-1));
    assert(hot_lookup(&blocks,base+31)->rx == base);
    assert(!hot_lookup(&blocks,base+32));
    assert(hot_lookup(&blocks,base+2*span-5)->rx == base+span-4);
    assert(!hot_lookup(&blocks,base+2*span-4));
    assert(hot_lookup(&blocks,base+6*span)->size == 3*span+16);
    hot_remove(&blocks,base,7*span);
    assert(blocks.count == 1 && hot_lookup(&blocks,collision+16)->rx == collision);
    assert(!hot_lookup(&blocks,base) && !hot_lookup(&blocks,base+span) && !hot_lookup(&blocks,base+6*span));
    hot_remove(&blocks,collision,span);

    /* A new arena can be below every earlier translation. Fill in reverse
     * address order, remove alternating arenas and reuse the freed slots. */
    for (unsigned i=HOT_BLOCKS; i; --i) hot_insert(&blocks,base+(i-1)*256,128);
    assert(blocks.count == HOT_BLOCKS && !blocks.lost);
    hot_insert(&blocks,1,16);
    assert(blocks.lost == 1 && !hot_lookup(&blocks,1));
    for (unsigned i=0;i<HOT_BLOCKS;i+=512) hot_remove(&blocks,base+i*256,span);
    assert(blocks.count == HOT_BLOCKS/2);
    for (unsigned i=0;i<HOT_BLOCKS;++i) {
        uintptr_t rx = base+i*256;
        if (!(i&256)) {
            assert(!hot_lookup(&blocks,rx));
            hot_insert(&blocks,rx,64);
        }
        assert(hot_lookup(&blocks,rx+63)->rx == rx);
        assert(!!hot_lookup(&blocks,rx+64) == !!(i&256));
    }
    assert(blocks.count == HOT_BLOCKS && blocks.lost == 1);
    hot_remove(&blocks,base,HOT_BLOCKS*256);
    assert(!blocks.count);
    hot_insert(&blocks,UINTPTR_MAX-15,16);
    assert(hot_lookup(&blocks,UINTPTR_MAX) && !hot_lookup(&blocks,0));
    hot_remove(&blocks,UINTPTR_MAX-15,16);
    assert(!blocks.count);
}

int main(void)
{
    test_blocks();
    uint8_t block[160]={64};
    uint64_t tail[]={160,0x140001000,80};
    uint32_t meta[]={4,40};
    uint8_t data[]={0x10,0xbf,1,0xc0,4,0,0,0,9,0,0,0,0xe0,4,0,0,0,0,0,0,0,20,0,0,0,0,0,0,0};
    memcpy(block+64,tail,sizeof tail);
    memcpy(block+88,meta,sizeof meta);
    memcpy(block+104,data,sizeof data);
    int exact;
    for (unsigned n=0;n<160;n++) assert(!hot_rip(block,n,16,&exact));
    assert(hot_rip(block,160,4,&exact)==tail[1]+2 && exact);
    assert(hot_rip(block,160,8,&exact)==tail[1]+1 && exact);
    assert(hot_rip(block,160,12,&exact)==tail[1]+10 && exact);
    assert(hot_rip(block,160,16,&exact)==tail[1]+30 && exact);
    assert(!hot_rip(block,160,64,&exact));
    block[92]=95;
    block[88]=1;
    block[159]=0xe0;
    assert(hot_rip(block,160,16,&exact)==tail[1] && !exact);
    struct hot_function f[]={{1,8,0},{9,16,1}};
    assert(!hot_find(f,2,8) && hot_find(f,2,9)==f+1 && !hot_find(f,2,16));
    const struct hot_site *top[HOT_TOP];
    for (unsigned i=1;i<=80;i++)
        hot_add(tables,(struct hot_site){.start=i,.weight=i});
    hot_add(tables,(struct hot_site){.start=1,.weight=100});
    assert(hot_top(tables+1,top)==0);
    assert(hot_top(tables,top)==50 && top[0]->count==2 && top[0]->weight==101);
    for (unsigned i=1;i<50;i++) assert(top[i]->weight==81-i);
}

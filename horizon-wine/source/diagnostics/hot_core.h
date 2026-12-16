/* FEX 2612.1 JITCodeTail and vl64pair. Work only on the bounded published
 * record. No FEX locks or calls into the translator from the sampler. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static inline uint32_t hot_u32(const void *p) { uint32_t n; memcpy(&n,p,4); return n; }
static inline uint64_t hot_u64(const void *p) { uint64_t n; memcpy(&n,p,8); return n; }

static inline uint64_t hot_rip(const uint8_t *block, size_t size, size_t pc, int *precise)
{
    *precise = 0;
    if (size < 48 || pc >= size) return 0;
    size_t off = hot_u32(block);
    if (off < 8 || off > size-40 || (off&7) || pc >= off) return 0;
    const uint8_t *tail = block + off;
    if (hot_u64(tail) != size) return 0;
    uint64_t base = hot_u64(tail+8), rip = base, host = 0;
    uint32_t n = hot_u32(tail+24), skip = hot_u32(tail+28);
    if (!n || skip < 40 || skip > size-off || n > size-off-skip) return base;
    const uint8_t *it = tail+skip, *end = block+size;
    for (uint32_t i=0; i<n; ++i) {
        if (it >= end) return base;
        uint8_t tag = *it++;
        uint64_t a, b;
        if (tag < 128) {
            a = ((tag & 15)+1)*4;
            b = (tag >> 4)+1;
        } else if (tag < 192) {
            if (it == end) return base;
            a = (int8_t)*it++ * 4;
            b = (int)(tag & 63) - ((tag & 32) ? 64 : 0);
        } else if (tag == 192 && end-it >= 8) {
            a = (int32_t)hot_u32(it);
            b = (int32_t)hot_u32(it+4);
            it += 8;
        } else if (tag == 224 && end-it >= 16) {
            a = hot_u64(it);
            b = hot_u64(it+8);
            it += 16;
        } else return base;
        if (host+a > pc) break;
        host += a;
        rip += b;
    }
    *precise = 1;
    return rip;
}

struct hot_function { uint32_t begin, end, name; };
static inline const struct hot_function *hot_find(const struct hot_function *table, unsigned n, uint32_t rva)
{
    unsigned lo=0, hi=n;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (table[mid].begin <= rva) lo=mid+1; else hi=mid;
    }
    return lo && rva < table[lo-1].end ? table+lo-1 : NULL;
}

#define HOT_SLOTS 32768
#define HOT_TOP 50
struct hot_site {
    uint64_t weight, caller;
    uint32_t start, example, count, tid;
    unsigned short image;
    unsigned char type, approximate;
};
struct hot_table {
    struct hot_site site[HOT_SLOTS];
    uint64_t total;
    unsigned samples, dropped;
};
static inline void hot_add(struct hot_table *t, struct hot_site s)
{
    uint32_t hash = (s.start ^ (s.image * 65537u) ^ s.type) * 2654435761u;
    t->total += s.weight;
    ++t->samples;
    for (unsigned j=0; j<128; j++) {
        struct hot_site *p = &t->site[((hash>>17)+j) & (HOT_SLOTS-1)];
        if (!p->count) { *p = s; p->count=1; return; }
        if (p->image==s.image && p->start==s.start && p->type==s.type && p->approximate==s.approximate) {
            p->weight += s.weight;
            p->count++;
            return;
        }
    }
    ++t->dropped;
}
static inline unsigned hot_top(const struct hot_table *t, const struct hot_site **out)
{
    unsigned n=0;
    for (unsigned i=0; i<HOT_SLOTS; ++i) {
        const struct hot_site *s = &t->site[i];
        if (!s->count || (n==HOT_TOP && s->weight <= out[n-1]->weight)) continue;
        unsigned j = n < HOT_TOP ? n++ : HOT_TOP-1;
        while (j && s->weight > out[j-1]->weight) { out[j]=out[j-1]; j--; }
        out[j]=s;
    }
    return n;
}

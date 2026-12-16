/* Immutable mixed x86-64 blocks. AAPCS64: x0 GPRs, x1 XMMs, x2 Wine
 * page table, x3 exclusive limit, x4 last flag operands. No calls, no x18.
 * Keep results private until every page and FP check has succeeded. */
#pragma once
#include "kaihen_sse.h"

struct nx_exit {
    int32_t delta;
    uint8_t width, add, fp, branch; /* 1..16 = Jcc+1, 17 = JMP */
};
struct nx_mixed {
    uint32_t code[768];
    unsigned words, bytes, count;
    struct nx_exit exit;
};
static inline unsigned nx_gpr(unsigned i) { return i+9+(i>=9); }

static inline uint32_t nx_flags(uint64_t a, uint64_t b, struct nx_exit e)
{
    if (e.fp) return a ? 0 : b ? 1 : 64;
    uint64_t sign = UINT64_C(1) << (e.width*8-1), mask = sign | (sign-1);
    a &= mask;
    b &= mask;
    uint64_t r = (e.add ? a+b : a-b) & mask;
    uint64_t overflow = (a^r) & (e.add ? ~(a^b) : (a^b));
    return (e.add ? r<a : a<b) | (!__builtin_parity(r&255)<<2) |
           ((a^b^r)&16) | ((!r)<<6) | (!!(r&sign)<<7) | (!!(overflow&sign)<<11);
}
static inline int nx_taken(unsigned branch, unsigned flags)
{
    if (!branch || branch==17) return branch!=0;
    unsigned cc=branch-1, s=!!(flags&128), o=!!(flags&2048), value;
    switch (cc>>1) {
    case 0: value=o; break;
    case 1: value=flags&1; break;
    case 2: value=!!(flags&64); break;
    case 3: value=!!(flags&65); break;
    case 4: value=s; break;
    case 5: value=!!(flags&4); break;
    case 6: value=s^o; break;
    default: value=(s^o) | !!(flags&64); break;
    }
    return value^(cc&1);
}

static inline unsigned nx_compile_mixed(const uint8_t *p, size_t size, struct nx_mixed *out)
{
    unsigned n=0, len=0, count=0, gr=0, gw=0, vr=0, vw=0, store=0, second=0;
    unsigned fail[128], nf=0, compare=0;
    struct nx_exit e={0};
    uint32_t *code=out->code;
#define PUT(v) do { code[n++]=(v); } while(0)
#define GUARD(v) do { fail[nf++]=n; PUT(v); } while(0)
#define G(i) do { if (!(gr & (1u<<(i)))) { PUT(0xf9400000 | ((i)<<10) | nx_gpr(i)); gr|=1u<<(i); } } while(0)
#define V(i) do { if (!(vr & (1u<<(i)))) { PUT(0x3dc00020 | ((i)<<10) | nx_vec(i)); vr|=1u<<(i); } } while(0)
#define WG(i) do { gw|=1u<<(i); gr|=1u<<(i); } while(0)
#define WV(i) do { vw|=1u<<(i); vr|=1u<<(i); } while(0)
    PUT(0xd503245f);
    PUT(0xa9bc53f3); PUT(0xa9015bf5); PUT(0xa90263f7); PUT(0xa9036bf9);
    while (count<18 && len<size && len+15<=NX_SSE_BYTES) {
        /* A second store reserves x7 until commit. Stop before any
         * instruction that would need it for a memory or FP check. */
        const uint8_t *q=p+len;
        unsigned left=size-len, k=0, prefix=0, rex=0;
        if (q[k]==0xf3 || q[k]==0x66) prefix=q[k++];
        if (k<left && (q[k]&0xf0)==0x40) rex=q[k++];
        if (k>=left) break;
        unsigned op=q[k++], wide=rex&8, sf=wide?0x80000000u:0;
        if (op==0x0f) {
            if (k>=left) break;
            op=256+q[k++];
        }
        if (!prefix && !rex && ((op>=0x70 && op<=0x7f) || (op>=0x180 && op<=0x18f) || op==0xeb || op==0xe9)) {
            int jump=op==0xeb || op==0xe9;
            if (!jump && !e.width) break;
            if (op==0xe9 || op>=256) {
                if (left-k<4) break;
                memcpy(&e.delta,q+k,4); k+=4;
            } else {
                if (k==left) break;
                e.delta=(int8_t)q[k++];
            }
            e.branch=jump?17:1+(op&15);
            len+=k; count++;
            break;
        }
        /* NZCV remains usable only immediately after a register comparison
         * or another condition consumer. Other instructions may check pages. */
        if (!prefix && compare && k<left && q[k]>=192 &&
            (op==0x144 || op==0x145 || op==0x194 || op==0x195 || (op==0x197 && compare==2))) {
            unsigned m=q[k++], d=((m>>3)&7)+2*(rex&4), s=(m&7)+8*(rex&1);
            unsigned cond=op==0x197?12:op&1;
            G(s);
            if (op>=0x190) {
                if (!rex && s>=4) break; /* high-byte registers */
                PUT(0x1a9f07e6 | ((cond^1)<<12));
                PUT(0xb3401cc0 | nx_gpr(s));
                WG(s);
            } else {
                G(d);
                PUT(sf | 0x1a800000 | (nx_gpr(d)<<16) | (cond<<12) | (nx_gpr(s)<<5) | nx_gpr(d));
                WG(d);
            }
            len+=k; ++count; continue;
        }
        compare=0;
        if (op>=0xb8 && op<=0xbf && !prefix && !wide) {
            if (left-k<4) break;
            uint32_t imm;
            memcpy(&imm,q+k,4); k+=4;
            unsigned d=(op&7)+8*(rex&1);
            PUT(0x52800000 | ((imm&65535)<<5) | nx_gpr(d));
            if (imm>>16) PUT(0x72a00000 | ((imm>>16)<<5) | nx_gpr(d));
            WG(d); len+=k; ++count; continue;
        }
        if (k==left) break;
        unsigned m=q[k++], mem=m<192, d=((m>>3)&7)+2*(rex&4), s=(m&7)+8*(rex&1);
        unsigned rd=nx_gpr(d), rs=nx_gpr(s), vd=nx_vec(d), vs=nx_vec(s);
        unsigned scalar=prefix==0xf3, width=wide?8:4, write=0, alu=0;
        if (scalar) {
            if (op==0x158) alu=0x1e202818;
            else if (op==0x159) alu=0x1e200818;
            else if (op==0x15c) alu=0x1e203818;
            else if (op==0x15e) alu=0x1e201818;
            else if (op==0x111 && mem) write=1;
            else if (op!=0x110 && !(op==0x12a && !mem)) break;
            width=4;
        } else if (prefix==0x66) {
            if (op==0x89 && mem && !wide) { write=1; width=2; }
            else if (op!=0x17e || mem || wide) break;
        } else if (op==0x89) write=mem;
        else if (op==0x8b) {}
        else if (op==0x8d && mem) {}
        else if (mem) break;
        else if (op==0x12f || op==0x12e) {
            if (second) break;
            V(d); V(s);
            PUT(0x1e202000 | (vs<<16) | (vd<<5)); GUARD(0x54000006);
            PUT(0x1a9fd7e6); PUT(0x1a9f57e7); PUT(0xa9001c86);
            e=(struct nx_exit){ .width=4, .fp=1 };
            compare=2;
            len+=k; ++count; continue;
        } else if (op==0x31 || op==0x33 || op==0x85 || op==0x84 || op==0x21 || op==0x23 || op==0x09 || op==0x0b) {
            if (op==0x84 && !rex && (s>=4 || d>=4)) break;
            G(d); G(s);
            unsigned logic=(op==0x31 || op==0x33)?0x4a000006:(op==9 || op==11)?0x2a000006:0x0a000006;
            PUT(sf | logic | (rs<<16) | (rd<<5));
            if (op==0x84) PUT(0x12001cc6);
            if (op!=0x85 && op!=0x84) {
                unsigned dest=(op&2)?d:s;
                PUT(0xaa0603e0 | nx_gpr(dest)); WG(dest);
            }
            PUT(0xa9007c86); /* stp x6,xzr,[x4] */
            e=(struct nx_exit){ .width=op==0x84?1:width };
            len+=k; ++count; continue;
        }
        else if (op==0x81 || op==0x83) {
            if ((d&7)!=0 && (d&7)!=5 && (d&7)!=7) break;
            if (left-k<(op==0x81?4:1)) break;
        } else if (op!=0x01 && op!=0x03 && op!=0x29 && op!=0x2b && op!=0x39 && op!=0x3b &&
                   op!=0x128 && op!=0x110 && op!=0x157 && !(op==0x63 && wide)) break;

        if (mem) {
            if (store && op!=0x8d && !(scalar && write && !second)) break;
            struct nx_operand a;
            unsigned used=nx_address(q+k,left-k,rex,m,&a);
            if (!used) {
                if ((m&0xc7)!=5 || left-k<4) break;
                int32_t disp;
                memcpy(&disp,q+k,4); k+=4;
                uintptr_t address=(uintptr_t)(q+k)+disp;
                for (unsigned j=0;j<4;j++)
                    PUT((j?0xf2800005:0xd2800005) | (j<<21) | (((address>>(16*j))&65535)<<5));
            } else {
                k+=used-1;
                G(a.base);
                if (a.index!=NX_NO_REG) {
                    G(a.index);
                    PUT(0x8b000005 | (nx_gpr(a.base)<<5) | (nx_gpr(a.index)<<16) | (a.shift<<10));
                } else PUT(0xaa0003e5 | (nx_gpr(a.base)<<16));
                if (a.disp) {
                    uint32_t imm=(uint32_t)a.disp;
                    PUT(0xd2800006 | ((imm&65535)<<5));
                    PUT(0xf2a00006 | ((imm>>16)<<5));
                    PUT(0x8b26c0a5); /* add x5,x5,w6,sxtw */
                }
            }
            if (op!=0x8d) {
                /* Match Wine's two-level 4 KiB vprot lookup. Reject low,
                 * out-of-range, split, executable, guarded and watched pages. */
                PUT(0xf14040bf); GUARD(0x54000003);
                PUT(0xd1000066 | (width<<10)); PUT(0xeb0600bf); GUARD(0x54000008);
                PUT(0x92402ca7); PUT(0xf10000ff | ((4096-width)<<10)); GUARD(0x54000008);
                PUT(0xd360fca6); PUT(0xf8667846); GUARD(0xb4000006);
                PUT(0xd34c7ca7); PUT(0x386768c6);
                if (!write) PUT(0x121e78c6);
                PUT(0x710000df | ((write?0x23:0x21)<<10)); GUARD(0x54000001);
                if (write) PUT(store?0xaa0503e7:0xaa0503e8);
            }
        }
        if (scalar) {
            if (write) {
                V(d);
                if (store) { PUT(0x1e20401b | (vd<<5)); second=0xbd0000fb; }
                else { PUT(0x1e20401a | (vd<<5)); store=0xbd00011a; }
            }
            else {
                if (alu || !mem) V(d);
                if (op==0x12a) { G(s); PUT(sf | 0x1e220018 | (rs<<5)); vs=24; }
                else if (mem) { vs=alu?25:vd; PUT(0xbd4000a0 | vs); }
                else V(s);
                if (alu) {
                    PUT(alu | (vs<<16) | (vd<<5));
                    PUT(0x1e382300); GUARD(0x54000006);
                    vs=24;
                }
                if (!mem || alu) PUT(0x6e040400 | (vs<<5) | vd);
                WV(d);
            }
        } else if (op==0x17e) { V(d); PUT(0x1e260000 | (vd<<5) | rs); WG(s); }
        else if (op==0x157) { V(s); V(d); PUT(0x6e201c00 | (vs<<16) | (vd<<5) | vd); WV(d); }
        else if (op==0x128 || op==0x110) { V(s); PUT(0x4ea01c00 | (vs<<16) | (vs<<5) | vd); WV(d); }
        else if (op==0x8d) { PUT(sf | 0x2a0503e0 | rd); WG(d); }
        else if (op==0x8b && mem) { PUT((wide?0xf94000a0:0xb94000a0) | rd); WG(d); }
        else if (op==0x89 && mem) {
            G(d); PUT(0xaa0003fa | (rd<<16));
            store=width==2?0x7900011a:wide?0xf900011a:0xb900011a;
        } else if (op==0x89) { G(d); PUT(sf | 0x2a0003e0 | (rd<<16) | rs); WG(s); }
        else if (op==0x8b) { G(s); PUT(sf | 0x2a0003e0 | (rs<<16) | rd); WG(d); }
        else if (op==0x63) { G(s); PUT(0x93407c00 | (rs<<5) | rd); WG(d); }
        else {
            unsigned dest=s, lhs=rs, rhs=rd, cmp=op==0x39 || op==0x3b;
            G(s);
            e.add=op==1 || op==3;
            if (op==0x81 || op==0x83) {
                int32_t imm;
                if (op==0x81) { memcpy(&imm,q+k,4); k+=4; }
                else imm=(int8_t)q[k++];
                PUT(0xd2800006 | (((uint32_t)imm&65535)<<5));
                PUT(0xf2a00006 | (((uint32_t)imm>>16)<<5));
                if (wide) PUT(0x93407cc6);
                rhs=6; e.add=(d&7)==0; cmp=(d&7)==7;
            } else {
                G(d);
                if (op&2) { dest=d; lhs=rd; rhs=rs; }
            }
            e.fp=0;
            e.width=width;
            if (cmp) {
                PUT(sf | 0x6b00001f | (rhs<<16) | (lhs<<5));
                compare=1;
            }
            PUT(0xa9000080 | (rhs<<10) | lhs);
            if (!cmp) {
                PUT(sf | (e.add?0x0b000000:0x4b000000) | (rhs<<16) | (lhs<<5) | lhs);
                WG(dest);
            }
        }
        len+=k; ++count;
    }
    if (count<3 && !(count==2 && e.branch)) return 0;
    if (store) PUT(store);
    if (second) PUT(second);
    for (unsigned i=0;i<16;i++) {
        if (gw&(1u<<i)) PUT(0xf9000000 | (i<<10) | nx_gpr(i));
        if (vw&(1u<<i)) PUT(0x3d800020 | (i<<10) | nx_vec(i));
    }
    PUT(0x52800020); PUT(0x14000002);
    for (unsigned i=0;i<nf;i++) code[fail[i]]|=(n-fail[i])<<5;
    PUT(0x52800000);
    PUT(0xa9436bf9); PUT(0xa94263f7); PUT(0xa9415bf5); PUT(0xa8c453f3); PUT(0xd65f03c0);
    out->words=n; out->bytes=len; out->count=count; out->exit=e;
    return count;
#undef PUT
#undef GUARD
#undef G
#undef V
#undef WG
#undef WV
}

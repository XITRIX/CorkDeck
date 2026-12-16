/* A fragment receives the XMM file in x0 and checked scalar inputs in x1.
 * Keep XMM8-15 in v16-23 to avoid the callee-saved registers. The caller
 * commits a single terminal store only after all arithmetic checks pass. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum { NX_SSE_MAX = 12, NX_SSE_WORDS = 32 + 5 * NX_SSE_MAX + 4,
       NX_SSE_BYTES = 10 * NX_SSE_MAX, NX_NO_REG = 16, NX_GPR_VALUE = 17 };
struct nx_operand {
    int32_t disp;
    uint8_t base, index, shift;
};
struct nx_inputs {
    uint8_t count, store; /* store = XMM index plus one, last operand is output */
    struct nx_operand op[NX_SSE_MAX];
};
struct nx_fragment {
    uint32_t code[NX_SSE_WORDS];
    unsigned int words, bytes, instructions;
    struct nx_inputs inputs;
};

static inline unsigned int nx_vec(unsigned int i) { return i < 8 ? i : i + 8; }

/* Decode ModRM/SIB addresses with a base. Leave RIP-relative and no-base
 * forms to Box64. Integer registers are constant within these fragments. */
static inline unsigned int nx_address(const uint8_t *p, size_t left, unsigned int rex,
                                      unsigned int m, struct nx_operand *out)
{
    unsigned int pos = 0, base = m & 7, mod = m >> 6;
    *out = (struct nx_operand){ .index = NX_NO_REG };
    if (base == 4) {
        if (!left) return 0;
        unsigned int sib = p[pos++], index = ((sib >> 3) & 7) | ((rex & 2) << 2);
        base = sib & 7;
        if (index != 4) out->index = index;
        out->shift = sib >> 6;
    }
    if (!mod && base == 5) return 0;
    out->base = base | ((rex & 1) << 3);
    if (mod == 1) {
        if (pos == left) return 0;
        out->disp = (int8_t)p[pos++];
    } else if (mod == 2) {
        if (left - pos < 4) return 0;
        memcpy(&out->disp,p+pos,4);
        pos += 4;
    }
    return pos + 1; /* zero is a decoding failure */
}

static inline unsigned int nx_compile_sse(const uint8_t *p, size_t available, struct nx_fragment *f)
{
    unsigned int loaded = 0, written = 0, branches[NX_SSE_MAX], checks = 0;
    unsigned int n = 0, len = 0, count = 0;
    f->words = f->bytes = f->instructions = 0;
    f->inputs.count = f->inputs.store = 0;
    while (count < NX_SSE_MAX && available - len >= 3) {
        const uint8_t *ins = p + len;
        size_t left = available - len;
        unsigned int scalar = ins[0] == 0xf3, k = scalar, rex = 0;
        if ((ins[k] & 0xf0) == 0x40) rex = ins[k++];
        if (left < k+3 || ins[k++] != 0x0f) break;
        unsigned int op = ins[k++], m = ins[k++], mem = m < 0xc0;
        unsigned int d = ((m >> 3) & 7) | ((rex & 4) << 1), s = (m & 7) | ((rex & 1) << 3);
        unsigned int dst = nx_vec(d), src = nx_vec(s), alu = 0;
        if (scalar) {
            switch (op) {
            case 0x10: break;
            case 0x11: if (!mem) goto finish; break;
            case 0x2a: if (mem || (rex & 8)) goto finish; break;
            case 0x58: alu = 0x1e202818; break;
            case 0x59: alu = 0x1e200818; break;
            case 0x5c: alu = 0x1e203818; break;
            case 0x5e: alu = 0x1e201818; break;
            default: goto finish;
            }
        } else if (mem || (op != 0x28 && op != 0x10 && op != 0x57)) break;

        unsigned int input = f->inputs.count;
        if (mem) {
            unsigned int size = nx_address(ins+k,left-k,rex,m,&f->inputs.op[input]);
            if (!size) break;
            k += size - 1;
            f->inputs.count++;
            if (op == 0x11) {
                f->inputs.store = d+1;
                len += k;
                ++count;
                break;
            }
        }
        unsigned int need = mem || op == 0x2a ? 0 : 1u << s;
        if (alu || op == 0x57 || op == 0x2a || (scalar && !mem)) need |= 1u << d;
        for (unsigned int i = 0; i < 16; ++i)
            if ((need & ~loaded) & (1u << i)) f->code[n++] = 0x3dc00000 | (i << 10) | nx_vec(i);
        loaded |= need | (1u << d);
        written |= 1u << d;
        if (mem) {
            src = alu ? 25 : dst;
            f->code[n++] = 0xbd400020 | (input << 10) | src; /* ldr s, [x1] clears upper lanes */
        } else if (op == 0x2a) {
            f->inputs.op[input] = (struct nx_operand){ .base = s, .index = NX_GPR_VALUE };
            f->inputs.count++;
            f->code[n++] = 0xb9400022 | (input << 10); /* ldr w2, [x1] */
            f->code[n++] = 0x1e220058;                 /* scvtf s24,w2 */
            src = 24;
        }
        if (alu) {
            f->code[n++] = alu | (src << 16) | (dst << 5);
            f->code[n++] = 0x1e382300; /* fcmp s24,s24 */
            branches[checks++] = n++;
            src = 24;
        }
        if (scalar) {
            if (!mem || alu) f->code[n++] = 0x6e040400 | (src << 5) | dst;
        } else if (op == 0x57) f->code[n++] = 0x6e201c00 | (src << 16) | (dst << 5) | dst;
        else f->code[n++] = 0x4ea01c00 | (src << 16) | (src << 5) | dst;
        len += k;
        ++count;
    }
finish:
    if (count < 3) return 0;
    for (unsigned int i = 0; i < 16; ++i)
        if (written & (1u << i)) f->code[n++] = 0x3d800000 | (i << 10) | nx_vec(i);
    f->code[n++] = 0x52800020;
    f->code[n++] = 0xd65f03c0;
    for (unsigned int i = 0; i < checks; ++i)
        f->code[branches[i]] = 0x54000006 | ((n - branches[i]) << 5);
    f->code[n++] = 0x52800000;
    f->code[n++] = 0xd65f03c0;
    f->words = n;
    f->bytes = len;
    f->instructions = count;
    return count;
}

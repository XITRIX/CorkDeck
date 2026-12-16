"""Check the Switch 2 CPU feature mask and Box64 AES round math on ARM64."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
engine = (root / 'horizon-wine/source/wow64_box64_engine.c').read_text()
cpu = (root / 'dlls/winebox64/cpuid.h').read_text()
ops = (root / 'horizon-wine/vendor/box64/src/emu/x64run660f.c').read_text()

def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]

src = r'''
#include <arm_neon.h>
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
enum { _AX, _BX, _CX, _DX };
typedef union { uint32_t dword[2]; uint64_t q[1]; } reg_tst;
typedef struct { reg_tst regs[4]; } x64emu_t;
struct nx_engine { x64emu_t emu; int is32bits, dynarec; };
''' + part(cpu, '#define WINEBOX64_CPUID_SIGNATURE', 'static inline') + part(
    engine, 'void my_cpuid( x64emu_t *emu )', 'uint32_t helper_getcpu') + part(
    ops, 'static uint8_t ff_mult', '\n}') + r'''
}
typedef union { uint8_t ub[16]; uint64_t q[2]; } vec;
static void round_op(int op, vec *GX, vec *EX) {
    vec eax1, eax2;
    int nextop;
    #define F8 0
    #define GETEX(x) ((void)0)
    #define GETGX ((void)0)
''' + part(ops, 'const uint8_t shiftrows[]', 'const uint8_t invsubbytes[256]') + part(
    ops, 'const uint8_t invsubbytes[256]', '};') + r'''};
    switch(op) {
''' + part(ops, 'case 0xDB:  /* AESIMC', 'case 0xF0: /* MOVBE') + r'''
    }
}
int main(void) {
    for (int i = 0; i < 4; ++i) {
        struct nx_engine e = {0};
        e.is32bits = i & 1;
        e.dynarec = i >> 1;
        e.emu.regs[_AX].q[0] = 1;
        my_cpuid(&e.emu);
        uint32_t expected = WINEBOX64_CPUID_ECX;
#ifdef __SWITCH2__
        if (!i) expected |= 1u << 25;
#endif
        assert(e.emu.regs[_CX].q[0] == expected);
    }
    for (int n = 0; n < 256; n++) {
        vec a, b;
        for (int i = 0; i < 16; i++) { a.ub[i] = rand(); b.ub[i] = rand(); }
        uint8x16_t x = vld1q_u8(a.ub), k = vld1q_u8(b.ub), zero = vdupq_n_u8(0);
        uint8x16_t enc = vaeseq_u8(x, zero), dec = vaesdq_u8(x, zero);
        uint8x16_t refs[] = {vaesimcq_u8(k), veorq_u8(vaesmcq_u8(enc), k),
            veorq_u8(enc, k), veorq_u8(vaesimcq_u8(dec), k), veorq_u8(dec, k)};
        for (int j = 0; j < 5; j++) {
            vec actual = a;
            round_op(0xdb+j, &actual, &b);
            assert(!memcmp(actual.ub, &refs[j], 16));
        }
    }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'aes'
    for flags in ([], ['-D__SWITCH2__']):
        subprocess.run(['cc', *flags, '-march=armv8-a+crypto', '-O2', '-x', 'c', '-', '-o', exe],
                       input=src, text=True, check=True)
        subprocess.run([exe], check=True)

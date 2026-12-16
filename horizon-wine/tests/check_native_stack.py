#!/usr/bin/env python3
"""Exercise native stack binding with the production Horizon helper."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
start = source.index('void horizon_bind_native_stack(')
end = source.index('\n}', source.index('BOOL horizon_is_native_stack_range(', start)) + 2
vm = (root / 'dlls/ntdll/unix/virtual.c').read_text()
stack_check = vm[vm.index('struct thread_stack_info\n{'):vm.index('\n}', vm.index('static BOOL is_inside_thread_stack('))+2]
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define __SWITCH__ 1
#define max(a,b) ((a)>(b)?(a):(b))
#define ULongToPtr(x) ((void *)(uintptr_t)(x))
static const size_t page_size=4096, host_page_size=4096, is_win64=1;
typedef struct { struct { void *StackBase, *StackLimit; } Tib;
    void *DeallocationStack, *CpuReserved; unsigned guest_stack[2], GuaranteedStackBytes; } TEB;
typedef struct { struct { unsigned StackBase, StackLimit; } Tib;
    unsigned DeallocationStack, GuaranteedStackBytes; } WOW_TEB;
static WOW_TEB guest = {{0x300000,0x280000},0x200000,0};
static WOW_TEB *get_wow_teb(TEB *teb) { return teb ? &guest : NULL; }
struct thread_data { TEB *teb; };
typedef struct { void *stack_mirror; size_t stack_sz; } Thread;
static Thread current_thread;
static int have_thread = 1, traces;
static Thread *threadGetSelf(void) { return have_thread ? &current_thread : NULL; }
#define horizon_trace(...) (++traces)
'''
tests = r'''
int main(void) {
    TEB teb = {{(void *)0x1001ffd20ULL, (void *)0x100102000ULL},
               (void *)0x100100000ULL, (void *)0x1001ffd20ULL, {0x300000, 0x200000}};
    TEB original = teb;
    uintptr_t local = (uintptr_t)&teb;
    current_thread.stack_mirror = (void *)(local - 65536);
    current_thread.stack_sz = 131072;
    horizon_bind_native_stack(&teb);
    assert(teb.Tib.StackLimit == current_thread.stack_mirror);
    assert((uintptr_t)teb.Tib.StackBase == local + 65536);
    assert(teb.DeallocationStack == original.DeallocationStack);
    assert(teb.CpuReserved == original.CpuReserved);
    assert(!memcmp(teb.guest_stack, original.guest_stack, sizeof(teb.guest_stack)));
    assert(traces == 1);
    struct thread_data data = {&teb};
    struct thread_stack_info info;
    assert(is_inside_thread_stack(&data, &teb, &info) && !info.is_wow);
    assert(info.start == teb.Tib.StackLimit);
    assert(!is_inside_thread_stack(&data, (void *)(local - 65537), &info));
    assert(!is_inside_thread_stack(&data, (void *)0x100110000ULL, &info));
    assert(is_inside_thread_stack(&data, (void *)0x27f000, &info) && info.is_wow);
    /* A higher Wine allocation must not hide the lower active stack. */
    teb.DeallocationStack = (void *)(local + 0x200000);
    assert(is_inside_thread_stack(&data, &teb, &info) && !info.is_wow);
    assert(info.start == teb.Tib.StackLimit);
    teb.DeallocationStack = original.DeallocationStack;
    /* Ordinary Wine reservations still include uncommitted guard pages. */
    data.teb = &original;
    assert(is_inside_thread_stack(&data, (void *)0x100101000ULL, &info) && !info.is_wow);
    assert(info.start == original.DeallocationStack);
    horizon_bind_native_stack(&teb);
    assert(traces == 1);
    TEB bound = teb;
    current_thread.stack_mirror = (void *)0x2000;
    current_thread.stack_sz = 0x1000;
    horizon_bind_native_stack(&teb); /* Do not describe an unrelated stack. */
    assert(!memcmp(&teb, &bound, sizeof(teb)));
    current_thread.stack_mirror = (void *)(UINTPTR_MAX - 16);
    current_thread.stack_sz = 32;
    horizon_bind_native_stack(&teb); /* Reject overflow. */
    assert(!memcmp(&teb, &bound, sizeof(teb)));
    have_thread = 0;
    horizon_bind_native_stack(&teb);
    horizon_bind_native_stack(NULL);
    assert(!memcmp(&teb, &bound, sizeof(teb)));
    puts("PASS: native bounds, repeated entry, allocation/CPU/guest preservation, invalid ranges");
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-native-stack-') as temp:
    src, exe = Path(temp) / 'test.c', Path(temp) / 'test'
    src.write_text(fixture + source[start:end] + '\n' + stack_check + tests)
    subprocess.run(['cc', '-fsanitize=address,undefined', str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

"""Run Wine's ARM64 startup initializer and the PE32 alias adapter together."""
from pathlib import Path
import os, subprocess, tempfile

root = Path(__file__).resolve().parents[1]
unix = root.parent/'dlls/ntdll/unix'
src = (root / 'source/runtime.c').read_text()
thread = (unix/'thread.c').read_text()


def function(text, name):
    start = text.index(name)
    return text[start:text.index('\n}', start) + 2]


test = r"""
#include <assert.h>
#include <stdarg.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "guest_image.h"
#define CONTEXT ARM64_NT_CONTEXT
#undef CONTEXT_ALL
#define CONTEXT_ALL CONTEXT_ARM64_ALL
static struct nx_guest_image runtime_guest_image;
static TEB teb;
static TEB32 wow;
static struct thread_data { TEB *teb; } data = { &teb };
static struct thread_data *get_thread_data(void) { return &data; }
static I386_CONTEXT regs;
static TEB32 *get_wow_teb(TEB *t) { assert(t == &teb); return &wow; }
static void *get_cpu_area(struct thread_data *d, unsigned machine) {
    assert(d == &data); return machine == IMAGE_FILE_MACHINE_I386 ? &regs : NULL;
}
static struct { unsigned pRtlUserThreadStart; } block = { 0x7bc268e0 };
#define pLdrSystemDllInitBlock (&block)
static void *pRtlUserThreadStart = (void *)0x1234;
static void *peb = (void *)0x100000000ull, *wow_peb = (void *)0x73450000;
static int waits;
static void wait_suspend(CONTEXT *ctx) {
    assert(ctx->X18 == (uintptr_t)&teb && ctx->X0 == 0x726ba9 && ctx->X1 == 0x400020);
    assert(ctx->ContextFlags & CONTEXT_EXCEPTION_ACTIVE);
    assert(regs.Eax == 0x726ba9 && regs.Ebx == 0x400020 && regs.Eip == 0x7bc268e0);
    regs.Eax = 0x12345000;
    waits++;
}
""" + function(thread, 'void fpux_to_fpu(') + r"""
#include "signal_arm64_start.h"
""" + function(src, 'static NTSTATUS runtime_init_x86_context(') + r"""
int main(void) {
    wow.Tib.StackBase=0x10000000;
    assert(runtime_init_x86_context(&teb,0,0,0)==STATUS_INVALID_PARAMETER);
    teb.TlsSlots[WOW64_TLS_CPURESERVED] = &regs;
    memset(&regs, 0x55, sizeof(regs));
    assert(!runtime_init_x86_context(&teb,(void *)0xe2c6ba9,0,0));
    assert(regs.Eax == 0xe2c6ba9 && !regs.Ebx && !waits);
    assert(regs.FloatSave.Cr0NpxState==0xffff0000 && regs.FloatSave.TagWord==0xffffffff);
    assert(regs.FloatSave.ControlWord==0x27f && regs.Esp==0xffffff0 && regs.SegFs==0x53);
    XMM_SAVE_AREA32 fx;
    memcpy(&fx,regs.ExtendedRegisters,sizeof(fx));
    assert(fx.MxCsr==0x1f80);
    runtime_guest_image = (struct nx_guest_image){0x400000,0xdfa0000,0xb26000};
    assert(!runtime_init_x86_context(&teb,(void *)0xe2c6ba9,(void *)0xdfa0020,1));
    assert(regs.Eax==0x12345000 && waits==1);
    assert(!runtime_init_x86_context(&teb,(void *)0x726ba9,(void *)0x1069ce58,0));
    assert(regs.Eax == 0x726ba9 && regs.Ebx == 0x1069ce58);
    assert(!runtime_init_x86_context(&teb,(void *)0x7bc00010,peb,0));
    assert(regs.Eax==0x7bc00010 && regs.Ebx==(uintptr_t)wow_peb && waits==1);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'thread'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Werror',
                    '-D__WINESRC__', '-D_WIN64', '-fms-extensions', '-fsanitize=address,undefined','-fno-sanitize-recover=all',
                    '-I',root.parent/'include','-I',unix,'-I',root/'fex','-x','c','-','-o',exe],
                   input=test,text=True,check=True)
    subprocess.run([exe], check=True)
print('Wine PE32 registers, FPU, alias translation and suspended startup passed')

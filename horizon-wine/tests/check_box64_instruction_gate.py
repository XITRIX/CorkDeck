"""Check the per-instruction gate with a counted fetch and native lookup."""
from pathlib import Path
import tempfile
import subprocess
source = (Path(__file__).resolve().parents[1]/'source/wow64_box64_engine.c').read_text()
gate = source[source.index('int wine_nx_box64_before_instruction('):source.index('void CheckExec( x64emu_t *emu, uintptr_t pc )\n{')]
fixture = r'''
#include <stdint.h>
#include <assert.h>
#include <setjmp.h>
typedef int NTSTATUS;
enum { _CS, STATUS_NOT_SUPPORTED, STATUS_TIMEOUT, STATUS_ILLEGAL_INSTRUCTION,
       STATUS_ACCESS_VIOLATION, STATUS_SUCCESS = 0 };
typedef struct { struct { uint64_t q[1]; } ip; int segs[1]; } x64emu_t;
struct gates { uintptr_t syscall, unix_call; };
struct nx_engine { x64emu_t emu; int is32bits, dynarec; struct gates *gates;
                   uintptr_t completion; unsigned remaining, executed; };
static struct nx_engine e;
static unsigned char bytes[16];
static unsigned lookups, reads;
static jmp_buf failure;
static int amd64_stop_address(struct nx_engine *engine, uintptr_t pc) { lookups++; return pc==15; }
static int guest_address_valid(struct nx_engine *engine, uintptr_t p, unsigned len) { return p+len<=16; }
static int fetch_code_byte(struct nx_engine *engine,uintptr_t p,unsigned char *out) {
    reads++; *out=bytes[p]; return STATUS_SUCCESS;
}
static void stop_engine(x64emu_t *emu,int status) { longjmp(failure,status); }
static void stop_fault(x64emu_t *emu,uintptr_t p,int mode) { longjmp(failure,STATUS_ACCESS_VIOLATION); }
''' + gate + r'''
static int step(int pc) {
    int code=setjmp(failure);
    return code ? code : wine_nx_box64_before_instruction(&e.emu,pc);
}
int main(void) {
    e.emu.segs[0]=0x33; e.remaining=3;
    bytes[0]=0x90; bytes[1]=0xf3; bytes[2]=0x0f;
    assert(!step(0) && reads==1 && lookups==1);
    assert(!step(1) && reads==3 && lookups==2);
    assert(step(15)==1 && reads==3 && lookups==3);
    bytes[0]=0xc4;
    assert(step(0)==STATUS_NOT_SUPPORTED);
    bytes[15]=0x66;
    assert(step(14)==0);
    assert(step(0)==STATUS_TIMEOUT);
    e.remaining=1; bytes[14]=0x66;
    assert(step(14)==STATUS_ACCESS_VIOLATION && e.executed==3);
    assert(step(16)==STATUS_ACCESS_VIOLATION);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe=Path(tmp)/'gate'
    subprocess.run(['cc','-std=gnu11','-Werror','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   text=True,input=fixture,check=True)
    subprocess.run([exe],check=True)

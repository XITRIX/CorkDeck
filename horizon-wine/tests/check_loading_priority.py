"""Run the Switch 2 startup priority policy with a simulated clock and scheduler."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
start = source.index('static Handle loading_thread;')
fixture = r'''
#include <assert.h>
#include <stdint.h>
typedef unsigned int Handle, Result;
typedef int s32;
typedef uint64_t u64;
static u64 now = 1;
static int priority_now = 59, fail, writes;
#define R_FAILED(rc) ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)
#define log_line(...) ((void)0)
static u64 armGetSystemTick(void) { return now; }
static u64 armTicksToNs(u64 ticks) { return ticks * 1000000000ULL; }
static Result svcGetThreadPriority(s32 *out,Handle h) {
    assert(h==42); *out=priority_now; return 0;
}
static Result svcSetThreadPriority(Handle h,s32 value) {
    assert(h==42); writes++;
    if (fail) return 1;
    priority_now=value;
    return 0;
}
''' + source[start:source.index('#endif', start)] + r'''
int main(int argc, char **argv) {
    assert(argc==2);
    int mode=argv[1][0];
    update_loading_priority(0);
    loading_thread=42;
    update_loading_priority(0);
    now=12;
    update_loading_priority(mode=='e');
    assert(!writes);
    now=13;
    if (mode=='c') priority_now=57;
    fail=mode=='f';
    update_loading_priority(0);
    if (mode=='c'||mode=='e'||mode=='f') {
        assert(!loading_thread && writes==(mode=='f') && priority_now==(mode=='c'?57:59));
        return 0;
    }
    assert(priority_now==58 && writes==1);
    now=360;
    update_loading_priority(0);
    assert(writes==1);
    now+=(mode=='t');
    if (mode=='r') {
        fail=1;
        update_loading_priority(1);
        assert(loading_thread && priority_now==58);
        fail=0;
    }
    update_loading_priority(mode!='t');
    assert(!loading_thread && priority_now==59 && writes==2+(mode=='r'));
}
'''
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / 'loading'
    subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    for mode in ('early', 'changed', 'failure', 'present', 'timeout', 'retry'):
        subprocess.run([exe,mode],check=True)

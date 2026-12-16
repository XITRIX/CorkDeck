"""Exercise the actual server_wait scheduling decision with controlled selects."""
from pathlib import Path
import tempfile
import subprocess

source=(Path(__file__).resolve().parents[2]/'dlls/ntdll/unix/server.c').read_text()
i=source.index('unsigned int server_wait( const union select_op')
body=source[i:source.index('\n}',i)+2]
fixture=r'''
#include <stddef.h>
#include <assert.h>
#include <stdint.h>
#define __SWITCH2__ 1
#define TIMEOUT_INFINITE INT64_MAX
#define STATUS_TIMEOUT 0x102
#define STATUS_USER_APC 0xc0
typedef unsigned UINT, data_size_t;
typedef long long timeout_t;
typedef struct { long long QuadPart; } LARGE_INTEGER;
union select_op { int dummy; };
struct user_apc { int dummy; };
static unsigned nx_wait_sleeps,nx_wait_skipped,yields,park,result;
static void NtQueryPerformanceCounter(LARGE_INTEGER *t, void *p) { t->QuadPart=20; }
static unsigned server_select(const union select_op *op, unsigned size, unsigned flags,
                              timeout_t deadline, void *p, struct user_apc *a) {
    nx_wait_sleeps+=park;
    return result;
}
static void NtYieldExecution(void) { yields++; }
static unsigned invoke_user_apc(void *p, struct user_apc *a,unsigned r) { return r; }
'''
tests=r'''
int main(void) {
    LARGE_INTEGER t={0};
    result=STATUS_TIMEOUT;
    assert(server_wait(NULL,0,0,&t)==result && yields==1);
    t.QuadPart=-10000;
    assert(server_wait(NULL,0,0,&t)==result && yields==2);
    park=1;
    assert(server_wait(NULL,0,0,&t)==result && yields==2 && nx_wait_skipped==1);
    t.QuadPart=10000;
    assert(server_wait(NULL,0,0,&t)==result && yields==2 && nx_wait_skipped==2);
    result=STATUS_USER_APC;
    assert(server_wait(NULL,0,0,&t)==result && yields==2 && nx_wait_skipped==2);
    result=0;
    assert(!server_wait(NULL,0,0,NULL) && yields==2 && nx_wait_skipped==2);
}
'''
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'yield'
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   input=fixture+body+tests,text=True,check=True)
    subprocess.run([exe],check=True)
print('Poll, unqueued timeout, parked timeout, APC and normal wake passed')

"""Check the managed runtime environment and generic JIT worker sampling."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / 'source'
runtime = (root / 'runtime.c').read_text()
profile = (root / 'thread_profile.c').read_text()


def function(text, name):
    begin = text.index(name)
    return text[begin:text.index('\n}', begin)+2]


fixture = r'''
#include <assert.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>
#include <pthread.h>
#define NX_PROF_MAX_THREADS 2
#define NX_PROF_TARGETS 4
typedef unsigned Handle;
static atomic_int hot_active;
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_thread { Handle handle; unsigned tid; char kind; unsigned teb; }
    registry[NX_PROF_MAX_THREADS] = {{8,60,'w',42},{9,0,'c',0}}, targets[NX_PROF_TARGETS];
static unsigned hot_prev[NX_PROF_TARGETS] = {5,6,7,8};
static struct { Handle handle; } nx_game = {4};
static Handle self = 8;
static Handle threadGetCurHandle(void) { return self; }
''' + function(profile, 'void nx_hot_watch_current_worker(') + r'''
static void check_worker(void)
{
    for (unsigned i=0;i<4;i++) targets[i].handle = i+1;
    nx_hot_watch_current_worker();
    assert(targets[2].handle==3);
    atomic_store(&hot_active,1);
    for (self=9;self<=10;self++) nx_hot_watch_current_worker();
    assert(targets[2].handle==3);
    self=8;
    pthread_mutex_lock(&registry_mutex);
    nx_hot_watch_current_worker();
    pthread_mutex_unlock(&registry_mutex);
    pthread_mutex_lock(&profile_mutex);
    nx_hot_watch_current_worker();
    pthread_mutex_unlock(&profile_mutex);
    assert(targets[2].handle==3);
    nx_hot_watch_current_worker();
    assert(targets[2].handle==8 && targets[2].tid==60 && targets[2].teb==42 && !hot_prev[2]);
    assert(targets[3].handle==4 && hot_prev[3]==8);
    targets[0].handle=0;
    hot_prev[2]=9;
    nx_hot_watch_current_worker();
    assert(!targets[0].handle && hot_prev[2]==9);
    targets[2].handle=3;
    nx_hot_watch_current_worker();
    assert(targets[0].handle==8 && !hot_prev[0] && targets[2].handle==3);
}
''' + function(runtime, 'static size_t managed_environment(') + r'''
int main(void)
{
    char buffer[256] = {0};
    const char expected[] = "WINE_NX_FEX_MANAGED_X86=1\0MONO_GC_PARAMS=major=marksweep,nursery-size=16m\0MONO_GC_DEBUG=no-managed-allocator\0MONO_THREADS_SUSPEND=coop\0"
                            "MONO_LOG_LEVEL=debug\0MONO_LOG_MASK=gc";
    const char quiet[] = "WINE_NX_FEX_MANAGED_X86=1\0MONO_GC_PARAMS=major=marksweep,nursery-size=16m\0MONO_GC_DEBUG=no-managed-allocator\0MONO_THREADS_SUSPEND=coop";
    check_worker();
    assert(!managed_environment(1, buffer, sizeof(expected)-1) && !buffer[0]);
    assert(managed_environment(1, buffer, sizeof(expected)) == sizeof(expected));
    assert(!memcmp(buffer, expected, sizeof(expected)));
    memset(buffer, 0, sizeof(buffer));
    assert(!managed_environment(0, buffer, sizeof(quiet)-1) && !buffer[0]);
    assert(managed_environment(0, buffer, sizeof(quiet)) == sizeof(quiet));
    assert(!memcmp(buffer, quiet, sizeof(quiet)) && !buffer[sizeof(quiet)]);

}
'''
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['cc','-std=c11','-pthread','-Wall','-Werror','-fsanitize=address,undefined','-x','c','-','-o','test'],
                   cwd=tmp, input=fixture, text=True, check=True)
    subprocess.run(['./test'], cwd=tmp, check=True)
print('Managed environment bounds, optional logging and JIT worker sampling passed')

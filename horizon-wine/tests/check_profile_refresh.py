"""Reproduce a worker leaving after the CPU snapshot but before target refresh."""
from pathlib import Path
import tempfile, subprocess

source = (Path(__file__).resolve().parents[1]/'source/thread_profile.c').read_text()
start = source.index('    /* A worker can retire between')
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <string.h>
#define NX_PROF_MAX_THREADS 5
#define NX_PROF_TARGETS 2
#define NX_PROF_MIN_PERMILLE 1
#define __SWITCH2__ 1
struct row { unsigned handle, tid, teb, kind, permille; };
static struct row registry[5], targets[2];
static unsigned hot_prev[2]={42,77};
static pthread_mutex_t registry_mutex=PTHREAD_MUTEX_INITIALIZER,profile_mutex=PTHREAD_MUTEX_INITIALIZER;
static void refresh(const struct row *rows, unsigned count) {
    unsigned i,j,k;
    pthread_mutex_lock(&profile_mutex);
''' + source[start:source.index('\n}',start)] + r'''
}
int main(void) {
    struct row rows[]={{1,4,50,'w',90},{2,8,51,'w',80},{3,12,52,'w',70},{4,16,53,'w',60}};
    registry[1]=rows[1]; registry[1].tid=20;
    registry[2]=rows[2]; registry[3]=rows[3];
    refresh(rows,4);
    assert(targets[0].handle==3 && targets[1].handle==4);
    assert(!hot_prev[0] && !hot_prev[1]);
    registry[2].handle=0;
    refresh(rows,4);
    assert(targets[0].handle==4 && !targets[1].handle);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-pthread','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)

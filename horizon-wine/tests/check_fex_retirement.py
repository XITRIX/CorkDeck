"""Race the actual Horizon suspend signal against WoW64 and EC CPU teardown."""
from pathlib import Path
import tempfile
import subprocess

root = Path(__file__).resolve().parents[2]
src = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def function(signature):
    start = src.index(signature)
    return src[start:src.index('\n}', start) + 2]


fixture = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <sched.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
struct horizon_server_object { struct { uintptr_t teb; } thread; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static TEB teb;
static struct thread_data { TEB *teb; } data = {&teb};
static struct thread_data *get_thread_data(void) { return &data; }
static struct horizon_server_object object;
static atomic_uint rings;
static atomic_bool done;
""" + function('static void horizon_server_set_suspend_doorbell_locked(') + '\n' + function(
    'NTSTATUS horizon_retire_fex_area(') + r"""
static void *signal_worker(void *arg)
{
    while (!atomic_load(&done)) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        horizon_server_set_suspend_doorbell_locked(&object, 1);
        atomic_fetch_add(&rings, 1);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    }
    return NULL;
}
int main(void)
{
    pthread_t peer;
    object.thread.teb = (uintptr_t)&teb;
    assert(!pthread_create(&peer, NULL, signal_worker, NULL));
    for (unsigned i=0; i<512; ++i) {
        CHPE_V2_CPU_AREA_INFO *area = calloc(1,sizeof(*area));
        ULONG *bell = calloc(1,sizeof(*bell));
        BOOL wow = i & 1;
        area->ContextAmd64 = wow ? NULL : (void *)&area->EmulatorDataInline;
        area->SuspendDoorbell = bell;
        pthread_mutex_lock(&horizon_server_objects_mutex);
        teb.ChpeV2CpuAreaInfo = area;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(horizon_retire_fex_area(0,wow) == STATUS_INVALID_PARAMETER);
        assert(horizon_retire_fex_area((ULONG_PTR)area,!wow) == STATUS_INVALID_PARAMETER);
        while (!__atomic_load_n(bell,__ATOMIC_ACQUIRE)) sched_yield();
        assert(!horizon_retire_fex_area((ULONG_PTR)area,wow));
        assert(teb.ChpeV2CpuAreaInfo == (wow ? NULL : area));
        assert(!area->SuspendDoorbell);
        free(bell);
        if (wow) free(area);
        unsigned before=atomic_load(&rings);
        while (before == atomic_load(&rings)) sched_yield();
        if (!wow) {
            pthread_mutex_lock(&horizon_server_objects_mutex);
            teb.ChpeV2CpuAreaInfo=NULL;
            pthread_mutex_unlock(&horizon_server_objects_mutex);
            free(area);
        }
    }
    atomic_store(&done,1);
    assert(!pthread_join(peer,NULL));
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'retire'
    subprocess.run(['cc','-std=gnu11','-D__WINESRC__','-D_WIN64','-I'+str(root/'include'),
                    '-pthread','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   text=True,input=fixture,check=True)
    subprocess.run([exe],check=True,timeout=15)
print("512 concurrent WoW64/EC doorbell retirements and mismatched-owner rejection passed")

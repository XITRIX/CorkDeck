"""Check Wine's timeline expansion for mixed binary and keyed submissions."""
from pathlib import Path
import tempfile
import subprocess
source = (Path(__file__).resolve().parents[2]/'dlls/win32u/vulkan.c').read_text()
a = source.index('static uint64_t *append_timeline_values(')
b = source.index('static VkResult win32u_vkQueueSubmit(',a)
submit = source[b:source.index('static VkResult queue_submit(',b)]
for kind in ('wait','signal'):
    assert f'append_timeline_values( &pool, submit->{kind}SemaphoreCount - {kind}_count' in submit
assert submit.rindex('res = VK_ERROR_OUT_OF_HOST_MEMORY;') < submit.index('if (wait_count)')
assert submit.rindex('res = VK_ERROR_OUT_OF_HOST_MEMORY;') > submit.index('release_keyed_mutexes(')
fixture = r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
typedef struct { uint64_t value; } VkSemaphoreSubmitInfo;
struct mempool { int fail; };
static void *mem_alloc(struct mempool *p,size_t n) { return p->fail ? NULL : malloc(n); }
''' + source[a:b] + r'''
int main(void) {
    struct mempool pool = {0};
    VkSemaphoreSubmitInfo extra[] = {{42},{91}};
    uint64_t initial[] = {7,21};
    for (unsigned original=0; original<=2; original++)
        for (unsigned count=1; count<=2; count++)
            for (unsigned valid=0; valid<=original; valid++) {
                uint64_t *v=append_timeline_values(&pool,original,valid?initial:NULL,valid,extra,count);
                assert(v);
                for(unsigned i=0;i<original;i++) assert(v[i]==(i<valid?initial[i]:0));
                for(unsigned i=0;i<count;i++) assert(v[original+i]==extra[i].value);
                free(v);
            }
    assert(!append_timeline_values(&pool,UINT32_MAX,NULL,0,extra,1));
    assert(!append_timeline_values(&pool,1,initial,2,extra,1));
    pool.fail=1;
    assert(!append_timeline_values(&pool,1,initial,1,extra,1));
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'test'
    subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)

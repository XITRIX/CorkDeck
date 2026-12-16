"""Run Switch 2's scaled submit path with a failed driver submission."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2]/'dlls/win32u/vulkan.c').read_text()
start = source.index('static VkResult win32u_vkQueuePresentKHR(')
present = source[start:source.index('static LARGE_INTEGER *get_nt_timeout(',start)]
assert present.index('if (!swapchain->fshack_dpi) continue;') < present.index('hack = &swapchain->fs_hack_images')
assert present.index('hack->cmd_queue_idx = family;') < present.index('record_compute_cmd(')
start = present.index('VkResult submit_result =')
end = present.index('#elif defined(__SWITCH__)',start)
fixture = r'''
#include <assert.h>
typedef int VkResult;
#define VK_SUCCESS 0
#define VK_NULL_HANDLE 0
#define nx_vk_trace(...) ((void)0)
static int submits, presents, status;
static int submit(int q, int count, int *info, int fence) {
    assert(q==17 && count==1 && *info==12 && fence==0);
    ++submits;
    return status;
}
static int run(void) {
    struct { int (*p_vkQueueSubmit)(int,int,int*,int); } d={submit}, *device=&d;
    struct { struct { int queue; } host; } q={{17}}, *queue=&q;
    int submit_info=12, res=-1;
''' + present[start:end] + r'''
    ++presents;
    return 0;
failed:
    return res;
}
int main(void) {
    status=-4;
    assert(run()==-4 && submits==1 && presents==0);
    status=-2;
    assert(run()==-2 && submits==2 && presents==0);
    status=0;
    assert(run()==0 && submits==3 && presents==1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = str(Path(tmp)/'present')
    subprocess.run(['cc','-std=c11','-Wall','-Werror','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)

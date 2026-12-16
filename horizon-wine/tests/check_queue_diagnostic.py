"""Validate the one-shot VKD3D selection and the OunceVK receiver record."""
from pathlib import Path
import tempfile
import runpy
import subprocess
root = Path(__file__).resolve().parents[1]
src = (root/'source/diagnostics/crash_recorder.c').read_text()
runtime = (root/'source/runtime.c').read_text()
a=src.index('struct nx_driver_stats {')
b=src.index('#endif',a)
c=runtime.index('        if (!strcmp( entry, "VKD3D_CONFIG=single_queue" ))')
d=runtime.index('        if (!strcmp( entry, "WINE_NX_MF_SYSTEM_MEMORY=2" ))', c)
fixture=r'''
#include <stdio.h>
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <ouncevk/profile.h>
static uint64_t start=0;
#define armGetSystemTick() 1000000000ULL
#define armTicksToNs(t) (t)
#define RUNTIME_DIR "."
#define LAUNCHER_D3D_DXVK_VKD3D 2
#define log_line(...) ((void)0)
static int ready;
bool ouncevk_profile_read(struct ouncevk_profile *p,bool reset) {
    assert(!reset);
    *p=(struct ouncevk_profile){.execs=123,.exec_bytes=0x100000001ULL,.peak_inflight_submissions=12};
    return ready;
}
''' + src[a:b] + r'''
static int launch(int runtime_d3d, const char *vkd3d_path) {
    const char *entry="VKD3D_CONFIG=single_queue";
    do {
''' + runtime[c:d] + r'''
    return 1;
    } while(0);
    return 0;
}
int main(void) {
    char line[384];
    sample_driver(1);
    assert(!driver_line(line,sizeof(line)));
    ready=1;
    sample_driver(1879);
    assert(driver_line(line,sizeof(line)));
    puts(line);
    assert(!driver_line(line,sizeof(line)));
    assert(!launch(2,"active"));
    FILE *f=fopen("vkd3d-single-queue-once.flag","w"); assert(f); fclose(f);
    assert(!launch(1,"active") && !launch(2,""));
    assert(launch(2,"active") && !launch(2,"active"));
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = str(Path(tmp)/'test')
    subprocess.run(['cc','-I/opt/devkitpro/portlibs/switch2/include','-std=c11','-Wall','-Werror',
                    '-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    row=subprocess.check_output([exe],cwd=tmp).strip()
    assert runpy.run_path(str(root/'tools/crash_receiver.py'))['GPU'].fullmatch(row)
    assert b'bytes=4294967297' in row and b'peak=12' in row
    print(row.decode())

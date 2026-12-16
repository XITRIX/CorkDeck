"""Exercise the launcher's actual sampler decision with and without the packaged symbols."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
runtime = (root / 'source/runtime.c').read_text()
start = runtime.index('log_line( "[INIT] virtual memory ready" );') + len('log_line( "[INIT] virtual memory ready" );')
end = runtime.index('startup_checkpoint( "Creating the Wine server process"', start)
assert runtime.count('wine_nx_profile_start();') == 1
fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#define __SWITCH2__ 1
#define NX_HOT_SYMBOLS "hot50.bin"
static int starts;
void wine_nx_profile_start(void) { starts++; }
static void launch(int runtime_profile)
{
''' + runtime[start:end] + r'''
}
int main(void)
{
    launch(0);
    assert(starts == 0);
    launch(1);
    assert(starts == 1);
    FILE *f = fopen(NX_HOT_SYMBOLS, "wb");
    assert(f && !fclose(f));
    launch(0);
    assert(starts == 1);
    launch(1);
    assert(starts == 2);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', 'test'],
                   cwd=tmp, input=fixture, text=True, check=True)
    subprocess.run(['./test'], cwd=tmp, check=True)
print('Sampler startup respects the resolved setting with and without hot50.bin')

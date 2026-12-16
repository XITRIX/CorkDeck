"""Exercise both CPU termination callbacks without a suspendable peer on Horizon."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
fex = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
wow = (root.parent / 'dlls/wow64/process.c').read_text().split('wow64_NtTerminateProcess( UINT *args )', 1)[1]
assert wow.index('pBTCpuProcessTerm( handle, FALSE') < wow.index('status = NtTerminateProcess(')
host = (root.parent / 'dlls/ntdll/unix/process.c').read_text()
assert 'if (handle == GetCurrentProcess() || handle == NULL)' in host
assert 'wine_nx_leave_process( "the program terminated itself" )' in host

for arch, name in [('WOW64', 'BTCpuProcessTerm'), ('ARM64EC', 'ProcessTerm')]:
    src = (fex / 'Source/Windows' / arch / 'Module.cpp').read_text()
    start = src.index('static void SuspendAllThreads() {')
    callback = src.index('void ' + name + '(', start)
    functions = src[start:src.index('\n}', callback) + 2]
    assert 'RtlWow64SuspendThread(' in functions and 'NtGetContextThread(' in functions
    # Deliberately provide no thread, context or timer APIs. Any dependence on
    # the Linux SIGQUIT preparation loop in this build must fail compilation.
    fixture = '''
#define FEX_HORIZON
using HANDLE = void*;
using BOOL = int;
using ULONG = unsigned;
using NTSTATUS = int;
''' + functions + '''
int main() {
    for (int i = 0; i < 10; ++i) {
        CALLBACK(nullptr, false, 0);
        CALLBACK(nullptr, true, 0xc00000bb);
    }
}
'''.replace('CALLBACK', name)
    with tempfile.TemporaryDirectory() as work:
        subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', 'test'],
                       input=fixture, text=True, cwd=work, check=True)
        subprocess.run(['./test'], cwd=work, timeout=3, check=True)
    print(arch, 'termination can reach the Horizon shutdown path')

"""Run the FEX startup environment reader against a mock Wine process."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
misc = (src / "Source/Windows/Common/CRT/Misc.cpp").read_text()
reader = misc[misc.index("bool InitHorizonEnvironment()"):].split("#else", 1)[0]
fixture = r"""
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cstdint>
using DWORD = uint32_t;
struct Params { const wchar_t* Environment; size_t EnvironmentSize; } params;
struct Peb { Params* ProcessParameters; } peb {&params};
Peb* GetCurrentPEB() { return &peb; }
static char* Env;
static char** EnvArray;
static int fail, live;
namespace FEX::Windows::HorizonHeap {
void* Allocate(size_t n) { if (fail == 1) return nullptr; ++live; return malloc(n); }
void* Calloc(size_t n, size_t s) { if (fail == 2) return nullptr; ++live; return calloc(n,s); }
void Free(void* p) { --live; free(p); }
}
int RtlUnicodeToMultiByteN(char* dst, DWORD cap, DWORD* written, const wchar_t* src, DWORD bytes) {
    if (fail == 3) return -1;
    *written = bytes / sizeof(wchar_t);
    assert(*written <= cap);
    for (DWORD i=0; i<*written; ++i) dst[i] = char(src[i]);
    return 0;
}
"""
cases = r"""
int main() {
    assert(InitHorizonEnvironment() && !*Env && !*EnvArray);
    const wchar_t vars[] = L"A=B\0C=\0";
    params.Environment = vars;
    for (size_t i=1; i<sizeof(vars); ++i) {
        params.EnvironmentSize = i;
        assert(!InitHorizonEnvironment() && !live && !*EnvArray);
    }
    params.EnvironmentSize = sizeof(vars);
    for (fail=3; fail; --fail)
        assert(!InitHorizonEnvironment() && !live && !*EnvArray);
    assert(InitHorizonEnvironment() && live == 2);
    assert(!strcmp(EnvArray[0],"A=B") && !strcmp(EnvArray[1],"C=") && !EnvArray[2]);
    FEX::Windows::HorizonHeap::Free(EnvArray);
    FEX::Windows::HorizonHeap::Free(Env);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "env.cpp"
    path.write_text(fixture + reader + cases)
    subprocess.run(["c++", "-std=c++17", "-fshort-wchar", "-Wall", "-Werror",
                    str(path), "-o", str(path.with_suffix(""))], check=True)
    subprocess.run([str(path.with_suffix(""))], check=True)
print("FEX environment snapshot, truncation and allocation/conversion failures passed")

"""Run FEX's Win32 synchronization wrappers against deterministic NT results."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
sync = (src / "Source/Windows/Common/WinAPI/Sync.cpp").read_text()


def body(signature):
    start = sync.index(signature)
    return sync[start:sync.index("\n}", start) + 2]


fixture = r"""
#include <cassert>
#include <cstdint>
#include <cstddef>
#define DLLEXPORT_FUNC(ret,name,args) ret name args
using NTSTATUS=int32_t;
using DWORD=uint32_t;
using WINBOOL=int;
using HANDLE=void*;
using PCONDITION_VARIABLE=void*;
using PSRWLOCK=void*;
using ULONG=uint32_t;
using ULONGLONG=uint64_t;
using SIZE_T=size_t;
struct LARGE_INTEGER { int64_t QuadPart; };
struct THREAD_BASIC_INFORMATION { struct { HANDLE UniqueThread; } ClientId; };
constexpr DWORD INFINITE=~0u, WAIT_FAILED=~0u, ERROR_TIMEOUT=1460;
constexpr int STATUS_TIMEOUT=258, STATUS_SUCCESS=0, FALSE=0, ThreadBasicInformation=0;
NTSTATUS result;
DWORD error;
int64_t delay;
bool alert;
void SetLastError(DWORD e) { error=e; }
DWORD RtlNtStatusToDosError(NTSTATUS) { return 6; }
bool WinAPIReturn(NTSTATUS s) { if(s) SetLastError(6); return s==0; }
NTSTATUS NtWaitForSingleObject(HANDLE, bool a, LARGE_INTEGER* t) {
    alert=a; delay=t?t->QuadPart:1; return result;
}
NTSTATUS RtlWaitOnAddress(void*,void*,SIZE_T,LARGE_INTEGER* t) {
    return NtWaitForSingleObject(nullptr,false,t);
}
NTSTATUS RtlSleepConditionVariableSRW(void*,void*,LARGE_INTEGER* t,ULONG) {
    return NtWaitForSingleObject(nullptr,false,t);
}
NTSTATUS NtQueryInformationThread(HANDLE,int,THREAD_BASIC_INFORMATION* i,SIZE_T,void*) {
    i->ClientId.UniqueThread=(HANDLE)42; return result;
}
NTSTATUS NtYieldExecution() { return result; }
"""
for signature in ("static WINBOOL WaitSucceeded", "WINBOOL WaitOnAddress",
                  "DLLEXPORT_FUNC(WINBOOL, SleepConditionVariableSRW",
                  "DLLEXPORT_FUNC(DWORD, WaitForSingleObjectEx",
                  "DLLEXPORT_FUNC(DWORD, GetThreadId", "DLLEXPORT_FUNC(WINBOOL, SwitchToThread"):
    fixture += body(signature) + "\n"
fixture += r"""
int main() {
    assert(SwitchToThread() && GetThreadId(nullptr)==42);
    assert(SleepConditionVariableSRW(nullptr,nullptr,INFINITE,0) && delay==1);
    assert(WaitOnAddress(nullptr,nullptr,4,50) && delay==-500000);
    assert(WaitForSingleObjectEx(nullptr,0,false)==0 && delay==0 && !alert);
    result=STATUS_TIMEOUT;
    assert(!SleepConditionVariableSRW(nullptr,nullptr,2,0) && error==ERROR_TIMEOUT);
    error=0;
    assert(!WaitOnAddress(nullptr,nullptr,4,0) && error==ERROR_TIMEOUT);
    assert(WaitForSingleObjectEx(nullptr,7,false)==258 && delay==-70000);
    result=192;
    assert(WaitForSingleObjectEx(nullptr,INFINITE,true)==192 && alert && delay==1);
    result=-1;
    assert(WaitForSingleObjectEx(nullptr,0,false)==WAIT_FAILED && error==6);
    assert(!GetThreadId(nullptr) && !SwitchToThread());
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "sync"
    subprocess.run(["c++", "-std=c++17", "-x", "c++", "-", "-o", exe],
                   input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
print("FEX synchronization wrappers passed")

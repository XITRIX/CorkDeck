"""Run the actual CorkDeck FEX notification scopes against a controlled suspend."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
wow = (src / "Source/Windows/WOW64/Module.cpp").read_text()


def section(start, end):
    pos = wow.index(start)
    return wow[pos:wow.index(end, pos)]


fixture = r"""
#include <cassert>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
struct Frontend { bool InPreCompile{}, InNotification{}; unsigned NotificationDepth{}; };
struct State { Frontend *FrontendPtr; };
struct CHPE_V2_CPU_AREA_INFO { int InSimulation; unsigned *SuspendDoorbell; };
struct TLS {
    State *state;
    CHPE_V2_CPU_AREA_INFO *area;
    State *ThreadState() const { return state; }
    CHPE_V2_CPU_AREA_INFO *CpuArea() const { return area; }
};
thread_local TLS tls{};
TLS GetTLS() { return tls; }
Frontend *GetFrontendThreadData(State *s) { return s->FrontendPtr; }
struct CONTEXT {};
struct LARGE_INTEGER { int64_t QuadPart; };
constexpr int FALSE=0;
std::atomic<bool> serviced{}, held{};
unsigned restores;
void RtlCaptureContext(CONTEXT*) {}
void NtContinue(CONTEXT*, int) {
    assert(!tls.area->InSimulation && !tls.state->FrontendPtr->NotificationDepth);
    *tls.area->SuspendDoorbell=0;
    serviced=true;
}
void NtDelayExecution(int, LARGE_INTEGER*) {
    assert(!tls.area->InSimulation);
    std::this_thread::yield();
}
""" + section("class ThreadCreationLock {", "// Map of TIDs") + """
namespace Context {
void LoadStateFromWowContext(State*) { ++restores; }
""" + section("enum class NeedStateSave", "void LoadStateFromWowContext") + "}\n" + section(
    "void ThreadCreationLock::lock()", "namespace Exception") + r"""
int main() {
    using namespace Context;
    auto enter=[] { LockJITContext(NeedStateSave::False); };
    enter(); UnlockJITContext(); // early callbacks
    Frontend front;
    State state{&front};
    unsigned pending=0;
    CHPE_V2_CPU_AREA_INFO area{0,&pending};
    tls={&state,&area};
    LockJITContext();
    enter(); UnlockJITContext();
    assert(area.InSimulation && !front.InNotification && restores==1);
    front.InPreCompile=true;
    enter(); UnlockJITContext();
    assert(area.InSimulation && !front.NotificationDepth);
    front.InPreCompile=false;
    UnlockJITContext();
    enter(); enter();
    ThreadCreationMutex.lock();
    ThreadCreationMutex.lock();
    ThreadCreationMutex.unlock();
    ThreadCreationMutex.unlock();
    UnlockJITContext();
    assert(front.NotificationDepth==1 && area.InSimulation);
    UnlockJITContext();
    assert(!area.InSimulation && !front.InNotification);
    std::thread suspender([] {
        std::scoped_lock lock(ThreadCreationMutex);
        held=true;
        while (!serviced) std::this_thread::yield();
    });
    while (!held) std::this_thread::yield();
    pending=1;
    enter();
    {
        std::scoped_lock lock(ThreadCreationMutex);
        assert(serviced && area.InSimulation && front.NotificationDepth==1);
    }
    UnlockJITContext();
    suspender.join();
    assert(!pending && !area.InSimulation && !front.NotificationDepth && restores==1);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'notification'
    subprocess.run(['c++', '-std=c++20', '-pthread', '-fsanitize=address,undefined',
                    '-x', 'c++', '-', '-o', exe], input=fixture, text=True, check=True)
    subprocess.run([exe], check=True, timeout=10)
print("WoW64 nested notifications, precompile ownership and contended suspend passed")

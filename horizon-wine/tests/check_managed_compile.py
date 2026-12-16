"""Race the WoW64 allocation callback against two FEX cold lookups."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
core = (src / "FEXCore/Source/Interface/Core/Core.cpp").read_text()
wow = (src / "Source/Windows/WOW64/Module.cpp").read_text()


def guard(name):
    start = core.index('uintptr_t ContextImpl::' + name + '(')
    start = core.index('#ifdef FEX_NX_GUEST_IMAGE\n  std::unique_lock', start)
    return core[start:core.index('  Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry', start)]


mutex = wow[wow.index('std::recursive_mutex& HorizonGuestMemoryMutex()'):]
mutex = mutex[:mutex.index('\n}')+2]
alloc = wow[wow.index('void BTCpuNotifyMemoryAlloc('):wow.index('void BTCpuNotifyMemoryProtect(')]
lookup = (src / "FEXCore/Source/Interface/Core/LookupCache.h").read_text()
shared = lookup[lookup.index('        auto Entry = Shared->FindBlock(Address, lk);'):]
shared = shared[:shared.index('\n      }')]
# On the host, observe the instruction barrier independently of the lock.
shared = shared.replace('defined(__aarch64__)', '1').replace(
    '__asm__ volatile("isb" ::: "memory");', 'synchronized = true;')
fixture = r'''
#include <atomic>
#include <cassert>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <cstdint>
#define FEX_NX_GUEST_IMAGE 1
#include "guest_image.h"
using ULONG = unsigned;
using SIZE_T = size_t;
using BOOL = int;
enum { MEM_RESET = 1, MEM_RESET_UNDO = 2, MEM_RESERVE = 4, MEM_COMMIT = 8,
       STATUS_SUCCESS = 0, PAGE_EXECUTE_READWRITE = 64 };
struct : std::recursive_mutex { std::recursive_mutex& NativeMutex() { return *this; } } ThreadCreationMutex;
namespace Context { enum class NeedStateSave { False }; void LockJITContext(NeedStateSave) {} void UnlockJITContext() {} }
std::shared_mutex CodeInvalidationMutex;
std::atomic<unsigned> waiting, emitted, reused, reserved;
uintptr_t published;
bool updated;
void BootStep(unsigned stage) {
    if (stage == 0x9a4aa00f) ++reused;
    else { assert(stage == 0x9a4aa010); ++reserved; }
}
''' + mutex.replace("return ThreadCreationMutex.NativeMutex();", "++waiting; return ThreadCreationMutex.NativeMutex();") + r'''
template<template<typename> class Lock>
auto GuardSignalDeferringSection(std::shared_mutex& mutex, void*) {
    return Lock<std::shared_mutex>{mutex};
}
struct Tracker {
    void HandleMemoryProtectionNotification(uint64_t, uint64_t, ULONG) {
        // This would deadlock if a waiting compiler kept its shared lock.
        std::unique_lock lock(CodeInvalidationMutex);
        updated = true;
    }
} tracker, *InvalidationTracker=&tracker;
''' + alloc + r'''
struct State {
    State* LookupCache = this;
    struct Block { uintptr_t HostCode; } block;
    bool synchronized = false;
    Block* FindBlock(uint64_t, int) {
        block.HostCode = published;
        return published ? &block : nullptr;
    }
    void CacheBlockMapping(uint64_t, Block&, bool, int) { assert(synchronized); }
    uintptr_t FindBlock(State* Shared, uint64_t Address) {
        const int lk=0;
        uintptr_t HostPtr=0;
        synchronized=false;
''' + shared + r'''
        assert(synchronized == (HostPtr != 0));
        return HostPtr;
    }
};
uintptr_t compile() {
    State t, *Thread=&t;
    constexpr uint64_t GuestRIP=0x1a4aa030;
''' + guard('CompileBlock') + r'''
    assert(updated);
    ++emitted;
    return published=0x40001234;
}
void step() {
    State t, *Thread=&t;
''' + guard('CompileSingleStep') + r'''
    assert(updated);
}
static void race(bool managed) {
    nx_managed_x86=managed;
    published=0;
    updated=false;
    waiting=emitted=reused=reserved=0;
    auto notify = [](bool after, unsigned status) {
        BTCpuNotifyMemoryAlloc(reinterpret_cast<void*>(0x1a4aa000),4096,
            MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE,after,status);
    };
    notify(false,0);
    notify(true,1);
    assert(!updated && !reserved);
    notify(false,0);
    auto worker=[] { assert(compile()==0x40001234); };
    std::thread a(worker), b(worker), c(step);
    while (waiting<3) std::this_thread::yield();
    assert(!emitted);
    notify(true,0);
    a.join(); b.join(); c.join();
    assert(emitted==1 && reused==1 && reserved==unsigned(managed));
    worker();
    assert(waiting==3 && emitted==1);
}
int main() {
    race(true);
    race(false);
}
'''
with tempfile.TemporaryDirectory() as d:
    for sanitizer in ('address,undefined', 'thread'):
        subprocess.run(['c++', '-std=c++17', '-pthread', '-fsanitize=' + sanitizer,
                        '-I', str(root / 'fex'), '-x', 'c++', '-', '-o', 'check'],
                       cwd=d, input=fixture, text=True, check=True)
        subprocess.run(['./check'], cwd=d, check=True, timeout=15)
print('WoW64 allocation ordering, competing translations, stepping and cache hits passed')

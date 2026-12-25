"""Run FEX's actual protection updates and range queries with the host allocator."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
tracker = (src / "Source/Windows/Common/InvalidationTracker.cpp").read_text()
intervals = (src / "FEXCore/include/FEXCore/Utils/IntervalList.h").read_text()
intervals = intervals.replace("#include <FEXCore/fextl/vector.h>", "#include <vector>\nnamespace fextl = std;").replace("#pragma once", "")
update = tracker[tracker.index("static bool ProtHasExec"):tracker.index("void InvalidationTracker::HandleProcessExecuteFlagsChange")]
query = tracker[tracker.index("FEXCore::HLE::ExecutableRangeInfo InvalidationTracker::QueryExecutableRange"):tracker.index("void InvalidationTracker::DetectMonoBackpatcherBlock")]
read_check = tracker[tracker.index("bool InvalidationTracker::NativeReadTouchesCode"):]
read_check = read_check[:read_check.index("\n}")+2]
mark = tracker[tracker.index("void InvalidationTracker::ReprotectRWXIntervals"):]
mark = mark[:mark.index("\n}")+2]
module = (src / "Source/Windows/WOW64/Module.cpp").read_text()
notify = module[module.index("void BTCpuNotifyMemoryWrite("):module.index("void BTCpuNotifyProcessExecuteFlagsChange(")]
fixture = r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#define FEX_NX_GUEST_IMAGE 1
nx_guest_image __wine_nx_guest_image_v1{};
bool nx_managed_x86=true;
using HANDLE=void*;
using BOOL=bool;
using NTSTATUS=int;
using SIZE_T=size_t;
constexpr int STATUS_SUCCESS=0, STATUS_PARTIAL_COPY=1;
namespace Context {
enum class NeedStateSave { False };
int depth;
void LockJITContext(NeedStateSave) { assert(!depth++); }
void UnlockJITContext() { assert(!--depth); }
}
std::mutex ThreadCreationMutex;
unsigned report;
void BootStep(unsigned step) { report=step; }
struct TLS { TLS *ThreadState() { return this; } };
TLS& GetTLS() { static TLS t; return t; }
using ULONG = unsigned;
enum : ULONG { PAGE_NOACCESS=1, PAGE_READONLY=2, PAGE_READWRITE=4, PAGE_WRITECOPY=8,
    PAGE_EXECUTE=16, PAGE_EXECUTE_READ=32, PAGE_EXECUTE_READWRITE=64, PAGE_EXECUTE_WRITECOPY=128 };
namespace FEXCore::Utils { constexpr uint64_t FEX_PAGE_SIZE=4096, FEX_PAGE_MASK=~4095ULL; }
namespace FEXCore::HLE { struct ExecutableRangeInfo { uint64_t Base,Size; bool Writable,WriteTracked; }; }
namespace LogMan::Msg { void DFmt(const char*,...) {} }
struct InvalidationTracker {
    bool DEPDisabled=true;
    std::shared_mutex IntervalsLock;
    FEXCore::IntervalList<uint64_t> XIntervals,RWXIntervals,DEPPromotedIntervals,TranslatedPages;
    void ReprotectRWXIntervals(uint64_t,uint64_t);
    void ProtectRWXIntervalsInternal(uint64_t,uint64_t,bool) {}
    void InvalidateIntervalInternal(uint64_t,uint64_t) {}
    void HandleMemoryProtectionNotification(uint64_t,uint64_t,ULONG);
    FEXCore::HLE::ExecutableRangeInfo QueryExecutableRange(uint64_t);
    bool NativeReadTouchesCode(uint64_t,uint64_t);
    unsigned prepared{}, invalidated{};
    void PrepareNativeWrite(uint64_t,uint64_t) { ++prepared; }
    void InvalidateAlignedInterval(uint64_t,uint64_t,bool) { ++invalidated; }
};
struct InvalidationTracker *InvalidationTracker;
'''
checks = r'''
int main() {
    struct InvalidationTracker t;
    InvalidationTracker=&t;
    /* A fixed PE32 image can run a worker out of a region that became
     * writable during startup. Query it through its backing address. */
    const nx_guest_image image{0x400000,0xdfa0000,0xb26000};
    const auto worker = nx_image_host(image,0x726ba9);
    assert(worker==0xe2c6ba9);
    t.HandleMemoryProtectionNotification(image.host,image.size,PAGE_EXECUTE_READ);
    t.HandleMemoryProtectionNotification(0xdfb4000,0x731000,PAGE_READWRITE);
    assert(t.QueryExecutableRange(worker).Writable);
    assert(!t.QueryExecutableRange(0xdfb3fff).Writable);
    assert(!t.QueryExecutableRange(0xe6e5000).Writable);
    t.HandleMemoryProtectionNotification(0xdfb4000,0x731000,PAGE_EXECUTE_READ);
    assert(!t.QueryExecutableRange(worker).Writable);
    t.HandleMemoryProtectionNotification(0x400000, 0x3000, PAGE_EXECUTE_READ);
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_READWRITE);
    assert(t.DEPPromotedIntervals.Query(0x401020).Enclosed);
    auto before=t.QueryExecutableRange(0x400999), after=t.QueryExecutableRange(0x402333);
    assert(!before.Writable && before.Base+before.Size==0x401000);
    assert(!after.Writable && after.Base>=0x402000);
    assert(t.QueryExecutableRange(0x401020).Writable);
    assert(!t.NativeReadTouchesCode(0x401020,4)); // DEP promotion alone is insufficient
    nx_managed_x86=false;
    assert(t.NativeReadTouchesCode(0x401020,4)); // Concurrent non-managed compiler
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_EXECUTE_READ);
    assert(!t.DEPPromotedIntervals.Query(0x401020).Enclosed);
    assert(!t.QueryExecutableRange(0x401020).Writable);
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_NOACCESS);
    assert(!t.QueryExecutableRange(0x401020).Size);
    t.DEPDisabled=false;
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_READWRITE);
    assert(!t.QueryExecutableRange(0x401020).Size);
    assert(!t.NativeReadTouchesCode(0x401000,4096));
    assert(t.NativeReadTouchesCode(0x401000,4097));
    assert(t.NativeReadTouchesCode(0x400fff,2));
    nx_managed_x86=true;
    assert(!t.NativeReadTouchesCode(0x401000,4097));
    t.ReprotectRWXIntervals(0x402000,4096);
    assert(t.NativeReadTouchesCode(0x401000,4097));
    assert(!t.NativeReadTouchesCode(0x403000,1));
    assert(t.NativeReadTouchesCode(UINT64_MAX-8,32));
    __wine_nx_guest_image_v1=image;
    assert(t.NativeReadTouchesCode(0x401000,4096));
    __wine_nx_guest_image_v1={};
    BTCpuNotifyReadFile(nullptr,nullptr,0,true,0);
    BTCpuNotifyReadFile(nullptr,nullptr,0,false,0);
    BTCpuNotifyMemoryWrite(nullptr,0,true,0);
    BTCpuNotifyMemoryWrite((void*)(UINT64_MAX-1),3,true,0);
    BTCpuNotifyMemoryWrite((void*)0x401000,8,false,0);
    BTCpuNotifyMemoryWrite((void*)0x401000,8,true,-1);
    assert(t.prepared==1 && t.invalidated==0 && !Context::depth);
    BTCpuNotifyMemoryWrite((void*)0x401000,8,true,STATUS_PARTIAL_COPY);
    BTCpuNotifyMemoryWrite((void*)0x401000,8,true,0);
    assert(t.invalidated==2 && !Context::depth);
    t.invalidated=t.prepared=0;
    auto buffer=reinterpret_cast<void*>(0x401000);
    BTCpuNotifyReadFile(nullptr,buffer,4096,false,0);
    BTCpuNotifyReadFile(nullptr,buffer,4096,true,0);
    assert(t.prepared==1 && t.invalidated==0 && report==0x80401014);
    BTCpuNotifyReadFile(nullptr,buffer,4097,true,-1);
    assert(t.invalidated==0);
    BTCpuNotifyReadFile(nullptr,buffer,4097,true,0);
    assert(t.invalidated==1 && report==0x80401015);
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_EXECUTE_READWRITE);
    assert(t.QueryExecutableRange(0x401020).Writable);
    BTCpuNotifyReadFile(nullptr,buffer,1,true,0);
    assert(t.invalidated==1);
    t.ReprotectRWXIntervals(0x401000,4096);
    BTCpuNotifyReadFile(nullptr,buffer,1,true,0);
    assert(t.invalidated==2);
    t.HandleMemoryProtectionNotification(0x401000,4096,PAGE_NOACCESS);
    t.HandleMemoryProtectionNotification(0x401000,4096,PAGE_READWRITE);
    assert(t.NativeReadTouchesCode(0x401fff,1)); // Conservative after reuse
    t.DEPDisabled=true;
    t.HandleMemoryProtectionNotification(0x500000,0x2000,PAGE_READWRITE);
    assert(!t.NativeReadTouchesCode(0x500000,0x2000));
    t.ReprotectRWXIntervals(0x501000,4096);
    assert(t.NativeReadTouchesCode(0x500fff,2));
    assert(!t.NativeReadTouchesCode(0x500fff,1));
    t.HandleMemoryProtectionNotification(0x401020, 4, PAGE_EXECUTE_READ);
    assert(!t.QueryExecutableRange(0x401020).Writable);
}
'''
frontend = (src / "FEXCore/Source/Interface/Core/Frontend.cpp").read_text()
walk = frontend.index("  uint64_t RemainingSize = Size;", frontend.index("Decoder::CheckRangeExecutable("))
arm64ec = r'''
#undef FEX_NX_GUEST_IMAGE
#define FEX_HORIZON 1
namespace FEXCore::Allocator {
bool HorizonProtectCode(uint64_t, bool) { assert(false); return false; }
}
'''
wide_checks = r'''
// Exercise the decoder's range cache against the actual ARM64EC tracker.
struct Decoder {
    uint64_t ExecutableRangeBase{}, ExecutableRangeEnd{};
    bool ExecutableRangeWritable{}, ExecutableRangeWriteTracked{};
    Decoder *CTX=this, *SyscallHandler=this;
    struct InvalidationTracker *Thread;
    auto QueryGuestExecutableRange(struct InvalidationTracker *t, uint64_t addr) {
        return t->QueryExecutableRange(addr);
    }
    int32_t check(uint64_t Address, uint64_t Size) {
''' + frontend[walk:frontend.index("\n}", walk)] + r'''
    }
};
int main() {
    struct InvalidationTracker t;
    t.DEPDisabled=false;
    constexpr uint64_t base=0x140000000ull;
    t.HandleMemoryProtectionNotification(base,0x5000,PAGE_EXECUTE_READ);
    t.HandleMemoryProtectionNotification(base+0x1000,0x1000,PAGE_EXECUTE_READWRITE);
    t.HandleMemoryProtectionNotification(base+0x3000,0x1000,PAGE_EXECUTE_WRITECOPY);
    Decoder decoder{};
    decoder.Thread=&t;
    for (auto boundary : {base+0x1000, base+0x3000}) {
        auto last=t.QueryExecutableRange(boundary-1);
        assert(!last.Writable && last.Base==boundary-1 && last.Size==1);
        for (int n=1; n<15; ++n) {
            assert(decoder.check(boundary-n,15)==15 && decoder.ExecutableRangeWritable);
            assert(decoder.check(boundary+4096,1)==1 && !decoder.ExecutableRangeWritable);
            assert(decoder.check(boundary+4095,1)==1 && decoder.ExecutableRangeWritable);
        }
    }
    assert(decoder.check(base+0x4fff,2)==-1);
    // The decoder reuses a range for branches in either direction.
    for (auto off : {0x2400,0x4800,0x3000,0x1fff,0x0fff}) {
        auto r=t.QueryExecutableRange(base+off);
        assert(r.Size && r.Base<=base+off && r.Base+r.Size>base+off);
        assert(r.Writable==bool(off & 0x1000));
        if (r.Base < base+(off & ~4095) || r.Base+r.Size > base+(off & ~4095)+4096) return 41;
    }
    t.HandleMemoryProtectionNotification(base+0x1010,7,PAGE_EXECUTE_READ);
    if (t.QueryExecutableRange(base+0x1010).Writable) return 42;
    t.HandleMemoryProtectionNotification(base+0x3000,4096,PAGE_NOACCESS);
    assert(!t.QueryExecutableRange(base+0x3000).Size);
}
'''
with tempfile.TemporaryDirectory() as d:
    out = Path(d)/'check'
    subprocess.run(['c++','-std=c++20','-fsanitize=address,undefined','-include',str(root/'fex/guest_image.h'),
                    '-x','c++','-','-o',str(out)],
                   input=intervals+fixture+update+query+read_check+'\n#define FEX_HORIZON 1\n'+mark+'\n'+notify+checks,text=True,check=True)
    subprocess.run([out],check=True)
    wide_fixture=fixture.replace('bool DEPDisabled=true;', '''
        bool DEPDisabled=true, PermissionSMC=false, SMCDetectionDisabled=false;
        FEXCore::IntervalList<uint64_t> NativeWriteIntervals;''')
    subprocess.run(['c++','-std=c++20','-fsanitize=address,undefined','-include',str(root/'fex/guest_image.h'),
                    '-x','c++','-','-o',str(out)],
                   input=intervals+wide_fixture+arm64ec+update+query+wide_checks,text=True,check=True)
    subprocess.run([out],check=True)
    print('ARM64EC cross-page decode, backward branches, mixed executable pages and restored RX protections passed')
print('FEX mixed-page queries, DEP promotion, write restoration and no-access checks passed')

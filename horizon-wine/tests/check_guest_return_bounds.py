"""Exercise PE32 return dispatch for normal, fixed-address and managed images."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
core = src / "FEXCore/Source/Interface/Core"
lookup = (core / "LookupCache.h").read_text()
branch = (core / "JIT/BranchOps.cpp").read_text()
dispatcher = (core / "Dispatcher/Dispatcher.cpp").read_text()
module = (src / "Source/Windows/WOW64/Module.cpp").read_text()

def section(code, begin, end):
    start = code.index(begin)
    return code[start:code.index(end, start)]

policy = section(lookup, "  static bool UseCallRetStack()", "  struct LookupCacheEntry")
runtime = (root / "source/runtime.c").read_text()
publish = section(runtime, "    if (runtime_managed_x86)\n", "#endif")
environment = section(runtime, "static size_t managed_environment(", "#endif")
consume = section(module, "  const auto* Managed = getenv(", "#endif")
hint = section(branch, "  const auto Hint =", "  const bool InlineRIP =")
route = section(branch, "  const bool InlineRIP =", "#ifdef ARCHITECTURE_arm64ec")
materialize = section(branch, "    auto RipReg = LookupDirect", "    if (Hint == IR::BranchHint::Return)")
init = section(module, "#ifdef FEX_NX_GUEST_IMAGE\n  if (!nx_image_use_callret_stack", "  BootStep(15)")
destroy = section(module, "  if (ThreadState->CallRetStackBase)", "  CTX->DestroyThread(ThreadState)")
# Both direct and indirect exits must respect the same policy. Callback
# entry must never push a sentinel on a thread without a predictor.
exits = section(branch, hint, "DEF_OP(Jump)").removeprefix(hint)
assert "Op->Hint" not in exits and exits.count("if (Hint == IR::BranchHint::Call)") == 2
assert "if (Hint == IR::BranchHint::Return)" in exits
assert exits.index(route) < exits.index("EmitLinkedBranch(") < exits.index(materialize) < exits.index("Bind(&MissL1)")
assert "if (LookupCache::UseCallRetStack()) {\n      stp<" in dispatcher
assert "if (Address && L1Entry.GuestCode == Address)" in lookup
assert "RipReg, &MissL1" in exits and "TMP3, &LoopTop" in dispatcher
for name in ("Core.cpp", "JIT/JIT.cpp"):
    for line in (core / name).read_text().splitlines():
        if "VirtualDontNeed(" in line and "CallRetStackBase" in line:
            assert "UseCallRetStack()" in line

fixture = r"""
#include <cassert>
#include <initializer_list>
#include <cstdlib>
#include <cstring>
#define FEX_NX_GUEST_IMAGE
#include "guest_image.h"
nx_guest_image __wine_nx_guest_image_v1{};
namespace IR { enum class BranchHint { None, Call, Return, CheckTF }; }
struct LookupCache {
""" + policy + r"""
};
using H = IR::BranchHint;
H emitted(H value) {
    struct { H Hint; } op{value}, *Op=&op;
""" + hint + r"""
    return Hint;
}
// Exercise the actual emitter's route selection and guest PC materialization.
namespace ARMEmitter { enum class Size { i32Bit }; }
struct { int R() { return 3; } } TMP3;
int TMP1 = 1, MissL1;
bool trap, miss;
uint64_t moved;
bool IsInlineConstant(int kind, uint64_t *pc) { if (kind!=1) return false; *pc=0x1aad14d4; return true; }
bool IsInlineEntrypointOffset(int kind, uint64_t *pc) { if (kind!=2) return false; *pc=0x1ad00388; return true; }
int GetReg(int kind) { assert(!kind); return 7; }
void InsertGuestRIPMove(int reg, uint64_t pc) { assert(reg==3); moved=pc; }
#define STATE_PTR(...) 0
void ldrb(int &reg, int) { reg=trap; }
void cbnz_OrRestart(ARMEmitter::Size, int reg, int *label) { assert(label==&MissL1); miss=reg!=0; }
int direct(int kind, H Hint) {
    struct { int NewRIP; } op{kind}, *Op=&op;
    uint64_t NewRIP;
    moved=0; miss=false;
""" + route + r"""
        return -1; // linked
    } else {
""" + materialize + r"""
        return RipReg;
    }
}
struct CPU { void* CallRetStackBase{}; struct { uint64_t callret_sp=123; } State; };
unsigned allocations, frees, reports;
namespace FEX::Windows::CallRetStack {
void InitializeThread(CPU *t) { ++allocations; t->CallRetStackBase=t; t->State.callret_sp=42; }
void DestroyThread(CPU *t) { assert(t->CallRetStackBase==t); ++frees; }
}
unsigned boot_reports, branch_reports, memory_reports;
void BootStep(unsigned marker) {
    if (marker == 0x8000000bu) { ++boot_reports; return; }
    if (marker == 0x8000000du) { ++branch_reports; return; }
    if (marker == 0x8000000eu) { ++memory_reports; return; }
    assert(marker==(0x80000008u | __wine_nx_guest_image_v1.guest)); ++reports;
}
""" + environment + r"""
void log_line(const char *, ...) {}
size_t publish_env(char *buffer, size_t size, bool runtime_managed_x86) {
    bool runtime_log_failures_only = false;
    size_t used = 2;
""" + publish + r"""
    return used;
}
void consume_env() {
""" + consume + r"""
}
void run(bool guest_lookup) {
    CPU cpu, *Thread=&cpu, *Frame=&cpu, *ThreadState=&cpu;
""" + init + r"""
    assert(cpu.State.callret_sp == (guest_lookup ? 0 : 42));
    assert(emitted(H::Call) == (guest_lookup ? H::None : H::Call));
    assert(emitted(H::Return) == (guest_lookup ? H::None : H::Return));
    assert(emitted(H::CheckTF) == H::CheckTF && emitted(H::None) == H::None);
    for (bool tf : {false,true}) {
        trap=tf;
        assert(direct(0,emitted(H::Return))==7 && !moved && !miss);
        assert(direct(1,emitted(H::Call))==(nx_managed_x86 ? 3 : -1));
        assert(moved==(nx_managed_x86 ? 0x1aad14d4 : 0) && !miss);
        assert(direct(2,H::CheckTF)==(nx_managed_x86 ? 3 : -1));
        assert(moved==(nx_managed_x86 ? 0x1ad00388 : 0) && miss==(nx_managed_x86 && tf));
    }
""" + destroy + r"""
}
int main() {
    run(true);
    __wine_nx_guest_image_v1={0x400000,0xdfa0000,0xb26000};
    run(true);
    run(true);
    __wine_nx_guest_image_v1={};
    constexpr char entry[] = "WINE_NX_FEX_MANAGED_X86=1\0MONO_GC_PARAMS=major=marksweep,nursery-size=16m\0"
                             "MONO_GC_DEBUG=no-managed-allocator\0MONO_THREADS_SUSPEND=coop\0MONO_LOG_LEVEL=debug\0MONO_LOG_MASK=gc";
    char env[2+sizeof(entry)] = {'x',0};
    assert(publish_env(env, sizeof(env), false)==2);
    assert(!publish_env(env, sizeof(env)-1, true) && !env[2]);
    assert(publish_env(env, sizeof(env), true)==sizeof(env));
    assert(!strcmp(env,"x") && !memcmp(env+2,entry,sizeof(entry)));
    assert(!setenv("WINE_NX_FEX_MANAGED_X86","10",1));
    consume_env();
    assert(!nx_managed_x86 && !boot_reports && !branch_reports && !memory_reports);
    assert(!putenv(env+2));
    consume_env();
    assert(nx_managed_x86 && boot_reports==1 && branch_reports==1 && memory_reports==1);
    assert(!unsetenv("WINE_NX_FEX_MANAGED_X86"));
    run(true);
    run(true);
    assert(allocations==0 && frees==0 && reports==5);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / "returns"
    subprocess.run(["c++", "-std=c++17", "-fsanitize=address,undefined", "-I", str(root / "fex"),
                    "-x", "c++", "-", "-o", str(exe)], input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
print("WoW64 direct, managed and aliased returns, callback guard and predictor lifetime passed")

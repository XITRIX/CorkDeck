#!/usr/bin/env python3
"""Exercise the WoW64 syscall re-entry path, including two nested simulations."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
fex = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
module = (fex / "Source/Windows/WOW64/Module.cpp").read_text()
a = module.index("  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override")
b = module.index("\n  }", a) + 4
handler = module[a:b].replace(" override", "")
fixture = r"""
#include <cassert>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#define FEX_NX_GUEST_IMAGE
namespace FEXCore::Core {
struct CpuStateFrame {
    struct { uint64_t callret_sp; } State;
    uint64_t ReturningStackLocation;
    unsigned result;
};
}
struct CONTEXT { uint64_t Sp, Pc; } contexts[] = {{11,12},{21,22},{31,32}};
static CONTEXT *entry = contexts;
static uint64_t cached;
static unsigned depth, limit, reports;
struct State {
    CONTEXT *&EntryContext() const { return entry; }
    uint64_t &CachedCallRetSp() const { return cached; }
};
State GetTLS() { return {}; }
void BootStep(unsigned step) { assert(step == 0x8000000a); reports++; }
void HandleSyscallImpl() {}
void SEHFrameTrampoline1Args(void *,void *,uint64_t,uint64_t);
""" + handler + r"""
void SEHFrameTrampoline1Args(void *arg,void *,uint64_t sp,uint64_t pc) {
    auto frame = static_cast<FEXCore::Core::CpuStateFrame *>(arg);
    assert(sp==contexts[depth].Sp && pc==contexts[depth].Pc);
    if (depth < limit) {
        entry=&contexts[++depth];
        cached=frame->State.callret_sp;
        if (cached) frame->State.callret_sp-=64;
        frame->ReturningStackLocation=entry->Sp;
        const auto local=*frame;
        const auto saved=cached;
        HandleSyscall(frame);
        assert(entry==&contexts[depth] && cached==saved);
        assert(frame->State.callret_sp==local.State.callret_sp);
        assert(frame->ReturningStackLocation==local.ReturningStackLocation);
        // NtCallbackReturn skips the inner dispatcher's regular epilogue.
        --depth;
    }
    ++frame->result;
}
int main() {
    for (uint64_t outer : {0ull, 4096ull}) {
        for (limit=0;limit<=2;++limit) {
            FEXCore::Core::CpuStateFrame frame{{outer},11,0};
            cached=outer ? 8192 : 0;
            HandleSyscall(&frame);
            assert(frame.State.callret_sp==outer && frame.ReturningStackLocation==11);
            assert(frame.result==limit+1 && entry==contexts && cached==(outer ? 8192 : 0));
        }
    }
    assert(reports==1);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-x", "c++", "-", "-o", "test"],
                   cwd=work, input=fixture, text=True, check=True)
    subprocess.run(["./test"], cwd=work, check=True)
print("WoW64 FEX callback re-entry, nested returns and disabled return cache passed")

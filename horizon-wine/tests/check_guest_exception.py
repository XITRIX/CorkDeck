"""Check the WoW64 guest exception address and writable-code block limit."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
module = (src / "Source/Windows/WOW64/Module.cpp").read_text()
frontend = (src / "FEXCore/Source/Interface/Core/Frontend.cpp").read_text()
a = module.index("    const bool MemoryFault =")
b = module.index("    static unsigned Reports;", a)
c = frontend.index("      if (BlockIt->ForceFullSMCDetection &&")
d = frontend.index("#endif", c)
fixture = r"""
#include <cassert>
#define FEX_NX_GUEST_IMAGE 1
#include "guest_image.h"
#include "unixlib.h"
#include "unixlib.h"
static_assert(sizeof(wine_nx_fex_exception_query)==32);
nx_guest_image __wine_nx_guest_image_v1{0x400000,0xdfa0000,0x200000};
constexpr unsigned EXCEPTION_ACCESS_VIOLATION=0xc0000005;
uint64_t translate(unsigned code, unsigned n, uint64_t address) {
    struct { unsigned ExceptionCode, NumberParameters; uint64_t ExceptionInformation[2]; } Guest{code,n,{1,address}};
""" + module[a:b] + r"""
    return Guest.ExceptionInformation[1];
}
namespace FEXCore::X86Tables::InstFlags {constexpr unsigned FLAGS_SETS_RIP=1;}
bool stop(uint64_t OpAddress, bool writable, unsigned count, unsigned branch) {
    struct Block {bool ForceFullSMCDetection; unsigned NumInstructions;} block{writable,count}, *BlockIt=&block;
    struct Table {unsigned Flags;} table{branch};
    struct Inst {Table *TableInfo;} inst{&table}, *DecodeInst=&inst;
    bool FinalInstruction=false;
""" + frontend[c:d] + r"""
    return FinalInstruction;
}
int main() {
    assert(translate(0xc0000005,2,0xdfa1234)==0x401234);
    assert(translate(0xc0000005,1,0xdfa1234)==0xdfa1234);
    assert(translate(0x80000003,2,0xdfa1234)==0xdfa1234);
    assert(translate(0xc0000005,2,0x7bc00000)==0x7bc00000);
    assert(stop(0x401000,true,16,0) && stop(0x401000,true,1,1));
    assert(!stop(0x401000,true,15,0) && !stop(0x401000,false,16,1));
    assert(!stop(0x7bc00000,true,16,1));
    __wine_nx_guest_image_v1={};
    assert(!stop(0x401000,true,16,1));
    nx_managed_x86=true;
    assert(stop(0x1a4aa030,true,16,0) && stop(0x1a4aa030,true,1,1));
    assert(!stop(0x1a4aa030,false,16,1) && !stop(0x1a4aa030,true,15,0));
}
"""
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["c++","-std=c++17","-I",str(root/"fex"),"-x","c++","-","-o","check"],
                   cwd=d,input=fixture,text=True,check=True)
    subprocess.run(["./check"],cwd=d,check=True)
print("Guest exception addresses and writable block boundaries passed")

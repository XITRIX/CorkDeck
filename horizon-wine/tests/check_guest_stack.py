"""Exercise PE32 stack lowering with scalar IR operations and mapped memory."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
fex = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
source = (fex / "FEXCore/Source/Interface/Core/OpcodeDispatcher.h").read_text()
helpers = source[source.index("  Ref StackCursor("):source.index("  Ref Pop(IR::OpSize Size) {")]
fixture = r"""
#include <cassert>
#include <map>
#include "guest_image.h"
nx_guest_image __wine_nx_guest_image_v1{0x400000,0xdfa0000,0x2000};
using Ref = uint64_t;
enum class OpSize { i32Bit=4, i16Bit=2 };
namespace IR {
using OpSize=::OpSize;
unsigned OpSizeToSize(OpSize s){return unsigned(s);}
}
std::map<Ref, Ref> mem;
OpSize GetGPROpSize(){return OpSize::i32Bit;}
Ref Sub(OpSize,Ref a,Ref b){return uint32_t(a-b);}
Ref Add(OpSize,Ref a,Ref b){return uint32_t(a+b);}
Ref _RMWHandle(Ref sp){return sp;}
Ref _AllocateGPR(bool){return 0;}
Ref _Push(OpSize, OpSize,Ref,Ref){assert(false);return 0;}
void _Pop(OpSize,Ref,Ref){assert(false);}
void _StoreMemGPR(OpSize,Ref addr,Ref v){mem[nx_image_host(__wine_nx_guest_image_v1,addr)]=v;}
Ref _LoadMemGPR(OpSize,Ref addr){return mem.at(nx_image_host(__wine_nx_guest_image_v1,addr));}
""" + helpers + r"""
int main() {
    for (auto size : {OpSize::i32Bit,OpSize::i16Bit}) {
        for (auto top : {0x402000u,0x401000u,0x400000u,0xf18f880u,0u}) {
            mem.clear();
            Ref sp=PushAt(size,13,top);
            assert(sp==uint32_t(top-unsigned(size)));
            assert(mem.at(nx_image_host(__wine_nx_guest_image_v1,sp))==13);
            sp=PushAt(size,17,sp);
            Ref cursor=StackCursor(sp);
            assert(Pop(size,cursor)==17 && Pop(size,cursor)==13 && cursor==top);
        }
    }
}
"""
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["c++","-std=c++17","-DFEX_NX_GUEST_IMAGE","-I",str(root/"fex"),"-x","c++","-","-o","check"],
                   cwd=d,input=fixture,text=True,check=True)
    subprocess.run(["./check"],cwd=d,check=True)
print("PE32 stack writeback, alias boundaries, direct stack and wraparound passed")

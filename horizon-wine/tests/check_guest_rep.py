"""Exercise the actual PE32 REP MOVS lowering with a scalar IR evaluator."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
fex = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
source = (fex / "FEXCore/Source/Interface/Core/OpcodeDispatcher.cpp").read_text()
start = source.index("    if (__wine_nx_guest_image_v1.size) {", source.index("auto DstSegment =", source.index("Ref Linear = Segment")))
end = source.index("#endif", start)
program = r"""
#include <cassert>
#include "guest_image.h"
nx_guest_image __wine_nx_guest_image_v1{0x400000,0xdfa0000,0xb26000};
using Ref = uint64_t;
enum class OpSize { i32Bit, i64Bit };
Ref Add(OpSize size, Ref x, Ref y){return size==OpSize::i32Bit ? uint32_t(x+y) : x+y;}
Ref Sub(OpSize size, Ref x, Ref y){return size==OpSize::i32Bit ? uint32_t(x-y) : x-y;}
Ref NXImageAddress(Ref x){return nx_image_host(__wine_nx_guest_image_v1,x);}
Ref _AllocateGPR(bool){return 0;}
Ref Constant(Ref x){return x;}
struct Context {bool IsAtomicTSOEnabled(){return true;}} ctx, *CTX=&ctx;
namespace X86State {enum {REG_RCX,REG_RDI,REG_RSI};}
Ref regs[3];
void StoreGPRRegister(int i,Ref v){regs[i]=v;}
int dir;
Ref LoadDir(int){return dir;}
void _MemCpy(bool,Ref size,Ref dst,Ref src,Ref n,Ref d,Ref &outD,Ref &outS){
    assert(dst==0xdfa2000 && src==0xdfa1000);
    outD=dst+n*d*size; outS=src+n*d*size;
}
void lower(Ref DstAddr,Ref DstSegment,Ref SrcAddr,Ref SrcSegment,Ref Counter,Ref Size){
""" + source[start:end] + r"""
}
int main(){
    for(dir=-1;dir<=1;dir+=2) for(unsigned n=0;n<17;n++){
        lower(0xff402000,0x1000000,0xfe401000,0x2000000,n,4);
        assert(!regs[0] && regs[1]==0xff402000u+dir*n*4 && regs[2]==0xfe401000u+dir*n*4);
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "rep"
    subprocess.run(["c++", "-std=c++17", "-I", str(root / "fex"), "-x", "c++", "-", "-o", str(exe)], input=program, text=True, check=True)
    subprocess.run([exe], check=True)
print("PE32 segment wrap and forward/backward REP writeback passed")

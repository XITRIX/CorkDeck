"""Run FEX's managed branch policy, validation and IR builder with a mock IR sink."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
core = src / 'FEXCore/Source/Interface/Core'
emit = (core / 'Core.cpp').read_text()
ops = (core / 'OpcodeDispatcher.cpp').read_text()


def section(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


policy = section(emit, '        const bool LiveRel32 =', '#endif')
validate = section(emit, '          auto CheckSize =', '          auto CRC = WantsDiskCachePatching')
dispatch = section(emit, '          auto Fn = TableInfo->OpcodeDispatcher.OpDispatch;', '          Thread->OpDispatcher->ResetHandledLock')
method = section(ops, 'void OpDispatchBuilder::ManagedRel32Op(', '#endif')
assert '_ValidateCode(CRC, InstAddressReg, CheckSize)' in emit
fixture = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <utility>
#include "Utils/crc32.h"
#define FEX_NX_GUEST_IMAGE 1
#include "guest_image.h"
nx_guest_image __wine_nx_guest_image_v1{};
unsigned marker;
void BootStep(unsigned step) { marker = step; }
struct Inst { uint64_t PC; uint16_t OP; uint8_t InstSize; };
namespace IR {
enum class OpSize { i32Bit, i64Bit };
enum class RegClass { GPR };
enum class MemOffsetType { SXTX };
enum class BranchHint { Call };
using Ref = uint32_t;
#define OpcodeArgs const Inst* Op
struct OpDispatchBuilder {
    bool BlockSetRIP{}, flags{}, pushed{};
    uint32_t field{}, delta{}, result{}, ret{}, loads{};
    static constexpr int InvalidNode = -1;
    int Invalid() { return -1; }
    void CalculateDeferredFlags() { flags=true; }
    Ref GetRelocatedPC(OpcodeArgs, int offset=0) { return Op->PC+Op->InstSize+offset; }
    Ref _LoadMemTSO(RegClass, OpSize size, Ref addr, int, OpSize align, MemOffsetType, int scale) {
        assert(!pushed && addr==field && !(addr&3) && scale==1);
        assert(size==OpSize::i32Bit && align==size);
        ++loads;
        return delta;
    }
    Ref Add(OpSize size, Ref a, Ref b) { assert(size==OpSize::i32Bit); return a+b; }
    void Push(OpSize size, Ref pc) { assert(size==OpSize::i32Bit && !pushed); pushed=true; ret=pc; }
    void ExitFunction(Ref target, BranchHint, Ref pc, int node) {
        assert(pushed && pc==ret && node==InvalidNode); result=target;
    }
    void ExitFunction(Ref target) { assert(!pushed); result=target; }
    void CALLOp(OpcodeArgs) { assert(false); }
    void JUMPOp(OpcodeArgs) { assert(false); }
    void ManagedRel32Op(OpcodeArgs);
};
''' + method + r'''
}
using Builder = IR::OpDispatchBuilder;
using Handler = void (Builder::*)(const Inst*);
struct Table { struct { Handler OpDispatch; } OpcodeDispatcher; };
Handler choose(const Inst *DecodedInfo, const Table *TableInfo, bool writable=true,
               int MaxInst=0, bool WantsDiskCachePatching=false, IR::OpSize GPRSize=IR::OpSize::i32Bit) {
    auto InstAddress=DecodedInfo->PC;
    struct { bool ForceFullSMCDetection; } Block{writable};
''' + policy + dispatch + r'''
    return Fn;
}
auto expected(const Inst *DecodedInfo, bool LiveRel32, uint32_t Value) {
''' + validate + r'''
    return std::pair{CheckSize,Value};
}
int main() {
    nx_managed_x86=true;
    for (uint8_t opcode : {0xe8,0xe9}) {
        const bool call=opcode==0xe8;
        Table table{{call ? &Builder::CALLOp : &Builder::JUMPOp}};
        Inst inst{0x12345003,opcode,5};
        auto fn=choose(&inst,&table);
        assert(fn==&Builder::ManagedRel32Op);
        assert(marker==(call ? 0x92345012u : 0x92345013u));
        alignas(8) uint8_t bytes[5]={opcode,0,1,2,3};
        auto full=FEXCore::Utils::crc32(bytes,5);
        auto [len,check]=expected(&inst,true,full);
        assert(len==1 && check==FEXCore::Utils::crc32(bytes,len));
        bytes[1]^=32;
        assert(check==FEXCore::Utils::crc32(bytes,len));
        bytes[0]^=1;
        assert(check!=FEXCore::Utils::crc32(bytes,len));
        auto normal=expected(&inst,false,full);
        assert(normal.first==5 && normal.second==full);
        for (auto delta : {0u,0x100u,0xffffff00u,0xf0000000u,0x80000000u}) {
            Builder b{};
            b.field=inst.PC+1; b.delta=delta;
            (b.*fn)(&inst);
            assert(b.flags && b.BlockSetRIP && b.loads==1);
            assert(b.result==uint32_t(inst.PC+5+delta));
            assert(b.pushed==call && b.ret==(call ? inst.PC+5 : 0));
        }
        assert(choose(&inst,&table,false)!=fn);
        assert(choose(&inst,&table,true,1)!=fn);
        assert(choose(&inst,&table,true,0,true)!=fn);
        assert(choose(&inst,&table,true,0,false,IR::OpSize::i64Bit)!=fn);
        nx_managed_x86=false;
        assert(choose(&inst,&table)!=fn);
        nx_managed_x86=true;
        __wine_nx_guest_image_v1.size=4096;
        assert(choose(&inst,&table)!=fn);
        __wine_nx_guest_image_v1.size=0;
        inst.PC++;
        assert(choose(&inst,&table)!=fn);
        inst.PC--;
        inst.InstSize=6;
        assert(choose(&inst,&table)!=fn);
        inst.InstSize=5;
        inst.OP^=1;
        assert(choose(&inst,&table)!=fn);
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['c++', '-std=c++17', '-fsanitize=address,undefined', '-I', str(root / 'fex'),
                    '-I', str(src / 'FEXCore/Source'), '-x', 'c++', '-', '-o', 'check'],
                   cwd=d, input=fixture, text=True, check=True)
    subprocess.run(['./check'], cwd=d, check=True)
print('Managed rel32 selection, opcode validation, live targets, wrapping and stack behavior passed')

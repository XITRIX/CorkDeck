"""Page-boundary fault offset from the same decoder branch used by both CPUs."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
code = (src / 'FEXCore/Source/Interface/Core/Frontend.cpp').read_text()
start = code.index('if (HitNonExecutableRange)', code.index('Decoder::DecodeInstruction(uint64_t PC)'))
fixture = r"""
#include <cassert>
enum class DecodedBlockStatus { PARTIAL_DECODE_INST, NOEXEC_INST };
struct Inst { unsigned InstSize; };
DecodedBlockStatus fault(Inst *DecodeInst, unsigned InstructionSize) {
    constexpr bool HitNonExecutableRange=true;
""" + code[start:code.index('\n    }',start)+6] + r"""
}
int main() {
    for (unsigned readable=0; readable<15; ++readable) {
        Inst inst{0};
        auto status=fault(&inst,readable);
        assert(inst.InstSize==readable);
        assert(status==(readable ? DecodedBlockStatus::PARTIAL_DECODE_INST : DecodedBlockStatus::NOEXEC_INST));
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'decode'
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Werror', '-x', 'c++', '-', '-o', exe],
                   input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
print('FEX partial decode reports the first unreadable byte for offsets 0 through 14')

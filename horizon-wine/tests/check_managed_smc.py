"""Exercise the WoW64 decoder and invalidation critical section on a host."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
core = src / 'FEXCore/Source/Interface/Core'
front = (core / 'Frontend.cpp').read_text()
emit = (core / 'Core.cpp').read_text()
module = (src / 'Source/Windows/WOW64/Module.cpp').read_text()


def section(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


read = section(front[front.index('Decoder::ReadData('):], '  uint64_t Res = 0;', '  if (Relocations)')
checksum = section(front, '  if (DecodeInst->InstSize', '#endif')
expected = section(emit, '          auto Value =\n#ifdef FEX_NX_GUEST_IMAGE\n            TableInfo', '          auto CheckSize =')
invalidate = section(module, '  void InvalidateGuestCodeRange(', '\n  }').replace(' override', '') + '\n  }'
fixture = r'''
#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include "Utils/crc32.h"
#define FEX_NX_GUEST_IMAGE 1
#include "guest_image.h"

constexpr unsigned MAX_INST_SIZE = 15;
std::array<uint8_t, MAX_INST_SIZE> Instruction{0xe8};
unsigned InstructionSize = 1, LastFieldReadOffset, LastFieldReadSize;
bool HitNonExecutableRange;
int unreadable = -1;
int CheckRangeExecutable(uint64_t, unsigned n) { return unreadable < 0 ? (int)n : -unreadable; }
void SkipBytes(uint8_t n) { InstructionSize += n; }
void ReadByte() { assert(false); }
uint64_t read_operand(uint8_t *bytes, uint8_t Size) {
    struct {uint8_t *InstStream, *AdjustedInstStream;} InstStream{bytes, bytes};
''' + read + r'''
    return Res;
}
struct Inst { unsigned InstSize; uint32_t DecodedCRC; };
void decoded(Inst *DecodeInst) {
''' + checksum + r'''
}
uint32_t validator(Inst *DecodedInfo, uint8_t *ExistingCodePtr, bool TableInfo) {
''' + expected + r'''
    return Value;
}

namespace FEXCore::Core { struct InternalThreadState {}; }
nx_guest_image __wine_nx_guest_image_v1{};
std::recursive_mutex ThreadCreationMutex;
unsigned reports = 0;
void BootStep(unsigned stage) { assert(stage == 0x9a4aa00c); ++reports; }
struct Tracker {
    void InvalidateAlignedInterval(uint64_t start, uint64_t size, bool flush) {
        assert(start == 0x1a4aa030 && size == 1 && !flush);
        // A competing registrar must be excluded for the whole traversal.
        std::thread registrar([] { assert(!ThreadCreationMutex.try_lock()); });
        registrar.join();
    }
} tracker, *InvalidationTracker = &tracker;
''' + invalidate + r'''
int main() {
    nx_managed_x86 = true;
    alignas(8) uint8_t code[] = {0xe8, 1, 2, 3, 4};
    const auto original = FEXCore::Utils::crc32(code, sizeof(code));
    assert(read_operand(code, 4) == 0x04030201);
    assert(InstructionSize == 5 && !HitNonExecutableRange);
    // Patch a rel32 call immediately after reading its displacement.
    code[2] ^= 0x40;
    Inst inst{InstructionSize, 0};
    decoded(&inst);
    const auto current = FEXCore::Utils::crc32(code, sizeof(code));
    assert(original != current && validator(&inst, code, true) == original);
    assert(validator(&inst, code, false) == current);
    InstructionSize = 12;
    uint8_t long_code[16]{};
    read_operand(long_code, 4);
    assert(HitNonExecutableRange && InstructionSize == 12);
    for (unsigned i=1; i<=17; i++) {
        InvalidateGuestCodeRange(nullptr, 0x1a4aa030, 1);
        assert(reports == i);
    }
    std::thread registrar([] { std::lock_guard lock(ThreadCreationMutex); });
    registrar.join();
    nx_managed_x86 = false;
    assert(validator(&inst, code, true) == original);
    for (bool managed : {false,true}) {
        nx_managed_x86 = managed;
        for (int prefix=0;prefix<4;++prefix) {
            unreadable=prefix;
            InstructionSize=1;
            HitNonExecutableRange=false;
            assert(!read_operand(code,4));
            assert(HitNonExecutableRange && InstructionSize==1+prefix);
            unreadable=-1;
            assert(!read_operand(code,1) && InstructionSize==1+prefix);
        }
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    for assertions in (0, 1):
        subprocess.run(["c++", "-std=c++17", "-pthread", "-fsanitize=address,undefined",
                        "-I", str(root / "fex"), "-I", str(src / "FEXCore/Source"),
                        f"-DASSERTIONS_ENABLED={assertions}", "-x", "c++", "-", "-o", "check"],
                       cwd=d, input=fixture, text=True, check=True)
        subprocess.run(["./check"], cwd=d, check=True, timeout=15)
print("Managed call patching, instruction limits and thread registry exclusion passed")

#include <CodeEmitter/Emitter.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
extern "C" {
#include "../source/fex_jit.h"
}

static uint8_t *rx, *rw;
static constexpr size_t size = 8192;

namespace FEXCore::Allocator {
void *HorizonWritableAddress(const void *pointer)
{
    auto address = reinterpret_cast<uintptr_t>(pointer), base = reinterpret_cast<uintptr_t>(rx);
    return address >= base && address - base < size ? rw + address - base : const_cast<void *>(pointer);
}
void HorizonFlushICache(void *pointer, size_t length) { assert(!wine_nx_fex_jit_flush(pointer, length)); }
void *aligned_alloc(size_t alignment, size_t length)
{
    void *pointer = nullptr;
    assert(!::posix_memalign(&pointer, std::max(alignment, sizeof(void *)), length));
    return pointer;
}
void aligned_free(void *pointer) { std::free(pointer); }
}

int main()
{
    void *exec, *write;
    assert(!wine_nx_fex_jit_create(size, &exec, &write));
    rx = static_cast<uint8_t *>(exec);
    rw = static_cast<uint8_t *>(write);
    using namespace ARMEmitter;
    for (unsigned kind = 0; kind < 6; kind++)
    {
#ifdef NX_TEST_STAGED
        if (kind) {
            assert(!wine_nx_fex_jit_close(rx));
            assert(!wine_nx_fex_jit_create(size, &exec, &write));
            rx = static_cast<uint8_t *>(exec);
            rw = static_cast<uint8_t *>(write);
        }
#endif
        std::memset(rw, 0, size);
        Emitter emitter(rx, size);
        ForwardLabel label;
        switch (kind)
        {
        case 0: assert(emitter.b(&label) == BranchEncodeSucceeded::Success); break;
        case 1: assert(emitter.adr(Reg::r0, &label) == BranchEncodeSucceeded::Success); emitter.ret(); break;
        case 2: assert(emitter.adrp(Reg::r0, &label) == BranchEncodeSucceeded::Success); emitter.ret(); emitter.Align(4096); break;
        case 3: assert(emitter.tbz(Reg::r0, 0, &label) == BranchEncodeSucceeded::Success); break;
        case 4: assert(emitter.cbz(Size::i64Bit, Reg::r0, &label) == BranchEncodeSucceeded::Success); break;
        case 5: emitter.ldr(XReg::x0, &label); emitter.ret(); break;
        }
        if (kind == 0 || kind == 3 || kind == 4) { emitter.movz(WReg::w0, 1); emitter.ret(); }
        const auto target = emitter.GetCursorAddress<uintptr_t>();
        assert(emitter.Bind(&label));
        if (kind == 5) emitter.dc64(42);
        else { emitter.movz(WReg::w0, 42); emitter.ret(); }
        emitter.ClearICache(rx, emitter.GetCursorOffset());
        auto result = reinterpret_cast<uintptr_t (*)(uintptr_t)>(rx)(0);
        assert(result == ((kind == 1 || kind == 2) ? target : 42));
        assert(emitter.GetBufferBase() == rx);
    }
#ifdef NX_TEST_STAGED
    // Exercise immutable linking and invalidation through a writable target.
    assert(!wine_nx_fex_jit_close(rx));
    assert(!wine_nx_fex_jit_create(size, &exec, &write));
    rx = static_cast<uint8_t *>(exec);
    rw = static_cast<uint8_t *>(write);
    Emitter code(rx, size);
    // Place the thunk away from offset zero to check RX relocation.
    code.dc64(0);
    const auto entry = code.GetCursorAddress<uintptr_t>();
    ForwardLabel slot;
    code.ldr(XReg::x2, &slot);
    code.ldar(XReg::x2, XReg::x2);
    code.br(XReg::x2);
    code.Align(8);
    const uint64_t slow = reinterpret_cast<uintptr_t>(rx) + code.GetCursorOffset();
    code.movz(WReg::w0, 7);
    code.ret();
    const auto record = code.GetCursorOffset();
    auto *cell = reinterpret_cast<uint64_t *>(rw + record);
    assert(record == 32);
    code.dc64(slow);
    code.dc64(0);
    assert(code.Bind(&slot));
    code.dc64(reinterpret_cast<uintptr_t>(cell));
    uintptr_t fast = code.GetCursorAddress<uintptr_t>();
    code.movz(WReg::w0, 42);
    code.ret();
    // The fixed L1 index should match the pre-scaled dynamic mask even
    // when the guest PC has high bits set or wraps the table.
    const auto indexStart = code.GetCursorAddress<uintptr_t>();
    for (unsigned bits : {16u, 18u}) {
        code.ubfiz(Size::i64Bit, Reg::r0, Reg::r0, 4, bits);
        code.ret();
    }
    code.ClearICache(rx, code.GetCursorOffset());
    for (unsigned i = 0; i < 2; i++) {
        auto index = reinterpret_cast<uint64_t(*)(uint64_t)>(indexStart + 8*i);
        uint64_t count = 1ULL << (16 + 2*i);
        for (uint64_t pc = 0; pc <= count; pc++)
            assert(index(0x7ff0000000ULL + pc) == (pc & (count - 1)) * 16);
    }
    auto run = reinterpret_cast<unsigned(*)(void)>(entry);
    const auto *published = reinterpret_cast<const uint64_t *>(rx + record);
    assert(published[0] == slow && published[2] == reinterpret_cast<uintptr_t>(cell));
    assert(run()==7);
    __atomic_store_n(cell,fast,__ATOMIC_RELEASE);
    assert(run()==42);
    assert(published[0] == slow);
    __atomic_store_n(reinterpret_cast<uint64_t *>(published[2]),published[0],__ATOMIC_RELEASE);
    assert(run()==7);
    std::puts("FEX staged link: miss, linked hit and unlink without code rewriting passed");
#endif
    uint8_t plain[32] {};
    Buffer buffer(plain, sizeof(plain));
    buffer.EmitString("abc");
    buffer.Align(8);
    buffer.dc32(0x12345678);
    assert(buffer.GetCursorOffset() == 12 && !std::memcmp(plain, "abc", 3));
    assert(!wine_nx_fex_jit_close(rx));
    std::puts("FEX emitter: executable/write aliases and all forward-label encodings passed");
}

#ifdef __APPLE__
/* Darwin reserves the low 4 GiB. Back the 32-bit test buffer with a
 * checked address translation while preserving the original x86 offsets. */
static _Alignas(16) unsigned char test_low_memory[65536];
static inline ULONG guest_address(const void *p) {
    ULONG_PTR addr = (ULONG_PTR)p;
    if (addr <= MAXDWORD) return addr;
    assert(addr >= (ULONG_PTR)test_low_memory && addr <= (ULONG_PTR)test_low_memory + sizeof(test_low_memory));
    return 0x17000000 + (addr - (ULONG_PTR)test_low_memory);
}
static inline void *host_address(ULONG addr) {
    assert(addr >= 0x17000000 && addr <= 0x17010000);
    return test_low_memory + (addr - 0x17000000);
}
#undef ULongToPtr
#undef PtrToUlong
#define ULongToPtr(addr) host_address(addr)
#define PtrToUlong(p) guest_address(p)
#endif

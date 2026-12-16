/* PE32 acceptance test. Build at 0x400000 with relocations stripped. */
#include <windows.h>
static volatile LONG counter = 36;
static volatile LONG *volatile ptr = &counter;
static MEMORY_BASIC_INFORMATION region;
static const char message[] = "GUEST-IMAGE PASS\r\n";
static DWORD written;
__declspec(noinline) static DWORD increment(volatile LONG *p)
{
    return InterlockedIncrement(p);
}
static DWORD (*volatile call)(volatile LONG *) = increment;

void entry(void)
{
    volatile LONG *p = ptr;
    DWORD local = 17;
    if ((DWORD_PTR)GetModuleHandleW(NULL) != 0x400000) ExitProcess(0x61);
    if ((DWORD_PTR)p < 0x400000 || (DWORD_PTR)p >= 0x410000 || *p != 36) ExitProcess(0x62);
    p[0] += 5;
    if (call(p) != 42 || counter != 42 || local != 17) ExitProcess(0x63);
    if (!VirtualQuery((void *)p, &region, sizeof(region)) ||
        (DWORD_PTR)region.AllocationBase != 0x400000 || region.Type != MEM_IMAGE) ExitProcess(0x64);
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, sizeof(message)-1, &written, NULL)
        || written != sizeof(message)-1) ExitProcess(0x65);
    ExitProcess(0);
}

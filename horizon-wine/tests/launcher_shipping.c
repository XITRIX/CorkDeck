#include <assert.h>
#include "../source/launcher_shipping.h"

#define ROOT "sdmc:/switch/wine/drive_c/Steam/Example Game/"
#define GAME "Sample_Project"
static const char entry[] = ROOT GAME ".exe";
static const char shipping[] = ROOT GAME "/Binaries/Win64/" GAME "-Win64-Shipping.exe";
static unsigned short machine = 0x8664;
static int probes;

static int probe(const char *path, unsigned short *out)
{
    if (strcmp(path, shipping)) return -1;
    probes++;
    *out = machine;
    return !machine;
}

int main(void)
{
    char path[512];
    assert(ue_package(shipping, path, sizeof(path)));
    assert(strlen(path) == sizeof(ROOT)-2 && !strncmp(path, ROOT, strlen(path)));
    assert(!ue_package(shipping, path, sizeof(ROOT)-2));
    assert(!ue_package(ROOT "Wrong" UE_BIN GAME UE_SUFFIX, path, sizeof(path)));
    assert(!ue_package(ROOT ".." UE_BIN ".." UE_SUFFIX, path, sizeof(path)));
    assert(!ue_package("x;y/" GAME UE_BIN GAME UE_SUFFIX, path, sizeof(path)));
    const char *other = ROOT "Other.exe";
    assert(launcher_shipping_target(other, path, sizeof(path), probe) == other);
    assert(launcher_shipping_target(shipping, path, sizeof(path), probe) == shipping);
    assert(launcher_shipping_target(entry, path, sizeof(shipping)-1, probe) == entry);
    assert(!probes);
#ifdef __SWITCH2__
    assert(launcher_shipping_target(entry, path, sizeof(shipping), probe) == path);
    if (strcmp(path, shipping)) return -1;
    machine = 0xaa64;
    assert(launcher_shipping_target(entry, path, sizeof(path), probe) == entry);
    machine = 0;
    assert(launcher_shipping_target(entry, path, sizeof(path), probe) == entry);
    assert(probes == 3);
#else
    assert(launcher_shipping_target(entry, path, sizeof(path), probe) == entry);
    assert(!probes);
#endif
}

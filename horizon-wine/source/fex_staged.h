#pragma once
#include "../fex/kaihen_abi.h"
#include <stdio.h>
#include <string.h>

/* Package tag is a fast capability check. The module must also negotiate
 * the staged ABI with the Unix side before allocating any code. */
static inline int nx_fex_staged_available(const char *root, unsigned machine)
{
    char path[768], tag[sizeof(WINE_NX_FEX_STAGED_TAG)];
    FILE *f;
    if (machine != 0x8664 && machine != 0x014c) return 0;
    int n = snprintf(path, sizeof(path), "%s/drive_c/windows/system32/%s", root,
                     machine == 0x8664 ? "libarm64ecfex.dll" : "libwow64fex.dll");
    if (n <= 0 || (size_t)n >= sizeof(path) || !(f = fopen(path, "rb"))) return 0;
    int ok = !fseek(f, -(long)sizeof(tag), SEEK_END) && fread(tag, 1, sizeof(tag), f) == sizeof(tag) &&
             !memcmp(tag, WINE_NX_FEX_STAGED_TAG, sizeof(tag));
    fclose(f);
    return ok;
}

#pragma once
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "launcher_ue_layout.h"

/* Horizon cannot spawn the child of an Unreal bootstrapper. Require a
 * matching project directory, shipping basename and AMD64 PE header. */
static inline const char *launcher_shipping_target(const char *entry, char *out, size_t capacity,
                                                 int (*machine_of)(const char *, unsigned short *))
{
#ifdef __SWITCH2__
    const char *leaf = strrchr(entry, '/');
    unsigned short machine = 0;
    if (!leaf || !machine_of || strchr(entry, ';') || strchr(entry, '\\')) return entry;
    leaf++;
    size_t len = strlen(leaf);
    if (len <= 4 || strcasecmp(leaf+len-4, ".exe") || !ue_project_name(leaf, len-4) ||
        (len >= sizeof(UE_SUFFIX)-1 && !strcasecmp(leaf+len-(sizeof(UE_SUFFIX)-1), UE_SUFFIX)))
        return entry;
    int stem = (int)len-4;
    int n = snprintf(out, capacity, "%.*s%.*s" UE_BIN "%.*s" UE_SUFFIX,
                     (int)(leaf-entry), entry, stem, leaf, stem, leaf);
    if (n > 0 && (size_t)n < capacity && !machine_of(out, &machine) && machine == 0x8664)
        return out;
#else
    (void)out;
    (void)capacity;
    (void)machine_of;
#endif
    return entry;
}

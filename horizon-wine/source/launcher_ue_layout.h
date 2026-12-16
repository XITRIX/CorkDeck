#pragma once
#include <string.h>
#include <strings.h>

#define UE_BIN "/Binaries/Win64/"
#define UE_SUFFIX "-Win64-Shipping.exe"

static inline int ue_project_name(const char *s, size_t n)
{
    if (!n || n > 255 || s[n-1] == '.' || s[n-1] == ' ') return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 32 || strchr("/\\:;", s[i])) return 0;
    return 1;
}

static inline int ue_package(const char *exe, char *out, size_t capacity)
{
    const char *leaf = strrchr(exe, '/');
    if (!leaf || strchr(exe, ';') || strchr(exe, '\\')) return 0;
    leaf++;
    size_t len = strlen(leaf), suffix = sizeof(UE_SUFFIX)-1, mid = sizeof(UE_BIN)-1;
    if (len <= suffix || strcasecmp(leaf+len-suffix, UE_SUFFIX)) return 0;
    size_t n = len-suffix;
    if (!ue_project_name(leaf, n) || (size_t)(leaf-exe) <= mid+n+1) return 0;
    const char *project = leaf-mid-n;
    if (project[-1] != '/' || strncasecmp(project, leaf, n) ||
        strncasecmp(project+n, UE_BIN, mid)) return 0;
    size_t root = project-exe-1;
    if (root >= capacity) return 0;
    memcpy(out, exe, root);
    out[root] = 0;
    return 1;
}

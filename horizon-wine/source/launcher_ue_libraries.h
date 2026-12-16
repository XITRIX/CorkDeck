#pragma once
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <dirent.h>
#include "launcher_ue_layout.h"

/* Relative to the package root. Never search another game's tree or install
 * game-specific SDKs into system32. Keep the Steam SDK version package-specific. */
#define UE_THIRD "Engine/Binaries/ThirdParty/"
#define UE_STEAM_DIR UE_THIRD "Steamworks"
#define UE_STEAM_INDEX 4
static const struct ue_library { const char *dir, *name; } ue_libraries[] = {
    { UE_THIRD "Ogg/Win64/VS2015", "libogg_64.dll" },
    { UE_THIRD "Vorbis/Win64/VS2015", "libvorbis_64.dll" },
    { UE_THIRD "Vorbis/Win64/VS2015", "libvorbisfile_64.dll" },
    { UE_THIRD "NVIDIA/NVaftermath/Win64", "GFSDK_Aftermath_Lib.x64.dll" },
    { UE_STEAM_DIR, "steam_api64.dll" },
    { "Engine/Binaries/Win64", "EOSSDK-Win64-Shipping.dll" },
    { UE_THIRD "Windows/XAudio2_9/x64", "XAudio2_9Redist.dll" },
    { "Engine/Plugins/Marketplace/XeSS/Binaries/ThirdParty/Win64", "libxess.dll" },
    { UE_THIRD "Intel/TBB/Win64", "tbb.dll" },
    { UE_THIRD "Intel/OpenImageDenoise/Win64", "OpenImageDenoise.dll" }
};
#define UE_LIB_COUNT (sizeof(ue_libraries)/sizeof(ue_libraries[0]))

static inline int ue_sdk_version(const char *s, size_t len)
{
    if (len <= 6 || len > 12 || strncasecmp(s, "Steamv", 6)) return 0;
    for (size_t i = 6; i < len; ++i)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

/* Intel redistributables may share a directory or ship in Engine/Binaries/Win64.
 * Use the same package-relative candidates for Steam, preflight and Wine. */
static const char *const ue_intel_dirs[] = {
    UE_THIRD "Intel/TBB/Win64", UE_THIRD "Intel/OpenImageDenoise/Win64",
    UE_THIRD "Intel/Embree/Win64", UE_THIRD "OpenImageDenoise/Win64",
    UE_THIRD "Intel/TBB/Win64/VS2015", UE_THIRD "Intel/OIDN/Win64",
    UE_THIRD "Intel/OpenImageDenoise/Win64/VS2015", UE_THIRD "TBB/Win64",
    UE_THIRD "IntelTBB/Win64", "Engine/Binaries/Win64", NULL
};
static inline int ue_intel_library(unsigned i)
{
    return i < UE_LIB_COUNT && (!strcasecmp(ue_libraries[i].name,"tbb.dll") ||
        !strcasecmp(ue_libraries[i].name,"OpenImageDenoise.dll"));
}

static inline int ue_library_index(const char *relative)
{
    for (unsigned i = 0; i < UE_LIB_COUNT; ++i) {
        if (ue_intel_library(i)) {
            for (unsigned j=0; ue_intel_dirs[j]; ++j) {
                size_t len=strlen(ue_intel_dirs[j]);
                if (!strncasecmp(relative,ue_intel_dirs[j],len) && relative[len]=='/' &&
                    !strcasecmp(relative+len+1,ue_libraries[i].name)) return (int)i;
            }
            continue;
        }
        size_t n = strlen(ue_libraries[i].dir);
        if (strncasecmp(relative, ue_libraries[i].dir, n) || relative[n] != '/') continue;
        const char *name = relative+n+1;
        if (i == UE_STEAM_INDEX) {
            const char *end = strchr(name, '/');
            if (!end || !ue_sdk_version(name, end-name) || strncasecmp(end, "/Win64/", 7)) continue;
            name = end+7;
        }
        if (!strcasecmp(name, ue_libraries[i].name)) return (int)i;
    }
    return -1;
}

static inline int ue_library_file(const char *root, const char *dir, const char *name)
{
    char path[1024];
    struct stat st;
    int n = snprintf(path, sizeof(path), "%s/%s/%s", root, dir, name);
    return n>0 && (size_t)n<sizeof(path) && !lstat(path,&st) && S_ISREG(st.st_mode) && st.st_size>0;
}

static inline int ue_library_dir(const char *root, unsigned i, char *out, size_t capacity)
{
    if (i >= UE_LIB_COUNT) return 0;
    const struct ue_library *lib = &ue_libraries[i];
    if (ue_intel_library(i)) {
        for (unsigned j=0; ue_intel_dirs[j]; ++j)
            if (strlen(ue_intel_dirs[j])<capacity && ue_library_file(root,ue_intel_dirs[j],lib->name)) {
                strcpy(out,ue_intel_dirs[j]);
                return 1;
            }
        return 0;
    }
    if (i != UE_STEAM_INDEX) {
        if (strlen(lib->dir) >= capacity || !ue_library_file(root, lib->dir, lib->name)) return 0;
        strcpy(out, lib->dir);
        return 1;
    }
    /* Only use an unambiguous SDK from this package. */
    char path[1024];
    struct stat st;
    int n = snprintf(path, sizeof(path), "%s/" UE_STEAM_DIR, root);
    if (n <= 0 || (size_t)n >= sizeof(path) || lstat(path, &st) || !S_ISDIR(st.st_mode)) return 0;
    DIR *dir = opendir(path);
    if (!dir) return 0;
    int found = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (!ue_sdk_version(e->d_name, strlen(e->d_name))) continue;
        char candidate[128];
        snprintf(candidate, sizeof(candidate), UE_STEAM_DIR "/%s/Win64", e->d_name);
        int k = snprintf(path, sizeof(path), "%s/%s", root, candidate);
        if (k <= 0 || (size_t)k >= sizeof(path)) continue;
        path[k-6] = 0;
        if (lstat(path, &st) || !S_ISDIR(st.st_mode)) continue;
        path[k-6] = '/';
        if (lstat(path, &st) || !S_ISDIR(st.st_mode) || !ue_library_file(root, candidate, lib->name)) continue;
        if (found || strlen(candidate) >= capacity) { found = 0; break; }
        strcpy(out, candidate);
        found = 1;
    }
    closedir(dir);
    return found;
}

static inline int ue_library_present(const char *root, unsigned i)
{
    char relative[128];
    return ue_library_dir(root, i, relative, sizeof(relative));
}

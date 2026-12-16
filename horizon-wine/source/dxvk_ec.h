/* A complete, independently installed ARM64EC DXVK package. The enabled
 * manifest becomes pending before entering Wine. A crash during initialization
 * leaves only the original AMD64 package selected on the next launch. */
#pragma once
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_EC_DIR "dxvk-ec-321"
#define NX_EC_ROOT WINE_DRIVE_C "/" NX_EC_DIR "/"
#define NX_EC_ENABLED NX_EC_ROOT "enabled"
#define NX_EC_PENDING NX_EC_ROOT "pending"
/* Mixed ARM64EC DXVK and x64 VKD3D use a separate opt-in and crash marker. */
#define NX_EC_VKD3D_ENABLED NX_EC_ROOT "enabled-vkd3d"
#define NX_EC_VKD3D_PENDING NX_EC_ROOT "pending-vkd3d"
enum nx_ec_mode { NX_EC_DXVK=1, NX_EC_VKD3D };
enum nx_ec_status { NX_EC_OFF, NX_EC_PENDING_BOOT, NX_EC_INCOMPLETE, NX_EC_LOCAL, NX_EC_READY };

static inline enum nx_ec_status nx_ec_begin(const char *target, enum nx_ec_mode mode)
{
    const char *enabled=mode==NX_EC_VKD3D ? NX_EC_VKD3D_ENABLED : NX_EC_ENABLED;
    const char *pending=mode==NX_EC_VKD3D ? NX_EC_VKD3D_PENDING : NX_EC_PENDING;
    static const char *const names[]={"d3d10core.dll","d3d11.dll","d3d8.dll","d3d9.dll","dxgi.dll"};
    char buf[1024];
    unsigned sizes[5];
    struct stat st;
    const char *slash=strrchr(target,'/');
    if (!access(pending,F_OK)) return NX_EC_PENDING_BOOT;
    FILE *f=fopen(enabled,"rb");
    if (!f) return NX_EC_OFF;
    int valid=fgets(buf,sizeof buf,f) &&
        sscanf(buf,"EC321 %u %u %u %u %u",sizes,sizes+1,sizes+2,sizes+3,sizes+4)==5;
    fclose(f);
    if (!valid) return NX_EC_INCOMPLETE;
    for (unsigned i=0;i<5;i++) {
        /* Do not mix a local graphics proxy with a different DXVK version. */
        if (slash) {
            if (snprintf(buf,sizeof buf,"%.*s/%s",(int)(slash-target),target,names[i])>=(int)sizeof buf ||
                !access(buf,F_OK)) return NX_EC_LOCAL;
        }
        snprintf(buf,sizeof buf,"%s%s",NX_EC_ROOT,names[i]);
        if (sizes[i]<4096 || stat(buf,&st) || !S_ISREG(st.st_mode) || st.st_size!=sizes[i])
            return NX_EC_INCOMPLETE;
    }
    return rename(enabled,pending) ? NX_EC_INCOMPLETE : NX_EC_READY;
}

static inline int nx_ec_confirm(unsigned presents, enum nx_ec_mode mode)
{
    if (presents<30) return 0;
    if (mode==NX_EC_VKD3D) return !rename(NX_EC_VKD3D_PENDING,NX_EC_VKD3D_ENABLED);
    return mode==NX_EC_DXVK && !rename(NX_EC_PENDING,NX_EC_ENABLED);
}

/* Run from a fresh temporary directory. */
#include <assert.h>
#include <stdlib.h>
#define WINE_DRIVE_C "."
#include "../source/dxvk_ec.h"

static void put(const char *path,const char *body)
{
    FILE *f=fopen(path,"wb");
    assert(f && fputs(body,f)>=0 && !fclose(f));
}

int main(void)
{
    char dir[]="test-dxvk-ec-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir) && !mkdir(NX_EC_DIR,0700));
    const char *target="./test.exe";
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_OFF);
    put(NX_EC_ENABLED,"bad");
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_INCOMPLETE);
    put(NX_EC_ENABLED,"EC321 4096 4096 4096 4096 4096");
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_INCOMPLETE);
    const char *names[]={"d3d10core.dll","d3d11.dll","d3d8.dll","d3d9.dll","dxgi.dll"};
    char buf[128];
    for(unsigned i=0;i<5;i++){
        snprintf(buf,sizeof buf,NX_EC_ROOT "%s",names[i]);
        put(buf,"dll");
        assert(!truncate(buf,4096));
    }
    put("dxgi.dll","override");
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_LOCAL);
    assert(!remove("dxgi.dll"));
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_READY);
    assert(nx_ec_begin(target,NX_EC_VKD3D)==NX_EC_OFF);
    put(NX_EC_VKD3D_ENABLED,"EC321 4096 4096 4096 4096 4096");
    assert(nx_ec_begin(target,NX_EC_VKD3D)==NX_EC_READY);
    assert(!nx_ec_confirm(29,NX_EC_VKD3D));
    assert(nx_ec_begin(target,NX_EC_VKD3D)==NX_EC_PENDING_BOOT);
    assert(nx_ec_confirm(30,NX_EC_VKD3D));
    assert(!access(NX_EC_VKD3D_ENABLED,F_OK));
    assert(!nx_ec_confirm(29,NX_EC_DXVK));
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_PENDING_BOOT);
    assert(nx_ec_confirm(30,NX_EC_DXVK));
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_READY);
    assert(nx_ec_confirm(100,NX_EC_DXVK));
    assert(!truncate(buf,4095));
    assert(nx_ec_begin(target,NX_EC_DXVK)==NX_EC_INCOMPLETE);
    puts("ARM64EC package checks, local overrides, crash fallback and rearming passed");
}

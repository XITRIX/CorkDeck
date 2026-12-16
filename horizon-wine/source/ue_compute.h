/* Launch-local defaults for UE packages using translated D3D12. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "launcher_ue_layout.h"

static inline int ue_has_setting(const char *ini, const char *key)
{
    size_t n = strlen(key);
    while (*ini)
    {
        while (*ini == ' ' || *ini == '\t') ++ini;
        if (!strncasecmp(ini, key, n)) return 1;
        ini = strchr(ini, '\n');
        if (!ini) break;
        ++ini;
    }
    return 0;
}

/* Require the project's own plugin path when the save folder differs
 * from the project. Never guess based on a title or a partial name. */
static inline int ue_compute_copy(const char *target, const char *local, const char *copy,
                                  char *original, size_t capacity)
{
    char root[512], project[256], marker[304];
    if (!ue_package(target,root,sizeof(root))) return 0;
    const char *folder = strrchr(root,'/');
    const char *leaf = strrchr(target,'/') + 1;
    size_t n = strlen(leaf) - (sizeof(UE_SUFFIX)-1);
    memcpy(project,leaf,n);
    project[n] = 0;
    snprintf(marker,sizeof(marker),"Paths=../../../%s/Plugins/",project);
    const char *compute = "r.ShaderPipelineCache.DoNotPrecompileComputePSO=1\r\n"
                          "r.PSOPrecache.GlobalComputeShaders=0\r\n";
    const char *names[] = {project,folder ? folder+1 : NULL};
    for (unsigned i=0; i<2; ++i)
    {
        if (!names[i] || !ue_project_name(names[i],strlen(names[i]))) continue;
        int len = snprintf(original,capacity,"%s/%s/Saved/Config/Windows/Engine.ini",local,names[i]);
        if (len <= 0 || (size_t)len >= capacity) continue;
        FILE *in = fopen(original,"rb");
        if (!in) continue;
        char *buf = malloc(65537);
        if (!buf) { fclose(in); return 0; }
        size_t used = fread(buf,1,65536,in);
        int valid = used && feof(in) && !ferror(in) && !memchr(buf,0,used);
        fclose(in);
        buf[used] = 0;
        if (!valid || !strstr(buf,"[Core.System]") || (i && !strstr(buf,marker)))
        { free(buf); return 0; }

        /* Respect existing pipeline settings even when a game saved the
         * previous launch defaults back into its own configuration. */
        if (ue_has_setting(buf,"[SystemSettings]") ||
            ue_has_setting(buf,"r.ShaderPipelineCache.DoNotPrecompileComputePSO") ||
            ue_has_setting(buf,"r.PSOPrecache.GlobalComputeShaders") ||
            ue_has_setting(buf,"r.PSOPrecaching") ||
            ue_has_setting(buf,"r.ShaderPipelineCache.Enabled"))
        { free(buf); return 0; }
        FILE *out = fopen(copy,"wb");
        int ok = out && fwrite(buf,1,used,out)==used &&
                 fputs("\r\n[SystemSettings]\r\n",out)>=0 && fputs(compute,out)>=0;
        free(buf);
        if (out && fclose(out)) ok = 0;
        return ok;
    }
    return 0;
}

#define _POSIX_C_SOURCE 200809L
#include "steam_local.h"
#include "steam_file.h"
#include "steam_settings.h"
#include "../system_language.h"
#include "../launcher_list.h"
#include <mbedtls/sha256.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const struct { const char *name,*hash,*previous_hashes[13]; size_t size; unsigned machine; } payloads[] = {
    {"steam_api.dll","0774aef3b2ac88861bae0a2fae7d7773c81b1a4203a6f37e9903cbd3232456ee",{"5fad9bfc8331c84a22af5631dff2656d78319a6746633e5b5bda1ca4cbc15d29","1260113ec622176e563bda3b077570008b1d9a1e086b9bc9fecdc86e4e51a2b3","916e26cb3786d2a3f74b36ae31f6e5997ae227fa6120e33b5f57c1cf3e95326c","9f142b8b5d915026907231635f3e9495fdbbcad139df967ac67ac0f1de1dbbb6","6c07b437415e6a36ef28a0b5a0b738469071b527a848e6fd9ae852d92daa0436","8de20d1249db83aca4236ce9b1ee685e7507b50d8f5b934125bd07e3039cd648","e5aa414897739634065da8f88595cb32543b95eafe62b508fa42c646ba0b8abe","d9aec7f1d5452d142ba1a6eb9ffa709f2e53caa93c0e8ede5ecc562d7a24f9f7","8e9087f2156aa7397e70b12cf87204123e72b4d18448e77e06dacaa3d7b49331","bc87cd5f712fc8d65ff06e69ac26ce450aec6daa435f2894934fbc5630bad155"},599040,0x14c},
    {"steam_api64.dll","75a98ce6cbd95a242b5c359d84a2e3054183076738218408e0952080994bae03",{"c3d031c2adb5b74fad02b32558a45e7cb9812536a7f4b0028e5bb305e59de301","b719a02db353c40c69f46bb6969be0b01f4c2aeba254eb93e5af5cb2772b9703","a1f26412e273d4a8f0c151b149f14b5f9a9847693c80a9666d1cb18761cd9bf0","f45dc3813465b69fec33b4a02ace851cfa3c10d2a399ec73f10c30857768c109","0564402e82e2844afb7fcc7a2dd8cde67226415207ded7a2a98401e37ef63467","667ff936d43d858d8690f0192dd8583be1a02b7fae152efa612f796e2db12ef7","02b2f2c7ac99b2ef2cbc6601882f43faefeb2812dd02b0004c5dc4ec5fb56197","e1c6aff3f88086fda769fe074b514f3ce8e01aa027515fda62d16739cd5a6fb7","dc061d912d5ce3933793002a2cd2e2391329768a3887eda724756f9e22a442e0","0503fc69e9ea089a59544b2279927215d5e15f0f9cdbb5988b41d76b7a323623","fa96bd051b9c74ebb753f786309dbbfb3a9e7c9236ad430bbc8869eb3f1e7010","d7bbb6abee6796742267cff9ed515b548864347e3700c60f8c337082c526c02e","a246cee2c9119ff901ed195e421470cdf3f14fc277ebc506aca8754444be8d6f"},602624,0x8664}
};
static int previous_payload(unsigned index,const char *hash) {
    for(unsigned i=0;i<sizeof(payloads[index].previous_hashes)/sizeof(payloads[index].previous_hashes[0]);++i){
        const char *previous=payloads[index].previous_hashes[i];
        if(previous&&!strcmp(hash,previous))return 1;
    }
    return 0;
}
static int join(char out[1024],const char *base,const char *leaf) {
    int n=snprintf(out,1024,"%s/%s",base,leaf);return n>0&&n<1024;
}
static int regular(const char *path) {
    struct stat s;return !lstat(path,&s)&&S_ISREG(s.st_mode);
}
static int kind(const char *path) {
    struct stat s;if(lstat(path,&s))return errno==ENOENT?0:-1;
    return S_ISREG(s.st_mode)?1:-1;
}
static int directories(const char *path) {
    char copy[1024];struct stat s;
    if(!path||strlen(path)>=sizeof(copy))return 0;
    strcpy(copy,path);
    for(char *p=copy+1;*p;++p)if(*p=='/'){
        *p=0;if(lstat(copy,&s)||!S_ISDIR(s.st_mode))return 0;*p='/';
    }
    return 1;
}
static int hash_file(const char *path,char hex[65]) {
    unsigned char buffer[16384],digest[32];size_t n;int ok=0;
    mbedtls_sha256_context sha;FILE *f;
    if(!directories(path)||!regular(path)||!(f=fopen(path,"rb")))return 0;
    mbedtls_sha256_init(&sha);
    if(mbedtls_sha256_starts_ret(&sha,0))goto done;
    while((n=fread(buffer,1,sizeof(buffer),f)))if(mbedtls_sha256_update_ret(&sha,buffer,n))goto done;
    if(ferror(f)||mbedtls_sha256_finish_ret(&sha,digest))goto done;
    for(int i=0;i<32;++i)snprintf(hex+2*i,3,"%02x",digest[i]);ok=1;
done:mbedtls_sha256_free(&sha);fclose(f);return ok;
}
static int matches(const char *path,unsigned index) {
    struct stat s;char hex[65];
    return !lstat(path,&s)&&S_ISREG(s.st_mode)&&(size_t)s.st_size==payloads[index].size&&
           hash_file(path,hex)&&!strcmp(hex,payloads[index].hash);
}
static unsigned machine(FILE *file,off_t size) {
    unsigned char data[64],header[6];
    if(size<64||fread(data,1,sizeof(data),file)!=sizeof(data)||memcmp(data,"MZ",2))return 0;
    uint32_t pe=(uint32_t)data[60]|(uint32_t)data[61]<<8|(uint32_t)data[62]<<16|(uint32_t)data[63]<<24;
    if(pe>size-6||fseeko(file,pe,SEEK_SET)||fread(header,1,6,file)!=6||
       memcmp(header,"PE\0\0",4)||fseeko(file,0,SEEK_SET))return 0;
    return header[4]|(unsigned)header[5]<<8;
}
/* The local Steam library is carried inside the application (assets/steamworks,
 * built from assets/steamworks/source) and is put on the card when the one
 * there is not this build's: nobody has to copy it beside the application.
 * Weak: the host tests are built without it. */
extern const unsigned char corkdeck_steam_api[] __attribute__((weak));
extern const size_t corkdeck_steam_api_size __attribute__((weak));
extern const unsigned char corkdeck_steam_api64[] __attribute__((weak));
extern const size_t corkdeck_steam_api64_size __attribute__((weak));
/* The same library in its client flavour, for a program that looks for a running
 * Steam client (assets/steamworks/steamclient-local.dll, same source). */
extern const unsigned char corkdeck_steam_client[] __attribute__((weak));
extern const size_t corkdeck_steam_client_size __attribute__((weak));
static int carried(const char *folder,const char *payload,unsigned index) {
    const unsigned char *data=index?corkdeck_steam_api64:corkdeck_steam_api;
    const size_t *size=index?&corkdeck_steam_api64_size:&corkdeck_steam_api_size;
    char temporary[1100];FILE *out;int ok;
    if(!data||!size||*size!=payloads[index].size)return 0;
    if(mkdir(folder,0777)&&errno!=EEXIST)return 0;
    snprintf(temporary,sizeof(temporary),"%s.corkdeck-part",payload);
    if(kind(temporary)<0||!(out=fopen(temporary,"wb")))return 0;
    ok=fwrite(data,1,*size,out)==*size&&!fflush(out)&&!fsync(fileno(out));
    if(fclose(out))ok=0;
    if(!ok||!steam_file_replace(temporary,payload)){unlink(temporary);return 0;}
    return matches(payload,index);
}
/* A language the program was given for itself: it goes over the installation's and the console's. */
static char game_language[32];
void steam_local_game_language(const char *steam_language) {
    snprintf(game_language,sizeof(game_language),"%s",steam_language&&steam_language_valid(steam_language)?steam_language:"");
}
static int config(const char *source,const char *destination,uint32_t app,uint64_t account,unsigned index,const char *language) {
    static const struct{const char *key,*prefix;} versions[]={
        {"user","SteamUser"},{"apps","STEAMAPPS_INTERFACE_VERSION"},{"utils","SteamUtils"},
        {"friends","SteamFriends"},{"client","SteamClient"},{"userstats","STEAMUSERSTATS_INTERFACE_VERSION"},
        {"remotestorage","STEAMREMOTESTORAGE_INTERFACE_VERSION"},{"screenshots","STEAMSCREENSHOTS_INTERFACE_VERSION"},{"matchmaking","SteamMatchMaking"},
        {"matchmakingservers","SteamMatchMakingServers"},{"networking","SteamNetworking"},{"gameserver","SteamGameServer"},
        /* Families the local library only answers "no" in: the version the game was built for
         * still decides how many functions the table has and what each takes. */
        {"ugc","STEAMUGC_INTERFACE_VERSION"},{"http","STEAMHTTP_INTERFACE_VERSION"},{"controller","SteamController"},{"inventory","STEAMINVENTORY_INTERFACE_V"},{"music","STEAMMUSIC_INTERFACE_VERSION"},{"musicremote","STEAMMUSICREMOTE_INTERFACE_VERSION"},{"video","STEAMVIDEO_INTERFACE_V"},{"applist","STEAMAPPLIST_INTERFACE_VERSION"},{"htmlsurface","STEAMHTMLSURFACE_INTERFACE_VERSION_"},{"unifiedmessages","STEAMUNIFIEDMESSAGES_INTERFACE_VERSION"},{"gameserverstats","SteamGameServerStats"},{"parentalsettings","STEAMPARENTALSETTINGS_INTERFACE_VERSION"},{"remoteplay","STEAMREMOTEPLAY_INTERFACE_VERSION"}
    };
    struct stat s;unsigned char *data=NULL;FILE *f=NULL,*out=NULL;char temp[1100];int ok=0;
    enum { count=sizeof(versions)/sizeof(*versions), chunk=65536 };
    size_t lengths[count],overlap=0,carry=0;
    char chosen[count][4]={{0}};
    if(!regular(source)||lstat(source,&s)||!(f=fopen(source,"rb")))return 0;
    if(machine(f,s.st_size)!=payloads[index].machine)goto done;
    for(size_t v=0;v<count;++v){
        lengths[v]=strlen(versions[v].prefix);
        if(lengths[v]+3>overlap)overlap=lengths[v]+3;
    }
    /* Retain every possible partial prefix + three digits until the NUL is available. */
    if(!(data=malloc(chunk+overlap)))goto done;
    for(off_t remaining=s.st_size;remaining>0;){
        size_t n=remaining>chunk?chunk:(size_t)remaining;
        if(fread(data+carry,1,n,f)!=n)goto done;
        remaining-=n;
        size_t total=carry+n,scan=remaining?total-overlap:total;
        for(size_t i=0;i<scan;++i){
            if(data[i]!='S')continue; /* All Steam interface names start with S. */
            for(size_t v=0;v<count;++v){
                size_t len=lengths[v];
                if(total-i<len+4||memcmp(data+i,versions[v].prefix,len))continue;
                const unsigned char *p=data+i+len;
                if(p[0]<'0'||p[0]>'9'||p[1]<'0'||p[1]>'9'||p[2]<'0'||p[2]>'9'||p[3])continue;
                if(memcmp(p,chosen[v],3)>0)memcpy(chosen[v],p,4);
            }
        }
        carry=total-scan;
        memmove(data,data+scan,carry);
    }
    snprintf(temp,sizeof(temp),"%s.part",destination);
    if(!directories(temp)||kind(temp)<0)goto done;
    if(!(out=fopen(temp,"wb")))goto done;
    if(fprintf(out,"[autorun]\napp_id=%u\nsteam_id=%llu\n",app,(unsigned long long)account)<0)goto done;
    if(fprintf(out,"language=%s\nui_language=%s\n",language,nx_system_language().steam)<0)goto done;
    for(size_t v=0;v<count;++v)
        if(chosen[v][0]&&fprintf(out,"%s=%s%s\n",versions[v].key,versions[v].prefix,chosen[v])<0)goto done;
    if(fflush(out)||fsync(fileno(out)))goto done;
    if(fclose(out)){out=NULL;goto done;}out=NULL;
    ok=steam_file_replace(temp,destination);
done:if(out)fclose(out);if(f)fclose(f);free(data);return ok;
}

int steam_local_prepare(const char *root,const char *executable,unsigned executable_machine) {
    char directory[1024],base[1024],marker[1024],line[256];uint32_t app=0;uint64_t owner=0;int registered=0;
    FILE *f;struct stat s;
    if(!root||!executable||strlen(executable)>=sizeof(directory)||!directories(executable))return STEAM_LOCAL_NONE;
    strcpy(directory,executable);char *slash=strrchr(directory,'/');if(!slash)return STEAM_LOCAL_NONE;*slash=0;
    strcpy(base,directory);
    for(unsigned depth=0;depth<8;++depth){
        if(!join(marker,base,"autorun-steam-install.ini"))return STEAM_LOCAL_CONFLICT;
        if(regular(marker))break;
        slash=strrchr(base,'/');if(!slash)return STEAM_LOCAL_NONE;*slash=0;
    }
    if(!regular(marker)||!(f=fopen(marker,"rb")))return STEAM_LOCAL_NONE;
    char language[32];snprintf(language,sizeof(language),"%s",nx_system_language().steam);
    while(fgets(line,sizeof(line),f)){
        unsigned long long id;
        if(!strcmp(line,"autorun_steam_install=1\n"))registered=1;
        else if(sscanf(line,"appid=%u",&app)==1){}
        else if(sscanf(line,"account=%llu",&id)==1)owner=(uint64_t)id;
        else if(!strncmp(line,"language=",9)){
            line[strcspn(line,"\r\n")]=0;
            if(steam_language_valid(line+9))snprintf(language,sizeof(language),"%s",line+9);
        }
    }
    fclose(f);if(!registered||!app||!owner)return STEAM_LOCAL_NONE;
    if(game_language[0])snprintf(language,sizeof(language),"%s",game_language);
    int found=0;
    for(unsigned index=0;index<2;++index){
        if(payloads[index].machine!=executable_machine)continue;
        char target[1024],backup[1100],source[1024],payload[1024],temporary[1100],settings[1024];
        if(!join(target,directory,payloads[index].name))return STEAM_LOCAL_CONFLICT;
        snprintf(backup,sizeof(backup),"%s.autorun-original",target);
        if(lstat(target,&s)){if(lstat(backup,&s))continue;if(!regular(backup)||rename(backup,target))return STEAM_LOCAL_CONFLICT;}
        if(!regular(target))return STEAM_LOCAL_CONFLICT;
        ++found;
        if(!join(source,root,"steamworks-local")||!join(payload,source,payloads[index].name)||
           (!matches(payload,index)&&!carried(source,payload,index)))return STEAM_LOCAL_PAYLOAD_MISSING;
        if(!join(settings,directory,"autorun-steam.ini"))return STEAM_LOCAL_CONFLICT;
        if(kind(settings)<0)return STEAM_LOCAL_CONFLICT;
        if(regular(backup)){
            char current[65],original[65];
            if(!hash_file(target,current)||!hash_file(backup,original))return STEAM_LOCAL_IO;
            if(!matches(target,index)&&strcmp(current,original)&&!previous_payload(index,current))return STEAM_LOCAL_CONFLICT;
        }else if(kind(backup)<0)return STEAM_LOCAL_CONFLICT;
        if(!config(regular(backup)?backup:target,settings,app,owner,index,language))return STEAM_LOCAL_IO;
        if(matches(target,index))continue;
        snprintf(temporary,sizeof(temporary),"%s.autorun-part",target);
        if(kind(temporary)<0)return STEAM_LOCAL_CONFLICT;
        FILE *in=fopen(payload,"rb"),*out=fopen(temporary,"wb");int ok=in&&out;unsigned char block[16384];size_t n;
        if(ok){while((n=fread(block,1,sizeof(block),in)))if(fwrite(block,1,n,out)!=n){ok=0;break;}if(ferror(in)||fflush(out)||fsync(fileno(out)))ok=0;}
        if(in)fclose(in);if(out&&fclose(out))ok=0;
        if(!ok||!matches(temporary,index)){unlink(temporary);return STEAM_LOCAL_IO;}
        if(!regular(backup)&&rename(target,backup)){unlink(temporary);return STEAM_LOCAL_IO;}
        if(!steam_file_replace(temporary,target)||!matches(target,index)){
            if(!regular(target))rename(backup,target);
            return STEAM_LOCAL_IO;
        }
    }
    return found?STEAM_LOCAL_READY:STEAM_LOCAL_NONE;
}

/* A launch backed by Valve's client must use the game's original Steam API.
 * Replace only a known CorkDeck DLL and keep its original backup intact. */
int steam_local_restore_original(const char *executable, unsigned executable_machine)
{
    char directory[1024], target[1024], backup[1100], temporary[1100], hash[65], copied[65];
    unsigned char *data;
    struct stat info;
    FILE *file;
    char *slash;
    unsigned int index;
    int ok;

    if (!executable || strlen(executable) >= sizeof(directory) || !directories(executable))
        return STEAM_LOCAL_NONE;
    strcpy(directory, executable);
    if (!(slash = strrchr(directory, '/'))) return STEAM_LOCAL_NONE;
    *slash = 0;
    for (index = 0; index < sizeof(payloads) / sizeof(payloads[0]); ++index)
        if (payloads[index].machine == executable_machine) break;
    if (index == sizeof(payloads) / sizeof(payloads[0])) return STEAM_LOCAL_NONE;
    if (!join(target, directory, payloads[index].name)) return STEAM_LOCAL_CONFLICT;
    if (kind(target) == 0) return STEAM_LOCAL_NONE;
    if (!hash_file(target, hash)) return STEAM_LOCAL_IO;
    if (strcmp(hash, payloads[index].hash) && !previous_payload(index, hash)) return STEAM_LOCAL_NONE;

    snprintf(backup, sizeof(backup), "%s.autorun-original", target);
    if (lstat(backup, &info) || !S_ISREG(info.st_mode) || info.st_size < 64)
        return STEAM_LOCAL_CONFLICT;
    if (!hash_file(backup, hash)) return STEAM_LOCAL_IO;
    if (!strcmp(hash, payloads[index].hash) || previous_payload(index, hash)) return STEAM_LOCAL_CONFLICT;
    file = fopen(backup, "rb");
    if (!file) return STEAM_LOCAL_IO;
    if (machine(file, info.st_size) != executable_machine)
    {
        fclose(file);
        return STEAM_LOCAL_CONFLICT;
    }

    snprintf(temporary, sizeof(temporary), "%s.corkdeck-original-part", target);
    enum { chunk = 65536 };
    if (!(data = malloc(chunk))) { fclose(file); return STEAM_LOCAL_IO; }
    FILE *out = fopen(temporary, "wbx");
    if (!out) { fclose(file); free(data); return STEAM_LOCAL_IO; }
    ok = 1;
    for (off_t left = info.st_size; left > 0; )
    {
        size_t n = left > chunk ? chunk : (size_t)left;
        if (fread(data, 1, n, file) != n || fwrite(data, 1, n, out) != n) { ok = 0; break; }
        left -= n;
    }
    if (fclose(file) || fflush(out) || fsync(fileno(out))) ok = 0;
    if (fclose(out)) ok = 0;
    free(data);
    if (ok) ok = hash_file(temporary, copied) && !strcmp(hash, copied) && steam_file_replace(temporary, target);
    if (!ok) { unlink(temporary); return STEAM_LOCAL_IO; }
    return STEAM_LOCAL_READY;
}

const char *steam_local_error(int result) {
    switch(result){
    case STEAM_LOCAL_PAYLOAD_MISSING:return "Verified local Steamworks DLLs are missing. Install the matching runtime component.";
    case STEAM_LOCAL_CONFLICT:return "Local Steamworks files conflict with existing files. Original DLLs were preserved.";
    default:return "Unable to prepare local Steamworks. Original DLL backups are preserved.";
    }
}

/* Separate opt-in Steam2 provider: genuine Steam.dll remains unchanged and the
 * client DLL has an explicit local-only filename. No title-name heuristics. */
static int legacy_matches(const char *path,size_t size,const char *hash) {
    struct stat s;char digest[65];
    return !lstat(path,&s)&&S_ISREG(s.st_mode)&&(size_t)s.st_size==size&&
           hash_file(path,digest)&&!strcmp(digest,hash);
}
static int legacy_number(const char *text,uint64_t limit,uint64_t *number) {
    if(!text||!*text)return 0;
    for(const char *p=text;*p;++p)if(*p<'0'||*p>'9')return 0;
    char *end;errno=0;unsigned long long value=strtoull(text,&end,10);
    if(errno||*end||!value||value>limit)return 0;
    *number=value;return 1;
}
static int legacy_word(unsigned char c) {
    return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c=='-';
}
/* A Steam2-era program is recognised by what its file is, never by its title:
 * the first-generation Steam wrapper keeps its encrypted loader in a ".bind"
 * section, and an unwrapped one names Steam.dll in plain or wide text. */
int steam_legacy_program(const char *executable) {
    static const char name[]="steam.dll";
    enum { NAME=sizeof(name)-1, KEEP=2*NAME+2, BLOCK=65536 };
    unsigned char *bytes;size_t have=0,n;uint64_t total=0;int found=0;FILE *f;
    if(!regular(executable)||!(f=fopen(executable,"rb")))return 0;
    if(!(bytes=malloc(KEEP+BLOCK))){fclose(f);return 0;}
    n=fread(bytes,1,4096,f);
    if(n>=64&&!memcmp(bytes,"MZ",2)){
        uint32_t pe=(uint32_t)bytes[60]|(uint32_t)bytes[61]<<8|(uint32_t)bytes[62]<<16|(uint32_t)bytes[63]<<24;
        if(pe<n&&n-pe>=24&&!memcmp(bytes+pe,"PE\0\0",4)){
            unsigned count=bytes[pe+6]|(unsigned)bytes[pe+7]<<8,optional=bytes[pe+20]|(unsigned)bytes[pe+21]<<8;
            for(size_t at=(size_t)pe+24+optional;count--&&at+40<=n;at+=40)
                if(!memcmp(bytes+at,".bind\0\0\0",8)){found=1;break;}
        }
    }
    have=n;
    /* Bounded: a program larger than this is not searched past its start. */
    while(!found&&have){
        for(size_t i=0;i+NAME<=have&&!found;++i){
            size_t k;
            for(k=0;k<NAME&&(bytes[i+k]|0x20)==(unsigned char)name[k];++k){}
            if(k==NAME&&(!i||!legacy_word(bytes[i-1])))found=1;
            if(found||i+2*NAME>have)continue;
            for(k=0;k<NAME&&(bytes[i+2*k]|0x20)==(unsigned char)name[k]&&!bytes[i+2*k+1];++k){}
            if(k==NAME&&(i<2||bytes[i-1]||!legacy_word(bytes[i-2])))found=1;
        }
        total+=have;if(found||total>(64u<<20))break;
        size_t keep=have<KEEP?have:KEEP;
        memmove(bytes,bytes+have-keep,keep);
        n=fread(bytes+keep,1,BLOCK,f);
        if(!n)break;
        have=keep+n;total-=keep;
    }
    free(bytes);fclose(f);return found;
}
#define STEAM_CLIENT_LOCAL_SIZE 636416u
/* The client flavour on the card is not this build's: the carried one is written
 * in its place, as the library is. */
static int legacy_carried(const char *root,const char *provider,const char *client,size_t size,const char *hash) {
    char parent[1024],temporary[1100];FILE *out;int ok;
    if(!corkdeck_steam_client||!&corkdeck_steam_client_size||corkdeck_steam_client_size!=size)return 0;
    if(!join(parent,root,"steamworks-local"))return 0;
    if((mkdir(parent,0777)&&errno!=EEXIST)||(mkdir(provider,0777)&&errno!=EEXIST))return 0;
    snprintf(temporary,sizeof(temporary),"%s.corkdeck-part",client);
    if(kind(temporary)<0||!(out=fopen(temporary,"wb")))return 0;
    ok=fwrite(corkdeck_steam_client,1,size,out)==size&&!fflush(out)&&!fsync(fileno(out));
    if(fclose(out))ok=0;
    if(!ok||!steam_file_replace(temporary,client)){unlink(temporary);return 0;}
    return legacy_matches(client,size,hash);
}
unsigned steam_install_app_id(const char *executable) {
    char base[1024],marker[1024],line[256];uint64_t app=0;FILE *f;struct stat s;int registered=0;
    if(!executable||strlen(executable)>=sizeof(base)||!directories(executable))return 0;
    strcpy(base,executable);
    for(unsigned depth=0;depth<9;++depth){
        char *slash=strrchr(base,'/');if(!slash)return 0;*slash=0;
        if(!join(marker,base,"autorun-steam-install.ini"))return 0;
        if(regular(marker))break;
    }
    if(!regular(marker)||lstat(marker,&s)||s.st_size>4096||!(f=fopen(marker,"rb")))return 0;
    while(fgets(line,sizeof(line),f)){
        line[strcspn(line,"\r\n")]=0;
        if(!strcmp(line,"autorun_steam_install=1"))registered=1;
        else if(!strncmp(line,"appid=",6)&&!legacy_number(line+6,UINT32_MAX,&app))app=0;
    }
    fclose(f);
    return registered?(unsigned)app:0;
}
#ifdef __SWITCH2__
#include "steam_engine_library.h"
#endif
int steam_legacy_prepare(const char *root,const char *executable,unsigned arch,
                         struct steam_legacy_context *context) {
    static const char steam_hash[]=STEAM_LEGACY_DLL_SHA256;
    static const char client_hash[]="04eff5c1e3efcedbef89b6824de810e4066744c1ac55dcc936ea1b28503bbc17";
    char directory[1024],base[1024],marker[1024],line[256],provider[1024],client[1024];
    char source[1024],target[1024],temp[1100],settings[1024],install_dos[256];
    uint64_t app=0,owner=0;int registered=0,optin=0,optout=0,invalid=0,seen_app=0,seen_owner=0;
    FILE *f;struct stat s;
    if(!context)return STEAM_LOCAL_CONFLICT;
    memset(context,0,sizeof(*context));
    if(!root||!executable||strlen(executable)>=sizeof(directory)||!directories(executable))return STEAM_LOCAL_NONE;
    strcpy(directory,executable);char *slash=strrchr(directory,'/');if(!slash)return STEAM_LOCAL_NONE;*slash=0;
    strcpy(base,directory);
    for(unsigned depth=0;depth<8;++depth){
        if(!join(marker,base,"autorun-steam-install.ini"))return STEAM_LOCAL_CONFLICT;
        if(regular(marker))break;
        slash=strrchr(base,'/');if(!slash)return STEAM_LOCAL_NONE;*slash=0;
    }
    if(!regular(marker)||lstat(marker,&s)||s.st_size>4096||!(f=fopen(marker,"rb")))return STEAM_LOCAL_NONE;
    while(fgets(line,sizeof(line),f)){
        if(!strchr(line,'\n')&&!feof(f)){invalid=1;break;}
        line[strcspn(line,"\r\n")]=0;
        if(!strcmp(line,"autorun_steam_install=1"))registered=1;
        else if(!strcmp(line,"legacy_local_client=1"))optin=1;
        else if(!strcmp(line,"legacy_local_client=0"))optout=1;
        else if(!strncmp(line,"appid=",6)){
            if(seen_app++||!legacy_number(line+6,UINT32_MAX,&app))invalid=1;
        }else if(!strncmp(line,"account=",8)){
            if(seen_owner++||!legacy_number(line+8,UINT64_MAX,&owner))invalid=1;
        }
    }
    if(ferror(f))invalid=1;fclose(f);
    if(!registered||optout)return STEAM_LOCAL_NONE;
    /* The marker may name the choice either way. Without one, the program's
     * own file decides; a Steam.dll already prepared beside it is that same
     * decision made by an earlier start and saves reading the program again. */
    if(!optin){
        if(arch!=0x14c||!join(target,directory,"Steam.dll"))return STEAM_LOCAL_NONE;
        if(!legacy_matches(target,STEAM_LEGACY_DLL_SIZE,steam_hash)&&!steam_legacy_program(executable))return STEAM_LOCAL_NONE;
    }
    if(invalid||!app||!owner||(owner>>56)!=1||((owner>>52)&15)!=1||
       ((owner>>32)&0xfffff)>4||!(uint32_t)owner||arch!=0x14c)return STEAM_LOCAL_CONFLICT;
    /* The registered marker's parent is the installation, not the DLL store or
     * the EXE's possibly nested bin directory. Both mappings must fit MAX_PATH. */
    if(!launcher_dos_path(base,install_dos,sizeof(install_dos))||
       !join(provider,root,"steamworks-local/legacy-client")||
       !join(client,provider,"steamclient-local.dll")||
       !launcher_dos_path(client,context->client_dos_path,sizeof(context->client_dos_path)))return STEAM_LOCAL_CONFLICT;
    if((!legacy_matches(client,STEAM_CLIENT_LOCAL_SIZE,client_hash)&&
        !legacy_carried(root,provider,client,STEAM_CLIENT_LOCAL_SIZE,client_hash))||!join(source,provider,"Steam.dll")||
       !legacy_matches(source,STEAM_LEGACY_DLL_SIZE,steam_hash)){
        memset(context,0,sizeof(*context));return STEAM_LOCAL_PAYLOAD_MISSING;
    }
    if(!join(target,directory,"Steam.dll"))return STEAM_LOCAL_CONFLICT;
    int target_kind=kind(target);
    if(target_kind<0||(target_kind==1&&!legacy_matches(target,STEAM_LEGACY_DLL_SIZE,steam_hash)))return STEAM_LOCAL_CONFLICT;
    if(!target_kind){
        snprintf(temp,sizeof(temp),"%s.autorun-legacy-part",target);
        if(kind(temp)!=0)return STEAM_LOCAL_CONFLICT;
        FILE *in=fopen(source,"rb"),*out=fopen(temp,"wb");int ok=in&&out;unsigned char bytes[16384];size_t n;
        if(ok){while((n=fread(bytes,1,sizeof(bytes),in)))if(fwrite(bytes,1,n,out)!=n){ok=0;break;}
            if(ferror(in)||fflush(out)||fsync(fileno(out)))ok=0;}
        if(in)fclose(in);if(out&&fclose(out))ok=0;
        if(!ok||!legacy_matches(temp,STEAM_LEGACY_DLL_SIZE,steam_hash)){unlink(temp);return STEAM_LOCAL_IO;}
        if(kind(target)!=0){unlink(temp);return STEAM_LOCAL_CONFLICT;}
        if(!steam_file_replace(temp,target)||!legacy_matches(target,STEAM_LEGACY_DLL_SIZE,steam_hash))return STEAM_LOCAL_IO;
    }
    if(!join(settings,provider,"autorun-steam.ini")||kind(settings)<0)return STEAM_LOCAL_CONFLICT;
    snprintf(temp,sizeof(temp),"%s.part",settings);
    if(kind(temp)!=0)return STEAM_LOCAL_CONFLICT;
    if(!(f=fopen(temp,"wb")))return STEAM_LOCAL_IO;
    int ok=fprintf(f,"[autorun]\nlocal_client_adapter=1\napp_id=%u\nsteam_id=%llu\ninstall_dir=%s\nlanguage=%s\nui_language=%s\n",
                   (unsigned)app,(unsigned long long)owner,install_dos,
                   game_language[0]?game_language:nx_system_language().steam,nx_system_language().steam)>0;
    if(fflush(f)||fsync(fileno(f)))ok=0;if(fclose(f))ok=0;
    if(!ok){unlink(temp);return STEAM_LOCAL_IO;}
    if(!steam_file_replace(temp,settings))return STEAM_LOCAL_IO;
    context->app_id=(unsigned)app;return STEAM_LOCAL_READY;
}

/* Steam engine: Valve's own client engine for a program whose protection asks for
 * the running Steam client and accepts only Valve's signed library. The files
 * come out of the package of Valve's current Windows client (the shell fetches
 * it); CorkDeck's small starter library, carried in the application, starts the
 * engine in the program before its entry point. */
extern const unsigned char corkdeck_steam_engine_init[] __attribute__((weak));
extern const size_t corkdeck_steam_engine_init_size __attribute__((weak));
extern const unsigned char corkdeck_engine_ntdll[] __attribute__((weak));
extern const size_t corkdeck_engine_ntdll_size __attribute__((weak));
extern const unsigned char corkdeck_engine_ntdll64[] __attribute__((weak));
extern const size_t corkdeck_engine_ntdll64_size __attribute__((weak));
extern const unsigned char corkdeck_steam_engine_init64[] __attribute__((weak));
extern const size_t corkdeck_steam_engine_init64_size __attribute__((weak));
const struct steam_engine_file steam_engine_files[STEAM_ENGINE_FILES]={
    {"steamclient.dll",21837464u,"7388369f247540f125e4f766952e66afff4f292d9f3c501ff5cc9bd5ba7e590e"},
    {"steamclient64.dll",26787480u,"669fa08e259277fbf5a1dfe15ce88afe734e89151194304b44d92f418dcc985b"},
    {"tier0_s.dll",347800u,"ff9cee82f4fc72e5a3edc564ae40f50e109f9f24060559ab47eff9d72c2c2bce"},
    {"tier0_s64.dll",888984u,"d52dab31d164fccae9f8b4e7e68cfbe1ccd3b9ec2db69b8225de412e46236c07"},
    {"vstdlib_s.dll",412312u,"e1484a48741580cfba9a66a2f7c6a2642895bd4e524141d2df3d3cc82ea1c7e3"},
    {"vstdlib_s64.dll",514200u,"d1b604121cc8aea3ad49e60a9ed861e8afdee873d4ac3ba509bbec7e5b9f18ab"}};
#ifdef __SWITCH2__
/* The service package is x86 even with the x64 client. Publish the executable
 * last and leave other versions untouched. */
const struct steam_engine_file steam_engine_service_files[STEAM_ENGINE_SERVICE_FILES] = {
    {"bin/service_minimum_versions.vdf",727u,"a75ecb06d45017d2289ec27dac9f418c6ef82a9352e012670a0c67161c25c52c"},
    {"bin/service_current_versions.vdf",808u,"a0fed3d7ab9458614d5b2b9f07263d2733d10d7b3d1b695605fe4d193849bb53"},
    {"bin/SteamService.dll",3793560u,"0022b4617c14a2f48a621dde15b5eb8371edefc6b0e1421a6dbe20307e6fc268"},
    {"bin/SteamService.exe",2966168u,"8c189276d72a1bccf299435ddb5dd7df8601552c90e247137539958586a520d1"}
};
int steam_engine_service_missing(const char *folder, int create_bin)
{
    char path[1024], hex[65];
    struct stat s;
    int missing = 0;
    if (!join(path, folder, "bin") || !directories(path)) return -1;
    if (create_bin && mkdir(path, 0777) && errno != EEXIST) return -1;
    if (lstat(path, &s)) return errno == ENOENT && !create_bin ? (1 << STEAM_ENGINE_SERVICE_FILES) - 1 : -1;
    if (!S_ISDIR(s.st_mode)) return -1;
    for (unsigned i = 0; i < STEAM_ENGINE_SERVICE_FILES; ++i) {
        const struct steam_engine_file *file = &steam_engine_service_files[i];
        if (!join(path, folder, file->name)) return -1;
        if (lstat(path, &s)) {
            if (errno != ENOENT) return -1;
            missing |= 1 << i;
        } else if (!S_ISREG(s.st_mode) || (uint64_t)s.st_size != file->size ||
                   !hash_file(path, hex) || strcmp(hex, file->sha256)) return -1;
    }
    return missing;
}

/* Optional modules from the same pinned client package. Keep this directory
 * out of the 32-bit loader and leave the game's own DLLs untouched. */
const struct steam_engine_file steam_engine_sdl64 = {
    "SDL3.dll",3062424u,"f12ff7a1666b3207ef70151565a052fea736547e1b470d2fa3281ee3190e39e6"
};
int steam_engine_sdl64_target(const char *folder,char target[1024],int create) {
    char bin[1024];struct stat s;
    if(!join(bin,folder,STEAM_ENGINE_BIN64))return 0;
    if(create&&mkdir(bin,0777)&&errno!=EEXIST)return 0;
    return !lstat(bin,&s)&&S_ISDIR(s.st_mode)&&join(target,bin,steam_engine_sdl64.name);
}
int steam_engine_sdl64_ready(const char *folder) {
    char target[1024],hex[65];struct stat s;
    return steam_engine_sdl64_target(folder,target,0)&&!lstat(target,&s)&&S_ISREG(s.st_mode)&&
           (uint64_t)s.st_size==steam_engine_sdl64.size&&hash_file(target,hex)&&!strcmp(hex,steam_engine_sdl64.sha256);
}
#endif
/* The first-generation and current Steam wrappers keep their loader in a
 * ".bind" section: recognised from the file, never from a title. */
int steam_engine_program(const char *executable) {
    unsigned char bytes[4096];size_t n;FILE *f;int found=0;
    if(!regular(executable)||!(f=fopen(executable,"rb")))return 0;
    n=fread(bytes,1,sizeof(bytes),f);fclose(f);
    if(n>=64&&!memcmp(bytes,"MZ",2)){
        uint32_t pe=(uint32_t)bytes[60]|(uint32_t)bytes[61]<<8|(uint32_t)bytes[62]<<16|(uint32_t)bytes[63]<<24;
        if(pe<n&&n-pe>=24&&!memcmp(bytes+pe,"PE\0\0",4)){
            unsigned count=bytes[pe+6]|(unsigned)bytes[pe+7]<<8,optional=bytes[pe+20]|(unsigned)bytes[pe+21]<<8;
            for(size_t at=(size_t)pe+24+optional;count--&&at+40<=n;at+=40)
                if(!memcmp(bytes+at,".bind\0\0\0",8)){found=1;break;}
        }
    }
    return found;
}
int steam_engine_folder(const char *root,char out[1024]) {
    char parent[1024];
    if(!join(parent,root,"steamworks-local")||!join(out,parent,"valve-client"))return 0;
    if((mkdir(parent,0777)&&errno!=EEXIST)||(mkdir(out,0777)&&errno!=EEXIST))return 0;
    return 1;
}
/* Ready when every file of Valve's has its size (each was checked by SHA-256
 * when it was taken out of the package) and the starter is this build's. */
/* The starter of one width, written beside Valve's files unless the same bytes are there. */
static int engine_starter(const char *folder,const char *name,const unsigned char *bytes,size_t size) {
    char file[1024],temporary[1100];struct stat s;FILE *out;int ok;
    if(!bytes||!size||!join(file,folder,name))return 0;
    if(!lstat(file,&s)&&S_ISREG(s.st_mode)&&(size_t)s.st_size==size){
        FILE *in=fopen(file,"rb");unsigned char *have;int same=0;
        if(in&&(have=malloc(size))){
            same=fread(have,1,size,in)==size&&!memcmp(have,bytes,size);
            free(have);
        }
        if(in)fclose(in);
        if(same)return 1;
    }
    snprintf(temporary,sizeof(temporary),"%s.corkdeck-part",file);
    if(!(out=fopen(temporary,"wb")))return 0;
    ok=fwrite(bytes,1,size,out)==size&&!fflush(out)&&!fsync(fileno(out));
    if(fclose(out))ok=0;
    if(!ok||!steam_file_replace(temporary,file)){unlink(temporary);return 0;}
    return 1;
}
int steam_engine_ready_for(const char *root,int sixty_four) {
    char folder[1024],file[1024];struct stat s;
    if(!steam_engine_folder(root,folder))return 0;
    for(unsigned i=0;i<STEAM_ENGINE_FILES;++i)
        if(!join(file,folder,steam_engine_files[i].name)||lstat(file,&s)||!S_ISREG(s.st_mode)||
           (uint64_t)s.st_size!=steam_engine_files[i].size)return 0;
    if(sixty_four){
        if(!join(file,folder,STEAM_ENGINE_NTDLL_FOLDER64)||(mkdir(file,0777)&&errno!=EEXIST)||
           !&corkdeck_engine_ntdll64_size||!engine_starter(file,"ntdll.dll",corkdeck_engine_ntdll64,corkdeck_engine_ntdll64_size))return 0;
        return &corkdeck_steam_engine_init64_size&&
               engine_starter(folder,STEAM_ENGINE_STARTER64,corkdeck_steam_engine_init64,corkdeck_steam_engine_init64_size);
    }
    if(!join(file,folder,STEAM_ENGINE_NTDLL_FOLDER)||(mkdir(file,0777)&&errno!=EEXIST)||
       !&corkdeck_engine_ntdll_size||!engine_starter(file,"ntdll.dll",corkdeck_engine_ntdll,corkdeck_engine_ntdll_size))return 0;
    return &corkdeck_steam_engine_init_size&&
           engine_starter(folder,STEAM_ENGINE_STARTER,corkdeck_steam_engine_init,corkdeck_steam_engine_init_size);
}

/* Host fixture for the actual Switch 2 vault path. HOS is mocked at its
 * filesystem boundary. No account data, console or network required. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../source/forwarder_launch.h"
#include "../source/steam/steam_session.h"
#include "../source/steam/steam_device_key.h"
typedef uint32_t Result;
typedef uint64_t u64;
typedef int64_t s64;
typedef int FsFile, FsFileSystem, FsSaveDataMetaInfo;
typedef struct { u64 application_id; int save_data_type,save_data_index; } FsSaveDataAttribute;
typedef struct { u64 save_data_size,journal_size,available_size,owner_id; int save_data_space_id; } FsSaveDataCreationInfo;
enum { FsSaveDataType_Device=3, FsSaveDataType_Cache=5, FsSaveDataSpaceId_User=1, FsOpenMode_Read=1, FsOpenMode_Write=2,
       FsReadOption_None=0, FsWriteOption_Flush=1 };
#define MAKERESULT(m,d) ((m)|((d)<<9))
#define R_VALUE(x) ((x)&0x3fffffu)
#define R_SUCCEEDED(x) (!(x))
#define R_FAILED(x) ((x)!=0)
static int present, provisioned, denied, create_error, write_error, commit_error, short_read, mismatch;
static unsigned char secret[32], pending[32];
static int creates, writes, opened, handles;
static int device_opens, legacy_present;
static Result cache_failure;
static Result fsOpenSaveDataFileSystem(FsFileSystem *fs,int space,const FsSaveDataAttribute *a) {
    assert(a->application_id==AUTORUN_TITLE_ID && !opened && !a->save_data_index);
    assert(space==FsSaveDataSpaceId_User);
    if(a->save_data_type==FsSaveDataType_Device){
        ++device_opens;
        if(!legacy_present)return 0x9b61a202u;
        ++opened;*fs=FsSaveDataType_Device;return 0;
    }
    assert(a->save_data_type==FsSaveDataType_Cache);
    if(denied)return 0x123;
    if(!present)return 0x98000000u|MAKERESULT(2,1002);
    if(cache_failure)return cache_failure;
    ++opened;*fs=FsSaveDataType_Cache;return 0;
}
static Result fsCreateSaveDataFileSystem(const FsSaveDataAttribute *a,const FsSaveDataCreationInfo *i,const FsSaveDataMetaInfo *m) {
    assert(a->application_id==AUTORUN_TITLE_ID && a->save_data_type==FsSaveDataType_Cache);
    assert(i->owner_id==AUTORUN_TITLE_ID && i->save_data_space_id==FsSaveDataSpaceId_User);
    assert(!present && !*m);
    ++creates;if(create_error)return 0x555;
    present=1;return 0;
}
static Result fsFsOpenFile(FsFileSystem *fs,const char *path,int mode,FsFile *file) {
    assert(opened && !handles);
    if(*fs==FsSaveDataType_Device){
        assert(mode==FsOpenMode_Read && !strcmp(path,"/steam-vault-v3.key"));
        *file=mode;++handles;return 0;
    }
    assert(*fs==FsSaveDataType_Cache && !strcmp(path,"/steam-vault-v4.key"));
    if(mode==FsOpenMode_Read && !provisioned)return 0x202;
    *file=mode;++handles;return 0;
}
static Result fsFsCreateFile(FsFileSystem *fs,const char *path,s64 size,int flags) {
    assert(*fs==FsSaveDataType_Cache && !provisioned && size==32 && !flags && !strcmp(path,"/steam-vault-v4.key"));
    return 0;
}
static Result fsFileWrite(FsFile *f,s64 off,const void *data,u64 len,int flags) {
    assert(*f==FsOpenMode_Write && !off && len==32 && flags==FsWriteOption_Flush);
    ++writes;if(write_error)return 0x666;
    memcpy(pending,data,len);return 0;
}
static Result fsFsCommit(FsFileSystem *fs) {
    assert(*fs && !handles);
    if(commit_error)return 0x777;
    memcpy(secret,pending,32);provisioned=1;return 0;
}
static Result fsFileGetSize(FsFile *f,s64 *size) {assert(*f==FsOpenMode_Read);*size=32;return 0;}
static Result fsFileRead(FsFile *f,s64 off,void *data,u64 len,int flags,u64 *count) {
    assert(*f==FsOpenMode_Read && !off && len==32 && !flags);
    memcpy(data,secret,len);*count=short_read?31:32;
    if(mismatch)((unsigned char *)data)[0]^=1;
    return 0;
}
static void fsFileClose(FsFile *file) {assert(*file && handles==1);--handles;}
static void fsFsClose(FsFileSystem *fs) {assert(*fs && opened==1 && !handles);--opened;}
#include "../source/steam/steam_device_key.c"
static int contains(const unsigned char *p,size_t n,const void *s,size_t size) {
    for(size_t i=0;i+size<=n;++i)if(!memcmp(p+i,s,size))return 1;
    return 0;
}
int main(void) {
    char dir[]="/tmp/corkdeck-device-XXXXXX",path[512],tmp[520];
    struct steam_auth a={.steam_id=UINT64_C(76561198000000000)},b={0};
    unsigned char buf[4300],first[4300],salt[16]={0},out[32]={0};
    const char *pass="synthetic local passphrase";
    strcpy(a.account_name,"fixture-account");
    strcpy(a.refresh_token,"e30.eyJzdWIiOiI3NjU2MTE5ODAwMDAwMDAwMCJ9.signature");
    assert(mkdtemp(dir));snprintf(path,sizeof(path),"%s/steam-session.vault",dir);
    snprintf(tmp,sizeof(tmp),"%s.tmp",path);
    assert(!steam_session_save(dir,pass,&a));
    assert(steam_console_key(3,salt,out,0)==STEAM_KEY_OPEN && !creates);
    assert(steam_console_key_result()==0x9b61a202u && device_opens==1);
    assert(steam_console_key(4,salt,out,0)==STEAM_KEY_CACHE_OPEN && !creates);
    denied=1;assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_CACHE_OPEN && !creates);
    assert(steam_console_key_result()==0x123);
    denied=0;create_error=1;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_CREATE);
    create_error=0;cache_failure=0x0961a202u;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_CACHE_REOPEN);
    assert(steam_console_key_result()==0x0961a202u && R_VALUE(0x0961a202u)==R_VALUE(0x9b61a202u));
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_CACHE_OPEN && creates==2 && !writes);
    assert(!steam_session_automatic(dir) && !steam_session_load(dir,pass,&b));
    cache_failure=0;write_error=1;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_WRITE);
    write_error=0;commit_error=1;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_COMMIT && !provisioned);
    commit_error=0;mismatch=1;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_VERIFY && access(tmp,F_OK));
    mismatch=0;short_read=1;
    assert(steam_session_save_automatic(dir,&a)==STEAM_KEY_READ);
    short_read=0;
    assert(!steam_session_automatic(dir) && !steam_session_load(dir,pass,&b));
    assert(!steam_session_save_automatic(dir,&a) && steam_session_automatic(dir));
    assert(!steam_session_load_automatic(dir,&b) && !strcmp(a.refresh_token,b.refresh_token));
    FILE *f=fopen(path,"rb");assert(f);size_t n=fread(first,1,sizeof(first),f);fclose(f);
    assert(n>56 && first[7]==4 && !contains(first,n,secret,32) && device_opens==1);
    unsigned char legacy[32],expected[32],label[40]="CorkDeck Steam vault v3";
    legacy_present=1;
    assert(!steam_console_key(3,salt,legacy,0) && !steam_console_key(4,salt,out,0));
    assert(!mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),secret,32,label,40,expected));
    assert(!memcmp(legacy,expected,32) && memcmp(legacy,out,32));
    assert(!contains(first,n,a.refresh_token,strlen(a.refresh_token)));
    assert(!contains(first,n,a.account_name,strlen(a.account_name)));
    assert(!steam_session_save_automatic(dir,&a) && writes==3);
    f=fopen(path,"r+b");assert(f && fread(buf,1,sizeof(buf),f)==n && memcmp(buf,first,n));
    secret[0]^=1;
    assert(steam_session_load_automatic(dir,&b)==3403 && !b.steam_id && !b.refresh_token[0]);
    secret[0]^=1;present=0;
    assert(steam_session_load_automatic(dir,&b)==STEAM_KEY_CACHE_OPEN && creates==2 && !b.steam_id);
    present=1;
    assert(!fseek(f,48,SEEK_SET) && fputc(buf[48]^1,f)!=EOF && !fclose(f));
    assert(steam_session_load_automatic(dir,&b)==3403 && !b.steam_id);
    assert(!steam_session_forget(dir) && !rmdir(dir) && !opened && !handles);
    puts("Switch 2 vault: 0x9b61a202, cache provisioning, denial, commit, readback, preserved v1, legacy v3, v4, wrong/missing key, tamper and logout passed");
}

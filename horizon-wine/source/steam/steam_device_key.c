#include "steam_device_key.h"
#include "steam_crypto.h"
#include "steam_wire.h"
#include <string.h>
#ifdef __SWITCH__
#include <switch.h>
#endif
#if defined(__SWITCH2__) || defined(STEAM_DEVICE_STORAGE_TEST)
#include "../forwarder_launch.h"
#include <mbedtls/md.h>
#include <stdatomic.h>

/* Never request application_id=0 (the game hosting homebrew). Specify
 * internal User space on both opens and creation, even for cache storage. */
static atomic_uint last_result;

unsigned steam_console_key_result(void)
{
    return atomic_load(&last_result);
}

static int missing(Result rc)
{
    return R_VALUE(rc) == MAKERESULT(2, 1) || R_VALUE(rc) == MAKERESULT(2, 1002);
}

static unsigned console_root(unsigned version, unsigned char key[32], int provision)
{
    const FsSaveDataAttribute attr = {
        .application_id = AUTORUN_TITLE_ID,
        .save_data_type = version == STEAM_VAULT_CACHE ? FsSaveDataType_Cache : FsSaveDataType_Device,
        .save_data_index = 0
    };
    const char *key_path = version == STEAM_VAULT_CACHE ? "/steam-vault-v4.key" : "/steam-vault-v3.key";
    FsFileSystem fs;
    FsFile file;
    s64 size = 0;
    u64 count = 0;
    unsigned error = version == STEAM_VAULT_CACHE ? STEAM_KEY_CACHE_OPEN : STEAM_KEY_OPEN;
    Result rc = fsOpenSaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
    provision = provision && version == STEAM_VAULT_CACHE;
    if (provision && missing(rc))
    {
        const FsSaveDataCreationInfo info = {
            .save_data_size = 0x100000, .journal_size = 0x40000, .available_size = 0x4000,
            .owner_id = AUTORUN_TITLE_ID, .save_data_space_id = FsSaveDataSpaceId_User
        };
        const FsSaveDataMetaInfo meta = {0};
        error = STEAM_KEY_CREATE;
        rc = fsCreateSaveDataFileSystem(&attr, &info, &meta);
        if (R_FAILED(rc)) goto done;
        error = STEAM_KEY_CACHE_REOPEN;
        rc = fsOpenSaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
    }
    if (R_FAILED(rc)) goto done;
    error = STEAM_KEY_READ;
    rc = fsFsOpenFile(&fs, key_path, FsOpenMode_Read, &file);
    if (provision && missing(rc))
    {
        error = STEAM_KEY_RANDOM;
        rc = 0;
        if (!steam_random(key, 32)) goto close;
        error = STEAM_KEY_WRITE;
        rc = fsFsCreateFile(&fs, key_path, 32, 0);
        if (R_FAILED(rc)) goto close;
        rc = fsFsOpenFile(&fs, key_path, FsOpenMode_Write, &file);
        if (R_FAILED(rc)) goto close;
        rc = fsFileWrite(&file, 0, key, 32, FsWriteOption_Flush);
        fsFileClose(&file);
        if (R_FAILED(rc)) goto close;
        error = STEAM_KEY_COMMIT;
        rc = fsFsCommit(&fs);
        if (R_SUCCEEDED(rc)) error = 0;
    }
    else if (R_SUCCEEDED(rc))
    {
        rc = fsFileGetSize(&file, &size);
        if (R_SUCCEEDED(rc) && size == 32)
            rc = fsFileRead(&file, 0, key, 32, FsReadOption_None, &count);
        fsFileClose(&file);
        if (R_SUCCEEDED(rc) && count == 32) error = 0;
    }
close:
    fsFsClose(&fs);
done:
    atomic_store(&last_result, rc);
    return error;
}

unsigned steam_console_key(unsigned version, const unsigned char salt[16], unsigned char out[32], int provision)
{
    unsigned char root[32] = {0};
    unsigned char input[40] = "CorkDeck Steam vault v3";
    unsigned error;
    memset(out, 0, 32);
    if (version != STEAM_VAULT_DEVICE && version != STEAM_VAULT_CACHE) return STEAM_KEY_DERIVE;
    if (version == STEAM_VAULT_CACHE) input[sizeof("CorkDeck Steam vault v")-1] = '4';
    error = console_root(version, root, provision);
    if (!error)
    {
        const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        unsigned nonzero = 0;
        for (size_t i = 0; i < sizeof(root); ++i) nonzero |= root[i];
        memcpy(input + 24, salt, 16);
        if (!nonzero || !md || mbedtls_md_hmac(md, root, sizeof(root), input, sizeof(input), out))
        {
            steam_secret_clear(out, 32);
            error = STEAM_KEY_DERIVE;
        }
    }
    steam_secret_clear(root, sizeof(root));
    return error;
}
#endif
#ifdef __SWITCH__
int steam_device_key(const unsigned char salt[16], unsigned char out[32])
{
    /* Public domain separation, not a software encryption key. SPL generation
     * 4 selects the stable 4.0.0 device master key; option bit 0 is device-unique.
     * Regenerate sealed KEK each time: sealed handles are boot-specific. */
    static const unsigned char source[16] = {'A','u','t','o','r','u','n','S','t','e','a','m','K','e','y','2'};
    unsigned char sealed[16] = {0}, label[32] = {0};
    u32 slot = 0;
    int locked = 0, ok = 0;
    Result rc;
    memset(out, 0, 32);
    rc = splCryptoInitialize();
    if (R_FAILED(rc)) return 0;
    rc = splCryptoGenerateAesKek(salt, 4, 1, sealed);
    if (R_FAILED(rc)) goto done;
    rc = splCryptoLockAesEngine(&slot);
    if (R_FAILED(rc)) goto done;
    locked = 1;
    rc = splCryptoLoadAesKey(sealed, source, slot);
    if (R_FAILED(rc)) goto done;
    memcpy(label, "Autorun Steam vault v2", 21);
    label[31] = 1;
    rc = splCryptoComputeCmac(label, sizeof(label), slot, out);
    if (R_FAILED(rc)) goto done;
    label[31] = 2;
    rc = splCryptoComputeCmac(label, sizeof(label), slot, out + 16);
    ok = R_SUCCEEDED(rc);
done:
    if (locked && R_FAILED(splCryptoUnlockAesEngine(slot))) ok = 0;
    splCryptoExit();
    steam_secret_clear(sealed, sizeof(sealed));
    steam_secret_clear(label, sizeof(label));
    if (!ok) steam_secret_clear(out, 32);
    return ok;
}
#elif !defined(STEAM_DEVICE_KEY_FIXTURE)
int steam_device_key(const unsigned char salt[16], unsigned char out[32])
{ (void)salt; memset(out, 0, 32); return 0; }
#endif

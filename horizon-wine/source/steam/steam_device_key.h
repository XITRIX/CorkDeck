#ifndef AUTORUN_STEAM_DEVICE_KEY_H
#define AUTORUN_STEAM_DEVICE_KEY_H
/* Device-bound derivation. Salt is public; output is ephemeral, never persisted.
 * Not app-isolated: privileged homebrew on this console can call the same SPL API. */
int steam_device_key(const unsigned char salt[16], unsigned char out[32]);
#if defined(__SWITCH2__) || defined(STEAM_DEVICE_STORAGE_TEST)
/* Existing v3 device saves are read only. New v4 vaults keep the root
 * in a separate internal cache. Only explicit saves may provision it. */
enum { STEAM_KEY_OPEN = 3410, STEAM_KEY_CREATE, STEAM_KEY_READ, STEAM_KEY_WRITE,
       STEAM_KEY_RANDOM, STEAM_KEY_DERIVE, STEAM_KEY_VERIFY, STEAM_KEY_CACHE_OPEN,
       STEAM_KEY_CACHE_REOPEN, STEAM_KEY_COMMIT };
enum { STEAM_VAULT_DEVICE = 3, STEAM_VAULT_CACHE = 4 };
unsigned steam_console_key(unsigned version, const unsigned char salt[16], unsigned char out[32], int provision);
unsigned steam_console_key_result(void);
#endif
#endif

#ifndef AUTORUN_STEAM_SESSION_H
#define AUTORUN_STEAM_SESSION_H
#include "steam_auth.h"
/* v1: local passphrase, PBKDF2-HMAC-SHA256 600,000 iterations.
 * v2: Switch SPL. v3: legacy Switch 2 device save. v4: internal CorkDeck cache.
 * All versions use AES-256-GCM, random salt/nonce.
 * No plaintext/hardcoded/SD-stored encryption key or persisted passphrase. */
int steam_session_present(const char *root);
/* Automatic unlock requires explicit opt-in. v1 stays passphrase-only. */
int steam_session_automatic(const char *root);
unsigned int steam_session_save_automatic(const char *root,const struct steam_auth *);
unsigned int steam_session_load_automatic(const char *root,struct steam_auth *);
int steam_session_passphrase_valid(const char *);
unsigned int steam_session_save(const char *root,const char *passphrase,const struct steam_auth *);
unsigned int steam_session_load(const char *root,const char *passphrase,struct steam_auth *);
unsigned int steam_session_forget(const char *root);
#endif

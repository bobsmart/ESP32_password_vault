#pragma once

// =============================================================================
//  vault.h — AES-256 encrypted credential store on the SD card
//
//  File: /passwords/vault.enc
//
//  Layout (all integers little-endian):
//      [0]  magic      8 bytes  "CYDPWM01"
//      [8]  iterations 4 bytes  PBKDF2 rounds
//      [12] salt      16 bytes  random, written once at creation
//      [28] iv        16 bytes  random, fresh on every save
//      [44] hmac      32 bytes  HMAC-SHA256(mac_key, bytes 0..43 || ciphertext)
//      [76] ciphertext          AES-256-CBC, PKCS#7 padded
//
//  Keys are never stored: PBKDF2-HMAC-SHA256(master, salt, iterations) produces
//  64 bytes, the first 32 are the AES key, the last 32 the HMAC key
//  (encrypt-then-MAC, so a corrupted or tampered file is rejected, not decrypted).
//
//  Plaintext format (one entry per line, tab separated):
//      name \t username \t password \t note \n
//
//  The decrypted plaintext lives only in RAM, is wiped with volatile writes on
//  lock(), and is never written anywhere except inside the ciphertext.
// =============================================================================

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAULT_DIR          "/passwords"
#define VAULT_FILE         "/passwords/vault.enc"

#define VAULT_MAX_ENTRIES  64
#define VAULT_NAME_LEN     40
#define VAULT_USER_LEN     64
#define VAULT_PASS_LEN     96
// Big enough to carry the note plus the last two rotated passwords
// ("prev: <password> | prev: <password>"), which is what the web UI appends.
#define VAULT_NOTE_LEN     96
#define VAULT_MASTER_MIN   6      // minimum master password length

typedef struct {
    char name[VAULT_NAME_LEN];
    char user[VAULT_USER_LEN];
    char pass[VAULT_PASS_LEN];
    char note[VAULT_NOTE_LEN];
} vault_entry_t;

// Mount the SD card and make sure /passwords exists
bool vault_storage_begin(void);
bool vault_storage_ok(void);

// Does an encrypted vault file exist already?
bool vault_exists(void);

// Create a new vault protected by `master`. Fails if one already exists.
bool vault_create(const char* master);

// Derive keys, verify the HMAC and decrypt into RAM. False on wrong password
// (or a tampered file - the two are not distinguished deliberately).
bool vault_unlock(const char* master);

// Wipe keys and plaintext from RAM
void vault_lock(void);
bool vault_is_unlocked(void);

// Wipe the decrypted buffer but keep the entry count (used after a failed HMAC)
int  vault_count(void);
const vault_entry_t* vault_get(int idx);

// Mutations require an unlocked vault. Each one re-encrypts and rewrites the file.
int  vault_add(const char* name, const char* user, const char* pass, const char* note);
bool vault_update(int idx, const vault_entry_t* e);
bool vault_remove(int idx);
bool vault_save(void);

// Append already-parsed entries (import) and write the file once.
// Returns how many were stored; stops at VAULT_MAX_ENTRIES.
int  vault_import_append(const vault_entry_t* entries, int n);

// Change the master password: re-derives keys, re-encrypts with a new salt + IV
bool vault_change_master(const char* new_master);

// Diagnostics
uint32_t vault_iterations(void);

// ---------------------------------------------------------------------------
//  PIN unlock
//
//  A 6-digit PIN is far weaker than the master password (10^6 candidates), so
//  what is stored on the card is NOT the master password but the two vault keys,
//  encrypted under a key derived from the PIN with PBKDF2 (20 000 rounds).
//  Even so, anyone holding the card can attack a short PIN offline, therefore:
//    * five wrong PINs on the device delete the PIN file (master password only)
//    * vault_pin_clear() removes it on demand
// ---------------------------------------------------------------------------
#define VAULT_PIN_LEN   6
#define VAULT_PIN_FILE  "/passwords/unlock.pin"
#define VAULT_PIN_MAX_TRIES 5

bool vault_pin_enabled(void);
int  vault_pin_attempts_left(void);

// Create/replace the PIN. Requires an unlocked vault (the keys are what gets
// encrypted). PIN must be exactly 6 digits.
bool vault_pin_set(const char* pin);

// Unlock using the PIN alone
bool vault_pin_unlock(const char* pin);

// Remove the PIN file (does not touch the vault)
bool vault_pin_clear(void);

// Human-readable reason for the last failure ("ok" when there was none)
const char* vault_last_error(void);

// Retry mounting the card (used when one is inserted after boot)
bool vault_storage_retry(void);

// Idle tracking for the auto-lock: any interaction (touch or an authenticated web
// request) calls vault_touch(); the UI locks the vault when vault_idle_ms() exceeds
// its threshold.
void     vault_touch(void);
uint32_t vault_idle_ms(void);

#ifdef __cplusplus
}
#endif

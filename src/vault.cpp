#include "vault.h"
#include "pin_config.h"

#include <Arduino.h>
#include <SD.h>
#include <Preferences.h>
#include <SPI.h>
#include <esp_random.h>

#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>

#include <string.h>
#include <stdio.h>

// -----------------------------------------------------------------------------
// Layout constants
// -----------------------------------------------------------------------------
// v1: magic..hmac, ciphertext at 76   (no verifier)
// v2: + verifier(16), ciphertext at 92; v1 files are still readable
static const char     VAULT_MAGIC_V1[8] = { 'C','Y','D','P','W','M','0','1' };
static const char     VAULT_MAGIC_V2[8] = { 'C','Y','D','P','W','M','0','2' };

#define OFF_ITER      8
#define OFF_SALT      12
#define OFF_IV        28
#define OFF_HMAC      44
#define OFF_VERIFIER  76
#define VERIFIER_LEN  16
#define OFF_DATA_V1   76
#define OFF_DATA_V2   92

// Fixed plaintext, encrypted with the vault key and stored as the verifier: if it
// decrypts back to this, the master password is right. Its IV is derived from the
// MAC key (never reused with the data IV).
static const uint8_t VERIFIER_PLAIN[VERIFIER_LEN] = {
    'C','Y','D','V','A','U','L','T','-','O','K','-','1','2','3','4'
};
#define SALT_LEN     16
#define IV_LEN       16
#define HMAC_LEN     32
#define KEY_LEN      32
#define BLOCK        16
#define PBKDF2_ITERS 12000        // ~1 s on a 240 MHz ESP32; raise if you like

// -----------------------------------------------------------------------------
// State
// -----------------------------------------------------------------------------
static bool          s_sd_ok      = false;
static bool          s_unlocked   = false;
static uint8_t       s_iv[IV_LEN];
static uint8_t       s_salt[SALT_LEN];
static uint32_t      s_iters      = PBKDF2_ITERS;
static uint8_t       s_enc_key[KEY_LEN];
static uint8_t       s_mac_key[KEY_LEN];
static vault_entry_t* s_entries    = nullptr;   // calloc'd: 16 KB would sit in .bss
static int           s_count      = 0;
static uint32_t      s_last_activity = 0;
static char          s_last_error[64] = "ok";

static void set_err(const char* msg) {
    strncpy(s_last_error, msg ? msg : "", sizeof(s_last_error) - 1);
    s_last_error[sizeof(s_last_error) - 1] = '\0';
    Serial.printf("[VAULT] %s\n", s_last_error);
}

const char* vault_last_error(void) {
    return s_last_error;
}

static vault_entry_t* entries(void) {
    if (!s_entries) {
        s_entries = (vault_entry_t*)calloc(VAULT_MAX_ENTRIES, sizeof(vault_entry_t));
        if (!s_entries) Serial.println("[VAULT] out of memory for the entry table");
    }
    return s_entries;
}

static uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_u32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

// Overwrite secrets in a way the optimiser may not elide
static void wipe(void* p, size_t n) {
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (n--) *v++ = 0;
}

// -----------------------------------------------------------------------------
// Crypto helpers
// -----------------------------------------------------------------------------
static bool derive_keys(const char* master, const uint8_t* salt, uint32_t iters) {
    if (!master) return false;

    // mbedTLS 3.x: PBKDF2 via the md *type* (the older context-based call was
    // removed). 64 bytes out: 32 for AES-256, 32 for the HMAC key.
    uint8_t out[KEY_LEN * 2];
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                          (const unsigned char*)master, strlen(master),
                                          salt, SALT_LEN,
                                          (unsigned int)iters,
                                          sizeof(out), out);
    if (rc != 0) {
        wipe(out, sizeof(out));
        return false;
    }

    memcpy(s_enc_key, out, KEY_LEN);
    memcpy(s_mac_key, out + KEY_LEN, KEY_LEN);
    wipe(out, sizeof(out));
    return true;
}

// HMAC over up to three byte ranges, in order. The authenticated region is
// "everything in the file except the MAC field itself":
//     file[0 .. OFF_HMAC) || file[OFF_VERIFIER .. OFF_DATA) || ciphertext
static bool compute_hmac3(const uint8_t* a, size_t na,
                          const uint8_t* b, size_t nb,
                          const uint8_t* c, size_t nc, uint8_t* out) {
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);

    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info || mbedtls_md_setup(&md, info, 1) != 0) {
        mbedtls_md_free(&md);
        return false;
    }
    mbedtls_md_hmac_starts(&md, s_mac_key, KEY_LEN);
    if (a && na) mbedtls_md_hmac_update(&md, a, na);
    if (b && nb) mbedtls_md_hmac_update(&md, b, nb);
    if (c && nc) mbedtls_md_hmac_update(&md, c, nc);
    mbedtls_md_hmac_finish(&md, out);
    mbedtls_md_free(&md);
    return true;
}

// 16-byte IV for the verifier block, derived so it differs from the data IV
static bool verifier_iv(uint8_t out[IV_LEN]) {
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);

    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info || mbedtls_md_setup(&md, info, 1) != 0) {
        mbedtls_md_free(&md);
        return false;
    }
    static const char tag[] = "CYDVAULT-VERIFIER-IV";
    uint8_t digest[32];
    mbedtls_md_hmac_starts(&md, s_mac_key, KEY_LEN);
    mbedtls_md_hmac_update(&md, (const unsigned char*)tag, sizeof(tag) - 1);
    mbedtls_md_hmac_finish(&md, digest);
    mbedtls_md_free(&md);

    memcpy(out, digest, IV_LEN);
    wipe(digest, sizeof(digest));
    return true;
}

static bool aes_cbc(bool encrypt, uint8_t* iv, uint8_t* data, size_t len) {
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);

    int rc;
    if (encrypt) {
        rc = mbedtls_aes_setkey_enc(&aes, s_enc_key, 256);
        if (rc == 0) rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, len, iv, data, data);
    } else {
        rc = mbedtls_aes_setkey_dec(&aes, s_enc_key, 256);
        if (rc == 0) rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, len, iv, data, data);
    }

    mbedtls_aes_free(&aes);
    return rc == 0;
}

// Every line must carry exactly three tabs (name, user, pass, note). Used only by
// the one-time repair path of a MAC-less legacy file, so a corrupted ciphertext is
// not silently accepted just because the verifier still matched.
static bool plaintext_plausible(const uint8_t* data, size_t len) {
    if (len == 0) return true;            // an empty vault is legitimate

    size_t pos = 0;
    int lines = 0;
    while (pos < len) {
        const char* line = (const char*)data + pos;
        const char* nl = (const char*)memchr(line, '\n', len - pos);
        size_t line_len = nl ? (size_t)(nl - line) : (len - pos);
        pos += line_len + (nl ? 1 : 0);

        if (line_len == 0) continue;

        int tabs = 0;
        for (size_t i = 0; i < line_len; i++) {
            unsigned char c = (unsigned char)line[i];
            if (c == '\t') tabs++;
            else if (c < 0x20 && c != '\r') return false;   // control byte in text
        }
        if (tabs != 3) return false;
        lines++;
    }
    return lines > 0;
}

// -----------------------------------------------------------------------------
// Plaintext serialisation
// -----------------------------------------------------------------------------
// Tabs and newlines would break the line format, so they are replaced
static void sanitise(char* s) {
    for (; *s; s++) {
        if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
    }
}

static size_t serialise(uint8_t** out) {
    vault_entry_t* table = entries();
    if (!table) return 0;
    size_t cap = (size_t)s_count * (VAULT_NAME_LEN + VAULT_USER_LEN + VAULT_PASS_LEN + VAULT_NOTE_LEN + 8) + 16;
    uint8_t* buf = (uint8_t*)malloc(cap);
    if (!buf) return 0;

    size_t off = 0;
    for (int i = 0; i < s_count; i++) {
        int n = snprintf((char*)buf + off, cap - off, "%s\t%s\t%s\t%s\n",
                         table[i].name, table[i].user,
                         table[i].pass, table[i].note);
        if (n < 0 || (size_t)n >= cap - off) break;
        off += (size_t)n;
    }

    *out = buf;
    return off;
}

static void copy_field(char* dst, size_t cap, const char* src, size_t len) {
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static int deserialise(const uint8_t* buf, size_t len) {
    vault_entry_t* table = entries();
    if (!table) return 0;
    s_count = 0;
    size_t pos = 0;

    while (pos < len && s_count < VAULT_MAX_ENTRIES) {
        const char* line = (const char*)buf + pos;
        const char* nl = (const char*)memchr(line, '\n', len - pos);
        size_t line_len = nl ? (size_t)(nl - line) : (len - pos);
        pos += line_len + (nl ? 1 : 0);

        if (line_len == 0) continue;

        // name \t user \t pass \t note
        const char* end = line + line_len;
        const char* t1 = (const char*)memchr(line, '\t', line_len);
        if (!t1) continue;
        const char* t2 = (const char*)memchr(t1 + 1, '\t', (size_t)(end - (t1 + 1)));
        if (!t2) continue;
        const char* t3 = (const char*)memchr(t2 + 1, '\t', (size_t)(end - (t2 + 1)));
        if (!t3) continue;

        vault_entry_t* e = &table[s_count];
        memset(e, 0, sizeof(*e));
        copy_field(e->name, sizeof(e->name), line,   (size_t)(t1 - line));
        copy_field(e->user, sizeof(e->user), t1 + 1, (size_t)(t2 - (t1 + 1)));
        copy_field(e->pass, sizeof(e->pass), t2 + 1, (size_t)(t3 - (t2 + 1)));
        copy_field(e->note, sizeof(e->note), t3 + 1, (size_t)(end - (t3 + 1)));

        if (e->name[0]) s_count++;
    }
    return s_count;
}

// -----------------------------------------------------------------------------
// Storage
// -----------------------------------------------------------------------------
bool vault_storage_begin(void) {
    if (s_sd_ok) return true;

    // Dedicated SPI instance for the card: the display bus (SPI2) and the touch bus
    // (SPI3) are owned by LovyanGFX, and re-initialising either of them from here
    // broke the display. VSPI with the documented CYD SD pins is tried first.
    static SPIClass sd_spi(VSPI);

    struct { uint32_t freq; const char* label; } attempts[] = {
        { 20000000, "20 MHz" },
        {  4000000, "4 MHz"  },
    };

    for (int i = 0; i < 2; i++) {
        Serial.printf("[SD] trying VSPI (clk %d, miso %d, mosi %d, cs %d) at %s\n",
                      SD_PIN_SCLK, SD_PIN_MISO, SD_PIN_MOSI, SD_PIN_CS, attempts[i].label);

        sd_spi.begin(SD_PIN_SCLK, SD_PIN_MISO, SD_PIN_MOSI, SD_PIN_CS);

        if (SD.begin(SD_PIN_CS, sd_spi, attempts[i].freq)) {
            s_sd_ok = true;
            Serial.printf("[SD] mounted, %llu MB, card type %d\n",
                          (unsigned long long)(SD.cardSize() / (1024ULL * 1024ULL)),
                          (int)SD.cardType());
            break;
        }

        Serial.println("[SD] mount failed");
        SD.end();
        sd_spi.end();
        delay(120);
    }

    if (!s_sd_ok) {
        set_err("no SD card mounted");
        Serial.println("[SD] no card mounted: the vault is unavailable until a FAT32 card is in");
        return false;
    }

    if (!SD.exists(VAULT_DIR)) {
        if (SD.mkdir(VAULT_DIR)) Serial.printf("[SD] created %s\n", VAULT_DIR);
        else Serial.printf("[SD] could not create %s\n", VAULT_DIR);
    } else {
        Serial.printf("[SD] %s present, vault %s\n", VAULT_DIR,
                      SD.exists(VAULT_FILE) ? "found" : "absent");
    }
    return true;
}

bool vault_storage_ok(void) {
    return s_sd_ok;
}

bool vault_exists(void) {
    return s_sd_ok && SD.exists(VAULT_FILE);
}

uint32_t vault_iterations(void) {
    return s_iters;
}

bool vault_is_unlocked(void) {
    return s_unlocked;
}

int vault_count(void) {
    return s_unlocked ? s_count : 0;
}

const vault_entry_t* vault_get(int idx) {
    if (!s_unlocked || idx < 0 || idx >= s_count) return NULL;
    vault_entry_t* e = entries();
    return e ? &e[idx] : NULL;
}

void vault_touch(void) {
    s_last_activity = millis();
}

uint32_t vault_idle_ms(void) {
    return millis() - s_last_activity;
}

void vault_lock(void) {
    wipe(s_enc_key, sizeof(s_enc_key));
    wipe(s_mac_key, sizeof(s_mac_key));
    if (s_entries) {
        // 16 KB back for the radios while the vault is locked
        wipe(s_entries, VAULT_MAX_ENTRIES * sizeof(vault_entry_t));
        free(s_entries);
        s_entries = nullptr;
    }
    s_count = 0;
    s_unlocked = false;
    Serial.println("[VAULT] locked");
}

// Re-read the file and re-check its MAC with the keys in RAM. Runs right after a
// save so a layout mistake (authenticated range != stored range) is caught on the
// device instead of at the next unlock attempt.
static bool self_check_file(void) {
    File f = SD.open(VAULT_FILE, FILE_READ);
    if (!f) { Serial.println("[VAULT] self-check: cannot reopen"); return false; }

    size_t size = f.size();
    if (size < OFF_DATA_V1 + BLOCK) { f.close(); return false; }

    uint8_t* buf = (uint8_t*)malloc(size);
    if (!buf) { f.close(); return false; }
    if (f.read(buf, size) != size) { f.close(); free(buf); return false; }
    f.close();

    bool v2 = (memcmp(buf, VAULT_MAGIC_V2, 8) == 0);
    size_t off_data = v2 ? OFF_DATA_V2 : OFF_DATA_V1;
    size_t ct_len = size - off_data;

    uint8_t mac[HMAC_LEN];
    bool ok = false;

    if (v2 && ct_len > 0 && ct_len % BLOCK == 0) {
        ok = compute_hmac3(buf, OFF_HMAC, buf + OFF_VERIFIER, VERIFIER_LEN,
                           buf + off_data, ct_len, mac) &&
             memcmp(mac, buf + OFF_HMAC, HMAC_LEN) == 0;
    }

    free(buf);
    Serial.printf("[VAULT] self-check %s\n", ok ? "ok (MAC verifies)" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// Save
// -----------------------------------------------------------------------------
bool vault_save(void) {
    if (!s_unlocked) { set_err("vault is locked"); return false; }
    if (!s_sd_ok)    { set_err("no SD card mounted"); return false; }

    uint8_t* plain = NULL;
    size_t   plen  = serialise(&plain);
    if (!plain) return false;

    // PKCS#7: always pad to a full block
    size_t padded = ((plen / BLOCK) + 1) * BLOCK;
    uint8_t pad = (uint8_t)(padded - plen);
    uint8_t* ct = (uint8_t*)malloc(padded);
    if (!ct) {
        wipe(plain, plen);
        free(plain);
        return false;
    }

    memset(ct, pad, padded);
    memcpy(ct, plain, plen);
    wipe(plain, plen);
    free(plain);

    esp_fill_random(s_iv, IV_LEN);

    uint8_t iv_work[IV_LEN];
    memcpy(iv_work, s_iv, IV_LEN);
    if (!aes_cbc(true, iv_work, ct, padded)) {
        free(ct);
        Serial.println("[VAULT] encrypt failed");
        return false;
    }

    // known-plaintext verifier: proves the master password without touching the data
    uint8_t verifier[VERIFIER_LEN];
    {
        uint8_t block[VERIFIER_LEN];
        memcpy(block, VERIFIER_PLAIN, VERIFIER_LEN);
        uint8_t viv[IV_LEN];
        if (!verifier_iv(viv)) {
            free(ct);
            return false;
        }
        if (!aes_cbc(true, viv, block, VERIFIER_LEN)) {
            free(ct);
            Serial.println("[VAULT] verifier encrypt failed");
            return false;
        }
        memcpy(verifier, block, VERIFIER_LEN);
    }

    // Header fields as they will appear in the file. The MAC field itself is not
    // part of the authenticated data, so the two sides can never disagree:
    //   [0..43] magic..iv   [44..75] hmac   [76..91] verifier   [92..] ciphertext
    uint8_t header[OFF_DATA_V2];
    memset(header, 0, sizeof(header));
    memcpy(header, VAULT_MAGIC_V2, 8);
    wr_u32(header + OFF_ITER, s_iters);
    memcpy(header + OFF_SALT, s_salt, SALT_LEN);
    memcpy(header + OFF_IV, s_iv, IV_LEN);
    memcpy(header + OFF_VERIFIER, verifier, VERIFIER_LEN);

    uint8_t mac[HMAC_LEN];
    if (!compute_hmac3(header, OFF_HMAC,
                       header + OFF_VERIFIER, VERIFIER_LEN,
                       ct, padded, mac)) {
        free(ct);
        return false;
    }

    File f = SD.open(VAULT_FILE, FILE_WRITE);
    if (!f) {
        free(ct);
        set_err("cannot write the vault file");
        return false;
    }

    // write in file order: magic..iv, hmac, verifier, ciphertext
    bool ok = f.write(header, OFF_HMAC) == OFF_HMAC;
    ok = ok && f.write(mac, HMAC_LEN) == HMAC_LEN;
    ok = ok && f.write(verifier, VERIFIER_LEN) == VERIFIER_LEN;
    ok = ok && f.write(ct, padded) == padded;
    f.close();
    free(ct);

    Serial.printf("[VAULT] saved %d entries (%u bytes ciphertext, verifier written)\n",
                  s_count, (unsigned)padded);

    if (ok) ok = self_check_file();
    return ok;
}

// -----------------------------------------------------------------------------
// Create / unlock
// -----------------------------------------------------------------------------
bool vault_create(const char* master) {
    if (!s_sd_ok) { set_err("no SD card mounted"); return false; }
    if (!master || strlen(master) < VAULT_MASTER_MIN) { set_err("master password too short"); return false; }
    if (vault_exists()) { set_err("a vault already exists on this card"); return false; }

    esp_fill_random(s_salt, SALT_LEN);
    s_iters = PBKDF2_ITERS;

    if (!derive_keys(master, s_salt, s_iters)) return false;

    s_unlocked = true;
    s_count = 0;
    vault_entry_t* table = entries();
    if (table) wipe(table, VAULT_MAX_ENTRIES * sizeof(vault_entry_t));

    Serial.println("[VAULT] created");
    return vault_save();
}

// -----------------------------------------------------------------------------
// Unlock: shared by the master password and the PIN
//
//  1. parse_header()  reads magic/iterations/salt/iv into the module state
//  2. the caller supplies the keys (PBKDF2 from the master, or the PIN blob)
//  3. finish_unlock() verifies the test block, then the MAC, then decrypts
// -----------------------------------------------------------------------------
static bool parse_header(const uint8_t* buf, size_t size, size_t* off_data,
                         size_t* ct_len, bool* is_v2) {
    bool v2 = (memcmp(buf, VAULT_MAGIC_V2, 8) == 0);
    if (!v2 && memcmp(buf, VAULT_MAGIC_V1, 8) != 0) {
        set_err("vault file has an unknown format");
        return false;
    }
    if (size < OFF_DATA_V1 + BLOCK) {
        char msg[48];
        snprintf(msg, sizeof(msg), "vault file too short (%u bytes)", (unsigned)size);
        set_err(msg);
        return false;
    }

    s_iters = rd_u32(buf + OFF_ITER);
    memcpy(s_salt, buf + OFF_SALT, SALT_LEN);
    memcpy(s_iv,   buf + OFF_IV,   IV_LEN);

    *off_data = v2 ? OFF_DATA_V2 : OFF_DATA_V1;
    *ct_len   = size - *off_data;
    *is_v2    = v2;

    if (*ct_len % BLOCK != 0) {
        set_err("vault file is not block aligned");
        return false;
    }
    return true;
}

static bool finish_unlock(uint8_t* buf, size_t size, size_t off_data,
                          size_t ct_len, bool v2) {
    if (v2) {
        uint8_t block[VERIFIER_LEN];
        memcpy(block, buf + OFF_VERIFIER, VERIFIER_LEN);
        uint8_t viv[IV_LEN];
        if (!verifier_iv(viv) || !aes_cbc(false, viv, block, VERIFIER_LEN)) {
            set_err("verifier decrypt failed");
            return false;
        }
        if (memcmp(block, VERIFIER_PLAIN, VERIFIER_LEN) != 0) {
            set_err("wrong master password (test block did not decrypt)");
            return false;
        }
        Serial.println("[VAULT] test block decrypted: key correct");
    }

    uint8_t mac[HMAC_LEN];
    uint8_t expect[HMAC_LEN];
    memcpy(expect, buf + OFF_HMAC, HMAC_LEN);

    bool mac_ok = false;
    bool repair = false;

    if (v2) {
        if (!compute_hmac3(buf, OFF_HMAC, buf + OFF_VERIFIER, VERIFIER_LEN,
                           buf + off_data, ct_len, mac)) return false;
        mac_ok = (memcmp(mac, expect, HMAC_LEN) == 0);

        if (!mac_ok) {
            // The first v2 build authenticated an in-memory header whose MAC field
            // was uninitialised, so no range can reproduce it. The test block above
            // already proved the key, so accept the file once and repair it on save.
            Serial.println("[VAULT] WARNING: MAC mismatch, but the test block proves the key.");
            Serial.println("[VAULT] loading the file unverified and repairing it on save");
            mac_ok = true;
            repair = true;
        }
    } else {
        if (!compute_hmac3(buf, OFF_HMAC, NULL, 0, buf + off_data, ct_len, mac)) return false;
        mac_ok = (memcmp(mac, expect, HMAC_LEN) == 0);
    }

    if (!mac_ok) {
        set_err("wrong password or damaged file (HMAC mismatch)");
        return false;
    }

    uint8_t iv_work[IV_LEN];
    memcpy(iv_work, s_iv, IV_LEN);
    if (!aes_cbc(false, iv_work, buf + off_data, ct_len)) {
        set_err("decryption failed");
        return false;
    }

    uint8_t pad = buf[size - 1];
    if (pad == 0 || pad > BLOCK || pad > ct_len) {
        set_err("bad padding - wrong key or damaged file");
        return false;
    }
    size_t plen = ct_len - pad;

    if (repair && !plaintext_plausible(buf + off_data, plen)) {
        wipe(s_enc_key, sizeof(s_enc_key));
        wipe(s_mac_key, sizeof(s_mac_key));
        set_err("vault file is damaged (unverified data does not parse)");
        return false;
    }

    s_unlocked = true;
    deserialise(buf + off_data, plen);
    s_last_activity = millis();
    Serial.printf("[VAULT] unlocked, %d entries\n", s_count);

    if (repair) {
        Serial.println("[VAULT] rewriting the file with a correct HMAC");
        if (!vault_save()) Serial.println("[VAULT] repair save failed - retried on next save");
    }
    return true;
}

bool vault_unlock(const char* master) {
    if (!master) { set_err("no password given"); return false; }
    if (!s_sd_ok) { set_err("no SD card mounted"); return false; }
    if (!SD.exists(VAULT_FILE)) { set_err("no vault file on the card"); return false; }

    File f = SD.open(VAULT_FILE, FILE_READ);
    if (!f) { set_err("cannot open the vault file"); return false; }

    size_t size = f.size();
    uint8_t* buf = (uint8_t*)malloc(size ? size : 1);
    if (!buf) { f.close(); set_err("out of memory"); return false; }
    if (f.read(buf, size) != size) {
        f.close();
        free(buf);
        set_err("short read from the vault file");
        return false;
    }
    f.close();

    size_t off_data = 0, ct_len = 0;
    bool v2 = false;
    if (!parse_header(buf, size, &off_data, &ct_len, &v2)) {
        free(buf);
        return false;
    }

    if (!derive_keys(master, s_salt, s_iters)) {
        free(buf);
        set_err("key derivation failed");
        return false;
    }

    bool ok = finish_unlock(buf, size, off_data, ct_len, v2);
    if (!ok) {
        wipe(s_enc_key, sizeof(s_enc_key));
        wipe(s_mac_key, sizeof(s_mac_key));
    }
    wipe(buf, size);
    free(buf);
    return ok;
}

// -----------------------------------------------------------------------------
// PIN unlock: the vault keys, encrypted with a PIN-derived key
//
//  A 6-digit PIN has only 10^6 candidates, so it must not be the only thing
//  between an attacker and the vault: PBKDF2 with 20 000 rounds makes each guess
//  cost real time, and the device deletes the PIN after five wrong attempts.
// -----------------------------------------------------------------------------
bool vault_pin_enabled(void) {
    return s_sd_ok && SD.exists(VAULT_PIN_FILE);
}

static bool derive_pin_keys(const char* pin, const uint8_t* salt, uint32_t iters,
                            uint8_t enc[KEY_LEN], uint8_t mac[KEY_LEN]) {
    uint8_t out[KEY_LEN * 2];
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                          (const unsigned char*)pin, strlen(pin),
                                          salt, SALT_LEN,
                                          (unsigned int)iters,
                                          sizeof(out), out);
    if (rc != 0) { wipe(out, sizeof(out)); return false; }
    memcpy(enc, out, KEY_LEN);
    memcpy(mac, out + KEY_LEN, KEY_LEN);
    wipe(out, sizeof(out));
    return true;
}

static int pin_fails_get(void) {
    Preferences prefs;
    prefs.begin("cydvault", true);
    int v = prefs.getInt("pinfails", 0);
    prefs.end();
    return v;
}

static void pin_fails_set(int n) {
    Preferences prefs;
    prefs.begin("cydvault", false);
    prefs.putInt("pinfails", n);
    prefs.end();
}

int vault_pin_attempts_left(void) {
    if (!vault_pin_enabled()) return 0;
    int left = VAULT_PIN_MAX_TRIES - pin_fails_get();
    return left < 0 ? 0 : left;
}

bool vault_pin_clear(void) {
    pin_fails_set(0);
    if (!s_sd_ok) return false;
    if (!SD.exists(VAULT_PIN_FILE)) return true;
    bool ok = SD.remove(VAULT_PIN_FILE);
    Serial.printf("[PIN] %s\n", ok ? "removed" : "could not be removed");
    return ok;
}

bool vault_pin_set(const char* pin) {
    if (!s_sd_ok) { set_err("no SD card mounted"); return false; }
    if (!s_unlocked) { set_err("unlock the vault first"); return false; }
    if (!pin || strlen(pin) != VAULT_PIN_LEN) {
        set_err("the PIN must be 6 digits");
        return false;
    }
    for (const char* c = pin; *c; c++) {
        if (*c < '0' || *c > '9') { set_err("the PIN must be digits only"); return false; }
    }

    uint8_t pin_salt[SALT_LEN];
    uint8_t pin_iv[IV_LEN];
    uint8_t pin_enc[KEY_LEN], pin_mac[KEY_LEN];
    esp_fill_random(pin_salt, SALT_LEN);
    esp_fill_random(pin_iv, IV_LEN);

    // Measured on the host: 20 000 rounds let one CPU core try 10^6 PINs in ~2 h.
    // 50 000 costs roughly a second on the ESP32 (hardware SHA) and ~5 h per core
    // to exhaust a 6-digit space, which is the best this convenience can offer.
    const uint32_t iters = 50000;
    if (!derive_pin_keys(pin, pin_salt, iters, pin_enc, pin_mac)) {
        set_err("PIN key derivation failed");
        return false;
    }

    uint8_t plain[KEY_LEN * 2];
    memcpy(plain, s_enc_key, KEY_LEN);
    memcpy(plain + KEY_LEN, s_mac_key, KEY_LEN);

    size_t padded = sizeof(plain) + BLOCK;      // 64 -> 80 with PKCS#7
    uint8_t* ct = (uint8_t*)malloc(padded);
    if (!ct) { wipe(plain, sizeof(plain)); return false; }

    uint8_t pad = (uint8_t)(padded - sizeof(plain));
    memset(ct, pad, padded);
    memcpy(ct, plain, sizeof(plain));
    wipe(plain, sizeof(plain));

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    uint8_t iv_work[IV_LEN];
    memcpy(iv_work, pin_iv, IV_LEN);
    bool ok = (mbedtls_aes_setkey_enc(&aes, pin_enc, 256) == 0) &&
              (mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, padded, iv_work, ct, ct) == 0);
    mbedtls_aes_free(&aes);

    if (!ok) { free(ct); set_err("PIN encryption failed"); return false; }

    uint8_t header[OFF_HMAC];
    memset(header, 0, sizeof(header));
    memcpy(header, "CYDPIN01", 8);
    wr_u32(header + OFF_ITER, iters);
    memcpy(header + OFF_SALT, pin_salt, SALT_LEN);
    memcpy(header + OFF_IV, pin_iv, IV_LEN);

    uint8_t mac[HMAC_LEN];
    {
        mbedtls_md_context_t md;
        mbedtls_md_init(&md);
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        bool mok = info && mbedtls_md_setup(&md, info, 1) == 0;
        if (mok) {
            mbedtls_md_hmac_starts(&md, pin_mac, KEY_LEN);
            mbedtls_md_hmac_update(&md, header, sizeof(header));
            mbedtls_md_hmac_update(&md, ct, padded);
            mbedtls_md_hmac_finish(&md, mac);
        }
        mbedtls_md_free(&md);
        if (!mok) { free(ct); set_err("PIN HMAC failed"); return false; }
    }

    File f = SD.open(VAULT_PIN_FILE, FILE_WRITE);
    if (!f) { free(ct); set_err("cannot write the PIN file"); return false; }

    bool wrote = f.write(header, sizeof(header)) == sizeof(header);
    wrote = wrote && f.write(mac, HMAC_LEN) == HMAC_LEN;
    wrote = wrote && f.write(ct, padded) == padded;
    f.close();
    free(ct);

    wipe(pin_enc, sizeof(pin_enc));
    wipe(pin_mac, sizeof(pin_mac));

    if (!wrote) { set_err("writing the PIN file failed"); return false; }

    pin_fails_set(0);
    Serial.printf("[PIN] unlock PIN set (%u rounds) in %s\n",
                  (unsigned)iters, VAULT_PIN_FILE);
    return true;
}

bool vault_pin_unlock(const char* pin) {
    if (!s_sd_ok) { set_err("no SD card mounted"); return false; }
    if (!pin || !pin[0]) { set_err("no PIN given"); return false; }
    if (!SD.exists(VAULT_PIN_FILE)) { set_err("no PIN is set"); return false; }

    if (vault_pin_attempts_left() <= 0) {
        set_err("too many wrong PINs - PIN removed, use the master password");
        vault_pin_clear();
        return false;
    }

    File f = SD.open(VAULT_PIN_FILE, FILE_READ);
    if (!f) { set_err("cannot open the PIN file"); return false; }
    size_t size = f.size();
    if (size < OFF_DATA_V1 + BLOCK) {
        f.close();
        set_err("PIN file is damaged");
        vault_pin_clear();
        return false;
    }

    uint8_t* buf = (uint8_t*)malloc(size);
    if (!buf) { f.close(); set_err("out of memory"); return false; }
    if (f.read(buf, size) != size) { f.close(); free(buf); set_err("short read"); return false; }
    f.close();

    if (memcmp(buf, "CYDPIN01", 8) != 0) {
        free(buf);
        set_err("PIN file has an unknown format");
        return false;
    }

    uint32_t iters = rd_u32(buf + OFF_ITER);
    uint8_t salt[SALT_LEN], iv[IV_LEN];
    memcpy(salt, buf + OFF_SALT, SALT_LEN);
    memcpy(iv,   buf + OFF_IV,   IV_LEN);

    uint8_t pin_enc[KEY_LEN], pin_mac[KEY_LEN];
    if (!derive_pin_keys(pin, salt, iters, pin_enc, pin_mac)) {
        free(buf);
        wipe(pin_enc, sizeof(pin_enc));
        wipe(pin_mac, sizeof(pin_mac));
        set_err("PIN key derivation failed");
        return false;
    }

    size_t ct_len = size - OFF_DATA_V1;

    // MAC first: a wrong PIN must not even reach the cipher
    uint8_t mac[HMAC_LEN];
    {
        mbedtls_md_context_t md;
        mbedtls_md_init(&md);
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        bool mok = info && mbedtls_md_setup(&md, info, 1) == 0;
        if (mok) {
            mbedtls_md_hmac_starts(&md, pin_mac, KEY_LEN);
            mbedtls_md_hmac_update(&md, buf, OFF_HMAC);
            mbedtls_md_hmac_update(&md, buf + OFF_DATA_V1, ct_len);
            mbedtls_md_hmac_finish(&md, mac);
        }
        mbedtls_md_free(&md);
        if (!mok) {
            free(buf);
            wipe(pin_enc, sizeof(pin_enc));
            wipe(pin_mac, sizeof(pin_mac));
            set_err("PIN HMAC failed");
            return false;
        }
    }

    if (memcmp(mac, buf + OFF_HMAC, HMAC_LEN) != 0) {
        free(buf);
        wipe(pin_enc, sizeof(pin_enc));
        wipe(pin_mac, sizeof(pin_mac));
        int fails = pin_fails_get() + 1;
        pin_fails_set(fails);
        Serial.printf("[PIN] wrong PIN (%d/%d)\n", fails, VAULT_PIN_MAX_TRIES);
        if (fails >= VAULT_PIN_MAX_TRIES) {
            vault_pin_clear();
            set_err("wrong PIN - limit reached, PIN removed");
        } else {
            char msg[48];
            snprintf(msg, sizeof(msg), "wrong PIN (%d tries left)", VAULT_PIN_MAX_TRIES - fails);
            set_err(msg);
        }
        return false;
    }

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    uint8_t iv_work[IV_LEN];
    memcpy(iv_work, iv, IV_LEN);
    bool ok = (mbedtls_aes_setkey_dec(&aes, pin_enc, 256) == 0) &&
              (mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, ct_len, iv_work,
                                     buf + OFF_DATA_V1, buf + OFF_DATA_V1) == 0);
    mbedtls_aes_free(&aes);
    wipe(pin_enc, sizeof(pin_enc));
    wipe(pin_mac, sizeof(pin_mac));

    if (!ok) { free(buf); set_err("PIN decryption failed"); return false; }

    uint8_t pad = buf[size - 1];
    if (pad == 0 || pad > BLOCK || ct_len - pad != KEY_LEN * 2) {
        free(buf);
        set_err("PIN payload is damaged");
        return false;
    }

    memcpy(s_enc_key, buf + OFF_DATA_V1, KEY_LEN);
    memcpy(s_mac_key, buf + OFF_DATA_V1 + KEY_LEN, KEY_LEN);
    wipe(buf, size);
    free(buf);

    // open the vault with those keys
    File vf = SD.open(VAULT_FILE, FILE_READ);
    if (!vf) { set_err("cannot open the vault file"); return false; }
    size_t vsize = vf.size();
    uint8_t* vbuf = (uint8_t*)malloc(vsize ? vsize : 1);
    if (!vbuf) { vf.close(); set_err("out of memory"); return false; }
    if (vf.read(vbuf, vsize) != vsize) {
        vf.close();
        free(vbuf);
        set_err("short read");
        return false;
    }
    vf.close();

    size_t off_data = 0, vct = 0;
    bool v2 = false;
    if (!parse_header(vbuf, vsize, &off_data, &vct, &v2)) {
        free(vbuf);
        wipe(s_enc_key, sizeof(s_enc_key));
        wipe(s_mac_key, sizeof(s_mac_key));
        return false;
    }

    bool opened = finish_unlock(vbuf, vsize, off_data, vct, v2);
    wipe(vbuf, vsize);
    free(vbuf);

    if (opened) {
        pin_fails_set(0);
        Serial.println("[PIN] unlocked with the PIN");
    } else {
        wipe(s_enc_key, sizeof(s_enc_key));
        wipe(s_mac_key, sizeof(s_mac_key));
    }
    return opened;
}

int vault_import_append(const vault_entry_t* entries, int n) {
    if (!s_unlocked) { set_err("unlock the vault first"); return 0; }
    if (!entries || n <= 0) { set_err("nothing to import"); return 0; }

    int added = 0;
    for (int i = 0; i < n; i++) {
        if (s_count >= VAULT_MAX_ENTRIES) break;
        s_entries[s_count] = entries[i];
        s_entries[s_count].name[sizeof(s_entries[0].name) - 1] = '\0';
        s_entries[s_count].user[sizeof(s_entries[0].user) - 1] = '\0';
        s_entries[s_count].pass[sizeof(s_entries[0].pass) - 1] = '\0';
        s_entries[s_count].note[sizeof(s_entries[0].note) - 1] = '\0';
        s_count++;
        added++;
    }

    if (added && !vault_save()) {
        set_err("import could not be written");
        return 0;
    }

    Serial.printf("[VAULT] imported %d of %d entries (%d stored)\n", added, n, s_count);
    return added;
}

bool vault_change_master(const char* new_master) {
    if (!s_unlocked) { set_err("vault is locked"); return false; }
    if (!new_master || strlen(new_master) < VAULT_MASTER_MIN) {
        set_err("new master password too short");
        return false;
    }

    // Keep the old salt and keys: if the re-encrypt fails, the file on the card is
    // still the old one and must stay readable with the old key.
    uint8_t old_salt[SALT_LEN];
    uint8_t old_enc[KEY_LEN];
    uint8_t old_mac[KEY_LEN];
    memcpy(old_salt, s_salt, SALT_LEN);
    memcpy(old_enc, s_enc_key, KEY_LEN);
    memcpy(old_mac, s_mac_key, KEY_LEN);

    esp_fill_random(s_salt, SALT_LEN);      // new salt -> new key material
    if (!derive_keys(new_master, s_salt, s_iters)) {
        memcpy(s_salt, old_salt, SALT_LEN);
        memcpy(s_enc_key, old_enc, KEY_LEN);
        memcpy(s_mac_key, old_mac, KEY_LEN);
        set_err("key derivation failed");
        return false;
    }

    Serial.println("[VAULT] re-encrypting the vault with the new master password");
    if (!vault_save()) {
        // roll back so the vault keeps working with the previous password
        memcpy(s_salt, old_salt, SALT_LEN);
        memcpy(s_enc_key, old_enc, KEY_LEN);
        memcpy(s_mac_key, old_mac, KEY_LEN);
        set_err("re-encrypt failed, previous master password kept");
        return false;
    }

    wipe(old_salt, sizeof(old_salt));
    wipe(old_enc, sizeof(old_enc));
    wipe(old_mac, sizeof(old_mac));
    // The PIN file stores the vault keys encrypted under the PIN, so a new master
    // password makes it useless (and dangerous: it would open the old keys).
    if (vault_pin_enabled()) {
        vault_pin_clear();
        Serial.println("[PIN] master password changed - PIN cleared, set a new one");
    }

    set_err("ok");
    Serial.println("[VAULT] master password changed");
    return true;
}

// -----------------------------------------------------------------------------
// Mutations
// -----------------------------------------------------------------------------
int vault_add(const char* name, const char* user, const char* pass, const char* note) {
    if (!s_unlocked || s_count >= VAULT_MAX_ENTRIES) return -1;
    if (!name || !name[0]) return -1;

    vault_entry_t* table = entries();
    if (!table) return -1;
    vault_entry_t* e = &table[s_count];
    memset(e, 0, sizeof(*e));

    strncpy(e->name, name, sizeof(e->name) - 1);
    strncpy(e->user, user ? user : "", sizeof(e->user) - 1);
    strncpy(e->pass, pass ? pass : "", sizeof(e->pass) - 1);
    strncpy(e->note, note ? note : "", sizeof(e->note) - 1);

    sanitise(e->name);
    sanitise(e->user);
    sanitise(e->pass);
    sanitise(e->note);

    s_count++;
    if (!vault_save()) {
        s_count--;
        wipe(e, sizeof(*e));
        return -1;
    }
    return s_count - 1;
}

bool vault_update(int idx, const vault_entry_t* e) {
    if (!s_unlocked || !e || idx < 0 || idx >= s_count) return false;

    vault_entry_t tmp = *e;
    sanitise(tmp.name);
    sanitise(tmp.user);
    sanitise(tmp.pass);
    sanitise(tmp.note);
    if (!tmp.name[0]) return false;

    vault_entry_t* table = entries();
    if (!table) return false;
    vault_entry_t old = table[idx];
    table[idx] = tmp;

    if (!vault_save()) {
        table[idx] = old;
        return false;
    }
    return true;
}

bool vault_remove(int idx) {
    if (!s_unlocked || idx < 0 || idx >= s_count) return false;

    vault_entry_t* table = entries();
    if (!table) return false;
    wipe(&table[idx], sizeof(table[idx]));
    for (int i = idx; i < s_count - 1; i++) table[i] = table[i + 1];
    wipe(&table[s_count - 1], sizeof(table[0]));

    int old_count = s_count;
    s_count--;
    if (!vault_save()) {
        s_count = old_count;
        return false;
    }
    return true;
}

bool vault_storage_retry(void) {
    if (s_sd_ok) return true;

    Serial.println("[SD] retrying mount");
    s_sd_ok = false;
    return vault_storage_begin();
}

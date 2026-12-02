#include "backup_crypto.h"
#include <mbedtls/md.h>
#include <mbedtls/gcm.h>
#include <mbedtls/base64.h>
#include <stdlib.h>
#include <string.h>

#if defined(ARDUINO)
#include <esp_random.h>
#include <esp_task_wdt.h>
static inline void feedWatchdog() { esp_task_wdt_reset(); }          // harmless in a task the watchdog does not watch
static inline void randomBytes(uint8_t *b, size_t n) { esp_fill_random(b, n); }
#else
#include <stdio.h>
static inline void feedWatchdog() {}
static inline void randomBytes(uint8_t *b, size_t n) { FILE *f = fopen("/dev/urandom", "rb"); if (f) { if (fread(b, 1, n, f) != n) memset(b, 0, n); fclose(f); } }
#endif

#define HDR_LEN 42      // "VBAK1" + ver + iterations + salt + iv + ctLen

// PBKDF2-HMAC-SHA256 for one 32-byte block (exactly what a 32-byte key needs). Written out instead of
// mbedtls_pkcs5_pbkdf2_hmac() so the watchdog can be fed during the tens of thousands of rounds.
static bool pbkdf2(const uint8_t *pw, size_t pwLen, const uint8_t *salt, size_t saltLen, uint32_t iter, uint8_t out[32]) {
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool ok = info && mbedtls_md_setup(&ctx, info, 1) == 0 && mbedtls_md_hmac_starts(&ctx, pw, pwLen) == 0;
    uint8_t u[32], t[32];
    if (ok) {
        uint8_t s1[64];
        if (saltLen > 60) ok = false;
        else {
            memcpy(s1, salt, saltLen);
            s1[saltLen] = 0; s1[saltLen + 1] = 0; s1[saltLen + 2] = 0; s1[saltLen + 3] = 1;       // INT(1)
            ok = mbedtls_md_hmac_update(&ctx, s1, saltLen + 4) == 0 && mbedtls_md_hmac_finish(&ctx, u) == 0;
        }
    }
    if (ok) {
        memcpy(t, u, 32);
        for (uint32_t i = 1; i < iter && ok; i++) {
            ok = mbedtls_md_hmac_reset(&ctx) == 0 && mbedtls_md_hmac_update(&ctx, u, 32) == 0 && mbedtls_md_hmac_finish(&ctx, u) == 0;
            for (int k = 0; k < 32; k++) t[k] ^= u[k];
            if ((i & 1023) == 0) feedWatchdog();
        }
        if (ok) memcpy(out, t, 32);
    }
    mbedtls_md_free(&ctx);
    memset(u, 0, sizeof(u)); memset(t, 0, sizeof(t));
    return ok;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

char *bak_seal(const char *password, const uint8_t *plain, size_t n, uint32_t iterations, size_t &outLen) {
    outLen = 0;
    size_t pwLen = password ? strlen(password) : 0;
    if (pwLen < BAK_PW_MIN || pwLen > BAK_PW_MAX || iterations < 1000 || n > 60000) return nullptr;

    size_t binLen = HDR_LEN + n + 16;
    uint8_t *bin = (uint8_t *)malloc(binLen);
    if (!bin) return nullptr;
    memcpy(bin, "VBAK1", 5); bin[5] = 1;
    put32(bin + 6, iterations);
    randomBytes(bin + 10, 16);               // salt
    randomBytes(bin + 26, 12);               // iv
    put32(bin + 38, (uint32_t)n);

    uint8_t key[32];
    bool ok = pbkdf2((const uint8_t *)password, pwLen, bin + 10, 16, iterations, key);
    if (ok) {
        mbedtls_gcm_context g;
        mbedtls_gcm_init(&g);
        ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
             mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, bin + 26, 12, bin, HDR_LEN,
                                       plain, bin + HDR_LEN, 16, bin + HDR_LEN + n) == 0;
        mbedtls_gcm_free(&g);
    }
    memset(key, 0, sizeof(key));
    char *text = nullptr;
    if (ok) {
        size_t cap = ((binLen + 2) / 3) * 4 + 1, olen = 0;
        text = (char *)malloc(cap);
        if (text && mbedtls_base64_encode((unsigned char *)text, cap, &olen, bin, binLen) == 0) { text[olen] = 0; outLen = olen; }
        else { free(text); text = nullptr; }
    }
    free(bin);
    return text;
}

uint8_t *bak_open(const char *password, const char *b64, size_t b64Len, size_t &plainLen, int &err) {
    plainLen = 0; err = BAK_ERR_FORMAT;
    size_t pwLen = password ? strlen(password) : 0;
    if (pwLen < BAK_PW_MIN || pwLen > BAK_PW_MAX) return nullptr;
    while (b64Len && (b64[b64Len - 1] == '\n' || b64[b64Len - 1] == '\r' || b64[b64Len - 1] == ' ')) b64Len--;
    if (b64Len < 60 || b64Len > 90000) return nullptr;

    uint8_t *bin = (uint8_t *)malloc(b64Len);              // decoded size is always smaller than the text
    if (!bin) { err = BAK_ERR_MEM; return nullptr; }
    size_t binLen = 0;
    if (mbedtls_base64_decode(bin, b64Len, &binLen, (const unsigned char *)b64, b64Len) != 0 ||
        binLen < HDR_LEN + 16 || memcmp(bin, "VBAK1", 5) != 0 || bin[5] != 1) { free(bin); return nullptr; }
    uint32_t iter = get32(bin + 6), ctLen = get32(bin + 38);
    if (iter < 1000 || iter > 1000000 || (size_t)ctLen + HDR_LEN + 16 != binLen) { free(bin); return nullptr; }

    uint8_t key[32];
    if (!pbkdf2((const uint8_t *)password, pwLen, bin + 10, 16, iter, key)) { free(bin); err = BAK_ERR_MEM; return nullptr; }
    uint8_t *plain = (uint8_t *)malloc(ctLen ? ctLen : 1);
    if (!plain) { memset(key, 0, 32); free(bin); err = BAK_ERR_MEM; return nullptr; }
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0)
        rc = mbedtls_gcm_auth_decrypt(&g, ctLen, bin + 26, 12, bin, HDR_LEN, bin + HDR_LEN + ctLen, 16, bin + HDR_LEN, plain);
    mbedtls_gcm_free(&g);
    memset(key, 0, sizeof(key));
    free(bin);
    if (rc != 0) { free(plain); err = BAK_ERR_AUTH; return nullptr; }
    plainLen = ctLen; err = BAK_OK;
    return plain;
}

size_t bc_pack(uint8_t *out, size_t cap, const char *json, size_t jsonLen, const uint8_t *plan, size_t planLen) {
    size_t need = 4 + 4 + jsonLen + 4 + planLen;
    if (need > cap) return 0;
    memcpy(out, "VPL1", 4);
    put32(out + 4, (uint32_t)jsonLen);
    memcpy(out + 8, json, jsonLen);
    put32(out + 8 + jsonLen, (uint32_t)planLen);
    memcpy(out + 12 + jsonLen, plan, planLen);
    return need;
}

bool bc_unpack(const uint8_t *in, size_t n, const char *&json, size_t &jsonLen, const uint8_t *&plan, size_t &planLen) {
    if (n < 12 || memcmp(in, "VPL1", 4) != 0) return false;
    jsonLen = get32(in + 4);
    if (jsonLen > n - 12) return false;
    planLen = get32(in + 8 + jsonLen);
    if (planLen != n - 12 - jsonLen) return false;
    json = (const char *)(in + 8);
    plan = in + 12 + jsonLen;
    return true;
}

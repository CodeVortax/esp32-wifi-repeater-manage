#pragma once
// Encrypted backup file (.vortaxbak): PBKDF2-HMAC-SHA256 -> AES-256-GCM, stored as base64 text.
//
//   binary = "VBAK1" | ver u8 (1) | iterations u32 LE | salt[16] | iv[12] | ctLen u32 LE | ciphertext | tag[16]
//   key    = PBKDF2-HMAC-SHA256(password, salt, iterations, 32 bytes)
//   the first 42 bytes (everything before the ciphertext) are the GCM "additional data", so the
//   iteration count and salt cannot be swapped without the tag failing.
// Done on the board (mbedtls) because browsers only offer WebCrypto on https, and the dashboard is plain http.
// scripts/vortaxbak.py opens the same file on a PC.
#include <stdint.h>
#include <stddef.h>

#define BAK_ITERATIONS  60000u
#define BAK_PW_MIN      8
#define BAK_PW_MAX      64

enum { BAK_OK = 0, BAK_ERR_FORMAT = 1, BAK_ERR_AUTH = 2, BAK_ERR_MEM = 3 };

// Encrypts plain[0..n) and returns NUL-terminated base64 text (malloc, caller frees), or nullptr.
char *bak_seal(const char *password, const uint8_t *plain, size_t n, uint32_t iterations, size_t &outLen);

// Opens base64 text. On BAK_OK returns the plaintext (malloc, caller frees).
uint8_t *bak_open(const char *password, const char *b64, size_t b64Len, size_t &plainLen, int &err);

// What goes inside: the settings JSON and the raw plan state.
//   "VPL1" | u32 jsonLen | json | u32 planLen | plan
size_t bc_pack(uint8_t *out, size_t cap, const char *json, size_t jsonLen, const uint8_t *plan, size_t planLen);
bool   bc_unpack(const uint8_t *in, size_t n, const char *&json, size_t &jsonLen, const uint8_t *&plan, size_t &planLen);

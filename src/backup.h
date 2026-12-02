#pragma once
// Settings export/restore and the encrypted .vortaxbak backup (settings + monthly plan).
#include <Arduino.h>

String backup_settingsJson();                         // names, limits, speeds, whitelist - never passwords or the bot token
int    backup_applySettings(const String &json);      // -1 = not a settings file from this project, else devices restored

// Encrypted file as base64 text (malloc, caller frees). nullptr when the password is bad or memory is short.
char  *backup_sealNow(const char *password, size_t &len);
// BAK_OK, BAK_ERR_FORMAT, BAK_ERR_AUTH (wrong password or changed file), BAK_ERR_MEM. planRestored tells whether the monthly plan came back too.
int    backup_restore(const char *password, const char *b64, size_t len, int &devices, bool &planRestored);

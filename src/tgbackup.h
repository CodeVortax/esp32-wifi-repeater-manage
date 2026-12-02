#pragma once
// When and with which password the Telegram bot sends the encrypted backup.
#include <Arduino.h>

enum { TGB_OFF = 0, TGB_ROLLOVER = 1, TGB_DAILY = 2, TGB_WEEKLY = 3 };

int    tgbackup_mode();
bool   tgbackup_passwordSet();
bool   tgbackup_set(int mode, const char *passwordOrEmpty);   // empty password keeps the saved one
bool   tgbackup_getPassword(char *out, size_t cap);
void   tgbackup_cycleClosed();                                // the monthly plan closed a cycle: send one when mode = ROLLOVER
void   tgbackup_requestNow();
bool   tgbackup_due(uint32_t nowEpoch);
void   tgbackup_sent(uint32_t nowEpoch, bool ok, const char *note);
String tgbackup_statusJson();

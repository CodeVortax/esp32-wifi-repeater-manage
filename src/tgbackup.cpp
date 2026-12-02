#include "tgbackup.h"
#include "backup_crypto.h"
#include <Preferences.h>
#include <ArduinoJson.h>

// The password lives in NVS next to the other secrets (WiFi password, bot token). It only protects the
// file once it has left the board (Telegram chat, your phone): anyone with the chip can read NVS anyway.
#define NS "tgbak"

static bool     loaded = false;
static uint8_t  mode = TGB_OFF;
static char     pw[BAK_PW_MAX + 1] = "";
static uint32_t lastSent = 0;
static bool     pending = false;              // a cycle closed and has not been sent yet (survives a restart)
static volatile bool requested = false;
static uint32_t nextTryMs = 0;
static char     lastNote[48] = "";
static uint32_t lastAttempt = 0;

static void load() {
    if (loaded) return;
    loaded = true;
    Preferences p;
    p.begin(NS, true);
    mode = p.getUChar("mode", TGB_OFF);
    String s = p.getString("pw", "");
    strlcpy(pw, s.c_str(), sizeof(pw));
    lastSent = p.getUInt("last", 0);
    pending = p.getBool("pend", false);
    p.end();
    if (mode > TGB_WEEKLY) mode = TGB_OFF;
}

int  tgbackup_mode()          { load(); return mode; }
bool tgbackup_passwordSet()   { load(); return pw[0] != 0; }

bool tgbackup_set(int m, const char *password) {
    load();
    if (m < TGB_OFF || m > TGB_WEEKLY) return false;
    if (password && password[0]) {
        size_t n = strlen(password);
        if (n < BAK_PW_MIN || n > BAK_PW_MAX) return false;
        strlcpy(pw, password, sizeof(pw));
    }
    if (m != TGB_OFF && !pw[0]) return false;
    mode = (uint8_t)m;
    Preferences p;
    p.begin(NS, false);
    p.putUChar("mode", mode);
    p.putString("pw", pw);
    p.end();
    return true;
}

bool tgbackup_getPassword(char *out, size_t cap) {
    load();
    if (!pw[0]) return false;
    strlcpy(out, pw, cap);
    return true;
}

void tgbackup_cycleClosed() {
    load();
    if (mode != TGB_ROLLOVER) return;
    pending = true;
    Preferences p; p.begin(NS, false); p.putBool("pend", true); p.end();
}

void tgbackup_requestNow() { requested = true; nextTryMs = 0; }

bool tgbackup_due(uint32_t nowEpoch) {
    load();
    if (!pw[0]) return false;
    if (millis() < nextTryMs) return false;                 // a failed try waits 5 minutes
    if (requested) return true;
    switch (mode) {
        case TGB_ROLLOVER: return pending;
        case TGB_DAILY:    return nowEpoch - lastSent >= 86400u;
        case TGB_WEEKLY:   return nowEpoch - lastSent >= 7u * 86400u;
        default:           return false;
    }
}

void tgbackup_sent(uint32_t nowEpoch, bool ok, const char *note) {
    load();
    lastAttempt = nowEpoch;
    strlcpy(lastNote, note ? note : "", sizeof(lastNote));
    if (!ok) { nextTryMs = millis() + 300000u; return; }
    requested = false; pending = false; lastSent = nowEpoch; nextTryMs = 0;
    Preferences p; p.begin(NS, false); p.putUInt("last", lastSent); p.putBool("pend", false); p.end();
}

String tgbackup_statusJson() {
    load();
    JsonDocument doc;
    doc["mode"] = mode;
    doc["passwordSet"] = pw[0] != 0;
    doc["lastSent"] = lastSent;
    doc["lastAttempt"] = lastAttempt;
    doc["note"] = lastNote;
    doc["queued"] = (bool)requested;
    String out;
    serializeJson(doc, out);
    return out;
}

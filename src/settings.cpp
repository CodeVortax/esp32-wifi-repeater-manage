#include "settings.h"
#include "config.h"
#include <Preferences.h>

#define NS "netcfg"

// Settings only change when you press Save (and that reboots the repeater), but they are read
// very often: every 2-second dashboard push asks for the SSIDs, the Telegram state and whether
// the password is still the default. Reading NVS for each of those is flash traffic for nothing,
// so the values are cached in RAM once and the cache is refilled after a save or a factory reset.
// A small spinlock keeps the char arrays safe between the web task and everybody else.
struct SettingsCache {
    char staSsid[33];
    char staPass[64];
    char apSsid[33];
    char apPass[64];
    char adminPass[65];
    char tgToken[101];
    char tgChat[21];
    char tz[64];
    bool ready;
};
static SettingsCache cache;
static portMUX_TYPE cacheMux = portMUX_INITIALIZER_UNLOCKED;

static void readKeyInto(const char *key, const char *def, char *out, size_t cap) {
    Preferences p;
    p.begin(NS, true);
    String v = p.getString(key, def);
    p.end();
    strlcpy(out, v.c_str(), cap);
}

static void loadCache() {
    SettingsCache tmp = {};
    readKeyInto("sta_ssid", STA_SSID,        tmp.staSsid,   sizeof(tmp.staSsid));
    readKeyInto("sta_pass", STA_PASSWORD,    tmp.staPass,   sizeof(tmp.staPass));
    readKeyInto("ap_ssid",  AP_SSID,         tmp.apSsid,    sizeof(tmp.apSsid));
    readKeyInto("ap_pass",  AP_PASSWORD,     tmp.apPass,    sizeof(tmp.apPass));
    readKeyInto("web_pass", WEB_ADMIN_PASSWORD, tmp.adminPass, sizeof(tmp.adminPass));
    readKeyInto("tg_token", TELEGRAM_BOT_TOKEN, tmp.tgToken,  sizeof(tmp.tgToken));
    readKeyInto("tg_chat",  TELEGRAM_CHAT_ID,   tmp.tgChat,   sizeof(tmp.tgChat));
    readKeyInto("tz",       TZ_INFO,            tmp.tz,       sizeof(tmp.tz));
    tmp.ready = true;
    portENTER_CRITICAL(&cacheMux);
    memcpy(&cache, &tmp, sizeof(cache));
    portEXIT_CRITICAL(&cacheMux);
}

static void invalidateCache() {
    portENTER_CRITICAL(&cacheMux);
    cache.ready = false;
    portEXIT_CRITICAL(&cacheMux);
}

static void ensureCache() {
    bool ready;
    portENTER_CRITICAL(&cacheMux);
    ready = cache.ready;
    portEXIT_CRITICAL(&cacheMux);
    if (!ready) loadCache();
}

template <size_t N>
static String cachedCopy(const char (&field)[N]) {
    ensureCache();
    char buf[N];
    portENTER_CRITICAL(&cacheMux);
    memcpy(buf, field, N);
    portEXIT_CRITICAL(&cacheMux);
    buf[N - 1] = '\0';
    return String(buf);
}

void settings_init() {
    Preferences p;
    p.begin(NS, false);
    if (!p.isKey("ap_ssid"))   p.putString("ap_ssid",   AP_SSID);
    if (!p.isKey("ap_pass"))   p.putString("ap_pass",   AP_PASSWORD);
    if (!p.isKey("sta_ssid"))  p.putString("sta_ssid",  STA_SSID);
    if (!p.isKey("sta_pass"))  p.putString("sta_pass",  STA_PASSWORD);
    if (!p.isKey("web_pass"))  p.putString("web_pass",  WEB_ADMIN_PASSWORD);
    if (!p.isKey("tg_token"))  p.putString("tg_token",  TELEGRAM_BOT_TOKEN);
    if (!p.isKey("tg_chat"))   p.putString("tg_chat",   TELEGRAM_CHAT_ID);
    p.end();
    loadCache();                    // everything is in RAM before the tasks start
}

String settings_getStaSsid()        { return cachedCopy(cache.staSsid); }
String settings_getStaPassword()    { return cachedCopy(cache.staPass); }
String settings_getApSsid()         { return cachedCopy(cache.apSsid); }
String settings_getApPassword()     { return cachedCopy(cache.apPass); }
String settings_getAdminPassword()  { return cachedCopy(cache.adminPass); }
String settings_getTelegramToken()  { return cachedCopy(cache.tgToken); }
String settings_getTelegramChatId() { return cachedCopy(cache.tgChat); }
String settings_getTimeZone()       { return cachedCopy(cache.tz); }

bool settings_isDefaultAdminPassword() {
    return settings_getAdminPassword() == WEB_ADMIN_PASSWORD;
}

bool settings_telegramConfigured() {
    String tok = settings_getTelegramToken();
    String chat = settings_getTelegramChatId();
    return tok.length() > 20 && tok != TELEGRAM_BOT_TOKEN &&
           chat.length() > 0 && chat != TELEGRAM_CHAT_ID;
}

// ---- validation -------------------------------------------------------------

static bool printable(const String &s) {
    for (size_t i = 0; i < s.length(); i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7F) return false;
    }
    return true;
}

// POSIX TZ strings look like "EET-2EEST,M4.5.5/0,M10.5.4/24" or "UTC0".
static bool validTz(const String &tz) {
    if (tz.length() == 0 || tz.length() > 63 || !printable(tz)) return false;
    for (size_t i = 0; i < tz.length(); i++) {
        char c = tz[i];
        if (!(isalnum((unsigned char)c) || c == '+' || c == '-' || c == ':' || c == ',' || c == '.' || c == '/')) return false;
    }
    return true;
}

bool settings_setTimeZone(const String &tz) {
    if (!validTz(tz)) return false;
    Preferences p;
    p.begin(NS, false);
    p.putString("tz", tz);
    p.end();
    invalidateCache();
    loadCache();
    return true;
}

static bool validChatId(const String &s) {
    if (s.length() == 0 || s.length() > 20) return false;
    for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        if (!(isdigit((unsigned char)c) || (i == 0 && c == '-'))) return false;
    }
    return true;
}

SettingsResult settings_update(const String &staSsid, const String &staPass,
                               const String &apSsid,  const String &apPass,
                               const String &adminPass,
                               const String &tgToken, const String &tgChatId) {
    SettingsResult r;

    // Validate everything before touching flash. A bad AP password would
    // otherwise make softAP() fail and lock you out of the dashboard.
    if (staSsid.length() && (staSsid.length() > 32 || !printable(staSsid)))
        { r.error = "Home WiFi name must be 1-32 characters"; return r; }
    if (staPass.length() && (staPass.length() < 8 || staPass.length() > 63 || !printable(staPass)))
        { r.error = "Home WiFi password must be 8-63 characters"; return r; }
    if (apSsid.length() && (apSsid.length() > 32 || !printable(apSsid)))
        { r.error = "Repeater name must be 1-32 characters"; return r; }
    if (apPass.length() && (apPass.length() < 8 || apPass.length() > 63 || !printable(apPass)))
        { r.error = "Repeater password must be 8-63 characters"; return r; }
    if (adminPass.length() && (adminPass.length() < 8 || adminPass.length() > 64 || !printable(adminPass)))
        { r.error = "Dashboard password must be 8-64 characters"; return r; }
    if (tgToken.length() && (tgToken.length() < 20 || tgToken.length() > 100 || tgToken.indexOf(':') < 0 || !printable(tgToken)))
        { r.error = "Telegram token looks wrong (expected 123456:ABC...)"; return r; }
    if (tgChatId.length() && !validChatId(tgChatId))
        { r.error = "Telegram chat ID must be a number"; return r; }

    Preferences p;
    p.begin(NS, false);

    // Only write (and only ask for a reboot) when a value really differs.
    auto setIfChanged = [&](const char *key, const String &val) {
        if (val.length() == 0) return;
        if (p.getString(key, "") == val) return;
        p.putString(key, val);
        r.changed = true;
    };

    setIfChanged("sta_ssid", staSsid);
    setIfChanged("sta_pass", staPass);
    setIfChanged("ap_ssid",  apSsid);
    setIfChanged("ap_pass",  apPass);
    setIfChanged("web_pass", adminPass);
    setIfChanged("tg_token", tgToken);
    setIfChanged("tg_chat",  tgChatId);

    p.end();
    if (r.changed) { invalidateCache(); loadCache(); }
    return r;
}

void settings_factoryReset() {
    Preferences p;
    p.begin(NS, false);
    p.clear();
    p.end();
    invalidateCache();
}

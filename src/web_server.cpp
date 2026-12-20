#include "web_server.h"
#include "config.h"
#include "quota_manager.h"
#include "groups.h"
#include "dns_monitor.h"
#include "diagnostics.h"
#include "settings.h"
#include "wifi_repeater.h"
#include "apps.h"
#include "embedded_ui.h"
#include "history.h"
#include "notify.h"
#include "schedule.h"
#include "policy.h"
#include "channel_scan.h"
#include "backup.h"
#include "backup_crypto.h"
#include "tgbackup.h"
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <esp_system.h>
#include "adblock.h"
#include "sysinfo.h"
#include <ArduinoJson.h>
#include <esp_random.h>
#include <time.h>
#include <new>

static AsyncWebServer server(WEB_SERVER_PORT);
static AsyncWebSocket ws("/ws");

static String adminPass;                  // loaded once; a password change reboots the device
static volatile bool restartPending = false;
static uint32_t restartAt = 0;

// ---- login sessions ----------------------------------------------------------
// The login page posts the password once and gets a random session cookie back; every
// other request must carry it. Sessions live in RAM only (a reboot logs everybody out).
// All of this runs in the async_tcp task, so it needs no lock.

struct Session { char token[33]; uint32_t lastUsed; bool used; };
static Session sessions[SESSION_MAX];

struct LoginTrack { uint32_t ip; uint8_t fails; uint32_t lockUntil; uint32_t lastTry; bool used; };
static LoginTrack tracks[4];

static bool ctEquals(const char *a, const char *b, size_t n) {       // constant time for equal lengths
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
    return diff == 0;
}

static bool ctEqualsStr(const String &a, const String &b) {
    size_t n = a.length() > b.length() ? a.length() : b.length();
    uint8_t diff = (uint8_t)(a.length() ^ b.length());
    for (size_t i = 0; i < n; i++) diff |= (uint8_t)(i < a.length() ? a[i] : 0) ^ (uint8_t)(i < b.length() ? b[i] : 0);
    return diff == 0;
}

static bool getCookie(AsyncWebServerRequest *req, const char *name, char *out, size_t outSize) {
    const AsyncWebHeader *h = req->getHeader("Cookie");
    if (!h) return false;
    const String &c = h->value();
    String key = String(name) + "=";
    int from = 0;
    for (;;) {
        int p = c.indexOf(key, from);
        if (p < 0) return false;
        if (p == 0 || c[p - 1] == ' ' || c[p - 1] == ';') {
            int s = p + key.length();
            int e = c.indexOf(';', s);
            if (e < 0) e = c.length();
            if ((size_t)(e - s) >= outSize) return false;
            memcpy(out, c.c_str() + s, e - s);
            out[e - s] = '\0';
            return true;
        }
        from = p + 1;
    }
}

static bool isAuthed(AsyncWebServerRequest *req) {
    char tok[48];
    if (!getCookie(req, "sid", tok, sizeof(tok)) || strlen(tok) != 32) return false;
    uint32_t now = millis();
    for (Session &s : sessions) {
        if (s.used && ctEquals(s.token, tok, 32)) {
            if (now - s.lastUsed > SESSION_TTL_MS) { s.used = false; return false; }
            s.lastUsed = now;
            return true;
        }
    }
    return false;
}

static void newToken(char *out) {
    uint8_t raw[16];
    esp_fill_random(raw, sizeof(raw));
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) { out[i * 2] = hex[raw[i] >> 4]; out[i * 2 + 1] = hex[raw[i] & 15]; }
    out[32] = '\0';
}

static Session *createSession() {
    uint32_t now = millis();
    Session *pick = nullptr;
    for (Session &s : sessions) {
        if (!s.used || now - s.lastUsed > SESSION_TTL_MS) { pick = &s; break; }
        if (!pick || (int32_t)(pick->lastUsed - s.lastUsed) > 0) pick = &s;      // else replace the least recently used
    }
    newToken(pick->token);
    pick->lastUsed = now;
    pick->used = true;
    return pick;
}

static void endSession(AsyncWebServerRequest *req) {
    char tok[48];
    if (!getCookie(req, "sid", tok, sizeof(tok)) || strlen(tok) != 32) return;
    for (Session &s : sessions) if (s.used && ctEquals(s.token, tok, 32)) s.used = false;
}

static LoginTrack &trackFor(uint32_t ip) {
    LoginTrack *free = nullptr, *oldest = &tracks[0];
    for (LoginTrack &t : tracks) {
        if (t.used && t.ip == ip) return t;
        if (!t.used && !free) free = &t;
        if (t.used && (int32_t)(oldest->lastTry - t.lastTry) > 0) oldest = &t;
    }
    LoginTrack &t = free ? *free : *oldest;
    t = LoginTrack{ip, 0, 0, millis(), true};
    return t;
}

// ---- request helpers ----------------------------------------------------------

static void sendJson(AsyncWebServerRequest *req, int code, const String &body) {
    AsyncWebServerResponse *r = req->beginResponse(code, "application/json", body);
    r->addHeader("Cache-Control", "no-store");
    req->send(r);
}

// Every API route needs the session cookie. State-changing calls also need a custom header:
// browsers will not add one cross-site without a CORS preflight, which (together with the
// SameSite=Strict cookie) stops other web pages from driving the API with your login.
static bool guard(AsyncWebServerRequest *req, bool mutating) {
    if (!isAuthed(req)) { sendJson(req, 401, "{\"error\":\"login\"}"); return false; }
    if (mutating && !req->hasHeader("X-Requested-With")) {
        req->send(403, "text/plain", "missing X-Requested-With header");
        return false;
    }
    return true;
}

static String param(AsyncWebServerRequest *req, const char *name) {
    return req->hasParam(name, true) ? req->getParam(name, true)->value() : String();
}

static bool parseUInt(const String &s, uint32_t maxValue, uint32_t &out) {
    if (s.length() == 0 || s.length() > 9) return false;
    for (size_t i = 0; i < s.length(); i++) if (!isdigit((unsigned char)s[i])) return false;
    uint32_t v = (uint32_t)s.toInt();
    if (v > maxValue) return false;
    out = v;
    return true;
}

// "default" -> SPEED_DEFAULT, otherwise kbit/s (0 = unlimited).
static bool parseSpeed(const String &s, uint32_t &out) {
    if (s == "default") { out = SPEED_DEFAULT; return true; }
    return parseUInt(s, MAX_SPEED_KBPS, out);
}

static void textReply(AsyncWebServerRequest *req, bool ok, const char *notFound = "device not found") {
    req->send(ok ? 200 : 404, "text/plain", ok ? "ok" : notFound);
}

// ---- status JSON ------------------------------------------------------------

static void fillApps(JsonArray arr, const uint64_t *bytes) {
    for (int a = 0; a < APP_COUNT; a++) {
        uint64_t kb = bytes[a] >> 10;
        if (kb == 0) continue;
        JsonArray pair = arr.add<JsonArray>();
        pair.add(a);
        pair.add(kb);
    }
}

// The Host header of a request that came to us only because DNS sent a paused user here
// ("example.com", "connectivitycheck.gstatic.com"): anything that is not our own address.
static bool foreignHost(AsyncWebServerRequest *req) {
    String host = req->host();
    int colon = host.indexOf(':');
    if (colon >= 0) host = host.substring(0, colon);
    if (host.length() == 0) return false;
    if (host == WiFi.softAPIP().toString() || host == WiFi.localIP().toString()) return false;
    if (host == "usage.lan" || host == "my.usage") return false;
    return true;
}

static void redirectToUsage(AsyncWebServerRequest *req) {
    req->redirect(String("http://") + WiFi.softAPIP().toString() + "/my_usage");
}

static bool uiMissing = false;           // the firmware was built without the dashboard pages

static const char *resetReasonText() { return policy_reasonText(esp_reset_reason()); }

static String buildStatusJson() {
    JsonDocument doc;

    JsonObject sys = doc["sys"].to<JsonObject>();
    sys["version"]         = FW_VERSION;
    sys["uptime"]          = (uint32_t)(millis() / 1000);
    sys["heap"]            = ESP.getFreeHeap();
    sys["upstream"]        = wifiRepeater_isUpstreamConnected();
    sys["staSsid"]         = settings_getStaSsid();
    sys["apSsid"]          = settings_getApSsid();
    sys["staIp"]           = wifiRepeater_getStaIp().toString();
    sys["apIp"]            = wifiRepeater_getApIp().toString();
    sys["rssi"]            = wifiRepeater_getRssi();
    sys["channel"]         = wifiRepeater_getChannel();
    sys["counting"]        = quota_hooksInstalled();
    sys["defaultPassword"] = settings_isDefaultAdminPassword();
    sys["telegram"]        = settings_telegramConfigured();
    sys["time"]            = (uint32_t)time(nullptr);
    sys["txLevel"]         = wifiRepeater_getTxLevel();
    sys["internetOff"]     = quota_internetOff();
    sys["notify"]          = quota_noticeEnabled();
    sys["apMac"]           = WiFi.softAPmacAddress();
    sys["staMac"]          = WiFi.macAddress();
    sys["saveFailures"]    = quota_saveFailures();
    sys["lowMem"]          = sysinfo_lowMemory();
    sys["uiMissing"]       = uiMissing;
    sys["resetReason"]     = resetReasonText();
    sys["tz"]              = settings_getTimeZone();

    AdblockInfo ab;
    adblock_info(ab);
    JsonObject adb = doc["adblock"].to<JsonObject>();
    adb["enabled"]     = ab.enabled;
    adb["names"]       = ab.listNames;
    adb["userBlocks"]  = ab.userBlocks;
    adb["userAllows"]  = ab.userAllows;
    adb["blockedTotal"] = ab.blockedTotal;

    SpeedConfig sp = quota_getSpeedConfig();
    JsonObject speed = doc["speed"].to<JsonObject>();
    speed["globalDown"]  = sp.globalDownKbps;
    speed["globalUp"]    = sp.globalUpKbps;
    speed["defaultDown"] = sp.defaultDownKbps;
    speed["defaultUp"]   = sp.defaultUpKbps;

    GroupView gv[GROUPS_MAX];
    int gn = groups_snapshot(gv, GROUPS_MAX);
    JsonArray gr = doc["groups"].to<JsonArray>();
    for (int i = 0; i < gn; i++) {
        JsonObject o = gr.add<JsonObject>();
        o["id"] = gv[i].id; o["name"] = gv[i].name; o["limitMB"] = gv[i].limitMB;
        o["down"] = gv[i].downKbps; o["up"] = gv[i].upKbps; o["members"] = gv[i].members;
    }

    // Heap, not stack: this runs from both the async_tcp task and loop().
    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    JsonArray arr = doc["devices"].to<JsonArray>();
    if (devs) {
        int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
        for (int i = 0; i < n; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["mac"]          = devs[i].macStr;
            o["name"]         = devs[i].name;
            o["userNo"]       = devs[i].userNo;
            o["ip"]           = devs[i].ip ? IPAddress(devs[i].ip).toString() : String("");
            o["bytesToday"]   = devs[i].bytesToday;
            o["bytesAllTime"] = devs[i].bytesAllTime;
            o["limitMB"]      = devs[i].dailyLimitMB;
            o["down"]         = devs[i].downKbps == SPEED_DEFAULT ? -1 : (int64_t)devs[i].downKbps;   // -1 = default
            o["up"]           = devs[i].upKbps   == SPEED_DEFAULT ? -1 : (int64_t)devs[i].upKbps;
            o["blocked"]      = devs[i].blocked;
            o["whitelisted"]  = devs[i].whitelisted;
            o["online"]       = devs[i].online;
            o["rssi"]         = devs[i].rssi;
            uint32_t nowMs = millis();
            o["pauseMin"]     = devs[i].pauseUntilMs && (int32_t)(nowMs - devs[i].pauseUntilMs) < 0
                                ? (devs[i].pauseUntilMs - nowMs + 59999) / 60000 : 0;
            o["group"]        = groups_ofMac(devs[i].macStr);
            bool haveHist = false;
            for (int k = 0; k < RSSI_HIST; k++) if (devs[i].rssiHist[k]) { haveHist = true; break; }
            if (haveHist) {
                JsonArray rh = o["rssiHist"].to<JsonArray>();
                for (int k = 0; k < RSSI_HIST; k++) rh.add(devs[i].rssiHist[(devs[i].rssiHead + k) % RSSI_HIST]);
            }
            o["ads"]          = adblock_blockedFor(devs[i].ip);
            JsonArray cats = o["cats"].to<JsonArray>();
            for (int c = 0; c < CAT_COUNT; c++) cats.add(devs[i].catToday[c] >> 10);                   // KB per category
        }
        delete[] devs;
    }

    JsonArray dns = doc["dns"].to<JsonArray>();
    DnsLogEntry *entries = new (std::nothrow) DnsLogEntry[DNS_LOG_SIZE];
    if (entries) {
        int dn = dnsMonitor_snapshot(entries, DNS_LOG_SIZE);
        uint32_t nowMs = millis();
        if (dn > 15) dn = 15;                       // the dashboard shows 15: do not put 40 in every push
        for (int i = 0; i < dn; i++) {
            JsonObject o = dns.add<JsonObject>();
            char who[40];
            if (!quota_labelForIp((uint32_t)entries[i].clientIp, who, sizeof(who))) strcpy(who, "");
            o["ip"]     = entries[i].clientIp.toString();
            o["who"]    = who;
            o["domain"] = entries[i].domain;
            o["app"]    = entries[i].app;
            o["blk"]    = entries[i].blocked;
            o["ageSec"] = (nowMs - entries[i].timestamp) / 1000;
        }
        delete[] entries;
    }

    String out;
    serializeJson(doc, out);
    return out;
}

static void handleWsEvent(AsyncWebSocket *, AsyncWebSocketClient *client,
                          AwsEventType type, void *, uint8_t *, size_t) {
    if (type == WS_EVT_CONNECT) {
        if (ws.count() > 4) { client->close(); return; }     // every client gets its own copy of every push
        client->text(buildStatusJson());
    }
}

// ---- routes -----------------------------------------------------------------

// Every device action is "POST mac=..." and answers 200 / 404.
static void deviceAction(AsyncWebServerRequest *req, bool (*fn)(const char *)) {
    if (!guard(req, true)) return;
    String mac = param(req, "mac");
    if (mac.length() == 0) { req->send(400, "text/plain", "missing mac"); return; }
    textReply(req, fn(mac.c_str()));
}

// The dashboard pages are compiled into the firmware (gzipped, see scripts/embed_ui.py), so
// they can never be missing, half written or of another version than the firmware.
static const String UI_ETAG = String("\"") + FW_VERSION + "-" + __DATE__ + " " + __TIME__ + "\"";

static void sendRecovery(AsyncWebServerRequest *req) {
    req->send(503, "text/plain", "This firmware was built without the dashboard pages. Rebuild it (scripts/embed_ui.py) and flash again.");
}

static void sendGzPage(AsyncWebServerRequest *req, const uint8_t *data, size_t len, bool cacheable) {
    if (!len) { sendRecovery(req); return; }
    if (cacheable && req->hasHeader("If-None-Match") && req->header("If-None-Match") == UI_ETAG) {
        req->send(304);                                           // the browser already has this exact build
        return;
    }
    AsyncWebServerResponse *r = req->beginResponse(200, "text/html", data, len);
    r->addHeader("Content-Encoding", "gzip");
    // Kept on the pages only: adding these to every API response costs heap
    // (a std::list node and two Strings each) exactly when memory is tight.
    r->addHeader("X-Frame-Options", "DENY");
    r->addHeader("X-Content-Type-Options", "nosniff");
    r->addHeader("Referrer-Policy", "no-referrer");
    if (cacheable) {
        r->addHeader("ETag", UI_ETAG);
        r->addHeader("Cache-Control", "private, no-cache");       // always revalidated, so a new firmware shows at once
    } else {
        r->addHeader("Cache-Control", "no-store");
    }
    req->send(r);
}

static void sendPage(AsyncWebServerRequest *req, const char *path) {
    if (!strcmp(path, "/index.html"))      sendGzPage(req, UI_INDEX_GZ, UI_INDEX_GZ_len, true);
    else if (!strcmp(path, "/login.html")) sendGzPage(req, UI_LOGIN_GZ, UI_LOGIN_GZ_len, true);
    else                                   sendRecovery(req);
}

void webServer_init() {
    adminPass = settings_getAdminPassword();

    uiMissing = !UI_INDEX_GZ_len || !UI_LOGIN_GZ_len;
    if (uiMissing) Serial.println("[WEB] this firmware has no dashboard pages built in");

    // Under a burst of requests the heap can run out while ESPAsyncWebServer is
    // building a response, which aborts the chip (operator new cannot even
    // allocate the bad_alloc exception). Refuse new work while memory is short;
    // the smallest possible response then has a 12 KB reserve to live in.
    server.addMiddleware([](AsyncWebServerRequest *req, ArMiddlewareNext next) {
        if (ESP.getFreeHeap() < 20 * 1024 || ESP.getMaxAllocHeap() < 12 * 1024) {
            // No response object: closing costs no allocation and releases the connection
            // (and its buffers) at once. The browser simply retries.
            if (req->client()) req->client()->close();
            return;
        }
        next();
    });

    ws.setFilter([](AsyncWebServerRequest *req) { return isAuthed(req); });
    ws.onEvent(handleWsEvent);
    server.addHandler(&ws);

    // ---- pages ----
    server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (foreignHost(req)) { redirectToUsage(req); return; }           // a paused user's browser
        if (uiMissing) { sendRecovery(req); return; }                     // repair page
        if (!isAuthed(req)) { req->redirect("/login"); return; }
        sendPage(req, "/index.html");
    });
    server.on("/login", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (foreignHost(req)) { redirectToUsage(req); return; }
        if (uiMissing) { sendRecovery(req); return; }
        if (isAuthed(req)) { req->redirect("/"); return; }
        sendPage(req, "/login.html");
    });
    server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest *req) { req->send(204); });

    // ---- "my usage": open to everybody, but each device only ever sees itself (found by its address) ----
    auto usagePage = [](AsyncWebServerRequest *req) {
        sendGzPage(req, UI_MY_GZ, UI_MY_GZ_len, false);
    };
    server.on("/my_usage", HTTP_GET, usagePage);
    server.on("/my", HTTP_GET, usagePage);
    server.on("/usage", HTTP_GET, usagePage);

    server.on("/api/my", HTTP_GET, [](AsyncWebServerRequest *req) {
        ClientInfo ci;
        if (!quota_clientInfo((uint32_t)req->client()->remoteIP(), ci)) { sendJson(req, 404, "{\"error\":\"unknown\"}"); return; }
        JsonDocument doc;
        uint32_t pct = ci.limitMB ? (uint32_t)(ci.bytesToday * 100ULL / ((uint64_t)ci.limitMB * 1048576ULL)) : 0;
        const char *state = "ok";
        if (quota_internetOff() && !ci.whitelisted) state = "off";
        else if (ci.quotaHit)                        state = "limit";
        else if (ci.blocked)                         state = "blocked";
        else if (ci.extBlock & EXT_SCHED)            state = "schedule";
        else if (ci.extBlock & EXT_MONTH)            state = "cap";
        else if (ci.limitMB && pct >= QUOTA_WARN_PERCENT) state = "warn";
        char label[40];
        if (ci.name[0]) strlcpy(label, ci.name, sizeof(label)); else snprintf(label, sizeof(label), "User %u", ci.userNo);
        doc["name"] = label;
        doc["state"] = state;
        doc["pending"] = ci.warnPending;
        doc["usedBytes"] = ci.bytesToday;
        doc["limitMB"] = ci.limitMB;
        doc["down"] = ci.downKbps;
        doc["up"] = ci.upKbps;
        doc["ads"] = adblock_blockedFor((uint32_t)req->client()->remoteIP());

        uint64_t *ab = (uint64_t *)malloc(APP_COUNT * sizeof(uint64_t));
        uint32_t (*hours)[CAT_COUNT] = (uint32_t (*)[CAT_COUNT])malloc(24 * CAT_COUNT * sizeof(uint32_t));
        uint32_t *mask = (uint32_t *)malloc(APP_COUNT * sizeof(uint32_t));
        JsonArray cats = doc["cats"].to<JsonArray>();
        JsonArray apps = doc["apps"].to<JsonArray>();
        JsonArray hs = doc["hours"].to<JsonArray>();
        uint64_t catSum[CAT_COUNT] = {0};
        if (ab && quota_appBytes(ci.macStr, ab)) {
            // Add up the categories before the biggest-six loop clears the entries it picks.
            for (int a = 0; a < APP_COUNT; a++) catSum[apps_category(a)] += ab[a];
            for (int k = 0; k < 6; k++) {
                int best = -1;
                for (int a = 1; a < APP_COUNT; a++) if (ab[a] > 0 && (best < 0 || ab[a] > ab[best])) best = a;
                if (best < 0) break;
                JsonArray p = apps.add<JsonArray>();
                p.add(apps_name(best));
                p.add((uint32_t)(ab[best] >> 10));
                ab[best] = 0;
            }
        }
        for (int c = 0; c < CAT_COUNT; c++) cats.add((double)catSum[c]);
        if (hours && mask && quota_hourly(ci.macStr, hours, mask)) {
            for (int h = 0; h < 24; h++) { JsonArray row = hs.add<JsonArray>(); for (int c = 0; c < CAT_COUNT; c++) row.add(hours[h][c]); }
        }
        free(ab); free(hours); free(mask);
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });
    server.on("/api/my/ack", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!req->hasHeader("X-Requested-With")) { req->send(403, "text/plain", "missing X-Requested-With header"); return; }
        quota_ackNotice((uint32_t)req->client()->remoteIP());
        req->send(200, "text/plain", "ok");
    });
    server.on("/api/notify", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        quota_setNoticeEnabled(param(req, "on") == "1");
        req->send(200, "text/plain", "ok");
    });

    // ---- login / logout ----
    server.on("/api/login", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!req->hasHeader("X-Requested-With")) { req->send(403, "text/plain", "missing X-Requested-With header"); return; }
        LoginTrack &t = trackFor((uint32_t)req->client()->remoteIP());
        uint32_t now = millis();
        t.lastTry = now;
        if (t.lockUntil && (int32_t)(now - t.lockUntil) < 0) {
            sendJson(req, 429, String("{\"error\":\"locked\",\"retryIn\":") + ((t.lockUntil - now) / 1000 + 1) + "}");
            return;
        }
        bool ok = ctEqualsStr(param(req, "user"), String(WEB_ADMIN_USER)) & ctEqualsStr(param(req, "pass"), adminPass);
        if (!ok) {
            if (++t.fails >= LOGIN_MAX_FAILS) { t.fails = 0; t.lockUntil = now + LOGIN_LOCK_MS; }
            sendJson(req, 401, "{\"error\":\"bad\"}");
            return;
        }
        t.fails = 0;
        t.lockUntil = 0;
        Session *s = createSession();
        AsyncWebServerResponse *r = req->beginResponse(200, "application/json", "{\"ok\":true}");
        r->addHeader("Cache-Control", "no-store");
        r->addHeader("Set-Cookie", String("sid=") + s->token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" + (SESSION_TTL_MS / 1000));
        req->send(r);
    });

    server.on("/api/logout", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        endSession(req);
        AsyncWebServerResponse *r = req->beginResponse(200, "application/json", "{\"ok\":true}");
        r->addHeader("Set-Cookie", "sid=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
        req->send(r);
    });

    // ---- live data ----
    server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        if (sysinfo_lowMemory()) { req->send(503, "text/plain", "low memory"); return; }
        sendJson(req, 200, buildStatusJson());
    });

    // Names of the categories and apps, in id order. Fetched once by the dashboard.
    server.on("/api/catalog", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        JsonArray cats = doc["cats"].to<JsonArray>();
        for (int c = 0; c < CAT_COUNT; c++) cats.add(apps_catName(c));
        JsonArray apps = doc["apps"].to<JsonArray>();
        for (int a = 0; a < APP_COUNT; a++) {
            JsonArray p = apps.add<JsonArray>();
            p.add(apps_name(a));
            p.add(apps_category(a));
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    // Per-app usage today, in KB: for everybody together and for each device.
    server.on("/api/apps", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        uint64_t bytes[APP_COUNT];
        quota_appBytes(nullptr, bytes);
        fillApps(doc["total"].to<JsonArray>(), bytes);
        JsonObject perDevice = doc["devices"].to<JsonObject>();
        DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
        if (devs) {
            int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
            for (int i = 0; i < n; i++) {
                if (!quota_appBytes(devs[i].macStr, bytes)) continue;
                fillApps(perDevice[String(devs[i].macStr)].to<JsonArray>(), bytes);
            }
            delete[] devs;
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    // ---- device actions ----
    server.on("/api/block",   HTTP_POST, [](AsyncWebServerRequest *req) { deviceAction(req, quota_block); });
    server.on("/api/unblock", HTTP_POST, [](AsyncWebServerRequest *req) { deviceAction(req, quota_unblock); });

    server.on("/api/setLimit", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t mb;
        if (!parseUInt(param(req, "mb"), 10000000, mb)) {
            req->send(400, "text/plain", "mb must be 0 - 10000000 (0 = unlimited)"); return;
        }
        textReply(req, quota_setLimit(param(req, "mac").c_str(), mb));
    });

    server.on("/api/pause", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t minutes;
        if (!parseUInt(param(req, "minutes"), 1440, minutes)) { req->send(400, "text/plain", "minutes must be 0 - 1440"); return; }
        textReply(req, quota_pause(param(req, "mac").c_str(), minutes));
    });

    // ---- per-app rules for one device ----
    server.on("/api/apprules", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        String mac = req->hasParam("mac") ? req->getParam("mac")->value() : String();
        AppRuleView v;
        if (!quota_getAppRules(mac.c_str(), v)) { req->send(404, "text/plain", "device not found"); return; }
        JsonDocument doc;
        JsonArray block = doc["block"].to<JsonArray>();
        for (int a = 0; a < APP_COUNT; a++) if (v.blockMask & (1ULL << a)) block.add(a);
        JsonArray limits = doc["limits"].to<JsonArray>();
        for (int k = 0; k < v.n; k++) {
            JsonObject o = limits.add<JsonObject>();
            o["app"] = v.app[k];
            o["mb"]  = v.mb[k];
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });
    server.on("/api/appblock", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t app;
        if (!parseUInt(param(req, "app"), APP_COUNT - 1, app)) { req->send(400, "text/plain", "bad app"); return; }
        textReply(req, quota_appBlock(param(req, "mac").c_str(), (uint8_t)app, param(req, "on") == "1"));
    });
    server.on("/api/applimit", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t app, mb;
        if (!parseUInt(param(req, "app"), APP_COUNT - 1, app) || !parseUInt(param(req, "mb"), 10000000, mb)) {
            req->send(400, "text/plain", "bad app or MB (0 - 10000000)"); return;
        }
        textReply(req, quota_appLimit(param(req, "mac").c_str(), (uint8_t)app, mb));
    });

    // ---- device groups (profiles) ----
    server.on("/api/groups/save", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t id, limit, down, up;
        if (!parseUInt(param(req, "id"), GROUPS_MAX - 1, id) || !parseUInt(param(req, "limitMB"), 10000000, limit) ||
            !parseUInt(param(req, "down"), MAX_SPEED_KBPS, down) || !parseUInt(param(req, "up"), MAX_SPEED_KBPS, up)) {
            req->send(400, "text/plain", "bad group fields"); return;
        }
        if (!groups_save((int)id, param(req, "name").c_str(), limit, down, up)) {
            req->send(400, "text/plain", "bad name (1-23 characters)"); return;
        }
        req->send(200, "text/plain", "ok");
    });
    server.on("/api/groups/assign", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String g = param(req, "group");
        int id = -1;
        if (!(g == "" || g == "-1" || g == "none")) {
            uint32_t v;
            if (!parseUInt(g, GROUPS_MAX - 1, v)) { req->send(400, "text/plain", "bad group"); return; }
            id = (int)v;
        }
        textReply(req, groups_assign(param(req, "mac").c_str(), id), "device or group not found");
    });
    server.on("/api/groups/remove", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t id;
        if (!parseUInt(param(req, "id"), GROUPS_MAX - 1, id)) { req->send(400, "text/plain", "bad id"); return; }
        textReply(req, groups_remove((int)id), "group not found");
    });

    server.on("/api/whitelist", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        textReply(req, quota_setWhitelist(param(req, "mac").c_str(), param(req, "enabled") == "1"));
    });

    server.on("/api/rename", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        if (!quota_setName(param(req, "mac").c_str(), param(req, "name").c_str())) {
            req->send(400, "text/plain", "device not found, or the name is longer than 32 bytes"); return;
        }
        req->send(200, "text/plain", "ok");
    });

    // One user's speed cap. down / up: "default", or kbit/s (0 = unlimited).
    server.on("/api/speed", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t down, up;
        if (!parseSpeed(param(req, "down"), down) || !parseSpeed(param(req, "up"), up)) {
            req->send(400, "text/plain", "speed must be 'default' or 0 - 1000000 kbit/s"); return;
        }
        textReply(req, quota_setDeviceSpeed(param(req, "mac").c_str(), down, up));
    });

    // Global cap (everybody together) and the default cap per user.
    server.on("/api/speedDefaults", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        SpeedConfig c;
        if (!parseUInt(param(req, "gdown"), MAX_SPEED_KBPS, c.globalDownKbps) ||
            !parseUInt(param(req, "gup"),   MAX_SPEED_KBPS, c.globalUpKbps) ||
            !parseUInt(param(req, "ddown"), MAX_SPEED_KBPS, c.defaultDownKbps) ||
            !parseUInt(param(req, "dup"),   MAX_SPEED_KBPS, c.defaultUpKbps)) {
            req->send(400, "text/plain", "speeds must be 0 - 1000000 kbit/s (0 = unlimited)"); return;
        }
        quota_setSpeedConfig(c);
        req->send(200, "text/plain", "ok");
    });

    // ---- teaching the repeater new apps ----
    server.on("/api/learn", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        JsonArray rules = doc["rules"].to<JsonArray>();
        AppRule list[MAX_CUSTOM_RULES];
        int rn = apps_customList(list, MAX_CUSTOM_RULES);
        for (int i = 0; i < rn; i++) {
            JsonObject o = rules.add<JsonObject>();
            o["suffix"] = list[i].suffix;
            o["app"]    = list[i].app;
        }
        JsonArray unknown = doc["unknown"].to<JsonArray>();
        UnknownDomain *u = new (std::nothrow) UnknownDomain[UNKNOWN_DOMAIN_MAX];
        if (u) {
            int un = dnsMonitor_unknownSnapshot(u, UNKNOWN_DOMAIN_MAX);
            for (int i = 0; i < un; i++) {
                JsonObject o = unknown.add<JsonObject>();
                char who[40];
                if (!quota_labelForIp(u[i].clientIp, who, sizeof(who))) strcpy(who, "");
                o["domain"] = u[i].domain;
                o["count"]  = u[i].count;
                o["who"]    = who;
            }
            delete[] u;
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    server.on("/api/rules/add", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t app;
        String suffix = param(req, "suffix");
        suffix.toLowerCase();
        if (!parseUInt(param(req, "app"), APP_COUNT - 1, app) || !apps_customAdd(suffix.c_str(), (uint8_t)app)) {
            req->send(400, "text/plain", "invalid domain, or the rule list is full (24 rules)"); return;
        }
        req->send(200, "text/plain", "ok");
    });
    server.on("/api/rules/del", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        textReply(req, apps_customRemove(param(req, "suffix").c_str()), "rule not found");
    });
    server.on("/api/unknown/clear", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        dnsMonitor_unknownClear();
        req->send(200, "text/plain", "ok");
    });

    // Ping is asynchronous: POST starts it, GET polls the result.
    server.on("/api/ping", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String host = param(req, "host");
        if (host.length() == 0) host = "8.8.8.8";
        if (!diagnostics_pingStart(host)) {
            req->send(409, "text/plain", "invalid host, or a ping is already running"); return;
        }
        sendJson(req, 202, diagnostics_pingResult());
    });
    server.on("/api/ping", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, diagnostics_pingResult());
    });

    // ---- settings: current SSIDs only. Passwords and the bot token are never sent back. ----
    server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        doc["sta_ssid"]        = settings_getStaSsid();
        doc["ap_ssid"]         = settings_getApSsid();
        doc["telegram"]        = settings_telegramConfigured();
        doc["defaultPassword"] = settings_isDefaultAdminPassword();
        doc["tz"]              = settings_getTimeZone();
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    server.on("/api/timezone", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String tz = param(req, "tz");
        if (!settings_setTimeZone(tz)) { req->send(400, "text/plain", "Invalid time zone (POSIX TZ, e.g. EET-2EEST,M4.5.5/0,M10.5.4/24)"); return; }
        configTzTime(tz.c_str(), NTP_SERVER);          // applies at once, no reboot
        req->send(200, "text/plain", "ok");
    });

    server.on("/api/settings", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        SettingsResult r = settings_update(
            param(req, "sta_ssid"), param(req, "sta_password"),
            param(req, "ap_ssid"),  param(req, "ap_password"),
            param(req, "admin_password"),
            param(req, "tg_token"), param(req, "tg_chat_id"));

        if (r.error.length()) { req->send(400, "text/plain", r.error); return; }
        if (!r.changed)       { req->send(200, "text/plain", "no changes"); return; }
        req->send(200, "text/plain", "saved, rebooting...");
        restartPending = true;
        restartAt = millis() + 800;            // let the response flush first
    });

    server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        req->send(200, "text/plain", "rebooting...");
        restartPending = true;
        restartAt = millis() + 800;
    });

    // ---- forget a device that is not connected (a stale or unwanted entry) ----
    server.on("/api/forget", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String mac = param(req, "mac");
        if (!quota_forget(mac.c_str())) { req->send(409, "text/plain", "device not found, or it is connected right now"); return; }
        req->send(200, "text/plain", "ok");
    });

    // ---- "internet off" for everybody (trusted devices keep theirs) ----
    server.on("/api/internet", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        quota_setInternetOff(param(req, "off") == "1");
        req->send(200, "text/plain", "ok");
    });

    // ---- when and what: one user (mac) or everybody (mac=all) ----
    server.on("/api/user", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        if (sysinfo_lowMemory()) { req->send(503, "text/plain", "low memory"); return; }
        String mac = req->hasParam("mac") ? req->getParam("mac")->value() : String("all");
        bool all = mac == "all";
        uint32_t (*hours)[CAT_COUNT] = (uint32_t (*)[CAT_COUNT])malloc(24 * CAT_COUNT * sizeof(uint32_t));
        uint32_t *mask = (uint32_t *)malloc(APP_COUNT * sizeof(uint32_t));
        if (!hours || !mask) { free(hours); free(mask); req->send(503, "text/plain", "low memory"); return; }
        if (!quota_hourly(all ? nullptr : mac.c_str(), hours, mask)) { free(hours); free(mask); req->send(404, "text/plain", "device not found"); return; }
        JsonDocument doc;
        JsonArray hs = doc["hours"].to<JsonArray>();
        for (int h = 0; h < 24; h++) {
            JsonArray row = hs.add<JsonArray>();
            for (int c = 0; c < CAT_COUNT; c++) row.add(hours[h][c]);
        }
        JsonArray am = doc["apps"].to<JsonArray>();
        for (int a = 0; a < APP_COUNT; a++) if (mask[a]) { JsonArray p = am.add<JsonArray>(); p.add(a); p.add(mask[a]); }
        free(hours); free(mask);
        JsonArray top = doc["top"].to<JsonArray>();
        if (!all) {
            DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
            if (devs) {
                int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
                uint32_t ip = 0;
                for (int i = 0; i < n; i++) if (mac.equalsIgnoreCase(devs[i].macStr)) ip = devs[i].ip;
                delete[] devs;
                TopDomain t[12];
                int tn = dnsMonitor_top(ip, t, 12);
                for (int i = 0; i < tn; i++) { JsonArray p = top.add<JsonArray>(); p.add(t[i].domain); p.add(t[i].count); p.add(t[i].app); }
            }
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    // ---- which DNS the repeater asks ----
    server.on("/api/dns", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        int n;
        const DnsPreset *pr = dnsMonitor_presets(n);
        doc["preset"] = dnsMonitor_preset();
        JsonArray list = doc["presets"].to<JsonArray>();
        for (int i = 0; i < n; i++) { JsonObject o = list.add<JsonObject>(); o["name"] = pr[i].name; o["a"] = pr[i].a; o["b"] = pr[i].b; }
        IPAddress ca, cb, sa, sb;
        dnsMonitor_custom(ca, cb);
        dnsMonitor_servers(sa, sb);
        doc["customA"] = ca == IPAddress(0, 0, 0, 0) ? String("") : ca.toString();
        doc["customB"] = cb == IPAddress(0, 0, 0, 0) ? String("") : cb.toString();
        doc["activeA"] = sa.toString();
        doc["activeB"] = sb == IPAddress(0, 0, 0, 0) ? String("") : sb.toString();
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });
    server.on("/api/dns", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t preset;
        if (!parseUInt(param(req, "preset"), 255, preset)) { req->send(400, "text/plain", "bad preset"); return; }
        String err;
        if (!dnsMonitor_setUpstream((uint8_t)preset, param(req, "a").c_str(), param(req, "b").c_str(), err)) { req->send(400, "text/plain", err); return; }
        req->send(200, "text/plain", "ok");
    });

    // ---- Telegram alerts, internet-off hours, restart log ----
    server.on("/api/alerts", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, String("{\"mask\":") + alerts_mask() + ",\"telegram\":" + (settings_telegramConfigured() ? "true" : "false") + "}");
    });
    server.on("/api/alerts", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t m = 0;
        if (!parseUInt(param(req, "mask"), ALERT_ALL, m)) { req->send(400, "text/plain", "mask 0-31"); return; }
        alerts_set((uint8_t)m);
        sendJson(req, 200, "{\"ok\":true}");
    });
    server.on("/api/restarts", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, policy_restartsJson());
    });
    server.on("/api/schedules", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        DeviceUsage *devs = (DeviceUsage *)calloc(MAX_TRACKED_DEVICES, sizeof(DeviceUsage));
        if (!devs) { req->send(503, "text/plain", "low memory"); return; }
        int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
        JsonDocument doc;
        doc["weekend"] = schedule_weekendMask();
        JsonArray arr = doc["devices"].to<JsonArray>();
        for (int i = 0; i < n; i++) {
            Sched s; memset(&s, 0, sizeof(s));
            schedule_get(devs[i].mac, s);
            JsonObject o = arr.add<JsonObject>();
            o["mac"] = devs[i].macStr; o["user"] = devs[i].userNo; o["name"] = devs[i].name;
            JsonArray wd = o["wd"].to<JsonArray>(); wd.add(s.wd.start); wd.add(s.wd.end);
            JsonArray we = o["we"].to<JsonArray>(); we.add(s.we.start); we.add(s.we.end);
        }
        free(devs);
        String out; serializeJson(doc, out);
        sendJson(req, 200, out);
    });
    server.on("/api/schedules", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint8_t mac[6];
        uint32_t v[4];
        const char *keys[4] = {"wdS", "wdE", "weS", "weE"};
        if (!schedule_parseMac(param(req, "mac").c_str(), mac)) { req->send(400, "text/plain", "bad mac"); return; }
        for (int i = 0; i < 4; i++) if (!parseUInt(param(req, keys[i]), 1439, v[i])) { req->send(400, "text/plain", "times are minutes 0-1439"); return; }
        if (!schedule_set(mac, {(uint16_t)v[0], (uint16_t)v[1]}, {(uint16_t)v[2], (uint16_t)v[3]})) { req->send(409, "text/plain", "too many schedules (24 devices at most)"); return; }
        sendJson(req, 200, "{\"ok\":true}");
    });
    server.on("/api/schedules/weekend", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t m = 0;
        if (!parseUInt(param(req, "mask"), 127, m)) { req->send(400, "text/plain", "mask 0-127"); return; }
        schedule_setWeekendMask((uint8_t)m);
        sendJson(req, 200, "{\"ok\":true}");
    });

    // ---- channel check (advice only) ----
    server.on("/api/channels", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, channelScan_json());
    });
    server.on("/api/channels/scan", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        channelScan_request();
        sendJson(req, 200, "{\"ok\":true}");
    });

    // ---- usage history and the monthly plan ----
    server.on("/api/usage/range", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        auto epoch = [](const String &s, uint32_t &out) {          // 10-digit epoch seconds (parseUInt stops at 9 digits)
            if (s.length() == 0 || s.length() > 10) return false;
            for (size_t i = 0; i < s.length(); i++) if (!isdigit((unsigned char)s[i])) return false;
            unsigned long long v = strtoull(s.c_str(), nullptr, 10);
            if (v > 4294967295ULL) return false;
            out = (uint32_t)v;
            return true;
        };
        uint32_t from = 0, to = 0;
        if (!req->hasParam("from") || !req->hasParam("to") ||
            !epoch(req->getParam("from")->value(), from) ||
            !epoch(req->getParam("to")->value(), to) || to <= from) {
            req->send(400, "text/plain", "from and to (epoch seconds, to > from) are required");
            return;
        }
        int user = -1;
        if (req->hasParam("user") && req->getParam("user")->value() != "all") {
            uint32_t u;
            if (!parseUInt(req->getParam("user")->value(), 255, u)) { req->send(400, "text/plain", "bad user"); return; }
            user = (int)u;
        }
        sendJson(req, 200, history_rangeJson(from, to, user));
    });
    server.on("/api/plan", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, history_planJson());
    });
    server.on("/api/plan", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t cap = 0, day = 0;
        if (!parseUInt(param(req, "capGB"), 100000, cap) || !parseUInt(param(req, "resetDay"), 28, day) || day < 1) {
            req->send(400, "text/plain", "capGB 0-100000 and resetDay 1-28 are required");
            return;
        }
        uint32_t ucap = 0, enf = 0;
        String us = param(req, "userCapGB"), es = param(req, "enforce");
        if ((us.length() && !parseUInt(us, 100000, ucap)) || (es.length() && !parseUInt(es, 2, enf))) {
            req->send(400, "text/plain", "userCapGB 0-100000 and enforce 0-2");
            return;
        }
        if (!history_setPlan(param(req, "name").c_str(), (int)cap, (int)day, param(req, "auto") == "1", (int)ucap, (int)enf)) {
            req->send(400, "text/plain", "bad plan name");
            return;
        }
        sendJson(req, 200, "{\"ok\":true}");
    });

    // ---- settings file (no password) and the encrypted backup ----
    server.on("/api/export", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        String out = backup_settingsJson();
        if (out.length() == 0) { req->send(503, "text/plain", "low memory"); return; }
        AsyncWebServerResponse *r = req->beginResponse(200, "application/json", out);
        r->addHeader("Content-Disposition", "attachment; filename=\"repeater-settings.json\"");
        r->addHeader("Cache-Control", "no-store");
        req->send(r);
    });

    server.on("/api/import", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String data = param(req, "data");
        if (data.length() == 0 || data.length() > 20000) { req->send(400, "text/plain", "bad file"); return; }
        if (backup_applySettings(data) < 0) { req->send(400, "text/plain", "not a settings file from this project"); return; }
        sendJson(req, 200, "{\"ok\":true}");
    });

    // The password is typed for each backup; the file holds settings, the monthly plan and its 12 digests.
    server.on("/api/backup/export", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String pw = param(req, "password");
        if (pw.length() < BAK_PW_MIN || pw.length() > BAK_PW_MAX) { req->send(400, "text/plain", "password must be 8-64 characters"); return; }
        size_t len = 0;
        char *b64 = backup_sealNow(pw.c_str(), len);
        if (!b64) { req->send(503, "text/plain", "could not build the backup (low memory, try again)"); return; }
        String body(b64);
        free(b64);
        AsyncWebServerResponse *r = req->beginResponse(200, "text/plain", body);
        r->addHeader("Content-Disposition", "attachment; filename=\"repeater-backup.vortaxbak\"");
        r->addHeader("Cache-Control", "no-store");
        req->send(r);
    });

    server.on("/api/backup/restore", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String pw = param(req, "password"), data = param(req, "data");
        if (pw.length() < BAK_PW_MIN || pw.length() > BAK_PW_MAX) { req->send(400, "text/plain", "password must be 8-64 characters"); return; }
        if (data.length() == 0 || data.length() > 30000) { req->send(400, "text/plain", "bad file"); return; }
        int devices = 0; bool planBack = false;
        int rc = backup_restore(pw.c_str(), data.c_str(), data.length(), devices, planBack);
        if (rc == BAK_ERR_AUTH)   { req->send(403, "text/plain", "wrong password, or the file was changed"); return; }
        if (rc == BAK_ERR_MEM)    { req->send(503, "text/plain", "low memory, try again"); return; }
        if (rc != BAK_OK)         { req->send(400, "text/plain", "not a backup file from this project"); return; }
        sendJson(req, 200, String("{\"ok\":true,\"devices\":") + devices + ",\"plan\":" + (planBack ? "true" : "false") + "}");
    });

    // ---- Telegram backup: when it is sent and with which password ----
    server.on("/api/tgbackup", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        sendJson(req, 200, tgbackup_statusJson());
    });
    server.on("/api/tgbackup", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t mode = 0;
        if (!parseUInt(param(req, "mode"), 3, mode)) { req->send(400, "text/plain", "mode 0-3"); return; }
        String pw = param(req, "password");
        if (pw.length() && (pw.length() < BAK_PW_MIN || pw.length() > BAK_PW_MAX)) { req->send(400, "text/plain", "password must be 8-64 characters"); return; }
        if (!tgbackup_set((int)mode, pw.c_str())) { req->send(400, "text/plain", "set a password first"); return; }
        sendJson(req, 200, "{\"ok\":true}");
    });
    server.on("/api/tgbackup/send", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        if (!settings_telegramConfigured()) { req->send(400, "text/plain", "Telegram is not set up"); return; }
        if (!tgbackup_passwordSet()) { req->send(400, "text/plain", "set a backup password first"); return; }
        tgbackup_requestNow();
        sendJson(req, 200, "{\"ok\":true}");
    });

    // ---- memory and flash ----
    server.on("/api/sysinfo", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        SysInfo si;
        sysinfo_get(si);
        JsonDocument doc;
        doc["heapTotal"] = si.heapTotal;  doc["heapFree"] = si.heapFree;
        doc["heapMin"]   = si.heapMin;    doc["heapBlock"] = si.heapMaxBlock;
        doc["flashChip"] = si.flashChip;  doc["appSlot"] = si.appSlot;    doc["appUsed"] = si.appUsed;
        doc["storeTotal"] = si.storeTotal; doc["storeUsed"] = si.storeUsed;
        { uint32_t h, m; dnsMonitor_cacheStats(h, m); doc["dnsHits"] = h; doc["dnsMisses"] = m; }
        doc["nvsTotal"]  = si.nvsTotal;   doc["nvsUsed"] = si.nvsUsed;
        doc["cpu"]       = si.cpuMHz;
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });

    // ---- radio: transmit power level 0 (max) .. 3 ----
    server.on("/api/radio", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        uint32_t lv;
        if (!parseUInt(param(req, "level"), 3, lv)) { req->send(400, "text/plain", "level must be 0 - 3"); return; }
        wifiRepeater_setTxLevel((uint8_t)lv);
        req->send(200, "text/plain", "ok");
    });

    // ---- ad, tracker and site blocking ----
    server.on("/api/adblock", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        JsonDocument doc;
        AdblockInfo ab;
        adblock_info(ab);
        doc["enabled"] = ab.enabled;      doc["names"] = ab.listNames;
        doc["userBlocks"] = ab.userBlocks; doc["userAllows"] = ab.userAllows;
        doc["blockedTotal"] = ab.blockedTotal;
        doc["fileBytes"] = ab.fileBytes;  doc["maxBytes"] = HOSTS_FILE_MAX;
        doc["nvsFree"] = adblock_nvsFree();
        JsonArray arr = doc["recent"].to<JsonArray>();
        BlockedEntry *r = new (std::nothrow) BlockedEntry[24];
        if (r) {
            int n = adblock_recent(r, 24);
            for (int i = 0; i < n; i++) {
                JsonObject o = arr.add<JsonObject>();
                char who[40];
                if (!quota_labelForIp(r[i].clientIp, who, sizeof(who))) strcpy(who, "");
                o["domain"] = r[i].domain; o["count"] = r[i].count; o["who"] = who; o["v"] = r[i].verdict;
            }
            delete[] r;
        }
        String out;
        serializeJson(doc, out);
        sendJson(req, 200, out);
    });
    server.on("/api/adblock/enable", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        adblock_setEnabled(param(req, "on") == "1");
        req->send(200, "text/plain", "ok");
    });
    server.on("/api/hosts", HTTP_GET, [](AsyncWebServerRequest *req) {
        if (!guard(req, false)) return;
        AsyncWebServerResponse *r = req->beginResponse(200, "text/plain; charset=utf-8", adblock_readFile());
        r->addHeader("Cache-Control", "no-store");
        req->send(r);
    });
    server.on("/api/hosts", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        if (sysinfo_lowMemory()) { req->send(503, "text/plain", "Not enough free memory right now. Try again."); return; }
        String err;
        HostsStats st;
        if (!adblock_saveFile(param(req, "text"), err, st)) { req->send(400, "text/plain", err); return; }
        sendJson(req, 200, String("{\"blocks\":") + st.blocks + ",\"allows\":" + st.allows + ",\"ignored\":" + st.ignored + ",\"full\":" + (st.full ? "true" : "false") + "}");
    });
    // One rule at a time (the dashboard's "Block" / "Allow" buttons). mode: block | allow | remove
    server.on("/api/hosts/rule", HTTP_POST, [](AsyncWebServerRequest *req) {
        if (!guard(req, true)) return;
        String mode = param(req, "mode");
        char m = mode == "block" ? 'b' : mode == "allow" ? 'a' : mode == "remove" ? 'r' : 0;
        if (!m) { req->send(400, "text/plain", "mode must be block, allow or remove"); return; }
        String err;
        if (!adblock_setRule(param(req, "domain").c_str(), m, err)) { req->send(400, "text/plain", err); return; }
        req->send(200, "text/plain", "ok");
    });

    // Anything addressed to another host (a paused user's browser, a phone's "is there a login page?"
    // probe such as /generate_204) is sent to the usage page, which explains what is going on.
    server.onNotFound([](AsyncWebServerRequest *req) {
        if (foreignHost(req)) { redirectToUsage(req); return; }
        req->send(404, "text/plain", "not found");
    });

    server.begin();
    Serial.println("[WEB] server started");
}

void webServer_loop() {
    if (restartPending && (int32_t)(millis() - restartAt) >= 0) {
        Serial.println("[WEB] restarting...");
        quota_saveNow();                               // nothing the counters gained since the last save is lost
        delay(100);
        ESP.restart();
    }

    static uint32_t lastPush = 0;
    if (millis() - lastPush >= 3000) {
        lastPush = millis();
        ws.cleanupClients();                           // drop dead sockets
        // availableForWriteAll() is true while a queue is merely not FULL, and a slow
        // client can pile up many 15 KB status messages that way. Only push when every
        // client has drained the previous one.
        bool idle = true;
        for (AsyncWebSocketClient &c : ws.getClients()) if (c.queueLen() > 0) { idle = false; break; }
        if (idle && ws.count() > 0 && ws.availableForWriteAll() && !sysinfo_lowMemory()) ws.textAll(buildStatusJson());
    }

    // Self-heal: if RAM stays nearly gone for a minute something leaked. Save and restart
    // instead of freezing (the repeater is back in a few seconds, counters intact).
    static uint32_t lowSince = 0;
    if (ESP.getFreeHeap() < 10 * 1024) {
        if (lowSince == 0) lowSince = millis();
        if (millis() - lowSince > 60000UL && !restartPending) {
            Serial.println("[WEB] memory stayed critically low - restarting");
            restartPending = true;
            restartAt = millis();
        }
    } else {
        lowSince = 0;
    }
}

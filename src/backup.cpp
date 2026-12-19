#include "backup.h"
#include "backup_crypto.h"
#include "quota_manager.h"
#include "groups.h"
#include "history.h"
#include "schedule.h"
#include "notify.h"
#include "dns_monitor.h"
#include "settings.h"
#include "apps.h"
#include "config.h"
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <new>
#include <time.h>

static void macToText(const uint8_t *m, char *out) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}
static bool macFromText(const char *s, uint8_t *out) {
    unsigned v[6];
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) { if (v[i] > 255) return false; out[i] = (uint8_t)v[i]; }
    return true;
}

String backup_settingsJson() {
    DeviceUsage *devs = (DeviceUsage *)calloc(MAX_TRACKED_DEVICES, sizeof(DeviceUsage));
    if (!devs) return String();
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
    JsonDocument doc;
    doc["app"] = "esp32-wifi-repeater";
    doc["v"]   = 1;
    doc["fw"]  = FW_VERSION;
    JsonArray arr = doc["devices"].to<JsonArray>();
    for (int i = 0; i < n; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["mac"] = devs[i].macStr;  o["name"] = devs[i].name;
        o["limitMB"] = devs[i].dailyLimitMB;
        o["down"] = devs[i].downKbps;  o["up"] = devs[i].upKbps;
        o["whitelisted"] = devs[i].whitelisted;
    }
    SpeedConfig sp = quota_getSpeedConfig();
    JsonObject s = doc["speed"].to<JsonObject>();
    s["globalDown"] = sp.globalDownKbps;  s["globalUp"] = sp.globalUpKbps;
    s["defaultDown"] = sp.defaultDownKbps; s["defaultUp"] = sp.defaultUpKbps;
    doc["notify"] = quota_noticeEnabled();
    doc["tz"]     = settings_getTimeZone();
    doc["alerts"] = alerts_mask();

    {
        IPAddress a, b;
        dnsMonitor_custom(a, b);
        JsonObject d = doc["dns"].to<JsonObject>();
        d["preset"] = dnsMonitor_preset();
        d["a"] = a.toString();
        d["b"] = b.toString();
    }
    {
        JsonArray arr = doc["schedules"].to<JsonArray>();
        Sched list[24];
        int sn = schedule_export(list, 24);
        doc["weekend"] = schedule_weekendMask();
        for (int i = 0; i < sn; i++) {
            JsonObject o = arr.add<JsonObject>();
            char mac[18]; macToText(list[i].mac, mac);
            o["mac"] = mac;
            o["wdS"] = list[i].wd.start; o["wdE"] = list[i].wd.end;
            o["weS"] = list[i].we.start; o["weE"] = list[i].we.end;
        }
    }
    {
        JsonArray arr = doc["customRules"].to<JsonArray>();
        AppRule list[MAX_CUSTOM_RULES];
        int an = apps_customList(list, MAX_CUSTOM_RULES);
        for (int i = 0; i < an; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["suffix"] = list[i].suffix;
            o["app"]    = list[i].app;
        }
    }
    {
        JsonArray arr = doc["deviceApps"].to<JsonArray>();
        for (int i = 0; i < n; i++) {
            AppRuleView v;
            if (!quota_getAppRules(devs[i].macStr, v) || (!v.blockMask && !v.n)) continue;
            JsonObject o = arr.add<JsonObject>();
            o["mac"] = devs[i].macStr;
            JsonArray block = o["block"].to<JsonArray>();
            for (int a = 0; a < APP_COUNT; a++) if (v.blockMask & (1ULL << a)) block.add(a);
            JsonArray limits = o["limits"].to<JsonArray>();
            for (int k = 0; k < v.n; k++) {
                JsonObject l = limits.add<JsonObject>();
                l["app"] = v.app[k]; l["mb"] = v.mb[k];
            }
        }
    }
    {
        JsonArray arr = doc["groups"].to<JsonArray>();
        GroupView gv[GROUPS_MAX];
        int gn = groups_snapshot(gv, GROUPS_MAX);
        for (int i = 0; i < gn; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["id"] = gv[i].id; o["name"] = gv[i].name; o["limitMB"] = gv[i].limitMB;
            o["down"] = gv[i].downKbps; o["up"] = gv[i].upKbps;
            JsonArray mem = o["members"].to<JsonArray>();
            for (int k = 0; k < n; k++) if (groups_ofMac(devs[k].macStr) == gv[i].id) mem.add(devs[k].macStr);
        }
    }
    free(devs);

    String out;
    serializeJsonPretty(doc, out);
    return out;
}

int backup_applySettings(const String &data) {
    JsonDocument doc;
    if (deserializeJson(doc, data) != DeserializationError::Ok ||
        String((const char *)(doc["app"] | "")) != "esp32-wifi-repeater" || (doc["v"] | 0) != 1)
        return -1;
    int n = 0;
    for (JsonObject o : doc["devices"].as<JsonArray>()) {
        if (n >= MAX_TRACKED_DEVICES) break;
        String mac = String((const char *)(o["mac"] | ""));
        if (!quota_ensureDevice(mac.c_str())) continue;
        quota_setName(mac.c_str(), (const char *)(o["name"] | ""));
        quota_setLimit(mac.c_str(), (uint32_t)(o["limitMB"] | 0u));
        quota_setDeviceSpeed(mac.c_str(), (uint32_t)(o["down"] | (uint32_t)SPEED_DEFAULT), (uint32_t)(o["up"] | (uint32_t)SPEED_DEFAULT));
        quota_setWhitelist(mac.c_str(), (bool)(o["whitelisted"] | false));
        n++;
    }
    JsonObject sp = doc["speed"];
    if (!sp.isNull()) {
        SpeedConfig c;
        c.globalDownKbps  = sp["globalDown"]  | 0u;  c.globalUpKbps  = sp["globalUp"]  | 0u;
        c.defaultDownKbps = sp["defaultDown"] | 0u;  c.defaultUpKbps = sp["defaultUp"] | 0u;
        quota_setSpeedConfig(c);
    }
    if (!doc["notify"].isNull()) quota_setNoticeEnabled(doc["notify"] | true);

    String tz = (const char *)(doc["tz"] | "");
    if (tz.length() && settings_setTimeZone(tz)) configTzTime(tz.c_str(), NTP_SERVER);
    if (!doc["alerts"].isNull()) alerts_set((uint8_t)(doc["alerts"] | 0));

    JsonObject dns = doc["dns"];
    if (!dns.isNull()) {
        String err;
        dnsMonitor_setUpstream((uint8_t)(dns["preset"] | 0), (const char *)(dns["a"] | ""), (const char *)(dns["b"] | ""), err);
    }

    if (doc["schedules"].is<JsonArray>()) {
        Sched list[24];
        int sn = 0;
        uint8_t mac[6];
        for (JsonObject o : doc["schedules"].as<JsonArray>()) {
            if (sn >= 24) break;
            if (!macFromText((const char *)(o["mac"] | ""), mac)) continue;
            memcpy(list[sn].mac, mac, 6);
            list[sn].wd.start = (uint16_t)(o["wdS"] | 0); list[sn].wd.end = (uint16_t)(o["wdE"] | 0);
            list[sn].we.start = (uint16_t)(o["weS"] | 0); list[sn].we.end = (uint16_t)(o["weE"] | 0);
            sn++;
        }
        schedule_import(list, sn, (uint8_t)(doc["weekend"] | WEEKEND_DEFAULT));
    }

    if (doc["customRules"].is<JsonArray>()) {
        AppRule list[MAX_CUSTOM_RULES];
        int an = 0;
        for (JsonObject o : doc["customRules"].as<JsonArray>()) {
            if (an >= MAX_CUSTOM_RULES) break;
            strlcpy(list[an].suffix, (const char *)(o["suffix"] | ""), sizeof(list[an].suffix));
            list[an].app = (uint8_t)(o["app"] | 0);
            an++;
        }
        apps_customReplace(list, an);
    }

    // Groups first detach everybody, so a group from the file cannot re-apply itself
    // to a device that is no longer a member.
    if (doc["groups"].is<JsonArray>()) {
        DeviceUsage *all = (DeviceUsage *)calloc(MAX_TRACKED_DEVICES, sizeof(DeviceUsage));
        if (all) {
            int an = quota_snapshot(all, MAX_TRACKED_DEVICES);
            for (int i = 0; i < an; i++) if (groups_ofMac(all[i].macStr) >= 0) groups_assign(all[i].macStr, -1);
            free(all);
        }
        for (JsonObject o : doc["groups"].as<JsonArray>())
            groups_save((int)(o["id"] | 0), (const char *)(o["name"] | ""),
                        (uint32_t)(o["limitMB"] | 0), (uint32_t)(o["down"] | 0), (uint32_t)(o["up"] | 0));
        for (JsonObject o : doc["groups"].as<JsonArray>()) {
            int id = (int)(o["id"] | 0);
            for (JsonVariant m : o["members"].as<JsonArray>()) groups_assign((const char *)(m | ""), id);
        }
    }

    // Per-app rules: clear what is there, then apply the file (a missing device keeps none).
    DeviceUsage *all = (DeviceUsage *)calloc(MAX_TRACKED_DEVICES, sizeof(DeviceUsage));
    if (all) {
        int an = quota_snapshot(all, MAX_TRACKED_DEVICES);
        for (int i = 0; i < an; i++) quota_appRulesReset(all[i].macStr);
        free(all);
    }
    if (doc["deviceApps"].is<JsonArray>()) {
        for (JsonObject o : doc["deviceApps"].as<JsonArray>()) {
            String mac = (const char *)(o["mac"] | "");
            if (mac.length() == 0) continue;
            for (JsonVariant a : o["block"].as<JsonArray>()) quota_appBlock(mac.c_str(), (uint8_t)(a | 0), true);
            for (JsonObject l : o["limits"].as<JsonArray>())
                quota_appLimit(mac.c_str(), (uint8_t)(l["app"] | 0), (uint32_t)(l["mb"] | 0));
        }
    }

    quota_saveNow();
    return n;
}

char *backup_sealNow(const char *password, size_t &len) {
    len = 0;
    if (!password || strlen(password) < BAK_PW_MIN || strlen(password) > BAK_PW_MAX) return nullptr;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 40000) return nullptr;   // sealing needs about 35 KB in one go

    String json = backup_settingsJson();
    if (json.length() == 0) return nullptr;
    uint8_t *plan = (uint8_t *)malloc(history_planBlobSize());
    size_t planLen = plan ? history_planBlob(plan, history_planBlobSize()) : 0;
    size_t cap = 12 + json.length() + planLen;
    uint8_t *packed = (uint8_t *)malloc(cap);
    size_t n = packed ? bc_pack(packed, cap, json.c_str(), json.length(), plan, planLen) : 0;
    free(plan);
    json = String();                                   // give the memory back before the next step
    char *text = n ? bak_seal(password, packed, n, BAK_ITERATIONS, len) : nullptr;
    if (packed) { memset(packed, 0, cap); free(packed); }
    return text;
}

int backup_restore(const char *password, const char *b64, size_t len, int &devices, bool &planRestored) {
    devices = 0; planRestored = false;
    int err = BAK_ERR_FORMAT;
    size_t plen = 0;
    uint8_t *plain = bak_open(password, b64, len, plen, err);
    if (!plain) return err;
    const char *json; size_t jl; const uint8_t *plan; size_t pl;
    int rc = BAK_ERR_FORMAT;
    if (bc_unpack(plain, plen, json, jl, plan, pl)) {
        char *tmp = (char *)malloc(jl + 1);
        if (tmp) {
            memcpy(tmp, json, jl); tmp[jl] = 0;
            String js(tmp);
            free(tmp);
            devices = backup_applySettings(js);
            if (devices >= 0) {
                rc = BAK_OK;
                planRestored = pl && history_restorePlan(plan, pl);   // a plan from another firmware layout is skipped
            }
        } else rc = BAK_ERR_MEM;
    }
    memset(plain, 0, plen);
    free(plain);
    return rc;
}

#include "backup.h"
#include "backup_crypto.h"
#include "quota_manager.h"
#include "history.h"
#include "config.h"
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <new>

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
    free(devs);
    SpeedConfig sp = quota_getSpeedConfig();
    JsonObject s = doc["speed"].to<JsonObject>();
    s["globalDown"] = sp.globalDownKbps;  s["globalUp"] = sp.globalUpKbps;
    s["defaultDown"] = sp.defaultDownKbps; s["defaultUp"] = sp.defaultUpKbps;
    doc["notify"] = quota_noticeEnabled();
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

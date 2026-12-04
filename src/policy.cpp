#include "policy.h"
#include "quota_manager.h"
#include "history.h"
#include "schedule.h"
#include "notify.h"
#include "blockstore.h"
#include "bootlog.h"
#include "wifi_repeater.h"
#include "config.h"
#include <ArduinoJson.h>
#include <esp_system.h>
#include <new>
#include <time.h>

#define TICK_MS 20000UL

static BootLog bootlog;
static uint32_t lastTick = 0;
static bool     firstTick = true;
static uint8_t  knownUser[32];            // bitset over user numbers 0..255: already announced
static uint8_t  quotaLvl[256];            // 0 / 1 (80%) / 2 (reached) per user number, until the daily reset
static uint32_t lastMB[256];
static uint32_t downSince = 0;
static bool     wasDown = false;

const char *policy_reasonText(int r) {
    switch (r) {
        case ESP_RST_POWERON:   return "power on";
        case ESP_RST_EXT:       return "reset button";
        case ESP_RST_SW:        return "restart from the dashboard";
        case ESP_RST_PANIC:     return "crash";
        case ESP_RST_INT_WDT:   return "watchdog (interrupt)";
        case ESP_RST_TASK_WDT:  return "watchdog (task stuck)";
        case ESP_RST_WDT:       return "watchdog";
        case ESP_RST_BROWNOUT:  return "power dip (brownout)";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        default:                return "unknown";
    }
}

static void saveBootlog() { if (store_available()) store_put(STORE_BOOT, &bootlog, sizeof(bootlog)); }

void policy_init() {
    bootlog_init(bootlog);
    size_t len = 0;
    uint8_t *buf = store_get(STORE_BOOT, len);
    if (buf && len == sizeof(BootLog) && ((BootLog *)buf)->magic == BOOTLOG_MAGIC && ((BootLog *)buf)->n <= BOOTLOG_ENTRIES)
        memcpy(&bootlog, buf, sizeof(bootlog));
    free(buf);
    esp_reset_reason_t r = esp_reset_reason();
    bootlog_push(bootlog, (uint8_t)r);
    saveBootlog();
    if (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT)
        notify_post(ALERT_RESTART, "The repeater restarted: %s.", policy_reasonText(r));
    Serial.printf("[POLICY] boot #%u, reason: %s\n", (unsigned)bootlog.boots, policy_reasonText(r));
}

String policy_restartsJson() {
    JsonDocument doc;
    doc["boots"] = bootlog.boots;
    JsonArray a = doc["list"].to<JsonArray>();
    for (int i = 0; i < bootlog.n; i++) {
        JsonObject o = a.add<JsonObject>();
        o["at"] = bootlog.e[i].epoch;
        o["code"] = bootlog.e[i].reason;
        o["reason"] = policy_reasonText(bootlog.e[i].reason);
    }
    String out;
    serializeJson(doc, out);
    return out;
}

static void announceDevices(const DeviceUsage *devs, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t u = devs[i].userNo;
        if (knownUser[u >> 3] & (1 << (u & 7))) continue;
        knownUser[u >> 3] |= (1 << (u & 7));
        if (!firstTick) {
            if (devs[i].name[0]) notify_post(ALERT_NEWDEV, "New device joined: %s (%s)", devs[i].name, devs[i].macStr);
            else                 notify_post(ALERT_NEWDEV, "New device joined: User %u (%s)", u, devs[i].macStr);
        }
    }
}

static void quotaAlerts(const DeviceUsage *devs, int n) {
    for (int i = 0; i < n; i++) {
        const DeviceUsage &d = devs[i];
        uint8_t u = d.userNo;
        uint32_t mb = (uint32_t)(d.bytesToday / 1048576ULL);
        if (mb < lastMB[u]) quotaLvl[u] = 0;                              // the daily reset happened
        lastMB[u] = mb;
        if (d.dailyLimitMB == 0 || d.whitelisted) continue;
        uint32_t pct = (uint32_t)(d.bytesToday * 100ULL / ((uint64_t)d.dailyLimitMB * 1048576ULL));
        uint8_t lvl = pct >= 100 ? 2 : (pct >= QUOTA_WARN_PERCENT ? 1 : 0);
        if (lvl > quotaLvl[u]) {
            quotaLvl[u] = lvl;
            const char *who = d.name[0] ? d.name : "";
            if (lvl == 2) notify_post(ALERT_QUOTA, "%s%s%s reached the daily limit (%u MB) and is paused until midnight.", who, who[0] ? "" : "User ", who[0] ? "" : "", d.dailyLimitMB);
            else          notify_post(ALERT_QUOTA, "%s%s used %u%% of the daily limit (%u MB).", who[0] ? "" : "User ", who[0] ? who : "", (unsigned)pct, d.dailyLimitMB);
        }
    }
}

static void upstreamAlert() {
    bool up = wifiRepeater_isUpstreamConnected();
    if (!up && !wasDown) { wasDown = true; downSince = millis(); }
    else if (up && wasDown) {
        wasDown = false;
        uint32_t min = (millis() - downSince) / 60000UL;
        if (min >= 1) notify_post(ALERT_UPSTREAM, "The upstream WiFi is back after %u min offline.", (unsigned)min);
    }
}

void policy_loop() {
    if (millis() - lastTick < TICK_MS) return;
    lastTick = millis();

    time_t now = time(nullptr);
    bool timeOk = now > 1700000000;
    if (timeOk && bootlog_stamp(bootlog, (uint32_t)now, millis() / 1000)) saveBootlog();

    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    if (!devs) return;
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);

    announceDevices(devs, n);
    quotaAlerts(devs, n);
    upstreamAlert();
    history_evalCaps(devs, n);

    if (timeOk) {                                                       // schedules need the real local time
        struct tm t;
        localtime_r(&now, &t);
        int minute = t.tm_hour * 60 + t.tm_min;
        uint8_t wk = schedule_weekendMask();
        for (int i = 0; i < n; i++) {
            Sched s;
            bool cut = schedule_get(devs[i].mac, s) && sched_blocked(s, t.tm_wday, minute, wk);
            if (cut != ((devs[i].extBlock & EXT_SCHED) != 0)) quota_setExtBlock(devs[i].userNo, EXT_SCHED, cut);
        }
    }
    delete[] devs;
    firstTick = false;
}

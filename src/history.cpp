#include "history.h"
#include "blockstore.h"
#include "tgbackup.h"
#include "notify.h"
#include "quota_manager.h"
#include "config.h"
#include <ArduinoJson.h>
#include <new>
#include <time.h>

static PlanState plan;                    // about 6 KB, static: no heap churn
static uint32_t  lastT5 = 0;              // the 5-minute bucket of the last sample
static uint64_t  prevAll[256];            // all-time bytes per user number at the last sample
static bool      havePrev[256];

static void savePlan() {
    if (store_available()) store_put(STORE_PLAN, &plan, sizeof(plan));
}

void history_init() {
    plan_defaults(plan);
    size_t len = 0;
    uint8_t *buf = store_get(STORE_PLAN, len);
    if (buf && len == sizeof(PlanState)) {
        PlanState *p = (PlanState *)buf;
        if (p->magic == PLAN_MAGIC && p->cfg.resetDay >= 1 && p->cfg.resetDay <= 28 && p->cycleN <= PLAN_USERS && p->nDigests <= PLAN_MONTHS) {
            memcpy(&plan, p, sizeof(plan));
            plan.cfg.name[sizeof(plan.cfg.name) - 1] = '\0';
        }
    }
    free(buf);
    Serial.printf("[HIST] plan \"%s\", %u digests\n", plan.cfg.name, (unsigned)plan.nDigests);
}

void history_dayEnded(const DayEntry *e, int n) {
    time_t now = time(nullptr);
    if (now < 1700000000) return;
    struct tm t;
    localtime_r(&now, &t);
    plan_addDay(plan, e, n);                                   // yesterday's totals join the running cycle
    if (plan_advance(plan, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday)) {
        Serial.println("[HIST] monthly cycle closed, digest saved");
        tgbackup_cycleClosed();                                // the Telegram bot sends a backup when it is set to
    }
    savePlan();
}

void history_loop() {
    time_t now = time(nullptr);
    if (now < 1700000000) return;                              // wait for NTP
    uint32_t t5 = (uint32_t)(now / 300);
    if (t5 == lastT5) return;

    if (plan.cycleIdx == 0) {                                  // first run: start the cycle that today belongs to
        struct tm t; localtime_r(&now, &t);
        plan_advance(plan, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
        savePlan();
    }

    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    if (!devs) return;                                         // try again on the next pass
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
    bool first = (lastT5 == 0);
    uint8_t  users[SLICE_MAX];
    uint32_t bytes[SLICE_MAX];
    int cnt = 0;
    for (int i = 0; i < n && cnt < SLICE_MAX; i++) {
        uint8_t u = devs[i].userNo;
        uint64_t cur = devs[i].bytesAllTime;
        if (!first && havePrev[u]) {
            uint64_t d = cur >= prevAll[u] ? cur - prevAll[u] : cur;   // counters were reset: count from zero
            if (d > 0) { users[cnt] = u; bytes[cnt] = d > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)d; cnt++; }
        }
        prevAll[u] = cur; havePrev[u] = true;
    }
    delete[] devs;
    if (cnt > 0 && store_available()) {
        uint8_t rec[SLICE_BYTES];
        slice_pack(rec, t5 - 1, users, bytes, cnt);            // the bucket that just ended
        store_logAppend(rec, sizeof(rec));
    }
    lastT5 = t5;
}

// ------------------------------------------------------------------ JSON

static void userLabel(uint8_t user, const DeviceUsage *devs, int n, char *out, size_t outSize) {
    for (int i = 0; i < n; i++)
        if (devs[i].userNo == user && devs[i].name[0]) { snprintf(out, outSize, "%s", devs[i].name); return; }
    snprintf(out, outSize, "User %u", user);
}

struct RangeCtx { RangeAcc *acc; };
static void rangeCb(void *c, const uint8_t *payload, uint32_t) { range_add(*((RangeCtx *)c)->acc, payload); }

String history_rangeJson(uint32_t from, uint32_t to, int user) {
    RangeAcc *acc = new (std::nothrow) RangeAcc;
    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    if (!acc || !devs) { delete acc; delete[] devs; return String("{\"error\":\"low memory\"}"); }
    range_init(*acc, from, to, user);
    RangeCtx ctx = {acc};
    store_logForeach(rangeCb, &ctx);
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);

    JsonDocument doc;
    doc["from"]    = acc->from;
    doc["to"]      = acc->to;
    doc["totalKB"] = (uint32_t)(acc->total / 1024);
    doc["avgMbps"] = range_avgMbps(*acc);
    doc["slices"]  = acc->slices;
    doc["coverFrom"] = acc->slices ? acc->firstTs : 0;
    doc["coverTo"]   = acc->lastTs;
    JsonObject series = doc["series"].to<JsonObject>();
    series["start"] = acc->from;
    series["step"]  = acc->step;
    JsonArray kb = series["kb"].to<JsonArray>();
    for (uint32_t i = 0; i < acc->buckets; i++) kb.add((uint32_t)(acc->series[i] / 1024));
    JsonArray users = doc["users"].to<JsonArray>();
    for (int i = 0; i < acc->nUsers; i++) {
        char label[40];
        userLabel(acc->user[i], devs, n, label, sizeof(label));
        JsonObject o = users.add<JsonObject>();
        o["user"] = acc->user[i];
        o["name"] = label;
        o["kb"]   = (uint32_t)(acc->userBytes[i] / 1024);
    }
    delete acc; delete[] devs;
    String out;
    serializeJson(doc, out);
    return out;
}

static void cycleLabel(int32_t idx, int resetDay, char *out, size_t outSize) {
    snprintf(out, outSize, "%04d-%02d-%02d", (int)(idx / 12), (int)(idx % 12) + 1, resetDay);
}

String history_planJson() {
    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    if (!devs) return String("{\"error\":\"low memory\"}");
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);

    JsonDocument doc;
    JsonObject cfg = doc["cfg"].to<JsonObject>();
    cfg["name"] = plan.cfg.name; cfg["capGB"] = plan.cfg.capGB;
    cfg["resetDay"] = plan.cfg.resetDay; cfg["autoRollover"] = plan.cfg.autoRollover != 0;
    cfg["userCapGB"] = plan.cfg.userCapGB; cfg["enforce"] = plan.cfg.enforce;

    JsonObject cyc = doc["cycle"].to<JsonObject>();
    char lab[16];
    if (plan.cycleIdx) { cycleLabel(plan.cycleIdx, plan.cfg.resetDay, lab, sizeof(lab)); cyc["since"] = lab; }
    // the running cycle = finished days + what each user has used today
    uint64_t totalKB = 0;
    JsonArray users = cyc["users"].to<JsonArray>();
    uint8_t seen[PLAN_USERS * 2]; int nSeen = 0;
    for (int i = 0; i < plan.cycleN; i++) {
        uint64_t kb = plan.cycleKB[i];
        for (int d = 0; d < n; d++) if (devs[d].userNo == plan.cycleUser[i]) kb += devs[d].bytesToday / 1024;
        seen[nSeen++] = plan.cycleUser[i];
        char label[40]; userLabel(plan.cycleUser[i], devs, n, label, sizeof(label));
        JsonObject o = users.add<JsonObject>();
        o["user"] = plan.cycleUser[i]; o["name"] = label; o["kb"] = (uint32_t)kb;
        totalKB += kb;
    }
    for (int d = 0; d < n; d++) {                               // devices that only have today's traffic so far
        bool have = false;
        for (int k = 0; k < nSeen; k++) if (seen[k] == devs[d].userNo) have = true;
        if (have || !devs[d].bytesToday) continue;
        char label[40]; userLabel(devs[d].userNo, devs, n, label, sizeof(label));
        JsonObject o = users.add<JsonObject>();
        o["user"] = devs[d].userNo; o["name"] = label; o["kb"] = (uint32_t)(devs[d].bytesToday / 1024);
        totalKB += devs[d].bytesToday / 1024;
    }
    cyc["usedKB"] = (uint32_t)(totalKB > 0xFFFFFFFFull ? 0xFFFFFFFFull : totalKB);

    JsonArray past = doc["digests"].to<JsonArray>();
    for (int m = plan.nDigests - 1; m >= 0; m--) {              // newest first
        const MonthDigest &md = plan.digests[m];
        JsonObject o = past.add<JsonObject>();
        char label[16]; snprintf(label, sizeof(label), "%04d-%02d", (int)(md.cycleIdx / 12), (int)(md.cycleIdx % 12) + 1);
        o["cycle"] = label; o["totalKB"] = md.totalKB; o["capGB"] = md.capGB;
        JsonArray us = o["users"].to<JsonArray>();
        for (int i = 0; i < md.n; i++) {
            char name[40]; userLabel(md.u[i].user, devs, n, name, sizeof(name));
            JsonObject u = us.add<JsonObject>();
            u["user"] = md.u[i].user; u["name"] = name; u["kb"] = md.u[i].kb;
            if (md.u[i].topApp < APP_COUNT) { u["topApp"] = apps_name(md.u[i].topApp); u["topKB"] = md.u[i].topKB; }
        }
    }
    delete[] devs;
    String out;
    serializeJson(doc, out);
    return out;
}

bool history_setPlan(const char *name, int capGB, int resetDay, bool autoRollover, int userCapGB, int enforce) {
    if (capGB < 0 || capGB > 100000 || resetDay < 1 || resetDay > 28 || userCapGB < 0 || userCapGB > 100000 || enforce < 0 || enforce > 2) return false;
    size_t len = name ? strlen(name) : 0;
    if (len >= sizeof(plan.cfg.name)) return false;
    for (size_t i = 0; i < len; i++) if ((uint8_t)name[i] < 0x20 || name[i] == 0x7F) return false;
    memcpy(plan.cfg.name, name ? name : "", len + 1);
    plan.cfg.capGB = (uint16_t)capGB;
    plan.cfg.resetDay = (uint8_t)resetDay;
    plan.cfg.autoRollover = autoRollover ? 1 : 0;
    plan.cfg.userCapGB = (uint16_t)userCapGB;
    plan.cfg.enforce = (uint8_t)enforce;
    savePlan();
    return true;
}

size_t history_planBlobSize() { return sizeof(PlanState); }

size_t history_planBlob(uint8_t *out, size_t cap) {
    if (cap < sizeof(PlanState)) return 0;
    memcpy(out, &plan, sizeof(PlanState));
    return sizeof(PlanState);
}

bool history_restorePlan(const uint8_t *blob, size_t len) {
    if (len != sizeof(PlanState)) return false;
    const PlanState *p = (const PlanState *)blob;
    if (p->magic != PLAN_MAGIC || p->cfg.resetDay < 1 || p->cfg.resetDay > 28 || p->cycleN > PLAN_USERS || p->nDigests > PLAN_MONTHS) return false;
    memcpy(&plan, blob, sizeof(plan));
    plan.cfg.name[sizeof(plan.cfg.name) - 1] = '\0';
    savePlan();
    return true;
}

String history_lastDigestText() {
    if (plan.nDigests == 0) return String("Usage backup");
    const MonthDigest &m = plan.digests[plan.nDigests - 1];
    char line[120];
    snprintf(line, sizeof(line), "Month %04d-%02d closed: %.1f GB used", (int)(m.cycleIdx / 12), (int)(m.cycleIdx % 12) + 1, m.totalKB / 1048576.0);
    String out = line;
    if (m.capGB) { snprintf(line, sizeof(line), " of %u GB", m.capGB); out += line; }
    return out;
}

// Monthly cap: the share of the cycle each user (and everybody together) has used, today included.
void history_evalCaps(const DeviceUsage *devs, int n) {
    uint64_t capKB = (uint64_t)plan.cfg.capGB * 1048576ULL, userKB = (uint64_t)plan.cfg.userCapGB * 1048576ULL;
    uint64_t total = 0;
    for (int i = 0; i < plan.cycleN; i++) total += plan.cycleKB[i];
    for (int i = 0; i < n; i++) total += devs[i].bytesToday / 1024;
    int totalLevel = plan.cfg.enforce ? cap_level(total, capKB) : 0;
    bool changed = false;
    if (plan.cfg.enforce >= 1 && cap_newTotalLevel(plan, totalLevel)) {
        changed = true;
        notify_post(ALERT_CAP, "%s: %s of the monthly cap used (%.0f of %u GB).", plan.cfg.name,
                    totalLevel == 2 ? "100%" : "80%", total / 1048576.0, plan.cfg.capGB);
    }
    for (int i = 0; i < n; i++) {
        const DeviceUsage &d = devs[i];
        uint64_t used = d.bytesToday / 1024;
        for (int k = 0; k < plan.cycleN; k++) if (plan.cycleUser[k] == d.userNo) used += plan.cycleKB[k];
        int lvl = plan.cfg.enforce ? cap_level(used, userKB) : 0;
        if (plan.cfg.enforce >= 1 && cap_newLevel(plan, d.userNo, lvl)) {
            changed = true;
            char who[40];
            if (d.name[0]) snprintf(who, sizeof(who), "%s", d.name); else snprintf(who, sizeof(who), "User %u", d.userNo);
            notify_post(ALERT_CAP, "%s used %s of the monthly share (%u GB).", who, lvl == 2 ? "100%" : "80%", plan.cfg.userCapGB);
        }
        bool cut = plan.cfg.enforce == 2 && !d.whitelisted && (lvl == 2 || totalLevel == 2);
        if (cut != ((d.extBlock & EXT_MONTH) != 0)) quota_setExtBlock(d.userNo, EXT_MONTH, cut);
    }
    if (changed) savePlan();
}

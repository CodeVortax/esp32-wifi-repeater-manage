#pragma once
// The pure part of "usage history": 5-minute slice encoding, range queries, and the monthly plan.
// No Arduino, no flash: unit-tested on a PC (make -C test).
#include <stdint.h>
#include <string.h>
#include "apps.h"

#define PLAN_USERS    16
#define PLAN_MONTHS   12
#define PLAN_MAGIC    0x504C4E33u      // "3NLP": v3 adds the per-user cap and the enforcement level

// ---------------- 5-minute slices ----------------
// payload (88 bytes): ts5 (u32, epoch seconds / 300) | n (u8) | 3 spare | n x { user u8, bytes u32 }
#define SLICE_BYTES   88
#define SLICE_MAX     16

static inline void slice_pack(uint8_t *out, uint32_t ts5, const uint8_t *users, const uint32_t *bytes, int n) {
    memset(out, 0xFF, SLICE_BYTES);
    if (n > SLICE_MAX) n = SLICE_MAX;
    memcpy(out, &ts5, 4);
    out[4] = (uint8_t)n; out[5] = out[6] = out[7] = 0;
    for (int i = 0; i < n; i++) { out[8 + i * 5] = users[i]; memcpy(out + 9 + i * 5, &bytes[i], 4); }
}
static inline int slice_unpack(const uint8_t *in, uint32_t &ts5, uint8_t *users, uint32_t *bytes) {
    memcpy(&ts5, in, 4);
    int n = in[4];
    if (n > SLICE_MAX) n = SLICE_MAX;
    for (int i = 0; i < n; i++) { users[i] = in[8 + i * 5]; memcpy(&bytes[i], in + 9 + i * 5, 4); }
    return n;
}

// ---------------- range query ----------------
#define RANGE_BUCKETS 96

struct RangeAcc {
    uint32_t from, to, step, buckets;
    int      filter;                          // user number, or -1 for everybody
    uint64_t total;
    uint8_t  user[PLAN_USERS];
    uint64_t userBytes[PLAN_USERS];
    int      nUsers;
    uint64_t series[RANGE_BUCKETS];
    uint32_t firstTs, lastTs;                 // what the history actually covers inside the range
    int      slices;
};

static inline void range_init(RangeAcc &r, uint32_t from, uint32_t to, int filterUser) {
    memset(&r, 0, sizeof(r));
    if (to <= from) to = from + 300;
    r.from = from; r.to = to; r.filter = filterUser;
    uint32_t span = to - from;
    uint32_t step = (span + RANGE_BUCKETS - 1) / RANGE_BUCKETS;
    step = ((step + 299) / 300) * 300;
    if (step < 300) step = 300;
    r.step = step;
    r.buckets = (span + step - 1) / step;
    if (r.buckets > RANGE_BUCKETS) r.buckets = RANGE_BUCKETS;
    r.firstTs = 0xFFFFFFFFu;
}

static inline void range_add(RangeAcc &r, const uint8_t *payload) {
    uint32_t ts5; uint8_t users[SLICE_MAX]; uint32_t bytes[SLICE_MAX];
    int n = slice_unpack(payload, ts5, users, bytes);
    uint32_t t = ts5 * 300u;
    if (t + 300u <= r.from || t >= r.to) return;
    r.slices++;
    if (t < r.firstTs) r.firstTs = t;
    if (t + 300u > r.lastTs) r.lastTs = t + 300u;
    uint32_t at = t < r.from ? r.from : t;
    uint32_t b = (at - r.from) / r.step;
    if (b >= r.buckets) b = r.buckets - 1;
    for (int i = 0; i < n; i++) {
        if (r.filter >= 0 && users[i] != r.filter) continue;
        r.total += bytes[i];
        r.series[b] += bytes[i];
        int k = 0;
        while (k < r.nUsers && r.user[k] != users[i]) k++;
        if (k == r.nUsers) { if (k >= PLAN_USERS) continue; r.user[k] = users[i]; r.userBytes[k] = 0; r.nUsers++; }
        r.userBytes[k] += bytes[i];
    }
}

// Average speed over the part of the range the history really covers.
static inline double range_avgMbps(const RangeAcc &r) {
    if (r.slices == 0) return 0.0;
    uint32_t a = r.firstTs < r.from ? r.from : r.firstTs;
    uint32_t b = r.lastTs > r.to ? r.to : r.lastTs;
    if (b <= a) return 0.0;
    return (double)r.total * 8.0 / 1e6 / (double)(b - a);
}

// ---------------- monthly plan ----------------
// enforce: 0 = just show, 1 = warn on Telegram at 80% and 100%, 2 = also cut off at 100% (whitelisted devices are exempt)
struct PlanCfg { char name[24]; uint16_t capGB; uint8_t resetDay; uint8_t autoRollover; uint16_t userCapGB; uint8_t enforce; uint8_t rsv; };

struct DayEntry { uint8_t user; uint32_t kb; uint32_t appKB[APP_COUNT]; };

struct DigestUser { uint8_t user; uint8_t topApp; uint16_t rsv; uint32_t kb; uint32_t topKB; };
struct MonthDigest { int32_t cycleIdx; uint32_t totalKB; uint16_t capGB; uint8_t n; uint8_t rsv; DigestUser u[PLAN_USERS]; };

struct PlanState {
    uint32_t magic;
    PlanCfg  cfg;
    int32_t  cycleIdx;                        // year*12 + month index of the running cycle, 0 = not started
    uint8_t  cycleN, nDigests, rsv[2];
    uint8_t  cycleUser[PLAN_USERS];
    uint8_t  warnUser[PLAN_USERS], warnLvl[PLAN_USERS];   // highest warning already sent this cycle, per user number
    uint8_t  totalWarn, rsv2[3];
    uint32_t cycleKB[PLAN_USERS];
    uint32_t cycleAppKB[PLAN_USERS][APP_COUNT];
    MonthDigest digests[PLAN_MONTHS];         // oldest first
};

static inline void plan_defaults(PlanState &p) {
    memset(&p, 0, sizeof(p));
    p.magic = PLAN_MAGIC;
    strcpy(p.cfg.name, "Home plan");
    p.cfg.capGB = 150; p.cfg.resetDay = 1; p.cfg.autoRollover = 1;
}

// A cycle starts on resetDay: the 10th of March belongs to the cycle of March when resetDay <= 10,
// otherwise to the cycle of February. Using an index instead of "is today the reset day" means a
// board that was off on that day still starts the new cycle the next time it runs.
static inline int32_t plan_cycleIndex(int year, int month, int day, int resetDay) {
    if (resetDay < 1) resetDay = 1;
    if (resetDay > 28) resetDay = 28;
    return year * 12 + (month - 1) - (day < resetDay ? 1 : 0);
}

static inline uint32_t plan_satAdd(uint32_t a, uint32_t b) {
    uint64_t s = (uint64_t)a + b;
    return s > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)s;
}

static inline int plan_slotFor(PlanState &p, uint8_t user) {
    for (int i = 0; i < p.cycleN; i++) if (p.cycleUser[i] == user) return i;
    if (p.cycleN >= PLAN_USERS) return -1;
    int i = p.cycleN++;
    p.cycleUser[i] = user; p.cycleKB[i] = 0;
    memset(p.cycleAppKB[i], 0, sizeof(p.cycleAppKB[i]));
    return i;
}

static inline void plan_addDay(PlanState &p, const DayEntry *e, int n) {
    for (int k = 0; k < n; k++) {
        int i = plan_slotFor(p, e[k].user);
        if (i < 0) continue;
        p.cycleKB[i] = plan_satAdd(p.cycleKB[i], e[k].kb);
        for (int a = 0; a < APP_COUNT; a++) p.cycleAppKB[i][a] = plan_satAdd(p.cycleAppKB[i][a], e[k].appKB[a]);
    }
}

static inline void plan_makeDigest(const PlanState &p, MonthDigest &d) {
    memset(&d, 0, sizeof(d));
    d.cycleIdx = p.cycleIdx; d.capGB = p.cfg.capGB; d.n = p.cycleN;
    for (int i = 0; i < p.cycleN; i++) {
        DigestUser &u = d.u[i];
        u.user = p.cycleUser[i]; u.kb = p.cycleKB[i]; u.topApp = 0xFF; u.topKB = 0;
        for (int a = 0; a < APP_COUNT; a++)
            if (p.cycleAppKB[i][a] > u.topKB) { u.topKB = p.cycleAppKB[i][a]; u.topApp = (uint8_t)a; }
        d.totalKB = plan_satAdd(d.totalKB, u.kb);
    }
}

// Call once per local day, after the finished day has been added. True when a cycle was closed.
static inline bool plan_advance(PlanState &p, int year, int month, int day) {
    int32_t idx = plan_cycleIndex(year, month, day, p.cfg.resetDay);
    if (p.cycleIdx == 0) { p.cycleIdx = idx; return false; }
    if (!p.cfg.autoRollover || idx <= p.cycleIdx) return false;
    if (p.nDigests == PLAN_MONTHS) {
        memmove(&p.digests[0], &p.digests[1], sizeof(p.digests[0]) * (PLAN_MONTHS - 1));
        p.nDigests--;
    }
    plan_makeDigest(p, p.digests[p.nDigests++]);
    p.cycleN = 0;
    memset(p.warnUser, 0, sizeof(p.warnUser)); memset(p.warnLvl, 0, sizeof(p.warnLvl)); p.totalWarn = 0;
    memset(p.cycleUser, 0, sizeof(p.cycleUser));
    memset(p.cycleKB, 0, sizeof(p.cycleKB));
    memset(p.cycleAppKB, 0, sizeof(p.cycleAppKB));
    p.cycleIdx = idx;
    return true;
}

// ---------------- monthly cap levels ----------------
// 0 = below 80%, 1 = 80% or more, 2 = 100% or more. capKB 0 = no cap.
static inline int cap_level(uint64_t usedKB, uint64_t capKB) {
    if (!capKB) return 0;
    if (usedKB >= capKB) return 2;
    if (usedKB * 5 >= capKB * 4) return 1;
    return 0;
}

// True once per level and cycle: the caller sends the message when this returns true.
static inline bool cap_newLevel(PlanState &p, uint8_t user, int level) {
    if (level <= 0) return false;
    int free_ = -1;
    for (int i = 0; i < PLAN_USERS; i++) {
        if (p.warnUser[i] == user && p.warnLvl[i]) { if (p.warnLvl[i] >= level) return false; p.warnLvl[i] = (uint8_t)level; return true; }
        if (free_ < 0 && !p.warnLvl[i]) free_ = i;
    }
    if (free_ < 0) return false;
    p.warnUser[free_] = user; p.warnLvl[free_] = (uint8_t)level;
    return true;
}
static inline bool cap_newTotalLevel(PlanState &p, int level) {
    if (level <= (int)p.totalWarn) return false;
    p.totalWarn = (uint8_t)level;
    return true;
}

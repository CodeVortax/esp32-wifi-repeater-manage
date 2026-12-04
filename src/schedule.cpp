#include "schedule.h"
#include <Preferences.h>

#define SCHED_MAX 24

static Sched   list[SCHED_MAX];
static uint8_t count = 0;
static uint8_t weekend = WEEKEND_DEFAULT;
static bool    loaded = false;
static portMUX_TYPE smux = portMUX_INITIALIZER_UNLOCKED;

static void load() {
    if (loaded) return;
    loaded = true;
    Preferences p;
    p.begin("sched", true);
    weekend = p.getUChar("wk", WEEKEND_DEFAULT) & 0x7F;
    size_t bytes = p.getBytesLength("list");
    if (bytes > 0 && bytes % sizeof(Sched) == 0 && bytes <= sizeof(list)) {
        p.getBytes("list", list, bytes);
        count = (uint8_t)(bytes / sizeof(Sched));
    }
    p.end();
}

static void save() {
    Preferences p;
    p.begin("sched", false);
    if (count) p.putBytes("list", list, count * sizeof(Sched)); else p.remove("list");
    p.putUChar("wk", weekend);
    p.end();
}

bool schedule_parseMac(const char *s, uint8_t mac[6]) {
    unsigned v[6];
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) { if (v[i] > 255) return false; mac[i] = (uint8_t)v[i]; }
    return true;
}

bool schedule_get(const uint8_t mac[6], Sched &out) {
    load();
    bool found = false;
    portENTER_CRITICAL(&smux);
    for (int i = 0; i < count; i++) if (!memcmp(list[i].mac, mac, 6)) { out = list[i]; found = true; break; }
    portEXIT_CRITICAL(&smux);
    return found;
}

bool schedule_set(const uint8_t mac[6], SchedWin wd, SchedWin we) {
    load();
    if (!sched_valid(wd) || !sched_valid(we)) return false;
    bool empty = sched_none(wd) && sched_none(we);
    bool ok = true;
    portENTER_CRITICAL(&smux);
    int at = -1;
    for (int i = 0; i < count; i++) if (!memcmp(list[i].mac, mac, 6)) { at = i; break; }
    if (empty) {
        if (at >= 0) { list[at] = list[count - 1]; count--; }
    } else if (at >= 0) {
        list[at].wd = wd; list[at].we = we;
    } else if (count < SCHED_MAX) {
        memcpy(list[count].mac, mac, 6); list[count].wd = wd; list[count].we = we; count++;
    } else ok = false;
    portEXIT_CRITICAL(&smux);
    if (ok) save();
    return ok;
}

uint8_t schedule_weekendMask() { load(); return weekend; }

bool schedule_setWeekendMask(uint8_t mask) {
    load();
    weekend = mask & 0x7F;
    save();
    return true;
}

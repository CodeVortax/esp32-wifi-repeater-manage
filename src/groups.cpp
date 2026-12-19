#include "groups.h"
#include "quota_manager.h"
#include "config.h"
#include <Preferences.h>
#include <esp_crc.h>

#define GROUPS_NS     "groups"
#define GROUPS_KEY    "list"
#define GROUPS_MAGIC  0x50524731u      // "1GRP"

struct GroupRec {
    char     name[24];
    uint32_t limitMB;
    uint32_t downKbps;
    uint32_t upKbps;
    uint8_t  used;
    uint8_t  pad[3];
};
struct MemberRec { uint8_t mac[6]; int8_t group; uint8_t used; uint8_t pad; };
struct GroupsHdr { uint32_t magic, crc; uint16_t groupCount, memberCount; };

static GroupRec  gRec[GROUPS_MAX];
static MemberRec gMem[MAX_TRACKED_DEVICES];
static portMUX_TYPE gMux = portMUX_INITIALIZER_UNLOCKED;

static bool parseMac(const char *s, uint8_t mac[6]) {
    unsigned v[6];
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) { if (v[i] > 255) return false; mac[i] = (uint8_t)v[i]; }
    return true;
}

static void save() {
    uint8_t *buf = (uint8_t *)malloc(sizeof(GroupsHdr) + sizeof(gRec) + sizeof(gMem));
    if (!buf) return;
    GroupsHdr h = { GROUPS_MAGIC, 0, 0, 0 };
    portENTER_CRITICAL(&gMux);
    for (int i = 0; i < GROUPS_MAX; i++) if (gRec[i].used) h.groupCount++;
    for (int i = 0; i < MAX_TRACKED_DEVICES; i++) if (gMem[i].used) h.memberCount++;
    memcpy(buf + sizeof(h), gRec, sizeof(gRec));
    memcpy(buf + sizeof(h) + sizeof(gRec), gMem, sizeof(gMem));
    portEXIT_CRITICAL(&gMux);
    h.crc = esp_crc32_le(0, buf + sizeof(h), sizeof(gRec) + sizeof(gMem));
    memcpy(buf, &h, sizeof(h));
    Preferences p;
    p.begin(GROUPS_NS, false);
    p.putBytes(GROUPS_KEY, buf, sizeof(h) + sizeof(gRec) + sizeof(gMem));
    p.end();
    free(buf);
}

void groups_init() {
    memset(gRec, 0, sizeof(gRec));
    memset(gMem, 0, sizeof(gMem));
    Preferences p;
    p.begin(GROUPS_NS, true);
    size_t len = p.getBytesLength(GROUPS_KEY);
    if (len == sizeof(GroupsHdr) + sizeof(gRec) + sizeof(gMem)) {
        uint8_t *buf = (uint8_t *)malloc(len);
        if (buf && p.getBytes(GROUPS_KEY, buf, len) == len) {
            GroupsHdr h;
            memcpy(&h, buf, sizeof(h));
            if (h.magic == GROUPS_MAGIC && h.groupCount <= GROUPS_MAX && h.memberCount <= MAX_TRACKED_DEVICES &&
                esp_crc32_le(0, buf + sizeof(h), sizeof(gRec) + sizeof(gMem)) == h.crc) {
                memcpy(gRec, buf + sizeof(h), sizeof(gRec));
                memcpy(gMem, buf + sizeof(h) + sizeof(gRec), sizeof(gMem));
                for (int i = 0; i < GROUPS_MAX; i++) gRec[i].name[sizeof(gRec[i].name) - 1] = '\0';
            }
        }
        free(buf);
    }
    p.end();
}

int groups_snapshot(GroupView *out, int maxCount) {
    int n = 0;
    portENTER_CRITICAL(&gMux);
    for (int i = 0; i < GROUPS_MAX && n < maxCount; i++) {
        if (!gRec[i].used) continue;
        GroupView &v = out[n++];
        memset(&v, 0, sizeof(v));
        v.id = (uint8_t)i;
        memcpy(v.name, gRec[i].name, sizeof(v.name));
        v.name[sizeof(v.name) - 1] = '\0';
        v.limitMB = gRec[i].limitMB;
        v.downKbps = gRec[i].downKbps;
        v.upKbps = gRec[i].upKbps;
        for (int m = 0; m < MAX_TRACKED_DEVICES; m++) if (gMem[m].used && gMem[m].group == i) v.members++;
    }
    portEXIT_CRITICAL(&gMux);
    return n;
}

int groups_ofMac(const char *macStr) {
    uint8_t mac[6];
    if (!parseMac(macStr, mac)) return -1;
    int id = -1;
    portENTER_CRITICAL(&gMux);
    for (int i = 0; i < MAX_TRACKED_DEVICES; i++)
        if (gMem[i].used && memcmp(gMem[i].mac, mac, 6) == 0) { id = gMem[i].group; break; }
    portEXIT_CRITICAL(&gMux);
    return id;
}

static void applyGroup(int id) {
    if (id < 0 || id >= GROUPS_MAX) return;
    GroupRec g;
    uint8_t macs[MAX_TRACKED_DEVICES][6];
    int n = 0;
    portENTER_CRITICAL(&gMux);
    g = gRec[id];
    for (int i = 0; i < MAX_TRACKED_DEVICES; i++)
        if (gMem[i].used && gMem[i].group == id) memcpy(macs[n++], gMem[i].mac, 6);
    portEXIT_CRITICAL(&gMux);
    if (!g.used) return;
    for (int i = 0; i < n; i++) {
        char s[18];
        snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", macs[i][0], macs[i][1], macs[i][2], macs[i][3], macs[i][4], macs[i][5]);
        quota_setLimit(s, g.limitMB);
        quota_setDeviceSpeed(s, g.downKbps, g.upKbps);
    }
}

bool groups_save(int id, const char *name, uint32_t limitMB, uint32_t downKbps, uint32_t upKbps) {
    if (id < 0 || id >= GROUPS_MAX || !name) return false;
    size_t n = strlen(name);
    if (n == 0 || n >= 24 || limitMB > 10000000u || downKbps > MAX_SPEED_KBPS || upKbps > MAX_SPEED_KBPS) return false;
    for (size_t i = 0; i < n; i++) if ((uint8_t)name[i] < 0x20 || name[i] == 0x7F) return false;
    portENTER_CRITICAL(&gMux);
    memset(gRec[id].name, 0, sizeof(gRec[id].name));
    memcpy(gRec[id].name, name, n);
    gRec[id].limitMB = limitMB;
    gRec[id].downKbps = downKbps;
    gRec[id].upKbps = upKbps;
    gRec[id].used = 1;
    portEXIT_CRITICAL(&gMux);
    save();
    applyGroup(id);
    return true;
}

bool groups_remove(int id) {
    if (id < 0 || id >= GROUPS_MAX) return false;
    portENTER_CRITICAL(&gMux);
    bool used = gRec[id].used;
    memset(&gRec[id], 0, sizeof(gRec[id]));
    for (int i = 0; i < MAX_TRACKED_DEVICES; i++) if (gMem[i].used && gMem[i].group == id) memset(&gMem[i], 0, sizeof(gMem[i]));
    portEXIT_CRITICAL(&gMux);
    if (used) save();
    return used;
}

bool groups_assign(const char *macStr, int groupId) {
    uint8_t mac[6];
    if (!parseMac(macStr, mac) || groupId >= GROUPS_MAX) return false;
    bool ok = false;
    portENTER_CRITICAL(&gMux);
    if (groupId >= 0 && !gRec[groupId].used) { portEXIT_CRITICAL(&gMux); return false; }
    int at = -1;
    for (int i = 0; i < MAX_TRACKED_DEVICES; i++)
        if (gMem[i].used && memcmp(gMem[i].mac, mac, 6) == 0) { at = i; break; }
    if (groupId < 0) {
        if (at >= 0) { memset(&gMem[at], 0, sizeof(gMem[at])); ok = true; }
    } else {
        if (at < 0) for (int i = 0; i < MAX_TRACKED_DEVICES; i++) if (!gMem[i].used) { at = i; break; }
        if (at >= 0) {
            memcpy(gMem[at].mac, mac, 6);
            gMem[at].group = (int8_t)groupId;
            gMem[at].used = 1;
            ok = true;
        }
    }
    portEXIT_CRITICAL(&gMux);
    if (ok) { save(); if (groupId >= 0) applyGroup(groupId); }
    return ok;
}

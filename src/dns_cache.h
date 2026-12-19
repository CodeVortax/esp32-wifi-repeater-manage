#pragma once
// Small cache for the DNS proxy. Answers are keyed by the question (name lower-cased, type, class), served with
// the client's own transaction id and with every TTL counted down, so a cached answer never outlives what the
// server promised. Only plain good answers are kept: NOERROR, not truncated, at least one record, TTL >= 20 s.
// Plain C++ (tested on a PC); only the DNS task touches it, so no locking.
#include <stdint.h>
#include <string.h>

#define DNSC_ENTRIES   16          // every entry holds a full reply: keep static RAM small
#define DNSC_MAX_REPLY 320
#define DNSC_MIN_TTL   20
#define DNSC_MAX_TTL   600

struct DnsCacheEntry { uint64_t key; uint32_t storedMs, expiresMs; uint16_t len, used; uint8_t data[DNSC_MAX_REPLY]; };
struct DnsCache { DnsCacheEntry e[DNSC_ENTRIES]; uint32_t hits, misses; };

static inline int dnsc_skipName(const uint8_t *p, int len, int off) {
    for (int hops = 0; off < len && hops < 128; hops++) {
        uint8_t c = p[off];
        if (c == 0) return off + 1;
        if ((c & 0xC0) == 0xC0) return off + 2 <= len ? off + 2 : -1;      // pointer: the name ends here
        if (c & 0xC0) return -1;
        off += 1 + c;
    }
    return -1;
}

static inline bool dnsc_makeKey(const uint8_t *q, int len, uint64_t &key) {
    if (len < 17 || (q[2] & 0x80) || ((q[2] >> 3) & 15) != 0) return false;           // a standard query
    if (q[4] != 0 || q[5] != 1) return false;                                          // exactly one question
    uint64_t h = 1469598103934665603ULL;
    int off = 12;
    for (;;) {
        if (off >= len) return false;
        uint8_t c = q[off];
        if (c == 0) { off++; break; }
        if (c & 0xC0) return false;                                                    // no compression inside a question
        if (off + 1 + c >= len) return false;
        h = (h ^ c) * 1099511628211ULL;
        for (int i = 1; i <= c; i++) {
            uint8_t b = q[off + i];
            if (b >= 'A' && b <= 'Z') b += 32;
            h = (h ^ b) * 1099511628211ULL;
        }
        off += 1 + c;
    }
    if (off + 4 > len) return false;
    for (int i = 0; i < 4; i++) h = (h ^ q[off + i]) * 1099511628211ULL;               // type + class
    h = (h ^ ((q[10] | q[11]) ? 1 : 0)) * 1099511628211ULL;                            // EDNS present or not
    h = (h ^ (q[2] & 1)) * 1099511628211ULL;                                           // recursion desired
    key = h;
    return true;
}

static inline uint32_t dnsc_rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline void dnsc_wr32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

// Walks every record after the question. minTtl gets the smallest TTL (OPT records excluded). With rewrite, every
// TTL is lowered by ageSec (never below 1). False when the packet does not parse.
static inline bool dnsc_walk(uint8_t *p, int len, bool rewrite, uint32_t ageSec, uint32_t *minTtl) {
    if (len < 12) return false;
    int qd = (p[4] << 8) | p[5], rr = (p[6] << 8) | p[7];
    rr += (p[8] << 8) | p[9];
    rr += (p[10] << 8) | p[11];
    int off = 12;
    for (int i = 0; i < qd; i++) { off = dnsc_skipName(p, len, off); if (off < 0 || off + 4 > len) return false; off += 4; }
    uint32_t lo = 0xFFFFFFFFu;
    for (int i = 0; i < rr; i++) {
        off = dnsc_skipName(p, len, off);
        if (off < 0 || off + 10 > len) return false;
        int type = (p[off] << 8) | p[off + 1];
        uint32_t ttl = dnsc_rd32(p + off + 4);
        int rdlen = (p[off + 8] << 8) | p[off + 9];
        if (off + 10 + rdlen > len) return false;
        if (type != 41) {
            if (ttl < lo) lo = ttl;
            if (rewrite) dnsc_wr32(p + off + 4, ttl > ageSec ? ttl - ageSec : 1);
        }
        off += 10 + rdlen;
    }
    if (minTtl) *minTtl = lo;
    return true;
}

static inline void dnsc_put(DnsCache &c, uint64_t key, const uint8_t *reply, int len, uint32_t nowMs) {
    if (len < 12 || len > DNSC_MAX_REPLY) return;
    if (!(reply[2] & 0x80) || (reply[2] & 0x02) || (reply[3] & 0x0F) != 0 || ((reply[6] << 8) | reply[7]) == 0) return;
    uint8_t tmp[DNSC_MAX_REPLY];
    memcpy(tmp, reply, len);
    uint32_t minTtl = 0;
    if (!dnsc_walk(tmp, len, false, 0, &minTtl) || minTtl < DNSC_MIN_TTL) return;
    if (minTtl > DNSC_MAX_TTL) minTtl = DNSC_MAX_TTL;

    int slot = -1;
    for (int i = 0; i < DNSC_ENTRIES; i++) if (c.e[i].used && c.e[i].key == key) { slot = i; break; }
    if (slot < 0) for (int i = 0; i < DNSC_ENTRIES; i++) if (!c.e[i].used || (int32_t)(c.e[i].expiresMs - nowMs) <= 0) { slot = i; break; }
    if (slot < 0) {                                                                    // full: replace the oldest
        slot = 0;
        for (int i = 1; i < DNSC_ENTRIES; i++) if ((int32_t)(c.e[slot].storedMs - c.e[i].storedMs) > 0) slot = i;
    }
    DnsCacheEntry &e = c.e[slot];
    e.key = key; e.used = 1; e.len = (uint16_t)len; e.storedMs = nowMs; e.expiresMs = nowMs + minTtl * 1000u;
    memcpy(e.data, reply, len);
}

// Returns the length written to out (with the query's transaction id), or 0 on a miss.
static inline int dnsc_get(DnsCache &c, uint64_t key, const uint8_t *query, uint8_t *out, int cap, uint32_t nowMs) {
    for (int i = 0; i < DNSC_ENTRIES; i++) {
        DnsCacheEntry &e = c.e[i];
        if (!e.used || e.key != key) continue;
        if ((int32_t)(e.expiresMs - nowMs) <= 0 || e.len > cap) { e.used = 0; break; }
        memcpy(out, e.data, e.len);
        out[0] = query[0]; out[1] = query[1];
        dnsc_walk(out, e.len, true, (nowMs - e.storedMs) / 1000u, nullptr);
        c.hits++;
        return e.len;
    }
    c.misses++;
    return 0;
}

static inline void dnsc_flush(DnsCache &c) { for (int i = 0; i < DNSC_ENTRIES; i++) c.e[i].used = 0; }

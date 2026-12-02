#pragma once
// Append-only log of fixed-size records on a raw flash partition (used for the 5-minute usage
// slices). Pure C++, tested on a PC next to blockring.h.
//
//   record = [crc32][seq][payload ...]   crc covers seq + payload; one whole-record write
// Records fill a sector from the start; a full sector moves the log to the next one, which is
// erased first (so the OLDEST sector is the one that goes). Erasing happens once per sector, not
// once per record, so a 4 KB sector holding 42 records of 96 bytes lasts decades of 5-minute slices.
// A torn record (power cut) fails its CRC and is skipped; its place stays used until the sector is
// recycled, so nothing is ever written over half-programmed flash.
#include "blockring.h"

struct LogCfg {
    uint32_t firstSector;
    uint16_t sectors;
    uint16_t recSize;        // multiple of 4, at most 256
};

struct LogState {
    int32_t  cur;            // sector being filled
    int32_t  pos;            // next free record in it
    uint32_t seq;            // sequence of the newest record
    bool     scanned;
    bool     dirtyStart;     // nothing valid found but the flash is not blank: erase before the first write
};

static inline int log_perSector(const LogCfg &c) { return (int)(RING_SECTOR / c.recSize); }
static inline uint32_t log_off(const LogCfg &c, int sector, int pos) {
    return (c.firstSector + (uint32_t)sector) * RING_SECTOR + (uint32_t)pos * c.recSize;
}
static inline size_t log_payloadMax(const LogCfg &c) { return c.recSize - 8; }

static inline bool log_blank(const uint8_t *r) {
    for (int i = 0; i < 8; i++) if (r[i] != 0xFF) return false;
    return true;
}
static inline bool log_valid(const LogCfg &c, const uint8_t *r, uint32_t &seq) {
    uint32_t crc; memcpy(&crc, r, 4); memcpy(&seq, r + 4, 4);
    if (seq == 0 || seq == 0xFFFFFFFFu) return false;
    return ring_crc32(0, r + 4, c.recSize - 4) == crc;
}

static inline void log_scan(const FlashOps &f, const LogCfg &c, LogState &st) {
    st.cur = 0; st.pos = 0; st.seq = 0; st.scanned = true; st.dirtyStart = false;
    uint8_t rec[256];
    bool any = false, junk = false;
    for (int s = 0; s < c.sectors; s++) {
        int lastUsed = -1; bool have = false; uint32_t vs = 0;
        for (int p = 0; p < log_perSector(c); p++) {
            if (!f.read(f.ctx, log_off(c, s, p), rec, c.recSize)) continue;
            if (log_blank(rec)) continue;
            lastUsed = p;
            uint32_t q;
            if (log_valid(c, rec, q)) { have = true; vs = q; }
        }
        if (lastUsed >= 0 && !have) junk = true;
        if (have && (!any || ring_newer(vs, st.seq))) { st.seq = vs; st.cur = s; st.pos = lastUsed + 1; any = true; }
    }
    if (!any && junk) st.dirtyStart = true;
}

static inline bool log_append(const FlashOps &f, const LogCfg &c, LogState &st, const void *payload, size_t len) {
    if (len > log_payloadMax(c) || c.recSize > 256 || (c.recSize & 3)) return false;
    if (!st.scanned) log_scan(f, c, st);
    if (st.pos >= log_perSector(c) || st.dirtyStart) {
        if (!st.dirtyStart) st.cur = (st.cur + 1) % c.sectors;
        st.dirtyStart = false;
        st.pos = 0;
        if (!f.erase(f.ctx, log_off(c, st.cur, 0), RING_SECTOR)) {
            st.pos = log_perSector(c);          // next call tries the following sector
            return false;
        }
    }
    uint8_t rec[256];
    memset(rec, 0xFF, c.recSize);
    uint32_t seq = st.seq + 1;
    memcpy(rec + 4, &seq, 4);
    memcpy(rec + 8, payload, len);
    uint32_t crc = ring_crc32(0, rec + 4, c.recSize - 4);
    memcpy(rec, &crc, 4);
    bool ok = f.write(f.ctx, log_off(c, st.cur, st.pos), rec, c.recSize);
    st.pos++;                                   // a torn record still occupies its place
    if (!ok) return false;
    st.seq = seq;
    return true;
}

typedef void (*LogCb)(void *ctx, const uint8_t *payload, uint32_t seq);

// Calls cb for every valid record (oldest sector order is not guaranteed; use seq if order matters).
static inline void log_foreach(const FlashOps &f, const LogCfg &c, LogCb cb, void *ctx) {
    uint8_t rec[256];
    for (int s = 0; s < c.sectors; s++)
        for (int p = 0; p < log_perSector(c); p++) {
            if (!f.read(f.ctx, log_off(c, s, p), rec, c.recSize)) continue;
            if (log_blank(rec)) continue;
            uint32_t seq;
            if (log_valid(c, rec, seq)) cb(ctx, rec + 8, seq);
        }
}

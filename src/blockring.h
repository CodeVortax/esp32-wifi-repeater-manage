#pragma once
// Wear-levelled snapshot rings on a raw flash partition. Pure C++ so it is unit-tested on a PC
// (make -C test) with a RAM "flash" that can lose power at any byte.
//
// A stream is a run of slots; every save goes to the NEXT slot, so wear is spread over all of
// them and the previous snapshot stays intact until the new one is complete:
//   [ payload ... ][ header ]   the header is written LAST, so a cut leaves an invalid slot
// The header carries a sequence number and a CRC32. Reading picks the newest slot whose CRC
// checks out, so a half-written or corrupted slot is simply skipped.
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RING_SECTOR 4096u
#define RING_MAGIC  0x52474E32u   // "2NGR": layout v2 (v1 had no plan/log streams)

struct FlashOps {
    void *ctx;
    bool (*read)(void *ctx, uint32_t off, void *dst, size_t len);
    bool (*write)(void *ctx, uint32_t off, const void *src, size_t len);   // may only clear bits
    bool (*erase)(void *ctx, uint32_t off, size_t len);                    // exactly one sector
};

struct RingStream {
    uint32_t firstSector;    // where the stream starts, in sectors
    uint16_t slotSectors;    // sectors per slot
    uint16_t slotCount;      // slots in the ring
    uint32_t magic;          // differs per stream AND per layout version, so slots of an older layout are ignored
};

struct RingState {
    uint32_t seq;            // sequence of the newest slot seen or written
    int32_t  lastSlot;       // its index, -1 when the ring is empty
    bool     scanned;
};

struct RingHdr { uint32_t magic, seq, len, crc; };

static inline uint32_t ring_crc32(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static inline uint32_t ring_slotOff(const RingStream &s, int slot) {
    return (s.firstSector + (uint32_t)slot * s.slotSectors) * RING_SECTOR;
}
static inline size_t ring_capacity(const RingStream &s) {
    return (size_t)s.slotSectors * RING_SECTOR - sizeof(RingHdr);
}
static inline bool ring_newer(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

static inline uint32_t ring_hdrCrc(const RingHdr &h, const uint8_t *payload) {
    uint32_t c = ring_crc32(0, &h.seq, 4);
    c = ring_crc32(c, &h.len, 4);
    return ring_crc32(c, payload, h.len);
}

// Finds the newest slot header (magic only, no CRC) so the next write continues the numbering.
static inline void ring_scan(const FlashOps &f, const RingStream &s, RingState &st) {
    st.seq = 0; st.lastSlot = -1; st.scanned = true;
    for (int i = 0; i < s.slotCount; i++) {
        RingHdr h;
        if (!f.read(f.ctx, ring_slotOff(s, i), &h, sizeof(h)) || h.magic != s.magic) continue;
        if (st.lastSlot < 0 || ring_newer(h.seq, st.seq)) { st.seq = h.seq; st.lastSlot = i; }
    }
}

// Copies the newest VALID snapshot into buf. Falls back to older ones when the newest is damaged.
static inline bool ring_read(const FlashOps &f, const RingStream &s, RingState &st,
                             uint8_t *buf, size_t cap, size_t &outLen) {
    bool tried[256] = {};
    if (s.slotCount > 256) return false;
    if (!st.scanned) ring_scan(f, s, st);
    for (;;) {
        int best = -1; RingHdr bh = {};
        for (int i = 0; i < s.slotCount; i++) {
            if (tried[i]) continue;
            RingHdr h;
            if (!f.read(f.ctx, ring_slotOff(s, i), &h, sizeof(h)) || h.magic != s.magic) continue;
            if (h.len > ring_capacity(s)) continue;
            if (best < 0 || ring_newer(h.seq, bh.seq)) { best = i; bh = h; }
        }
        if (best < 0) return false;
        tried[best] = true;
        if (bh.len > cap) continue;
        if (!f.read(f.ctx, ring_slotOff(s, best) + sizeof(RingHdr), buf, bh.len)) continue;
        if (ring_hdrCrc(bh, buf) != bh.crc) continue;
        outLen = bh.len;
        st.seq = bh.seq; st.lastSlot = best;
        return true;
    }
}

// Writes a new snapshot into the next slot. The old snapshot is untouched until this returns.
static inline bool ring_write(const FlashOps &f, const RingStream &s, RingState &st,
                              const void *data, size_t len) {
    if (len > ring_capacity(s)) return false;
    if (!st.scanned) ring_scan(f, s, st);
    int slot = (st.lastSlot + 1) % s.slotCount;
    st.lastSlot = slot;                       // a failure below moves on to another slot next time
    st.seq++;
    uint32_t off = ring_slotOff(s, slot);

    for (uint32_t k = 0; k < s.slotSectors; k++)
        if (!f.erase(f.ctx, off + k * RING_SECTOR, RING_SECTOR)) return false;

    size_t body = len & ~(size_t)3;           // flash writes are word sized
    if (body && !f.write(f.ctx, off + sizeof(RingHdr), data, body)) return false;
    if (len > body) {
        uint8_t tail[4] = {0xFF, 0xFF, 0xFF, 0xFF};
        memcpy(tail, (const uint8_t *)data + body, len - body);
        if (!f.write(f.ctx, off + sizeof(RingHdr) + body, tail, 4)) return false;
    }
    RingHdr h = {s.magic, st.seq, (uint32_t)len, 0};
    h.crc = ring_hdrCrc(h, (const uint8_t *)data);
    if (!f.write(f.ctx, off, &h, sizeof(h))) return false;

    // Read back: a slot that does not verify must not count as saved.
    RingHdr chk;
    if (!f.read(f.ctx, off, &chk, sizeof(chk)) || chk.magic != s.magic || chk.crc != h.crc) return false;
    return true;
}

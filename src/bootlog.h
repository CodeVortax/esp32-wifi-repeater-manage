#pragma once
// The last restarts and why, kept in the storage partition. Plain C++ (tested on a PC).
#include <stdint.h>
#include <string.h>

#define BOOTLOG_MAGIC   0x42544C32u     // "2LTB"
#define BOOTLOG_ENTRIES 10

struct BootEntry { uint32_t epoch; uint8_t reason; uint8_t rsv[3]; };     // epoch 0 = the clock was not set yet
struct BootLog   { uint32_t magic; uint32_t boots; uint8_t n; uint8_t rsv[3]; BootEntry e[BOOTLOG_ENTRIES]; };   // newest first

static inline void bootlog_init(BootLog &b) { memset(&b, 0, sizeof(b)); b.magic = BOOTLOG_MAGIC; }

static inline void bootlog_push(BootLog &b, uint8_t reason) {
    memmove(&b.e[1], &b.e[0], sizeof(BootEntry) * (BOOTLOG_ENTRIES - 1));
    memset(&b.e[0], 0, sizeof(BootEntry));
    b.e[0].reason = reason;
    if (b.n < BOOTLOG_ENTRIES) b.n++;
    b.boots++;
}

// Once the clock is known the newest entry gets its time. True when something changed.
static inline bool bootlog_stamp(BootLog &b, uint32_t nowEpoch, uint32_t uptimeSec) {
    if (b.n == 0 || b.e[0].epoch != 0 || nowEpoch < 1700000000u || nowEpoch < uptimeSec) return false;
    b.e[0].epoch = nowEpoch - uptimeSec;
    return true;
}

#pragma once
// Raw "storage" flash partition for the counters, written as wear-levelled snapshot rings
// (see blockring.h). Replaces the per-minute NVS writes and keeps working when the firmware
// is re-flashed, because updates never touch this partition.
#include <Arduino.h>

enum StoreId : uint8_t { STORE_CFG = 0, STORE_USE = 1, STORE_HRS = 2, STORE_PLAN = 3, STORE_BOOT = 4, STORE_COUNT };

bool     store_begin();                       // finds the partition; false on a board still on the old table
bool     store_available();
bool     store_put(StoreId id, const void *data, size_t len);
uint8_t *store_get(StoreId id, size_t &len);  // malloc'd copy of the newest valid snapshot, caller frees
// The 5-minute usage log (fixed 88-byte payloads, newest records replace the oldest sector).
typedef void (*StoreLogCb)(void *ctx, const uint8_t *payload, uint32_t seq);
bool     store_logAppend(const void *payload, size_t len);
void     store_logForeach(StoreLogCb cb, void *ctx);

uint32_t store_total();                       // partition size in bytes, 0 when missing
uint32_t store_used();                        // bytes held by the newest snapshots

#include "blockstore.h"
#include "blockring.h"
#include "blocklog.h"
#include <esp_partition.h>
#include <freertos/semphr.h>

#define STORE_SUBTYPE 0x99

// 128 sectors of 4 KB, for MAX_TRACKED_DEVICES = 16:
//   cfg   ~0.9 KB  1 sector  x  8 slots  sectors   0-7    (names / limits: rarely written)
//   use   ~4 KB    2 sectors x 20 slots  sectors   8-47   (counters, at most once a minute, only when changed)
//   hrs   ~10 KB   3 sectors x  6 slots  sectors  48-65   (hourly picture, every 10 minutes)
//   plan  ~6 KB    2 sectors x  6 slots  sectors  66-77   (monthly plan + 12 monthly digests, once a day)
//   log   96 B records, 42 per sector, 48 sectors  78-125 (about 2000 slices of 5 minutes = 7 days)
//   boot  ~0.1 KB  1 sector  x  2 slots  sectors 126-127  (the last 10 restarts and why)
static const RingStream STREAMS[STORE_COUNT] = {
    {0,  1,  8, RING_MAGIC + 0},
    {8,  2, 20, RING_MAGIC + 1},
    {48, 3,  6, RING_MAGIC + 2},
    {66, 2,  6, RING_MAGIC + 3},
    {126, 1, 2, RING_MAGIC + 4},
};
static const LogCfg LOG = {78, 48, 96};

static const esp_partition_t *part = nullptr;
static SemaphoreHandle_t lock = nullptr;
static RingState state[STORE_COUNT];
static uint32_t lastLen[STORE_COUNT];
static LogState logState;

static bool opRead(void *, uint32_t off, void *dst, size_t len) {
    return esp_partition_read(part, off, dst, len) == ESP_OK;
}
static bool opWrite(void *, uint32_t off, const void *src, size_t len) {
    return esp_partition_write(part, off, src, len) == ESP_OK;
}
static bool opErase(void *, uint32_t off, size_t len) {
    bool ok = esp_partition_erase_range(part, off, len) == ESP_OK;
    vTaskDelay(1);                       // a sector erase stalls flash for a while: let the other tasks run
    return ok;
}
static const FlashOps OPS = {nullptr, opRead, opWrite, opErase};

bool store_begin() {
    if (!lock) lock = xSemaphoreCreateMutex();
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)STORE_SUBTYPE, "storage");
    if (!part) { Serial.println("[STORE] no \"storage\" partition - falling back to NVS"); return false; }
    uint32_t need = 0;
    for (int i = 0; i < STORE_COUNT; i++) {
        uint32_t end = (STREAMS[i].firstSector + (uint32_t)STREAMS[i].slotSectors * STREAMS[i].slotCount) * RING_SECTOR;
        if (end > need) need = end;
    }
    if (LOG.firstSector * RING_SECTOR + (uint32_t)LOG.sectors * RING_SECTOR > need) need = (LOG.firstSector + LOG.sectors) * RING_SECTOR;
    if (part->size < need) { Serial.println("[STORE] partition too small - falling back to NVS"); part = nullptr; return false; }
    Serial.printf("[STORE] storage partition %u KB at 0x%x\n", (unsigned)(part->size / 1024), (unsigned)part->address);
    return true;
}

bool store_logAppend(const void *payload, size_t len) {
    if (!part) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = log_append(OPS, LOG, logState, payload, len);
    xSemaphoreGive(lock);
    return ok;
}

void store_logForeach(StoreLogCb cb, void *ctx) {
    if (!part) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    log_foreach(OPS, LOG, cb, ctx);
    xSemaphoreGive(lock);
}

bool store_available() { return part != nullptr; }
uint32_t store_total()  { return part ? part->size : 0; }
uint32_t store_used()   { uint32_t n = 0; for (int i = 0; i < STORE_COUNT; i++) n += lastLen[i]; return n; }

bool store_put(StoreId id, const void *data, size_t len) {
    if (!part || id >= STORE_COUNT) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = ring_write(OPS, STREAMS[id], state[id], data, len);
    if (ok) lastLen[id] = (uint32_t)len;
    xSemaphoreGive(lock);
    return ok;
}

uint8_t *store_get(StoreId id, size_t &len) {
    if (!part || id >= STORE_COUNT) return nullptr;
    size_t cap = ring_capacity(STREAMS[id]);
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) return nullptr;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = ring_read(OPS, STREAMS[id], state[id], buf, cap, len);
    xSemaphoreGive(lock);
    if (!ok) { free(buf); return nullptr; }
    lastLen[id] = (uint32_t)len;
    return buf;
}

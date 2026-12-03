#include "channel_scan.h"
#include "channel_score.h"
#include "wifi_repeater.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include <time.h>

static enum { IDLE, WANT, SCANNING } state = IDLE;
static uint32_t   startedMs = 0, doneMs = 0;
static bool       haveResult = false;
static ChanResult result;
static uint8_t    resultChannel = 0;       // the repeater's channel when the scan ran
static int        networks = 0;
static uint32_t   doneEpoch = 0;

void channelScan_request() {
    if (state != IDLE) return;
    if (haveResult && millis() - doneMs < 60000UL) return;
    state = WANT;
}

void channelScan_loop() {
    if (state == WANT) {
        // Scanning leaves the channel for a moment, so clients may stall for 2-3 seconds. That is why it only
        // runs when the owner asks.
        if (WiFi.scanNetworks(true, true, false, 120) == WIFI_SCAN_FAILED) { state = IDLE; return; }
        startedMs = millis();
        state = SCANNING;
        return;
    }
    if (state != SCANNING) return;
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        if (millis() - startedMs > 20000UL) { WiFi.scanDelete(); state = IDLE; }
        return;
    }
    if (n < 0) { state = IDLE; return; }

    uint8_t upstream[6] = {0}, ours[6] = {0};
    WiFi.softAPmacAddress(ours);
    uint8_t *up = WiFi.BSSID();                     // the router we are connected to
    if (up) memcpy(upstream, up, 6);

    static ChanAP aps[64];
    int k = 0;
    for (int i = 0; i < n && k < 64; i++) {
        uint8_t *b = WiFi.BSSID(i);
        if (b && (!memcmp(b, upstream, 6) || !memcmp(b, ours, 6))) continue;   // our own router and AP are not "interference"
        aps[k].ch = (uint8_t)WiFi.channel(i);
        aps[k].rssi = (int8_t)WiFi.RSSI(i);
        k++;
    }
    WiFi.scanDelete();
    chan_score(aps, k, result);
    networks = k;
    resultChannel = wifiRepeater_getChannel();
    doneMs = millis();
    time_t now = time(nullptr);
    doneEpoch = now > 1700000000 ? (uint32_t)now : 0;
    haveResult = true;
    state = IDLE;
}

String channelScan_json() {
    JsonDocument doc;
    doc["state"] = state == IDLE ? "idle" : "scanning";
    doc["current"] = wifiRepeater_getChannel();
    if (haveResult) {
        doc["ageS"] = (millis() - doneMs) / 1000;
        doc["at"] = doneEpoch;
        doc["networks"] = networks;
        doc["scanChannel"] = resultChannel;
        doc["best"] = result.best;
        doc["bestClear"] = result.bestClear;
        doc["move"] = chan_shouldMove(result, resultChannel);
        JsonArray ch = doc["channels"].to<JsonArray>();
        for (int c = 1; c <= CHAN_MAX; c++) {
            JsonObject o = ch.add<JsonObject>();
            o["ch"] = c; o["score"] = (int)(result.score[c] * 100 + 0.5f); o["aps"] = result.aps[c];
        }
    }
    String out;
    serializeJson(doc, out);
    return out;
}

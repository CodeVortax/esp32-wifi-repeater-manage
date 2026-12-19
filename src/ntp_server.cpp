#include "ntp_server.h"
#include <Arduino.h>
#include <WiFiUdp.h>
#include <time.h>

#define NTP_PORT      123
#define NTP_PACKET    48
#define NTP_UNIX_DIFF 2208988800UL      // seconds between 1900 (NTP) and 1970 (Unix)

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

// One NTP timestamp: seconds since 1900 and the fraction of a second.
static void stamp(uint8_t *p, time_t sec, uint32_t frac) {
    put32(p, (uint32_t)sec + NTP_UNIX_DIFF);
    put32(p + 4, frac);
}

static void ntpTask(void *) {
    WiFiUDP udp;
    if (!udp.begin(NTP_PORT)) {
        Serial.println("[NTP] could not listen on :123 - local time server disabled");
        vTaskDelete(nullptr);
        return;
    }
    Serial.println("[NTP] serving time to clients on :123");

    uint8_t req[NTP_PACKET], resp[NTP_PACKET];
    for (;;) {
        int n = udp.parsePacket();
        if (n < NTP_PACKET) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        IPAddress ip = udp.remoteIP();
        uint16_t  port = udp.remotePort();
        udp.read(req, NTP_PACKET);

        time_t now = time(nullptr);
        if (now < 1700000000) continue;                       // the clock is not set yet: answer nothing
        uint32_t frac = (uint32_t)((uint64_t)(micros() % 1000000ULL) * 4294967296ULL / 1000000ULL);

        memset(resp, 0, sizeof(resp));
        resp[0] = 0x1C;                                       // leap 0, version 3, mode 4 (server)
        resp[1] = 1;                                          // stratum
        resp[2] = 6;                                          // poll
        resp[3] = 0xEC;                                       // precision, about 1 ms
        resp[12] = 'L'; resp[13] = 'O'; resp[14] = 'C'; resp[15] = 'L';   // reference id
        stamp(resp + 16, now, frac);                          // reference timestamp
        memcpy(resp + 24, req + 40, 8);                       // originate = the client's transmit stamp
        stamp(resp + 32, now, frac);                          // receive timestamp
        stamp(resp + 40, now, frac);                          // transmit timestamp

        udp.beginPacket(ip, port);
        udp.write(resp, sizeof(resp));
        udp.endPacket();
    }
}

void ntpServer_init() {
    xTaskCreate(ntpTask, "ntp", 4096, nullptr, 1, nullptr);
}

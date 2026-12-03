#pragma once
// How crowded each 2.4 GHz channel is, from a WiFi scan. Pure C++ (tested on a PC).
// A 20 MHz channel overlaps its neighbours up to 4 channels away, so a strong network on channel 7
// also disturbs 5, 6, 8 and 9. Lower score = quieter.
#include <stdint.h>

#define CHAN_MAX 13

struct ChanAP { uint8_t ch; int8_t rssi; };

struct ChanResult {
    float   score[CHAN_MAX + 1];      // index = channel 1..13
    uint8_t aps[CHAN_MAX + 1];        // networks sitting ON that channel
    int     best;                     // quietest of all 13
    int     bestClear;                // quietest of 1, 6, 11 (the three that do not overlap each other)
};

static inline float chan_overlap(int d) {
    static const float w[5] = {1.00f, 0.75f, 0.50f, 0.25f, 0.10f};
    return d < 0 || d > 4 ? 0.0f : w[d];
}

// -95 dBm and weaker barely matters, -30 dBm and stronger is as loud as it gets; squared so one close
// network counts for much more than three far ones.
static inline float chan_strength(int rssi) {
    float s = ((float)rssi + 95.0f) / 65.0f;
    if (s < 0) s = 0;
    if (s > 1) s = 1;
    return s * s;
}

static inline void chan_score(const ChanAP *ap, int n, ChanResult &r) {
    for (int c = 0; c <= CHAN_MAX; c++) { r.score[c] = 0; r.aps[c] = 0; }
    for (int i = 0; i < n; i++) {
        if (ap[i].ch < 1 || ap[i].ch > CHAN_MAX) continue;
        if (r.aps[ap[i].ch] < 255) r.aps[ap[i].ch]++;
        float s = chan_strength(ap[i].rssi);
        for (int c = 1; c <= CHAN_MAX; c++) {
            int d = c > ap[i].ch ? c - ap[i].ch : ap[i].ch - c;
            r.score[c] += chan_overlap(d) * s;
        }
    }
    r.best = 1; r.bestClear = 1;
    for (int c = 2; c <= CHAN_MAX; c++) if (r.score[c] < r.score[r.best]) r.best = c;
    const int clear[3] = {1, 6, 11};
    for (int k = 1; k < 3; k++) if (r.score[clear[k]] < r.score[r.bestClear]) r.bestClear = clear[k];
}

// Worth telling the owner to change the router's channel: there is a clearly quieter one AND the current one is busy.
static inline bool chan_shouldMove(const ChanResult &r, int current) {
    if (current < 1 || current > CHAN_MAX) return false;
    return r.score[current] >= 1.0f && r.score[r.bestClear] < r.score[current] * 0.6f;
}

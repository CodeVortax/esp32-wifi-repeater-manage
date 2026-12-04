#pragma once
// "Internet off" hours per device, with a different window for weekend days. Plain C++ (tested on a PC).
#include <stdint.h>

struct SchedWin { uint16_t start, end; };            // minutes since midnight; start == end means no window
struct Sched    { uint8_t mac[6]; SchedWin wd, we; };

#define WEEKEND_DEFAULT  ((1 << 5) | (1 << 6))       // Friday + Saturday (tm_wday: 0 = Sunday)

static inline bool sched_none(const SchedWin &w) { return w.start == w.end; }

static inline bool sched_isWeekend(int wday, uint8_t mask) { return (mask >> (wday % 7)) & 1; }

// A window that crosses midnight belongs to the day it STARTS on: Thursday 23:00-07:00 also covers Friday 00:00-07:00,
// even when Friday has a different window of its own.
static inline bool sched_blocked(const Sched &s, int wday, int minute, uint8_t weekendMask) {
    const SchedWin &today = sched_isWeekend(wday, weekendMask) ? s.we : s.wd;
    const SchedWin &yest  = sched_isWeekend((wday + 6) % 7, weekendMask) ? s.we : s.wd;
    if (!sched_none(today)) {
        if (today.start < today.end) { if (minute >= today.start && minute < today.end) return true; }
        else if (minute >= today.start) return true;                      // the evening part
    }
    if (!sched_none(yest) && yest.start > yest.end && minute < yest.end) return true;   // the morning part of last night's window
    return false;
}

static inline bool sched_valid(const SchedWin &w) { return w.start < 1440 && w.end < 1440; }

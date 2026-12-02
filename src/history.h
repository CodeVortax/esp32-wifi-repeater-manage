#pragma once
// 5-minute usage history and the monthly plan, kept in the storage partition.
#include <Arduino.h>
#include "history_logic.h"

void   history_init();                                     // after quota_init()
void   history_loop();                                     // from loop(): writes one slice every 5 minutes
void   history_dayEnded(const DayEntry *e, int n);         // quota_resetDaily() calls this before it zeroes the counters

String history_rangeJson(uint32_t from, uint32_t to, int user);   // user = -1 for everybody
String history_planJson();
bool   history_setPlan(const char *name, int capGB, int resetDay, bool autoRollover);

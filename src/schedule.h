#pragma once
// Per-device "internet off" hours (weekday window + weekend window), kept by MAC address in NVS.
#include <Arduino.h>
#include "schedule_logic.h"

bool    schedule_parseMac(const char *s, uint8_t mac[6]);
bool    schedule_get(const uint8_t mac[6], Sched &out);                        // false when the device has no schedule
bool    schedule_set(const uint8_t mac[6], SchedWin wd, SchedWin we);          // two empty windows remove it
int     schedule_export(Sched *out, int maxCount);                              // every saved schedule
bool    schedule_import(const Sched *in, int n, uint8_t weekendMask);           // replaces the whole table
uint8_t schedule_weekendMask();                                                // bit n = tm_wday n is a weekend day
bool    schedule_setWeekendMask(uint8_t mask);

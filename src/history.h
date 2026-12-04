#pragma once
// 5-minute usage history and the monthly plan, kept in the storage partition.
#include <Arduino.h>
#include "history_logic.h"

void   history_init();                                     // after quota_init()
void   history_loop();                                     // from loop(): writes one slice every 5 minutes
void   history_dayEnded(const DayEntry *e, int n);         // quota_resetDaily() calls this before it zeroes the counters

size_t history_planBlobSize();                             // sizeof the stored plan state
size_t history_planBlob(uint8_t *out, size_t cap);          // copy for the encrypted backup, returns bytes copied
bool   history_restorePlan(const uint8_t *blob, size_t len); // false when it is not a plan of this firmware layout
String history_lastDigestText();                            // one short text about the newest finished month

String history_rangeJson(uint32_t from, uint32_t to, int user);   // user = -1 for everybody
String history_planJson();
bool   history_setPlan(const char *name, int capGB, int resetDay, bool autoRollover, int userCapGB, int enforce);
struct DeviceUsage;
void   history_evalCaps(const DeviceUsage *devs, int n);   // warns and cuts off at the monthly cap (called every 20 s)

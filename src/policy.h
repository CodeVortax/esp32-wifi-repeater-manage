#pragma once
// Runs every 20 seconds: schedule cut-offs, monthly-cap enforcement, and the Telegram alerts
// (new device, quota 80% / reached, upstream back after an outage). Also keeps the restart log.
#include <Arduino.h>

void   policy_init();                      // after quota_init() and history_init()
void   policy_loop();
const char *policy_reasonText(int resetReason);
String policy_restartsJson();

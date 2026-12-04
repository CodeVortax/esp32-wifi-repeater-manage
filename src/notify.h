#pragma once
// Short messages for the Telegram bot to send to the owner (new device, quota, upstream, restarts, monthly cap).
#include <Arduino.h>

enum { ALERT_NEWDEV = 1, ALERT_QUOTA = 2, ALERT_UPSTREAM = 4, ALERT_RESTART = 8, ALERT_CAP = 16, ALERT_ALL = 31 };

uint8_t alerts_mask();                        // which kinds are switched on (default: all)
bool    alerts_set(uint8_t mask);
void    notify_post(uint8_t type, const char *fmt, ...);   // dropped when that kind is off or Telegram is not set up
bool    notify_take(char *out, size_t cap);   // the Telegram task drains the queue

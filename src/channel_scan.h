#pragma once
// "Which channel is quiet?" - advice only. A repeater has one radio, so the repeater's own channel is always
// the router's. Changing it would drop the upstream link; the owner changes it on the router instead.
#include <Arduino.h>

void   channelScan_request();      // asks for one scan (ignored while one runs, or within 60 s of the last)
void   channelScan_loop();         // from loop(): starts and collects the scan
String channelScan_json();

#pragma once
// A tiny SNTP server on UDP 123 for the devices behind the repeater. It answers
// with the repeater's own clock, so phones and PCs keep the right time even
// while "Internet off" is on (as long as the repeater has synced once).
void ntpServer_init();

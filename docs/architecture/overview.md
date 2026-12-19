# Architecture overview

## Modules

| File | Owns |
|---|---|
| `main.cpp` | Start-up order, the loop, the BOOT-button recovery |
| `wifi_repeater.*` | Soft-AP and station, NAT, offering the ESP32 as DNS |
| `quota_manager.*` | The device table, per-device counting, quota, block, whitelist, per-app rules, pause, RSSI history, flash |
| `groups.*` | Device groups (profiles) and their membership |
| `ntp_server.*` | A small SNTP server on UDP 123 for the devices behind the repeater |
| `dns_monitor.*` | A DNS proxy on UDP 53 and the domain log |
| `web_server.*` | REST API, WebSocket, login, serving the dashboard |
| `telegram_bot.*` | The Telegram bot |
| `diagnostics.*` | Ping |
| `settings.*` | Saved network, login and Telegram settings, with validation |
| `data/index.html` | The dashboard, gzipped into the firmware by `scripts/embed_ui.py` and served from flash |
| `blockring.h`, `blocklog.h`, `blockstore.*` | Wear-levelled snapshot rings and the append-only slice log on the raw `storage` partition |
| `backup.*`, `backup_crypto.*`, `tgbackup.*` | Settings export, the encrypted backup (PBKDF2 + AES-256-GCM via mbedtls) and the Telegram backup schedule |
| `channel_score.h`, `channel_scan.*` | Channel crowding score (plain C++, tested on a PC) and the on-demand scan |
| `policy.*`, `notify.*`, `schedule.*`, `bootlog.h`, `schedule_logic.h` | The 20-second rules loop (schedules, monthly cap, alerts), the alert queue, per-device hours and the restart log |
| `dns_cache.h` | The DNS answer cache (plain C++, tested on a PC) |
| `history.*`, `history_logic.h` | 5-minute usage slices, range queries and the monthly plan (the logic is plain C++, tested on a PC) |

## Start-up order

```
settings_init()      defaults are written to flash on the very first boot only; values cached in RAM
wifiRepeater_init()  AP up, station connecting in the background
configTzTime()       time zone (a setting) + NTP
quota_init()         restore devices from flash, hook the AP network interface
groups_init()        restore device groups
dnsMonitor_init()    task
ntpServer_init()     SNTP task for clients
webServer_init()     async server, login
telegramBot_init()   task, only when a real token and chat ID are saved
```

`quota_init()` must come after `wifiRepeater_init()`: it hooks the AP network interface, which only exists once the AP is up.

## Tasks and threads

| Context | Does | Shared data it touches |
|---|---|---|
| Wi-Fi / lwIP | Runs the counting hook for every frame | Device table (short spinlock) |
| `loop()` task | Midnight reset, deauth, flash writes, WebSocket push, recovery button | Device table |
| `async_tcp` | HTTP handlers | Reads snapshots; never blocks |
| `dns` task | Proxy and domain log | Log ring (spinlock) |
| `ntp` task | Answers SNTP requests with the local clock | none |
| `telegram` task | TLS polling and commands | Snapshots |
| `ping` task | Resolves the name, starts the ping | Ping state (spinlock) |

Rules the code follows: **no allocation and no `Serial` inside a spinlock**, **nothing slow inside the web handlers**, and other tasks read **copies** of the device table.

## Storage

| Where | What | When it is written |
|---|---|---|
| NVS namespace `netcfg` | WiFi names and passwords, dashboard password, Telegram | When you save Settings |
| `storage` partition, ring `cfg` / `use` | Known devices, limits, flags, counters, the day of the last reset | Every minute if counters changed (CRC-checked snapshots, each into the next slot), soon after any change you make, and before every restart. Falls back to the NVS blobs `cfg3` / `use3` on a board without the partition, and reads them once after a move |
| NVS namespace `adblock` | Your hosts file, the ad-list switch | When you save it |
| NVS namespace `dnsup`, `radio` | DNS provider, transmit power | When you change them |
| `storage` partition, ring `hrs` | Usage by hour, hours each app was used | Every 10 minutes if changed, and before a restart |
| NVS namespace `apprules` | Your custom domain rules | When you add or remove one |
| NVS namespace `appctl` | Per-app block masks and daily limits | When you change one |
| NVS namespace `groups` | Device groups and membership | When you edit a group or assign a device |

## Partitions

`partitions.csv`: 64 KB NVS (settings), ONE 3.3 MB `factory` app slot at `0x20000`, a 512 KB `storage` partition for the counters and a 64 KB core-dump area. It ends exactly at 4 MB. There is no OTA slot, so an update is one firmware file flashed at `0x20000` (USB, or the browser flasher on the published page) and it never touches NVS or `storage`. The `storage` partition holds four snapshot rings and one log. A ring is a set of slots (`cfg` 8 x 4 KB, `use` 20 x 8 KB, `hrs` 6 x 12 KB, `plan` 6 x 8 KB): a save goes to the next slot, so the old snapshot stays valid until the new one verifies, and wear is spread over all slots. The log (48 sectors, 42 records of 96 bytes each) holds the 5-minute usage slices: records are appended, a full sector moves on to the next one, which is erased first, so the oldest 7 days or so are what is kept and each sector is erased only once per 3.5 hours.

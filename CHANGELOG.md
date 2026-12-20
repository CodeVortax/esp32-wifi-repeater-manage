# Changelog

Versions follow `FW_VERSION` in `include/config.h`. All releases are betas.

## 0.5.0-beta

### Changed
- **One firmware slot, no OTA, no SPIFFS.** `partitions.csv` is now `nvs` (unchanged, so settings survive), one 3.3 MB `factory` slot at `0x20000`, a 512 KB `storage` partition and the core dump. Updates are one file flashed at `0x20000`. WiFi update and boot roll-back are gone. See [Flashing](docs/guides/flashing.md) for moving an existing board without losing settings.
- **The dashboard is inside the firmware** (gzipped by `scripts/embed_ui.py`, about 20 KB instead of 67 KB over the air) and the browser caches it (`ETag`, revalidated each time). The repair page for missing files is gone because the files cannot be missing.
- **Usage counters live in the `storage` partition**: CRC-checked snapshots in wear-levelled rings, each save goes to the next slot, so a power cut mid-save keeps the previous one. Boards without the partition fall back to NVS; existing counters are read from NVS once. Host tests cut power at every byte of a save.
- Build uses `-O2`.
- Storage layout v2 (cfg, use, hrs, plan rings + the slice log). A board that already ran the first 0.5.0 build reads its counters from the old NVS copy once, then continues in the new layout.

### Added
- **Monthly cap enforcement**: an optional per-user share next to the total cap; Telegram warnings at 80% and 100%, and an optional cut-off at 100% (whitelisted devices exempt). See [Rules and alerts](docs/guides/rules.md).
- **Telegram alerts**: a new device joins, a daily limit reaches 80% / is used up, the upstream is back after an outage, the repeater restarted after a crash or power dip, cap warnings. Each kind can be switched off.
- **Internet-off hours** per device, with a separate weekend window (default Friday + Saturday). Midnight-crossing windows belong to the day they start.
- **DNS cache** in the proxy: 16 answers, TTLs counted down, only plain good answers, flushed when the DNS servers change. The System page shows the hit rate.
- **Restart log**: the last 10 restarts with reason and time, in the storage partition (it uses the last two spare sectors).
- **Browser flasher**: CI publishes a GitHub Pages page with an ESP Web Tools button that installs or updates the firmware without touching settings (enable Settings > Pages > Source: GitHub Actions once).
- **Wi-Fi channel check** (System page, advice only): scans on demand, scores channels 1-13 (a network also disturbs the 4 channels either side, strong ones count far more), leaves out your own router and AP, and says whether a clearly quieter one of 1 / 6 / 11 exists. It never changes the channel: a repeater has one radio, so its channel is its router's, and you change that on the router. A scan stalls clients for 2-3 seconds, so it only runs when you press the button. Power-save was already off and both radios already use 20 MHz.
- **Encrypted backup** (`.vortaxbak`): settings + monthly plan + 12 digests, AES-256-GCM with a PBKDF2-HMAC-SHA256 key, made on the board. Round trip, wrong password and tampering are tested on a PC, and `scripts/vortaxbak.py` opens the file with standard Python crypto. See [Backups](docs/guides/backup.md).
- **Telegram backup**: sends the encrypted file when a month closes, daily or weekly, or on `/backup` and a dashboard button. A failed send is retried after 5 minutes.
- **Monthly plan** (System page): plan name, monthly cap (default 150 GB), the day the cycle starts (1-28), automatic new cycle. Each finished day is added to the running cycle; when a cycle ends, a compact **digest** is kept for 12 months: every user's total and most used app, and the total against the cap. A board that was off on the reset day still starts the new cycle when it next runs. The cap is shown, not enforced; the daily quota still does the blocking.
- **Usage between two times** (System page): total data, average speed, a bar chart and a per-user table for any range, in 5-minute steps for about the last 7 days, with 1 h / 6 h / 12 h / 1 d / 2 d / 7 d presets, a user filter and CSV download. `GET /api/usage/range`. Slices live in a wear-levelled log in the storage partition; a power cut loses at most the slice being written.
- **Backup and restore** (System page): names, limits, speeds and the whitelist as a JSON file. Passwords and the Telegram token are never included.
- **Last restart reason** on the System page (power on, crash, watchdog, brownout, ...).
- `http://repeater.local` (mDNS).
- Rolling `latest` pre-release from master in CI.

- **Per-app rules**: from a device's Details, block an app or give it its own daily MB limit (up to 4 limits). Enforced in the packet hook; blocks always apply, limits are skipped for trusted devices.
- **Device groups**: save up to 8 groups with a daily limit and speed caps, assign devices, and edit a group to re-apply it to every member.
- **Pause internet** per device for a number of minutes (RAM only, a reboot clears it), **RSSI history** with a sparkline on the Users page, and a **local NTP server** so clients keep the right clock even while internet is off.
- **Time zone in Settings** (POSIX TZ), applied at once instead of being a compile-time constant.
- **Fuller backups**: the settings file and encrypted backup also carry time zone, alert mask, DNS provider, schedules, custom app rules, per-app rules and groups.

### Performance
- **Heap guard on the web server.** A burst of dashboard requests could exhaust the heap while ESPAsyncWebServer was building a response; `operator new` then failed and even the `bad_alloc` exception could not be allocated, so the chip aborted (backtrace decoded from `firmware.elf`). A middleware now closes new connections when free heap is below 20 KB (or the largest block below 12 KB) - closing allocates nothing - and the dashboard serializes its refresh rounds (`poke()` was checking a busy flag it never set), skipping the HTTP status fetch while the WebSocket is live. The pages declare an inline favicon, so browsers stop hammering `/favicon.ico`. Security headers moved to the HTML pages only, the DNS log snapshot in each status push is capped at the 15 rows the UI shows, and the DNS log / top-site / unknown-domain tables were trimmed (about 5.5 KB more heap).
- **Settings live in RAM after boot.** The WiFi names and passwords, dashboard password, Telegram values and transmit power are read from NVS once, so the 2-second dashboard push no longer touches flash.
- **The DNS proxy keeps one upstream socket** instead of opening and closing a UDP socket for every lookup, and drops late answers before sending a new query.
- **Custom app rules are matched in place** instead of being copied out of the rule table for every DNS question.
- **The packet hook reads the microsecond timer only when a speed cap is set.** With no cap there is no bucket to refill.
- `/api/my` builds the per-app table from one snapshot instead of two.
- WebSocket status pushes are skipped while any client still has a queued message. `availableForWriteAll()` only means "not full", so a slow phone could pile up 15 KB copies of the status and exhaust the heap.
- CI keeps `firmware.elf` next to the images, so a crash backtrace can be decoded with `llvm-symbolizer`.
- See [Performance](docs/architecture/performance.md) for the hot paths and what can be tuned.

### Fixed / hardened
- Telegram checks the server certificate (`TELEGRAM_VERIFY_TLS` in `config.h`) and long-polls instead of polling every 3 s.
- Packet counting checks the last device's slot first.
- A DNS query larger than 512 bytes (EDNS0, common on phones) was drained and ignored, which left the client waiting. It is forwarded now.
- **The firmware links again.** The static data had outgrown the ESP32's DRAM segment by 4,280 bytes, so CI could not build the image. The DNS cache (16 answers), the IP-to-app cache (128 sets) and the per-client top-sites table (8 rows) were trimmed to fit with headroom; the features behave the same.

## 0.4.0-beta

### Added
- **Ad, tracker and site blocking by DNS.** A built-in list of 6,572 names (Peter Lowe + AdAway, plus a few seen on real phones) costs only 18 KB of flash (hash set, Golomb-Rice coded, no RAM). Add your own with a **hosts file** (`0.0.0.0 example.com`, `||example.com^`, plain names, `@@example.com` to always allow) or the one-tap Block buttons. Blocked names get `0.0.0.0` straight from the repeater. The file is kept in NVS, so a dashboard update never deletes it. Regenerate the list with `python3 scripts/gen_blocklist.py`; CI checks that it is current.
- **DNS provider**: router (default), Cloudflare, Cloudflare Security / Family, Google, Quad9, AdGuard, AdGuard Family, OpenDNS FamilyShield, CleanBrowsing Family, or two custom addresses. If the first server is silent the second is used.
- **Usage by hour** for each user and for everybody, and **when each app was used** (hours in which it moved at least 64 KB). Saved every 10 minutes.
- **Most used sites** per user today (by lookups, grouped by site).
- **Internet off** for everybody, like unplugging the WAN (the dashboard and trusted devices keep working).
- **Memory and storage** on the System page: RAM, firmware slot, dashboard files, saved data.
- **WiFi range** settings: transmit power level, 20 MHz channels on both sides. Per-user signal strength on the Users page.

### Fail-safes
- A repair page (sign in + upload) is shown when the dashboard files are missing or damaged.
- Counter saves that fail (flash full or worn) are retried, counted and shown as a warning.
- Hosts file and uploads are checked against free space and memory before they are written; the old file stays if anything fails.
- If RAM stays critically low for a minute the repeater saves its counters and restarts.

### Fixed
- Traffic to addresses shared by thousands of sites (Cloudflare, Fastly) was credited to whichever app asked last, which inflated "AI assistants" and "Other music". Those addresses are no longer remembered, so that traffic shows as Other.
- Phone-maker, clock and connectivity-check names (Oppo/Realme, MediaTek, NTP, Android time) are recognised instead of landing in Other.

## 0.3.0-beta

### Added
- **Router-style dashboard with a login screen.** Sign in with the dashboard password (session cookie, 12 h, lock-out after 5 wrong tries per address). Pages: Overview, Users, Apps, Speed, Settings, System. Arabic / English, right-to-left.
- **Named users.** Every device is "User 1, 2, ..." in the order it first appeared. Rename it from the dashboard; the name is stored on the repeater, not in your browser.
- **Usage per app and category** (video, social, messaging, browsing, music, gaming, downloads, other), per user, from DNS names, CNAMEs, remembered IPs and Telegram's address ranges. Unknown domains are listed so you can teach the repeater (custom rules, kept in flash).
- **Speed limits**: for the whole network, a default per user, and per user (Mbps, separate down / up).
- **Update over WiFi** (System > Update) for the firmware and for the dashboard files, with automatic roll-back if the new firmware fails to start 3 times.
- Host-side unit tests (`make -C test`, with sanitizers) run in CI.

### Changed
- Counters are saved **every minute** (only when something changed), as atomic checksummed blobs, and once more before every restart.
- New partition table (`partitions.csv`): two 1.75 MB app slots, 320 KB SPIFFS. **The first install of this version needs a full flash at 0x0 and resets saved settings once.** Later versions can be installed from the dashboard.
- HTTP Basic auth was replaced by the login page and a session cookie.

### Known limits
- App recognition is DNS based. Phones with Private DNS / DoH and VPN users hide their lookups; that traffic is counted as "Other".
- The app table was assembled from public domain lists and is only partly verified on real traffic. Use Apps > "Domains I do not know yet" to fix gaps.

## 0.2.0-beta

### Fixed
- **Quota counting.** It now counts at the network-stack level, in both directions, per device. Before, it used the radio's promiscuous mode, which missed downloads and counted every other network on the channel.
- **Blocking kicked everyone.** A block now drops only that device's traffic and deauthenticates only that device.
- **Reboots wiped everything.** Devices, limits, whitelist, blocks and counters are now saved and restored. Flash writes were cut to once per 5 minutes.
- **Midnight reset** used a fixed UTC+2 and missed Egypt's daylight saving. It now uses a POSIX time zone, survives reboots, and no longer blocks the loop while the clock is unset.
- **The repeater never started** when the router took longer than 20 seconds. NAT now turns on whenever the station gets an address.
- **Slow browsing for everyone.** DNS and Telegram now run in their own tasks, and ping is asynchronous so it cannot stall the web server.
- **Data races.** All shared state is copied under a lock or read as snapshots.
- **Ping** accepted only IP addresses. It now resolves hostnames.
- **Saving the same settings rebooted the device.** It now reboots only when something changed.
- **README build instructions** pointed at a file that is never produced.

### Security
- Login (HTTP Basic) on the dashboard, API and WebSocket, and a warning until the default password is changed.
- Cross-site request protection on every POST.
- Domain names are rendered as text, which fixes a stored XSS from DNS names.
- Settings are validated, and a bad AP password falls back to the defaults.

### Added
- New dashboard: stat tiles, online state, usage bars, device names, dialogs instead of `prompt()`, light and dark themes, Arabic and English with right-to-left.
- System info in the dashboard (upstream signal, channel, uptime, memory).
- DHCP hands out the ESP32 as DNS so the domain log sees every lookup.
- Quota `0` means unlimited. `/whitelist`, `/unwhitelist` in Telegram.
- Recovery: hold BOOT for 5 seconds.
- `./build.sh merge` and `./build.sh bin` (copies to Downloads on Termux).
- Documentation in `docs/`, and an Arabic README.

### Changed
- **Build.** The merged image is now made by an explicit `webflash` target instead of a hidden post-action that started a second PlatformIO. Offsets and flash size are read from the partition table. The platform is pinned to pioarduino `55.03.311`. The unused NTPClient library and the custom sdkconfig were removed.
- **CI** runs on every push to `master` and on pull requests, not only on tags.
- Telegram polling every 3 seconds.
- Licence: AGPL-3.0-only.

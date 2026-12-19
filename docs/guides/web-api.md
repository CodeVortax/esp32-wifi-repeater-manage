# Web API

Sign in first: `POST /api/login` with `user` and `pass` returns a `sid` cookie (HttpOnly, SameSite=Strict, 12 h). Every other route answers 401 without it. After 5 wrong tries an address is locked for 60 s (429 with `retryIn`). Every **POST** must also carry the header `X-Requested-With` (any value), otherwise it is rejected with 403. The dashboard does both for you.

Form-encoded bodies, as `application/x-www-form-urlencoded`. A MAC may use `:` or `-` and any case.

| Method and path | Body | Answers |
|---|---|---|
| `POST /api/login` | `user`, `pass` | 200 and cookie / 401 / 429 |
| `POST /api/logout` | | 200 |
| `GET /api/status` | | `{sys, speed, devices[], dns[], groups[]}` |
| `GET /api/catalog` | | `{cats[], apps[[name, cat]]}` (ids are positions) |
| `GET /api/apps` | | KB today: `{total:[[app,kb]], devices:{mac:[[app,kb]]}}` |
| `POST /api/rename` | `mac`, `name` (max 32 bytes, empty = "User N") | 200 / 400 |
| `POST /api/speed` | `mac`, `down`, `up` (`default` or kbit/s, `0` = unlimited) | 200 / 400 / 404 |
| `POST /api/speedDefaults` | `gdown`, `gup`, `ddown`, `dup` (kbit/s, `0` = unlimited) | 200 / 400 |
| `GET /api/learn` | | `{rules[], unknown[]}` |
| `POST /api/rules/add` | `suffix` (e.g. `example.com`), `app` (id) | 200 / 400 |
| `POST /api/rules/del` | `suffix` | 200 / 404 |
| `POST /api/unknown/clear` | | 200 |
| `POST /api/reboot` | | 200 |
| `GET /api/adblock` | | `{enabled, names, userBlocks, userAllows, blockedTotal, fileBytes, maxBytes, nvsFree, recent[]}` |
| `POST /api/adblock/enable` | `on` (`1`/`0`) | 200 |
| `GET /api/hosts` | | the hosts file as text |
| `POST /api/hosts` | `text` (max 12288 bytes) | `{blocks, allows, ignored, full}` / 400 with the reason |
| `POST /api/hosts/rule` | `domain`, `mode` (`block`, `allow`, `remove`) | 200 / 400 |
| `GET /api/dns` | | `{preset, presets[], customA, customB, activeA, activeB}` |
| `POST /api/dns` | `preset` (index), `a`, `b` (for the last, custom preset) | 200 / 400 |
| `POST /api/internet` | `off` (`1`/`0`) | 200 |
| `GET /api/user?mac=` | MAC or `all` | `{hours[24][8] KB, apps[[id, hourMask]], top[[domain, lookups, app]]}` |
| `GET /api/sysinfo` | | RAM, firmware slot, storage partition, NVS figures |
| `GET /api/usage/range?from=<epoch s>&to=<epoch s>&user=<n\|all>` | | `{totalKB, avgMbps, series:{start,step,kb[]}, users:[{user,name,kb}], coverFrom, coverTo}`; 5-minute precision, about the last 7 days |
| `GET /api/plan` | | `{cfg, cycle:{since,usedKB,users[]}, digests[]}` (digests: newest first, up to 12 months) |
| `POST /api/plan` | `name`, `capGB`, `resetDay` (1-28), `auto` (0/1), `userCapGB`, `enforce` (0 show, 1 warn, 2 cut off) | 200 / 400 |
| `GET /api/alerts` / `POST /api/alerts` | `mask` (1 new device, 2 quota, 4 upstream, 8 restart, 16 monthly cap) | `{mask, telegram}` / 200 |
| `GET /api/schedules` | | `{weekend, devices:[{mac,user,name,wd:[start,end],we:[start,end]}]}` (minutes since midnight) |
| `POST /api/schedules` | `mac`, `wdS`, `wdE`, `weS`, `weE` | 200 / 400 / 409 |
| `POST /api/schedules/weekend` | `mask` (bit n = weekday n, 0 = Sunday) | 200 |
| `GET /api/restarts` | | `{boots, list:[{at, code, reason}]}` newest first |
| `GET /api/channels` | | Last channel scan: `{state, current, channels:[{ch,score,aps}], best, bestClear, move, networks, ageS}` |
| `POST /api/channels/scan` | | Start one scan (ignored while one runs or within 60 s of the last) |
| `POST /api/backup/export` | `password` (8-64 chars) | The encrypted `.vortaxbak` (base64 text): settings, per-app rules, groups, schedules, DNS provider, time zone, alert mask, monthly plan and digests. AES-256-GCM, key = PBKDF2-HMAC-SHA256 |
| `POST /api/backup/restore` | `password`, `data` = the file text | 200 `{ok, devices, plan}` / 403 wrong password or changed file / 400 |
| `GET /api/tgbackup` | | `{mode, passwordSet, lastSent, lastAttempt, note, queued}` |
| `POST /api/tgbackup` | `mode` 0 off, 1 when a month closes, 2 daily, 3 weekly; `password` (blank keeps the saved one) | 200 / 400 |
| `POST /api/tgbackup/send` | | Queue a backup now |
| `GET /api/export` | | Download devices, speed config, time zone, alerts, DNS, schedules, custom rules, per-app rules and groups as JSON (no passwords, no bot token) |
| `POST /api/import` | `data` = the exported JSON | 200 `{ok}` / 400 |
| `POST /api/radio` | `level` (0 = max power .. 3) | 200 / 400 |
| `POST /api/block` | `mac` | 200 / 404 |
| `POST /api/unblock` | `mac` | 200 / 404 |
| `POST /api/whitelist` | `mac`, `enabled` (`1` or `0`) | 200 / 404 |
| `POST /api/setLimit` | `mac`, `mb` (0-10000000, `0` = unlimited) | 200 / 400 / 404 |
| `POST /api/pause` | `mac`, `minutes` (0-1440, `0` = resume) | 200 / 400 / 404 |
| `GET /api/apprules?mac=` | | `{block:[appId], limits:[{app,mb}]}` / 404 |
| `POST /api/appblock` | `mac`, `app`, `on` (`1`/`0`) | 200 / 400 / 404 |
| `POST /api/applimit` | `mac`, `app`, `mb` (0-10000000, `0` = remove) | 200 / 400 / 404 |
| `POST /api/timezone` | `tz` (POSIX, e.g. `UTC0` or `EET-2EEST,M4.5.5/0,M10.5.4/24`) | 200 / 400 |
| `POST /api/groups/save` | `id` (0-7), `name` (1-23 chars), `limitMB`, `down`, `up` (kbit/s) | 200 / 400 |
| `POST /api/groups/assign` | `mac`, `group` (0-7 or `-1`/none) | 200 / 404 |
| `POST /api/groups/remove` | `id` | 200 / 404 |
| `POST /api/ping` | `host` (hostname or IP) | 202 and the state; 409 if busy or invalid |
| `GET /api/ping` | | `{"state":"idle\|running\|done\|error", ...}` |
| `GET /api/settings` | | current SSIDs, time zone and flags (never passwords) |
| `POST /api/settings` | any of `sta_ssid`, `sta_password`, `ap_ssid`, `ap_password`, `admin_password`, `tg_token`, `tg_chat_id` | 200 `saved, rebooting...` / `no changes`; 400 with the reason |
| `WS /ws` | | pushes the `/api/status` JSON every 2 s |

## Example

```bash
curl -c jar -H 'X-Requested-With: curl' -d user=admin -d pass=yourpassword http://192.168.4.1/api/login
curl -b jar -H 'X-Requested-With: curl' \
     -d 'mac=AA:BB:CC:DD:EE:FF' -d 'mb=2048' http://192.168.4.1/api/setLimit
```

## Status fields

`sys`: `version`, `uptime` (s), `heap`, `upstream`, `staSsid`, `apSsid`, `staIp`, `apIp`, `rssi`, `channel`, `counting` (are the counting hooks installed), `defaultPassword`, `telegram`, `time`, `tz`, `resetReason`.
`speed`: `globalDown`, `globalUp`, `defaultDown`, `defaultUp` (kbit/s, 0 = unlimited).
`devices[]`: `mac`, `name`, `userNo`, `ip`, `bytesToday`, `bytesAllTime`, `limitMB`, `down`, `up` (-1 = default), `blocked`, `whitelisted`, `online`, `rssi`, `pauseMin`, `group`, `rssiHist[]` (oldest first), `cats[]` (KB per category today).
`groups[]`: `id`, `name`, `limitMB`, `down`, `up`, `members`.
`dns[]`: `ip`, `who`, `domain`, `app`, `ageSec`, newest first.

# Performance notes

A classic ESP32 has two cores, about 320 KB of RAM and one radio shared by the AP and the
station. This page lists where the time goes, what the firmware does to keep the hot paths
short, and what you can tune.

## The hot paths

| Path | How often | What it costs |
|---|---|---|
| Packet counting hook (`quota_manager.cpp`) | every NAT-ed frame | MAC lookup, IP-to-app cache lookup, counters, a short spinlock |
| DNS proxy (`dns_monitor.cpp`) | every lookup | name parsing, ad-list search, cache lookup, one upstream round trip on a miss |
| Status push (`web_server.cpp`) | every 2 s, only with a WebSocket client | builds one JSON document, then sends it to every client |
| Counter save | once a minute, only when something changed | one CRC-checked snapshot into the next ring slot |

Everything else (policy checks every 20 s, the hourly picture every 10 minutes, the monthly
plan once a day) is far away from the packet path.

## What keeps the packet path short

- The device table is small and fixed (`MAX_TRACKED_DEVICES`, 16 by default). The last used
  slot is checked first, because frames arrive in runs from one phone.
- App attribution is a direct-mapped, two-way cache (128 sets) instead of a search: the DNS
  answer fills it, and a frame only hashes its remote address.
- The microsecond timer is read only when a speed cap is actually configured. With no cap,
  there are no token buckets to refill.
- Limits are token buckets. Over-rate frames are dropped instead of queued (there is no
  queue), and TCP backs off on the loss.
- Work outside the lock: the app lookup and the DNS-name matching happen before the device
  table is touched, and only the table update itself runs in the spinlock.

## What keeps DNS fast

- The DNS task is the only writer of its log and cache, so the cache needs no lock.
- Answers are cached (16 entries) with their TTLs counted down; a hit never leaves the chip.
- The upstream UDP socket is opened once and reused, instead of one socket per lookup.
- Query and reply buffers are 1232 bytes, the usual EDNS0 size, so modern clients' queries
  are not dropped.
- The built-in ad list is a Golomb-Rice coded hash set searched in place in flash: about
  2.8 bytes per name and no RAM copy.
- Custom app rules are matched in place instead of being copied out for every lookup.

## Settings and flash

- WiFi names, passwords, the dashboard password and the Telegram values are read from NVS
  once and kept in RAM. Saving Settings writes NVS and reboots; the transmit power level is
  cached the same way.
- Usage counters are written at most once a minute and only when they changed. The hourly
  picture is written every 10 minutes, the plan once a day, and the 5-minute slices as they
  close. Every write goes to the next slot of a wear-levelled ring, so a power cut cannot
  leave a half-written snapshot in use.

## The web side

- The dashboard pages are gzipped in the firmware and served from flash with an `ETag`, so a
  browser revalidates instead of downloading them again.
- The WebSocket status document is built once per push and shared by all clients; nothing is
  built when nobody is connected, and at most 4 clients are kept (each push is copied per client).
  A push is skipped unless every client's send queue is empty, so a slow phone cannot pile up
  copies of the status.
- Security headers are attached to the HTML pages only. Adding them to every API response costs
  a list node and two Strings per header, exactly when the heap is busy.
- A middleware closes new connections while free heap is under 20 KB (or the largest block
  under 12 KB), instead of letting `operator new` abort the chip. Closing allocates nothing.
- The dashboard never runs two refresh rounds at once: a tap during a refresh asks for one
  more round instead of starting a parallel one, and it skips the HTTP status fetch while the
  WebSocket is live. The pages also declare an inline favicon so browsers stop asking for one.
- Usage-range queries walk the slice log once and bucket on the fly (`history_logic.h`)
  instead of keeping the whole range in RAM.

## Measuring and tuning

- The **System** page shows free heap, the smallest free block, firmware and storage use, and
  the DNS cache hit rate.
- The serial log prints `[QUOTA] AP traffic hooks installed`, DNS and NAT messages, and save
  failures.
- A lower `MAX_TRACKED_DEVICES` means less RAM and a shorter table scan; more devices means
  more entries before the least recently seen one is recycled.
- Speed caps cost a little per frame (bucket math), so leave them at 0 if you do not need
  them.
- A channel scan pauses clients for 2-3 seconds. It only runs when you press the button.

## Known limits

At boot the repeater scans once (2-3 seconds) to start its AP on the same channel as your
router; connecting the station to another channel would move the AP and drop its clients.
This happens before the dashboard is reachable.

The radio is one half-duplex radio shared by both networks, so NAT throughput is a few
Mbit/s to roughly 20 Mbit/s on a classic ESP32. The DNS task handles one upstream query at a
time; a very slow resolver delays the next lookup, which is why the second server is only
tried after a timeout. TLS (Telegram) runs in its own task so it never blocks the rest.

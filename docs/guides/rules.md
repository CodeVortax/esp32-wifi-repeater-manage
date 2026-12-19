# Rules and alerts

Everything here is on the **System** page. The repeater needs its clock for the time-based ones (it sets itself from the internet a few seconds after boot).

## Monthly cap

In the **Monthly plan** card:
- **Monthly cap (GB)** for everybody together, and an optional **per-user share** (GB).
- **When a cap is reached**: *Only show it*, *Warn me on Telegram* (at 80% and at 100%, once per cycle), or *Warn and cut off* (at 100%).
- A cut-off device sees a notice on its usage page and gets internet back when the next cycle starts (or when you raise the cap or switch to "only show it"; the check runs every 20 seconds).
- Whitelisted devices are never cut off by the cap.

## Internet-off hours

Per device, a window for weekdays and one for weekends (default weekend: Friday and Saturday, changeable). Same time in both boxes means no limit. A window that crosses midnight belongs to the day it starts: Thursday 23:00 to 07:00 also covers Friday morning. A schedule applies to whitelisted devices too, because you set it on purpose.

## Pause, per-app limits and groups

- **Pause internet** (device Details) cuts one device off for 15, 30, 60 ... minutes. It is kept in RAM, so a reboot clears it, and it applies to trusted devices too.
- **Per-app rules** (device Details) block a single app or give it its own daily MB limit. Apps are recognised by DNS, so Private DNS / VPN traffic shows as Other. Blocks apply to everybody; limits skip trusted devices.
- **Device groups** (Users page) are profiles: saving a group copies its daily limit and speed caps to every member. Editing the group re-applies it; a device keeps its own values afterwards.

## Telegram alerts

Pick what to be told about: a new device joins, a daily limit reaches 80% or is used up, the upstream WiFi is back after an outage (it cannot message during the outage itself), the repeater restarted after a crash / watchdog / power dip, and monthly-cap warnings. Needs the Telegram bot from Settings.

## Recent restarts

The last 10 restarts and why (power on, reset button, dashboard restart, crash, watchdog, brownout), with the time once the clock is known. Repeated brownouts mean a weak power supply or cable.

## DNS cache

The repeater's DNS proxy keeps up to 16 recent good answers and serves repeats without asking upstream, with every TTL counted down so nothing outlives what the server said. Only plain answers are kept (no errors, no truncated or tiny-TTL answers, at most 10 minutes). Changing the DNS servers empties it. The System page shows how many answers it served.

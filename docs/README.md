# ESP32 WiFi Repeater documentation

Start here. Every page is a plain Markdown file, so you can read it on GitHub or in any editor.

**Languages:** English (this folder) · [العربية: README.ar.md](../README.ar.md)

## Architecture

| Page | What it covers |
|---|---|
| [Overview](architecture/overview.md) | Modules, tasks, storage and the order things start in |
| [Quota counting](architecture/quota.md) | How bytes are counted, how a device is blocked, how data survives a reboot |
| [Performance](architecture/performance.md) | The hot paths, what keeps them short, and what you can tune |

## Guides

| Page | What it covers |
|---|---|
| [Setup](guides/setup.md) | First run, passwords, Telegram, time zone |
| [Building](guides/building.md) | `build.sh`, the merged image, CI, Termux |
| [Flashing](guides/flashing.md) | USB, a PC, or from a phone |
| [Ad and site blocking](guides/blocking.md) | The built-in list, your hosts file and allow rules |
| [Rules and alerts](guides/rules.md) | Monthly cap, internet-off hours, Telegram alerts |
| [Backups](guides/backup.md) | Settings file, encrypted `.vortaxbak`, Telegram backup |
| [Web API](guides/web-api.md) | Every endpoint, with examples |
| [Troubleshooting](guides/troubleshooting.md) | What to check when something does not work |

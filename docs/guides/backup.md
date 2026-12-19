# Backups

Three ways to keep your setup safe (System page):

| Card | What it holds | Password |
|---|---|---|
| **Settings file** | Devices (names, limits, speeds, whitelist), speed config, time zone, alert mask, DNS provider, internet-off schedules, custom app rules, per-app blocks/limits and groups | none (plain JSON) |
| **Encrypted backup** | The same plus the monthly plan and its 12 past months | you type one each time |
| **Telegram backup** | The encrypted backup, sent to your chat | saved on the board |

The 5-minute usage history, the hosts file, passwords and the Telegram token are never in a backup.

## The `.vortaxbak` file

Base64 text of: `"VBAK1"`, version, iteration count (60,000), a random 16-byte salt, a random 12-byte IV, the length, the ciphertext and a 16-byte tag.
The key is PBKDF2-HMAC-SHA256 of your password; the cipher is AES-256-GCM and the header is authenticated, so a wrong password or any changed byte is refused instead of producing garbage.

It is encrypted on the board (mbedtls) because browsers only offer WebCrypto on https and the dashboard is plain http. Making the key takes a few seconds, during which the dashboard may pause.

Open one on a PC:

```bash
pip install cryptography
python3 scripts/vortaxbak.py repeater-backup.vortaxbak            # asks for the password, prints the settings JSON
python3 scripts/vortaxbak.py repeater-backup.vortaxbak --plan plan.bin
```

## Telegram

Choose when it is sent (when a month closes, every day, every week), type the backup password once and save. **Send a backup now** or `/backup` to the bot sends one at once. A failed send is retried after 5 minutes. The password is stored on the board like the WiFi password: it protects the file once it has left the board, not the chip itself.

## Restoring

Encrypted backup card: choose the file, type the password, **Restore from backup**. Devices are matched by MAC address. Groups are rebuilt and their members reassigned, and per-app rules are cleared before the file's rules are applied. The monthly plan comes back only when the file was made by the same firmware layout.

# Flashing

The flash has ONE firmware slot (`factory`, 3.3 MB at `0x20000`) and a `storage` partition for the usage data. There is no WiFi update and no second slot: you update by flashing one file over USB, and nothing else is touched.

| File (from the release / CI artifact) | Offset | Use |
|---|---|---|
| `...-first-flash-0x0.bin` | `0x0` | A brand-new board. Covers the whole flash, so it also **wipes the settings** |
| `...-firmware-0x20000.bin` | `0x20000` | **Every update.** Settings, counters and the storage partition stay |
| `...-bootloader-0x1000.bin` + `...-partitions-0x8000.bin` + the firmware | `0x1000`, `0x8000`, `0x20000` | Moving a board from the old two-slot layout **without losing its settings** |

## From the browser (one tap)

Once the repository's **Settings > Pages > Source** is set to **GitHub Actions**, every push to `master` publishes a flasher page: `https://<your-user>.github.io/esp32-wifi-repeater-manage/`. Plug the board into a computer, press **Install / update the firmware** and pick the port. The same button does a first install and every update, and writes only the bootloader, partition table and firmware, so settings and usage data stay. It also moves a board from the old two-slot layout.

## From Termux on Android (no root, no PC)

Android does not let Termux open the USB port directly. [ESP USB Bridge](https://github.com/CodeVortax/esp-usb-bridge) is a small app that shares the board's USB serial port with Termux as `rfc2217://127.0.0.1:2217`, so `esptool` works from the phone.

1. Install the app from the [latest release](https://github.com/CodeVortax/esp-usb-bridge/releases/latest), plug the board in with an OTG adapter and accept the USB prompt.
2. Install the `espb` helper in Termux:

   ```bash
   curl -fsSL https://raw.githubusercontent.com/CodeVortax/esp-usb-bridge/main/termux/install.sh | bash
   ```

3. Flash:

   ```bash
   espb start
   # new board (whole flash, wipes settings):
   espb flash /storage/emulated/0/Download/esp32-wifi-repeater-<ref>-first-flash-0x0.bin
   # every update (keeps settings and usage data):
   espb flash /storage/emulated/0/Download/esp32-wifi-repeater-<ref>-firmware-0x20000.bin --addr 0x20000
   ```

`espb flash` writes at `0x0` by default. Add `--baud 921600` for a faster flash, `--erase` to wipe first, or `--manual` if the automatic reset does not enter download mode (hold **BOOT**). Files in your phone's Downloads folder are at `/storage/emulated/0/Download/` (run `termux-setup-storage` once).

## Every update (one file)

```bash
pip install esptool
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash 0x20000 esp32-wifi-repeater-<ref>-firmware-0x20000.bin
```

From Chrome (ESP Web Tools / ESP Launchpad, also on Android with a USB-OTG cable): choose the file and write it at `0x20000`. If the upload does not start, hold **BOOT** while it says "Connecting...".

With PlatformIO: `./build.sh upload`, or `./build.sh update` to copy the file to your phone's Downloads (Termux).

## New board

```bash
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash 0x0 esp32-wifi-repeater-<ref>-first-flash-0x0.bin
```

## Moving a board from the old two-slot layout, keeping its settings

Do this once. The NVS partition keeps its place in the new table, so WiFi names, passwords and the dashboard password survive, and the counters are read from NVS on the first start and then moved to the storage partition.

```bash
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash \
  0x1000 esp32-wifi-repeater-<ref>-bootloader-0x1000.bin \
  0x8000 esp32-wifi-repeater-<ref>-partitions-0x8000.bin \
  0x20000 esp32-wifi-repeater-<ref>-firmware-0x20000.bin
```

## Check the download

```bash
sha256sum -c esp32-wifi-repeater-<ref>-firmware-0x20000.bin.sha256
```

## If a flash goes wrong

There is no automatic roll-back with a single slot. Flash the previous firmware file the same way; the settings and counters are still there. Keep the last good `...-firmware-0x20000.bin`.

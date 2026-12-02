#!/usr/bin/env bash
# ESP32 WiFi Repeater: build helper.
#
#   ./build.sh              compile only
#   ./build.sh merge        build -> dist/esp32dev-merged.bin (new board, flash at 0x0) + dist/esp32dev-firmware.bin (updates, 0x20000)
#   ./build.sh bin          same as merge, then copy the merged .bin to your phone's Downloads (Termux)
#   ./build.sh update       same as merge, then copy the update file (firmware at 0x20000) to your phone's Downloads (Termux)
#   ./build.sh upload       compile + flash over USB
#   ./build.sh monitor      serial monitor at 115200
#   ./build.sh clean        remove build output

set -euo pipefail
cd "$(dirname "$0")"

if command -v pio >/dev/null 2>&1; then
    PIO=(pio)
elif python3 -m platformio --version >/dev/null 2>&1; then
    PIO=(python3 -m platformio)
else
    echo "PlatformIO is not installed. Install it first:" >&2
    echo "  pip install -U platformio" >&2
    exit 1
fi

OUT="dist/esp32dev-merged.bin"

case "${1:-build}" in
  build)    "${PIO[@]}" run ;;
  merge)    "${PIO[@]}" run -t webflash ;;
  bin)
    "${PIO[@]}" run -t webflash
    # Termux: put the file where the phone's file manager / flasher app can see it.
    for dir in "$HOME/storage/downloads" "/sdcard/Download" "/storage/emulated/0/Download"; do
        if [ -d "$dir" ]; then
            cp "$OUT" "$dir/esp32-wifi-repeater.bin"
            echo "Copied to $dir/esp32-wifi-repeater.bin"
            exit 0
        fi
    done
    echo "No Downloads folder found. In Termux run 'termux-setup-storage' once, then retry." >&2
    echo "The file is still at: $OUT" >&2
    ;;
  update)
    "${PIO[@]}" run -t webflash
    for dir in "$HOME/storage/downloads" "/sdcard/Download" "/storage/emulated/0/Download"; do
        if [ -d "$dir" ]; then
            cp dist/esp32dev-firmware.bin "$dir/esp32-wifi-repeater-firmware-0x20000.bin"
            echo "Copied to $dir/esp32-wifi-repeater-firmware-0x20000.bin  (flash it at 0x20000)"
            exit 0
        fi
    done
    echo "No Downloads folder found. In Termux run 'termux-setup-storage' once, then retry." >&2
    echo "The files are still in: dist/" >&2
    ;;
  upload)   "${PIO[@]}" run -t upload ;;
  monitor)  "${PIO[@]}" device monitor -b 115200 ;;
  clean)    "${PIO[@]}" run -t clean; rm -rf dist ;;
  *)
    sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
    exit 1
    ;;
esac

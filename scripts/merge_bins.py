"""
Adds the `webflash` target:

    pio run -t webflash

Layout: ONE firmware slot (partitions.csv: nvs, factory, storage, coredump). The dashboard is
inside the firmware (scripts/embed_ui.py), so there is no web-UI image and no OTA slot.

Output in dist/:
    <env>-merged.bin        bootloader + partition table + firmware as ONE file, flash at 0x0
                            (brand new board; it also wipes the settings, because it covers all 4 MB)
    <env>-firmware.bin      the firmware only -> flash at 0x20000 for every later update;
                            settings, usage data and the storage partition are never touched
    <env>-bootloader.bin    with the firmware, these three keep the settings when moving a board
    <env>-partitions.bin    from the old dual-slot layout (see docs/guides/flashing.md)
Every offset and size comes from the board and from partitions.csv.
"""
import hashlib
import subprocess
import sys
from pathlib import Path

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

PROJECT_DIR = Path(env["PROJECT_DIR"])              # noqa: F821
BUILD_DIR = Path(env.subst("$BUILD_DIR"))           # noqa: F821
PIOENV = env["PIOENV"]                              # noqa: F821
DIST_DIR = PROJECT_DIR / "dist"


def parse_int(text: str) -> int:
    text = text.strip().upper()
    if text.startswith("0X"):
        return int(text, 16)
    mult = 1
    if text.endswith("K"):
        mult, text = 1024, text[:-1]
    elif text.endswith("M"):
        mult, text = 1024 * 1024, text[:-1]
    return int(text) * mult


def read_partitions(csv_path: Path) -> dict:
    """name -> (offset, size) from an ESP-IDF partition CSV."""
    parts, cursor = {}, 0x9000          # first partition starts after the partition table
    for raw in csv_path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        cols = [c.strip() for c in line.split(",")]
        if len(cols) < 5:
            continue
        name, offset, size = cols[0], cols[3], parse_int(cols[4])
        cursor = parse_int(offset) if offset else (cursor + 0xFFF) & ~0xFFF
        parts[name] = (cursor, size)
        cursor += size
    return parts


def find(name: str) -> Path:
    direct = BUILD_DIR / name
    if direct.exists():
        return direct
    for hit in BUILD_DIR.rglob(name):
        return hit
    raise SystemExit(f"[webflash] {name} not found in {BUILD_DIR} - did the build fail?")


def merge(*_args, **_kwargs):
    board = env.BoardConfig()                                   # noqa: F821
    chip = board.get("build.mcu", "esp32").lower()
    flash_size = board.get("upload.flash_size", "4MB")
    flash_mode = board.get("build.flash_mode", "dio")
    f_flash = str(board.get("build.f_flash", "40000000L")).rstrip("L")
    flash_freq = "80m" if f_flash.isdigit() and int(f_flash) >= 80_000_000 else "40m"

    csv_path = PROJECT_DIR / env.GetProjectOption("board_build.partitions")   # noqa: F821
    parts = read_partitions(csv_path)
    for needed in ("factory", "storage"):
        if needed not in parts:
            raise SystemExit(f"[webflash] partition '{needed}' missing in {csv_path.name}")
    app_offset, app_size = parts["factory"]

    # The 2nd-stage bootloader lives at 0x1000 on ESP32/ESP32-S2, 0x0 on newer chips.
    bootloader_offset = 0x1000 if chip in ("esp32", "esp32s2") else 0x2000 if chip == "esp32c5" else 0x0
    fw_path = find("firmware.bin")
    if fw_path.stat().st_size > app_size:
        raise SystemExit(f"[webflash] firmware ({fw_path.stat().st_size} B) is bigger than the factory partition ({app_size} B)")
    boot_path, part_path = find("bootloader.bin"), find("partitions.bin")
    pieces = [(bootloader_offset, boot_path), (0x8000, part_path), (app_offset, fw_path)]

    DIST_DIR.mkdir(parents=True, exist_ok=True)
    out = DIST_DIR / f"{PIOENV}-merged.bin"

    python = env.subst("$PYTHONEXE")                            # noqa: F821
    uploader = env.subst("$UPLOADER")                           # noqa: F821
    tool = [python, uploader] if uploader and Path(uploader).exists() else [python, "-m", "esptool"]

    cmd = tool + [
        "--chip", chip, "merge_bin",
        "--fill-flash-size", flash_size,
        "-o", str(out),
        "--flash_mode", flash_mode,
        "--flash_freq", flash_freq,
        "--flash_size", flash_size,
    ]
    for offset, path in pieces:
        cmd += [f"0x{offset:X}", str(path)]

    print("[webflash]", " ".join(cmd))
    subprocess.check_call(cmd)

    def publish(src: Path, name: str):
        dst = DIST_DIR / name
        dst.write_bytes(src.read_bytes())
        digest = hashlib.sha256(dst.read_bytes()).hexdigest()
        (DIST_DIR / f"{name}.sha256").write_text(f"{digest}  {name}\n")
        return dst

    publish(out, out.name)
    fw = publish(fw_path, f"{PIOENV}-firmware.bin")
    publish(boot_path, f"{PIOENV}-bootloader.bin")
    publish(part_path, f"{PIOENV}-partitions.bin")
    print(f"[webflash] OK -> {out}  ({out.stat().st_size} bytes), firmware {fw.stat().st_size} of {app_size} bytes")
    print(f"[webflash] new board:   esptool.py write_flash 0x0 {out.name}")
    print(f"[webflash] every update: esptool.py write_flash 0x{app_offset:X} {fw.name}")
    sys.stdout.flush()


env.AddCustomTarget(                                            # noqa: F821
    name="webflash",
    dependencies=["buildprog"],
    actions=[merge],
    title="WebFlash",
    description="Build the firmware (dashboard included) and write dist/<env>-merged.bin + the update files",
)

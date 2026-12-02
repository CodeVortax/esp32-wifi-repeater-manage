#!/usr/bin/env python3
"""
Open a .vortaxbak backup on a PC.

    pip install cryptography
    python3 scripts/vortaxbak.py backup.vortaxbak                 # asks for the password, prints the settings JSON
    python3 scripts/vortaxbak.py backup.vortaxbak -o settings.json
    python3 scripts/vortaxbak.py backup.vortaxbak --plan plan.bin  # also writes the raw monthly-plan state

Format: see src/backup_crypto.h  (PBKDF2-HMAC-SHA256 -> AES-256-GCM, base64 text).
"""
import argparse
import base64
import getpass
import hashlib
import struct
import sys

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

HDR = 42


def open_backup(text: str, password: str) -> bytes:
    raw = base64.b64decode(text.strip(), validate=True)
    if raw[:5] != b"VBAK1" or raw[5] != 1:
        raise ValueError("not a .vortaxbak file")
    iterations, = struct.unpack_from("<I", raw, 6)
    salt, iv = raw[10:26], raw[26:38]
    ct_len, = struct.unpack_from("<I", raw, 38)
    if HDR + ct_len + 16 != len(raw):
        raise ValueError("file is truncated or damaged")
    key = hashlib.pbkdf2_hmac("sha256", password.encode(), salt, iterations, 32)
    try:
        return AESGCM(key).decrypt(iv, raw[HDR:], raw[:HDR])       # ciphertext || tag, header as additional data
    except InvalidTag:
        raise ValueError("wrong password, or the file was changed") from None


def unpack(plain: bytes):
    if plain[:4] != b"VPL1":
        raise ValueError("unexpected content")
    jl, = struct.unpack_from("<I", plain, 4)
    js = plain[8:8 + jl]
    pl, = struct.unpack_from("<I", plain, 8 + jl)
    return js, plain[12 + jl:12 + jl + pl]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file")
    ap.add_argument("-o", "--out", help="write the settings JSON here instead of printing it")
    ap.add_argument("--plan", help="write the raw monthly-plan state here")
    ap.add_argument("-p", "--password", help="(avoid: ends up in your shell history) otherwise you are asked")
    a = ap.parse_args()
    pw = a.password or getpass.getpass("Backup password: ")
    try:
        js, plan = unpack(open_backup(open(a.file, encoding="ascii").read(), pw))
    except (ValueError, OSError) as e:
        sys.exit(f"error: {e}")
    if a.out:
        open(a.out, "wb").write(js)
    else:
        sys.stdout.write(js.decode("utf-8", "replace") + "\n")
    if a.plan:
        open(a.plan, "wb").write(plan)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""The first-flash step for the login budget: write the `first_boot` marker into a host
preference file before the program first runs.

Only a store that holds this marker, and no budget and no `store_mark`, reads as a new
device with a full bucket (components/visonic_core/vc_records.h, load_login_budget). The
firmware never writes the fresh value, so an erased store, or one that cannot be opened,
reads as an empty bucket.

    python3 -B tools/first_boot.py <ESPHOME_PREFDIR>/<node>.prefs

The file is ESPHome's host preference file: for each entry a 4-byte key (little endian),
one length byte and the bytes. Entries already there are kept; the marker is replaced.
The record is the core's: magic, version, length, payload, CRC-16 over the key and the rest.
On the ESP32 the same record goes into an NVS image flashed with the factory binary. That
image is designed and not built (docs/design/core-contracts.md section 9, item 10).
"""

from __future__ import annotations

import os
import struct
import sys

FIRST_BOOT_KEY = 0x56434F08     # store_key(RecordId::kFirstBoot)
FRESH = 0xF1                    # FirstBootRecord::kFresh
MAGIC, VERSION = 0xA7, 1


def crc16(data: bytes, crc: int = 0xFFFF) -> int:
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def record(key: int, payload: bytes) -> bytes:
    body = bytes([MAGIC, VERSION, len(payload)]) + payload
    crc = crc16(body, crc16(struct.pack("<I", key)))
    return body + struct.pack("<H", crc)


def read_entries(path: str) -> dict[int, bytes]:
    entries: dict[int, bytes] = {}
    if not os.path.exists(path):
        return entries
    raw = open(path, "rb").read()
    at = 0
    while at + 5 <= len(raw):
        key, size = struct.unpack_from("<IB", raw, at)
        entries[key] = raw[at + 5 : at + 5 + size]
        at += 5 + size
    return entries


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    path = sys.argv[1]
    entries = read_entries(path)
    entries[FIRST_BOOT_KEY] = record(FIRST_BOOT_KEY, bytes([FRESH]))
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as out:
        for key, data in entries.items():
            out.write(struct.pack("<IB", key, len(data)) + data)
    print(f"first_boot: marker written to {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

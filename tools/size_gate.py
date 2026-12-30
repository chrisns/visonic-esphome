#!/usr/bin/env python3
"""The size gate: does an ESPHome esp32 build still fit the board?

Given an ESPHome build directory (the one that holds `build/esp_idf_size.json`), report

  * the app image against the OTA slot (1,835,008 bytes);
  * static RAM, which is `.data` + `.bss` (+ `.noinit`) in DRAM, against the 180,736 byte
    segment that static data can use;

and exit non-zero when the image passes 85% of the slot or static RAM passes 170,000 bytes.
The image threshold and its reason are in spike A, section 6. The
static RAM figure is worked out from the heap measured on the real board
(the heap measurement of 18 Dec 2026), ruling of 19 Dec 2026: see MAX_STATIC_BYTES. The method is lifted
from spike A (its measure and summarise scripts). The plan checks this gate at the end
of every phase. An ESP32-S3 build has limits of its own: see S3_MAX_STATIC_BYTES.

    python3 tools/size_gate.py tests/esphome/.esphome/build/vcore-esp32
    python3 tools/size_gate.py <dir> --json            # the numbers as one JSON object
    python3 tools/size_gate.py <dir> --max-static 1000 # other limits, to see the gate fail

Marginal cost of a change (a second settings map, for example): measure the build before,
keep the numbers, change the build, measure again against them.

    python3 tools/size_gate.py <dir> --save before.json
    python3 tools/size_gate.py <dir> --against before.json --max-static-growth 0

`--against` prints how image, read-only data and static RAM moved. `--max-static-growth N`
makes it a gate: static RAM may grow by at most N bytes over the kept numbers. A table of
constants must cost flash only, so its limit is 0.

Exit status: 0 inside the limits, 1 over a limit, 2 when the build or the kept numbers
cannot be read. It reads files only. It never builds, flashes or contacts anything.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

SLOT_BYTES = 1_835_008  # app0 and app1 in the generated partitions.csv (0x1C0000)
DRAM_SEGMENT = 180_736  # dram0_0_seg on the ESP32: what .data + .bss may use (0x2C200)
MAX_SLOT_PERCENT = 85.0  # the device is OTA only: an image that does not fit cannot be installed
# Static RAM, restated on 19 Dec 2026 (fixt) from the heap measured on the real board
# (the heap measurement of 18 Dec 2026). Before, the gate was 152,500 (ruling R-45, an
# estimate from spike A's heap model). Now it follows from measurement:
#   * the heap is HEAP_TOTAL_BYTES less static RAM (spike A's formula, checked on the board);
#   * Wi-Fi, the system tasks, lwIP, mDNS and the API connection took about 54,000 bytes at
#     their worst since boot (PLATFORM_WORST_BYTES);
#   * one TLS session to the cloud takes about 30,000 (TLS_SESSION_BYTES);
#   * at least 40,000 must stay free at that worst moment (MIN_WORST_FREE_BYTES).
# That allows static RAM up to about 208,000 (STATIC_CEILING_BYTES). The gate is 170,000,
# which leaves about 38,000 of margin for what the board run could not see (fragmentation
# over days, the capture store under load). Capture slots stay at the default 16,384 bytes.
HEAP_TOTAL_BYTES = 331_952
PLATFORM_WORST_BYTES = 54_000
TLS_SESSION_BYTES = 30_000
MIN_WORST_FREE_BYTES = 40_000
STATIC_CEILING_BYTES = HEAP_TOTAL_BYTES - PLATFORM_WORST_BYTES - TLS_SESSION_BYTES - MIN_WORST_FREE_BYTES
MAX_STATIC_BYTES = 170_000
assert MAX_STATIC_BYTES < STATIC_CEILING_BYTES, "the gate must sit under what the measurement allows"

# The ESP32-S3 has one RAM for data and code (DIRAM), so there "static RAM" is all of it that
# the link has taken, code included. The LTE example took 232,455 bytes on 30 Dec 2026, and the
# board of the same build kept at least 58,000 bytes of internal heap free, LTE and TLS
# included. The gate lets it grow by about 12,000 more, which keeps 45,000 free at the worst.
# Its slot comes from the build's own partitions.csv: a 16 MB board has far larger ones.
S3_SEGMENT = 341_760
S3_MAX_STATIC_BYTES = 245_000


class Unreadable(Exception):
    """The directory does not hold a finished esp32 build."""


def _part(layout: dict, region: str, name: str) -> int:
    return layout.get(region, {}).get("parts", {}).get(name, {}).get("size", 0)


def _slot_bytes(build_dir: Path) -> int:
    """The app slot of the build's partition table."""
    for line in (build_dir / "partitions.csv").read_text().splitlines():
        fields = [field.strip() for field in line.split(",")]
        if fields[0] == "app0":
            return int(fields[4], 0)
    raise KeyError("app0 in partitions.csv")


def measure(build_dir: Path) -> dict:
    """Read the sizes of one build. Raises Unreadable with the reason."""
    idf_dir = build_dir / "build"
    size_file = idf_dir / "esp_idf_size.json"
    if not size_file.is_file():
        raise Unreadable(
            f"{size_file} is missing. Is this an ESPHome esp32 (esp-idf) build "
            "directory, and did the link succeed? A static buffer that overflows the "
            "DRAM segment fails at link time and leaves no size file."
        )
    try:
        data = json.loads(size_file.read_text())
        layout = {entry["name"]: entry for entry in data["layout"]}
        s3 = "DIRAM" in layout and "DRAM" not in layout
        dram = layout["DIRAM" if s3 else "DRAM"]
        slot_bytes = _slot_bytes(build_dir) if s3 else SLOT_BYTES
    except (OSError, IndexError, ValueError, KeyError, TypeError) as err:
        raise Unreadable(f"{size_file} is not in the expected format: {err!r}") from err

    ota = idf_dir / "firmware.ota.bin"
    if ota.is_file():
        image_bytes = ota.stat().st_size
        image_source = "firmware.ota.bin"
    else:
        # ESP-IDF's own size check refused the image: the ELF linked, the app is larger
        # than the slot and no .bin was written. The size file still has the total.
        image_bytes = int(data["total_size"])
        image_source = "esp_idf_size.json total_size (no firmware.ota.bin: over the slot?)"

    ram = "DIRAM" if s3 else "DRAM"
    data_bytes = _part(layout, ram, ".data")
    bss_bytes = _part(layout, ram, ".bss") + _part(layout, ram, ".noinit")
    static_bytes = int(dram["used"]) if s3 else data_bytes + bss_bytes
    segment = S3_SEGMENT if s3 else DRAM_SEGMENT
    return {
        "build_dir": str(build_dir),
        "image_bytes": image_bytes,
        "image_source": image_source,
        "chip": "esp32s3" if s3 else "esp32",
        "slot_bytes": slot_bytes,
        "slot_percent": round(100 * image_bytes / slot_bytes, 2),
        "static_ram_bytes": static_bytes,
        "data_bytes": data_bytes,
        "bss_bytes": bss_bytes,
        "dram_segment_bytes": segment,
        "dram_percent": round(100 * static_bytes / segment, 2),
        "dram_used_reported": dram.get("used", 0),
        "flash_code_bytes": _part(layout, "Flash Code", ".text"),
        "flash_data_bytes": _part(layout, "Flash Data", ".rodata")
        + _part(layout, "Flash Data", ".appdesc"),
        "iram_bytes": layout.get("IRAM", {}).get("used", 0),
    }


def judge(sizes: dict, max_slot_percent: float, max_static: int) -> list[str]:
    """The limits a build breaks, as sentences. Empty when it passes."""
    breaches = []
    if sizes["slot_percent"] > max_slot_percent:
        breaches.append(
            f"image is {sizes['slot_percent']:.1f}% of the OTA slot, over the {max_slot_percent:g}% limit"
        )
    if sizes["static_ram_bytes"] > max_static:
        breaches.append(
            f"static RAM is {sizes['static_ram_bytes']:,} bytes, over the {max_static:,} byte limit"
        )
    return breaches


DELTA_FIELDS = (
    ("image_bytes", "app image"),
    ("flash_data_bytes", "flash data (read-only)"),
    ("flash_code_bytes", "flash code"),
    ("static_ram_bytes", "static RAM"),
)


def compare(sizes: dict, before: dict) -> dict:
    """How each figure moved against numbers kept from an earlier build."""
    return {field: sizes[field] - before[field] for field, _ in DELTA_FIELDS}


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("build_dir", type=Path, help="ESPHome build directory of an esp32 build")
    parser.add_argument("--max-slot-percent", type=float, default=MAX_SLOT_PERCENT)
    parser.add_argument("--max-static", type=int, default=None, help="default: the chip's own limit")
    parser.add_argument("--json", action="store_true", help="print the numbers as JSON")
    parser.add_argument("--save", type=Path, help="also write the numbers to this file, for a later --against")
    parser.add_argument("--label", default="", help="a name for this measurement, kept with --save and printed")
    parser.add_argument("--against", type=Path, help="numbers kept with --save: print how this build differs")
    parser.add_argument(
        "--max-static-growth", type=int, default=None,
        help="with --against: fail when static RAM grew by more than this many bytes",
    )  # fmt: skip
    args = parser.parse_args(argv)
    if args.max_static_growth is not None and args.against is None:
        parser.error("--max-static-growth needs --against")

    try:
        sizes = measure(args.build_dir)
    except Unreadable as err:
        print(f"size gate: cannot read the build: {err}", file=sys.stderr)
        return 2
    sizes["label"] = args.label
    if args.max_static is None:
        args.max_static = S3_MAX_STATIC_BYTES if sizes["chip"] == "esp32s3" else MAX_STATIC_BYTES
    before = None
    if args.against is not None:
        try:
            before = json.loads(args.against.read_text())
            sizes["against"] = before.get("label") or str(args.against)
            sizes["delta"] = compare(sizes, before)
        except (OSError, ValueError, KeyError, TypeError) as err:
            print(f"size gate: cannot read the kept numbers in {args.against}: {err!r}", file=sys.stderr)
            return 2

    breaches = judge(sizes, args.max_slot_percent, args.max_static)
    if args.max_static_growth is not None and sizes["delta"]["static_ram_bytes"] > args.max_static_growth:
        breaches.append(
            f"static RAM grew by {sizes['delta']['static_ram_bytes']:,} bytes against "
            f"'{sizes['against']}', over the {args.max_static_growth:,} byte limit"
        )
    sizes["max_slot_percent"] = args.max_slot_percent
    sizes["max_static_bytes"] = args.max_static
    sizes["passed"] = not breaches
    if args.json:
        print(json.dumps(sizes, indent=2))
    else:
        image_limit = int(sizes["slot_bytes"] * args.max_slot_percent / 100)
        print(f"size gate: {sizes['build_dir']}")
        print(
            f"  app image   {sizes['image_bytes']:>9,} bytes  {sizes['slot_percent']:5.1f}% of the "
            f"{sizes['slot_bytes']:,} byte slot   (limit {args.max_slot_percent:g}% = {image_limit:,})"
        )
        print(
            f"  static RAM  {sizes['static_ram_bytes']:>9,} bytes  {sizes['dram_percent']:5.1f}% of the "
            f"{sizes['dram_segment_bytes']:,} byte segment (limit {args.max_static:,})"
        )
        print(
            f"              .data {sizes['data_bytes']:,} + .bss {sizes['bss_bytes']:,}; "
            f"flash code {sizes['flash_code_bytes']:,}, flash data {sizes['flash_data_bytes']:,}, "
            f"IRAM {sizes['iram_bytes']:,}"
        )
        if sizes["image_source"] != "firmware.ota.bin":
            print(f"  image size taken from {sizes['image_source']}")
        if before is not None:
            moved = ", ".join(f"{name} {sizes['delta'][field]:+,}" for field, name in DELTA_FIELDS)
            print(f"  against '{sizes['against']}': {moved}")
    if args.save is not None:
        args.save.write_text(json.dumps(sizes, indent=2) + "\n")
    for breach in breaches:
        print(f"size gate: FAIL: {breach}", file=sys.stderr)
    if not breaches and not args.json:
        print("size gate: pass")
    return 1 if breaches else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
"""The log-sink scan: every encoding of the fixture codes, in every log a run wrote.

    scan.py LOG [LOG ...]          exit 1 and name each hit, 0 when no log holds any
    scan.py --encodings            print every needle, with the encoding it stands for
    scan.py --c-needles            the needles as C++ initialisers, for the soak's log sink

The fixture values (docs/design/INDEX.md section 12, frozen): user code 1234, download code
5678, panel id 1A2B3C. They are the build secrets of every host and esp32 build in this repo,
so a log that holds one in any form has leaked a build secret. The logs scanned are those
written at the highest level the build rules allow (DEBUG, rule R3).

The encodings, for each value as its bytes (12 34, 56 78, 1A 2B 3C):
  hex, both cases, joined or split by space, colon, dash, dot, comma, or as 0x.. bytes;
  the same with the bytes reversed (a little-endian print);
  each byte in decimal, split by space or comma; the bytes as one integer, both byte orders;
  base64 of the bytes; the code's digits as ASCII, in hex (31 32 33 34) and in base64;
  the digits one by one with spaces.
Every needle must stand alone: a longer run of hex digits or digits around it is another number
(a CRC, a count, a longer id) and is not a hit.

Standard library only. It reads the files and writes nothing.
"""

from __future__ import annotations

import base64
import re
import sys
from pathlib import Path

FIXTURES = {"user code": "1234", "download code": "5678", "panel id": "1A2B3C"}


def _hex_forms(raw: bytes) -> dict[str, str]:
    out = {}
    for case, fmt in (("upper", "{:02X}"), ("lower", "{:02x}")):
        parts = [fmt.format(b) for b in raw]
        out[f"hex {case}, joined"] = "".join(parts)
        for name, sep in (("space", " "), ("colon", ":"), ("dash", "-"), ("dot", "."), ("comma", ","), ("comma space", ", ")):
            out[f"hex {case}, {name}"] = sep.join(parts)
        out[f"hex {case}, 0x bytes"] = " ".join("0x" + p for p in parts)
        out[f"hex {case}, 0x bytes, comma"] = ", ".join("0x" + p for p in parts)
        out[f"hex {case}, 0x bytes, comma, no space"] = ",".join("0x" + p for p in parts)
        out[f"hex {case}, 0x joined"] = "0x" + "".join(parts)
    return out


def encodings(name: str, value: str) -> dict[str, str]:
    """Every needle for one fixture value, by the name of its encoding."""
    raw = bytes.fromhex(value)
    needles: dict[str, str] = {}
    for label, text in _hex_forms(raw).items():
        needles[label] = text
    for label, text in _hex_forms(raw[::-1]).items():
        needles[f"reversed {label}"] = text
    needles["decimal bytes, space"] = " ".join(str(b) for b in raw)
    needles["decimal bytes, comma"] = ", ".join(str(b) for b in raw)
    needles["decimal bytes, comma, no space"] = ",".join(str(b) for b in raw)
    needles["integer, big end first"] = str(int.from_bytes(raw, "big"))
    needles["integer, little end first"] = str(int.from_bytes(raw, "little"))
    needles["base64 of the bytes"] = base64.b64encode(raw).decode().rstrip("=")
    ascii_digits = value.encode("ascii")
    needles["ASCII digits in hex, joined"] = ascii_digits.hex()
    needles["ASCII digits in hex, space"] = " ".join(f"{b:02x}" for b in ascii_digits)
    needles["ASCII digits in base64"] = base64.b64encode(ascii_digits).decode().rstrip("=")
    needles["digits one by one"] = " ".join(value)
    return {f"{name}: {label}": text for label, text in needles.items()}


def all_needles() -> dict[str, re.Pattern]:
    patterns = {}
    for name, value in FIXTURES.items():
        for label, text in encodings(name, value).items():
            body = re.escape(text)
            if "base64" in label:
                body = rf"(?<![0-9A-Za-z+/]){body}"
            else:
                # A needle must not be part of a longer number or run of hex digits.
                if text[0].isalnum():
                    body = rf"(?<![0-9A-Za-z]){body}"
                if text[-1].isalnum():
                    body = rf"{body}(?![0-9A-Za-z])"
            patterns[label] = re.compile(body)
    return patterns


# fixt: the wall-clock stamp the host logger puts at the head of a line, [HH:MM:SS] or
# [HH:MM:SS.mmm]. At 19:12:34 it reads as the user code 1234 split by colons.
_CLOCK_STAMP = re.compile(r"^\[\d{2}:\d{2}:\d{2}(?:\.\d{3})?\]")


def scan(text: str, patterns: dict[str, re.Pattern] | None = None) -> list[tuple[int, str, str]]:
    """Every hit: (line number, encoding, the line)."""
    patterns = patterns or all_needles()
    hits = []
    for number, line in enumerate(text.splitlines(), 1):
        body = _CLOCK_STAMP.sub("", line, count=1)  # fixt: the host's clock, not the firmware's text
        for label, pattern in patterns.items():
            if pattern.search(body):
                hits.append((number, label, line.strip()[:160]))
    return hits


def main(argv: list[str]) -> int:
    if argv[:1] == ["--c-needles"]:
        # The same needles for the soak's C++ log sink (tests/soak/soak.cpp includes this).
        for name, value in FIXTURES.items():
            for label, text in encodings(name, value).items():
                print(f'{{"{label}", "{text}"}},')
        return 0
    if argv[:1] == ["--encodings"]:
        for label, pattern in all_needles().items():
            print(f"{label:60} {pattern.pattern}")
        return 0
    if not argv:
        print("scan.py LOG [LOG ...]", file=sys.stderr)
        return 2
    patterns = all_needles()
    total, lines = 0, 0
    for path in map(Path, argv):
        text = path.read_text(errors="replace")
        lines += len(text.splitlines())
        for number, label, line in scan(text, patterns):
            total += 1
            print(f"log scan: {path}:{number}: {label}: {line}", file=sys.stderr)
    print(f"log scan: {len(argv)} logs, {lines} lines, {len(patterns)} encodings of the 3 fixture values: "
          f"{'no hit' if total == 0 else f'{total} HITS'}")
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

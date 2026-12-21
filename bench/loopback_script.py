#!/usr/bin/env python3
"""The loopback test script: what the test transmitter sends, and what the tap must see.

The loopback firmware build drives two spare pins as serial transmitters. With two jumper
wires from those pins to the tap inputs, the tap records its own test traffic. This file is
the single source of that traffic:

* ``python3 loopback_script.py --write-header`` writes the C++ table the firmware sends from
  (bench/firmware/components/vtap/vtap_loopback_script.h);
* decode.py reads the same steps to check a loopback capture frame by frame.

Every frame here is made up. The two-byte fields that hold a code on a real link are AA AA
and BB BB. Wire A plays the module-to-panel wire and wire B the panel-to-module wire.

Standard library only.
"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import visonic_frames as vf  # noqa: E402
from vtap_format import crc16  # noqa: E402

A, B, BOTH = 0, 1, 2
LEAD_MS = 500     # quiet time after the cycle marker, before the first step
PAUSE_MS = 1500   # quiet time at the end of a cycle

HEADER_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "firmware", "components", "vtap",
                           "vtap_loopback_script.h")


def _image_payload(seed: int, length: int) -> bytes:
    """Bytes that look like picture data and are full of 0D, 0A, A5 and 5A on purpose."""
    out = bytearray()
    x = seed & 0xFF
    for i in range(length):
        x = (x * 73 + 41 + i) & 0xFF
        out.append(x)
    for pos, value in ((3, 0x0A), (4, 0x0D), (17, 0xA5), (18, 0x5A), (40, 0x0D), (41, 0x0A), (77, 0x0A)):
        if pos < length:
            out[pos] = value
    return bytes(out)


def build_steps() -> list:
    """Returns the steps of one cycle: dicts with wire, baud, gap_ms, a (bytes) and b (bytes)."""
    steps = []

    def one(wire, baud, frames, gap_ms):
        data = b"".join(frames)
        steps.append({"wire": wire, "baud": baud, "gap_ms": gap_ms, "a": data if wire == A else b"",
                      "b": data if wire == B else b"", "frames_a": list(frames) if wire == A else [],
                      "frames_b": list(frames) if wire == B else []})

    def both(baud, frame_a, frame_b, gap_ms):
        assert len(frame_a) == len(frame_b)
        steps.append({"wire": BOTH, "baud": baud, "gap_ms": gap_ms, "a": frame_a, "b": frame_b,
                      "frames_a": [frame_a], "frames_b": [frame_b]})

    enrol = vf.build(0xAB, bytes.fromhex("0a0000aaaa0000000000"))
    enrol_reply = vf.build(0xAB, bytes.fromhex("0a000100000000000000"), plus_one=True)
    set_baud = vf.build_b0(0x00, 0x41, bytes.fromhex("aaaa01ff280c050100bbbb0005"))
    status_req = vf.build(0xA2, bytes.fromhex("00003f00000000000000"))
    status = [vf.build(0xA5, bytes([0x00, sub]) + bytes([0x10 + sub, 0, 0, 0, 0, 0, 0, 0]), plus_one=(sub == 4))
              for sub in (2, 4, 6)]
    restore = vf.build(0xAB, bytes.fromhex("06000000000000000000"))
    alive = vf.build(0xAB, bytes.fromhex("03000000000000000000"))
    panel_status = vf.build(0xA7, bytes.fromhex("01000051000000000000"), plus_one=True)

    # 1. Both wires at 9600, as after a panel power-on.
    one(A, 9600, [enrol], 40)
    one(B, 9600, [vf.ACK_PL], 30)
    one(B, 9600, [enrol_reply], 30)
    one(A, 9600, [vf.ACK], 60)
    # 2. The move to 38400: command and acknowledgement at 9600, a pause, then the new rate.
    one(A, 9600, [set_baud], 30)
    one(B, 9600, [vf.ACK_PL], 300)
    one(A, 38400, [status_req], 20)
    one(B, 38400, [vf.ACK_PL_PLUS1], 10)
    one(B, 38400, status, 30)
    one(A, 38400, [vf.ACK_PL], 50)
    # 3. One wire hopping between the rates, as a master does when it probes for the panel.
    one(A, 9600, [restore], 100)
    one(A, 38400, [restore], 100)
    one(A, 9600, [alive], 100)
    one(A, 38400, [alive], 100)
    # 4. A picture: header, 48 data frames close together (about 8 kB, 2.5 s of almost
    #    unbroken traffic at 38400 baud), then the two acknowledgements. This is the part that
    #    shows whether the USB port keeps up with a busy line. The capture id is 0A, which a
    #    "cut at the first 0A" reader breaks on.
    chunks = [_image_payload(i, 0xB0) for i in range(48)]
    image = b"".join(chunks)
    crc_lo, crc_hi = vf.f4_crc(image)
    header = bytes([0x00, 0x07, 0x0A, 0x01, 0x00, 0x00, 0x00, 0x01, len(image) & 0xFF, len(image) >> 8, 0x01,
                    crc_lo, crc_hi])
    one(B, 38400, [vf.build_f4(0x03, 0x00, 0x00, header)], 3)
    for i, chunk in enumerate(chunks):
        one(B, 38400, [vf.build_f4(0x05, 0x00, (0x10 * (i + 1)) & 0xFF, chunk)], 3)
    one(A, 38400, [vf.build_f4(0x07, 0x00, 0x01, bytes([0x07, 0x0A, 0x01, 0x00]))], 20)
    one(B, 38400, [vf.ACK_PL], 20)
    one(A, 38400, [vf.build_f4(0x10, 0x00, 0x01, bytes([0x00, 0x07, 0x0A, 0x01]))], 20)
    one(B, 38400, [vf.build_f4(0x01, 0x00, 0x00, b"")], 50)
    # 5. Both wires sending at the same moment.
    both(38400, status_req, status[0], 50)
    both(9600, alive, panel_status, 100)
    return steps


def script_id(steps=None) -> int:
    steps = steps or build_steps()
    blob = bytearray()
    for s in steps:
        blob += bytes([s["wire"]]) + s["baud"].to_bytes(4, "little") + s["gap_ms"].to_bytes(2, "little")
        blob += s["a"] + b"|" + s["b"] + b"|"
    return crc16(blob) | (len(steps) << 16)


def expected_frames(steps=None) -> dict:
    """Per wire, the frames of one cycle in order: {"A": [(step, baud, bytes), ...], "B": [...]}."""
    steps = steps or build_steps()
    out = {"A": [], "B": []}
    for i, s in enumerate(steps):
        for frame in s["frames_a"]:
            out["A"].append((i, s["baud"], frame))
        for frame in s["frames_b"]:
            out["B"].append((i, s["baud"], frame))
    return out


def cycle_seconds(steps=None) -> float:
    steps = steps or build_steps()
    total = (LEAD_MS + PAUSE_MS) / 1000.0
    for s in steps:
        total += s["gap_ms"] / 1000.0 + max(len(s["a"]), len(s["b"])) * 10.0 / s["baud"]
    return total


def render_header() -> str:
    steps = build_steps()
    data = bytearray()
    rows = []
    for s in steps:
        length = max(len(s["a"]), len(s["b"]))
        if s["wire"] == BOTH:
            off_a = len(data)
            data += s["a"]
            off_b = len(data)
            data += s["b"]
        else:
            off_a = off_b = len(data)
            data += s["a"] or s["b"]
        rows.append("    {%d, %d, %d, %d, %d, %d}," % (s["wire"], s["baud"], s["gap_ms"], length, off_a, off_b))
    lines = [
        "// Generated by bench/loopback_script.py --write-header. Do not edit by hand.",
        "// Made-up test traffic for the loopback check. It is compiled only into the loopback build.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "",
        "struct LoopStep {",
        "  uint8_t wire;  // 0 = test pin A, 1 = test pin B, 2 = both at once",
        "  uint32_t baud;",
        "  uint16_t gap_ms;  // quiet time after the step",
        "  uint16_t len;",
        "  uint16_t offset_a;",
        "  uint16_t offset_b;",
        "};",
        "",
        "static const uint32_t VTAP_LOOP_SCRIPT_ID = 0x%08Xu;" % script_id(steps),
        "static const uint32_t VTAP_LOOP_STEP_COUNT = %d;" % len(steps),
        "static const uint32_t VTAP_LOOP_LEAD_MS = %d;" % LEAD_MS,
        "static const uint32_t VTAP_LOOP_PAUSE_MS = %d;" % PAUSE_MS,
        "",
        "static const LoopStep VTAP_LOOP_STEPS[] = {",
    ]
    lines += rows
    lines += ["};", "", "static const uint8_t VTAP_LOOP_DATA[] = {"]
    for i in range(0, len(data), 16):
        lines.append("    " + " ".join("0x%02x," % b for b in data[i : i + 16]))
    lines += ["};", ""]
    return "\n".join(lines)


def main(argv) -> int:
    if "--write-header" in argv:
        with open(HEADER_PATH, "w") as handle:
            handle.write(render_header())
        print("wrote", HEADER_PATH)
        return 0
    steps = build_steps()
    print("script id 0x%08X, %d steps, one cycle takes %.1f s" % (script_id(steps), len(steps), cycle_seconds(steps)))
    for i, s in enumerate(steps):
        wire = ("A", "B", "A+B")[s["wire"]]
        print("%2d  %-3s %6d baud  %3d bytes  then %3d ms quiet" % (i, wire, s["baud"], max(len(s["a"]), len(s["b"])), s["gap_ms"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

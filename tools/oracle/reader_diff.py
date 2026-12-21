#!/usr/bin/env python3
"""The three-way differential of the UART frame readers (ruling R-33, evidence point 1).

The reference has three frame readers and they do not accept the same input
(ruling R-33):

  pyvisonic   ProtocolBase._handle_received_byte of the pinned 4.1.6, the reader of the master
              that runs live today
  uplink      pl31.codec.PanelFrameReassembler, whose outputs are the `codec_panel_reader` vectors
  config      panel_config.frames.FrameReader, whose outputs are the `frm_reader` vectors

This feeds the chunk lists of both vector files through pyvisonic's reader and compares what
it frames with what the vector says the other reader framed. Each frame that only one side
framed is put in a class: who framed it, its type, its checksum form, and whether it carries
the 43 terminal. The table of classes is the size of the question R-33 asks, and each class
has a ruling there.

    python3 -B tools/oracle/reader_diff.py            print the table
    python3 -B tools/oracle/reader_diff.py --write    write tests/scenarios/parity/reader_diff.jsonl

The committed table holds counts, vector ids and frame types only: no frame bytes. The check
in tools/oracle/tests/test_reader_diff.py regenerates it and compares.

pyvisonic's reader is driven as it runs: byte by byte, with the 2 s partial-frame rule of
data_received applied from the chunk times where the vector has them. What it does with each
frame is recorded where it does it: a frame it decodes, a frame it acknowledges although the
checksum failed, a frame of a type it does not know that it acknowledges unread.
"""

from __future__ import annotations

import json
import os
import sys
from collections import Counter, defaultdict
from typing import Any

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
PINNED_SRC = os.path.join(ROOT, "third_party", "pyvisonic-4.1.6", "src")
VECTORS = os.path.join(ROOT, "tests", "vectors")
OUT = os.path.join(ROOT, "tests", "scenarios", "parity", "reader_diff.jsonl")

sys.dont_write_bytecode = True
os.environ.pop("HA_DEBUG_NO_OBFUSCATION", None)
sys.path.insert(0, os.path.join(HERE, "stubs"))     # the virtual `serialx` that pyvisonic imports
sys.path.insert(0, PINNED_SRC)

import logging  # noqa: E402

logging.disable(logging.CRITICAL)  # pyvisonic logs every damaged frame as a warning

from pyvisonic import py_visonic_protocol_base as _base  # noqa: E402
from pyvisonic.py_types_receiving import pmReceiveMsg  # noqa: E402

FAMILIES = (("codec_panel_reader", "uplink"), ("frm_reader", "config"))


class _Recovery:
    """Stands in for pyvisonic's recovery observer, the first thing a decoded frame meets."""

    def __init__(self, reader: "PyvisonicReader") -> None:
        self.reader = reader

    def observe(self, packet: bytearray, _now: float, _eligible: bool) -> None:
        self.reader.frames.append(bytes(packet))
        # Stop the decode here: only the frame and its acknowledgement are wanted.
        self.reader.p.suspend_all_operations = True


class _Loop:
    @staticmethod
    def time() -> float:
        return 0.0


def _protocol_class() -> type:
    stubs = {name: (lambda *a, **k: None) for name in getattr(_base.ProtocolBase, "__abstractmethods__", ())}
    return type("ReaderOnly", (_base.ProtocolBase,), stubs)


class PyvisonicReader:
    """pyvisonic's receive path with nothing behind it."""

    def __init__(self) -> None:
        p = object.__new__(_protocol_class())
        p.suspend_all_operations = False
        p.pm_download_mode = False
        p.panel_mode = None
        p._crc_error_count = 0
        p._first_crc_error_time = _base.get_utc_time()
        p.pm_expected_response = set()
        p.loop = _Loop()
        p._recovery = _Recovery(self)
        p._recovery_eligible = lambda: False
        p._report_problem = lambda *a, **k: None
        p.add_message_to_send_queue = self._ack
        p._reset_message_data()
        self.p = p
        self.frames: list[bytes] = []          # frames it decoded
        self.acked_bad: list[bytes] = []       # known type, its length, checksum failed: acknowledged anyway
        self.acked_unknown: list[bytes] = []   # a type it does not know, checksum good: acknowledged unread
        self._last_ms: int | None = None
        self.exceptions = 0                    # chunks whose rest pyvisonic lost to an exception of its own

    def _ack(self, message: Any = None, priority: Any = None, options: Any = None, response: Any = None) -> None:
        data = bytes(self.p.receive_data)
        if self.frames and self.frames[-1] == data:
            return  # the acknowledgement of a frame it decoded
        known = len(data) > 1 and data[1] in pmReceiveMsg
        (self.acked_bad if known else self.acked_unknown).append(data)

    def feed(self, chunk: bytes, t_ms: int | None) -> None:
        if t_ms is not None:
            if self._last_ms is not None and t_ms - self._last_ms >= 2000 and len(self.p.receive_data) > 0:
                self.p._reset_message_data()  # data_received: the 2 s partial-frame rule
            self._last_ms = t_ms
        try:
            for byte in chunk:
                self.p.suspend_all_operations = False
                self.p._handle_received_byte(byte)
        except Exception:  # noqa: BLE001
            # data_received catches it, logs it and drops the rest of the chunk. The partial
            # frame stays in the buffer.
            self.exceptions += 1
        self.p.suspend_all_operations = False


def _hexes(text: str) -> list[str]:
    return [h for h in text.split(",")] if text else []


def checksum_form(frame: bytes) -> str:
    """Which checksum form the frame carries, of the forms pyvisonic knows (py_checksum.py:23-66)."""
    if len(frame) < 4:
        return "short"
    body, cs = frame[1:-2], frame[-2]
    total = sum(body)
    std = 0xFF - (total % 0xFF)
    std = 0 if std == 0xFF else std
    alt = 256 - (total % 255)
    alt = 1 if alt == 256 else alt
    if cs == std:
        return "standard"
    if cs == alt or cs == (std + 1) & 0xFF:
        return "plus_one"
    if cs == (std - 1) & 0xFF:
        return "minus_one"
    return "other"


def frame_class(frame: bytes) -> str:
    kind = frame[1] if len(frame) > 1 else -1
    known = kind in pmReceiveMsg
    terminal = len(frame) >= 3 and frame[-3] == 0x43
    return (f"type={kind:02x} {'known' if known else 'unknown'} form={checksum_form(frame)} "
            f"t43={'yes' if terminal else 'no'} f4={'yes' if kind == 0xF4 else 'no'}")


def run() -> dict[str, Any]:
    classes: dict[tuple[str, str], dict[str, Any]] = {}
    totals: Counter[str] = Counter()
    acks: Counter[str] = Counter()
    for family, other in FAMILIES:
        path = os.path.join(VECTORS, f"{family}.jsonl")
        with open(path, encoding="utf-8") as f:
            vectors = [json.loads(line) for line in f][1:]
        for v in vectors:
            if "chunks" not in v:
                continue
            totals[f"{other}.vectors"] += 1
            reader = PyvisonicReader()
            times = [int(t) for t in v["t_ms"].split(",")] if v.get("t_ms") else []
            for n, chunk in enumerate(_hexes(v["chunks"])):
                if chunk == "R":
                    reader.p._reset_message_data()  # the item R is a reset of the reader, as at a reconnect
                    continue
                reader.feed(bytes.fromhex(chunk), times[n] if n < len(times) else None)
            mine = Counter(f.hex() for f in reader.frames)
            theirs = Counter(_hexes(v.get("x_frames", "")))
            acks["acked_bad"] += len(reader.acked_bad)
            acks["acked_unknown"] += len(reader.acked_unknown)
            acks["chunks_lost_to_an_exception"] += reader.exceptions
            if mine == theirs:
                totals[f"{other}.agree"] += 1
                continue
            totals[f"{other}.differ"] += 1
            for side, extra in (("pyvisonic_only", mine - theirs), (f"{other}_only", theirs - mine)):
                for frame_hex, count in extra.items():
                    key = (side, frame_class(bytes.fromhex(frame_hex)))
                    entry = classes.setdefault(key, {"frames": 0, "vectors": set()})
                    entry["frames"] += count
                    entry["vectors"].add(v["id"])
    rows = []
    for (side, cls), entry in sorted(classes.items()):
        ids = sorted(entry["vectors"])
        rows.append({"side": side, "class": cls, "frames": entry["frames"], "vectors": len(ids), "examples": " ".join(ids[:3])})
    return {"totals": dict(sorted(totals.items())), "acks": dict(sorted(acks.items())), "rows": rows}


def lines(result: dict[str, Any]) -> list[str]:
    head = {"schema": 1, "kind": "reader_diff", "ruling": "R-33", "rows": len(result["rows"]), **result["totals"], **result["acks"]}
    return [json.dumps(head, separators=(",", ":"))] + [json.dumps(r, separators=(",", ":")) for r in result["rows"]]


def main() -> int:
    result = run()
    text = "\n".join(lines(result)) + "\n"
    if "--write" in sys.argv:
        with open(OUT, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print(f"reader_diff: {len(result['rows'])} classes written to {OUT}")
    else:
        sys.stdout.write(text)
    by_side: dict[str, int] = defaultdict(int)
    for r in result["rows"]:
        by_side[r["side"]] += r["frames"]
    print(f"reader_diff: {result['totals']} {result['acks']} frames by side {dict(by_side)}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

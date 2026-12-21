#!/usr/bin/env python3
"""The differential of the codecs against the Python reference, and the fuzz seeds.

    differential.py seed OUT_DIR
        Write the seed corpus of every fuzz target, from the committed vectors, one file per
        input under OUT_DIR/<target>/.

    differential.py diff REPLAY DIR...
        Every file under each DIR/<mode>/ (mode: classify, uplink, line, cloud) is fed to the
        C++ codecs (the REPLAY binary, tests/fuzz/replay.cpp) and to the reference, and the two
        answers are compared. Any disagreement fails the run.

The reference, read only, no bytecode written:
    classify  pl31.arbiter.classify_cloud_payload and is_single_frame (the integration)
    uplink    pl31.codec.PanelFrameReassembler (the integration)
    cloud     pl31.codec.Pl31Reassembler (the integration)
    line      pyvisonic 4.1.6's own byte reader (third_party), driven headless as the master
              that runs live drives it, with the two additions of ruling R-33 put into its
              receive table: F4 07 and F4 10 as 13 byte frames with a CRC, and an F4 sub-type
              it does not know read to its first 0A and dropped. Nothing else is changed.

A corpus file means the same to both sides: tests/fuzz/fuzz_input.h says how bytes become
chunks, waits and resets. Written fresh for this repo.
"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parents[2]
VECTORS = REPO / "tests" / "vectors"
CLOUD_MAX = 4096
MODES = ("classify", "uplink", "line", "cloud")


# ---------------------------------------------------------------------------- the input rule

def chunks_of(data: bytes):
    """(reset, wait_ms, chunk) in feed order (tests/fuzz/fuzz_input.h)."""
    pos = 0
    while pos < len(data):
        c = data[pos]
        pos += 1
        if c == 0xFF:
            yield True, 0, b""
            continue
        n = min((c & 0x3F) + 1, len(data) - pos)
        yield False, (c >> 6) * 1000, data[pos:pos + n]
        pos += n


def encode(chunk_list: list, times: list[int] | None) -> bytes:
    """Chunk lists of the vectors (an item R is a reset) in the input rule."""
    out = bytearray()
    last = times[0] if times else 0
    for n, item in enumerate(chunk_list):
        if item == "R":
            out.append(0xFF)
            continue
        data = bytes.fromhex(item)
        wait = 0
        if times:
            wait = min(max(times[n] - last, 0) // 1000, 3)
            last = times[n]
        if not data:
            continue
        for k in range(0, len(data), 64):
            part = data[k:k + 64]
            out.append(((wait if k == 0 else 0) << 6) | (len(part) - 1))
            out += part
    return bytes(out)


# ---------------------------------------------------------------------------- seeds

def vectors(family: str):
    with open(VECTORS / f"{family}.jsonl", encoding="utf-8") as f:
        return [json.loads(line) for line in f][1:]


def seeds() -> dict[str, list[bytes]]:
    out: dict[str, list[bytes]] = {name: [] for name in (
        "line", "uplink", "cloud", "cloud_parse", "classify", "b0_walker", "dc09_unseal", "http_reply",
        "update_json")}
    for fam in ("codec_panel_reader", "frm_reader"):
        for v in vectors(fam):
            items = v["chunks"].split(",") if v["chunks"] else []
            times = [int(t) for t in v["t_ms"].split(",")] if v.get("t_ms") else None
            data = encode(items, times)
            out["line"].append(data)
            out["uplink"].append(data)
    for v in vectors("codec_cloud_reader"):
        out["cloud"].append(encode(v["chunks"].split(",") if v["chunks"] else [], None))
    for fam, key in (("codec_cloud_parse", "raw"), ("codec_cloud_unseal", "raw"), ("codec_cloud_build", "x_frame"),
                     ("codec_cloud_seal", "x_frame")):
        out["cloud_parse"] += [bytes.fromhex(v[key]) for v in vectors(fam) if key in v]
    for fam, key in (("arb_classify", "payload"), ("arb_single", "payload"), ("codec_frame_valid", "frame"), ("frm_is_valid", "frame")):
        out["classify"] += [bytes.fromhex(v[key]) for v in vectors(fam)]
    for v in vectors("arb_is_reply"):
        req, frame = bytes.fromhex(v["request"]), bytes.fromhex(v["frame"])
        out["classify"].append(bytes([len(req) % 256]) + req + frame)
    for fam, key in (("frm_parse_b0", "frame"), ("arb_reply_records", "frame"), ("arb_request_items", "request"),
                     ("frm_index_reply", "frame"), ("frm_table_reply", "frame"), ("frm_redact", "frame")):
        out["b0_walker"] += [bytes.fromhex(v[key]) for v in vectors(fam)]
    out["dc09_unseal"] += [v["text"].encode("latin-1") for v in vectors("dc09_unseal")]
    out["dc09_unseal"] += [v["x_text"].encode("ascii") for v in vectors("dc09_seal") if "x_text" in v]
    out["http_reply"] += [bytes.fromhex(v["raw"]) for v in vectors("http_reply")]
    out["http_reply"] += [bytes.fromhex(v["reply"]) for fam in ("ka_poll", "film_post") for v in vectors(fam)]
    out["update_json"] += [v["body"].encode("utf-8") for v in vectors("ka_interval")]
    return out


def write_seeds(root: Path) -> None:
    total = 0
    for target, inputs in seeds().items():
        d = root / target
        d.mkdir(parents=True, exist_ok=True)
        for data in inputs:
            (d / hashlib.sha1(data).hexdigest()).write_bytes(data)
        total += len(set(inputs))
    print(f"differential seed: {total} seed inputs for {len(seeds())} targets in {root}")


# ---------------------------------------------------------------------------- the reference

def reference():
    sys.path.insert(0, str(REPO / "tools" / "exporter"))
    import oracle  # noqa: PLC0415

    oracle.setup_imports()
    return oracle.mod("pl31.codec"), oracle.mod("pl31.arbiter")


class PyvisonicLine:
    """pyvisonic's byte reader with nothing behind it, recording what it does with each frame."""

    _setup = None

    @classmethod
    def setup(cls):
        if cls._setup is not None:
            return cls._setup
        sys.path.insert(0, str(REPO / "tools" / "oracle" / "stubs"))  # the virtual serialx pyvisonic imports
        sys.path.insert(0, str(REPO / "third_party" / "pyvisonic-4.1.6" / "src"))
        import logging  # noqa: PLC0415

        logging.disable(logging.CRITICAL)
        from pyvisonic import py_visonic_protocol_base as base  # noqa: PLC0415
        from pyvisonic.py_types_receiving import ChecksumType, PanelCallBack, pmReceiveMsg  # noqa: PLC0415
        from pyvisonic.py_enum import Receive  # noqa: PLC0415

        never = object()  # a checksum that never passes: the frame is dropped at its 0A
        f4 = dict(pmReceiveMsg[Receive.IMAGE_DATA])
        level = f4[0x15].debugprint
        for sub in (0x07, 0x10):
            f4[sub] = PanelCallBack(13, False, False, 0, 0, ChecksumType.IMAGE_DATA, level, "R-33 image acknowledgement")
        f4[0] = PanelCallBack(0, False, False, 0, 0, never, level, "R-33 unknown image sub-type")
        pmReceiveMsg[Receive.IMAGE_DATA] = f4  # in this process only; no file changes

        stubs = {name: (lambda *a, **k: None) for name in getattr(base.ProtocolBase, "__abstractmethods__", ())}

        def validate(self, checksum_type, packet):
            if checksum_type is never:
                return False
            return base.ProtocolBase._validate_pdu(self, checksum_type, packet)

        cls._setup = (base, type("LineOnly", (base.ProtocolBase,), {**stubs, "_validate_pdu": validate}), pmReceiveMsg)
        return cls._setup

    def __init__(self) -> None:
        base, klass, _ = self.setup()
        p = object.__new__(klass)
        p.suspend_all_operations = False
        p.pm_download_mode = False
        p.panel_mode = None
        p._crc_error_count = 0
        p._first_crc_error_time = base.get_utc_time()
        p.pm_expected_response = set()

        class Loop:
            @staticmethod
            def time() -> float:
                return 0.0

        reader = self

        class Recovery:
            def observe(self, packet, _now, _eligible):
                reader.events.append("F" + bytes(packet).hex())
                p.suspend_all_operations = True  # only the frame is wanted, not its decode

        p.loop = Loop()
        p._recovery = Recovery()
        p._recovery_eligible = lambda: False
        p._report_problem = lambda *a, **k: None
        p.add_message_to_send_queue = lambda *a, **k: self.events.append("A" + bytes(p.receive_data).hex())
        p._reset_message_data()
        self.p = p
        self.events: list[str] = []
        self.last_ms: int | None = None

    def feed(self, chunk: bytes, t_ms: int) -> None:
        if self.last_ms is not None and t_ms - self.last_ms >= 2000 and len(self.p.receive_data) > 0:
            self.p._reset_message_data()
        self.last_ms = t_ms
        for byte in chunk:
            self.p.suspend_all_operations = False
            before = self.p._crc_error_count
            frame = bytes(self.p.receive_data) + bytes([byte])
            self.p._handle_received_byte(byte)
            if self.p._crc_error_count != before:
                self.events.append("C" + frame.hex())
        self.p.suspend_all_operations = False


def python_answer(mode: str, data: bytes, codec, arbiter) -> dict:
    if mode == "classify":
        kind, text = arbiter.classify_cloud_payload(data)
        why = "allowed"
        if kind is None:
            if text == "not a panel frame":
                why = "not_frame"
            elif text.startswith("class "):
                why = "class"
            elif text.endswith(" is not allowed"):
                why = "kind"
            elif text.endswith(" checksum"):
                why = "checksum"
            elif text.endswith(" does not read as one panel frame"):
                why = "not_single"
            else:
                why = "length"
        single = len(data) >= 4 and arbiter.is_single_frame(data)
        # A deliberate departure from the reference (fixc, cloud review 2 M3c and m4; recorded
        # here by fixt): the firmware reads a 3E's length as two bytes and refuses a high byte,
        # a length of 0 and one longer than a 3F can carry (0xF0 - 7), where the reference
        # reads one byte and allows it. The same rule as vc_cloud_gate.cpp, so that only it moves.
        if why == "allowed" and len(data) > 5 and data[1] == 0x3E and (data[5] != 0 or data[4] == 0 or data[4] > 0xF0 - 7):
            why, kind, text = "length", None, ""
        return {"why": why, "kind": kind or "", "label": text if kind else "", "single": single}
    if mode in ("uplink", "cloud"):
        clock = [0.0]
        if mode == "uplink":
            r = codec.PanelFrameReassembler(max_gap=2.0, max_size=0xF0, clock=lambda: clock[0])
        else:
            r = codec.Pl31Reassembler(CLOUD_MAX)
        frames: list[str] = []
        now = 0
        for reset, wait, chunk in chunks_of(data):
            now += wait
            clock[0] = now / 1000.0
            if reset:
                r.reset()
                continue
            got = r.feed(chunk)
            frames += [(f.raw if mode == "cloud" else f).hex() for f in got]
        return {"frames": ",".join(frames), "dropped": r.dropped, "pending": len(r._buf)}
    line = PyvisonicLine()
    now = 0
    for reset, wait, chunk in chunks_of(data):
        now += wait
        if reset:
            line.p._reset_message_data()
            continue
        line.feed(chunk, now)
    return {"events": ",".join(line.events), "pending": len(line.p.receive_data)}


def diff(replay: str, dirs: list[str]) -> int:
    codec, arbiter = reference()
    bad = 0
    summary = []
    for mode in MODES:
        files = sorted({str(p) for d in dirs for p in (Path(d) / mode).glob("*") if p.is_file()})
        if not files:
            summary.append(f"{mode} 0")
            continue
        got: dict[str, dict] = {}
        for k in range(0, len(files), 400):
            done = subprocess.run([replay, mode, *files[k:k + 400]], capture_output=True, text=True, check=True)
            for text in done.stdout.splitlines():
                row = json.loads(text)
                got[row.pop("file")] = row
        differ = 0
        for path in files:
            want = python_answer(mode, Path(path).read_bytes(), codec, arbiter)
            mine = got.get(path)
            if mine != want:
                differ += 1
                if differ <= 5:
                    print(f"DIFFER {mode} {path}\n  c++    {mine}\n  python {want}")
        bad += differ
        summary.append(f"{mode} {len(files) - differ}/{len(files)}")
    print("differential: " + ", ".join(summary) + (" agree" if bad == 0 else f"; {bad} disagree"))
    return 1 if bad else 0


def main() -> int:
    if len(sys.argv) >= 3 and sys.argv[1] == "seed":
        write_seeds(Path(sys.argv[2]))
        return 0
    if len(sys.argv) >= 4 and sys.argv[1] == "diff":
        return diff(sys.argv[2], sys.argv[3:])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())

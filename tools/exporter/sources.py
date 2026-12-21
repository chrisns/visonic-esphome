"""Parsers for the capture formats in capture inventory G, and the scrub of a capture.

A parser turns a file into typed records and nothing else: link, direction, time and frame bytes.
No text line and no field the parser did not name is ever carried over. Directions are from the
firmware's point of view (``rx`` is what the module or bridge received), as in docs/design/README.md.

    december   our bridge's log (D2 to D7, S1, S4): panel UART and cloud TCP, parsed frames
    rawbin     raw cloud bytes with no timestamps (D1)
    tap        the two-wire sniffer log, one line per UART chunk, lines may be cut short (J1, J2)
    txrx       the config tool's "TX name hex" and "RX hex" lines (S2)
    barehex    one bare hex frame per line (H2, H3)
    hexlog     any other log with direction words and hex runs (H1, H4, S3, S5)

``scrub_capture`` runs the records of one file through the scrubber and returns trace lines.
Capture-derived output belongs under private/scrubbed/ only; ``write_private`` enforces that.
"""
from __future__ import annotations

import json
import os
import re
from dataclasses import dataclass
from pathlib import Path

import fixture
import oracle
import publish
import scrub

HEX_RUN = r"[0-9a-fA-F]{2}(?:[ :][0-9a-fA-F]{2})*"
HIDDEN = re.compile(r"((?:[0-9a-f]{2} ){1,2})<(\d+) bytes redacted>")
STAMP = re.compile(r"^(?:(\d{4})-(\d\d)-(\d\d)[ T])?\[?(\d\d):(\d\d):(\d\d)(?:[.,](\d{3}))?\]?")


@dataclass
class Record:
    link: str  # panel, cloud or https
    direction: str  # rx or tx
    t_ms: int | None
    data: bytes | None = None  # frame bytes, or None when the source hid them
    hidden: tuple[int, int] | None = None  # (class byte, frame length) of a frame logged as class and length only
    msg_type: str = ""  # cloud frame type and id, only for hidden cloud frames
    msg_id: int = 0
    text: str = ""  # https only: reply text


def _ms(match: re.Match | None) -> int | None:
    if match is None:
        return None
    _y, _mo, day, hh, mm, ss, ms = match.groups()
    return ((int(day or 0) * 24 + int(hh)) * 60 + int(mm)) * 60000 + int(ss) * 1000 + int(ms or 0)


def _hidden(match: re.Match) -> tuple[int, int]:
    """(class byte, frame length) of a frame the source logged as its first bytes and a count."""
    shown = bytes.fromhex(match.group(1))
    cls = shown[1] if len(shown) > 1 and shown[0] == 0x0D else shown[0]
    return cls, len(shown) + int(match.group(2))


def _unhex(text: str) -> bytes | None:
    try:
        return bytes.fromhex(text.replace(":", " "))
    except ValueError:
        return None


class Skipped:
    """Lines and bytes a parser could not turn into a record, by reason. Counts only."""

    def __init__(self) -> None:
        self.counts: dict[str, int] = {}

    def add(self, reason: str, n: int = 1) -> None:
        self.counts[reason] = self.counts.get(reason, 0) + n


# ---- december ---------------------------------------------------------------------------------

_DEC_LINE = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) +[A-Z]+ +(\S+) (.*)$")
_DEC_PANEL_RX = re.compile(r"^\[uplink\] RX panel [0-9a-f]{2}: (.*)$")
_DEC_PANEL_TX = re.compile(r"^\[uplink\] cloud \d{4} .*\((?:read|arm|write|download)\) -> panel: (.*)$")
_DEC_CLOUD_RX = re.compile(r"^\[cloud\] RX (\S+) (\d{4}) L\S* \[(.*)\] raw=(.*)$")
_DEC_CLOUD_TX = re.compile(r"^\[cloud\] TX (VIS-ACK|VIS-BBA) (\d{4}) \[(.*)\] raw=(.*)$")


def _dec_frame(text: str, skipped: Skipped) -> tuple[bytes | None, tuple[int, int] | None]:
    text = text.strip()
    hidden = HIDDEN.fullmatch(text)
    if hidden:
        return None, _hidden(hidden)
    if re.fullmatch(HEX_RUN, text):
        return _unhex(text), None
    skipped.add("hex-malformed")
    return None, None


def parse_december(path: Path, skipped: Skipped):
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            m = _DEC_LINE.match(line.rstrip("\n"))
            if not m:
                skipped.add("line-not-in-log-format")
                continue
            t_ms = _ms(STAMP.match(m.group(1)))
            message = m.group(3)
            hit = _DEC_PANEL_RX.match(message) or _DEC_PANEL_TX.match(message)
            if hit:
                data, hidden = _dec_frame(hit.group(1), skipped)
                if data is not None or hidden is not None:
                    yield Record("panel", "rx" if message.startswith("[uplink] RX") else "tx", t_ms, data, hidden)
                continue
            hit = _DEC_CLOUD_RX.match(message) or _DEC_CLOUD_TX.match(message)
            if hit:
                direction = "rx" if message.startswith("[cloud] RX") else "tx"
                raw = hit.group(4).strip()
                if re.fullmatch(HEX_RUN, raw):
                    yield Record("cloud", direction, t_ms, _unhex(raw))
                    continue
                _data, hidden = _dec_frame(hit.group(3), skipped)
                if hidden is not None:
                    yield Record("cloud", direction, t_ms, None, hidden, hit.group(1), int(hit.group(2)))
                elif _data is not None or not hit.group(3).strip():
                    skipped.add("cloud-frame-dump-missing")
                continue
            skipped.add("line-without-a-frame")


# ---- rawbin -----------------------------------------------------------------------------------


def parse_rawbin(path: Path, skipped: Skipped, direction: str = "rx"):
    reasm = oracle.mod("pl31.codec").Pl31Reassembler()
    frames = reasm.feed(Path(path).read_bytes())
    skipped.add("bytes-outside-a-cloud-frame", reasm.dropped + len(reasm._buf))
    for frame in frames:
        yield Record("cloud", direction, None, frame.raw)


# ---- tap --------------------------------------------------------------------------------------

_TAP_LINE = re.compile(r"\[(\d\d:\d\d:\d\d(?:\.\d{3})?)\].*?\[tap([AB])(?::\d+)?\]:? *(\d+): *((?:[0-9A-Fa-f]{2} ?)*)")


def parse_tap(path: Path, skipped: Skipped):
    """Tap A is the module's wire (tx), tap B the panel's (rx). Frames are rebuilt across chunks.

    A line shorter than the byte count it declares was cut by the log path. The bytes after the cut
    are gone, so the partial frame is thrown away and the stream starts again: never repaired.
    """
    streams = {"A": scrub.wide_reassembler(), "B": scrub.wide_reassembler()}
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            m = _TAP_LINE.search(line)
            if not m:
                skipped.add("line-without-a-tap-chunk")
                continue
            chunk = _unhex(m.group(4).strip())
            if chunk is None:
                skipped.add("hex-malformed")
                continue
            reasm = streams[m.group(2)]
            before = reasm.dropped
            frames = reasm.feed(chunk)
            if len(chunk) < int(m.group(3)):
                skipped.add("chunk-cut-short")
                skipped.add("bytes-lost-to-a-cut-chunk", len(reasm._buf))
                reasm.reset()
            skipped.add("bytes-outside-a-frame", reasm.dropped - before)
            for frame in frames:
                yield Record("panel", "tx" if m.group(2) == "A" else "rx", _ms(STAMP.match(m.group(1))), frame)


# ---- txrx -------------------------------------------------------------------------------------

_TXRX = re.compile(r"^\s*(TX|RX)(?:\([a-z]+\))?(?: [^:]*:)? *(.*)$")


def parse_txrx(path: Path, skipped: Skipped):
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            m = _TXRX.match(line.rstrip("\n"))
            if not m:
                skipped.add("line-without-a-frame")
                continue
            text = m.group(2).strip()
            if not re.fullmatch(HEX_RUN, text):
                skipped.add("frame-masked-or-malformed-in-source")
                continue
            yield Record("panel", m.group(1).lower(), None, _unhex(text))


# ---- barehex ----------------------------------------------------------------------------------


def parse_barehex(path: Path, skipped: Skipped, direction: str = "rx"):
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            text = line.strip()
            if not text:
                continue
            if re.fullmatch(r"(?:[0-9a-fA-F]{2} ?)+", text):
                yield Record("panel", direction, None, _unhex(text.replace(" ", "")))
            else:
                skipped.add("line-not-bare-hex")


# ---- hexlog -----------------------------------------------------------------------------------

_RX_WORDS = re.compile(r"\b(RX|rx|[Rr]eceived?|from panel|cloud to module|panel to master)\b")
_TX_WORDS = re.compile(r"\b(TX|tx|[Ss]en[dt](?:ing)?|to panel|module to cloud|master to panel)\b")
_REPLY = re.compile(r"update\.php.*?((?:[a-z_]+ ?=[^&\s]*&)+)")
_LONG_HEX = re.compile(r"(?<![0-9A-Za-z])((?:[0-9a-fA-F]{2}[ :]?){4,})(?![0-9A-Za-z])")


def parse_hexlog(path: Path, skipped: Skipped):
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            t_ms = _ms(STAMP.match(line))
            reply = _REPLY.search(line)
            if reply:
                yield Record("https", "rx", t_ms, text=reply.group(1))
                continue
            rx, tx = _RX_WORDS.search(line), _TX_WORDS.search(line)
            if bool(rx) == bool(tx):
                skipped.add("line-without-one-direction")
                continue
            direction = "rx" if rx else "tx"
            hidden = HIDDEN.search(line)
            if hidden:
                yield Record("panel", direction, t_ms, None, _hidden(hidden))
                continue
            found = False
            for run in _LONG_HEX.findall(line):
                data = _unhex(run.strip())
                if data is None:
                    continue
                if data[:1] == b"\x0a" and data[-1:] == b"\x0d":
                    yield Record("cloud", direction, t_ms, data)
                    found = True
                elif data[:1] == b"\x0d":
                    yield Record("panel", direction, t_ms, data)
                    found = True
            if not found:
                skipped.add("line-without-a-frame")


PARSERS = {
    "december": parse_december,
    "rawbin": parse_rawbin,
    "tap": parse_tap,
    "txrx": parse_txrx,
    "barehex": parse_barehex,
    "hexlog": parse_hexlog,
}

# ---- scrub one capture ------------------------------------------------------------------------

_REGENERATED = {0x09: bytes.fromhex("0d09f60a"), 0x0F: bytes.fromhex("0d0ff00a")}


def dominant_panel_id(records: list[Record]) -> str | None:
    """The panel id most cloud frames of a capture carry. It is compared, never printed."""
    codec = oracle.mod("pl31.codec")
    seen: dict[str, int] = {}
    for record in records:
        if record.link == "cloud" and record.data is not None:
            try:
                pid = codec.parse_frame(record.data).panel_id
            except codec.Pl31Error:
                continue
            if pid:
                seen[pid.upper()] = seen.get(pid.upper(), 0) + 1
    return max(seen, key=seen.get) if seen else None


def scrub_capture(records: list[Record], scrubber: scrub.Scrubber, gaps: dict[str, list[int]] | None = None) -> list[dict]:
    """Trace lines (docs/design/README.md) for what survives. Every decision lands in the report.

    ``gaps`` collects, per direction, the message ids of cloud frames that were dropped, so a reader
    of the trace knows where the id sequence has holes (inventory section 6.3).
    """
    codec = oracle.mod("pl31.codec")
    out: list[dict] = []
    first = next((r.t_ms for r in records if r.t_ms is not None), None)
    for record in records:
        t_ms = 0 if record.t_ms is None or first is None else max(0, record.t_ms - first)
        synthetic = False
        if record.link == "https":
            verdict = scrubber.update_reply(record.text)
        elif record.data is None:
            cls, length = record.hidden
            regenerated = _REGENERATED.get(cls) if length == 4 else None
            name = f"{cls:02x}" if record.link == "panel" else f"{record.msg_type} {cls:02x}"
            kind = "uart" if record.link == "panel" else "cloud"
            if regenerated is None:
                verdict = scrub.Verdict(scrub.DROP, "hidden-in-source", None, name)
            elif record.link == "panel":
                verdict = scrub.Verdict(scrub.KEEP, "regenerated-synthetic", regenerated, name)
            elif record.msg_type in scrub.CLOUD_TYPES_REBUILT:
                frame = codec.build_frame(record.msg_type, record.msg_id, fixture.ACCOUNT, fixture.PANEL_ID, regenerated)
                verdict = scrub.Verdict(scrub.REWRITE, "regenerated-synthetic", frame, name)
            else:
                verdict = scrub.Verdict(scrub.DROP, "hidden-in-source", None, name)
            scrubber.report.add(kind, record.direction, verdict)
            synthetic = verdict.kept
        elif record.link == "panel":
            verdict = scrubber.uart(record.data, record.direction)
        else:
            verdict = scrubber.cloud(record.data, record.direction)
        if gaps is not None and record.link == "cloud" and not verdict.kept:
            dropped_id = record.msg_id
            if record.data is not None:
                try:
                    dropped_id = codec.parse_frame(record.data).msg_id
                except codec.Pl31Error:
                    dropped_id = None
            if dropped_id is not None:
                gaps.setdefault(record.direction, []).append(dropped_id)
        if verdict.kept:
            line = {"t_ms": t_ms, "ch": record.link, "dir": record.direction, "hex": verdict.out.hex()}
            if record.link == "https":
                line = {"t_ms": t_ms, "ch": "https", "dir": record.direction, "text": verdict.out.decode("ascii")}
            if verdict.form:
                line["cs"] = verdict.form
            if synthetic:
                line["synthetic"] = True
            out.append(line)
    return out


def prove_trace(lines: list[dict], scrubber: scrub.Scrubber, rules=None, what: str = "trace") -> None:
    """Section 6.5 on trace lines: parse everything again, then scan for denylist values."""
    records = []
    for line in lines:
        if line["ch"] == "https":
            records.append({"kind": "http", "data": line["text"].encode("ascii")})
        else:
            kind = "uart" if line["ch"] == "panel" else "cloud"
            records.append({"kind": kind, "data": bytes.fromhex(line["hex"]), "synthetic": bool(line.get("synthetic"))})
    scrub.proof(scrubber, records, rules, what)
    text = "\n".join(json.dumps(line, sort_keys=True) for line in lines).encode()
    scrub.scan(text, rules, what)


def _private_target(path: Path) -> Path:
    target = Path(path).resolve()
    allowed = (oracle.PRIVATE / "scrubbed").resolve()
    if allowed not in target.parents:
        raise PermissionError("capture-derived output may only be written under private/scrubbed/")
    return target


def trace_text(header: dict, lines: list[dict]) -> str:
    return "".join(json.dumps(row, sort_keys=True) + "\n" for row in [header, *lines])


def write_private(path: Path, header: dict, lines: list[dict]) -> None:
    """Write one scrubbed trace. Refuses any path outside private/scrubbed/.

    The file appears whole or not at all: it is written beside its place and moved in.
    """
    target = _private_target(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    part = target.with_name(f".{target.name}.{os.getpid()}.part")
    try:
        part.write_text(trace_text(header, lines), encoding="utf-8")
        os.replace(part, target)
    finally:
        part.unlink(missing_ok=True)


def publish_private(files: dict[str, str]) -> None:
    """Replace the whole content of private/scrubbed/ with ``files``, or change nothing.

    A dry run scrubs several captures. If one of them fails, the traces of the others must not be
    left behind beside count tables from an earlier run.
    """
    out = (oracle.PRIVATE / "scrubbed").resolve()
    for name in files:
        _private_target(out / name)
    publish.replace_files(out, files, owned=("*.jsonl", "*.md"), encoding="utf-8")

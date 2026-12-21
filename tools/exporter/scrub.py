"""The fail-closed scrubber (capture inventory G section 6, docs/design/scrubber.md).

A record is kept only when a rule says it may be. Anything not recognised is dropped and counted.
Lengths, checksums and CRCs of whatever is kept are recomputed by the reference codec; nothing is
patched in place.

Three kinds of record:
    UART frame    Scrubber.uart()   class allowlist, setting-index allowlist, code-field rewrite
    cloud frame   Scrubber.cloud()  parse, scrub the inner frame, rebuild under the fake panel id
    HTTP          update_request(), update_reply(), film_request(), film_reply()

``Report`` counts every decision by rule. ``proof()`` is the last gate before anything is written.

Written fresh for this repo. It calls the reference Python tree at run time for
parsing and rebuilding. The class and length tables restate section 6 of the capture inventory.
"""
from __future__ import annotations

import importlib.util
import json
import re
import sys
import urllib.parse
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

import fixture
import oracle

KEEP, REWRITE, DROP = "keep", "rewrite", "drop"

# ---------------------------------------------------------------------------------------------
# class tables (section 6.2)

PLAIN_CLASSES = frozenset({0x02, 0x06, 0x07, 0x08, 0x0B, 0x0F, 0x25, 0x3C, 0xA2, 0xA5, 0xA7})
SUBTYPE_ALLOWED = {0xAB: frozenset({0x03, 0x0E}), 0xAD: frozenset({0x0A, 0x0B, 0x0D})}
F4_CONTROL = {0x01: 9, 0x07: 13, 0x10: 13}  # sub-type -> fixed frame length, checked with the F4 CRC
F4_IMAGE = frozenset({0x03, 0x05})
MEMORY_CLASSES = frozenset({0x33, 0x3B, 0x3D, 0x3F})
PROXY_CLASSES = frozenset({0xC0, 0xE0, 0xE1, 0xF1})
FIXED_LENGTH = {0x06: 4, 0x08: 4, 0x09: 4, 0x0B: 4, 0x0F: 4, 0x24: 14, 0x25: 14, 0x3C: 14, 0x3E: 14,
                0xA1: 15, 0xA2: 15, 0xA5: 15, 0xA7: 15, 0xAB: 15, 0xAD: 15}
SUBTYPED = frozenset({0xA5, 0xAB, 0xAD, 0xF4})
B0_SETTINGS, B0_TABLE = 0x35, 0x42
CLOUD_TYPES_REBUILT = frozenset({"VIS-BBA", "VIS-ACK"})
CLOUD_TYPES_BARE = frozenset({"DUH", "NAK", "ACK"})
UPDATE_REPLY_KEYS = ("status", "ka_time", "request_for_connection", "allow")
UPDATE_REPLY_WORDS = frozenset({"", "SCM"})
UPDATE_QUERY_KEYS = ("serial", "id", "account", "ver_sw", "ver_hw", "ver_var", "upgrade_status", "configuration_status")
KEEPALIVE_BODY_KEYS = ("account", "hw_ver", "iface", "panel_id", "sw_ver", "token", "upgrade_status", "var_ver", "version")
FILM_HEADER_KEYS = ("version", "serial", "camera", "cameraTrigger", "film", "file", "index", "frameNum",
                    "frameRate", "fileType", "filmType", "filesCount", "data")
FILM_WORDS = frozenset({"image", "audio", "live"})

# ---------------------------------------------------------------------------------------------
# B0 replies and settings: the allowlist (docs/design/scrubber.md section 2)
#
# A reply of a sub-command that is not named here is dropped. The names in the comments are those of
# third_party/pyvisonic-4.1.6/src/pyvisonic/py_types_sending.py:129-176 and py_types_receiving.py:104-166.

# B0 writes whose code field takes the user code: siren, set baud and siren mode
# (py_types_sending.py:94-98). Every other B0 write takes the download code.
B0_USER_CODE_WRITES = frozenset({0x3E, 0x41, 0x47})
B0_NOT_NOW = 0x06  # the panel is busy or does not know the request: two bytes and no chunk
B0_ASK_ME = frozenset({0x39, 0x51})  # a list of the sub-commands whose data has changed
B0_FLAGS = frozenset({  # one bit for each zone or device and nothing else
    0x02, 0x08, 0x09, 0x0E,  # wireless device updating, inactive, one-way, missing
    0x0A, 0x0B,  # tamper activity, tamper alert
    0x13, 0x18, 0x19, 0x1D,  # triggered zone, open or closed, bypassed, enrolled
    0x27, 0x28, 0x53,  # wired status 1 and 2, wired devices
})
B0_PANEL_STATE = 0x24  # the panel state, with the panel's clock in it
PANEL_STATE_SIZES = frozenset({20, 21, 28, 29})  # the four layouts of py_visonic_message_b0_chunk.py:575-617
PANEL_STATE_CLOCK = 8  # where the six clock bytes start in the chunk (same file, lines 329 to 349)
ASK_ME_MAX = 16  # sub-commands in one "ask me" list. Three is the most a capture has shown
FLAGS_MAX = 8  # bytes in one chunk of flags: the panel has 64 zones
FLAGS_CHUNKS = 8  # chunks in one flags reply: one for each kind of device
# Every sub-command number pyvisonic's table has a name for. An "ask me" list holds nothing else.
B0_KNOWN_SUBS = frozenset({
    0x00, 0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x24, 0x27, 0x28, 0x2A, 0x2D, 0x30, 0x32, 0x33, 0x34, 0x35,
    0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3D, 0x40, 0x42, 0x43, 0x49, 0x4B, 0x4E, 0x4F, 0x51, 0x52, 0x53, 0x54, 0x55, 0x58, 0x59,
    0x5B, 0x5D, 0x64, 0x66, 0x69, 0x6A, 0x75, 0x76, 0x77, 0x7A,
})
BITS, BYTES, MIXED = 0x01, 0x08, 0xFF  # chunk header: size of one item, and the index kind "mixed"

# Settings a reply may carry, by index (cmd 35) and by table (cmd 42):
#   verbatim   whole-byte numbers that the reference's own index map marks verified (reviewed_settings)
#   rewritten  the indexes below and the per-zone tables: index and data type stay, every value byte is replaced
#   dropped    every other index, and the code-bearing ones whatever a list says
# The rewritten ones are the settings pyvisonic names that hold text someone typed, digits that
# name the installation, or an address. The word says what fixture.synthetic_value puts there.
REWRITE_35 = {
    0x00: "digits", 0x01: "digits",  # central station account numbers
    0x02: "digits",  # panel serial number
    0x03: "digits", 0x04: "digits", 0x05: "digits", 0x06: "digits",  # central station addresses and ports
    0x0D: "text", 0x42: "text", 0x45: "text", 0x46: "text",  # zone names and custom zone names
    0x11: "digits", 0x12: "digits", 0x13: "digits", 0x14: "digits",  # telephone numbers for text messages
    0x15: "text", 0x16: "text", 0x17: "text", 0x18: "text",  # mail addresses
    0x4D: "digits", 0x51: "digits",  # private reporting and text message report numbers
    0x2C: "text", 0x2D: "text", 0x3C: "text", 0x3D: "text", 0x3E: "text",  # version strings
}
REWRITE_42 = {0x00: "digits", 0x02: "digits", 0x0D: "text", 0x3C: "text", 0x42: "text"}
NUMBER_TYPES = frozenset({2, 3, 4, 5})  # 32, 16 and 8 bit numbers, and bits (frames.parse_index_reply)
VERBATIM_MAX = 4  # value bytes of a setting that passes as it is
TABLE_HEAD = 14  # bytes of a table record in front of its values (frames.parse_table_reply)


def label(frame: bytes) -> str:
    """The class label used in every count table: type byte, plus sub-type where the type has one."""
    if len(frame) < 2:
        return "short"
    cls = frame[1]
    if cls == 0x02:
        return f"02 ({len(frame)} bytes)"
    if cls == 0xB0 and len(frame) > 3:
        return f"b0 type {frame[2]:02x} cmd {frame[3]:02x}"
    if cls in SUBTYPED and len(frame) > 4:
        return f"{cls:02x} {frame[3 if cls == 0xA5 else 2]:02x}"  # a5 carries its sub-type one byte later
    return f"{cls:02x}"


@dataclass(frozen=True)
class Verdict:
    action: str  # keep, rewrite or drop
    rule: str
    out: bytes | None
    label: str
    form: str = ""  # checksum form of a kept UART frame: std, plus1 or f4crc

    @property
    def kept(self) -> bool:
        return self.action != DROP


class Report:
    """Counts per (record kind, direction, class label, action, rule). Never holds a payload."""

    def __init__(self) -> None:
        self.rows: Counter = Counter()

    def add(self, kind: str, direction: str, verdict: Verdict) -> None:
        self.rows[(kind, direction or "-", verdict.label, verdict.action, verdict.rule)] += 1

    def note(self, kind: str, rule: str, count: int = 1, direction: str = "-", label_: str = "-", action: str = DROP) -> None:
        self.rows[(kind, direction, label_, action, rule)] += count

    def by(self, *fields: str) -> Counter:
        names = ("kind", "direction", "label", "action", "rule")
        idx = [names.index(f) for f in fields]
        out: Counter = Counter()
        for key, count in self.rows.items():
            out[tuple(key[i] for i in idx)] += count
        return out

    def total(self, **match: str) -> int:
        names = ("kind", "direction", "label", "action", "rule")
        return sum(c for key, c in self.rows.items() if all(key[names.index(k)] == v for k, v in match.items()))

    def as_lines(self) -> list[dict]:
        names = ("kind", "direction", "label", "action", "rule")
        return [dict(zip(names, key), count=count) for key, count in sorted(self.rows.items())]


# ---------------------------------------------------------------------------------------------
# reference helpers


_wide: list = []


def wide_reassembler():
    """The reference panel reassembler, told that the two image acknowledgements are 13 bytes long.

    The reference table has no entry for them because the reference never receives them. Without
    the fixed length a reader ends them at the first 0A, which cuts a quarter of real ones short.
    """
    if not _wide:
        codec = oracle.mod("pl31.codec")

        class Wide(codec.PanelFrameReassembler):
            @staticmethod
            def _spec(buf):
                if buf[1] == 0xF4 and len(buf) >= 3 and buf[2] in (0x07, 0x10):
                    return codec._Spec(13, check=False)
                return codec.PanelFrameReassembler._spec(buf)

        _wide.append(Wide)
    return _wide[0](max_gap=None)


_CARVE_15 = frozenset({0xA0, 0xA3, 0xA6, 0xAA, 0xAC})


def carve(data: bytes, at: int) -> bytes | None:
    """The frame that would start at ``data[at]``, cut by the length rule of its class.

    Linear and independent of any reader's recovery heuristics. None when the class has no length
    rule here, the bytes run out, or the last byte is not 0a. The caller still validates the result.
    """
    if data[at] != 0x0D or at + 4 > len(data):
        return None

    def byte(i: int) -> int | None:
        return data[at + i] if at + i < len(data) else None

    def plus(base: int, i: int) -> int | None:
        return None if byte(i) is None else base + byte(i)

    cls = data[at + 1]
    if cls == 0xF4:
        sub = byte(2)
        size = F4_CONTROL.get(sub) if sub in F4_CONTROL else plus(9, 5) if sub in F4_IMAGE else None
    elif cls == 0x02:
        size = 5 if byte(2) == 0x43 else 4
    elif cls == 0x07:
        size = 4
    elif cls in FIXED_LENGTH:
        size = FIXED_LENGTH[cls]
    elif cls == 0xB0:
        size = plus(8, 4)
    elif cls in (0x3B, 0x3D, 0x3F):
        size = plus(7, 4)
    elif cls == 0x33:
        size = 14
    elif cls in _CARVE_15:
        size = 15
    elif cls == 0xC0:
        size = plus(5, 2)
    else:
        size = {0xE0: 11, 0xE1: 7, 0xF1: 9}.get(cls)
    if size is None or at + size > len(data) or data[at + size - 1] != 0x0A:
        return None
    return bytes(data[at : at + size])


def split_frames(stream: bytes) -> tuple[list[bytes], int]:
    """Frames the wide reassembler finds in ``stream`` and the number of bytes it could not place."""
    reasm = wide_reassembler()
    frames = reasm.feed(bytes(stream))
    return frames, len(stream) - sum(len(f) for f in frames)


def b0_chunks(frame: bytes) -> list[tuple[int, int, int, int]] | None:
    """The chunks of a B0 reply: (item size, index kind, where the data starts in the frame, data length).

    The data of a reply is a run of chunks, each ``sequence, item size, index kind, length, data``,
    and then one counter byte. None when the bytes do not split exactly that way: a frame that
    cannot be walked is never rewritten and never kept.
    """
    end = 5 + frame[4] - 1  # the counter byte
    at, out = 5, []
    while at < end:
        if at + 4 > end or at + 4 + frame[at + 3] > end:
            return None
        out.append((frame[at + 1], frame[at + 2], at + 4, frame[at + 3]))
        at += 4 + frame[at + 3]
    return out or None


class Scrubber:
    """Applies the section 6 rules. ``synthetic=True`` is the generator lane (see ``uart``)."""

    def __init__(
        self,
        report: Report | None = None,
        *,
        index_allow: frozenset[int] | None = None,
        table_allow: frozenset[int] | None = None,
        index_rewrite: dict[int, str] | None = None,
        table_rewrite: dict[int, str] | None = None,
        own_ids: frozenset[str] | None = None,
    ) -> None:
        self.report = report if report is not None else Report()
        self.codec = oracle.mod("pl31.codec")
        self.film = oracle.mod("pl31.film")
        self.arbiter = oracle.mod("pl31.arbiter")
        self.dc09 = oracle.mod("pl31.dc09")
        self.sensitive = frozenset(self.arbiter.SENSITIVE_B0_INDEXES) | frozenset(oracle.mod("panel_config.engine").SENSITIVE_INDEXES)
        # Settings that pass as they are, and settings whose values are replaced. A caller that
        # names none gets the reviewed lists: numbers by index pass, tables with one entry per
        # zone are rewritten, and so are the named text and digit settings. No list can hold a
        # code-bearing index: those are taken out here whatever the caller passes.
        if index_allow is None or (table_allow is None and table_rewrite is None):
            reviewed_i, reviewed_t = reviewed_settings()
            index_allow = reviewed_i if index_allow is None else index_allow
            if table_allow is None and table_rewrite is None:
                table_rewrite = {**REWRITE_42, **{table: "zones" for table in reviewed_t}}
        self.index_allow = frozenset(index_allow) - self.sensitive
        self.table_allow = frozenset(table_allow or ()) - self.sensitive
        self.index_rewrite = {i: kind for i, kind in (REWRITE_35 if index_rewrite is None else index_rewrite).items()
                              if i not in self.sensitive and i not in self.index_allow}
        self.table_rewrite = {t: kind for t, kind in (table_rewrite or {}).items() if t not in self.sensitive and t not in self.table_allow}
        # Panel ids a cloud frame may carry on the way in. None means "any" (test data with made-up ids).
        self.own_ids = None if own_ids is None else frozenset(i.upper() for i in own_ids)
        self._map = None

    # ---- UART ------------------------------------------------------------------------------

    def _checksum_form(self, frame: bytes) -> str:
        body = frame[1:-2]
        want = self.codec.panel_checksum(body)
        if frame[-2] == want:
            return "std"
        if frame[-2] == (want + 1) & 0xFF:
            return "plus1"
        return ""

    def _with_checksum(self, body: bytes, form: str) -> bytes:
        cs = self.codec.panel_checksum(body)
        if form == "plus1":
            cs = (cs + 1) & 0xFF
        return b"\x0d" + body + bytes([cs, 0x0A])

    def _structure(self, frame: bytes) -> str:
        """'' when the frame is whole and valid, else the rule that rejects it. Sets nothing."""
        if len(frame) < 4 or frame[0] != 0x0D or frame[-1] != 0x0A:
            return "not-a-frame"
        cls = frame[1]
        if cls == 0xF4:
            sub = frame[2]
            if sub in F4_CONTROL:
                if len(frame) != F4_CONTROL[sub]:
                    return "length"
                return "" if self.film.f4_crc16(frame[1:-3]) == frame[-3:-1] else "f4-crc"
            if sub in F4_IMAGE:
                return "" if len(frame) >= 9 and len(frame) == 9 + frame[5] else "length"
            return "f4-subtype-not-allowed"
        form = self._checksum_form(frame)
        if not form:
            return "checksum"
        exact = self._with_checksum(frame[1:-2], "std")
        if self.codec.PanelFrameReassembler(max_gap=None).feed(exact) != [exact]:
            return "not-one-frame"
        if cls in FIXED_LENGTH and len(frame) != FIXED_LENGTH[cls]:
            return "09-with-payload" if cls == 0x09 else "length"
        if cls == 0x02 and len(frame) not in (4, 5):
            return "length"
        if cls == 0xB0 and len(frame) != 8 + frame[4]:
            return "length"
        return ""

    def _b0_reply(self, frame: bytes, form: str, name: str, synthetic: bool) -> Verdict:
        """A B0 reply (type 02 or 03): kept, rewritten or dropped by its sub-command and its settings."""
        kind, cmd = frame[2], frame[3]
        keep = Verdict(KEEP, "allowed", frame, name, form)

        def drop(rule: str) -> Verdict:
            return Verdict(DROP, rule, None, name)

        if synthetic:
            # The generator lane: any sub-command, but a settings reply must still read as records.
            if cmd in (B0_SETTINGS, B0_TABLE):
                records = self.arbiter.b0_reply_records(frame)
                if records is None or any(len(r) < 2 for r in records):
                    return drop("b0-reply-records-unparsed")
            return keep
        if cmd not in (B0_NOT_NOW, B0_PANEL_STATE, B0_SETTINGS, B0_TABLE) and cmd not in B0_ASK_ME and cmd not in B0_FLAGS:
            return drop("b0-reply-sub-not-allowed")
        if kind == 0x02:
            # One part of a reply that runs over several frames. Only the first part has the
            # record header, so index, table and layout of the others cannot be known.
            return drop("b0-reply-in-parts")
        if cmd == B0_NOT_NOW:
            return keep if frame[4] == 2 else drop("b0-reply-shape-not-reviewed")
        chunks = b0_chunks(frame)
        if chunks is None:
            return drop("b0-reply-records-unparsed")
        out = bytearray(frame)
        if cmd in B0_ASK_ME:
            size, _index, at, length = chunks[0]
            listed = frame[at : at + length]
            if len(chunks) != 1 or size != BYTES or length > ASK_ME_MAX or len(set(listed)) != length or not set(listed) <= B0_KNOWN_SUBS:
                return drop("b0-reply-shape-not-reviewed")
        elif cmd in B0_FLAGS:
            if len(chunks) > FLAGS_CHUNKS or any(size != BITS or length > FLAGS_MAX for size, _index, _at, length in chunks):
                return drop("b0-reply-shape-not-reviewed")
        elif cmd == B0_PANEL_STATE:
            size, index, at, length = chunks[0]
            if len(chunks) != 1 or size != BYTES or index != MIXED or length not in PANEL_STATE_SIZES:
                return drop("b0-reply-shape-not-reviewed")
            out[at + PANEL_STATE_CLOCK : at + PANEL_STATE_CLOCK + 6] = fixture.PANEL_CLOCK
        else:
            rule = self._settings(cmd, chunks, out)
            if rule:
                return drop(rule)
        if bytes(out) == frame:
            return keep
        rule = "clock-field" if cmd == B0_PANEL_STATE else "setting-value"
        return Verdict(REWRITE, rule, self._with_checksum(bytes(out[1:-2]), form), name, form)

    def _settings(self, cmd: int, chunks: list[tuple[int, int, int, int]], out: bytearray) -> str:
        """Judge the records of a settings reply and replace the values that must go. '' or the drop rule."""
        records = []
        for _size, _index, at, length in chunks:
            if length < (3 if cmd == B0_SETTINGS else TABLE_HEAD):
                return "b0-reply-records-unparsed"
            records.append((out[at] | out[at + 1] << 8, at, length))
        if any(number in self.sensitive for number, _at, _length in records):
            return "b0-reply-code-index"  # before anything else: one code-bearing record condemns the frame
        for number, at, length in records:
            if cmd == B0_SETTINGS:
                dtype, start = out[at + 2], at + 3
                if number in self.index_allow:
                    if dtype not in NUMBER_TYPES or at + length - start > VERBATIM_MAX:
                        return "b0-35-shape-not-reviewed"  # on the list as a small number and not one here
                    continue
                kind = self.index_rewrite.get(number)
                if kind is None:
                    return "b0-35-index-not-reviewed"
            else:
                dtype, start = out[at + 8], at + TABLE_HEAD
                if number in self.table_allow:
                    continue
                kind = self.table_rewrite.get(number)
                if kind is None:
                    return "b0-42-table-not-reviewed"
            out[start : at + length] = fixture.synthetic_value(kind, dtype, at + length - start)
        return ""

    def _code_free(self, addr: int, count: int) -> bool:
        if self._map is None:
            self._map = oracle.mod("panel_config.settings_map").SettingsMap.for_panel(oracle.MAP_DIR, *oracle.PM30)
        engine = oracle.mod("panel_config.engine")
        if count < 1 or addr + count > 0x10000:
            return False
        if addr <= engine.DOWNLOAD_CODE_ADDR + 1 and addr + count > engine.DOWNLOAD_CODE_ADDR:
            return False
        if self._map.is_sensitive(addr, count):
            return False
        # every byte must belong to a mapped setting: an unmapped area is not a reviewed area
        return all(self._map.by_addr(a) for a in range(addr, addr + count))

    def uart(self, frame: bytes, direction: str = "", *, synthetic: bool = False, count: bool = True) -> Verdict:
        """Scrub one UART frame.

        ``synthetic`` is for frames a generator built. It lets the restricted classes through, but
        only with the fixture code in every code field and never with a picture or audio signature.
        """
        verdict = self._uart(bytes(frame), synthetic)
        if count:
            self.report.add("uart", direction, verdict)
        return verdict

    def _uart(self, frame: bytes, synthetic: bool) -> Verdict:
        name = label(frame)

        def drop(rule: str) -> Verdict:
            return Verdict(DROP, rule, None, name)

        bad = self._structure(frame)
        if bad:
            return drop(bad)
        cls, sub = frame[1], frame[2]
        form = "f4crc" if cls == 0xF4 else self._checksum_form(frame)
        keep = Verdict(KEEP, "allowed", frame, name, form)

        if cls == 0xF4:
            if sub in F4_CONTROL:
                return keep
            if not synthetic:
                return drop("image-data")
            if fixture.JPEG_MAGIC in frame or fixture.RIFF_MAGIC in frame:
                return drop("media-signature")
            return Verdict(KEEP, "synthetic-image-data", frame, name, form)
        if cls in MEMORY_CLASSES:
            if not synthetic:
                return drop("panel-memory")
            return Verdict(KEEP, "synthetic-panel-memory", frame, name, form)
        if cls in PROXY_CLASSES:
            return drop("proxy-class")
        if cls in PLAIN_CLASSES or (cls == 0x09 and len(frame) == 4):
            return keep
        if cls == 0xAD:
            return keep if sub in SUBTYPE_ALLOWED[0xAD] else drop("ad-subtype-not-decoded")
        if cls == 0xAB:
            if sub in SUBTYPE_ALLOWED[0xAB]:
                return keep
            if sub != 0x0A:
                return drop("ab-subtype-not-decoded")
            # ab 0a: 0d ab 0a 00 <form> <code> <code> 00 x5 43 cs 0a. Form 00 carries the download code.
            if frame[3] != 0 or frame[4] not in (0, 1) or any(frame[7:12]) or frame[12] != 0x43:
                return drop("code-layout")
            if frame[4] == 1:
                return keep if frame[5:7] == b"\x00\x00" else drop("code-layout")
            return self._rewrite(frame, 5, fixture.DOWNLOAD_CODE, form, name, synthetic)
        if cls == 0xA1:
            # a1: 0d a1 00 00 <state> <code> <code> <partition> 00 x4 43 cs 0a
            if frame[2:4] != b"\x00\x00" or frame[12] != 0x43:
                return drop("code-layout")
            return self._rewrite(frame, 5, fixture.USER_CODE, form, name, synthetic)
        if cls == 0x24:
            # 24: 0d 24 00 00 <code> <code> 00 x6 cs 0a
            if frame[2:4] != b"\x00\x00" or any(frame[6:12]):
                return drop("code-layout")
            return self._rewrite(frame, 4, fixture.DOWNLOAD_CODE, form, name, synthetic)
        if cls == 0x3E:
            addr, length = frame[2] | frame[3] << 8, frame[4] | frame[5] << 8
            if synthetic or self._code_free(addr, length):
                return keep
            return drop("read-area-not-reviewed")
        if cls == 0xB0:
            kind = frame[2]
            if kind == 0x01:
                return keep
            if kind in (0x00, 0x04):
                if not synthetic:
                    return drop("b0-write")
                code = fixture.USER_CODE if frame[3] in B0_USER_CODE_WRITES else fixture.DOWNLOAD_CODE
                if frame[4] < 2 or frame[5:7] != code:
                    return drop("synthetic-without-fixture-code")
                return Verdict(KEEP, "synthetic-b0-write", frame, name, form)
            if kind in (0x02, 0x03):
                return self._b0_reply(frame, form, name, synthetic)
            return drop("b0-type-unknown")
        return drop("class-not-allowed")

    def _rewrite(self, frame: bytes, at: int, code: bytes, form: str, name: str, synthetic: bool) -> Verdict:
        if frame[at : at + 2] == code:
            return Verdict(KEEP, "allowed", frame, name, form)
        if synthetic:
            return Verdict(DROP, "synthetic-without-fixture-code", None, name)
        body = bytearray(frame[1:-2])
        body[at - 1 : at + 1] = code
        return Verdict(REWRITE, "code-field", self._with_checksum(bytes(body), form), name, form)

    # ---- cloud -----------------------------------------------------------------------------

    def cloud(self, raw: bytes, direction: str = "", *, synthetic: bool = False, count: bool = True) -> Verdict:
        verdict = self._cloud(bytes(raw), direction, synthetic)
        if count:
            self.report.add("cloud", direction, verdict)
        return verdict

    def _cloud(self, raw: bytes, direction: str, synthetic: bool) -> Verdict:
        try:
            frame = self.codec.parse_frame(raw)
        except self.codec.Pl31Error:
            return Verdict(DROP, "cloud-length-or-crc", None, "unparsed")
        inner = label(frame.payload) if frame.payload else "none"
        name = f"{frame.type} {inner}" if frame.type.isascii() and re.fullmatch(r"[*A-Z-]{1,10}", frame.type) else "unknown-type"

        def drop(rule: str) -> Verdict:
            return Verdict(DROP, rule, None, name)

        if frame.type.startswith("*"):
            return drop("cloud-encrypted")
        if self.own_ids is not None and (frame.panel_id or "").upper() not in self.own_ids:
            return drop("cloud-foreign-id")
        if frame.type in CLOUD_TYPES_REBUILT:
            if frame.trailer:
                return drop("cloud-trailer-unknown")
            inner_verdict = self._uart(frame.payload, synthetic)
            self.report.add("cloud-inner", direction, inner_verdict)
            if not inner_verdict.kept:
                return drop("inner:" + inner_verdict.rule)
            out = self.codec.build_frame(frame.type, frame.msg_id, fixture.ACCOUNT, fixture.PANEL_ID, inner_verdict.out)
        elif frame.type in CLOUD_TYPES_BARE:
            if frame.payload:
                return drop("cloud-payload-not-understood")
            trailer = frame.trailer
            if trailer:
                if self.dc09.parse_timestamp(trailer) is None:
                    return drop("cloud-trailer-unknown")
                trailer = fixture.TIMESTAMP  # times inside frames are rebased to one fixed moment
            span = f'"{frame.type}"{frame.msg_id:04d}L{fixture.ACCOUNT}#{fixture.PANEL_ID}[]'.encode("ascii") + trailer
            out = b"\x0a" + f"{self.codec.crc16_arc(span):04X}{len(span):04X}".encode("ascii") + span + b"\x0d"
        else:
            return drop("cloud-type-not-allowed")
        back = self.codec.parse_frame(out)
        if (back.type, back.msg_id, back.panel_id, back.account) != (frame.type, frame.msg_id, fixture.PANEL_ID, fixture.ACCOUNT):
            return drop("cloud-rebuild-mismatch")
        return Verdict(REWRITE, "rebuilt-under-fake-id", out, name)

    # ---- HTTP (section 6.4): rebuilt from parsed fields, never copied ----------------------------

    def update_query(self, query: str) -> Verdict:
        """The legacy update.php query string. Unknown key: the whole export fails (ValueError)."""
        pairs = urllib.parse.parse_qsl(query, keep_blank_values=True, strict_parsing=False)
        for key, _ in pairs:
            if key not in UPDATE_QUERY_KEYS:
                self.report.note("http", "update-request-unknown-key")
                raise ValueError("update.php request carries a key that is not on the allowlist")
        clean = {}
        for key, value in pairs:
            if key == "serial":
                clean[key] = fixture.PANEL_ID.lower()
            elif key == "id":
                clean[key] = fixture.PANEL_ID
            elif key == "account":
                clean[key] = fixture.ACCOUNT
            elif re.fullmatch(r"[0-9]{0,4}", value):
                clean[key] = value
            else:
                clean[key] = ""
        out = urllib.parse.urlencode(clean).encode("ascii")
        verdict = Verdict(REWRITE, "update-request-rebuilt", out, "update.php request")
        self.report.add("http", "tx", verdict)
        return verdict

    def keepalive_body(self, body: bytes) -> Verdict:
        """The JSON keep-alive body. Rebuilt by the reference builder; only its shape is checked."""
        try:
            parsed = json.loads(body.decode("ascii"))
        except (UnicodeDecodeError, ValueError):
            parsed = None
        if not isinstance(parsed, dict) or any(key not in KEEPALIVE_BODY_KEYS for key in parsed):
            self.report.note("http", "update-request-unknown-key")
            raise ValueError("keep-alive body is not the known shape")
        keepalive = oracle.mod("pl31.keepalive")
        real = keepalive.os.urandom
        keepalive.os.urandom = lambda n: fixture.TOKEN_BYTES[:n]
        try:
            out = keepalive.build_body(fixture.PANEL_ID)
        finally:
            keepalive.os.urandom = real
        verdict = Verdict(REWRITE, "update-request-rebuilt", out, "update.php request")
        self.report.add("http", "tx", verdict)
        return verdict

    def update_reply(self, text: str) -> Verdict:
        """The 'key =value&' reply text. Only four keys, with short numbers or known words."""
        session = oracle.mod("pl31.session")
        name = "update.php reply"
        parsed = session.parse_update_reply(text)
        kept = []
        for key in UPDATE_REPLY_KEYS:
            if key not in parsed:
                continue
            value = parsed[key]
            if not (re.fullmatch(r"[0-9]{1,6}", value) or value in UPDATE_REPLY_WORDS):
                verdict = Verdict(DROP, "update-reply-value", None, name)
                self.report.add("http", "rx", verdict)
                return verdict
            kept.append(f"{key} ={value}")
        if not kept:
            verdict = Verdict(DROP, "update-reply-no-known-key", None, name)
        else:
            rule = "update-reply-rebuilt" if len(kept) == len(parsed) else "update-reply-keys-removed"
            verdict = Verdict(REWRITE, rule, ("&".join(kept) + "&").encode("ascii"), name)
        self.report.add("http", "rx", verdict)
        return verdict

    def film_request(self, body: bytes) -> Verdict:
        """A pir_film.php body: headers rebuilt under the fake serial, data replaced by filler."""
        name = "pir_film.php request"

        def done(verdict: Verdict) -> Verdict:
            self.report.add("http", "tx", verdict)
            return verdict

        marker = body.find(b"\r\ndata: ")
        end = body.find(b"\r\n", marker + 2) if marker >= 0 else -1
        if marker < 0 or end < 0:
            return done(Verdict(DROP, "film-headers-unparsed", None, name))
        fields: dict[str, str] = {}
        for line in body[:end].split(b"\r\n"):
            key, sep, value = line.partition(b": ")
            try:
                key_text, value_text = key.decode("ascii"), value.decode("ascii")
            except UnicodeDecodeError:
                return done(Verdict(DROP, "film-headers-unparsed", None, name))
            if not sep or key_text not in FILM_HEADER_KEYS or key_text in fields:
                return done(Verdict(DROP, "film-header-unknown-key", None, name))
            fields[key_text] = value_text
        if tuple(fields) != FILM_HEADER_KEYS:
            return done(Verdict(DROP, "film-header-unknown-key", None, name))
        for key, value in fields.items():
            if key != "serial" and not (re.fullmatch(r"[0-9]{1,6}", value) or value in FILM_WORDS):
                return done(Verdict(DROP, "film-header-value", None, name))
        data = body[end + 2 :]
        if not data.endswith(b"\r\n") or len(data) - 2 != int(fields["data"]):
            return done(Verdict(DROP, "film-length", None, name))
        try:
            out = self.film.film_body(
                fixture.PANEL_ID, int(fields["camera"]), int(fields["index"]), int(fields["filesCount"]),
                fixture.pattern(int(fields["data"]), seed=int(fields["index"])), fields["fileType"], fields["filmType"],
            )
        except ValueError:
            return done(Verdict(DROP, "film-header-value", None, name))
        return done(Verdict(REWRITE, "film-rebuilt-with-filler", out, name))

    def film_reply(self, text: str) -> Verdict:
        name = "pir_film.php reply"
        ok = re.fullmatch(r"[0-9]{1,2}( [A-Za-z]{1,12}){0,3}", text.strip()) is not None
        verdict = Verdict(KEEP, "film-reply-status-token", text.strip().encode("ascii"), name) if ok else Verdict(DROP, "film-reply-not-a-status", None, name)
        self.report.add("http", "rx", verdict)
        return verdict


def reviewed_settings() -> tuple[frozenset[int], frozenset[int]]:
    """Setting indexes that pass as they are, and tables that hold one small number per zone.

    Both come from the reference's own index map for the PowerMaster-30: whole-byte numeric
    settings that the reference marks verified. The indexes are delays, volumes and switches.
    The tables say what each zone is (its type, its name, its chime), which is the layout of the
    house: a capture never supplies their values, they are replaced by a count.
    """
    path = oracle.MAP_DIR / f"b0_index_pmax_{oracle.PM30[0]}_{oracle.PM30[1]}.json"
    entries = json.loads(path.read_text())
    indexes = {e["index"] for e in entries.values() if e.get("verified") and e.get("kind") == "scalar"}
    tables = {e["index"] for e in entries.values() if e.get("verified") and e.get("kind") == "table"}
    return frozenset(indexes), frozenset(tables)


# ---------------------------------------------------------------------------------------------
# proof (section 6.5)


class Leak(AssertionError):
    """Scrubbed output still holds something it must not."""


_leak: list = []


def leak_guard():
    """tools/leak_check.py as a module: the denylist and every form of a value live there, once."""
    if not _leak:
        spec = importlib.util.spec_from_file_location("visonic_leak_check", oracle.REPO / "tools" / "leak_check.py")
        module = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = module
        spec.loader.exec_module(module)
        _leak.append(module)
    return _leak[0]


def denylist_patterns(path: Path | None = None) -> list:
    """The rules for the proof: every form of every denylist line, without the guard's limits.

    Raises Leak when the denylist is missing, unreadable or empty: nothing is called clean then.
    """
    leak = leak_guard()
    try:
        return leak.load_rules(path, strict=True)
    except leak.Refuse as err:
        raise Leak(f"{err}: refusing to call anything clean") from None


def denylist_values(path: Path | None = None) -> list[str]:
    """The denylist lines, for comparing an id with them. Never printed."""
    leak = leak_guard()
    try:
        return [value for _number, value in leak.load_denylist(path)]
    except leak.Refuse:
        return []


def scan(data: bytes, rules=None, what: str = "output") -> None:
    """Raise Leak when ``data`` holds a denylist value in any known form."""
    rules = denylist_patterns() if rules is None else rules
    for number, form in leak_guard().scan_bytes(bytes(data), rules):
        raise Leak(f"denylist line {number} ({form}) found in {what}")


def proof(scrubber: Scrubber, records: list[dict], rules=None, what: str = "output") -> None:
    """Structural checks on output that has been parsed again (6.5 item 3), then the denylist scan.

    Each record is a dict with ``kind`` ("uart", "cloud" or "http"), ``data`` (bytes) and an
    optional ``synthetic`` flag.
    """
    blob = bytearray()
    for record in records:
        data, synthetic = record["data"], bool(record.get("synthetic"))
        blob += data + b"\n" + data.hex().encode() + b"\n"
        if (fixture.JPEG_MAGIC in data or fixture.RIFF_MAGIC in data) and not record.get("media_ok"):
            raise Leak(f"picture or audio signature in {what}")
        if record["kind"] == "uart":
            verdict = scrubber._uart(data, synthetic)
            if verdict.action != KEEP:
                raise Leak(f"{what} holds a UART frame the rules do not pass as it stands ({verdict.rule})")
        elif record["kind"] == "cloud":
            frame = scrubber.codec.parse_frame(data)
            if frame.panel_id != fixture.PANEL_ID and not synthetic:
                raise Leak(f"{what} holds a cloud frame without the fake panel id")
            if frame.type in CLOUD_TYPES_REBUILT:
                verdict = scrubber._uart(frame.payload, synthetic)
                if verdict.action != KEEP:
                    raise Leak(f"{what} holds a cloud frame whose inner frame fails ({verdict.rule})")
    scan(bytes(blob), rules, what)

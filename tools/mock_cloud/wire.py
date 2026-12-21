# Mirrors in part the reference tree's pl31 uplink and its test fakes.
"""Strict codec for the cloud session channel (plain TCP).

Written fresh for the mock. It does not import the reference client, so a
differential test can compare the two. See docs/design/mock-cloud.md.

Session frame:
    LF | CRC (4 hex) | LEN (4 hex) | "TYPE" | ID (4 digits) | [R<rcv>] L<account> #<panel> | [ payload ] | CR
CRC-16/ARC and LEN cover every byte after the 9 byte header up to, not
including, the final CR.

Panel frame (tunnelled as the payload):
    0D | class | data... | checksum | 0A
"""
from __future__ import annotations

import re
from dataclasses import dataclass

LF = 0x0A
CR = 0x0D
HEADER_LEN = 9
MAX_SPAN = 0x400
MSG_ID_MAX = 9999

VIS_BBA = "VIS-BBA"
VIS_ACK = "VIS-ACK"
REFUSAL = "DUH"
NEG_ACK = "NAK"

ACK_PLAIN = bytes.fromhex("0d02fd0a")
ACK_PLINK = bytes.fromhex("0d0243ba0a")
HELLO = bytes.fromhex("0d06f90a")
HANGUP = bytes.fromhex("0d ad 0a 00 00 00 00 00 00 00 00 00 43 05 0a")

_HEX4 = re.compile(rb"[0-9A-Fa-f]{4}")
_UPPER4 = re.compile(rb"[0-9A-F]{4}")
_DEC4 = re.compile(rb"[0-9]{4}")
_IDENT = re.compile(r"(?:R(?P<receiver>[^L#\[]*))?L(?P<account>[^#\[]*)#(?P<panel>[^\[]*)")


def _crc_table() -> list[int]:
    out = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
        out.append(c)
    return out


_TABLE = _crc_table()


def crc16_arc(data: bytes) -> int:
    """CRC-16/ARC: reflected 0x8005, start 0, no final xor."""
    crc = 0
    for b in data:
        crc = (crc >> 8) ^ _TABLE[(crc ^ b) & 0xFF]
    return crc


def next_id(msg_id: int) -> int:
    """The id after msg_id. 9999 wraps to 0001, zero is never used."""
    return 1 if msg_id >= MSG_ID_MAX else msg_id + 1


def id_distance(a: int, b: int) -> int:
    """Steps forward from b to a on the 1..9999 circle."""
    return (a - b) % MSG_ID_MAX


class FrameError(ValueError):
    """A session frame that breaks a framing rule. code is a short stable name."""

    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code = code
        self.detail = detail


@dataclass(frozen=True)
class Frame:
    """One decoded session frame."""

    kind: str
    msg_id: int
    receiver: str | None
    account: str | None
    panel_id: str | None
    payload: bytes
    trailer: bytes
    raw: bytes
    upper_header: bool = True

    @property
    def sealed(self) -> bool:
        return self.kind.startswith("*")

    @property
    def panel_class(self) -> int | None:
        """The class byte of a tunnelled panel frame, if the payload looks like one."""
        if len(self.payload) >= 2 and self.payload[0] == 0x0D:
            return self.payload[1]
        return None


def build(kind: str, msg_id: int, account: str, panel_id: str, payload: bytes = b"", *,
          receiver: str | None = None, trailer: bytes = b"", close: bool = True) -> bytes:
    """Build one frame. close=False leaves out the ']' (the sealed form has none)."""
    ident = (f"R{receiver}" if receiver is not None else "") + f"L{account}#{panel_id}"
    span = f'"{kind}"{msg_id:04d}{ident}['.encode("ascii") + bytes(payload) + (b"]" if close else b"") + bytes(trailer)
    return bytes([LF]) + f"{crc16_arc(span):04X}{len(span):04X}".encode("ascii") + span + bytes([CR])


def build_neg_ack(stamp: bytes) -> bytes:
    """The clear negative acknowledgement that carries the receiver's time.

    Layout as the reference client's tests expect it (tests/pl31/test_codec.py:50).
    """
    span = b'"NAK"0000R0L0A0[]' + stamp
    return bytes([LF]) + f"{crc16_arc(span):04X}{len(span):04X}".encode("ascii") + span + bytes([CR])


def parse(raw: bytes) -> Frame:
    """Decode one complete frame. Raises FrameError with the first rule broken."""
    raw = bytes(raw)
    if len(raw) < HEADER_LEN + 2 or raw[0] != LF or raw[-1] != CR:
        raise FrameError("bad_delimiters")
    if not (_HEX4.fullmatch(raw[1:5]) and _HEX4.fullmatch(raw[5:9])):
        raise FrameError("bad_header")
    upper = bool(_UPPER4.fullmatch(raw[1:5]) and _UPPER4.fullmatch(raw[5:9]))
    span = raw[HEADER_LEN:-1]
    length = int(raw[5:9], 16)
    if length != len(span):
        raise FrameError("bad_length", f"declared {length}, span {len(span)}")
    want = crc16_arc(span)
    if want != int(raw[1:5], 16):
        raise FrameError("bad_crc", f"declared {raw[1:5].decode()}, computed {want:04X}")
    if span[:1] != b'"':
        raise FrameError("no_type")
    q = span.find(b'"', 1)
    if q < 2:
        raise FrameError("no_type")
    try:
        kind = span[1:q].decode("ascii")
    except UnicodeDecodeError:
        raise FrameError("no_type") from None
    if not _DEC4.fullmatch(span[q + 1:q + 5]):
        raise FrameError("bad_msg_id")
    msg_id = int(span[q + 1:q + 5])
    ob = span.find(b"[", q + 5)
    if ob < 0:
        raise FrameError("no_bracket")
    try:
        ident = span[q + 5:ob].decode("ascii")
    except UnicodeDecodeError:
        raise FrameError("bad_ident") from None
    m = _IDENT.fullmatch(ident)
    if m is None and kind != NEG_ACK:
        raise FrameError("bad_ident")
    body = span[ob + 1:]
    trailer = b""
    if kind.startswith("VIS-"):
        if not body.endswith(b"]"):
            raise FrameError("no_close_bracket")
        payload = body[:-1]
    elif body.startswith(b"]"):
        payload, trailer = b"", body[1:]
    elif body.endswith(b"]"):
        payload = body[:-1]
    elif kind.startswith("*"):
        payload = body  # the sealed form as the reference builds it: hex text and no closing bracket
    else:
        raise FrameError("no_close_bracket")
    return Frame(kind, msg_id, m.group("receiver") if m else None, m.group("account") if m else None,
                 m.group("panel") if m else None, payload, trailer, raw, upper)


class Splitter:
    """Cut a TCP byte stream into frames, strictly.

    feed() returns a list of ("frame", Frame) and ("error", code, bytes). After
    one error the splitter is out of step. It then skips bytes without more
    errors until a whole valid frame is found, so one bad frame gives one error.
    """

    def __init__(self) -> None:
        self._buf = bytearray()
        self._lost = False

    @property
    def pending(self) -> int:
        return len(self._buf)

    def _error(self, out: list, code: str, data: bytes) -> None:
        if not self._lost:
            out.append(("error", code, bytes(data)))
        self._lost = True

    def flush(self) -> list:
        """Give up on a partial frame (the caller's timer decided it will never complete)."""
        out: list = []
        if self._buf:
            self._error(out, "bad_length", bytes(self._buf))
            self._buf.clear()
        self._lost = False
        return out

    def feed(self, data: bytes) -> list:
        self._buf.extend(data)
        out: list = []
        while self._buf:
            if self._buf[0] != LF:
                i = self._buf.find(LF)
                junk = bytes(self._buf if i < 0 else self._buf[:i])
                self._error(out, "junk_bytes", junk)
                del self._buf[:len(junk)]
                continue
            if len(self._buf) < HEADER_LEN + 1:
                break
            head = bytes(self._buf[1:9])
            if not (_HEX4.fullmatch(head[:4]) and _HEX4.fullmatch(head[4:])) or self._buf[HEADER_LEN] != 0x22:
                self._error(out, "bad_header", bytes(self._buf[:HEADER_LEN + 1]))
                del self._buf[:1]
                continue
            length = int(head[4:], 16)
            if length < 2 or length > MAX_SPAN:
                self._error(out, "bad_length", bytes(self._buf[:HEADER_LEN + 1]))
                del self._buf[:1]
                continue
            total = HEADER_LEN + length + 1
            if len(self._buf) < total:
                break
            cand = bytes(self._buf[:total])
            try:
                frame = parse(cand)
            except FrameError as ex:
                if cand[-1] == CR and ex.code == "bad_crc":
                    # delimiters line up, so this is one whole frame with a bad CRC
                    self._error(out, "bad_crc", cand)
                    del self._buf[:total]
                    self._lost = False
                else:
                    self._error(out, ex.code if cand[-1] == CR else "bad_length", cand)
                    del self._buf[:1]
                continue
            self._lost = False
            out.append(("frame", frame))
            del self._buf[:total]
        return out


# ---------------------------------------------------------------- panel frames

def panel_checksum(body: bytes) -> int:
    """Checksum over class and data: 0xFF minus (sum mod 0xFF), with 0xFF sent as 0."""
    cs = 0xFF - (sum(body) % 0xFF)
    return 0 if cs == 0xFF else cs


def panel_frame(class_and_data: bytes, form: str = "standard") -> bytes:
    """0D, class and data, checksum, 0A. form picks the checksum: standard, plus_one or minus_one."""
    body = bytes(class_and_data)
    cs = (panel_checksum(body) + {"standard": 0, "plus_one": 1, "minus_one": -1}[form]) & 0xFF
    return b"\x0d" + body + bytes([cs, 0x0A])


def checksum_form(frame: bytes) -> str | None:
    """Which checksum a panel frame carries: standard, plus_one, minus_one, or None for anything else.

    A panel sends the standard value or the value one higher. The reference client's reader takes
    those two and the value one lower (codec.py:377-387), and its uplink passes a reply on with
    the checksum it came with (arbiter.py:639-647). So all three are what a client may send.
    """
    if len(frame) < 4 or frame[0] != 0x0D or frame[-1] != 0x0A:
        return None
    want, got = panel_checksum(frame[1:-2]), frame[-2]
    if got == want:
        return "standard"
    if got == (want + 1) & 0xFF:
        return "plus_one"
    if got == (want - 1) & 0xFF:
        return "minus_one"
    return None


def panel_frame_exact(frame: bytes) -> bool:
    """True for 0D .. checksum 0A with the standard checksum."""
    return checksum_form(frame) == "standard"


def is_canonical_ack(payload: bytes) -> bool:
    return payload in (ACK_PLAIN, ACK_PLINK)


def ack_for(payload: bytes) -> bytes:
    """The acknowledgement the service sends for a tunnelled frame: the long form from class 0x40 up."""
    return ACK_PLINK if len(payload) > 1 and payload[1] >= 0x40 else ACK_PLAIN


# How long a frame of each class is, as a reader of the panel's serial line has to know it to cut
# the byte stream into frames. A client only ever forwards what such a reader gave it.
#   SHORT: the frame ends at the first 0A from the fourth byte on.
#   FIXED: a fixed length.
#   3F and B0 carry a length byte. A 3F frame may end up to three bytes early.
_SHORT = frozenset({0x02, 0x06, 0x07, 0x08, 0x0B, 0x0F, 0x1F})
_FIXED = {0x22: 14, 0x25: 14, 0x33: 14, 0x3C: 14, 0xA0: 15, 0xA3: 15, 0xA5: 15, 0xA6: 15, 0xA7: 15, 0xAB: 15, 0xAC: 15, 0xAD: 15,
          0xE0: 11, 0xE1: 7}
PANEL_MAX = 0xF0


def single_panel_frame(payload: bytes) -> str | None:
    """None when payload is one whole panel frame, else why not.

    One whole frame means: a reader of the panel's line would cut exactly these bytes out as one
    frame. The checksum may be in any of the three forms of checksum_form. A payload that holds a
    second frame, or one whose length does not fit its class, is not one frame.
    """
    n = len(payload)
    if n < 4 or n > PANEL_MAX or payload[0] != 0x0D or payload[-1] != 0x0A:
        return "not a panel frame"
    cls = payload[1]
    if cls in (0x00, 0xFD):
        return "not a panel frame"
    if cls == 0xF4:
        return None  # image frames carry their own check; they are refused by class anyway
    if cls in _SHORT:
        if payload.find(b"\x0a", 3) != n - 1:
            return f"class {cls:02x} ends at its first 0a, and this payload goes on after it"
    elif cls in _FIXED:
        if n != _FIXED[cls]:
            return f"class {cls:02x} is {n} bytes, not {_FIXED[cls]}"
    elif cls == 0xB0:
        if n < 8 or n != 8 + payload[4]:
            return f"class b0 length byte does not match {n} bytes"
    elif cls == 0x3F:
        full = 7 + payload[4] if n > 4 else -1
        if full > PANEL_MAX or n not in (full, full - 1, full - 2, full - 3):
            return f"class 3f length byte does not match {n} bytes"
        for k in range(max(3, full - 4), n - 1):  # an earlier end that also checks out would be the frame
            if payload[k] == 0x0A and checksum_form(payload[:k + 1]) is not None:
                return "class 3f holds a shorter frame"
    elif cls == 0xC0:
        if n != 5 + payload[2]:
            return f"class c0 length byte does not match {n} bytes"
    else:
        # A class with no known length ends at the first 0a that gives the standard checksum.
        for k in range(3, n - 1):
            if payload[k] == 0x0A and checksum_form(payload[:k + 1]) == "standard":
                return f"class {cls:02x} holds a shorter frame"
        return None if checksum_form(payload) == "standard" else "checksum"
    if checksum_form(payload) is None:
        return "checksum"
    return None


# ---------------------------------------------------------------- B0 requests and replies

B0_ASK_LIST = 0x17
B0_SETTINGS = 0x35
B0_TABLE = 0x42
B0_INVALID = 0x06


def _b0_data(frame: bytes) -> bytes | None:
    """The bytes the length byte of a B0 frame covers, None when the frame is too short for them."""
    if len(frame) < 6:
        return None
    data = frame[5:5 + frame[4]]
    return data if len(data) == frame[4] else None


def _pairs(raw: bytes) -> list[int]:
    return [raw[i] | raw[i + 1] << 8 for i in range(0, len(raw) - 1, 2)]


def b0_records(frame: bytes) -> list[bytes] | None:
    """Record payloads of a B0 reply (each record: 3 bytes, a length, then that many bytes)."""
    data = _b0_data(frame)
    if data is None:
        return None
    out, pos = [], 0
    while pos + 4 <= len(data):
        stop = pos + 4 + data[pos + 3]
        if stop > len(data):
            break
        out.append(bytes(data[pos + 4:stop]))
        pos = stop
    return out or None


def b0_asked(request: bytes) -> tuple[str, object] | None:
    """What a B0 read asks for, from its one record: a kind and the items.

    ("indexes", set) for a settings read (35): two bytes per setting index.
    ("range", (table, first, last)) for a table read (42) whose record starts 02 and has six bytes.
    ("tables", set) for a table read of any other shape: two bytes per table.
    ("subs", set) for an ask-list (17): one byte per sub-command.
    None when the request has no such record.
    """
    data = _b0_data(request)
    if data is None or len(data) < 5 or data[1] != 0xFF or data[2] != 0x08:
        return None
    items = data[5:5 + data[4]]
    if len(items) != data[4] or not items:
        return None
    sub = request[3]
    if sub == B0_SETTINGS:
        return ("indexes", frozenset(_pairs(items))) if len(items) % 2 == 0 else None
    if sub == B0_TABLE:
        if data[0] == 0x02 and len(items) == 6:
            table, first, last = _pairs(items)
            return "range", (table, first, last)
        return ("tables", frozenset(_pairs(items))) if len(items) % 2 == 0 else None
    if sub == B0_ASK_LIST:
        return "subs", frozenset(items)
    return None


def b0_asked_indexes(request: bytes) -> frozenset[int] | None:
    """The setting indexes a B0 35 read lists, None when the request has another shape."""
    if len(request) < 6 or request[1] != 0xB0 or request[3] != B0_SETTINGS:
        return None
    asked = b0_asked(request)
    return asked[1] if asked is not None and asked[0] == "indexes" else None  # type: ignore[return-value]


def settings_in(frame: bytes) -> frozenset[int]:
    """The setting indexes a B0 35 reply holds a value for (a record with nothing after its three head bytes holds none)."""
    if len(frame) < 5 or frame[1] != 0xB0 or frame[2] not in (0x02, 0x03) or frame[3] != B0_SETTINGS:
        return frozenset()
    return frozenset(r[0] | r[1] << 8 for r in b0_records(frame) or [] if len(r) > 3)


def carries_setting_data(request: bytes, frame: bytes) -> bool:
    """True when frame is a B0 35 reply that holds a setting the request listed, with data in it.

    A record is the two index bytes, one more byte, then the value. A record with nothing
    after those three bytes names the setting and gives none of it away.
    """
    asked = b0_asked_indexes(request)
    return asked is not None and bool(settings_in(frame) & asked)


# Setting indexes that hold a code, a password or a key (arbiter.py:59-61).
CODE_INDEXES = frozenset({0x08, 0x0F, 0x1F, 0x3F, 0x40, 0x54, 0x55, 0x56, 0x82, 0x83, 0x9F, 0xA2, 0xAA, 0xE5, 0x11D, 0x13D})


def _b0_reply_fits(request: bytes, frame: bytes) -> str | None:
    """A B0 02 or 03 frame against a B0 request. None when it answers it, else why not."""
    asked_sub, sub = request[3], frame[3]
    if sub == B0_INVALID:
        return None  # the panel's "no such command"
    asked = b0_asked(request)
    records = b0_records(frame)
    if sub == B0_SETTINGS:
        if records is None or any(len(r) < 2 for r in records):
            return "b0 35 reply does not split into records"
        got = {r[0] | r[1] << 8 for r in records}
        if asked_sub == B0_SETTINGS and asked is not None:
            return None if got <= asked[1] else "b0 35 reply carries a setting that was not asked for"  # type: ignore[operator]
        if got & CODE_INDEXES:
            return "b0 35 reply carries a code-bearing setting that was not asked for"
    if asked_sub == B0_ASK_LIST:
        if asked is None or sub in asked[1]:  # type: ignore[operator]
            return None
        return f"b0 sub-command {sub:02x} is not on the ask-list"
    if sub != asked_sub:
        return f"b0 sub-command {sub:02x} was not asked for"
    if asked is None or records is None or asked_sub != B0_TABLE or frame[2] == 0x02:
        return None  # other sub-commands, and the chunked 02 form, are matched by sub-command alone
    if any(len(r) < 2 for r in records):
        return "b0 42 reply does not split into records"
    if asked[0] == "tables":
        ok = all((r[0] | r[1] << 8) in asked[1] for r in records)  # type: ignore[operator]
        return None if ok else "b0 42 reply is for a table that was not asked for"
    table, first, last = asked[1]  # type: ignore[misc]
    for r in records:
        if (r[0] | r[1] << 8) != table:
            return "b0 42 reply is for a table that was not asked for"
        if len(r) >= 14:
            r_first, count = r[10] | r[11] << 8, r[12] | r[13] << 8
            if count and (r_first > last or r_first + count - 1 < first):
                return "b0 42 reply is for elements outside the range asked for"
    return None


def reply_fits(request: bytes, frame: bytes) -> str | None:
    """None when frame is a reply of the kind the request asks for, else why not.

    This is the reference client's own test of what it passes on (arbiter.py:209-264), written
    apart from it. A differential test holds the two to the same answer for every pair it tries.
    """
    req, cls = request[1], frame[1]
    if cls == 0x08:
        return None  # access denied answers anything
    if req in (0xA2, 0xA1):
        return None if cls == 0xA5 else f"class {cls:02x} does not answer {req:02x}"
    if req == 0xB0:
        if cls != 0xB0 or len(frame) < 4 or frame[2] not in (0x02, 0x03) or len(request) < 4:
            return f"class {cls:02x} does not answer b0"
        return _b0_reply_fits(request, frame)
    if req == 0xAD:
        return None if cls == 0xAD else f"class {cls:02x} does not answer ad"
    if req in (0x09, 0x24):
        return None if cls == 0x3C else f"class {cls:02x} does not answer {req:02x}"
    if req == 0x3E:
        if cls != 0x3F or len(frame) < 5 or len(request) < 5:
            return f"class {cls:02x} does not answer 3e"
        return None if frame[2:5] == request[2:5] else "3f reply is for another address or length"
    return f"request {req:02x} takes no reply"

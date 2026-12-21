# Derived from pyvisonic 4.1.6 (py_types_receiving.py, py_types_sending.py); the settings frames mirror the reference tree (panel_config/frames.py, direct/pl31/codec.py).
"""Panel serial frame rules for the bench decoder.

A frame on the panel link is::

    0D <type> <body...> [43] <checksum> 0A

The bytes 0D and 0A are ordinary values inside a body, so nothing here ever cuts a
stream at the first 0A. Lengths come from the type wherever the protocol fixes them:

* type up to 1F: no body. 4 bytes, or 5 with the 43 marker.
* 3B, 3D, 3F, B0: ``f1 f2 len data[len]``.
* F4 (camera): ``0D F4 sub b3 b4 len data[len] crcL crcH 0A``, so 9 + len. The fixed
  forms are 01 (9), 07 and 10 (13, sent by the master) and 15 (12).
* everything else: 10 body bytes, so 14 bytes, or 15 from A0 up (the 43 marker).

Standard library only. This file talks to nothing: it only looks at bytes.
"""

from __future__ import annotations

START = 0x0D
END = 0x0A
TRAILER = 0x43

SHORT_MAX = 0x1F
TRAILER_MIN = 0xA0
VARIABLE_TYPES = frozenset({0x3B, 0x3D, 0x3F, 0xB0})
FIXED_BODY = 10
MAX_FRAME = 2 + 3 + 0xFF + 3

# Total length of the F4 forms whose size never changes.
F4_FIXED = {0x01: 9, 0x07: 13, 0x10: 13, 0x15: 12}
# Types with a length of their own that the general rule would get wrong.
ODD_FIXED = {0xE0: 11, 0xE1: 7, 0xF1: 9}
# A 3F reply may stop a few bytes early on some panels.
FLEXIBLE = {0x3F: 5}

# What each type is called. "p" = the panel sends it, "m" = the master sends it.
TYPE_NAMES = {
    0x02: ("ack", "pm"),
    0x06: ("timeout", "p"),
    0x07: ("unknown 07", "p"),
    0x08: ("access denied", "p"),
    0x09: ("bump (ask for panel info)", "m"),
    0x0A: ("start", "m"),
    0x0B: ("stop", "pm"),
    0x0F: ("exit download", "pm"),
    0x1F: ("unknown 1f", "p"),
    0x22: ("panel info (old panels)", "p"),
    0x24: ("start download", "m"),
    0x25: ("download retry", "p"),
    0x33: ("download settings", "p"),
    0x3C: ("panel info", "p"),
    0x3D: ("eprom write", "m"),
    0x3E: ("eprom read request", "m"),
    0x3F: ("eprom data block", "p"),
    0x46: ("set time", "m"),
    0x5A: ("get serial type", "m"),
    0xA0: ("event log", "pm"),
    0xA1: ("arm, disarm or mute", "m"),
    0xA2: ("status request", "m"),
    0xA3: ("zone names", "pm"),
    0xA4: ("switch data", "m"),
    0xA5: ("status update", "p"),
    0xA6: ("zone types", "pm"),
    0xA7: ("panel status change", "p"),
    0xAA: ("bypass", "m"),
    0xAB: ("powerlink", "pm"),
    0xAC: ("switch names", "pm"),
    0xAD: ("image management", "pm"),
    0xB0: ("powermaster", "pm"),
    0xC0: ("redirect", "p"),
    0xE0: ("proxy", "p"),
    0xE1: ("bridge command", "m"),
    0xF1: ("unknown f1", "p"),
    0xF4: ("camera image", "pm"),
}

AB_NAMES = {0x01: "time", 0x03: "alive", 0x06: "restore", 0x0A: "enrol"}
F4_NAMES = {0x01: "image marker", 0x03: "image header", 0x05: "image data", 0x07: "image ack",
            0x10: "image next", 0x15: "image keep-alive"}
B0_TYPE_NAMES = {0x00: "write", 0x01: "request", 0x02: "page", 0x03: "reply", 0x04: "delete"}

# Classes that only one side sends. Used to tell which wire is which.
PANEL_ONLY = ("a5", "a7", "3c", "3f", "b0 03", "b0 02", "f4 01", "f4 03", "f4 05", "f4 15", "08", "25", "33")
MASTER_ONLY = ("a2", "a1", "aa", "3e", "24", "09", "b0 01", "b0 00", "b0 04", "f4 07", "f4 10", "46", "5a")


def checksum(body) -> int:
    """Checksum of the bytes between 0D and the checksum byte."""
    cs = 0xFF - (sum(body) % 0xFF)
    return 0x00 if cs == 0xFF else cs


def checksum_form(frame: bytes) -> str:
    """Which checksum form a complete frame uses: std, plus1, minus1 or bad."""
    body, found = frame[1:-2], frame[-2]
    want = checksum(body)
    if found == want:
        return "std"
    if found == (want + 1) & 0xFF:
        return "plus1"
    if found == (want - 1) & 0xFF:
        return "minus1"
    return "bad"


def f4_crc(body) -> tuple:
    """CRC-16/CCITT (poly 0x1021, start 0) of an F4 body, as (low byte, high byte)."""
    crc = 0
    for value in body:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc & 0xFF, (crc >> 8) & 0xFF


def build(ftype: int, body: bytes = b"", plus_one: bool = False) -> bytes:
    """Build a frame from its type and body. The 43 marker is added from A0 up."""
    inner = bytes([ftype]) + bytes(body) + (bytes([TRAILER]) if ftype >= TRAILER_MIN else b"")
    cs = checksum(inner)
    if plus_one:
        cs = (cs + 1) & 0xFF
    return bytes([START]) + inner + bytes([cs, END])


def build_short(ftype: int, marker: bool = False, plus_one: bool = False) -> bytes:
    """A frame with no body, with or without the 43 marker (0D 02 FD 0A, 0D 02 43 BA 0A)."""
    inner = bytes([ftype]) + (bytes([TRAILER]) if marker else b"")
    cs = checksum(inner)
    if plus_one:
        cs = (cs + 1) & 0xFF
    return bytes([START]) + inner + bytes([cs, END])


def build_b0(f1: int, cmd: int, data: bytes, plus_one: bool = False) -> bytes:
    return build(0xB0, bytes([f1, cmd, len(data)]) + bytes(data), plus_one)


def build_f4(sub: int, b3: int, b4: int, data: bytes) -> bytes:
    """An F4 frame: 0D F4 sub b3 b4 len data crcL crcH 0A."""
    body = bytes([0xF4, sub, b3, b4, len(data)]) + bytes(data)
    lo, hi = f4_crc(body)
    return bytes([START]) + body + bytes([lo, hi, END])


ACK = build_short(0x02)
ACK_PL = build_short(0x02, marker=True)
ACK_PL_PLUS1 = build_short(0x02, marker=True, plus_one=True)
assert ACK == bytes.fromhex("0d02fd0a")
assert ACK_PL == bytes.fromhex("0d0243ba0a")
assert ACK_PL_PLUS1 == bytes.fromhex("0d0243bb0a")


def _sum_ok(frame: bytes) -> bool:
    return checksum_form(frame) != "bad"


def scan(buf, complete: bool = False):
    """Look for one frame at the head of ``buf``, which must start with 0D.

    Returns ``(status, length, how)``:

    * ``("frame", n, how)``: the first n bytes are a frame. ``how`` says how it was
      recognised: "sum" (length rule and checksum), "crc" (F4, CRC good), "crc-bad"
      (F4 with the right shape but a CRC that does not match: the panel sends these),
      "sum-bad" (right shape for its type, wrong checksum), "by-sum" (no length rule
      fitted, taken at the first 0A where the checksum validates).
    * ``("need", 0, "")``: more bytes are needed to decide.
    * ``("bad", 0, "")``: the 0D at the head does not start a frame.

    With ``complete`` set no more bytes will ever come, so "need" becomes "bad".
    """
    n = len(buf)
    need = ("bad", 0, "") if complete else ("need", 0, "")
    if n < 2:
        return need
    ftype = buf[1]
    if ftype in (0x00, 0xFD):
        return "bad", 0, ""

    if ftype == 0xF4:
        if n < 6:
            return need
        sub = buf[2]
        total = F4_FIXED.get(sub, 9 + buf[5])
        if total > MAX_FRAME:
            return "bad", 0, ""
        if n < total:
            return need
        if buf[total - 1] != END:
            return _by_checksum(buf, complete)
        frame = bytes(buf[:total])
        good = f4_crc(frame[1:-3]) == (frame[-3], frame[-2])
        return "frame", total, "crc" if good else "crc-bad"

    if ftype <= SHORT_MAX:
        if n < 4:
            return need
        if buf[3] == END and _sum_ok(bytes(buf[:4])):
            return "frame", 4, "sum"
        if buf[2] == TRAILER:
            if n < 5:
                return need
            if buf[4] == END and _sum_ok(bytes(buf[:5])):
                return "frame", 5, "sum"
        # A short type that carries a body after all (the panel sends a 07 like that).
        return _by_checksum(buf, complete, limit=32)

    if ftype in VARIABLE_TYPES:
        if n < 5:
            return need
        total = 2 + 3 + buf[4] + (1 if ftype >= TRAILER_MIN else 0) + 2
    elif ftype == 0xC0:
        if n < 3:
            return need
        total = 5 + buf[2]
    elif ftype in ODD_FIXED:
        total = ODD_FIXED[ftype]
    else:
        total = 2 + FIXED_BODY + (1 if ftype >= TRAILER_MIN else 0) + 2

    flexible = FLEXIBLE.get(ftype, 0)
    if flexible:
        for k in range(max(3, total - flexible + 1), min(n, total - 1)):
            if buf[k] == END and _sum_ok(bytes(buf[: k + 1])):
                return "frame", k + 1, "sum"
    if n < total:
        return need
    frame = bytes(buf[:total])
    if frame[-1] != END:
        return _by_checksum(buf, complete)
    if ftype == 0xF1 or _sum_ok(frame):
        return "frame", total, "sum"
    if ftype < TRAILER_MIN or frame[-3] == TRAILER:
        return "frame", total, "sum-bad"
    return _by_checksum(buf, complete)


def _by_checksum(buf, complete: bool, limit: int = 242):
    """Last resort: the first 0A at which the exact checksum validates."""
    n = min(len(buf), limit)
    for k in range(3, n):
        if buf[k] == END and checksum_form(bytes(buf[: k + 1])) == "std":
            return "frame", k + 1, "by-sum"
    if len(buf) >= limit or complete:
        return "bad", 0, ""
    return "need", 0, ""


def frame_class(frame: bytes) -> str:
    """Short class label of a frame, for example "a5 04", "b0 03 24", "f4 05", "02 (5)"."""
    ftype = frame[1]
    if ftype == 0x02:
        return "02 (%d)" % len(frame)
    if ftype == 0xB0 and len(frame) >= 6:
        return "b0 %02x %02x" % (frame[2], frame[3])
    if ftype in (0xAB, 0xAD, 0xF4) and len(frame) >= 5:
        return "%02x %02x" % (ftype, frame[2])
    if ftype == 0xA5 and len(frame) >= 6:
        return "a5 %02x" % frame[3]
    return "%02x" % ftype


def class_name(cls: str) -> str:
    """Words for a class label."""
    parts = cls.split()
    ftype = int(parts[0], 16)
    name = TYPE_NAMES.get(ftype, ("unknown", ""))[0]
    if ftype == 0xB0 and len(parts) >= 3:
        return "powermaster %s %s" % (B0_TYPE_NAMES.get(int(parts[1], 16), "type " + parts[1]), parts[2])
    if ftype == 0xAB and len(parts) >= 2:
        return "powerlink " + AB_NAMES.get(int(parts[1], 16), parts[1])
    if ftype == 0xF4 and len(parts) >= 2:
        return F4_NAMES.get(int(parts[1], 16), "camera " + parts[1])
    return name


def class_side(cls: str) -> str:
    """"p" if only the panel sends this class, "m" if only the master does, else ""."""
    for prefix in PANEL_ONLY:
        if cls == prefix or cls.startswith(prefix + " "):
            return "p"
    for prefix in MASTER_ONLY:
        if cls == prefix or cls.startswith(prefix + " "):
            return "m"
    return ""


def is_ack(frame: bytes) -> bool:
    return len(frame) in (4, 5) and frame[1] == 0x02


def b0_chunks(frame: bytes) -> list:
    """Split a B0 frame into its chunks: a list of (sequence, datasize, index, length, data).

    Returns an empty list when the frame is not chunked or does not parse cleanly.
    """
    if len(frame) < 9 or frame[1] != 0xB0:
        return []
    msg_type = frame[2]
    data = frame[2:-4]  # type, sub, len, chunks; the counter, 43, checksum and 0A are cut off
    out = []
    pos = 3
    while pos + 4 <= len(data) and (data[pos] == 0xFF or msg_type == 2):
        length = data[pos + 3]
        end = pos + 4 + length
        if end > len(data):
            return []
        out.append((data[pos], data[pos + 1], data[pos + 2], length, bytes(data[pos + 4 : end])))
        pos = end
    if pos != len(data):
        return []
    return out

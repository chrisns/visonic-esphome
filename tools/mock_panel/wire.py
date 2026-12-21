# Frame formats here follow pyvisonic 4.1.6; the cited file:line are in third_party/pyvisonic-4.1.6/src/pyvisonic.
"""Wire-level pieces of the mock panel: checksums, frame building, the reader for frames a
master sends, the image CRC, and a model of a UART read at the wrong baud rate.

Standard library only. No pyvisonic import.
"""

from __future__ import annotations

from dataclasses import dataclass

HEADER = 0x0D
FOOTER = 0x0A
TERMINAL = 0x43

BAUDS = (9600, 38400)


def byte_ns(baud: int) -> int:
    """Time of one 8N1 byte on the wire, rounded to a whole microsecond.

    Ten bit times. 1042 us at 9600 baud and 260 us at 38400.
    """
    return round(10 * 1_000_000 / baud) * 1000


# --------------------------------------------------------------------------- checksums
def checksum(payload: bytes) -> int:
    """The standard one-byte checksum (py_checksum.py:87-98)."""
    c = 0xFF - (sum(payload) % 0xFF)
    return 0x00 if c == 0xFF else c


def checksum_plus_one(payload: bytes) -> int:
    """The second form. It is always the standard value plus one (py_checksum.py:69-84)."""
    c = 256 - (sum(payload) % 255)
    return 1 if c == 256 else c


def frame(payload: bytes, plus_one: bool = False) -> bytes:
    cs = checksum_plus_one(payload) if plus_one else checksum(payload)
    return bytes([HEADER]) + payload + bytes([cs, FOOTER])


def crc16(body: bytes) -> tuple[int, int]:
    """CRC-16/CCITT, polynomial 0x1021, initial value 0, low byte first (py_utils.py:59-71)."""
    crc = 0
    for value in body:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc & 0xFF, (crc >> 8) & 0xFF


def f4_frame(body: bytes) -> bytes:
    """An image-class frame: 0d, the body from f4 on, CRC-16, 0a."""
    lo, hi = crc16(body)
    return bytes([HEADER]) + body + bytes([lo, hi, FOOTER])


def bcd(n: int) -> int:
    return ((n // 10) << 4) | (n % 10)


def from_bcd(b: int) -> int:
    return 10 * (b >> 4) + (b & 0x0F)


def hx(data: bytes) -> str:
    return bytes(data).hex()


# --------------------------------------------------------------------------- master frames
# Checksum verdicts for a frame from the master.
CS_STANDARD = "standard"
CS_PLUS_ONE = "plus_one"
CS_BAD = "bad"
CS_CRC16 = "crc16"

IMAGE_ACK_LEN = 13  # f4 07 and f4 10 are fixed at 13 bytes. Their body can hold 0a, so the
#                     length rule is the only safe way to find the end (capture inventory G, 2d).
FIXED_SHORT = 14    # 0d, type, 10 bytes, checksum, 0a: types 0x20 to 0x9f
FIXED_LONG = 15     # 0d, type, 10 bytes, 43, checksum, 0a: types 0xa0 and up
MAX_FRAME = 0xF0 + 8


@dataclass
class MasterFrame:
    data: bytes          # the whole frame, 0d to 0a
    start: int           # offset of the 0d in the bytes given to feed()
    end: int             # offset just past the 0a
    cs: str              # CS_STANDARD, CS_PLUS_ONE, CS_BAD or CS_CRC16

    @property
    def kind(self) -> int:
        return self.data[1]

    @property
    def payload(self) -> bytes:
        """Type byte to the last byte before the checksum."""
        return self.data[1:-3] if self.kind == 0xF4 else self.data[1:-2]

    @property
    def has_terminal(self) -> bool:
        return self.kind != 0xF4 and len(self.data) >= 5 and self.data[-3] == TERMINAL


def expected_length(buf: bytes | bytearray) -> int | None:
    """Total length of the frame that starts at buf[0], or None if more bytes are needed.

    Returns 0 for a type the panel does not know. Lengths go by type and, for three types,
    by a length byte. Nothing is ever split on a 0a.
    """
    if len(buf) < 2:
        return None
    t = buf[1]
    if t <= 0x1F:
        # No body. The PowerLink form carries a 43 before the checksum (0d 02 43 ba 0a).
        if len(buf) < 3:
            return None
        return 5 if buf[2] == TERMINAL else 4
    if t == 0x3D:
        # Raw write: address (2), length, data.
        return None if len(buf) < 5 else 7 + buf[4]
    if t == 0xB0:
        return None if len(buf) < 5 else 8 + buf[4]
    if t == 0xE1:
        return 7
    if t == 0xF4:
        if len(buf) < 3:
            return None
        return IMAGE_ACK_LEN if buf[2] in (0x07, 0x10) else 0
    if 0x20 <= t <= 0x9F:
        return FIXED_SHORT
    if 0xA0 <= t <= 0xEF:
        return FIXED_LONG
    return 0


# The fixed bytes of the command frames, from pyvisonic's send table (py_types_sending.py:52-98).
# None stands for a byte the sender fills in: a code, a mode, a zone, a rate.
_ANY = None
_SHAPES: dict[tuple[int, ...], list[int | None]] = {
    (0x24,): [0x24, 0, 0, _ANY, _ANY, 0, 0, 0, 0, 0, 0],
    (0xA1,): [0xA1, 0, 0, _ANY, _ANY, _ANY, _ANY, 0, 0, 0, 0, 0x43],
    (0xAB, 0x0A): [0xAB, 0x0A, 0, _ANY, _ANY, _ANY, 0, 0, 0, 0, 0, 0x43],
    (0xAD, 0x0B): [0xAD, 0x0B, _ANY, _ANY, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0x43],
    (0xB0, 0x00, 0x3E): [0xB0, 0x00, 0x3E, 0x0A, _ANY, _ANY, 0x05, 0xFF, 0x08, 0x02, 0x03, 0, 0, 0x01, 0x43],
    (0xB0, 0x00, 0x47): [0xB0, 0x00, 0x47, 0x09, _ANY, _ANY, 0x00, 0xFF, 0x08, 0x0C, 0x02, _ANY, 0x07, 0x43],
    (0xB0, 0x00, 0x41): [0xB0, 0x00, 0x41, 0x0D, _ANY, _ANY, 0x01, 0xFF, 0x28, 0x0C, 0x05, 0x01, 0x00, _ANY, _ANY, 0x00, 0x05, 0x43],
}


def shape_fault(payload: bytes) -> str:
    """Why a command frame is not the frame a master sends, or "" when it is (or is not a
    command this table knows). The panel reads only a few bytes of a command, so without
    this a frame with every other byte wrong would still arm it."""
    for key, shape in _SHAPES.items():
        if tuple(payload[:len(key)]) != key:
            continue
        if len(payload) != len(shape):
            return f"{len(payload)} bytes where the command has {len(shape)}"
        for at, want in enumerate(shape):
            if want is not None and payload[at] != want:
                return f"byte {at} is {payload[at]:02x} where the command has {want:02x}"
        if key == (0xA1,):
            # The partition byte: 07 with an arm or a disarm, 00 with a mute (py_types_sending.py:61-62).
            want = 0x00 if payload[3] == 0x0B else 0x07
            if payload[6] != want:
                return f"byte 6 is {payload[6]:02x} where the command has {want:02x}"
        return ""
    return ""


class MasterFrameReader:
    """Reassembles the frames a master sends.

    `feed` returns whole frames, each with its byte offsets inside the bytes just fed (the
    caller turns those into times). Bytes that are not part of a frame are counted in
    `garbage`. A frame whose type is unknown is skipped one byte at a time and counted in
    `unknown`.
    """

    def __init__(self) -> None:
        self._buf = bytearray()
        self._base = 0          # offset, in feed() terms, of _buf[0] (negative if carried over)
        self.garbage = 0
        self.unknown = 0

    def pending(self) -> int:
        return len(self._buf)

    def reset(self) -> int:
        """Drop a partial frame. Returns how many bytes were dropped."""
        n = len(self._buf)
        self._buf.clear()
        return n

    def feed(self, data: bytes) -> list[MasterFrame]:
        out: list[MasterFrame] = []
        self._base = -len(self._buf)
        self._buf += data
        while self._buf:
            if self._buf[0] != HEADER:
                del self._buf[0]
                self._base += 1
                self.garbage += 1
                continue
            need = expected_length(self._buf)
            if need is None:
                break
            if need == 0 or need > MAX_FRAME:
                self.unknown += 1
                del self._buf[0]
                self._base += 1
                self.garbage += 1
                continue
            if len(self._buf) < need:
                break
            raw = bytes(self._buf[:need])
            if raw[-1] != FOOTER:
                # Not a frame after all: resynchronise one byte on.
                del self._buf[0]
                self._base += 1
                self.garbage += 1
                continue
            out.append(MasterFrame(raw, self._base, self._base + need, _verdict(raw)))
            del self._buf[:need]
            self._base += need
        return out


def _verdict(raw: bytes) -> str:
    if raw[1] == 0xF4:
        lo, hi = crc16(raw[1:-3])
        return CS_CRC16 if (raw[-3], raw[-2]) == (lo, hi) else CS_BAD
    payload = raw[1:-2]
    if raw[-2] == checksum(payload):
        return CS_STANDARD
    if raw[-2] == checksum_plus_one(payload):
        return CS_PLUS_ONE
    return CS_BAD


# --------------------------------------------------------------------------- wrong baud
def resample(data: bytes, tx_baud: int, rx_baud: int) -> bytes:
    """What a UART set to rx_baud reads when the sender transmits `data` at tx_baud.

    The line is rebuilt as a list of levels, one per sender bit (idle high, start bit low,
    eight data bits least significant first, one stop bit). The receiver then hunts for a
    falling edge and samples eight bits at its own bit time from the middle of the start bit.
    A byte whose stop bit reads low is a framing error and is dropped, which is what most
    UART drivers do. The result is deterministic. It is a model, not a measurement.
    """
    if tx_baud == rx_baud:
        return bytes(data)
    levels: list[int] = []
    for value in data:
        levels.append(0)
        levels.extend((value >> i) & 1 for i in range(8))
        levels.append(1)
    levels.extend([1] * 12)
    # Work in units of 1/(4 * 38400) s so both rates are whole numbers of units.
    unit = {9600: 16, 38400: 4}
    tx_bit, rx_bit = unit[tx_baud], unit[rx_baud]
    total = len(levels) * tx_bit

    def level_at(t: int) -> int:
        return levels[t // tx_bit] if t < total else 1

    out = bytearray()
    t = 0
    while t < total:
        if level_at(t) == 1:
            t += 1
            continue
        mid = t + rx_bit // 2
        if level_at(mid) != 0:
            t += 1
            continue
        value = 0
        for i in range(8):
            value |= level_at(mid + (i + 1) * rx_bit) << i
        stop = level_at(mid + 9 * rx_bit)
        if stop == 1:
            out.append(value)
        t = mid + 9 * rx_bit
    return bytes(out)

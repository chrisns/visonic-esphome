"""The vtap record stream: what the tap firmware sends and what the Mac tools store.

This is the Python twin of bench/firmware/components/vtap/vtap_wire.h. Keep them in step.
tests/test_bench.py builds the C++ packer on the Mac and checks that both agree byte for byte.

One record (all integers little-endian)::

    A5 5A | type u8 | len u8 | seq u16 | payload[len] | crc u16

The CRC is CRC-16/CCITT-FALSE (poly 0x1021, start 0xFFFF) over type, len, seq and payload.
Types below 0x80 come from the tap. Types from 0x80 up are written by capture.py only.

Standard library only.
"""

from __future__ import annotations

import struct

SYNC = b"\xa5\x5a"
PROTO_VERSION = 1
MAX_PAYLOAD = 255
OVERHEAD = 8

REC_HELLO = 0x01
REC_HEARTBEAT = 0x02
REC_BYTES = 0x03
REC_EDGES = 0x04
REC_EVENT = 0x05
REC_TEXT = 0x06
HOST_START = 0x80
HOST_MARKER = 0x81
HOST_CLOCK = 0x82
HOST_END = 0x83

REC_NAMES = {
    REC_HELLO: "hello", REC_HEARTBEAT: "heartbeat", REC_BYTES: "bytes", REC_EDGES: "edges",
    REC_EVENT: "event", REC_TEXT: "text", HOST_START: "host-start", HOST_MARKER: "host-marker",
    HOST_CLOCK: "host-clock", HOST_END: "host-end",
}

HELLO_FIRST = 0x01
HELLO_EDGES = 0x02
HELLO_LOOPBACK = 0x04
HELLO_USB_JTAG = 0x08

BF_FRAME_ERR = 0x01
BF_BREAK = 0x02
BF_BATCHED = 0x04
BF_AFTER_OVF = 0x08
BF_PARITY = 0x10

EV_BAUD_BY_EDGES = 1
EV_BAUD_BY_ERRORS = 2
EV_STORM_BEGIN = 3
EV_STORM_END = 4
EV_BYTE_RING_DROP = 5
EV_EDGE_RING_DROP = 6
EV_FIFO_OVERFLOW = 7
EV_LOOP_CYCLE = 8
EV_LOOP_STEP = 9
EV_SETUP_ERROR = 10

EVENT_NAMES = {
    EV_BAUD_BY_EDGES: "baud-by-edges", EV_BAUD_BY_ERRORS: "baud-by-errors",
    EV_STORM_BEGIN: "edge-storm-begin", EV_STORM_END: "edge-storm-end",
    EV_BYTE_RING_DROP: "byte-ring-drop", EV_EDGE_RING_DROP: "edge-ring-drop",
    EV_FIFO_OVERFLOW: "uart-fifo-overflow", EV_LOOP_CYCLE: "loop-cycle",
    EV_LOOP_STEP: "loop-step", EV_SETUP_ERROR: "setup-error",
}

WIRE_NAMES = ("A", "B")


def _crc_table():
    table = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
        table.append(crc)
    return table


_CRC = _crc_table()


def crc16(data, crc: int = 0xFFFF) -> int:
    for value in data:
        crc = ((crc << 8) & 0xFFFF) ^ _CRC[((crc >> 8) ^ value) & 0xFF]
    return crc


def put_varint(value: int) -> bytes:
    out = bytearray()
    while value >= 0x80:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def get_varint(buf, pos: int):
    """Returns (value, next position). Raises ValueError if the varint runs off the end."""
    value = 0
    shift = 0
    while True:
        if pos >= len(buf) or shift > 28:
            raise ValueError("bad varint")
        byte = buf[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        if byte < 0x80:
            return value, pos
        shift += 7


def pack_record(rtype: int, seq: int, payload: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too long")
    head = bytes([rtype, len(payload)]) + struct.pack("<H", seq & 0xFFFF) + bytes(payload)
    return SYNC + head + struct.pack("<H", crc16(head))


class Record:
    """One record as read from a stream."""

    __slots__ = ("rtype", "seq", "payload", "offset")

    def __init__(self, rtype: int, seq: int, payload: bytes, offset: int) -> None:
        self.rtype = rtype
        self.seq = seq
        self.payload = payload
        self.offset = offset

    @property
    def is_host(self) -> bool:
        return self.rtype >= 0x80


class StreamParser:
    """Finds records in a byte stream that may hold junk between them.

    Feed it bytes in any size of piece. It returns the complete, CRC-checked records and
    keeps count of everything it had to skip. After a bad CRC it moves on by one byte, so a
    damaged record costs only itself.
    """

    def __init__(self) -> None:
        self._buf = bytearray()
        self._base = 0  # stream offset of _buf[0]
        self.records = 0
        self.crc_errors = 0
        self.junk_bytes = 0
        self.junk_runs = []  # (offset, bytes) of skipped runs, capped
        self._junk = bytearray()
        self._junk_at = 0

    def _skip(self, count: int) -> None:
        if count <= 0:
            return
        if not self._junk:
            self._junk_at = self._base
        self._junk += self._buf[:count]
        self.junk_bytes += count
        del self._buf[:count]
        self._base += count

    def _end_junk(self) -> None:
        if self._junk:
            if len(self.junk_runs) < 200:
                self.junk_runs.append((self._junk_at, bytes(self._junk[:4096])))
            self._junk = bytearray()

    def feed(self, data) -> list:
        self._buf += data
        return self._scan(False)

    def _scan(self, final: bool) -> list:
        out = []
        buf = self._buf
        while True:
            start = buf.find(SYNC)
            if start < 0:
                # Keep a trailing A5: its 5A may be the next byte to arrive.
                keep = 1 if (buf.endswith(b"\xa5") and not final) else 0
                self._skip(len(buf) - keep)
                break
            self._skip(start)
            total = buf[3] + OVERHEAD if len(buf) >= 4 else 0
            if len(buf) < 6 or len(buf) < total:
                if not final:
                    break
                # No more bytes will come, so this is not a whole record. Step past its
                # sync mark and keep looking: a good record may follow a cut-off one.
                self._skip(1)
                continue
            head = bytes(buf[2 : total - 2])
            if crc16(head) != struct.unpack_from("<H", buf, total - 2)[0]:
                self.crc_errors += 1
                self._skip(1)
                continue
            self._end_junk()
            out.append(Record(buf[2], struct.unpack_from("<H", buf, 4)[0], bytes(buf[6 : total - 2]), self._base))
            self.records += 1
            del buf[:total]
            self._base += total
        return out

    def finish(self) -> list:
        """Call at end of input. Returns any records still found in the bytes that were waiting."""
        out = self._scan(True)
        self._end_junk()
        return out

    @property
    def pending(self) -> bytes:
        """Bytes received that do not yet make a whole record."""
        return bytes(self._buf)

    @property
    def consumed(self) -> int:
        """How many bytes of the stream are behind us: whole records and skipped junk."""
        return self._base

    @property
    def at_boundary(self) -> bool:
        """True when no part of a record is waiting for more bytes."""
        return len(self._buf) == 0


# ---- payload decoders -------------------------------------------------------------------

def parse_hello(p: bytes) -> dict:
    (proto, flags, t_us, tick_hz, cpu_hz, out_baud, pin_a, pin_b, baud_a, baud_b, thr, tout,
     byte_ring, edge_ring, reset_reason, board, test_a, test_b, fwlen) = struct.unpack_from("<BBQIIIBBIIBBHHBBBBB", p, 0)
    fixed = struct.calcsize("<BBQIIIBBIIBBHHBBBBB")
    return {
        "proto": proto, "flags": flags, "t_us": t_us, "tick_hz": tick_hz, "cpu_hz": cpu_hz,
        "out_baud": out_baud, "tap_pins": (pin_a, pin_b), "uart_baud": (baud_a, baud_b),
        "rx_full_thr": thr, "rx_tout_symbols": tout, "byte_ring_items": byte_ring,
        "edge_ring_items": edge_ring, "reset_reason": reset_reason, "board": board,
        "test_pins": (test_a, test_b), "fw": p[fixed : fixed + fwlen].decode("ascii", "replace"),
        "first": bool(flags & HELLO_FIRST), "edges": bool(flags & HELLO_EDGES),
        "loopback": bool(flags & HELLO_LOOPBACK), "usb_jtag": bool(flags & HELLO_USB_JTAG),
    }


def pack_hello(h: dict) -> bytes:
    fw = h.get("fw", "vtap synthetic").encode("ascii")[:100]
    return struct.pack(
        "<BBQIIIBBIIBBHHBBBBB", h.get("proto", PROTO_VERSION), h.get("flags", HELLO_EDGES), h["t_us"],
        h.get("tick_hz", 80000000), h.get("cpu_hz", 240000000), h.get("out_baud", 921600),
        h.get("tap_pins", (34, 35))[0], h.get("tap_pins", (34, 35))[1],
        h.get("uart_baud", (9600, 9600))[0], h.get("uart_baud", (9600, 9600))[1],
        h.get("rx_full_thr", 1), h.get("rx_tout_symbols", 2), h.get("byte_ring_items", 4096),
        h.get("edge_ring_items", 8192), h.get("reset_reason", 1), h.get("board", 0),
        h.get("test_pins", (0xFF, 0xFF))[0], h.get("test_pins", (0xFF, 0xFF))[1], len(fw)) + fw


_HB_HEAD = "<QIIIIHHII"
_HB_WIRE = "<IIIIIIIIIIIBB"
WIRE_STAT_KEYS = ("uart_baud", "bytes", "frame_errs", "breaks", "fifo_ovf", "edges", "edge_missed",
                  "storms", "bit_ticks", "sent_bytes", "sent_edges", "level", "flags")


def parse_heartbeat(p: bytes) -> dict:
    (t_us, records, out_bytes, byte_drops, edge_drops, byte_high, edge_high, stall_ms,
     heap_min) = struct.unpack_from(_HB_HEAD, p, 0)
    pos = struct.calcsize(_HB_HEAD)
    wires = []
    for _ in range(2):
        wires.append(dict(zip(WIRE_STAT_KEYS, struct.unpack_from(_HB_WIRE, p, pos))))
        pos += struct.calcsize(_HB_WIRE)
    return {
        "t_us": t_us, "records_sent": records, "out_bytes": out_bytes, "byte_ring_drops": byte_drops,
        "edge_ring_drops": edge_drops, "byte_ring_high": byte_high, "edge_ring_high": edge_high,
        "out_stall_ms": stall_ms, "free_heap_min": heap_min, "wire": wires,
    }


def pack_heartbeat(h: dict) -> bytes:
    out = struct.pack(_HB_HEAD, h["t_us"], h.get("records_sent", 0), h.get("out_bytes", 0),
                      h.get("byte_ring_drops", 0), h.get("edge_ring_drops", 0), h.get("byte_ring_high", 0),
                      h.get("edge_ring_high", 0), h.get("out_stall_ms", 0), h.get("free_heap_min", 0))
    for w in h["wire"]:
        out += struct.pack(_HB_WIRE, *[w.get(k, 0) for k in WIRE_STAT_KEYS])
    return out


def parse_bytes(p: bytes):
    """Returns (wire, [(t_us, value, flags), ...])."""
    wire, base = struct.unpack_from("<BQ", p, 0)
    pos = 9
    t = base
    out = []
    while pos < len(p):
        v, pos = get_varint(p, pos)
        if pos >= len(p):
            raise ValueError("bytes record cut short")
        t += v >> 1
        value = p[pos]
        pos += 1
        flags = 0
        if v & 1:
            if pos >= len(p):
                raise ValueError("bytes record cut short")
            flags = p[pos]
            pos += 1
        out.append((t, value, flags))
    return wire, out


def parse_edges(p: bytes):
    """Returns (wire, t_us of first edge, [(capture count, level), ...]).

    Counts are not reduced modulo 2^32 inside one record, so they only ever grow.
    """
    wire, t_us, cap, level = struct.unpack_from("<BQIB", p, 0)
    pos = 14
    out = [(cap, level & 1)]
    while pos < len(p):
        v, pos = get_varint(p, pos)
        cap += v >> 1
        out.append((cap, v & 1))
    return wire, t_us, out


def parse_event(p: bytes) -> dict:
    t_us, code, wire, a, b, c = struct.unpack_from("<QBBIII", p, 0)
    return {"t_us": t_us, "code": code, "wire": wire, "a": a, "b": b, "c": c,
            "name": EVENT_NAMES.get(code, "event-%d" % code)}


def pack_event(t_us: int, code: int, wire: int, a: int = 0, b: int = 0, c: int = 0) -> bytes:
    return struct.pack("<QBBIII", t_us, code, wire, a & 0xFFFFFFFF, b & 0xFFFFFFFF, c & 0xFFFFFFFF)


def parse_text(p: bytes):
    return struct.unpack_from("<Q", p, 0)[0], p[8:].decode("utf-8", "replace")


def pack_text(t_us: int, text: str) -> bytes:
    return struct.pack("<Q", t_us) + text.encode("utf-8")[: MAX_PAYLOAD - 8]


# Host records. Times are microseconds since the Unix epoch on the Mac clock.

def pack_host_start(host_us: int, info: str) -> bytes:
    return struct.pack("<Q", host_us) + info.encode("utf-8")[: MAX_PAYLOAD - 8]


def pack_host_marker(host_us: int, dev_us: int, dev_valid: bool, label: str) -> bytes:
    return struct.pack("<QQB", host_us, dev_us, 1 if dev_valid else 0) + label.encode("utf-8")[: MAX_PAYLOAD - 17]


def parse_host_marker(p: bytes) -> dict:
    host_us, dev_us, valid = struct.unpack_from("<QQB", p, 0)
    return {"host_us": host_us, "dev_us": dev_us, "dev_valid": bool(valid), "label": p[17:].decode("utf-8", "replace")}


def pack_host_clock(host_us: int, dev_us: int, dev_valid: bool) -> bytes:
    return struct.pack("<QQB", host_us, dev_us, 1 if dev_valid else 0)


def parse_host_clock(p: bytes) -> dict:
    host_us, dev_us, valid = struct.unpack_from("<QQB", p, 0)
    return {"host_us": host_us, "dev_us": dev_us, "dev_valid": bool(valid)}


def parse_host_text(p: bytes):
    return struct.unpack_from("<Q", p, 0)[0], p[8:].decode("utf-8", "replace")


def record_time(rec: Record):
    """Device time of a tap record in microseconds, or None for host records."""
    if rec.rtype in (REC_HEARTBEAT, REC_EVENT, REC_TEXT) and len(rec.payload) >= 8:
        return struct.unpack_from("<Q", rec.payload, 0)[0]
    if rec.rtype == REC_HELLO and len(rec.payload) >= 10:
        return struct.unpack_from("<Q", rec.payload, 2)[0]
    if rec.rtype in (REC_BYTES, REC_EDGES) and len(rec.payload) >= 9:
        return struct.unpack_from("<Q", rec.payload, 1)[0]
    return None


# ---- Python twins of the firmware record builders (used by the synthetic generator) -----

class RecordWriter:
    def __init__(self) -> None:
        self.seq = 0
        self.out = bytearray()

    def emit(self, rtype: int, payload: bytes) -> bytes:
        rec = pack_record(rtype, self.seq, payload)
        self.seq = (self.seq + 1) & 0xFFFF
        self.out += rec
        return rec


class BytesBuilder:
    MAX_DT = 1 << 26
    LIMIT = 240

    def __init__(self, writer: RecordWriter, wire: int) -> None:
        self.w = writer
        self.wire = wire
        self.buf = bytearray()
        self.last = 0

    def add(self, t_us: int, value: int, flags: int = 0) -> None:
        dt = t_us - self.last if t_us >= self.last else 0
        if not self.buf or t_us < self.last or dt > self.MAX_DT or len(self.buf) + 7 > self.LIMIT:
            self.flush()
            self.buf = bytearray(struct.pack("<BQ", self.wire, t_us))
            dt = 0
        self.buf += put_varint((dt << 1) | (1 if flags else 0))
        self.buf.append(value)
        if flags:
            self.buf.append(flags)
        self.last = t_us

    def flush(self) -> None:
        if len(self.buf) > 9:
            self.w.emit(REC_BYTES, bytes(self.buf))
        self.buf = bytearray()


class EdgesBuilder:
    MAX_DTICKS = 1 << 24
    MAX_GAP_US = 100000
    HEADER = 14
    LIMIT = 240

    def __init__(self, writer: RecordWriter, wire: int, ticks_per_us: int = 80) -> None:
        self.w = writer
        self.wire = wire
        self.tpu = ticks_per_us
        self.buf = bytearray()
        self.last_cap = 0
        self.last_t = 0
        self.first_t = 0
        self.first_cap = 0

    def add(self, t_us: int, cap: int, level: int) -> None:
        cap &= 0xFFFFFFFF
        dticks = (cap - self.last_cap) & 0xFFFFFFFF
        gap = t_us < self.last_t or t_us - self.last_t > self.MAX_GAP_US
        if not self.buf or gap or dticks > self.MAX_DTICKS or len(self.buf) + 5 > self.LIMIT:
            self.flush()
            self.buf = bytearray(struct.pack("<BQIB", self.wire, 0, cap, level & 1))
            self.first_t = t_us
            self.first_cap = cap
        else:
            self.buf += put_varint((dticks << 1) | (level & 1))
            if self.tpu:
                # A later edge's clock reading, taken back by its exact distance in ticks,
                # is another reading of the first edge's time. The earliest one is kept.
                back = ((cap - self.first_cap) & 0xFFFFFFFF) // self.tpu
                if t_us >= back and t_us - back < self.first_t:
                    self.first_t = t_us - back
        self.last_cap = cap
        self.last_t = t_us

    def flush(self) -> None:
        if len(self.buf) >= self.HEADER:
            struct.pack_into("<Q", self.buf, 1, self.first_t)
            self.w.emit(REC_EDGES, bytes(self.buf))
        self.buf = bytearray()

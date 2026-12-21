"""Designed inputs: what the reference tests do not reach, and everything the scrubber keeps out.

Every frame here is built from invented field values with the reference builders. Restricted
classes (panel memory, settings writes, image data, code-bearing replies, arm and login frames)
appear only in this file, with the fixture codes and filler from ``fixture.pattern``. Malformed
inputs are mutations of frames built here.

``build()`` returns ``{family: [inputs, ...]}``. Expected outputs are not written here: export.py
gets them from the reference.
"""
from __future__ import annotations

import json

import fixture
from families import arbiter, codec, dc09, film, frames, pm30

DC, UC = fixture.DOWNLOAD_CODE, fixture.USER_CODE
PID, ACCT = fixture.PANEL_ID, fixture.ACCOUNT


def pf(text: str) -> bytes:
    return codec.build_panel_frame(bytes.fromhex(text.replace(" ", "")))


def with_cs(frame: bytes, delta: int) -> bytes:
    return frame[:-2] + bytes([(frame[-2] + delta) & 0xFF, 0x0A])


def alt_cs(frame: bytes) -> bytes:
    return frame[:-2] + bytes([codec.panel_checksum_alt(frame[1:-2]), 0x0A])


def f4(body: bytes) -> bytes:
    return b"\x0d" + body + film.f4_crc16(body) + b"\x0a"


def reply35(index: int, value: bytes = b"\x1e", dtype: int = 4, counter: int = 0x21) -> bytes:
    payload = bytes([index & 0xFF, index >> 8, dtype]) + value
    return frames.build_b0(0x03, 0x35, bytes([0xFF, 0x08, 0xFF, len(payload)]) + payload + bytes([counter]))


def reply35_many(indexes, kind: int = 0x03) -> bytes:
    """One record per index. A code-bearing index holds the fixture user code, any other a small number."""
    def record(n: int, i: int) -> bytes:
        value = UC if i in arbiter.SENSITIVE_B0_INDEXES else bytes([n + 1])
        return bytes([0xFF, 0x08, 0xFF, 3 + len(value), i & 0xFF, i >> 8, 4]) + value
    data = b"".join(record(n, i) for n, i in enumerate(indexes))
    return frames.build_b0(kind, 0x35, data + b"\x22")


def reply42(table: int, first: int = 0, count: int = 2, total: int = 64, kind: int = 0x03) -> bytes:
    payload = bytes([table & 0xFF, table >> 8, total & 0xFF, total >> 8, 8, 0, 0, 0, 4, 0, first & 0xFF, first >> 8, count & 0xFF, count >> 8])
    payload += bytes(range(1, count + 1))
    return frames.build_b0(kind, 0x42, bytes([0xFF, 0x08, 0x0C, len(payload)]) + payload + b"\x23")


def request35(indexes) -> bytes:
    items = b"".join(bytes([i & 0xFF, i >> 8]) for i in indexes)
    return frames.build_b0(0x01, 0x35, bytes([0x02, 0xFF, 0x08, 0xFF, len(items)]) + items)


def image_header(seq: int, image_id: int, data: bytes, *, zone=0x05, uid=0x21, last=False, total=0x02, index=0, crc=None) -> bytes:
    crc = film.f4_crc16(data) if crc is None else crc
    body = bytes([0xF4, 0x03, 0x00, seq, 0x15, 0x00, zone, uid, image_id, 0, 0, index, 1 if last else 0, len(data) & 0xFF, len(data) >> 8, total])
    return b"\x0d" + body + crc + bytes([5, 7, 0, 0, 1, 2, 3, 1, 0, 0]) + b"\x0a"


def image_chunks(seq: int, data: bytes, size: int = 192) -> list[bytes]:
    out = []
    for n, at in enumerate(range(0, len(data), size)):
        part = data[at : at + size]
        out.append(b"\x0d" + bytes([0xF4, 0x05, 0x00, (seq + 0x10 * (n + 1)) & 0xFF, len(part)]) + part + b"\x00\x00\x0a")
    return out


def image(seq: int, image_id: int, data: bytes, size: int = 192, **kw) -> list[bytes]:
    return [image_header(seq, image_id, data, **kw), *image_chunks(seq, data, size)]


# ---- the frame sets ---------------------------------------------------------------------------

ACK4, ACK5 = bytes.fromhex("0d02fd0a"), bytes.fromhex("0d0243ba0a")
HELLO, LOGIN, EXIT, DENIED, STOP = (frames.build(t) for t in (0x06, 0x09, 0x0F, 0x08, 0x0B))
RETRY = frames.build(0x25, bytes(10))
INFO = frames.build(0x3C, bytes([0xFD, 0x0A, 0, 0, 63, 8, 1, 0, 0, 0]))
A2 = pf("a2 00 00 3f 00 00 00 00 00 00 00 43")
A2_ONE = pf("a2 00 00 08 00 00 00 00 00 00 00 43")
A5_STATUS = pf("a5 00 04 00 21 0a 0d 00 00 00 00 43")  # 0a and 0d inside the data
A5_ZONES = pf("a5 00 02 05 00 00 00 00 00 00 00 43")
A7 = pf("a7 ff 03 01 55 00 00 00 00 00 00 43")
AB_ALIVE = pf("ab 03 00 1e 00 31 2e 30 00 00 00 43")
AB_0E = pf("ab 0e 00 17 1e 00 00 03 01 05 00 43")
AD_IMAGE = pf("ad 0b 05 01 ff ff 00 00 00 00 00 43")
AD_REPLY = pf("ad 0d 0b 00 00 00 00 00 00 00 00 43")
AD_BYE = codec.DISCONNECT_PAYLOAD
B0_READ = frames.b0_read_index(0x6B)
B0_READ_24 = frames.build_b0(0x01, 0x24, b"\x05")
B0_TABLE_READ = frames.table_read_req(0x2D, 0, 15)
B0_ASK = frames.build_b0(0x01, 0x17, bytes([0x06, 0xFF, 0x08, 0x00, 0x03, 0x24, 0x35, 0x42]))
B0_BUSY = frames.build_b0(0x03, 0x06, b"\x0d\x00")
B0_TIME = frames.build_b0(0x03, 0x24, bytes([0xFF, 0x08, 0xFF, 6, 1, 2, 3, 4, 5, 6, 0x24]))
R35 = reply35(0x6B)
R42 = reply42(0x2D)
IMG_ACKS = arbiter.f4_image_acks(0x05, 0x0A, 0x01)  # a uid of 0a sits inside both frames
F4_01 = f4(bytes.fromhex("f401000000"))

ARM = pf("a1 00 00 05" + UC.hex() + "07 00 00 00 00 43")
DISARM = pf("a1 00 00 00" + UC.hex() + "07 00 00 00 00 43")
LOGIN_24 = pf("24 00 00" + DC.hex() + "00 00 00 00 00 00")
ENROL_AB = pf("ab 0a 00 00" + DC.hex() + "00 00 00 00 00 43")
READ_3E = frames.read_req(0x0400, 16)
DATA_3F = frames.build(0x3F, bytes([0x00, 0x04, 16]) + fixture.pattern(16, 1))
DATA_3F_0A = frames.build(0x3F, bytes([0x44, 0x0A, 10]) + bytes([0x0A, 0x0D] * 5))  # length, address and data all hold 0a
WRITE_3D = frames.write_req(0x0400, fixture.pattern(4, 2))
B0_WRITE = frames.index_write_req(DC, 0x6B, b"\x05")
B0_DELETE = frames.delete_req(DC, 0x03, 5)
B0_ENROL = frames.enrol_req(DC, "123", "4567", 5)
B0_PARTITION = frames.partition_req(DC, 0x36, 5, 0x03)
B0_TABLE_WRITE = frames.table_write_req(DC, 0x2D, 4, b"\x02")
R35_CODE = reply35(0x08, UC, dtype=1)
IMAGE_SMALL = image(0x00, 1, fixture.pattern(300, 7), 64)

ALLOWED = [ACK4, ACK5, with_cs(ACK5, 1), HELLO, LOGIN, EXIT, DENIED, STOP, RETRY, INFO, A2, A2_ONE, A5_STATUS, with_cs(A5_STATUS, 1),
           A5_ZONES, A7, with_cs(A7, 1), AB_ALIVE, AB_0E, AD_IMAGE, AD_REPLY, AD_BYE, B0_READ, B0_READ_24, B0_TABLE_READ, B0_ASK,
           B0_BUSY, B0_TIME, R35, R42, *IMG_ACKS, F4_01]
RESTRICTED = [ARM, DISARM, LOGIN_24, ENROL_AB, READ_3E, DATA_3F, DATA_3F_0A, WRITE_3D, B0_WRITE, B0_DELETE, B0_ENROL, B0_PARTITION,
              B0_TABLE_WRITE, R35_CODE, IMAGE_SMALL[0], IMAGE_SMALL[1]]
EVERY = ALLOWED + RESTRICTED


def mutations(frame: bytes, insert_at: int = 3) -> list[bytes]:
    """Broken forms of one good frame.

    ``insert_at`` is where the "one byte long" form gets its extra byte. For a frame with a code
    field it goes after the field, so the code stays where a reader of fixtures looks for it.
    """
    out = [with_cs(frame, 1), with_cs(frame, -1), with_cs(frame, 2), alt_cs(frame), frame[:-1], frame[:-1] + b"\x0b", b"\x0c" + frame[1:],
           frame[1:], frame[: len(frame) // 2], frame + b"\x00", frame[:2], frame[:1], b""]
    if len(frame) > 5:
        out.append(frame[:2] + frame[3:])  # one byte short
        out.append(frame[:insert_at] + b"\x00" + frame[insert_at:])  # one byte long
    return out


def uniq(items: list[bytes]) -> list[bytes]:
    return list(dict.fromkeys(items))


BROKEN = uniq([m for f in (ACK5, EXIT, INFO, A5_STATUS, B0_READ, R35, IMG_ACKS[0], DATA_3F, B0_WRITE, ARM)
               for m in mutations(f, 7 if f == B0_WRITE else 3)])  # B0_WRITE: 0d b0 00 35 len code(2), then the rest
GARBAGE = [bytes([0x00, 0xFF, 0x41, 0x42]), b"\x0d", b"\x0d\x0d\x0d", b"\x0a\x0a", bytes([0x0D, 0x00, 0x11, 0x0A]), bytes([0x0D, 0xFD, 0x11, 0x0A]),
           fixture.pattern(40, 3).replace(b"\x0d", b"\x0e")]


def chunkings(stream: bytes) -> list[list[bytes]]:
    whole = [[stream]]
    two = [[stream[:n], stream[n:]] for n in range(1, len(stream))]
    ones = [[stream[n : n + 1] for n in range(len(stream))]]
    return whole + two + ones


def J(chunks) -> str:
    return ",".join("R" if c is None else bytes(c).hex() for c in chunks)


def uart_streams() -> list[list[bytes | None]]:
    """Chunk lists for the two UART readers: whole, split, glued, cut short, noisy, with resets."""
    out: list[list[bytes | None]] = []
    for frame in EVERY:
        out.append([frame])
    for frame in (ACK4, ACK5, INFO, A5_STATUS, B0_READ, R35, IMG_ACKS[0], IMG_ACKS[1], F4_01, DATA_3F_0A, B0_ENROL, IMAGE_SMALL[1], ARM, AD_REPLY):
        out.extend(chunkings(frame))
    out.append([b"".join(ALLOWED)])
    out.append([b"".join(EVERY)])
    out.extend([[a + b] for a, b in zip(EVERY, EVERY[1:])])
    glued = A5_STATUS + ACK5 + R35 + EXIT
    out.extend([[glued[:n], glued[n:]] for n in range(1, len(glued), 3)])
    for broken in BROKEN:
        out.append([broken])
        out.append([broken + A5_ZONES])
        out.append([A7 + broken + ACK5])
    for noise in GARBAGE:
        out.extend([[noise], [noise + A5_STATUS], [A5_STATUS + noise + ACK5], [ACK5 + noise]])
    out.append([A5_STATUS[:7], None, A5_STATUS[7:] + ACK5])  # reset drops the partial frame
    out.append([A5_STATUS[:7], None, A5_STATUS])
    out.append([None, ACK4, None])
    out.append([b"\x0d\xa5" + bytes(300)])
    out.append([bytes([0x0D, 0xB0, 0x03, 0x35, 0xFF]) + bytes(280) + ACK5])
    out.append([b"\x0d" * 300 + ACK5])
    for cls in (0x02, 0x06, 0x07, 0x08, 0x0B, 0x0F, 0x09, 0x0A, 0x1F, 0x20):
        short = frames.build(cls) if cls <= 0x1F else pf(f"{cls:02x}")
        out.extend([[short], [with_cs(short, 1)], [short[:2] + b"\x43" + bytes([codec.panel_checksum(short[1:2] + b'\x43'), 0x0A])]])
    out.append([pf("07 01 02 03")])  # class 07 with a body
    out.append([pf("77 01 02 0a 03")])  # unknown class, 0a inside
    out.append([b"\x0d\x77\x01" + A5_STATUS])  # stray start of an unknown class in front of a good frame
    return out


def build() -> dict[str, list[dict]]:  # noqa: PLR0915 - one long table of cases
    v: dict[str, list[dict]] = {}

    def add(fam: str, **inputs) -> None:
        v.setdefault(fam, []).append(inputs)

    smap, _eng = pm30()

    # ---- checksums, validity, redaction ----
    bodies = [b"\x02", b"\x02\x43", b"\xff", b"\xff\x01", b"\xff\xff\xff", b"\x00", b"\x00\x00", bytes(range(1, 20)), bytes([0xFE]), bytes([0xFE, 0x01]),
              bytes([0x7F, 0x80]), *(f[1:-2] for f in EVERY if f[1] != 0xF4), *(fixture.pattern(n, n) for n in (1, 2, 3, 14, 60, 200, 254, 255, 256, 300))]
    for body in uniq(bodies):
        add("codec_checksum", body=body.hex())
        add("frm_checksum", body=body.hex())
    add("frm_checksum", body="")
    for data in (b"123456789", b"", b"\x00", b"\xff" * 4, fixture.pattern(64, 5), fixture.pattern(1024, 6), f'"VIS-ACK"0001L{ACCT}#{PID}['.encode() + ACK4 + b"]"):
        add("codec_crc16", data=data.hex())
    for frame in uniq(EVERY + BROKEN + GARBAGE):
        for tolerant in (True, False):
            add("codec_frame_valid", frame=frame.hex(), tolerant=tolerant)
        add("frm_is_valid", frame=frame.hex())
        add("frm_predicates", frame=frame.hex())
        add("codec_redact", payload=frame.hex())
        add("sess_payload", payload=frame.hex())
        add("eng_frames", frame=frame.hex()) if len(frame) >= 2 else None
    for pid in (PID, PID.lower(), "3C", "C", ""):
        add("codec_mask_id", panel_id=pid)
    add("codec_mask_id")
    for msg_id in (0, 1, 2, 4999, 5000, 9998, 9999, 10000):
        add("codec_next_id", msg_id=msg_id)
    for a, b in ((2, 1), (1, 2), (1, 1), (1, 9999), (9999, 1), (5000, 1), (5001, 1), (4999, 1), (1, 5000), (0, 9999), (3, 0)):
        add("codec_id_ahead", a=a, b=b)
    for cls in range(256):
        add("codec_length_table", cls=cls, sub=-1)
        add("arb_class_sets", cls=cls)
        add("xport_auto_ack", cls=cls)
    for sub in range(0x20):
        add("codec_length_table", cls=0xF4, sub=sub)
    for index in range(0x140):
        add("arb_sensitive_index", index=index)

    # ---- cloud framing ----
    for kind in ("VIS-BBA", "VIS-ACK"):
        for msg_id, payload in ((1, ACK4), (2, A2), (9999, A5_STATUS), (0, HELLO), (37, R35), (38, AD_BYE), (39, b""), (40, ARM), (41, DATA_3F)):
            add("codec_cloud_build", type=kind, msg_id=msg_id, account=ACCT, panel_id=PID, payload=payload.hex())
    add("codec_cloud_build", type="VIS-BBA", msg_id=5, account="0", panel_id=PID, payload=A2.hex(), receiver="1")
    add("codec_cloud_build", type="VIS-BBA", msg_id=5, account="", panel_id=PID, payload=A2.hex(), receiver="")
    for bad in ("NAK", "*ADM-CID", "ADM-CID", "DUH", ""):
        add("codec_cloud_build", type=bad, msg_id=5, account=ACCT, panel_id=PID, payload=A2.hex())

    def bare(span: bytes, crc: int | None = None, length: int | None = None, head: bytes | None = None) -> bytes:
        crc = codec.crc16_arc(span) if crc is None else crc
        length = len(span) if length is None else length
        head = f"{crc:04X}{length:04X}".encode() if head is None else head
        return b"\x0a" + head + span + b"\x0d"

    good = [codec.build_frame("VIS-BBA", 7, ACCT, PID, p) for p in (A2, A5_STATUS, R35, b"", AD_BYE, b"]", b"[x]")]
    good += [codec.build_frame("VIS-ACK", 9999, "0", PID, ACK5, "12"), codec.build_frame("VIS-BBA", 1, "", "", A2)]
    span = f'"VIS-BBA"0007L{ACCT}#{PID}['.encode() + A2 + b"]"
    odd = [
        bare(f'"NAK"0000L{ACCT}#{PID}[]'.encode() + fixture.TIMESTAMP), bare(f'"DUH"0003L{ACCT}#{PID}[]'.encode()),
        bare(f'"*ADM-CID"0004L{ACCT}#{PID}[#{PID}|1602 00 000]'.encode()), bare(f'"ACK"0005L{ACCT}#{PID}[]'.encode()),
        bare(f'"XYZ"0006#{PID}[abc'.encode()), bare(f'"XYZ"0006L{ACCT}[abc]'.encode()), bare(b'"XYZ"0006[]'),
        bare(span, head=f"{codec.crc16_arc(span):04x}{len(span):04x}".encode()),  # lower-case header digits
    ]
    bad = [
        good[0][1:], good[0][:-1], b"\x0b" + good[0][1:], good[0][:-1] + b"\x0a", good[0][:8] + b"\x0d", b"", b"\x0a\x0d",
        bare(span, head=b" 1F4" + f"{len(span):04X}".encode()), bare(span, head=b"+1F40x2A"), bare(span, head=b"GGGG0030"),
        bare(span, length=len(span) + 1), bare(span, length=len(span) - 1), bare(span, crc=codec.crc16_arc(span) ^ 1),
        bare(span[1:]), bare(b'"VIS-BBA0007L0#' + PID.encode() + b"[]"), bare(f'"VIS-BBA"0007L{ACCT}#{PID}'.encode()),
        bare(f'"VIS-BBA"00x7L{ACCT}#{PID}[]'.encode()), bare(f'"VIS-BBA"7L{ACCT}#{PID}[]'.encode()), bare(span[:-1]),
        bare(f'"VIS-BBA"0007L{ACCT}#{PID}['.encode() + A2), bare(b'"'), bare(b'""0001[]'),
    ]
    for raw in uniq(good + odd + bad):
        add("codec_cloud_parse", raw=raw.hex())
    a, b, c = good[0], good[1], good[2]
    cloud_streams = [[a], [a + b + c], *chunkings(b), [b"junk" + a], [a + b"\x00\x01" + b], [a[:-1] + b], [a[:20] + b + c], [bad[12] + a],
                     [bad[10] + a], [b"\x0a" * 40 + a], [bare(span, length=0x3FF) + a + b], [bare(span, length=0x401) + a], [bare(span, length=1) + a],
                     [a, None, b], [a[:15], None, a[15:] + b], [fixture.pattern(300, 9) + a], [odd[0] + odd[1] + odd[2]], [a[:9]], [a[:10]]]
    for chunks in cloud_streams:
        add("codec_cloud_reader", max_buffer=codec.PL31_MAX_BUFFER, chunks=J(chunks))
    for chunks in ([a + b + c], [fixture.pattern(200, 4) + a], [a[:30], a[30:]]):
        add("codec_cloud_reader", max_buffer=64, chunks=J(chunks))

    # ---- DC-09 sealing ----
    keys = (fixture.KEY_128, fixture.KEY_192, fixture.KEY_256)
    stamp = fixture.TIMESTAMP.decode()
    payloads = [b"", b"\x00", ACK4, A2, A5_STATUS, b"]", b"|", b"[", b"|]|[", fixture.pattern(10, 1), fixture.pattern(11, 2), fixture.pattern(26, 3), fixture.pattern(27, 4), fixture.pattern(64, 5)]
    for key in keys:
        for n, data in enumerate(payloads):
            for start, upper in ((0, True), (0x58, True), (0x7A, False)):
                if key is not fixture.KEY_128 and (n % 3 or start):
                    continue
                add("dc09_seal", k=key.hex(), data=data.hex(), timestamp=stamp, rand_start=start, upper=upper)
                text = dc09.seal(dc09.AesCbc(key), data, fixture.TIMESTAMP, fixture.counter_stream(start), upper).decode()
                add("dc09_unseal", k=key.hex(), text=text)
                add("dc09_unseal", k=fixture.WRONG_KEY.hex(), text=text)
        for size in (16, 32, 48, 15, 17, 0):
            add("dc09_aes", k=key.hex(), plain=fixture.pattern(size, size).hex())
    add("dc09_aes", k=fixture.pattern(15, 1).hex(), plain=bytes(16).hex())
    add("dc09_seal", k=fixture.KEY_128.hex(), data=A2.hex(), timestamp=stamp[:-1], rand_start=0, upper=True)
    add("dc09_seal", k=fixture.KEY_128.hex(), data=A2.hex(), timestamp=stamp + "0", rand_start=0, upper=True)
    cipher = dc09.AesCbc(fixture.KEY_128)
    sealed = dc09.seal(cipher, A2, fixture.TIMESTAMP, fixture.counter_stream(), True).decode()
    forged = lambda plain: cipher.encrypt(plain).hex().upper()  # noqa: E731
    for text in ("", "0", sealed[:-1], sealed[:-2], sealed[:30], sealed[:32], "zz" * 16, sealed.lower(), "  " + sealed + "\n", sealed[:31] + "g",
                 forged(fixture.pattern(32, 8)), forged(b"x" * 11 + b"|" + A2[:15] + b"]" + b"_99:99:99,99-99-9999"),
                 forged(bytes(11) + b"|]" + fixture.TIMESTAMP[:19]), forged(b"A" * 11 + b"]" + fixture.TIMESTAMP), forged(b"A" * 27 + b"|" + fixture.TIMESTAMP)):
        add("dc09_unseal", k=fixture.KEY_128.hex(), text=text)
    for text in ("", " ", "00", "zz" * 16, fixture.KEY_128.hex(), fixture.KEY_128.hex().upper(), " ".join(fixture.KEY_128.hex()[i : i + 4] for i in range(0, 32, 4)),
                 fixture.KEY_192.hex(), fixture.KEY_256.hex(), fixture.KEY_128.hex()[:-1], fixture.KEY_128.hex() + "0", fixture.KEY_256.hex() + "00", "0x" + fixture.KEY_128.hex()[2:]):
        add("dc09_key", text=text)
    for epoch in (0, fixture.EPOCH_S, 951782399, 951782400, 1798761599, 1798761600, 2147483647, 4102444799):
        add("dc09_timestamp_format", epoch_s=epoch)
    for text in (stamp, "_00:00:00,01-01-1970", "_23:59:59,12-31-2099", "_24:00:00,01-01-2001", "_00:60:00,01-01-2001", "_00:00:60,01-01-2001",
                 "_00:00:00,13-01-2001", "_00:00:00,02-30-2001", "_00:00:00,02-29-2000", "_00:00:00,02-29-2001", "_00:00:00,00-01-2001",
                 stamp[1:], stamp + " ", stamp.replace(",", "."), stamp.replace("_", "-"), stamp.replace(":", "."), "", "_4:05:06,02-03-2001", "_04:05:06,02-03-01"):
        add("dc09_timestamp_parse", text=text)
    for delta in (-3600, -41, -40, -39, -1, 0, 1, 19, 20, 21, 3600):
        add("dc09_skew", stamp_s=fixture.EPOCH_S + delta, now_s=fixture.EPOCH_S)
    for region in range(1, 50):
        add("dc09_pad", region_len=region, rand_start=0)
    for start in (0x58, 0x5B, 0x7A, 0x7C, 0xFF):
        add("dc09_pad", region_len=17, rand_start=start)
        add("dc09_pad", region_len=16, rand_start=start)
    for key in keys:
        for kind, msg_id, payload, start in (("VIS-BBA", 12, A2, 0), ("VIS-ACK", 9999, ACK5, 0x58), ("VIS-BBA", 1, b"", 0x7A), ("VIS-BBA", 2, R35, 1)):
            base = dict(type=kind, msg_id=msg_id, account=ACCT, panel_id=PID, payload=payload.hex(), k=key.hex(), timestamp=stamp, rand_start=start, upper=True)
            add("codec_cloud_seal", **base)
            raw = codec.build_encrypted_frame(kind, msg_id, ACCT, PID, payload, dc09.AesCbc(key), fixture.TIMESTAMP, None, fixture.counter_stream(start), True)
            add("codec_cloud_unseal", raw=raw.hex(), k=key.hex())
            add("codec_cloud_unseal", raw=raw.hex(), k=fixture.WRONG_KEY.hex())
    add("codec_cloud_seal", type="VIS-BBA", msg_id=3, account="0", panel_id=PID, payload=A2.hex(), k=fixture.KEY_128.hex(), timestamp=stamp, rand_start=0, upper=False, receiver="9")
    add("codec_cloud_seal", type="VIS-BBA", msg_id=3, account=ACCT, panel_id=PID, payload=A2.hex(), k=fixture.KEY_128.hex(), timestamp="short", rand_start=0, upper=True)
    add("codec_cloud_unseal", raw=good[0].hex(), k=fixture.KEY_128.hex())  # a clear frame is not an encrypted one
    add("codec_cloud_unseal", raw=bad[12].hex(), k=fixture.KEY_128.hex())
    add("codec_cloud_unseal", raw=bare(f'"*VIS-BBA"0007L{ACCT}#{PID}[ABCD'.encode()).hex(), k=fixture.KEY_128.hex())

    # ---- the cloud gates ----
    def hiding(head: str, tail: str) -> bytes:
        """A frame of an unlisted class whose first bytes already read as a whole, valid frame."""
        first = bytes.fromhex(head.replace(" ", ""))
        body = first + bytes([codec.panel_checksum(first), 0x0A]) + bytes.fromhex(tail.replace(" ", ""))
        return codec.build_panel_frame(body)

    def wrapped(*parts: bytes, cls: int | None = None) -> bytes:
        """One outer frame with a good checksum whose bytes are several whole frames."""
        inner = b"".join(parts)[1:] + b"\x00"
        if cls is not None:
            inner = bytes([cls]) + inner[1:]
        return codec.build_panel_frame(inner)

    smuggled = [hiding("a2 00 00 08", "00 00 00 00 00 43"), hiding("a1 00 00 05" + UC.hex() + "07", "00 00 43"), hiding("24 00 00" + DC.hex(), "00 00 00 00"),
                hiding("3e 00 04", "00 00 00 00 00 00"), A2 + DISARM, A2[:-1] + DISARM[1:], LOGIN + B0_WRITE, A2 + b"\x00" + WRITE_3D,
                wrapped(EXIT, DISARM, B0_WRITE, WRITE_3D), wrapped(EXIT, DISARM), wrapped(A2, ARM), wrapped(LOGIN, B0_WRITE, cls=0x3E),
                wrapped(LOGIN_24, EXIT), codec.build_panel_frame(bytes([0x3E, 0x00]) + B0_READ_24)]  # the last is 14 bytes, the right length
    wrong_length = [pf("a2 00 00 08 00 00 00 00 00 00 43"), pf("a2 00 00 08 00 00 00 00 00 00 00 00 43"), pf("09 00"), pf("0f 43"), pf("24 00 00" + DC.hex() + "00 00 00 00 00 00 00"),
                    pf("3e 00 04 10 00 b0 00 00 00 00"), pf("a1 00 00 05" + UC.hex() + "07 00 00 00 43"), pf("ad 0b 05 01 ff ff 00 00 00 00 43"),
                    pf("b0 01 35 08 02 ff 08 ff 02 6b 00 43"), pf("b0 01 35 06 02 ff 08 ff 02 6b 00 43")]
    other = [frames.build(0x0A), frames.build(0x0B), EXIT, LOGIN, LOGIN_24, READ_3E, frames.build_b0(0x02, 0x35, b"\x00"), frames.build_b0(0x03, 0x35, b"\x00"),
             frames.build_b0(0x05, 0x35, b"\x00"), frames.build_b0(0x00, 0x47, UC + bytes([0, 0xFF, 8, 0x0C, 2, 1, 7])), pf("ad 0a 00 00 00 00 00 00 00 00 00 43"),
             pf("ad 0d 00 00 00 00 00 00 00 00 00 43"), pf("ab 0e 00 00 00 00 00 00 00 00 00 43"), pf("aa" + UC.hex() + "00 00 00 00 00 00 00 00 43"),
             b"\x0d" + bytes(0xF0) + b"\x0a", b"\x0d\xa2" + bytes(0xED) + b"\x0a", b"\x0d\xb0\x01", b"\x0d\xb0\x01\x0a", bytes(15), A2[:-1] + b"\x0d"]
    tolerated = [with_cs(f, d) for f in (A2, B0_READ, ARM, LOGIN) for d in (1, -1, 2)] + [alt_cs(A2), alt_cs(B0_READ)]
    # Mute (gate G-C25, security review M5). The A1 mute of pyvisonic's send table (mode 0B), and
    # B0 00 3E, the sub-command a cloud mute arrived as live on 18 Dec 2026: pyvisonic's siren
    # trigger body, and a 16-byte body of the length seen live (its layout is not known, so this
    # one is synthetic). The reference admits A1 on the arm flag and B0 00 on the write flag. The
    # port splits mute off by body: docs/design/safety-gates.md G-C25.
    mute = [pf("a1 00 00 0b" + UC.hex() + "07 00 00 00 00 43"), frames.build_b0(0x00, 0x3E, UC + bytes([0x05, 0xFF, 0x08, 0x02, 0x03, 0x00, 0x00, 0x01])),
            frames.build_b0(0x00, 0x3E, UC + bytes(14))]
    for payload in uniq(EVERY + smuggled + wrong_length + other + tolerated + BROKEN[:20] + mute):
        add("arb_classify", payload=payload.hex())
        if len(payload) >= 4:
            add("arb_single", payload=payload.hex())
    table_range = frames.table_read_req(0x2D, 4, 9)
    table_list = frames.build_b0(0x01, 0x42, bytes([0x06, 0xFF, 0x08, 0x0C, 0x04, 0x2D, 0x00, 0x2E, 0x00]))
    requests = [request35([0x6B]), request35([0x6B, 0x58]), request35(list(range(0x60, 0x6E))), request35([0x08]), request35([0x6B, 0x08]), table_range, table_list,
                B0_ASK, B0_READ_24, frames.build_b0(0x01, 0x35, bytes([2, 0xFF, 8, 0xFF, 3, 0x6B, 0, 1])), frames.build_b0(0x01, 0x35, bytes([2, 0xFE, 8, 0xFF, 2, 0x6B, 0])),
                frames.build_b0(0x01, 0x35, bytes([2, 0xFF, 8, 0xFF, 4, 0x6B, 0])), frames.build_b0(0x01, 0x35, bytes([2, 0xFF, 8, 0xFF, 0])),
                frames.build_b0(0x01, 0x42, bytes([2, 0xFF, 8, 0x0C, 5, 1, 2, 3, 4, 5])), frames.build_b0(0x01, 0x17, bytes([6, 0xFF, 8, 0, 0])), frames.build_b0(0x01, 0x35, b""),
                b"\x0d\xb0\x01\x35", b"\x0d\xb0\x01"]
    for request in requests:
        add("arb_request_items", request=request.hex())
    replies = [R35, reply35(0x58), reply35_many([0x6B, 0x58]), reply35_many(range(0x60, 0x6E)), reply35_many([0x6B, 0x08]), R35_CODE, reply35(0x54, DC, 1),
               reply35_many([0x6B], kind=0x02), R42, reply42(0x2D, 4, 6), reply42(0x2D, 10, 2), reply42(0x2D, 9, 1), reply42(0x2D, 0, 0), reply42(0x2E), reply42(0x36),
               reply42(0x2D, kind=0x02), B0_BUSY, B0_TIME, frames.build_b0(0x03, 0x35, bytes([0xFF, 8, 0xFF, 1, 0x6B, 0x20])),
               frames.build_b0(0x03, 0x35, bytes([0xFF, 8, 0xFF, 9, 0x6B, 0])), frames.build_b0(0x03, 0x35, b""), frames.build_b0(0x03, 0x42, bytes([0xFF, 8, 0x0C, 1, 0x2D, 0x20])),
                frames.build_b0(0x03, 0x17, bytes([0xFF, 8, 0, 2, 0x24, 0x35, 0x20])), frames.build_b0(0x01, 0x35, b"\x00"), frames.build_b0(0x03, 0x58, bytes([0xFF, 8, 0xFF, 2, 1, 2, 0x20]))]
    for frame in uniq(replies + [b"\x0d\xb0\x03", b"\x0d\xb0\x03\x35\x09\x00\x0a", A5_STATUS]):
        add("arb_reply_records", frame=frame.hex())
    for request in requests[:9]:
        for frame in replies:
            add("arb_is_reply", request=request.hex(), frame=frame.hex())
    panel_frames = [A5_STATUS, A5_ZONES, A7, AB_ALIVE, AD_REPLY, DENIED, INFO, RETRY, ACK5, EXIT, DATA_3F, frames.build(0x3F, bytes([0x00, 0x04, 15]) + bytes(15)),
                    frames.build(0x3F, bytes([0x01, 0x04, 16]) + bytes(16)), R35, B0_BUSY, b"\x0d\x3f\x00\x0a", b"\x0d\xb0\x03\x0a"]
    for request in (A2, ARM, AD_IMAGE, LOGIN, LOGIN_24, READ_3E, EXIT, B0_READ, frames.build(0x0A), b"\x0d\x3e\x00\x0a", b"\x0d\xb0\x01\x0a"):
        for frame in panel_frames:
            add("arb_is_reply", request=request.hex(), frame=frame.hex())
    for zone, uid, image_id in ((0x05, 0x21, 1), (0x16, 0x0A, 0), (0x01, 0x0D, 0x0A), (0x64, 0xFF, 0x0B), (0, 0, 0)):
        add("arb_image_acks", zone_bcd=zone, uid=uid, image_id=image_id)
    for text in ("status =4&ka_time =5&request_for_connection =SCM&allow =0&", "status=4&ka_time=5", "", "&&", "novalue", "a =1&a =2&", " b = 2 & c=3 ",
                 "=5&d=6", "e==7&", "status =\tok\t&", "f=&g"):
        add("sess_update_reply", text=text)
    for payload, frame_id in ((A2, PID), (A5_STATUS, PID), (ACK5, PID), (R35, PID), (A2, PID.lower()), (HELLO, "")):
        raw = codec.build_frame("VIS-BBA", 3, ACCT, frame_id, payload)
        for known in (PID, PID.lower(), "", None):
            inputs = dict(payload=payload.hex(), raw=raw.hex())
            if known is not None:
                inputs["panel_id"] = known
            add("sess_log_raw", **inputs)
    for backoff in (10000, 20000, 80000, 200000, 300000):
        for reason, stable in (("disconnect requested by cloud", True), ("no ACK for 0007", True), ("NAK for 0007 after 3 attempts", True), ("connection lost", False),
                               ("connection lost", True), ("paused", True), ("no ACK for 0007", False)):
            add("sess_delays", initial_ms=10000, max_ms=300000, backoff_ms=backoff, reason=reason, stable=stable)
    add("sess_delays", initial_ms=5000, max_ms=6000, backoff_ms=4000, reason="connection lost", stable=True)
    for ack in (ACK4, ACK5, with_cs(ACK5, 1), with_cs(ACK4, 1), with_cs(ACK5, -1), bytes.fromhex("0d02000a"), bytes.fromhex("0d024300000a")):
        add("arb_canonical_ack", ack=ack.hex())

    # ---- settings frames ----
    for ftype in (0x00, 0x02, 0x06, 0x08, 0x09, 0x0F, 0x1F, 0x20, 0x25, 0x3C, 0x3E, 0x7F, 0xA0, 0xA2, 0xA5, 0xAB, 0xAD, 0xFF, 0x100, -1):
        for size in (0, 1, 9, 10, 11):
            add("frm_build", ftype=ftype, body=fixture.pattern(size, ftype & 0xFF).hex())
    for ftype in (0x3B, 0x3D, 0x3F, 0xB0):
        # Never a settings write: that needs the code. The memory frames start at 0x0600, so the 255
        # filler bytes stay clear of every code, number and serial area of panel memory.
        head = b"\x01\x35" if ftype == 0xB0 else b"\x00\x06"
        for tail in (None, b"", b"\x00", b"\x02" + fixture.pattern(2, 1), b"\x03" + fixture.pattern(2, 1), b"\xff" + fixture.pattern(255, 2)):
            add("frm_build", ftype=ftype, body=(b"" if tail is None else head + tail).hex())
    for f1, cmd, size in ((1, 0x35, 0), (1, 0x35, 7), (3, 0x06, 2), (2, 0x43, 255), (1, 0x25, 256), (0x100, 0x25, 0), (1, 0x100, 0), (-1, 0, 0), (0xFF, 0xFF, 1)):
        add("frm_build_b0", f1=f1, cmd=cmd, data=fixture.pattern(size, cmd & 0xFF).hex())
    for addr, n in ((0, 1), (0x0400, 16), (0xB8EA, 10), (0xFFFF, 1), (0xFF50, 0xB0), (0, 0xB0), (0, 0), (0, 0xB1), (-1, 1), (0x10000, 1), (0xFFFF, 2), (0x0A0D, 0x0A)):
        add("frm_read_req", addr=addr, n=n)
    for addr, size in ((0x0400, 1), (0x0400, 4), (0x0A44, 0x0A), (0xFFFF, 1), (0, 0xB0), (0, 0), (0, 0xB1), (0xFFFF, 2), (0x10000, 1), (-1, 1)):
        add("frm_write_req", addr=addr, data=fixture.pattern(size, 11).hex())
    for idx in (0, 0x31, 0x6B, 0x0A0D, 0xFFFF, 0x10000, -1):
        add("frm_index_read", idx=idx)
    for tbl, first, last in ((0x2D, 0, 0), (0x2D, 0, 63), (0x2D, 12, 12), (0xFFFF, 0xFFFF, 0xFFFF), (0x2D, 5, 4), (0x10000, 0, 0), (0x2D, -1, 0), (0x2D, 0, 0x10000)):
        add("frm_table_read", tbl=tbl, first=first, last=last)
    codes = (DC.hex(), DC.hex()[:2], DC.hex() + "00", "")
    for dc in codes:
        add("frm_enrol", dc=dc, prefix="123", id4="4567", zone=5)
        add("frm_delete", dc=dc, devtype=3, number=5)
        add("frm_partition", dc=dc, table=0x36, number=5, mask=3)
        add("frm_index_write", dc=dc, idx=0x6B, value="05")
        add("frm_table_write", dc=dc, tbl=0x2D, element=4, value="02")
    for prefix, id4, zone in (("123", "4567", 1), ("000", "0000", 64), ("12", "4567", 1), ("1234", "4567", 1), ("123", "456", 1), ("1O3", "4567", 1), ("123", "4567", 0),
                              ("123", "4567", 0x10000), ("123", "4567", 0x10001), ("12a", "4567", 1), ("123", "45 7", 1)):
        add("frm_enrol", dc=DC.hex(), prefix=prefix, id4=id4, zone=zone)
    for devtype, number in ((1, 1), (5, 0x101), (0x0D, 64), (3, 0), (0x100, 1), (3, 0x10001), (-1, 1)):
        add("frm_delete", dc=DC.hex(), devtype=devtype, number=number)
    for table, number, mask in ((0x37, 2, 7), (0x39, 1, 0), (0x36, 1, 0x100), (0x10000, 1, 1), (0x36, 0, 1), (0x36, 64, 0xFF)):
        add("frm_partition", dc=DC.hex(), table=table, number=number, mask=mask)
    for idx, size in ((0, 1), (0x12D, 2), (0xFFFF, 0xB0), (0x6B, 0), (0x6B, 0xB1), (0x10000, 1)):
        add("frm_index_write", dc=DC.hex(), idx=idx, value=fixture.pattern(size, 12).hex())
    for tbl, element, size in ((0x2D, 0, 1), (0x2D, 63, 2), (0xFFFF, 0xFFFF, 0xB0), (0x2D, 0, 0), (0x2D, 0, 0xB1), (0x2D, 0x10000, 1)):
        add("frm_table_write", dc=DC.hex(), tbl=tbl, element=element, value=fixture.pattern(size, 13).hex())
    parse_set = uniq(EVERY + replies + [DATA_3F[:-3], DATA_3F[:6], INFO[:13], b"\x0d\x3c", b"\x0d\xb0\x03\x35\x02\x00\x00", R35[:-4], B0_BUSY, reply35(0x12D, b"\x01"),
                                        frames.build_b0(0x03, 0x35, bytes([0xFF, 8, 0xFF, 2, 0x6B, 0, 0x20])), frames.build_b0(0x03, 0x42, bytes([0xFF, 8, 0x0C, 13]) + bytes(13) + b"\x20")])
    for frame in parse_set:
        add("frm_parse_b0", frame=frame.hex())
        add("frm_index_reply", frame=frame.hex())
        add("frm_table_reply", frame=frame.hex())
        add("frm_parse_3f", frame=frame.hex())
        add("frm_parse_3c", frame=frame.hex())
    long_login = b"\x0d\x09" + DC + bytes([codec.panel_checksum(b"\x09" + DC), 0x0A])
    for frame in uniq(EVERY + BROKEN + [long_login, frames.build(0x3B, bytes([0x10, 0x04, 4]) + fixture.pattern(4, 3)), reply42(0x2D, 0, 8)]):
        for text in ("none", "", "1024-1039", "1039-1024", "1040-1040", "1023-1023", "0-65535", "2628-2628,1024-1024"):
            add("frm_redact", frame=frame.hex(), ranges=text)

    # ---- the frame readers ----
    for chunks in uart_streams():
        add("frm_reader", max_buffer=frames.FrameReader.MAX_BUFFER, chunks=J(chunks))
        add("codec_panel_reader", max_gap_ms=-1, max_size=codec.PANEL_MAX_SIZE, t_ms=",".join("0" for _ in chunks), chunks=J(chunks))
    add("frm_reader", max_buffer=frames.MAX_FRAME, chunks=J([b"\x0d\xb0\x03\x35\xff" + bytes(200), bytes(200), ACK5]))
    add("frm_reader", max_buffer=frames.MAX_FRAME - 1, chunks=J([ACK5]))
    for times in ((0, 1999, 3998), (0, 2000, 2000), (0, 1000, 3000), (0, 0, 5000), (5000, 5000, 5000)):
        add("codec_panel_reader", max_gap_ms=2000, max_size=codec.PANEL_MAX_SIZE, t_ms=",".join(str(t) for t in times), chunks=J([A5_STATUS[:5], A5_STATUS[5:9], A5_STATUS[9:] + ACK5]))
    add("codec_panel_reader", max_gap_ms=0, max_size=codec.PANEL_MAX_SIZE, t_ms="0,0", chunks=J([A5_STATUS[:5], A5_STATUS[5:]]))
    for size in (8, 15, 16, 40):
        add("codec_panel_reader", max_gap_ms=-1, max_size=size, t_ms="0", chunks=J([A5_STATUS + R35 + ACK5 + b"\x0d\x77" + bytes(60) + ACK4]))

    # ---- images and HTTP ----
    for body in (bytes.fromhex("f401000000"), IMG_ACKS[0][1:-3], IMG_ACKS[1][1:-3], b"", b"\x00", b"\xff", fixture.pattern(2, 1), fixture.pattern(64, 2), fixture.pattern(192, 3), b"123456789"):
        add("film_crc", body=body.hex())
    for zone in range(256):
        add("film_camera", zone_bcd=zone)
    picture, picture2, clip = fixture.pattern(6000, 21), fixture.pattern(450, 22), fixture.pattern(700, 23)
    for serial, zone, index, count, data, ftype in ((PID, 0x05, 0, 2, picture2, "image"), (PID.lower(), 0x16, 1, 2, clip, "audio"), (PID, 0x99, 10, 11, b"", "image"), (PID, 0x1A, 0, 1, picture2, "image"), (PID, 0xA0, 0, 1, picture2, "image")):
        add("film_body", serial=serial, zone_bcd=zone, index=index, count=count, data=data.hex(), file_type=ftype, film_type="live")
    cases = [
        image(0x00, 1, picture, last=False, total=0xFF),  # one file of the size seen in practice, 192-byte chunks
        image(0x00, 1, picture2, 64) + image(0x80, 2, fixture.pattern(130, 24), 64) + image(0x10, 0, clip, 192, last=True),  # two pictures, then the clip
        image(0xF0, 1, picture2, 64),  # the sequence wraps past ff
        [*image(0, 1, picture2, 64)[:3], *image(0, 1, picture2, 64)[4:]],  # a chunk is missing
        [*image(0, 1, picture2, 64)[:3], *image(0x40, 1, picture2, 64)],  # the panel starts again from a new header
        image(0, 1, picture2, 64, crc=b"\x00\x00"),  # the file fails its CRC
        [image_header(0, 1, picture2[:100]), *image_chunks(0, picture2, 64)],  # more data than the header declared
        image_chunks(0, picture2, 64),  # data with no header
        [image_header(0, 1, b""), *image(0x20, 2, picture2[:64], 64)],  # a header for an empty file
        [image(0, 1, picture2, 64)[0][:18], *image(0, 1, picture2[:64], 64)],  # a header cut short
        [image(0, 1, picture2[:64], 64)[0], image(0, 1, picture2[:64], 64)[1][:-10]],  # a chunk cut short
        [ACK5, A5_STATUS, IMG_ACKS[0], b"\x0d\xf4", *image(0, 1, picture2[:64], 64, zone=0x16, uid=0x0A, last=True, total=1, index=3)],
    ]
    for case in cases:
        add("film_assembler", frames=J(case))
    ok = b"HTTP/1.1 200 OK\r\nServer: test\r\nContent-Length: 4\r\n\r\n0 OK"
    http = [ok, b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\n0 OK\r\n0\r\n\r\n", b"HTTP/1.1 200 OK\r\ntransfer-encoding: Chunked\r\n\r\n2;x=1\r\n0 \r\n2\r\nOK\r\n0\r\n\r\n",
            b"HTTP/1.0 200 OK\r\n\r\n4 no open task\n", b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", b"HTTP/1.1 500 Oops\r\nContent-Length: 3\r\n\r\nbad",
            b"HTTP/1.1 405 Not Allowed\r\n\r\n", b"HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\n0 OK", b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n0 OK",
            b"HTTP/1.1 200 OK\r\nContent-Length: nine\r\n\r\n0 OK", b"HTTP/1.1 200\r\nContent-Length: 4\r\n\r\n5 no", b"HTTP/1.1 abc OK\r\n\r\n", b"ICY 200 OK\r\n\r\n",
            b"200 OK\r\n\r\n", b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n", b"", b"HTTP/1.1 200 OK\r\nContent-Length: 65537\r\n\r\n",
            b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n", b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10001\r\n",
            b"HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\n 6 full"]
    for raw in http:
        add("http_reply", raw=raw.hex())
    urls = (f"https://{fixture.LOOPBACK_HOST}:8443/scripts/pir_film.php", f"http://{fixture.LOOPBACK_HOST}/upload?x=1", "http://[::1]:8080", f"https://{fixture.LOOPBACK_HOST}")
    for url in urls:
        add("film_post", url=url, panel_id=PID, zone_bcd=0x16, index=1, count=2, data=picture2.hex(), file_type="image", reply=ok.hex())
    for raw in http[1:12]:
        add("film_post", url=urls[0], panel_id=PID.lower(), zone_bcd=0x05, index=0, count=1, data=clip[:40].hex(), file_type="audio", reply=raw.hex())
    for files, text in ((3, "0 OK\n0 OK\n0 OK"), (3, "0 OK\n4 no open task\n0 OK"), (3, "!\n0 OK\n0 OK"), (3, "0 OK\n!\n0 OK"), (3, "1 busy\n0 OK\n0 OK"), (2, "5 x\n0 OK"),
                        (2, "6\n0 OK"), (2, "40 OK\n0 OK"), (1, "0 OK"), (1, "0 ok"), (2, "7 odd\n\n")):
        add("film_upload", files=files, replies=text)
    token = fixture.TOKEN_BYTES.hex()
    add("ka_body", panel_id=PID, rand=token)
    add("ka_body", panel_id=PID.lower(), rand=bytes(32).hex())
    add("ka_body", panel_id=PID, rand=(b"\xff" * 32).hex())
    bodies_json = ['{"ka_time":5}', '{"ka_time":"7","cmds":[{"name":"connect"}]}', '{"ka_time":4.9}', '{"ka_time":61}', '{"ka_time":60}', '{"ka_time":0}', '{"ka_time":-1}',
                   '{"ka_time":"abc"}', '{"ka_time":true}', '{"ka_time":null}', '{"ka_time":1e999}', '{"ka_time":"1e2"}', '{"ka_time":[5]}', "{}", "[]", '"text"', "null", "5",
                   '{"cmds":[{"name":"connect"}]}', '{"cmds":[{"name":"other"},{"name":"connect"}]}', '{"cmds":{"name":"connect"}}', '{"cmds":["connect"]}', '{"cmds":[]}',
                   '{"ka_time":12.5,"cmds":[{"name":"Connect"}]}', '{"ka_time":" 9 "}']
    for body in bodies_json:
        add("ka_interval", body=body)

    def http_ok(body: str) -> bytes:
        return f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n{body}".encode()

    update_urls = (f"https://{fixture.LOOPBACK_HOST}:8443/scripts/update.php", f"http://{fixture.LOOPBACK_HOST}:8080/scripts/update.php?v=3", "https://[::1]/u")
    for url in update_urls:
        add("ka_poll", url=url, panel_id=PID, rand=token, reply=http_ok(bodies_json[0]).hex())
    for body in bodies_json[1:8] + ["not json", "[]", "null"]:
        add("ka_poll", url=update_urls[0], panel_id=PID.lower(), rand=token, reply=http_ok(body).hex())
    for raw in (http[5], http[6], http[15], b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\ne\r\n{\"ka_time\":30}\r\n0\r\n\r\n"):
        add("ka_poll", url=update_urls[0], panel_id=PID, rand=token, reply=raw.hex())

    # ---- the settings map of the PowerMaster-30 ----
    for ptype, rev in ((8, 63), (7, 5), (0, 0), (13, 171)):
        add("smap_filename", ptype=ptype, rev=rev)
    settings = list(smap)
    by_type: dict[str, object] = {}
    for s in settings:
        by_type.setdefault((s.type, s.partial, s.sensitive), s)
    routed = sorted(_eng._index)
    sample = {s.key for s in settings[::61]} | {s.key for s in by_type.values()} | {k for k in routed if smap.get(k) is not None}
    for base in routed:
        for zone in (1, 2, 30, 64):
            try:
                sample.add(smap.zone(base, zone).key)
            except KeyError:
                pass
    for key in sorted(sample):
        add("smap_setting", setting=key)
        add("eng_route", setting=key)
    add("smap_setting", setting="NO_SUCH_SETTING")
    edges = set()
    for start, end in smap.sensitive_ranges()[:40]:
        edges.update({(start - 1, 1), (start, 1), (end - 1, 1), (end, 1), (start - 2, 2), (start - 2, 3), (end, 4), (end - 1, 2)})
    for addr, n in sorted(edges | {(0, 1), (0, 0), (0xFFFF, 1), (0x20E, 2), (0x20D, 1), (0x210, 1)}):
        if addr >= 0:
            add("smap_sensitive", addr=addr, n=n)
    plain = [s for s in settings if not s.sensitive and not smap.is_sensitive(s.addr, s.nbytes)]
    zone_keys = [s.key for s in smap.for_zone(1)][:6]
    for keys in ([plain[0].key], [s.key for s in plain[:8]], [plain[0].key, plain[-1].key], zone_keys, [s.key for s in plain[::400]][:12]):
        for gap in (0, 16, 64):
            add("eng_plan", keys="|".join(keys), merge_gap=gap)
    spans = sorted(smap.sensitive_ranges())
    for start, end in spans[:6]:
        before = [s for s in plain if s.end <= start][-1:]
        after = [s for s in plain if s.addr >= end][:1]
        if before and after:
            add("eng_plan", keys=f"{before[0].key}|{after[0].key}", merge_gap=max(16, after[0].addr - before[0].end))
    classes = sorted(smap.rf_classes_by_kind.get("zone", {}))[:3]
    for kind in ("zone", "keyfob", "nothing"):
        for rf_class in [*classes, 0, 0xFE]:
            for state in (0, 1, 2, 3, 0xFD):
                add("eng_describe", kind=kind, record=(bytes([0x39, 0x30, 0x00, 0x00, 0x00, rf_class, 0, 0, 0, state])).hex())
    add("eng_describe", kind="zone", record=bytes(10).hex())
    add("eng_describe", kind="zone", record=(b"\xff" * 10).hex())

    def setting(kind: str, bits: int, bitoff: int = 0, **extra) -> dict:
        return dict(s_type=kind, s_bits=bits, s_bitoff=bitoff, **extra)

    for raw in ("00", "01", "7f", "80", "ff", "", "0000"):
        add("smap_decode", **setting("BYTE", 8), raw=raw)
    for bits, off in ((1, 0), (1, 7), (2, 3), (4, 4), (3, 6), (7, 1)):
        for raw in ("00", "ff", "a5", "5a", "0000", "ffff", "a55a"):
            add("smap_decode", **setting("BITS", bits, off), raw=raw)
    for kind, bits in (("BYTES", 16), ("RFID", 32), ("BYTES", 24)):
        for seed in range(3):
            add("smap_decode", **setting(kind, bits), raw=fixture.pattern(bits // 8, seed).hex())
    for raw in ("0c00", "1300", "173b", "1800", "003c", "ffff", "0c", "0c0000"):
        add("smap_decode", **setting("TIME", 16), raw=raw)
    add("smap_decode", **setting("TIME", 12, 2), raw="0c00")
    for raw in (b"ZONE A\x00\x00", b"ZONE A  ", b"\x00" * 8, b"ZONE\xffXYZ", b"AB\x00CD\x00\x00\x00", b"\xff" * 8):
        add("smap_decode", **setting("STRING", 64), raw=raw.hex())
    for kind in ("CODE", "CODE_HEX", "ACCOUNT", "PIN", "PHONE"):
        for raw in (UC.hex(), "0000", "ffff", "00" + UC.hex(), "12ab"):
            add("smap_decode", **setting(kind, len(raw) * 4), raw=raw)
    for raw in ("000000000000", "192168001010", "1921680010ff", "0000"):
        add("smap_decode", **setting("IP_STRING", len(raw) * 4), raw=raw)
    add("smap_decode", **setting("MYSTERY", 8), raw="00")

    def enc(base: dict, value, current: str | None = None) -> None:
        kind = "bool" if isinstance(value, bool) else "int" if isinstance(value, int) else "str"
        inputs = {**base, "v_kind": kind, f"v_{kind}": value}
        if current is not None:
            inputs["current"] = current
        add("smap_encode", **inputs)

    for value in (0, 1, 255, 256, -1, "7", "0x10", " 12 ", "+3", "-1", "abc", "", True, False):
        enc(setting("BYTE", 8), value)
    for value in (0, 5, 60, 61, 4):
        enc(setting("BYTE", 8, s_min=5, s_max=60), value)
    for value in (0, 1, 2, 3, "2", True, False):
        enc(setting("BYTE", 8, s_options="0,1,3"), value)
    for value in (True, False, 1, 0, 2):
        enc(setting("BYTE", 8, s_options="0,1"), value)
        enc(setting("BITS", 1, 3), value, "f0")
        enc(setting("BITS", 1, 3), value, "0f")
    for value in (0, 3, 7, 8):
        for current in ("00", "ff", "a5"):
            enc(setting("BITS", 3, 2), value, current)
    enc(setting("BITS", 3, 2), 3)
    enc(setting("BITS", 3, 2), 3, "0000")
    enc(setting("BITS", 3, 6), 5, "ffff")
    enc(setting("BITS", 3, 6), 5, "0000")
    for value in (0, 1, 0x1234, 0xFFFF, 0x10000):
        enc(setting("BYTES", 16), value)
    enc(setting("RFID", 32), 1)
    for value in ("12:00", "19:00", " 7 : 5 ", "23:59", "24:00", "12:60", "noon", "1200", ""):
        enc(setting("TIME", 16), value)
    enc(setting("TIME", 8), "12:00")
    enc(setting("TIME", 16), 1200)
    for value in ("ZONE A", "", "SEVEN77", "EIGHT888", "tab\there", "~ok~"):
        enc(setting("STRING", 64), value)
    enc(setting("STRING", 64), 5)
    enc(setting("STRING", 12, 2), "A", "0000")
    for value in ("1234", " 1234 ", "123", "12345", "12a4", 1234, 34, -1, 10000, True, ""):
        enc(setting("CODE", 16), value)
    for value in ("0000", "9999", "5000"):
        enc(setting("CODE", 16, s_min=1, s_max=9998), value)
    for kind in ("CODE_HEX", "ACCOUNT"):
        for value in ("001234", "00ABCD", "00abcg", "1234", 1234, " 00ff00 "):
            enc(setting(kind, 24), value)
    for kind in ("PIN", "PHONE", "IP_STRING", "MYSTERY"):
        enc(setting(kind, 32), "1234")
    return v


def as_json(v: dict[str, list[dict]]) -> str:
    return json.dumps(v, sort_keys=True)

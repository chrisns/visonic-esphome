"""The phone's side of a camera stream: asks for it as Home does, takes the packets, checks and
opens them with a cipher that is not ours, and puts the H.264 back together."""

import base64
import hashlib
import hmac
import os
import socket
import struct
import time

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes


def tlv(*items):
    return b"".join(bytes([t, len(v)]) + v for t, v in items)


def untlv(data):
    out = {}
    while data:
        out[data[0]] = data[2:2 + data[1]]
        data = data[2 + data[1]:]
    return out


class Keys:
    def __init__(self, key, salt, label):
        def take(what, n):
            iv = bytearray(salt + b"\0\0")
            iv[7] ^= what
            return self.ctr(key, bytes(iv), bytes(n))
        self.key, self.auth, self.salt = take(label, 16), take(label + 1, 20), take(label + 2, 14)

    @staticmethod
    def ctr(key, iv, data):
        return Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor().update(data)

    def open(self, ssrc, index, data):
        iv = int.from_bytes(self.salt + b"\0\0", "big") ^ ssrc << 64 ^ index << 16
        return self.ctr(self.key, iv.to_bytes(16, "big"), data)

    def tag(self, data):
        return hmac.new(self.auth, data, hashlib.sha1).digest()[:10]


class Stream:
    """`put(iid, value, response)` writes a characteristic of the camera and returns its value."""

    SETUP, SELECT, STATUS = 45, 44, 46

    def __init__(self, put, receiver="127.0.0.1"):
        self.put, self.session = put, os.urandom(16)
        self.key, self.salt = os.urandom(16), os.urandom(14)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        # 10.0.2.2 is what an emulated board calls this machine: it arrives on the loopback.
        self.sock.bind(("127.0.0.1" if receiver == "10.0.2.2" else receiver, 0))
        self.address = receiver
        self.port = self.sock.getsockname()[1]

    async def setup(self):
        srtp = tlv((1, b"\0"), (2, self.key), (3, self.salt))
        where = tlv((1, b"\0"), (2, self.address.encode()), (3, struct.pack("<H", self.port)), (4, struct.pack("<H", self.port + 1)))
        got = await self.put(self.SETUP, base64.b64encode(tlv((1, self.session), (3, where), (4, srtp), (5, srtp))).decode(), True)
        self.answer = untlv(base64.b64decode(got))
        assert self.answer[1] == self.session
        return self.answer[2][0]

    async def command(self, what):
        rtp = tlv((1, b"\x63"), (2, os.urandom(4)), (3, struct.pack("<H", 299)), (4, struct.pack("<f", 0.5)))
        video = tlv((1, b"\0"), (2, tlv((1, b"\1"), (2, b"\0"), (3, b"\0"))),
                    (3, tlv((1, struct.pack("<H", 640)), (2, struct.pack("<H", 360)), (3, b"\x1e"))),  # as an iPhone asks
                    (4, rtp))
        control = tlv((1, self.session), (2, bytes([what])))
        await self.put(self.SELECT, base64.b64encode(tlv((1, control), (2, video)) if what == 1 else tlv((1, control))).decode(), False)

    def receive(self, seconds):
        """(H.264 with start codes, whole pictures, frames, sender reports). Of whole frames only: a
        picture is on its way for a while, and the time can be up in the middle of one."""
        rtp, rtcp = Keys(self.key, self.salt, 0), Keys(self.key, self.salt, 3)
        ssrc = int.from_bytes(self.answer[6], "little")
        out, last, wholes, frames, reports, piece, slices = b"", None, 0, 0, 0, b"", 0
        frame, key = b"", False
        self.sock.settimeout(0.2)
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                p = self.sock.recv(2048)
            except TimeoutError:
                continue
            assert int.from_bytes(p[8:12] if p[1] & 0x7F != 72 else p[4:8], "big") == ssrc
            if p[1] == 200:
                assert rtcp.tag(p[:-10]) == p[-10:], "a report's tag"
                index = int.from_bytes(p[-14:-10], "big") & 0x7FFFFFFF
                plain = rtcp.open(ssrc, index, p[8:-14])
                assert len(plain) == 20 and index == reports + 1
                reports += 1
                continue
            assert p[0] == 0x80 and p[1] & 0x7F == 99, p[:2]
            n = int.from_bytes(p[2:4], "big")
            assert last is None or n == (last + 1) & 0xFFFF, f"packets {last} then {n}"
            last = n
            assert rtp.tag(p[:-10] + bytes(4)) == p[-10:], "a packet's tag"
            body = rtp.open(ssrc, n, p[12:-10])
            if body[0] & 31 == 28:
                if body[1] & 0x80:
                    piece = bytes([body[0] & 0xE0 | body[1] & 31])
                piece += body[2:]
                if not body[1] & 0x40:
                    continue
                body = piece
            key |= body[0] & 31 == 7
            frame += b"\0\0\0\1" + body
            # What Apple's receiver turns down and FFmpeg does not: many slices, or a tiny one.
            if body[0] & 31 in (1, 5):
                slices += 1
                assert len(body) >= 12, f"a slice of {len(body)} bytes"
            if p[1] & 0x80:
                assert slices == 1, f"{slices} slices in a frame"
                out, wholes, frames = out + frame, wholes + key, frames + 1
                slices, frame, key = 0, b"", False
        return out, wholes, frames, reports

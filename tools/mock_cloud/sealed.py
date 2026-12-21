# Mirrors in part the reference tree's pl31 uplink and its test fakes.
"""The optional AES-sealed frame variant.

The sealed region follows the public alarm-reporting framing standard that the
reference client implements in dc09.py: pad, '|', data, ']', a 20 character
GMT time stamp, AES-CBC with a zero IV, sent as hex text.

ASSUMED throughout. The live service never accepted a sealed frame (it has no
key for the test panel), so nothing here was checked against it.

AES itself comes from the 'cryptography' package. The mock never installs it.
Where the interpreter lacks it, available() is False and the variant is
unimplemented: MockCloud refuses to start with a key.
"""
from __future__ import annotations

import os
import re
from datetime import datetime, timedelta, timezone

BLOCK = 16
STAMP_LEN = 20
SKEW_AHEAD = 20.0
SKEW_BEHIND = 40.0
_STAMP = re.compile(rb"_(\d\d):(\d\d):(\d\d),(\d\d)-(\d\d)-(\d{4})")
_NOT_IN_PAD = frozenset(b"|[]")


class SealError(ValueError):
    """A sealed region that does not open."""


def available() -> bool:
    try:
        import cryptography.hazmat.primitives.ciphers  # noqa: F401,PLC0415
    except Exception:  # noqa: BLE001
        return False
    return True


class Cipher:
    def __init__(self, key: bytes) -> None:
        if len(key) not in (16, 24, 32):
            raise ValueError("key must be 16, 24 or 32 bytes")
        from cryptography.hazmat.primitives.ciphers import Cipher as _C, algorithms, modes  # noqa: PLC0415

        self._c = _C(algorithms.AES(key), modes.CBC(bytes(BLOCK)))

    def __repr__(self) -> str:
        return "Cipher(<key hidden>)"

    def encrypt(self, data: bytes) -> bytes:
        e = self._c.encryptor()
        return e.update(data) + e.finalize()

    def decrypt(self, data: bytes) -> bytes:
        d = self._c.decryptor()
        return d.update(data) + d.finalize()


def now_stamp(offset: float = 0.0) -> bytes:
    when = datetime.now(timezone.utc) + timedelta(seconds=offset)
    return when.strftime("_%H:%M:%S,%m-%d-%Y").encode("ascii")


def parse_stamp(text: bytes) -> datetime | None:
    m = _STAMP.fullmatch(bytes(text))
    if not m:
        return None
    hh, mi, ss, mo, dd, yy = (int(g) for g in m.groups())
    try:
        return datetime(yy, mo, dd, hh, mi, ss, tzinfo=timezone.utc)
    except ValueError:
        return None


def skew_ok(stamp: datetime, offset: float = 0.0) -> bool:
    now = datetime.now(timezone.utc) + timedelta(seconds=offset)
    diff = (stamp - now).total_seconds()
    return -SKEW_BEHIND <= diff <= SKEW_AHEAD


def seal(cipher: Cipher, data: bytes, stamp: bytes) -> bytes:
    """Upper-case hex text of pad | data ] stamp."""
    region = b"|" + bytes(data) + b"]" + bytes(stamp)
    need = (-len(region)) % BLOCK or BLOCK
    pad = bytearray()
    while len(pad) < need:
        pad.extend(b for b in os.urandom(need * 2) if b not in _NOT_IN_PAD)
    return cipher.encrypt(bytes(pad[:need]) + region).hex().upper().encode("ascii")


def unseal(cipher: Cipher, text: bytes) -> tuple[bytes, bytes]:
    """(data, stamp) from the hex text after '['. Raises SealError."""
    text = bytes(text)
    if not text or len(text) % (2 * BLOCK):
        raise SealError("not whole blocks of hex")
    try:
        raw = bytes.fromhex(text.decode("ascii"))
    except (UnicodeDecodeError, ValueError):
        raise SealError("not hex") from None
    plain = cipher.decrypt(raw)
    stamp = plain[-STAMP_LEN:]
    if parse_stamp(stamp) is None or plain[-STAMP_LEN - 1:-STAMP_LEN] != b"]":
        raise SealError("no time stamp after ']' (wrong key?)")
    body = plain[:-STAMP_LEN - 1]
    bar = body.find(b"|")
    if bar < 0:
        raise SealError("no pad end")
    return body[bar + 1:], stamp

"""Made-up values that every committed fixture uses. None of them belongs to a real installation."""
from __future__ import annotations

PANEL_ID = "1A2B3C"
ACCOUNT = "000000"
USER_CODE = bytes.fromhex("1234")  # the code field of arm frames
DOWNLOAD_CODE = bytes.fromhex("5678")  # the code field of login, enrol and settings-write frames
LOOPBACK_HOST = "127.0.0.1"

# AES test keys. Each is 00 01 00 02 00 03 and so on: every byte position differs, so a byte-order
# mistake shows, and nobody (and no secret scanner) can mistake them for a real key.
KEY_128 = bytes(b for n in range(1, 9) for b in (0, n))
KEY_192 = bytes(b for n in range(1, 13) for b in (0, n))
KEY_256 = bytes(b for n in range(1, 17) for b in (0, n))
WRONG_KEY = bytes(b for n in range(1, 9) for b in (1, n))

# One fixed moment for every timestamp: 2001-02-03 04:05:06 UTC.
EPOCH_S = 981173106
TIMESTAMP = b"_04:05:06,02-03-2001"
PANEL_CLOCK = bytes([6, 5, 4, 3, 2, 1])  # the same moment as a panel writes it: second, minute, hour, day, month, year less 2000

# Data types of a setting value in a B0 reply, as the reference's frames.parse_index_reply lists them.
TEXT_TYPES = frozenset({0, 6, 7, 8, 9})
UNICODE_TYPE = 10
FILL_TEXT = b"FIXTURE TEXT    "


def synthetic_value(kind: str, dtype: int, length: int) -> bytes:
    """What a rewritten setting holds: as many bytes as the panel sent, and none of them the panel's.

    ``kind`` is what the allowlist says the setting is. Text becomes a fixed phrase, a table with
    one entry per zone becomes a count from 0 to 3, anything else (digits of an account or a
    telephone number, a serial number, an address) becomes zeros. Calling it again on its own
    output changes nothing, which the scrubber's proof relies on.
    """
    if kind == "zones":
        return bytes(n % 4 for n in range(length))
    if kind == "text" or dtype in TEXT_TYPES or dtype == UNICODE_TYPE:
        if dtype == UNICODE_TYPE:
            wide = b"".join(bytes([c, 0]) for c in FILL_TEXT)
            return (wide * (length // len(wide) + 1))[:length]
        return (FILL_TEXT * (length // len(FILL_TEXT) + 1))[:length]
    return bytes(length)

TOKEN_BYTES = bytes(b for n in range(1, 17) for b in (0x10, n))  # the 32 "random" bytes of a keep-alive body

JPEG_MAGIC = bytes.fromhex("ffd8ff")
RIFF_MAGIC = b"RIFF"


def pattern(length: int, seed: int = 0) -> bytes:
    """Deterministic filler for synthetic payloads. It never forms a picture or audio signature."""
    out = bytearray()
    state = (seed * 2654435761 + 0x9E3779B9) & 0xFFFFFFFF
    while len(out) < length:
        state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
        out.append((state >> 16) & 0xFF)
    data = bytes(out)
    while JPEG_MAGIC in data or RIFF_MAGIC in data:  # pragma: no cover - vanishingly rare
        data = data.replace(JPEG_MAGIC, b"\x00\x01\x02").replace(RIFF_MAGIC, b"riff")
    return data


def counter_stream(start: int = 0):
    """A stand-in for os.urandom: bytes that count up from ``start``."""
    state = {"next": start & 0xFF}

    def rand(n: int) -> bytes:
        first = state["next"]
        state["next"] = (first + n) & 0xFF
        return bytes((first + i) & 0xFF for i in range(n))

    return rand

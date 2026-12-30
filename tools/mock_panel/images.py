"""Synthetic picture and sound files for the mock panel's camera captures.

The picture is a real, tiny JPEG (16 by 8 pixels, grey ramp) so that a master which opens it
with an image library accepts it. A comment segment pads it to the size asked for and makes
every file different. The sound is a RIFF/WAVE header with a made-up body.

Nothing here comes from a real camera.
"""

from __future__ import annotations

import os
from pathlib import Path

_JPEG = bytes.fromhex(
    "ffd8ffe000104a46494600010100000100010000ffdb004300281c1e231e19282321232d2b28303c64413c37373c7b585d"
    "4964918099968f808c8aa0b4e6c3a0aadaad8a8cc8ffcbdaeef5ffffff9bc1fffffffaffe6fdfff8ffc0000b0800080010"
    "01011100ffc4001f0000010501010101010100000000000000000102030405060708090a0bffc400b51000020103030204"
    "03050504040000017d01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a16"
    "1718191a25262728292a3435363738393a434445464748494a535455565758595a636465666768696a737475767778797a"
    "838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6"
    "d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffda0008010100003f00ad6b174ad09a4fb2da3483ef9f953e"
    "a7fce6bfffd9"
)
# A test that looks at the picture gives its own: this one is grey, and a real camera's is not.
if os.environ.get("MOCK_PANEL_JPEG"):
    _JPEG = Path(os.environ["MOCK_PANEL_JPEG"]).read_bytes()


def _filler(n: int, seed: int) -> bytes:
    """n bytes that depend on the seed. No ff, so they cannot look like a JPEG marker."""
    out = bytearray()
    x = (seed * 2654435761 + 12345) & 0xFFFFFFFF
    while len(out) < n:
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out.append((x >> 16) % 0xFF)
    return bytes(out)


def jpeg(size: int, zone: int, capture: int, index: int) -> bytes:
    """A valid JPEG of exactly `size` bytes, or of the base size if `size` is too small."""
    pad = size - len(_JPEG) - 4
    if pad < 0:
        return _JPEG
    seed = (zone << 16) | (capture << 8) | index
    comment = b"\xff\xfe" + (pad + 2).to_bytes(2, "big") + _filler(pad, seed)
    return _JPEG[:2] + comment + _JPEG[2:]


def wav(size: int, zone: int, capture: int) -> bytes:
    """A RIFF/WAVE clip of `size` bytes: 8 kHz, mono, 8 bit."""
    body = max(size - 44, 1)
    header = (
        b"RIFF" + (36 + body).to_bytes(4, "little") + b"WAVE"
        + b"fmt " + (16).to_bytes(4, "little") + (1).to_bytes(2, "little") + (1).to_bytes(2, "little")
        + (8000).to_bytes(4, "little") + (8000).to_bytes(4, "little") + (1).to_bytes(2, "little") + (8).to_bytes(2, "little")
        + b"data" + body.to_bytes(4, "little")
    )
    return header + _filler(body, 0xA0D10 ^ (zone << 8) ^ capture)

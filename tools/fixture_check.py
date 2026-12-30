#!/usr/bin/env python3
"""Check that every committed fixture holds only made-up values where a real one could sit.

    python3 -B tools/fixture_check.py              every fixture: exit 0 when clean, 1 when not
    python3 -B tools/fixture_check.py -v           also say how many fields of each kind were read
    python3 -B tools/fixture_check.py PATH ...     only these files

The leak guard (tools/leak_check.py) searches for values it is given. It is given no code, on
purpose: a list of the real codes on disk would be one more place to lose them. So nothing in the
guard can stop a real code. This check can, without knowing one: it knows where a code, a panel
id, an account, a hardware address, a key or a token sits in each kind of fixture, and accepts
only the frozen fixture values there (docs/design/INDEX.md section 12).

What is read: tests/vectors/, tests/scenarios/, every other .jsonl under tests/, every .yaml
under tests/ and docs/, and every yaml block in a .md file under docs/ and tests/.

It fails closed. A frame of a class that carries a code and whose layout is not the one this
file knows is reported, not passed. So is a field whose name says it is sensitive and for which
there is no rule here.

Two sources, restated here as tables so that the check needs neither at run time:

  - the reference Python tree (my own cloud codec and panel configuration code) at tag
    esphome-port-oracle-1:
    custom_components/visonic/direct/pl31/codec.py (the two checksums, frame lengths, the cloud
    frame header), panel_config/frames.py (checksum, the records of a B0 reply, and redact():
    which bytes of a settings write, a login and a memory frame are a code),
    direct/pl31/arbiter.py and panel_config/engine.py (the code-bearing setting indexes, the
    address of the download code)
  - derived from pyvisonic 4.1.6, third_party/pyvisonic-4.1.6/src/pyvisonic/: py_types_sending.py:45-93
    (pmSendMsg: the commands and their placeholder bytes), with the call sites that say which
    placeholder is a code: py_visonic.py:257-276, :352, :386-453, :515,
    py_visonic_sequencer.py:524, :650, :982, py_visonic_message_base.py:129-132; the codes it
    guesses, py_panel_type_data.py:75-77 and py_visonic_sequencer.py:495-505; and
    py_eprom.py:86-204 (where codes, telephone and account numbers, the serial number and the
    panel id sit in panel memory)
"""
from __future__ import annotations

import base64
import fnmatch
import json
import random
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path
from typing import Iterator

REPO = Path(__file__).resolve().parents[1]

# ---------------------------------------------------------------------------------------------
# the frozen fixture values (docs/design/INDEX.md section 12, docs/design/vector-format.md section 3)

PANEL_ID = "1A2B3C"
ACCOUNT = "000000"
USER_CODE = "1234"  # the code field of arm, disarm, mute, siren, bypass and set-baud frames
DOWNLOAD_CODE = "5678"  # the code field of login, enrol and settings-write frames
NO_CODE = "0000"
# The mock panel's memory holds a second user and two installer codes (tools/mock_panel/model.py,
# docs/design/mock-panel.md section 4). They appear in the memory blocks of the scenario traces only.
SECOND_USER = "2468"
INSTALLER_CODES = ("7410", "8520")
AES_KEYS = ("00010002000300040005000600070008", "000100020003000400050006000700080009000a000b000c",
            "000100020003000400050006000700080009000a000b000c000d000e000f0010", "01010102010301040105010601070108")
TOKEN_BYTES = bytes(b for n in range(1, 17) for b in (0x10, n))  # the 32 "random" bytes of a keep-alive body
TIMESTAMP = "_04:05:06,02-03-2001"
DEVICE_IDS = ("123-4567", "000-0000", "000-4153", "300-4153", "301-4153", "120-4153", "121-4153", "050-4153")  # made-up enrolment ids
HARDWARE_ADDRESSES = ("98:35:69:ab:f6:79",)  # the address ESPHome gives a host build
# 10.0.2.100 is the guestfwd address of QEMU's user-mode network: it exists only inside the
# emulator, which forwards it to 127.0.0.1 on this machine (tests/esphome/vcore-emu-net.yaml).
LOOPBACK_HOSTS = ("127.0.0.1", "::1", "[::1]", "localhost", "cloud.invalid", "192.0.2.1", "10.0.2.100")
DUMMY_WORDS = ("dummy", "too-short")  # every credential in a test YAML says what it is



def guessed_codes(count: int = 16) -> tuple[str, ...]:
    """The download codes pinned pyvisonic tries when it is given none, in the order it tries them.

    First its three built-in codes (DLCODE_1 to DLCODE_3 of pmPanelConfig, py_panel_type_data.py:75-77),
    then two random bytes at a time from random.randint(10, 240)
    (py_visonic_sequencer.py:495-505). The oracle seeds that generator with RANDOM_SEED, read here
    from tools/oracle/harness.py so that the two cannot drift apart. None of these is a real code.
    """
    match = re.search(r"^RANDOM_SEED\s*=\s*(\d+)", (REPO / "tools/oracle/harness.py").read_text(), re.M)
    if not match:
        return ("5650", "aaaa", "bbbb")  # without the seed the random ones are not known, and fail
    rng = random.Random(int(match.group(1)))
    walk = [f"{rng.randint(10, 240):02x}{rng.randint(10, 240):02x}" for _ in range(count)]
    return ("5650", "aaaa", "bbbb", *walk)


# Values that are right in one place only. Each entry: file pattern, kind of field, values, why.
EXCEPTIONS = (
    ("tests/scenarios/mo_17_access_denied.jsonl", "download code", ("1111",), "the scenario gives the master a wrong code on purpose"),
    ("tests/scenarios/mo_28_oracle_only_code_walk.jsonl", "download code", guessed_codes(),
     "the codes pinned pyvisonic guesses when it is given none: three defaults, then its seeded generator"),
    ("tests/esphome/validate/bad-*.yaml", "yaml", (), "each of these files is refused by the build for the one wrong value it holds"),
)

# ---------------------------------------------------------------------------------------------
# frames


def checksums(body: bytes) -> set[int]:
    """Every checksum a reader of the reference takes for the bytes between 0d and the checksum."""
    total = sum(body)
    std = 0xFF - (total % 0xFF)
    std = 0 if std == 0xFF else std
    alt = 256 - (total % 255)
    alt = 1 if alt == 256 else alt & 0xFF
    carry = 0
    for value in body:
        carry += value
        if carry >= 0x100:
            carry = (carry & 0xFF) + 1
    return {std, (std + 1) & 0xFF, alt, ~carry & 0xFF}


# Classes whose frames carry a code, and what else in them must be as expected.
#   length    of the whole frame, or the offset of the byte that adds to it
#   marker    fixed bytes after the class byte: offset -> value. A broken frame is looked at only when they match
#   code      offset of the two code bytes, and whose code it is
LOGIN, EVENT_LOG, ARM, BYPASS, POWERLINK, SETTINGS, MEMORY = 0x24, 0xA0, 0xA1, 0xAA, 0xAB, 0xB0, (0x3B, 0x3D, 0x3F)
USER_CODE_WRITES = frozenset({0x3E, 0x41, 0x47})  # B0 writes that take the user code: siren, set baud, siren mode
CODE_INDEXES = frozenset({0x08, 0x0F, 0x1F, 0x3F, 0x40, 0x54, 0x55, 0x56, 0x82, 0x83, 0x9F, 0xA2, 0xAA, 0xE5, 0x11D, 0x13D})

# Panel memory: (first address, bytes, what it holds). A memory frame that touches one of these
# must hold a fixture value there. From py_eprom.py:86-204, and engine.DOWNLOAD_CODE_ADDR.
MEMORY_MAP = (
    (273, 2, "code"), (288, 8, "digits"), (296, 3, "digits"), (299, 8, "digits"), (307, 3, "digits"),
    (310, 32, "digits"), (342, 8, "digits"), (350, 8, "digits"), (371, 3, "digits"), (374, 1, "digits"), (376, 8, "digits"),
    (396, 32, "digits"), (506, 16, "code"), (522, 2, "code"), (524, 2, "code"), (526, 2, "code"), (528, 2, "code"),
    (1072, 6, "serial"), (2712, 96, "code"), (2852, 3, "panel id"),
)
MOCK_SERIAL = bytes.fromhex("000000000001")


class Finding:
    def __init__(self, where: str, what: str) -> None:
        self.where, self.what = where, what

    def __str__(self) -> str:
        return f"{self.where}: {self.what}"


class Context:
    """Where a value was read, and which exceptions hold there."""

    def __init__(self, path: str, counts: Counter) -> None:
        self.path, self.counts = path, counts
        self.line = 0
        self.direction = ""  # tx or rx for a frame of a trace, when known
        self.trace_line = False  # the line is a trace line: its key k is the kind of line, not a key
        self.allowed: dict[str, set[str]] = {}
        for pattern, kind, values, _why in EXCEPTIONS:
            if fnmatch.fnmatchcase(path, pattern):
                self.allowed.setdefault(kind, set()).update(v.lower() for v in values)
        self.yaml_free = "yaml" in self.allowed

    def where(self) -> str:
        return f"{self.path}:{self.line}" if self.line else self.path

    def codes(self, kind: str) -> set[str]:
        base = {"user code": {USER_CODE}, "download code": {DOWNLOAD_CODE},
                "any code": {USER_CODE, DOWNLOAD_CODE, NO_CODE, SECOND_USER, *INSTALLER_CODES, "ffff"}}[kind]
        return base | self.allowed.get(kind, set())


def _code(ctx: Context, frame: bytes, at: int, kind: str, what: str) -> Iterator[Finding]:
    ctx.counts[f"{kind} in a frame"] += 1
    value = frame[at : at + 2].hex()
    if value not in ctx.codes(kind):
        yield Finding(ctx.where(), f"{what}: the {kind} field does not hold the fixture code")


def _memory(ctx: Context, frame: bytes) -> Iterator[Finding]:
    """A memory frame: 0d class addr(2, low first) count data checksum 0a."""
    addr, count = frame[2] | frame[3] << 8, frame[4]
    data = frame[5 : 5 + count]
    for first, size, holds in MEMORY_MAP:
        low, high = max(addr, first), min(addr + count, first + size)
        if low >= high:
            continue
        ctx.counts[f"{holds} in panel memory"] += 1
        got = data[low - addr : high - addr]
        if holds == "code":
            # Codes are two bytes each. Compare the part that is in this frame with every fixture code.
            for slot in range(first + ((low - first) // 2) * 2, high, 2):
                part_low, part_high = max(slot, low), min(slot + 2, high)
                part = data[part_low - addr : part_high - addr]
                options = {bytes.fromhex(code)[part_low - slot : part_high - slot] for code in ctx.codes("any code")}
                if part not in options:
                    yield Finding(ctx.where(), f"memory at {slot}: a code that is not a fixture code")
                    break
        elif holds == "panel id":
            if got != bytes.fromhex(PANEL_ID)[low - first : high - first] and any(got):
                yield Finding(ctx.where(), f"memory at {first}: a panel id that is not the fixture id")
        elif holds == "serial":
            if got != MOCK_SERIAL[low - first : high - first] and any(got):
                yield Finding(ctx.where(), f"memory at {first}: a serial number that is not the mock panel's")
        elif any(b not in (0x00, 0xFF) for b in got):
            yield Finding(ctx.where(), f"memory at {first}: digits of a telephone or account number")


def _records(frame: bytes) -> list[tuple[int, int]] | None:
    """(start, length) of each record payload of a B0 reply, or None when the data is not records and a counter."""
    end = 5 + frame[4] - 1
    at, out = 5, []
    while at < end:
        if at + 4 > end or at + 4 + frame[at + 3] > end:
            return None
        out.append((at + 4, frame[at + 3]))
        at += 4 + frame[at + 3]
    return out or None


def _settings_reply(ctx: Context, frame: bytes) -> Iterator[Finding]:
    """A reply by index (35) or table (42): a record of a code-bearing index must hold fixture codes."""
    records = _records(frame)
    head = 3 if frame[3] == 0x35 else 14
    if records is None:
        # Not readable as records. That is safe only when nothing in it could be a code record.
        if frame[4] > 8:
            yield Finding(ctx.where(), f"a settings reply (b0 {frame[2]:02x} {frame[3]:02x}) that cannot be read as records")
        return
    for at, length in records:
        if length < 2 or (frame[at] | frame[at + 1] << 8) not in CODE_INDEXES:
            continue
        ctx.counts["code-bearing setting in a reply"] += 1
        values = frame[at + head : at + length] if length >= head else b""
        pairs = [values[i : i + 2].hex() for i in range(0, len(values), 2)]
        if len(values) % 2 or any(pair not in ctx.codes("any code") for pair in pairs):
            yield Finding(ctx.where(), f"a reply for code-bearing setting {frame[at] | frame[at + 1] << 8:#x} holds a value that is not a fixture code")


def check_frames(ctx: Context, blob: bytes) -> Iterator[Finding]:
    """Every frame of a code-bearing class in ``blob``, whole or broken."""
    at = blob.find(b"\x0d")
    while at >= 0:
        yield from _frame_at(ctx, blob, at)
        at = blob.find(b"\x0d", at + 1)


def _frame_at(ctx: Context, blob: bytes, at: int) -> Iterator[Finding]:
    rest = len(blob) - at
    if rest < 3:
        return
    cls = blob[at + 1]
    if cls == 0x09:
        # A login is four bytes. A longer one carries a code in a layout nobody has decoded,
        # except the one form the reference tests make: the two code bytes and nothing else.
        for size in range(5, min(rest, 16) + 1):
            frame = blob[at : at + size]
            if frame[-1] == 0x0A and frame[-2] in checksums(frame[1:-2]):
                ctx.counts["download code in a frame"] += 1
                if size == 5 and frame[2] in (0x00, 0x43):
                    return  # one byte cannot hold a two-byte code: a zero, or the 43 that ends a PowerLink command
                if size != 6 or frame[2:4].hex() not in ctx.codes("download code"):
                    yield Finding(ctx.where(), "a login (09) with a payload that is not the fixture download code")
                return
        return
    if cls in (LOGIN, EVENT_LOG, ARM, BYPASS, POWERLINK) or cls in MEMORY or cls == SETTINGS:
        if cls == LOGIN:
            size = 14
        elif cls in MEMORY or cls == SETTINGS:
            if rest < 5:
                return
            size = (7 if cls in MEMORY else 8) + blob[at + 4]
        else:
            size = 15
    else:
        return
    frame = blob[at : at + size]
    whole = len(frame) == size and frame[-1] == 0x0A
    valid = whole and frame[-2] in checksums(frame[1:-2])
    cut = len(frame) < size  # the blob ends inside the frame: a chunk of a stream, or a frame cut short on purpose
    if not valid and not cut and not whole:
        return  # bytes that only look like the start of a frame
    name = f"{cls:02x}"

    def bad(text: str) -> Finding:
        return Finding(ctx.where(), f"a frame of class {name} {text}, so its code field cannot be found")

    if cls == LOGIN:
        if frame[2:4] != b"\x00\x00":
            if valid:
                yield bad("with another layout")
            return
        # pyvisonic's table has one code field here (DOWNLOAD_DL, py_types_sending.py:53), and
        # zeros after it. Other bytes after a fixture code are not a code: they are read again
        # as frames of their own by check_frames, which looks at every 0d.
        if valid and any(frame[6:12]) and frame[4:6].hex() not in ctx.codes("download code"):
            yield bad("with another layout")
        elif len(frame) >= 6:
            yield from _code(ctx, frame, 4, "download code", "a login (24)")
    elif cls == ARM:
        if frame[2:4] != b"\x00\x00" or (whole and frame[12] != 0x43):
            if valid:
                yield bad("with another layout")
            return
        if len(frame) >= 7:
            yield from _code(ctx, frame, 5, "user code", "an arm, disarm or mute frame (a1)")
    elif cls == EVENT_LOG:
        # The request is a0 00 00 00 code. What the panel sends back is an entry of the log, with no code.
        if ctx.direction == "rx" or frame[2:5] != b"\x00\x00\x00" or (whole and frame[12] != 0x43):
            return
        if valid and any(frame[7:12]):
            return  # an entry whose first fields are zero
        if len(frame) >= 7:
            yield from _code(ctx, frame, 5, "user code", "an event log request (a0)")
    elif cls == BYPASS:
        if valid:
            if frame[12] != 0x43:
                yield bad("with another layout")
            else:
                yield from _code(ctx, frame, 2, "user code", "a bypass frame (aa)")
    elif cls == POWERLINK:
        if frame[2] != 0x0A or len(frame) < 5 or frame[3] != 0x00:
            if valid and frame[2] == 0x0A:
                yield bad("with another layout")
            return
        if frame[4] == 0x00:
            if len(frame) >= 7:
                yield from _code(ctx, frame, 5, "download code", "an enrol frame (ab 0a)")
        elif frame[4] == 0x01:
            ctx.counts["download code in a frame"] += 1
            if len(frame) >= 7 and frame[5:7] != b"\x00\x00":
                yield Finding(ctx.where(), "an init frame (ab 0a, form 01) with a code in it")
        elif valid:
            yield bad("with a form that is not known")
    elif cls in MEMORY:
        if valid:
            yield from _memory(ctx, frame)
    elif cls == SETTINGS:
        kind, cmd = frame[2], frame[3] if len(frame) > 3 else 0
        if kind in (0x00, 0x04):
            if valid and frame[4] < 2:
                yield bad("that is too short to hold one")
            elif len(frame) >= 7 and (valid or cut or frame[size - 3] == 0x43):
                whose = "user code" if cmd in USER_CODE_WRITES else "download code"
                yield from _code(ctx, frame, 5, whose, f"a settings write (b0 {kind:02x} {cmd:02x})")
        elif kind in (0x02, 0x03) and cmd in (0x35, 0x42) and valid:
            yield from _settings_reply(ctx, frame)


# ---------------------------------------------------------------------------------------------
# cloud frames, HTTP bodies and other text

_CLOUD = re.compile(rb'"\*?[A-Z][A-Z-]{1,9}"[0-9]{4}([^\[\]"]{0,40})\[')
_HEADER = re.compile(rb"(?:R([^L#]*))?(?:L([^#]*))?(?:#(.*))?", re.S)
_ASSIGNED = re.compile(r'(?<![A-Za-z_])(serial|panel_id|panelid|panel id|account|token)["\']?\s*[:=]\s*["\']?([^\s"\'&,;{}]*)', re.I)
_ADDRESS = re.compile(r"(?<![0-9A-Fa-f:.-])((?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2})(?![0-9A-Fa-f:-])")
_URL = re.compile(r"https?://(\[[0-9A-Fa-f:]+\]|[^/:\s\"']+)")
_TOKEN = re.compile(r'"token"\s*:\s*\{[^}]*"value"\s*:\s*"([^"]*)"')


def is_panel_id(value: str, masked: bool = False) -> bool:
    """The fixture id in either letter case, or the end of it (the masking tests cut it short).

    ``masked``: also the fixture id with its first characters shown as stars, as the reference's
    log masking writes it.
    """
    if masked and value.startswith("*"):
        stars = len(value) - len(value.lstrip("*"))
        return 0 < stars < len(PANEL_ID) and len(value) == len(PANEL_ID) and PANEL_ID.lower().endswith(value[stars:].lower())
    return PANEL_ID.lower().endswith(value.lower())


def is_account(value: str) -> bool:
    return value.strip("0") == ""


def is_token(data: bytes) -> bool:
    return data == TOKEN_BYTES or data in (bytes(32), b"\xff" * 32)


def check_text(ctx: Context, text: str) -> Iterator[Finding]:
    """Text: a string value, or bytes that turned out to be text (an HTTP request, a cloud frame)."""
    for match in _CLOUD.finditer(text.encode("latin-1", "replace")):
        receiver, account, panel = _HEADER.fullmatch(match.group(1)).groups()
        ctx.counts["cloud frame header"] += 1
        if panel is not None and not is_panel_id(panel.decode("latin-1"), masked=True):
            yield Finding(ctx.where(), "a cloud frame with a panel id that is not the fixture id")
        if account is not None and not is_account(account.decode("latin-1")):
            yield Finding(ctx.where(), "a cloud frame with an account that is not zeros")
        if receiver is not None and not re.fullmatch(rb"[0-9]{0,2}", receiver):
            yield Finding(ctx.where(), "a cloud frame with a receiver number")
    for match in _TOKEN.finditer(text):
        ctx.counts["token"] += 1
        try:
            ok = is_token(base64.b64decode(match.group(1), validate=True))
        except ValueError:
            ok = False
        if not ok:
            yield Finding(ctx.where(), "a keep-alive token that is not the fixture token")
    for match in _ASSIGNED.finditer(text):
        name, value = match.group(1).lower().replace(" ", "_"), match.group(2)
        if name == "token" or not value or value.startswith(("!", "<", "$", "(", "`", "*", "text", "none")):
            continue
        ctx.counts[f"{name} in text"] += 1
        ok = is_account(value) if name == "account" else is_panel_id(value)
        if not ok:
            yield Finding(ctx.where(), f"text that gives a {name.replace('_', ' ')} which is not the fixture value")
    for match in _ADDRESS.finditer(text):
        ctx.counts["hardware address"] += 1
        if match.group(1).lower().replace("-", ":") not in HARDWARE_ADDRESSES:
            yield Finding(ctx.where(), "a hardware address that is not on the list of made-up ones")
    for match in _URL.finditer(text):
        ctx.counts["host in a URL"] += 1
        if match.group(1).lower() not in LOOPBACK_HOSTS:
            yield Finding(ctx.where(), "a URL whose host is not the loopback address")


_PRINTABLE = bytes(range(32, 127)) + b"\r\n\t"


def check_bytes(ctx: Context, blob: bytes) -> Iterator[Finding]:
    yield from check_frames(ctx, blob)
    if b'"' in blob or b": " in blob or b"=" in blob:
        text = blob.decode("latin-1")
        if len(blob.translate(None, _PRINTABLE)) * 4 <= len(blob):  # mostly text: an HTTP request, a cloud frame
            yield from check_text(ctx, text)
        else:
            yield from (f for f in check_text(ctx, text) if "cloud frame" in f.what)


# ---------------------------------------------------------------------------------------------
# fields that are sensitive by their name

_HEX = re.compile(r"(?:[0-9a-f]{2})+")
_LOOKS_SENSITIVE = re.compile(r"code|pin(?![a-z])|passw|secret|token|(?<![a-z])key(?!s)|account|serial|panel_?id|ident|(?<![a-z])mac(?![a-z])|ssid|host|phone|user(?!s)|enrol_id", re.I)
# Names that match the pattern above and hold nothing sensitive, with what they are.
PLAIN_FIELDS = {
    "download_code_given": "a flag of the scenario header", "x_download_request": "a flag", "x_download_type": "a flag",
    "x_no_host_ack": "a flag", "hash_seed": "the seed of Python's hashing",
    "host_us": "a time on the host's clock, in microseconds",
}


def _one_of(values, what: str):
    def rule(ctx: Context, value) -> Iterator[Finding]:
        if str(value).lower() not in {str(v).lower() for v in values}:
            yield Finding(ctx.where(), f"{what} is not a fixture value")
    return rule


def _panel_id(ctx: Context, value) -> Iterator[Finding]:
    if not is_panel_id(str(value)):
        yield Finding(ctx.where(), "a panel id that is not the fixture id")


def _account(ctx: Context, value) -> Iterator[Finding]:
    if not is_account(str(value)):
        yield Finding(ctx.where(), "an account that is not zeros")


def _download_code(ctx: Context, value) -> Iterator[Finding]:
    # The whole code, the start of it, or it with zeros behind: the wrong lengths that the builders must refuse.
    text = str(value).lower()
    if not (DOWNLOAD_CODE.startswith(text) or (text.startswith(DOWNLOAD_CODE) and text[4:].strip("0") == "")):
        yield Finding(ctx.where(), "a download code that is not the fixture code")


def _aes_key(ctx: Context, value) -> Iterator[Finding]:
    text = str(value).lower()
    counting = bool(_HEX.fullmatch(text)) and bytes.fromhex(text) == bytes(range(len(text) // 2))
    if text not in AES_KEYS and not counting and not is_filler(text):
        yield Finding(ctx.where(), "an encryption key that is not a fixture key")


def _token(ctx: Context, value) -> Iterator[Finding]:
    text = str(value)
    if not (_HEX.fullmatch(text) and is_token(bytes.fromhex(text))):
        yield Finding(ctx.where(), "token bytes that are not the fixture token")


def _host(ctx: Context, value) -> Iterator[Finding]:
    if str(value).lower() not in LOOPBACK_HOSTS:
        yield Finding(ctx.where(), "a host that is not the loopback address")


def _device_id(ctx: Context, value) -> Iterator[Finding]:
    if str(value) not in DEVICE_IDS:
        yield Finding(ctx.where(), "an enrolment id that is not on the list of made-up ones")


def _device_part(ctx: Context, value) -> Iterator[Finding]:
    # One half of an enrolment id, or a malformed half that the builder must refuse. Seven characters at most.
    text = str(value)
    if len(text) > 4 or not any(text in (i.split("-")[0], i.split("-")[1]) for i in DEVICE_IDS) and not re.fullmatch(r"[0-9 aO]{2,4}", text):
        yield Finding(ctx.where(), "part of an enrolment id that is not on the list of made-up ones")


def _receiver(ctx: Context, value) -> Iterator[Finding]:
    if not re.fullmatch(r"[0-9]{0,2}", str(value)):
        yield Finding(ctx.where(), "a receiver number")


def _dummy(ctx: Context, value) -> Iterator[Finding]:
    text = str(value)
    try:
        decoded = base64.b64decode(text, validate=True).decode("ascii", "replace")
    except ValueError:
        decoded = ""
    if not any(word in text.lower() or word in decoded.lower() for word in DUMMY_WORDS):
        yield Finding(ctx.where(), "a credential that does not say it is a dummy")


_KIND = re.compile(r"[a-z][a-z_]{0,23}")


def _trace_kind(ctx: Context, value) -> Iterator[Finding]:
    """``k`` on a trace line is the kind of the line (trace-format.md section 4), a short word."""
    if not _KIND.fullmatch(str(value)) or _HEX.fullmatch(str(value)):
        yield Finding(ctx.where(), "a trace line kind that is not a word")


def _name(ctx: Context, value) -> Iterator[Finding]:
    """The name of a state key or a setting: a word, never a value."""
    if not re.fullmatch(r"[A-Za-z][A-Za-z0-9_.]{0,47}", str(value)) or _HEX.fullmatch(str(value).lower()):
        yield Finding(ctx.where(), "a name that is not a word")


FIELD_RULES = {
    "panel_id": _panel_id, "x_panel_id": _panel_id, "serial": _panel_id, "ident": _panel_id,
    "account": _account, "x_account": _account,
    "dc": _download_code, "download_code": _one_of([DOWNLOAD_CODE], "a download code"), "user_code": _one_of([USER_CODE], "a user code"),
    "k": _aes_key, "x_key": _aes_key, "encryption_key": _aes_key, "rand": _token,
    "x_host": _host, "host": _host, "x_enrol_id": _device_id, "receiver": _receiver,
    "token": _dummy, "key": _dummy, "password": _dummy, "ssid": _dummy, "ap_password": _dummy,
}
# In these files the same names mean something else.
FIELD_RULES_BY_FILE = {
    "tests/vectors/frm_enrol.jsonl": {"prefix": _device_part, "id4": _device_part},
    "tests/vectors/eng_describe.jsonl": {"x_prefix": _device_part},
    "tests/vectors/eng_plan.jsonl": {"keys": None},  # names of settings
    "tests/vectors/SCRUB-REPORT.jsonl": {"class": None, "rule": None},
}
# The same, for every file that matches a pattern.
FIELD_RULES_BY_PATTERN = (
    ("tests/scenarios/parity/*.jsonl", {"key": _name}),
)


def is_filler(hexed: str) -> bool:
    """True for the output of the exporter's filler generator (tools/exporter/fixture.py, pattern()).

    Filler stands where a test needs bytes of a given length and no meaning. It is recognised by
    running the generator again, so that a field of filler is not taken for a key.
    """
    if not _HEX.fullmatch(hexed) or len(hexed) < 8:
        return False
    data = bytes.fromhex(hexed)
    for seed in range(256):
        state = (seed * 2654435761 + 0x9E3779B9) & 0xFFFFFFFF
        for want in data:
            state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
            if (state >> 16) & 0xFF != want:
                break
        else:
            return True
    return False


def check_field(ctx: Context, key: str, value) -> Iterator[Finding]:
    """One key of one fixture line: its own rule if its name has one, then what the value holds."""
    by_file = dict(FIELD_RULES_BY_FILE.get(ctx.path, {}))
    for pattern, rules in FIELD_RULES_BY_PATTERN:
        if fnmatch.fnmatchcase(ctx.path, pattern):
            by_file.update(rules)
    if key == "k" and ctx.trace_line:
        rule = _trace_kind
    elif key in by_file:
        rule = by_file[key]
    elif key in FIELD_RULES:
        rule = FIELD_RULES[key]
    elif _LOOKS_SENSITIVE.search(key) and key not in PLAIN_FIELDS and not isinstance(value, bool):
        yield Finding(ctx.where(), f"the field {key} has a name that says it is sensitive, and no rule covers it")
        return
    else:
        rule = None
    if rule is not None and value != "" and not isinstance(value, bool):
        ctx.counts[f"field {key}"] += 1
        yield from rule(ctx, value)
    if not isinstance(value, str) or not value:
        return
    parts = [part for part in value.split(",") if part and part != "R"]
    if parts and all(_HEX.fullmatch(part) for part in parts):
        blobs = [bytes.fromhex(part) for part in parts]
        if len(blobs) > 1:
            blobs.append(b"".join(blobs))  # the chunks of one stream, put together again
        for blob in blobs:
            yield from check_bytes(ctx, blob)
    else:
        yield from check_text(ctx, value)


# ---------------------------------------------------------------------------------------------
# files


def check_jsonl(ctx: Context, text: str) -> Iterator[Finding]:
    for number, line in enumerate(text.splitlines(), 1):
        ctx.line = number
        if not line.strip():
            continue
        try:
            row = json.loads(line)
        except ValueError:
            yield Finding(ctx.where(), "a line that is not JSON")
            continue
        if not isinstance(row, dict):
            yield Finding(ctx.where(), "a line that is not a flat object")
            continue
        if number == 1 and (row.get("private") is True or row.get("kind") == "bench_trace") and row.get("synthetic") is not True:
            yield Finding(ctx.where(), "a header that says the file is private or is a bench trace: such a file is never committed")
        ctx.direction = row.get("dir", "") if row.get("ch") == "panel" else ""
        ctx.trace_line = "ch" in row and "t_ms" in row
        for key, value in row.items():
            if isinstance(value, (dict, list)):
                yield Finding(ctx.where(), f"the field {key} is nested: a fixture line is flat")
                continue
            yield from check_field(ctx, key, value)


_YAML_LINE = re.compile(r"^\s*(?:-\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(.*?)\s*$")
YAML_RULES = {"user_code": FIELD_RULES["user_code"], "download_code": FIELD_RULES["download_code"], "panel_id": _one_of([PANEL_ID], "a panel id"),
              "account": _account, "encryption_key": _aes_key, "token": _dummy, "key": _dummy, "password": _dummy, "ssid": _dummy,
              "ap_password": _dummy, "setup_code": _dummy, "host": _host}
_YAML_CONTAINERS = {"key": ("api", "encryption", "ota"), "password": ("wifi", "ota", "ap", "api", "esphome", "web_server", "auth"), "host": ("cloud", "visonic"),
                    "token": ("endpoint", "captures")}


def check_yaml(ctx: Context, text: str, first_line: int = 1) -> Iterator[Finding]:
    """YAML read line by line: enough for ``key: value``, which is where a credential sits."""
    for number, line in enumerate(text.splitlines(), first_line):
        ctx.line = number
        match = _YAML_LINE.match(line)
        if not match:
            continue
        key, value = match.group(1), match.group(2)
        value = re.sub(r"\s+#.*$", "", value).strip()
        if key not in YAML_RULES and re.search(r"code", key, re.I) and re.fullmatch(r"[\"']?[0-9A-Fa-f]{4}[\"']?", value):
            # A code under another name: a substitution, or an option this file does not know yet.
            ctx.counts["yaml code under another name"] += 1
            if not ctx.yaml_free and value.strip("\"'").lower() not in (USER_CODE, DOWNLOAD_CODE):
                yield Finding(ctx.where(), f"the key {key} holds a code that is not a fixture code")
            continue
        if key not in YAML_RULES and _LOOKS_SENSITIVE.search(key) and value and not value.startswith(("!", "#", "&", "*", "|", ">")):
            if key not in ("user_code_slot", "host_key", "keys", "pin", "pins", "tx_pin", "rx_pin", "users", "number", "id") and not re.fullmatch(r"(allow|use|has|is)_.*|.*_(pin|pins|id|ids|timeout|enabled|slot)", key):
                yield Finding(ctx.where(), f"the key {key} has a name that says it is sensitive, and no rule covers it")
            continue
        if key not in YAML_RULES or not value or value.startswith(("!secret", "!remove", "!include", "!lambda", "#")):
            continue
        ctx.counts[f"yaml {key}"] += 1
        if ctx.yaml_free:
            continue  # a file that exists to hold one wrong value: counted, and listed in EXCEPTIONS
        if key == "host" and not re.fullmatch(r"[\"']?[A-Za-z0-9.\[\]:-]+[\"']?", value):
            continue  # prose after "host:", not a value
        if key == "key" and _SETTING_ADDRESS.fullmatch(value.strip("\"'")):
            continue  # the address of a zone setting (set_setting, get_setting), not a credential
        yield from YAML_RULES[key](ctx, value.strip("\"'"))


# What set_setting and get_setting take as their key: zone:<n>:<alias> (docs/sensor-settings.md).
_SETTING_ADDRESS = re.compile(r"zone:[0-9]{1,2}:[a-z][a-z0-9_]{0,47}")

_FENCE = re.compile(r"^```(?:yaml|yml)\s*\n(.*?)^```", re.S | re.M)


def check_markdown(ctx: Context, text: str) -> Iterator[Finding]:
    for match in _FENCE.finditer(text):
        yield from check_yaml(ctx, match.group(1), text.count("\n", 0, match.start(1)) + 1)


def fixture_files() -> list[str]:
    """Every fixture, as paths from the repo root: tracked files and new ones that are not ignored."""
    try:
        listed = subprocess.run(["git", "--no-optional-locks", "ls-files", "-co", "--exclude-standard", "-z", "--", "tests", "docs"],
                                cwd=REPO, capture_output=True, check=True).stdout.decode("utf-8", "surrogateescape").split("\0")
    except (OSError, subprocess.CalledProcessError):
        listed = [str(p.relative_to(REPO)) for top in ("tests", "docs") for p in (REPO / top).rglob("*") if p.is_file()]
    skip = ("/.esphome/", "/build/", "/build-", "/__pycache__/")
    # A tracked file that is deleted in the working tree is not looked at: its removal is what will be committed.
    return sorted(name for name in listed if name and name.endswith((".jsonl", ".yaml", ".yml", ".md")) and not any(part in "/" + name for part in skip)
                  and (REPO / name).is_file())


def check_file(name: str, counts: Counter) -> list[Finding]:
    """One file, named from the repo root, or by any absolute path (then only the rules for every file apply)."""
    ctx = Context(name, counts)
    try:
        text = (REPO / name).read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as err:
        return [Finding(name, f"cannot be read ({type(err).__name__})")]
    if name.endswith(".jsonl"):
        counts["fixture files"] += 1
        found = check_jsonl(ctx, text)
    elif name.endswith((".yaml", ".yml")):
        counts["yaml files"] += 1
        found = check_yaml(ctx, text)
    else:
        found = check_markdown(ctx, text)
    return list(found)


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    verbose = "-v" in args
    names = [a for a in args if a != "-v"] or fixture_files()
    counts: Counter = Counter()
    findings: list[Finding] = []
    for name in names:
        path = Path(name).resolve()
        findings.extend(check_file(str(path.relative_to(REPO)) if path.is_relative_to(REPO) else str(path), counts))
    if verbose:
        for kind, n in sorted(counts.items()):
            print(f"  {n:7d}  {kind}")
    shown: Counter = Counter()
    for finding in findings:
        shown[(finding.where.rsplit(":", 1)[0], finding.what)] += 1
    for (path, what), n in sorted(shown.items()):
        first = next(f.where for f in findings if f.where.rsplit(":", 1)[0] == path and f.what == what)
        print(f"fixture_check: {first}: {what}" + (f" ({n} lines in this file)" if n > 1 else ""), file=sys.stderr)
    checked = sum(n for kind, n in counts.items() if not kind.endswith("files"))
    if findings:
        print(f"fixture_check: FAILED. {len(findings)} fields in {len({f.where.rsplit(':', 1)[0] for f in findings})} files hold something that is not a fixture value.", file=sys.stderr)
        return 1
    print(f"fixture_check: {len(names)} files, {checked} sensitive fields read, every one holds a fixture value")
    return 0


if __name__ == "__main__":
    sys.exit(main())

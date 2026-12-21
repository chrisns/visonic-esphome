#!/usr/bin/env python3
"""Fail if anything that must stay private is about to be committed.

The values to look for live OUTSIDE this repo, one per line, in
~/.config/visonic-esphome/denylist (the real panel id, the module's hardware address, and anything
else that names the installation). VISONIC_DENYLIST selects another file. The guard refuses to run,
with exit status 2, when that file cannot be read or holds no usable line, and when it is missing
while VISONIC_DENYLIST or VISONIC_REQUIRE_DENYLIST is set. With neither set and no file at the
default path (a contributor's clone, CI), it warns and runs only the file-name checks. A usable
line is at least four characters long. Lines that start with # are comments.

    tools/leak_check.py                    what is staged: the content git will commit, read from the index
    tools/leak_check.py --all              every tracked file and every untracked file that is not ignored
    tools/leak_check.py --commit-msg FILE  a commit message (the commit-msg hook passes the file)
    tools/leak_check.py --print-hook NAME  print a hook script: pre-commit, commit-msg, and the two
                                           chain scripts global-pre-commit and global-commit-msg

Exit status: 0 clean, 1 something was found, 2 the check could not be made. Every run also looks
at the names of all branches and tags.

What is looked at, for each file: its name, its content, and, to four levels deep, what is inside
it when it is gzip, bzip2, xz, zip (a wheel is a zip) or tar, with the names of the members. A
symbolic link is read as the text of its target. A container that cannot be opened, is nested
deeper, or unpacks to more than the limits below fails the check: the guard does not vouch for
what it could not read.

The forms each value is searched in:

    as written, in any letter case
    its characters as hex pairs, as decimal numbers, and in base64 (three alignments)
    when the value is itself an even number of hex digits (an id, a hardware address):
        the byte pairs in either order, bare or with the usual separators and prefixes
        (space, comma, colon, semicolon, dash, underscore, full stop, 0x, backslash-x, percent)
        the bytes as a list of decimal numbers, in either order
        the bytes as one decimal integer, in either byte order
        the raw bytes in either order, and base64 of them

and the views of the content each form is searched in:

    as it is
    with NUL bytes removed (UTF-16 and UTF-32 text)
    with escapes decoded (backslash-x, backslash-u, octal, percent, numeric character references)
    with line breaks removed between hex digits (a wrapped hex string, a split inside a pair)
    the hex columns of a hex dump joined across lines (xxd, hexdump -C, od: up to 16 bytes a line)
    base64 runs decoded

Limits that keep false alarms down. tools/tests_leak/measure.py measures the rate that is left.

    Raw byte forms are searched only in content that is not plain text, in runs of escapes and in
    decoded base64. In plain text three raw bytes are three ordinary characters.
    Inside a bare run of 32 or more hex digits a value counts only at a whole-byte position,
    counted from the start of the run. In a shorter run it counts anywhere.
    The decimal integer form is used only for a value of 100000 or more.
    Base64 of three raw bytes is four characters: it counts only when it stands alone, or inside a
    run of 24 or more base64 characters that mixes upper case, lower case and digits (decoded).

Some names are never committed whatever they hold: see NEVER_COMMITTED below.

Output names the file, the denylist LINE NUMBER and the form. It never shows the value.

Hooks. This machine sets core.hooksPath to a global directory, so git runs no hook from this
repo's own hooks directory unless a script in the global directory passes the call on. The four
scripts are printed by --print-hook. Install, from the repo:

    tools/leak_check.py --print-hook pre-commit > "$(git rev-parse --git-common-dir)/hooks/pre-commit"
    tools/leak_check.py --print-hook commit-msg > "$(git rev-parse --git-common-dir)/hooks/commit-msg"
    chmod +x "$(git rev-parse --git-common-dir)"/hooks/pre-commit "$(git rev-parse --git-common-dir)"/hooks/commit-msg

and in the global hooks directory: commit-msg is the text of --print-hook global-commit-msg, and the
lines that call the repo hook in pre-commit become the text of --print-hook global-pre-commit. The
scripts find the repo's hooks through `git rev-parse --git-common-dir`, so they also run in a linked
worktree, where `.git` is a file and a test for `.git/hooks/pre-commit` is always false.
"""
from __future__ import annotations

import base64
import bz2
import fnmatch
import io
import lzma
import os
import re
import subprocess
import sys
import tarfile
import zipfile
import zlib
from pathlib import Path
from typing import Callable, Iterator, NamedTuple

DEFAULT_DENYLIST = Path.home() / ".config/visonic-esphome/denylist"
DENYLIST = Path(os.environ.get("VISONIC_DENYLIST") or DEFAULT_DENYLIST)  # for callers that read it at import
MIN_VALUE = 4  # a shorter denylist line would match by chance everywhere
MIN_RAW = 3  # raw byte forms shorter than this would match by chance too often
MIN_INTEGER = 100000  # below this a decimal integer is too common a number
LONG_HEX_RUN = 32  # hex digits: from here on a bare run is a dump of bytes
MAX_DEPTH = 4  # containers inside containers
MAX_MEMBER = 128 * 1024 * 1024  # bytes one member may unpack to
MAX_TOTAL = 512 * 1024 * 1024  # bytes one file may unpack to in all
MAX_MEMBERS = 50000
BASE64_RUN = 24

# File names that carry secrets or captures by their nature. Matched on the last path component,
# in any letter case.
NEVER_COMMITTED = ("secrets.yaml", "secrets.yml", ".env", ".env.*", ".token", "denylist", "*.vtap", "*.pcap", "*.pcapng",
                   "*.pem", "*.key", "*.crt", "*.cer", "*.der", "*.p12", "*.pfx", "*.jks", "*.log")
NEVER_COMMITTED_EXCEPT: frozenset[str] = frozenset()

HOOKS = {
    "pre-commit": '#!/bin/bash\nexec "$(git rev-parse --show-toplevel)/tools/leak_check.sh"\n',
    "commit-msg": '#!/bin/bash\nexec "$(git rev-parse --show-toplevel)/tools/leak_check.sh" --commit-msg "$1"\n',
    "global-pre-commit": ('hook="$(git rev-parse --git-common-dir 2>/dev/null)/hooks/pre-commit"\n'
                          'if [[ -x "$hook" ]] && ! "$hook" "$@"; then echo "Local pre-commit hook failed"; exit 1; fi\n'),
    "global-commit-msg": ('#!/bin/bash\nhook="$(git rev-parse --git-common-dir 2>/dev/null)/hooks/commit-msg"\n'
                          'if [[ -x "$hook" ]]; then exec "$hook" "$@"; fi\n'),
}


class Refuse(Exception):
    """The guard cannot do its work. Exit status 2: never a pass."""


# ---------------------------------------------------------------------------------------------
# the denylist


def denylist_path() -> Path:
    return Path(os.environ.get("VISONIC_DENYLIST") or DEFAULT_DENYLIST)


def load_denylist(path: Path | None = None) -> list[tuple[int, str]]:
    """(line number, value) for each usable line. Raises Refuse when there is nothing to search for."""
    path = denylist_path() if path is None else Path(path)
    if not path.is_file():
        raise Refuse(f"denylist {path} is missing")
    try:
        text = path.read_bytes().decode("utf-8")
    except (OSError, UnicodeDecodeError) as err:
        raise Refuse(f"denylist {path} cannot be read ({type(err).__name__})") from None
    entries = []
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if len(line) < MIN_VALUE:
            raise Refuse(f"denylist line {number} is shorter than {MIN_VALUE} characters and cannot be used")
        entries.append((number, line))
    if not entries:
        raise Refuse(f"denylist {path} has no usable line")
    return entries


# ---------------------------------------------------------------------------------------------
# forms

_DIGITS = b"0123456789"
_HEX_DIGITS = b"0123456789abcdef"
_B64_CHARS = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
PAIR_SEP = rb"[\s,:;_.\-]{0,3}(?:0x|\\{1,2}x|%)?"  # between byte pairs: punctuation, then an optional prefix
NUM_SEP = rb"[\s,;:_.\-]{1,3}0{0,2}"  # between decimal numbers, which may be padded with zeros


class Form(NamedTuple):
    name: str
    needle: bytes | None  # a plain substring, or
    pattern: re.Pattern | None  # a pattern
    lowered: bool  # search the lower-cased view
    binary: bool = False  # a raw byte form: only where the content is not plain text
    check: Callable[[bytes, int, int], bool] | None = None  # a second look at the place of one match


class Rule(NamedTuple):
    line: int
    forms: tuple[Form, ...]


def _whole_byte(digits: int) -> Callable[[bytes, int, int], bool]:
    """In a long bare run of hex digits, accept a bare match only at a whole-byte position."""

    def check(hay: bytes, start: int, end: int) -> bool:
        if end - start != digits:  # separators inside the match: it is a list of pairs already
            return True
        first, floor = start, max(0, start - 65536)
        while first > floor and hay[first - 1] in _HEX_DIGITS:
            first -= 1
        if first == floor and first > 0:
            return True  # too long to tell: count it
        last, size = end, len(hay)
        while last < size and last - first < LONG_HEX_RUN and hay[last] in _HEX_DIGITS:
            last += 1
        return last - first < LONG_HEX_RUN or (start - first) % 2 == 0

    return check


def _number_start(point_ends: bool) -> Callable[[bytes, int, int], bool]:
    """A decimal number must not be the tail of a longer one. Leading zeros are skipped."""
    stop = _DIGITS + (b"." if point_ends else b"")

    def check(hay: bytes, start: int, _end: int) -> bool:
        while start > 0 and hay[start - 1] == 0x30:
            start -= 1
        return start == 0 or hay[start - 1] not in stop

    return check


def _alone(hay: bytes, start: int, end: int) -> bool:
    return (start == 0 or hay[start - 1] not in _B64_CHARS) and (end == len(hay) or hay[end] not in _B64_CHARS)


def _b64_cores(data: bytes, floor: int = 6) -> list[bytes]:
    """For each of the three alignments, the base64 characters that depend on ``data`` alone."""
    out = []
    for lead in range(3):
        enc = base64.b64encode(b"\x00" * lead + data + b"\x00" * 2)
        part = enc[(lead * 8 + 5) // 6 : ((lead + len(data)) * 8) // 6]
        if len(part) >= floor:
            out.append(part)
            safe = part.replace(b"+", b"-").replace(b"/", b"_")
            if safe != part:
                out.append(safe)
    return out


def _pairs(hexed: str) -> re.Pattern:
    return re.compile(PAIR_SEP.join(re.escape(hexed[i : i + 2].encode()) for i in range(0, len(hexed), 2)))


def _numbers(data: bytes) -> re.Pattern:
    return re.compile(NUM_SEP.join(str(b).encode() for b in data) + rb"(?![0-9])")


def forms(value: str, strict: bool = False) -> tuple[Form, ...]:
    """Every encoding of one denylist value.

    ``strict`` drops the limits that keep false alarms down: raw bytes are searched in any
    content, a bare hex match counts at any position, and base64 of three bytes counts anywhere.
    The scrubber's proof uses it: its output is small, and a false alarm there only costs a run.
    """
    out: list[Form] = []
    text = value.encode()
    compact = re.sub(r"[\s:.\-]", "", value)
    is_hex = bool(compact) and len(compact) % 2 == 0 and re.fullmatch(r"[0-9A-Fa-f]+", compact) is not None
    bare_hex = is_hex and compact == value
    out.append(Form("as written", text.lower(), None, True, check=_whole_byte(len(text)) if bare_hex else None))
    for cased in dict.fromkeys([text, text.upper(), text.lower()]):
        out.append(Form("its characters as hex", None, _pairs(cased.hex()), True, check=_whole_byte(2 * len(cased))))
        out.append(Form("its characters as decimal numbers", None, _numbers(cased), True, check=_number_start(False)))
        for core in _b64_cores(cased):
            out.append(Form("base64 of the text", core, None, False))
    if is_hex:
        raw = bytes.fromhex(compact)
        orders = [("", raw)] + ([(" reversed", raw[::-1])] if raw[::-1] != raw else [])
        for tail, data in orders:
            out.append(Form("hex pairs" + tail, None, _pairs(data.hex()), True, check=_whole_byte(2 * len(data))))
        if len(raw) >= MIN_RAW:
            for tail, data in orders:
                out.append(Form("raw bytes" + tail, data, None, False, binary=True))
                out.append(Form("decimal byte list" + tail, None, _numbers(data), True, check=_number_start(False)))
                for core in _b64_cores(data):
                    out.append(Form("base64 of the bytes" + tail, core, None, False))
                alone = base64.b64encode(data).rstrip(b"=")
                for spelt in dict.fromkeys([alone, alone.replace(b"+", b"-").replace(b"/", b"_")]):
                    out.append(Form("base64 of the bytes" + tail + ", standing alone", spelt, None, False, check=_alone))
            for order, name in (("big", "one decimal integer"), ("little", "one decimal integer, low byte first")):
                number = int.from_bytes(raw, order)
                if number >= MIN_INTEGER:
                    out.append(Form(name, None, re.compile(str(number).encode() + rb"(?![0-9])"), True, check=_number_start(True)))
    seen, unique = set(), []
    for form in out:
        if strict:
            keep_check = form.check is not None and form.check.__qualname__.startswith("_number_start")
            form = form._replace(binary=False, check=form.check if keep_check else None)
        key = (form.name, form.needle, form.pattern.pattern if form.pattern else None)
        if key not in seen:
            seen.add(key)
            unique.append(form)
    return tuple(unique)


def denylist_optional() -> bool:
    """True when a missing denylist may be skipped: the default path is in use (VISONIC_DENYLIST is
    not set) and VISONIC_REQUIRE_DENYLIST is not set. A contributor or CI without a denylist still
    gets every other check. A file that exists but cannot be read or holds no usable line refuses."""
    return not os.environ.get("VISONIC_DENYLIST") and not os.environ.get("VISONIC_REQUIRE_DENYLIST")


def load_rules(path: Path | None = None, strict: bool = False) -> list[Rule]:
    if path is None and denylist_optional() and not denylist_path().exists():
        print(f"leak_check: warning: no denylist at {denylist_path()}; only the file-name checks run "
              "(set VISONIC_REQUIRE_DENYLIST=1 to refuse instead)", file=sys.stderr)
        return []
    return [Rule(number, forms(value, strict)) for number, value in load_denylist(path)]


# ---------------------------------------------------------------------------------------------
# views of one piece of content

_ESCAPE = rb"(?:\\{1,2}x([0-9a-fA-F]{2})|\\{1,2}u00([0-9a-fA-F]{2})|\\{1,2}([0-3][0-7]{2})|%([0-9a-fA-F]{2})|&#x([0-9a-fA-F]{1,2});|&#([0-9]{1,3});)"
_ESCAPE_ONE = re.compile(_ESCAPE)
_ESCAPE_RUN = re.compile(rb"(?:" + _ESCAPE + rb"){2,}")
_WRAP_HINT = re.compile(rb"\n[ \t]*(?=[0-9a-fA-F])")  # cheap to search for: it starts with a fixed byte
_WRAP = re.compile(rb"([0-9a-fA-F])[ \t]*\r?\n[ \t]*(?=[0-9a-fA-F])")
_DUMP_LINE = re.compile(rb"^[ \t]*(?:0x)?[0-9a-fA-F]{4,16}:?[ \t]+((?:[0-9a-fA-F]{4}[ \t]){1,7}[0-9a-fA-F]{2,4}|(?:[0-9a-fA-F]{2}[ \t]{1,2}){1,15}[0-9a-fA-F]{2})(?=[ \t]|\r?$)", re.M)
_B64_RUN = re.compile(rb"[A-Za-z0-9+/_\-]{%d,}(?:\r?\n[A-Za-z0-9+/_\-]+)*" % BASE64_RUN)
_B64_MIXED = re.compile(rb"(?=[^a-z]*[a-z])(?=[^A-Z]*[A-Z])[^0-9+/]*[0-9+/]")
_TEXT_BYTES = bytes(range(32, 127)) + b"\t\n\r\f\x1b"


def is_plain_text(data: bytes) -> bool:
    """True for ASCII or UTF-8 text with no control characters. Raw byte forms are not searched in it."""
    if not data.translate(None, _TEXT_BYTES):
        return True
    if b"\x00" in data:
        return False
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return not any(ord(ch) < 32 and ch not in "\t\n\r\f\x1b" for ch in set(text))


def _unescape(match: re.Match) -> bytes:
    hexed = match.group(1) or match.group(2) or match.group(4) or match.group(5)
    if hexed is not None:
        return bytes([int(hexed, 16)])
    if match.group(3) is not None:
        return bytes([int(match.group(3), 8)])
    number = int(match.group(6))
    return bytes([number]) if number < 256 else match.group(0)


def _decoded_base64(data: bytes) -> Iterator[bytes]:
    for match in _B64_RUN.finditer(data):
        run = match.group(0).translate(None, b"\r\n")
        # A run of one letter case, or without a digit, is a name or a digest in hex: not base64.
        if not _B64_MIXED.match(run):
            continue
        run = run.replace(b"-", b"+").replace(b"_", b"/")
        run = run[:-1] if len(run) % 4 == 1 else run
        try:
            yield base64.b64decode(run + b"=" * (-len(run) % 4))
        except ValueError:
            continue


def views(data: bytes, text_only: bool = False) -> Iterator[tuple[str, bytes, bool]]:
    """(label, bytes, raw forms apply) for each way of reading ``data``.

    ``text_only`` is for a name and for the bytes of a compressed container: no raw byte forms.
    """
    yield "", data, not text_only and not is_plain_text(data)
    if b"\x00" in data:
        yield " (with NUL bytes removed)", data.replace(b"\x00", b""), False
    if (b"\\" in data or b"%" in data or b"&#" in data) and _ESCAPE_ONE.search(data):
        yield " (behind escapes)", _ESCAPE_ONE.sub(_unescape, data), False
        runs = b"\x00".join(_ESCAPE_ONE.sub(_unescape, run.group(0)) for run in _ESCAPE_RUN.finditer(data))
        if runs:
            yield " (behind escapes)", runs, True
    if _WRAP_HINT.search(data) and _WRAP.search(data):
        yield " (across a line break)", _WRAP.sub(rb"\1", data), False
    rows = _DUMP_LINE.findall(data)
    if len(rows) > 1:
        yield " (in a hex dump)", b"".join(rows).translate(None, b" \t"), False
    decoded = b"\x00".join(_decoded_base64(data))
    if decoded:
        yield " (inside base64)", decoded, True


def _found(form: Form, hay: bytes) -> bool:
    if form.check is None:
        return form.needle in hay if form.needle is not None else form.pattern.search(hay) is not None
    if form.needle is not None:
        at = hay.find(form.needle)
        while at >= 0:
            if form.check(hay, at, at + len(form.needle)):
                return True
            at = hay.find(form.needle, at + 1)
        return False
    return any(form.check(hay, match.start(), match.end()) for match in form.pattern.finditer(hay))


def scan_bytes(data: bytes, rules: list[Rule], text_only: bool = False) -> list[tuple[int, str]]:
    """(denylist line, form) for every form of every rule that ``data`` holds, in any view."""
    hits: list[tuple[int, str]] = []
    for label, view, binary_ok in views(data, text_only):
        lowered = None
        for rule in rules:
            for form in rule.forms:
                if form.binary and not binary_ok:
                    continue
                if form.lowered:
                    if lowered is None:
                        lowered = view.lower()
                    hay = lowered
                else:
                    hay = view
                if _found(form, hay) and (rule.line, form.name + label) not in hits:
                    hits.append((rule.line, form.name + label))
    return hits


# ---------------------------------------------------------------------------------------------
# containers


class Budget:
    def __init__(self) -> None:
        self.left = MAX_TOTAL
        self.members = 0

    def take(self, size: int) -> None:
        self.left -= size
        self.members += 1
        if self.left < 0 or self.members > MAX_MEMBERS:
            raise Refuse("it unpacks to more than the guard reads")


def _inflate(decompressor, data: bytes) -> bytes:
    out = decompressor.decompress(data, MAX_MEMBER + 1)
    if len(out) > MAX_MEMBER:
        raise Refuse("it unpacks to more than the guard reads")
    if not decompressor.eof:
        raise EOFError("cut short")
    return out


def _gzip(data: bytes) -> tuple[bytes, bytes]:
    """(file name stored in the header, content) of a gzip file, all of its members joined."""
    stored = b""
    if len(data) > 10 and data[3] & 0x08:
        at = 10
        if data[3] & 0x04 and len(data) >= 12:
            at += 2 + int.from_bytes(data[10:12], "little")
        end = data.find(b"\x00", at)
        stored = data[at:end] if end > at else b""
    out, rest = b"", data
    while rest[:2] == b"\x1f\x8b":
        unit = zlib.decompressobj(wbits=31)
        out += unit.decompress(rest, MAX_MEMBER + 1 - len(out))
        if len(out) > MAX_MEMBER:
            raise Refuse("it unpacks to more than the guard reads")
        if not unit.eof:
            raise EOFError("cut short")
        rest = unit.unused_data
    return stored, out


def _kind(data: bytes) -> str:
    if data[:2] == b"\x1f\x8b":
        return "gzip"
    if data[:3] == b"BZh":
        return "bzip2"
    if data[:6] == b"\xfd7zXZ\x00":
        return "xz"
    if b"PK\x05\x06" in data[-70000:] and zipfile.is_zipfile(io.BytesIO(data)):
        return "zip"
    if len(data) > 262 and data[257:262] == b"ustar":
        return "tar"
    return ""


def unpack(name: str, data: bytes, depth: int = 0, budget: Budget | None = None) -> Iterator[tuple[str, bytes, bool, bytes]]:
    """Yield (where, content, text forms only, a member name) for ``data`` and everything inside it.

    The bytes of a compressed container are searched in their text forms only: what they hold is
    searched after unpacking. Raises Refuse for what cannot be opened or is over a limit.
    """
    budget = Budget() if budget is None else budget
    kind = _kind(data)
    yield name, data, kind in ("gzip", "bzip2", "xz", "zip"), b""
    if not kind:
        return
    if depth >= MAX_DEPTH:
        raise Refuse(f"containers nested deeper than {MAX_DEPTH}")
    inner: list[tuple[str, bytes]] = []
    try:
        if kind == "gzip":
            stored, content = _gzip(data)
            if stored:
                yield f"{name} (the name stored in it)", b"", True, stored
            inner.append((f"{name} > (gzip)", content))
        elif kind == "bzip2":
            inner.append((f"{name} > (bzip2)", _inflate(bz2.BZ2Decompressor(), data)))
        elif kind == "xz":
            inner.append((f"{name} > (xz)", _inflate(lzma.LZMADecompressor(), data)))
        elif kind == "zip":
            with zipfile.ZipFile(io.BytesIO(data)) as archive:
                yield f"{name} (the archive comment)", archive.comment, False, b""
                for info in archive.infolist():
                    where = f"{name} > {info.filename}"
                    yield where + " (its comment)", info.comment + info.extra, False, info.filename.encode("utf-8", "surrogateescape")
                    if info.is_dir():
                        continue
                    if info.file_size > MAX_MEMBER:
                        raise Refuse("it unpacks to more than the guard reads")
                    with archive.open(info) as handle:
                        inner.append((where, handle.read(MAX_MEMBER + 1)))
        else:
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as archive:
                for info in archive:
                    where = f"{name} > {info.name}"
                    yield where + " (its link target)", info.linkname.encode("utf-8", "surrogateescape"), True, info.name.encode("utf-8", "surrogateescape")
                    if info.isfile():
                        if info.size > MAX_MEMBER:
                            raise Refuse("it unpacks to more than the guard reads")
                        inner.append((where, archive.extractfile(info).read()))
    except Refuse:
        raise
    except Exception as err:  # noqa: BLE001 - every library has its own error for a damaged file
        raise Refuse(f"it looks like {kind} and cannot be opened ({type(err).__name__})") from None
    for where, content in inner:
        if len(content) > MAX_MEMBER:
            raise Refuse("it unpacks to more than the guard reads")
        budget.take(len(content))
        yield from unpack(where, content, depth + 1, budget)


def scan_item(name: str, data: bytes, rules: list[Rule]) -> list[str]:
    """Messages for one file: its name, its content and what is inside it."""
    out = []
    for number, form in scan_bytes(name.encode("utf-8", "surrogateescape"), rules, text_only=True):
        out.append(f"denylist line {number} ({form}) in the NAME of: {name}")
    try:
        for where, content, text_only, member in unpack(name, data):
            for number, form in scan_bytes(member, rules, text_only=True) if member else ():
                out.append(f"denylist line {number} ({form}) in a NAME inside: {where}")
            for number, form in scan_bytes(content, rules, text_only):
                out.append(f"denylist line {number} ({form}) found in: {where}")
    except Refuse as err:
        out.append(f"cannot look inside {name}, so cannot pass it: {err}")
    return out


def never_committed(name: str) -> bool:
    if name in NEVER_COMMITTED_EXCEPT:
        return False
    last = name.rsplit("/", 1)[-1].lower()
    return any(fnmatch.fnmatchcase(last, pattern) for pattern in NEVER_COMMITTED)


# ---------------------------------------------------------------------------------------------
# what git is about to commit


def git(*args: str, stdin: bytes | None = None) -> bytes:
    done = subprocess.run(["git", *args], input=stdin, capture_output=True, check=False)
    if done.returncode:
        raise Refuse(f"git {args[0]} failed: {done.stderr.decode('utf-8', 'replace').strip()[:200]}")
    return done.stdout


def _names(raw: bytes) -> list[str]:
    return [n.decode("utf-8", "surrogateescape") for n in raw.split(b"\0") if n]


def staged_items() -> Iterator[tuple[str, bytes]]:
    """(path, content in the index) of every file that is staged to be added or changed.

    The content comes from the index, not from the working tree: a file can be staged with a value
    in it and then cleaned up on disk, and the commit still carries what was staged.
    """
    names = set(_names(git("diff", "--cached", "--name-only", "--diff-filter=ACMRT", "-z")))
    if not names:
        return
    wanted: list[tuple[str, str]] = []
    for entry in git("ls-files", "--stage", "-z").split(b"\0"):
        meta, _, path = entry.partition(b"\t")
        name = path.decode("utf-8", "surrogateescape")
        if name not in names:
            continue
        mode, sha, _stage = meta.decode().split()
        if mode == "160000":  # a submodule pointer has no content here
            yield name, b""
        else:
            wanted.append((name, sha))
    if not wanted:
        return
    blob = git("cat-file", "--batch", stdin="".join(sha + "\n" for _name, sha in wanted).encode())
    at = 0
    for name, sha in wanted:
        end = blob.find(b"\n", at)
        head = blob[at:end].split()
        if end < 0 or len(head) != 3 or head[0].decode() != sha:
            raise Refuse("git cat-file gave an answer the guard cannot read")
        size = int(head[2])
        yield name, blob[end + 1 : end + 1 + size]
        at = end + 1 + size + 1


def tree_items(top: Path, untracked: bool = True) -> Iterator[tuple[str, bytes]]:
    for name in _names(git("ls-files", "-co" if untracked else "-c", "--exclude-standard", "-z")):
        path = top / name
        try:
            if path.is_symlink():
                yield name, os.readlink(path).encode("utf-8", "surrogateescape")
            elif path.is_file():
                yield name, path.read_bytes()
            else:
                yield name, b""  # deleted on disk, or a directory that is a repository: the name still counts
        except OSError as err:
            raise Refuse(f"{name} cannot be read ({type(err).__name__})") from None


def ref_names() -> list[str]:
    names = git("for-each-ref", "--format=%(refname)").decode("utf-8", "surrogateescape").split("\n")
    head = subprocess.run(["git", "symbolic-ref", "-q", "HEAD"], capture_output=True, check=False).stdout
    return [n for n in dict.fromkeys([*names, head.decode("utf-8", "surrogateescape").strip()]) if n]


def check(mode: str, message_file: str | None = None) -> list[str]:
    """Run one mode. Returns the failure messages. Raises Refuse when the check cannot be made."""
    rules = load_rules()
    message = None
    if mode == "commit-msg":
        try:
            message = Path(message_file).read_bytes()
        except OSError as err:
            raise Refuse(f"the commit message file cannot be read ({type(err).__name__})") from None
    top = Path(git("rev-parse", "--show-toplevel").decode("utf-8", "surrogateescape").strip())
    os.chdir(top)
    problems: list[str] = []
    for ref in ref_names():
        for number, form in scan_bytes(ref.encode("utf-8", "surrogateescape"), rules, text_only=True):
            problems.append(f"denylist line {number} ({form}) in the NAME of the branch or tag: {ref}")
    if message is not None:
        for number, form in scan_bytes(message, rules):
            problems.append(f"denylist line {number} ({form}) found in: the commit message")
        return problems
    for name, data in tree_items(top) if mode == "all" else staged_items():
        if never_committed(name):
            problems.append(f"a file of a kind that is never committed (secrets, key, certificate, capture or log): {name}")
        problems.extend(scan_item(name, data, rules))
    return problems


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    mode, message_file = "staged", None
    if args[:1] == ["--print-hook"] and len(args) == 2 and args[1] in HOOKS:
        sys.stdout.write(HOOKS[args[1]])
        return 0
    if args == ["--all"]:
        mode = "all"
    elif args[:1] == ["--commit-msg"] and len(args) == 2:
        mode, message_file = "commit-msg", args[1]
    elif args:
        print("leak_check: usage: leak_check.py [--all | --commit-msg FILE | --print-hook NAME]", file=sys.stderr)
        return 2
    try:
        problems = check(mode, message_file)
    except Refuse as err:
        print(f"leak_check: {err}; refusing to pass", file=sys.stderr)
        return 2
    for line in problems:
        print(f"leak_check: {line}", file=sys.stderr)
    if problems:
        print("leak_check: FAILED. Remove or scrub what is named above before committing.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

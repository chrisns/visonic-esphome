#!/usr/bin/env python3
"""The public leak scan: generic patterns that must not be in a public tree.

tools/leak_check.py looks for the owner's own values, from a denylist that lives outside the
repo. This scan needs no private file, so it runs in CI and on any clone. It reads every file
git tracks, third_party/ included (a .gz file is read decompressed), and fails on:

    home     a home directory path (/Users/<name>/, /home/<name>/) or any httpdocs path
    lan      a private IPv4 address (10/8, 172.16/12, 192.168/16) other than the ones allowed
    mac      a MAC address shaped string (six hex pairs with : or -)
    panel    a 6 hex digit panel id after "panel_id" other than the fixture id 1A2B3C
    dash     an en dash or em dash in public prose (README, docs/*.md, site/, examples/, ...)
    licence  a licence named anywhere but LICENSE and third_party/: Apache, an SPDX tag or short
             id (MIT, GPL-3.0, ...), or the word licence/license. LICENSE alone says how the
             project and what it is derived from may be used

Exceptions, one per line, in tools/leak_public_allow.txt:

    <rule> <path glob>            exempts the files from one rule (`*` for every rule)
    <rule> <path glob> <value>    exempts that one value only, in those files: the way to let
                                  a test fixture through without exempting the whole file

A value exception that matches nothing in a full scan is itself a finding, so a fixture that
goes away takes its exception with it. Exit status: 0 clean, 1 something was found.

    tools/leak_public.py            scan the tracked tree
    tools/leak_public.py FILE...    scan these files only
"""

from __future__ import annotations

import fnmatch
import gzip
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
ALLOW_FILE = REPO / "tools" / "leak_public_allow.txt"

# Addresses that may appear: loopback is not private, and these are documentation examples.
ALLOWED_LAN = {"192.168.1.50", "192.168.1.100", "10.0.0.1"}
# QEMU's user network (slirp) always numbers the guest side 10.0.2.0/24: the emulator docs name
# those addresses, and they are the same on every machine.
QEMU_USERNET = re.compile(r"10\.0\.2\.\d{1,3}")
FIXTURE_PANEL_IDS = {"1A2B3C", "000000"}
PROSE = ("README.md", "docs/*.md", "site/*", "examples/*", "blueprints/*", "ha-package/*", "CONTRIBUTING.md", "SECURITY.md")

RULES = {
    "home": re.compile(r"/Users/(?!runner/)[A-Za-z][\w.-]*/|/home/(?!runner\b)[a-z][\w.-]*/|\bhttpdocs\b"),
    "lan": re.compile(r"(?<![\d.])(10\.\d{1,3}\.\d{1,3}\.\d{1,3}|172\.(1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3}|192\.168\.\d{1,3}\.\d{1,3})(?![\d.])"),
    "mac": re.compile(r"(?<![0-9A-Fa-f:-])([0-9A-Fa-f]{2}([:-])(?:[0-9A-Fa-f]{2}\2){4}[0-9A-Fa-f]{2})(?![0-9A-Fa-f:-])"),
    "panel": re.compile(r"panel_id\W{0,6}([0-9A-Fa-f]{6})\b"),
    "dash": re.compile("[\\u2013\\u2014]"),
    "licence": re.compile(
        r"(?i:\bapache\b|\bspdx\b|\blicen[cs](?:e[sd]?|ing)\b)"
        r"|\b(?:MIT|(?:A|L)?GPL-[23]\.\d(?:-only|-or-later)?|BSD-[0-4]-Clause|MPL-2\.0|CC0-1\.0|Unlicense|0BSD)\b"
    ),
}
# Where a licence may be named: the one licence file, and the pinned upstream copies.
LICENCE_FREE = ("LICENSE", "third_party/*", "components/visonic_home/monocypher*", "components/visonic_home/MONOCYPHER_LICENCE.md")


def tracked(root: Path = REPO) -> list[str]:
    out = subprocess.run(["git", "-C", str(root), "ls-files", "-z"], capture_output=True, check=True).stdout
    return [p for p in out.decode().split("\0") if p]


Allow = tuple[str, str, str]  # rule, path glob, value ("" for the whole file)


def allow_list(allow_file: Path = ALLOW_FILE) -> list[Allow]:
    rules = []
    if allow_file.is_file():
        for line in allow_file.read_text().splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                rule, glob, value = (line.split(None, 2) + ["", ""])[:3]
                rules.append((rule, glob, value.strip()))
    return rules


def read_text(path: Path) -> str | None:
    try:
        data = path.read_bytes()
        if path.suffix == ".gz":
            data = gzip.decompress(data)
        return data.decode("utf-8")
    except (UnicodeDecodeError, OSError, EOFError, gzip.BadGzipFile):
        return None  # binary files: leak_check.py reads those


def scan(paths: list[str], root: Path = REPO, allow_file: Path = ALLOW_FILE, full: bool = False) -> int:
    allows = allow_list(allow_file)
    used: set[Allow] = set()
    found = 0
    for path in paths:
        text = read_text(root / path)
        if text is None:
            continue
        for rule, pattern in RULES.items():
            if rule == "dash" and not any(fnmatch.fnmatch(path, g) for g in PROSE):
                continue
            if rule == "licence" and any(fnmatch.fnmatch(path, g) for g in LICENCE_FREE):
                continue
            mine = [a for a in allows if a[0] in (rule, "*") and fnmatch.fnmatch(path, a[1])]
            if any(not a[2] for a in mine):
                continue
            for number, line in enumerate(text.splitlines(), 1):
                for match in pattern.finditer(line):
                    value = match.group(1) if match.groups() else match.group(0)
                    if rule == "lan" and (value in ALLOWED_LAN or QEMU_USERNET.fullmatch(value)):
                        continue
                    if rule == "panel" and value.upper() in FIXTURE_PANEL_IDS:
                        continue
                    hit = [a for a in mine if a[2].lower() == value.lower()]
                    if hit:
                        used.update(hit)
                        continue
                    # The value itself is not printed: it may be the thing that must not spread.
                    print(f"{path}:{number}: {rule}")
                    found += 1
    if full:
        for allow in allows:
            if allow[2] and allow not in used:
                print(f"{allow_file.name}: unused allowance: {allow[0]} {allow[1]}")
                found += 1
    if found:
        print(f"leak-public: {found} finding(s). Fix them, or add `<rule> <glob> [<value>]` to {allow_file.name}", file=sys.stderr)
        return 1
    print(f"leak-public: {len(paths)} files clean")
    return 0


if __name__ == "__main__":
    sys.exit(scan(sys.argv[1:]) if sys.argv[1:] else scan(tracked(), full=True))

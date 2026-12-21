"""Decode vectors for the start-up download, made by pyvisonic 4.1.6 itself.

    eprom_vectors.py write     write tests/eprom/eprom_decode.jsonl
    eprom_vectors.py check     make them afresh and compare, byte for byte (exit 1 on a change)

Use tools/oracle/run.sh's interpreter (Python 3.14): `make eprom-vectors` does. The exporter
(tools/exporter) cannot make these: it builds from the integration's oracle tag, where the
pyvisonic sources are not (tools/exporter/triage.py, "master-dl").

Each vector is a memory image, given as the blocks pyvisonic's PowerMaster list reads
(EPROMManager.pm_block_download, from collate_eprom_blocks_to_download, py_eprom.py:364-399),
plus, when `delays` is true, one more read of 257-259 that the list does not make. pyvisonic
is fed the same blocks (save_eprom_settings, py_eprom.py:447) and asked:

  x_strings   the 31 zone strings: lookup_eprom(ZONE_STR_NAM) then lookup_eprom(ZONE_STR_EXT)
              (py_eprom.py:206-207, 615-622). Written as the firmware writes them: UTF-8, a
              control character as '?'. "" is none.
  x_labels    zone 1 to 6: get_panel_string_name(zn & 0x1F) (py_visonic_devices.py:206-212,
              233-237), zn from ZONENAME_MAS (py_eprom.py:216). "" is none.
  x_entry1, x_entry2, x_exit
              the byte when pyvisonic's table names it (py_eprom.py:89-90, lookup_eprom drops
              any other value, py_eprom.py:624-628), else -1
  x_bell      lookup_eprom_single(BELL_TIME) (py_eprom.py:91), -1 when not an int

The lines are flat, as every fixture: `blocks` is "address=hex;..." for each read, in order,
and x_strings and x_labels are the strings joined by U+001F (which safe() never leaves in one).
  x_slots     which user code slots hold a code: bit n for slot n + 1, from
              lookup_eprom(USERCODE_MAS) (py_eprom.py:203): a slot that reads "0000" or ".."
              (FFFF) is empty. Only the mask is written, never a slot's value.
  x_complete  pyvisonic's pm_download_complete after populate_eprom_download (py_eprom.py:417)

Only fixture values sit in the images: user code 1234 and the empty slots. Codes, the serial,
the panel id and the telephone numbers are left FF.
"""

from __future__ import annotations

import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
OUT = os.path.join(ROOT, "tests", "eprom", "eprom_decode.jsonl")
sys.path.insert(0, os.path.join(HERE, "stubs"))
sys.path.insert(0, os.path.join(ROOT, "third_party", "pyvisonic-4.1.6", "src"))

if sys.version_info < (3, 14):
    raise SystemExit("pyvisonic 4.1.6 needs Python 3.14 or newer (use tools/oracle/run.sh's interpreter)")

from pyvisonic.py_enum import EPROM, PanelTypeEnum  # noqa: E402
from pyvisonic.py_eprom import PDT, PSC, EPROMManager, SettingsCommand, pmDecodePanelSettings  # noqa: E402

STD = ["Attic", "Back door", "Basement", "Bathroom", "Bedroom", "Child room", "Conservatory",
       "Play room", "Dining room", "Downstairs", "Emergency", "Fire", "Front door", "Garage",
       "Garage door", "Guest room", "Hall", "Kitchen", "Laundry room", "Living room", "Master bath"]
CUSTOM = ["Zone A", "Test room", "Zone C", "", "", "", "", "", "", ""]
ZONES = [(1, 12), (2, 17), (3, 16), (4, 21), (5, 23), (6, 31)]  # zone, name reference


def text16(s: str) -> bytes:
    return s.ljust(16).encode("latin-1")[:16]


def raw16(b: bytes) -> bytes:
    assert len(b) <= 16, b
    return b.ljust(16, b" ")


def base_image() -> bytearray:
    m = bytearray([0xFF]) * 0x10000
    m[260] = 4                    # bell time, minutes
    m[284] = 0x80                 # manual bypass
    for i, s in enumerate(STD):
        m[6400 + 16 * i:6416 + 16 * i] = text16(s)
    for i, s in enumerate(CUSTOM):
        m[6736 + 16 * i:6752 + 16 * i] = text16(s)
    m[2304:2368] = bytes(64)      # zone types
    m[2400:2464] = bytes([0x1F]) * 64
    for zone, ref in ZONES:
        m[2304 + zone - 1] = 5 if zone == 3 else 4
        m[2400 + zone - 1] = ref
        m[47218 + 10 * (zone - 1):47228 + 10 * (zone - 1)] = bytes([0, 0, 1, 2, 3, 0x2A, 1, 2, 3, 4])
    m[2712:2808] = bytes(96)      # 48 empty user code slots
    m[2712:2714] = bytes.fromhex("1234")
    m[2716:2718] = bytes.fromhex("FFFF")
    m[2720:2722] = bytes.fromhex("1234")
    m[2806:2808] = bytes.fromhex("12FF")
    return m


def cases() -> list[tuple[str, bytearray, bool, set[int]]]:
    out: list[tuple[str, bytearray, bool, set[int]]] = []

    m = base_image()
    m[257:260] = bytes([45, 15, 60])
    out.append(("eprom-0001 named delays read, standard and custom strings", m, True, set()))

    m = base_image()
    m[257:260] = bytes([45, 15, 60])
    out.append(("eprom-0002 the list alone: 257-259 are never read", m, False, set()))

    m = base_image()
    m[257:260] = bytes([255, 0, 50])
    out.append(("eprom-0003 delays the tables do not name, and entry delay 2 None", m, True, set()))

    m = base_image()
    m[257:260] = bytes([240, 180, 240])
    m[6400:6416] = raw16(b"  Attic\t \x1c \xa0")  # whitespace Python strips
    m[6416:6432] = raw16(b"Back\xffdoor\xff\xff  \xff")  # FF bytes left out
    m[6432:6448] = raw16(b"Caf\xe9 \x01 \x85Room")  # Latin-1, a control, NEL inside
    m[6448:6464] = raw16(b"")                   # empty after the strip
    m[6464:6480] = b"\xff" * 16                # never written
    m[6736:6752] = raw16(b"\x00Zone")           # a NUL is kept by Python, '?' here
    out.append(("eprom-0004 strings with holes, padding, Latin-1 and controls", m, True, set()))

    m = base_image()
    m[257:260] = bytes([30, 30, 30])
    m[260] = 0xFF
    out.append(("eprom-0005 bell time FF is still a number to pyvisonic", m, True, set()))

    m = base_image()
    m[257:260] = bytes([30, 30, 30])
    out.append(("eprom-0006 a block missing: nothing is known", m, True, {49542}))
    return out


def safe(s: str) -> str:
    """The firmware's form of a pyvisonic string: control characters as '?'."""
    return "".join("?" if (ord(c) < 0x20 or ord(c) == 0x7F or 0x80 <= ord(c) < 0xA0) else c for c in s)


def one_byte(addr: int, setting: SettingsCommand) -> SettingsCommand:
    return SettingsCommand(PSC.BOTH, True, 1, PDT.BYTE, addr, 8, 0, -1, "x", setting.values)


def vector(ident: str, image: bytearray, delays: bool, missing: set[int]) -> dict:
    mgr = EPROMManager()
    blocks = []
    for b in mgr.pm_block_download[PanelTypeEnum.POWER_MASTER]:
        addr, length = b[0] | (b[1] << 8), b[2]
        if addr in missing:
            continue
        blocks.append([addr, image[addr:addr + length].hex()])
    if delays:
        blocks.append([257, image[257:260].hex()])
    for addr, data in blocks:
        mgr.save_eprom_settings(addr >> 8, addr & 0xFF, bytearray.fromhex(data))
    mgr.populate_eprom_download(True)
    if not mgr.pm_download_complete:
        # pyvisonic decodes the image only once the download is complete (it calls
        # _process_eprom_settings then); before that nothing is known.
        return {"id": ident.split(" ", 1)[0], "fn": "eprom_decode", "what": ident.split(" ", 1)[1], "blocks": blocks,
                "x_complete": False, "x_strings": [""] * 31, "x_labels": [""] * len(ZONES), "x_entry1": None,
                "x_entry2": None, "x_exit": None, "x_bell": None, "x_slots": f"{0:012x}"}

    strings = [str(s) for s in mgr.lookup_eprom(EPROM.ZONE_STR_NAM)] + [str(s) for s in mgr.lookup_eprom(EPROM.ZONE_STR_EXT)]
    names = mgr.lookup_eprom(EPROM.ZONENAME_MAS)

    def label(ref: int) -> str:
        # get_panel_string_name with 21 standard and 10 custom strings (py_visonic_devices.py:211-212)
        if 0 <= ref <= 30:
            return strings[ref] if ref <= 20 else strings[21 + ref - 21]
        return ""

    def delay(addr: int, key: str) -> int | None:
        got = mgr.lookup_eprom(one_byte(addr, pmDecodePanelSettings[key]))
        return image[addr] if got else None

    bell = mgr.lookup_eprom_single(EPROM.BELL_TIME)
    slots = 0
    for n, s in enumerate(mgr.lookup_eprom(EPROM.USERCODE_MAS)):
        if s not in ("0000", ".."):
            slots |= 1 << n
    return {
        "id": ident.split(" ", 1)[0],
        "fn": "eprom_decode",
        "what": ident.split(" ", 1)[1],
        "blocks": blocks,
        "x_complete": bool(mgr.pm_download_complete),
        "x_strings": [safe(s) for s in strings],
        "x_labels": [safe(label(int(names[zone - 1]) & 0x1F)) if isinstance(names[zone - 1], int) else "" for zone, _ in ZONES],
        "x_entry1": delay(257, "entryDelays"),
        "x_entry2": delay(258, "entryDelays"),
        "x_exit": delay(259, "exitDelay"),
        "x_bell": bell if isinstance(bell, int) else None,
        "x_slots": f"{slots:012x}",
    }


SEP = "\x1f"  # between strings: a control character, so never inside one (safe() makes them '?')


def flat(v: dict) -> dict:
    """The repo's fixture format is flat: no list, no null, at most 24 fields (vt_jsonl.h)."""
    out = {k: v[k] for k in ("id", "fn", "what", "x_complete", "x_slots")}
    out["blocks"] = ";".join(f"{a}={data}" for a, data in v["blocks"])
    out["x_strings"] = SEP.join(v["x_strings"])
    out["x_labels"] = SEP.join(v["x_labels"])
    for k in ("x_entry1", "x_entry2", "x_exit", "x_bell"):
        out[k] = -1 if v[k] is None else v[k]
    return out


def render() -> str:
    head = {"schema": 1, "kind": "vectors", "fn": "eprom_decode", "reflects": "pyvisonic 4.1.6 py_eprom.py, py_visonic_devices.py",
            "count": len(cases()), "derived_from": "pyvisonic 4.1.6, third_party/pyvisonic-4.1.6, run by tools/oracle/eprom_vectors.py"}
    lines = [json.dumps(head, sort_keys=True)]
    lines += [json.dumps(flat(vector(*c)), sort_keys=True) for c in cases()]
    return "\n".join(lines) + "\n"


def main(argv: list[str]) -> int:
    mode = argv[1] if len(argv) > 1 else "check"
    text = render()
    if mode == "write":
        os.makedirs(os.path.dirname(OUT), exist_ok=True)
        with open(OUT, "w", encoding="utf-8") as f:
            f.write(text)
        print(f"eprom vectors: {text.count(chr(10)) - 1} written to {os.path.relpath(OUT, ROOT)}")
        return 0
    if mode == "check":
        try:
            with open(OUT, encoding="utf-8") as f:
                have = f.read()
        except OSError:
            print(f"eprom vectors: {os.path.relpath(OUT, ROOT)} is missing", file=sys.stderr)
            return 1
        if have != text:
            print("eprom vectors: the committed vectors differ from what pyvisonic makes now (eprom_vectors.py write)", file=sys.stderr)
            return 1
        print(f"eprom vectors: {text.count(chr(10)) - 1} match pyvisonic 4.1.6")
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))

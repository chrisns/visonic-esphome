#!/usr/bin/env python3
# Packs the pinned settings maps; the resolver mirrors the reference tree's loader.
"""Pack panel settings maps into const C++ tables: one .h, one .cpp and a size report.

    python3 -B tools/mapgen/mapgen.py pmax_8_63 [more maps] --out-dir DIR [--variant full|lean]

Input: map names. The maps are read from third_party/visonic-maps/maps and from nowhere
else. Every file that is read must match the checksum manifest beside that directory.
Output: tables of fixed-width structs that hold indexes only (no pointers), so the data is
plain read-only data with the same size on a 32 bit and a 64 bit target. Nothing in the
firmware parses or allocates to use them.

How a map is packed
-------------------
* A setting id is the position of the setting in the resolved map (0 based).
* A map is a list of runs. A run covers ``devices * rows`` consecutive ids. A panel run has
  one "device" and no kind. A device run repeats the same ``rows`` template rows for the
  devices ``first_number .. first_number + devices - 1``. A run does not know its first id:
  it is the sum of the sizes of the runs before it, so two maps can use the same run.
* A template row gives the address of the first device and the step to the next one. The
  key is a text template with a number slot; the number is ``key_start + n * key_step``.
* Rows, option lists, condition lists, strings and index slices are stored once and shared
  between all maps of one build.
* The address ranges that hold codes are a table of their own, present in every variant.
* The gate constants that need no table (the download code bytes and the list of B0
  indexes that hold a code) are compile-time constants in the header.

Variants
--------
full   everything, with setting labels, menu paths, option names and device class names
lean   no display text: keys, addressing, types, legal values, conditions

Before anything is written the packed tables are unpacked again and compared with the
resolved map, setting by setting. A difference stops the build.

Standard library only, and the output does not depend on the Python version.
"""

from __future__ import annotations

import argparse
import difflib
import hashlib
import importlib.util
import json
import re
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent


def _sibling(name: str) -> Any:
    """A module of this directory, loaded by its path under a name of its own.

    ESPHome's codegen imports this file into its own interpreter. Loading the two helpers
    this way leaves that interpreter's module search path alone.
    """
    full = f"visonic_mapgen_{name}"
    if full not in sys.modules:
        spec = importlib.util.spec_from_file_location(full, HERE / f"{name}.py")
        module = importlib.util.module_from_spec(spec)
        sys.modules[full] = module
        spec.loader.exec_module(module)
    return sys.modules[full]


facts = _sibling("facts")
resolver = _sibling("resolver")

REPO = HERE.parents[1]
MAP_DIR = REPO / "third_party" / "visonic-maps" / "maps"
TABLE_NAME = "visonic_map_table"
DEFAULT_MAPS = ("pmax_8_63",)
DEFAULT_VARIANT = "full"
# Bump when the layout of the generated tables changes.
FORMAT_VERSION = 1

KINDS = ("none", "zone", "keyfob", "keypad", "siren", "pendant", "user", "pgm", "x10")
TYPES = ("BYTE", "BITS", "BYTES", "RFID", "CODE", "CODE_HEX", "ACCOUNT", "PIN", "PHONE", "STRING", "TIME", "IP_STRING")
VARIANTS = {
    "full": {"keys": True, "show_if": True, "text": True},
    "lean": {"keys": True, "show_if": True, "text": False},
}

# Marks inside a key template. None of them can occur in map text (checked).
NUM = "\x01"  # the key number goes here
KEY_OPEN, KEY_CLOSE = "\x02", "\x03"  # text that is in the key but not in the base
BASE_OPEN, BASE_CLOSE = "\x04", "\x05"  # text that is in the base but not in the key
SEG = "\x1f"  # between the parts of a menu path

FLAG_SENSITIVE, FLAG_SHOW, FLAG_RECORD, FLAG_NUMBERED = 1, 2, 4, 8
NONE16 = 0xFFFF
REF_RELATIVE = 0x8000  # condition target: a row of the same device, by position in its run
B0_TABLE, B0_VERIFIED = 1, 2
MAX_RUN_ROWS = 255
INT_TYPES = ("BYTE", "BITS", "BYTES", "RFID")
MAX_INT_BITS = 64  # the lookup reads and writes a number field through a 64 bit value
MAX_SETTING_BYTES = 64  # the lookup's buffers are sized for this
MAX_NAME_BYTES = 127  # a key, a base key or a menu path, as UTF-8


class PackError(Exception):
    """The map has a shape this format cannot hold. Nothing is written."""


# ---------------------------------------------------------------------------- inputs


def available_maps(map_dir: Path = MAP_DIR) -> list[str]:
    """The map names the pinned directory holds, sorted."""
    return sorted(p.name[: -len(".json")] for p in Path(map_dir).glob("pmax_*.json"))


def check_names(names: list[str], map_dir: Path = MAP_DIR) -> list[str]:
    """One sentence per name that is not a map here. Empty when all are known."""
    known = available_maps(map_dir)
    problems = []
    for name in names:
        if name in known:
            continue
        if not isinstance(name, str) or not resolver._BARE_NAME.fullmatch(name):  # noqa: SLF001
            problems.append(f"{name!r} is not a map name. A name looks like pmax_8_63: pmax, panel type, revision.")
            continue
        close = difflib.get_close_matches(name, known, n=4, cutoff=0.6)
        same_type = [k for k in known if k.rsplit("_", 1)[0] == name.rsplit("_", 1)[0]]
        hint = ""
        if close:
            hint = " Closest: " + ", ".join(close) + "."
        elif same_type:
            hint = " Maps of that panel type: " + ", ".join(same_type[:8]) + ("..." if len(same_type) > 8 else "") + "."
        problems.append(f"no map called {name!r} in {display_path(map_dir)} ({len(known)} maps there).{hint}")
    return problems


def display_path(path: Path) -> str:
    try:
        return str(Path(path).resolve().relative_to(REPO))
    except ValueError:
        return str(path)


def load_manifest(map_dir: Path) -> dict[str, str]:
    """File name -> sha256 from the SHA256SUMS file beside the map directory."""
    manifest = Path(map_dir).parent / "SHA256SUMS"
    if not manifest.is_file():
        raise PackError(f"{display_path(manifest)} is missing: the map directory is not a pinned copy")
    out = {}
    for line in manifest.read_text(encoding="utf-8").splitlines():
        digest, _, name = line.partition("  ")
        if name:
            out[name.strip()] = digest.strip()
    return out


def verify_inputs(files: list[Path], manifest: dict[str, str]) -> dict[str, str]:
    """Refuse an input that is not the pinned file. Returns name -> sha256 of what was read."""
    seen = {}
    for path in files:
        digest = _digest(path)
        if manifest.get(path.name) != digest:
            raise PackError(f"{path.name} does not match SHA256SUMS: it is not the pinned file")
        seen[path.name] = digest
    return seen


def squash(text: str) -> str:
    return "".join(text.split())


# ---------------------------------------------------------------------------- finding the runs


@dataclass
class TRow:
    """One template row: the setting of the first device plus how it changes per device."""

    first: Any  # the loader's Setting of the first device
    stride: int
    key: tuple[str, int, int, str]  # prefix, start, step, suffix (step 0: the key is fixed)
    base: Any  # None: the base of the first device, for all; or (before, after) around the key number
    path: tuple[Any, ...]  # per part: text, or (before, after) around the device number
    show_if: tuple[tuple[str, Any, int], ...]  # (mode, target, value); mode rel | row | gone


@dataclass
class Run:
    kind: int
    first_number: int
    devices: int
    rows: list[TRow]


def key_text(key: tuple[str, int, int, str], n: int) -> str:
    prefix, start, step, suffix = key
    return prefix + suffix if step == 0 else f"{prefix}{start + n * step}{suffix}"


def base_text(key: tuple[str, int, int, str], base: Any, fixed: str, n: int) -> str:
    return fixed if base is None else f"{base[0]}{key[1] + n * key[2]}{base[1]}"


def _key_and_base_candidates(a: Any, b: Any) -> list[tuple[tuple[str, int, int, str], Any]]:
    """Key templates, each with a way to get the base key: the same for every device, or
    (in maps whose base keys still carry the number) with the key number inside."""
    out: list[tuple[tuple[str, int, int, str], Any]] = []
    for key in _key_candidates(a.key, b.key):
        if a.base == b.base:
            out.append((key, None))
        elif key[2]:
            text, at = str(key[1]), a.base.find(str(key[1]))
            while at >= 0:
                before, after = a.base[:at], a.base[at + len(text) :]
                if b.base == f"{before}{key[1] + key[2]}{after}":
                    out.append((key, (before, after)))
                at = a.base.find(text, at + 1)
    return out


def _key_candidates(a: str, b: str) -> list[tuple[str, int, int, str]]:
    """Key templates that give ``a`` for the first device and ``b`` for the second."""
    if a == b:
        return [(a, 0, 0, "")]
    out = []
    for at in range(len(a)):
        if not a[at].isdigit():
            continue
        end = at
        while end < len(a) and a[end].isdigit():
            end += 1
        digits, prefix, suffix = a[at:end], a[:at], a[end:]
        if digits != str(int(digits)) or not b.startswith(prefix) or not b.endswith(suffix):
            continue
        if squash(suffix)[:1].isdigit():  # the lookup reads the number up to the first non-digit
            continue
        middle = b[len(prefix) : len(b) - len(suffix)]
        if len(prefix) + len(suffix) > len(b) or not middle.isdigit() or middle != str(int(middle)):
            continue
        start, step = int(digits), int(middle) - int(digits)
        if 1 <= step <= 255 and start <= 0xFFFF:
            out.append((prefix, start, step, suffix))
    return out


def _part_candidates(a: str, b: str, number: int) -> list[Any]:
    """Templates for one path part that holds ``number`` for the first device."""
    if a == b:
        return [a]
    out, text, at = [], str(number), a.find(str(number))
    while at >= 0:
        before, after = a[:at], a[at + len(text) :]
        if b == f"{before}{number + 1}{after}":
            out.append((before, after))
        at = a.find(text, at + 1)
    return out


def _condition_candidates(smap: Any, block: list[Any], setting: Any, entry: tuple[str, int]) -> list[tuple[str, Any]]:
    """Ways to name the setting a condition asks about.

    rel   a row of the same device (the loader's lookup must give that very row)
    row   a panel setting
    gone  the map has no such key: the condition can never hold
    """
    key, _ = entry
    target = smap.get(key)
    if target is None:
        return [("gone", None)]
    out: list[tuple[str, Any]] = []
    for position, other in enumerate(block):
        if other is target and other.device is not None:
            out.append(("rel", position))
    if target.device is None:
        out.append(("row", target))
    return out


_STATIC = ("label", "type", "bits", "bitoff", "min", "max", "show", "sensitive")


def _same_shape(a: Any, b: Any, tags: dict[int, tuple]) -> bool:
    if any(getattr(a, f) != getattr(b, f) for f in _STATIC) or tags[id(a)] != tags[id(b)]:
        return False
    if (a.options is None) != (b.options is None):
        return False
    if a.options is not None and list(a.options.items()) != list(b.options.items()):
        return False
    if (a.rf_class_addr is None) != (b.rf_class_addr is None):
        return False
    if a.rf_class_addr is not None and a.rf_class_addr - a.addr != b.rf_class_addr - b.addr:
        return False
    return len(a.path) == len(b.path) and [v for _, v in a.show_if] == [v for _, v in b.show_if]


class _Fit:
    """The templates still possible for one row position, narrowed device by device."""

    def __init__(
        self, smap: Any, tags: dict[int, tuple], first_block: list[Any], second_block: list[Any], position: int, number: int
    ) -> None:
        a, b = first_block[position], second_block[position]
        self.ok = False
        self.first = a
        self.tags = tags
        self.stride = b.addr - a.addr
        if not _same_shape(a, b, tags) or not 0 <= self.stride <= 255:
            return
        self.keys = _key_and_base_candidates(a, b)
        self.parts = [_part_candidates(x, y, number) for x, y in zip(a.path, b.path)]
        self.conditions = []
        for entry_a, entry_b in zip(a.show_if, b.show_if):
            in_a = _condition_candidates(smap, first_block, a, entry_a)
            in_b = _condition_candidates(smap, second_block, b, entry_b)
            self.conditions.append([c for c in in_a if c in in_b])
        self.ok = bool(self.keys) and all(self.parts) and all(self.conditions)

    def narrowed(self, smap: Any, block: list[Any], position: int, n: int, number: int) -> "_Fit | None":
        """The fit that also holds for device ``n`` of the run (None when nothing is left)."""
        s = block[position]
        if not _same_shape(self.first, s, self.tags) or s.addr != self.first.addr + n * self.stride:
            return None
        out = object.__new__(_Fit)
        out.ok, out.first, out.stride, out.tags = True, self.first, self.stride, self.tags
        out.keys = [
            (k, base)
            for k, base in self.keys
            if key_text(k, n) == s.key and base_text(k, base, self.first.base, n) == s.base
        ]
        out.parts = [
            [p for p in cands if (p if isinstance(p, str) else f"{p[0]}{number}{p[1]}") == text]
            for cands, text in zip(self.parts, s.path)
        ]
        out.conditions = []
        for cands, entry in zip(self.conditions, s.show_if):
            here = _condition_candidates(smap, block, s, entry)
            out.conditions.append([c for c in cands if c in here])
        if not out.keys or not all(out.parts) or not all(out.conditions):
            return None
        return out

    def row(self) -> TRow:
        return TRow(
            first=self.first,
            stride=self.stride,
            key=self.keys[0][0],
            base=self.keys[0][1],
            path=tuple(p[0] for p in self.parts),
            show_if=tuple(
                (c[0][0], c[0][1], value) for c, (_, value) in zip(self.conditions, self.first.show_if)
            ),
        )


def _literal_row(smap: Any, block: list[Any], setting: Any) -> TRow:
    conditions = []
    for entry in setting.show_if:
        found = _condition_candidates(smap, block, setting, entry)
        if not found:
            raise PackError(
                f"{setting.key}: its condition asks about {entry[0]!r}, a setting of another device. "
                "The format has no way to say that."
            )
        conditions.append((found[0][0], found[0][1], entry[1]))
    return TRow(
        first=setting, stride=0, key=(setting.key, 0, 0, ""), base=None, path=tuple(setting.path), show_if=tuple(conditions)
    )


def find_runs(smap: Any, tags: dict[int, tuple], split_panel_runs: bool = True) -> list[Run]:
    """Cut the map into runs. Regular device groups become one run; the rest is kept row by row.

    ``tags`` gives per setting what else must be equal inside a run (build-time name, record flag).
    """
    blocks: list[tuple[Any, list[Any]]] = []
    for s in smap.settings:
        device = (s.device["kind"], int(s.device["number"])) if s.device else None
        new_table = device is None and split_panel_runs and blocks and blocks[-1][1][-1].path != s.path
        if blocks and blocks[-1][0] == device and len(blocks[-1][1]) < MAX_RUN_ROWS and not new_table:
            blocks[-1][1].append(s)
        else:
            blocks.append((device, [s]))

    runs: list[Run] = []
    at = 0
    while at < len(blocks):
        device, block = blocks[at]
        if device is None:
            runs.append(Run(0, 0, 1, [_literal_row(smap, block, s) for s in block]))
            at += 1
            continue
        kind, number = device
        if kind not in KINDS:
            raise PackError(f"device kind {kind!r} is not known to the format")
        if not 1 <= number <= 255:
            raise PackError(f"{kind} {number}: device numbers must be 1..255")
        fits: list[_Fit] | None = None
        count = 1
        while at + count < len(blocks):
            next_device, next_block = blocks[at + count]
            if next_device != (kind, number + count) or len(next_block) != len(block):
                break
            if count == 1:
                trial = [_Fit(smap, tags, block, next_block, p, number) for p in range(len(block))]
                if not all(f.ok for f in trial):
                    break
            else:
                assert fits is not None
                trial = [f.narrowed(smap, next_block, p, count, number + count) for p, f in enumerate(fits)]  # type: ignore[misc]
                if any(f is None for f in trial):
                    break
            fits = trial
            count += 1
        if count == 1 or fits is None:
            runs.append(Run(KINDS.index(kind), number, 1, [_literal_row(smap, block, s) for s in block]))
        else:
            runs.append(Run(KINDS.index(kind), number, count, [f.row() for f in fits]))
        at += count
    return runs


# ---------------------------------------------------------------------------- packing


def merge_key_and_base(key: tuple[str, int, int, str], base: str) -> str:
    """One text that gives both the key and the base key (see the marks above).

    ``base`` may hold the number mark too. A number mark outside the bracket marks belongs
    to both the key and the base.
    """
    prefix, _, step, suffix = key
    key_side = prefix + (NUM if step else "") + suffix
    head = 0
    while head < min(len(key_side), len(base)) and key_side[head] == base[head]:
        head += 1
    tail = 0
    while tail < min(len(key_side), len(base)) - head and key_side[-1 - tail] == base[-1 - tail]:
        tail += 1
    key_mid = key_side[head : len(key_side) - tail]
    base_mid = base[head : len(base) - tail]
    out = key_side[:head]
    if key_mid:
        out += KEY_OPEN + key_mid + KEY_CLOSE
    if base_mid:
        out += BASE_OPEN + base_mid + BASE_CLOSE
    return out + (key_side[len(key_side) - tail :] if tail else "")


def split_key_and_base(template: str, number: int | None) -> tuple[str, str]:
    """The key (for one key number) and the base a template stands for."""
    key, base, mode = [], [], ""
    for ch in template:
        if ch == KEY_OPEN:
            mode = "k"
        elif ch == BASE_OPEN:
            mode = "b"
        elif ch in (KEY_CLOSE, BASE_CLOSE):
            mode = ""
        elif ch == NUM:
            digits = "" if number is None else str(number)
            if mode != "b":
                key.append(digits)
            if mode != "k":
                base.append(digits)
        else:
            if mode != "b":
                key.append(ch)
            if mode != "k":
                base.append(ch)
    return "".join(key), "".join(base)


class Layout:
    """A struct with no hidden padding: the widest fields first, the tail padded by hand."""

    SIZES = {"uint8_t": 1, "uint16_t": 2, "uint32_t": 4, "int32_t": 4}

    def __init__(self, name: str, fields: list[tuple[str, str, str]], strref: str) -> None:
        self.name = name
        sizes = dict(self.SIZES, StrRef=self.SIZES[strref])
        ordered = sorted(fields, key=lambda f: -sizes[f[0]])
        self.fields = ordered
        used = sum(sizes[f[0]] for f in ordered)
        align = max(sizes[f[0]] for f in ordered)
        self.pad = (-used) % align
        self.size = used + self.pad

    def declare(self) -> str:
        lines = [f"struct {self.name} {{"]
        for ctype, field, note in self.fields:
            lines.append(f"  {ctype} {field};" + (f"  // {note}" if note else ""))
        if self.pad:
            lines.append(f"  uint8_t pad_[{self.pad}];")
        lines.append("};")
        lines.append(f"static_assert(sizeof({self.name}) == {self.size}, \"{self.name} has hidden padding\");")
        return "\n".join(lines)

    def value(self, item: dict[str, int]) -> str:
        parts = [str(item[field]) for _, field, _ in self.fields]
        if self.pad:
            parts.append("{" + ",".join("0" * self.pad) + "}")
        return "{" + ",".join(parts) + "}"


class Slices:
    """A flat list in which equal slices are stored once (also when one lies inside another)."""

    def __init__(self, fmt: str) -> None:
        self.items: list[Any] = []
        self._cell = struct.Struct(fmt)
        self._packed = bytearray()

    def add(self, items: list[Any]) -> int:
        cell = self._cell
        wanted = b"".join(cell.pack(*(i if isinstance(i, tuple) else (i,))) for i in items)
        at = self._packed.find(wanted) if wanted else 0
        while at > 0 and at % cell.size:  # a hit that does not start on an item: look further
            at = self._packed.find(wanted, at + 1)
        if at < 0:
            at = len(self._packed)
            self._packed += wanted
            self.items.extend(items)
        return at // cell.size


# (map file, run cutting, names) -> (map, tags, runs, the files read with their checksums)
_PREPARED: dict[tuple, tuple] = {}


def _digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


class Packer:
    """Collects the maps of one build and shares everything that is equal between them."""

    def __init__(self, variant: str, map_dir: Path = MAP_DIR, split_panel_runs: bool = True) -> None:
        self.variant = variant
        self.opt = VARIANTS[variant]
        self.map_dir = Path(map_dir)
        self.manifest = load_manifest(self.map_dir)
        self.inputs: dict[str, str] = {}  # file name -> sha256 of every file that was read
        self.named = list(facts.NAMED)
        self.split_panel_runs = split_panel_runs
        self.strings: dict[str, int] = {}  # text -> string id (the offsets are fixed at the end)
        self.rows: list[tuple] = []
        self._row_ids: dict[tuple, int] = {}
        self.refs = Slices("<H")
        self.runs: list[tuple] = []
        self._run_ids: dict[tuple, int] = {}
        self.run_refs = Slices("<H")
        self.maps: list[dict[str, int]] = []
        self.option_values: list[int] = []
        self.option_labels: list[int] = []  # string ids, same positions as option_values
        self._option_ids: dict[tuple, int] = {}
        self.conditions: list[int] = []
        self._condition_ids: dict[tuple, int] = {}
        self.ranges: list[tuple[int, int]] = []
        self.sensitive = Slices("<HH")
        self.b0 = Slices("<HHB")
        self.rf = Slices("<BBHi" if self.opt["text"] else "<BBH")
        self.loaded: list[tuple[str, Any, list[Run]]] = []
        self.dropped_conditions = 0
        self.max_name_bytes = 0
        self.max_setting_bytes = 0

    # ------------------------------------------------------------ small pools

    def _str(self, text: str | None) -> int:
        if text is None:
            return -1
        for ch in text:
            if ord(ch) < 0x20:
                raise PackError(f"map text holds a control character: {text!r}")
        return self.strings.setdefault(text, len(self.strings))

    def _template(self, text: str) -> int:
        # templates carry marks below 0x20 on purpose
        return self.strings.setdefault(text, len(self.strings))

    def _options(self, options: dict[int, str] | None) -> int:
        if not options:
            return NONE16
        values = [int(v) for v in options]
        if any(not 0 <= v <= 0xFFFF for v in values) or len(values) > 0xFFFF:
            raise PackError("an option value does not fit in 16 bits")
        labels = [self._str(t) for t in options.values()] if self.opt["text"] else []
        ident = (tuple(values), tuple(labels))
        if ident not in self._option_ids:
            self._option_ids[ident] = len(self.option_values)
            self.option_values += [len(values), *values]
            self.option_labels += [-1, *labels] if self.opt["text"] else []
        return self._option_ids[ident]

    def _range(self, low: int | None, high: int | None) -> int:
        if low is None and high is None:
            return 0xFF
        if low is None or high is None:
            raise PackError("a range needs both ends")
        if (low, high) not in self.ranges:
            self.ranges.append((int(low), int(high)))
        return self.ranges.index((low, high))

    # ------------------------------------------------------------ rows

    def _conditions(self, ctx: dict[str, Any], row: TRow) -> int:
        if not self.opt["show_if"] or not row.show_if:
            return NONE16
        flat = [len(row.show_if)]
        for mode, target, value in row.show_if:
            if mode == "rel":
                ref = REF_RELATIVE | int(target)
            elif mode == "row":
                ref = self._row(ctx, ctx["panel_rows"][id(target)])
                if ref >= REF_RELATIVE:
                    raise PackError("too many rows for a condition to point at one")
            else:
                ref = NONE16
                self.dropped_conditions += 1
            if not 0 <= value <= 0xFFFF:
                raise PackError("a condition value does not fit in 16 bits")
            flat += [ref, int(value)]
        ident = tuple(flat)
        if ident not in self._condition_ids:
            self._condition_ids[ident] = len(self.conditions)
            self.conditions += flat
        return self._condition_ids[ident]

    def _tags(self, smap: Any) -> dict[int, tuple]:
        """Per setting: (build-time name, record flag).

        A panel setting takes a name by its key (the first one when the key repeats), a zone
        setting by its base key. The three zone basics are asked from the loader itself, so
        maps whose base keys are not tidy still name them the way the engine finds them.
        """
        tags: dict[int, tuple] = {}
        for s in smap.settings:
            name = 0
            if s.device is None:
                key = squash(s.key)
                if key in self.named and smap.get(s.key) is s:
                    name = self.named.index(key) + 1
            elif s.device["kind"] == "zone" and squash(s.base) in self.named:
                name = self.named.index(squash(s.base)) + 1
            tags[id(s)] = (name, bool(facts.RECORD_FIELD.search(s.base)))
        for basic in facts.ZONE_BASICS:
            for number in smap.device_numbers("zone"):
                try:
                    found = smap.zone(basic, number)
                except (KeyError, ValueError):
                    continue
                tags[id(found)] = (self.named.index(basic) + 1, tags[id(found)][1])
        return tags

    def _row(self, ctx: dict[str, Any], row: TRow) -> int:
        s = row.first
        if id(row) in ctx["busy"]:
            raise PackError(f"{s.key}: conditions form a loop")
        if s.type not in TYPES:
            raise PackError(f"{s.key}: type {s.type!r} is not known to the format")
        if not (0 <= s.addr <= 0xFFFF and 1 <= s.bits <= 0xFFF and 0 <= s.bitoff <= 7):
            raise PackError(f"{s.key}: address, width or bit offset out of range")
        if s.rf_class_addr is not None and not 1 <= s.rf_class_addr - s.addr <= 255:
            raise PackError(f"{s.key}: the device class byte is too far from the setting")
        if s.type in INT_TYPES and s.bits > MAX_INT_BITS:
            raise PackError(f"{s.key}: a number of {s.bits} bits is wider than the lookup can read")
        if s.nbytes > MAX_SETTING_BYTES:
            raise PackError(f"{s.key}: {s.nbytes} bytes is wider than the lookup's buffers")
        flags = (
            (FLAG_SENSITIVE if s.sensitive else 0)
            | (FLAG_SHOW if s.show else 0)
            | (FLAG_RECORD if ctx["tags"][id(s)][1] else 0)
            | (FLAG_NUMBERED if row.key[2] else 0)
        )
        ctx["busy"].add(id(row))
        item = {
            "addr": s.addr,
            "bits": s.bits | s.bitoff << 12,
            "options": self._options(s.options),
            "type": TYPES.index(s.type),
            "flags": flags,
            "stride": row.stride,
            "rf_class": 0 if s.rf_class_addr is None else s.rf_class_addr - s.addr,
            "range": self._range(s.min, s.max),
            "named": ctx["tags"][id(s)][0],
        }
        if self.opt["keys"]:
            base_side = s.base if row.base is None else f"{row.base[0]}{NUM}{row.base[1]}"
            item["key"] = self._template(merge_key_and_base(row.key, base_side))
            item["key_start"] = row.key[1]
            item["key_step"] = row.key[2]
        if self.opt["show_if"]:
            item["show_if"] = self._conditions(ctx, row)
        if self.opt["text"]:
            if any(part == "" for part in s.path):
                raise PackError(f"{s.key}: an empty menu path part")
            item["label"] = self._str(s.label)
            item["path"] = self._template(
                SEG.join(p if isinstance(p, str) else f"{p[0]}{NUM}{p[1]}" for p in row.path)
            )
        ctx["busy"].discard(id(row))
        ident = tuple(sorted(item.items()))
        if ident not in self._row_ids:
            self._row_ids[ident] = len(self.rows)
            self.rows.append(ident)
        return self._row_ids[ident]

    # ------------------------------------------------------------ one map

    def add_map(self, name: str) -> None:
        map_dir = self.map_dir
        path = map_dir / f"{name}.json"
        if not path.is_file():
            raise PackError("; ".join(check_names([name], map_dir)) or f"{name}: not a map file")
        # loading and cutting into runs do not depend on the variant: keep them for the next one
        cache_key = (str(path), self.split_panel_runs, tuple(self.named))
        cached = _PREPARED.get(cache_key)
        if cached is not None and any(_digest(file) != digest for file, digest in cached[3]):
            cached = None  # a file of the chain changed since it was read
        if cached is None:
            smap = resolver.SettingsMap.load(path)
            if smap.panel_type is None or smap.revision is None:
                raise PackError(f"{name}: no panel type or revision")
            if not (0 <= smap.panel_type <= 255 and 0 <= smap.revision <= 255 and len(smap.settings) < 0xFFFF):
                raise PackError(f"{name}: panel type, revision or size out of range")
            tags = self._tags(smap)
            read = [(file, _digest(file)) for file in smap.chain]
            _PREPARED[cache_key] = (smap, tags, find_runs(smap, tags, self.split_panel_runs), read)
        smap, tags, runs, _ = _PREPARED[cache_key]
        if any(m["panel_type"] == smap.panel_type and m["revision"] == smap.revision for m in self.maps):
            raise PackError(f"{name}: a map for panel type {smap.panel_type} revision {smap.revision} is already in the build")
        index_file = map_dir / f"b0_index_{name}.json"
        self.inputs.update(verify_inputs([*smap.chain, *([index_file] if index_file.is_file() else [])], self.manifest))
        ctx = {
            "smap": smap,
            "tags": tags,
            "busy": set(),
            "panel_rows": {id(r.first): r for run in runs if run.kind == 0 for r in run.rows},
        }
        run_ids, covered = [], 0
        row_of: dict[int, int] = {}
        for run in runs:
            if len(run.rows) > MAX_RUN_ROWS or run.devices > 255 or run.first_number + run.devices - 1 > 255:
                raise PackError(f"{name}: a run is too long")
            indexes = [self._row(ctx, r) for r in run.rows]
            for r, index in zip(run.rows, indexes):
                row_of[id(r)] = index
            item = (self.refs.add(indexes), run.kind, run.first_number, run.devices, len(run.rows))
            if item not in self._run_ids:
                self._run_ids[item] = len(self.runs)
                self.runs.append(item)
            run_ids.append(self._run_ids[item])
            covered += run.devices * len(run.rows)
        if covered != len(smap.settings):
            raise PackError(f"{name}: the runs do not cover the map")

        # the ranges that hold codes: taken from the loader, never from the rows
        sensitive = [(int(a), int(b)) for a, b in smap.sensitive_ranges()]
        if any(not 0 <= a < b <= 0xFFFF for a, b in sensitive):
            raise PackError(f"{name}: a sensitive range is out of the address space")
        for s in smap.settings:
            if s.sensitive and not smap.is_sensitive(s.addr, s.nbytes):
                raise PackError(f"{name}: {s.key} is sensitive but outside the sensitive ranges")

        routes = self._b0_routes(index_file, smap, runs, row_of)
        classes = []
        for kind, table in smap.rf_classes_by_kind.items():
            if kind not in KINDS:
                raise PackError(f"{name}: device class table for unknown kind {kind!r}")
            for number, info in table.items():
                prefix = info.get("prefix")
                if prefix is not None and not (isinstance(prefix, str) and len(prefix) == 3 and prefix.isdigit()):
                    raise PackError(f"{name}: device class prefix {prefix!r} is not three digits")
                if not 0 <= int(number) <= 255:
                    raise PackError(f"{name}: device class {number} is not one byte")
                entry = [KINDS.index(kind), int(number), NONE16 if prefix is None else int(prefix)]
                if self.opt["text"]:
                    entry.append(self._str(info.get("name")))
                classes.append(tuple(entry))
        if max(len(sensitive), len(routes), len(classes)) > 255:
            raise PackError(f"{name}: a per-map table is longer than 255 entries")
        for s in smap.settings:
            longest = max(len(s.key.encode("utf-8")), len(s.base.encode("utf-8")), len(SEG.join(s.path).encode("utf-8")))
            if longest > MAX_NAME_BYTES:
                raise PackError(f"{name}: {s.key}: a key, base key or menu path of {longest} bytes is too long")
            self.max_name_bytes = max(self.max_name_bytes, longest)
            self.max_setting_bytes = max(self.max_setting_bytes, s.nbytes)
        self.maps.append(
            {
                "settings": len(smap.settings),
                "first_run": self.run_refs.add(run_ids),
                "runs": len(run_ids),
                "first_sensitive": self.sensitive.add(sensitive),
                "first_b0": self.b0.add(routes),
                "first_rf": self.rf.add(classes),
                "panel_type": smap.panel_type,
                "revision": smap.revision,
                "sensitive": len(sensitive),
                "b0": len(routes),
                "rf": len(classes),
            }
        )
        self.loaded.append((name, smap, runs))

    def _b0_routes(self, index_file: Path, smap: Any, runs: list[Run], row_of: dict[int, int]) -> list[tuple]:
        """Rows that have a session-less index, from the index file next to the map (if any).

        Only what can never be a route is left out here (wrong type or width, a code, a
        refused index). The firmware asks the gate again for every access.
        """
        if not index_file.is_file():
            return []
        loaded = json.loads(index_file.read_text(encoding="utf-8"))
        index = {k: v for k, v in loaded.items() if isinstance(v, dict) and isinstance(v.get("index"), int)}
        out: list[tuple] = []
        for run in runs:
            for row in run.rows:
                s = row.first
                entry = index.get(s.base)
                if not entry or s.type != "BYTE" or s.bits != 8 or s.bitoff or s.sensitive:
                    continue
                # Every device's byte, not only the first and the last, and the gate's own
                # ranges as well as the map's: no route may lead to a byte that holds a code.
                where = [s.addr + n * row.stride for n in range(run.devices)]
                if any(smap.is_sensitive(a, 1) or any(lo <= a < hi for lo, hi in facts.GATE_RANGES) for a in where):
                    continue
                if entry["index"] in facts.GATE_INDEXES or not 0 <= entry["index"] <= 0xFFFF:
                    continue
                table = entry.get("kind") == "table"
                if (table and s.device is None) or (not table and (entry.get("kind") != "scalar" or s.device is not None)):
                    continue
                item = (row_of[id(row)], entry["index"], (B0_TABLE if table else 0) | (B0_VERIFIED if entry.get("verified") else 0))
                if item not in out:
                    out.append(item)
        return out

    # ------------------------------------------------------------ the finished tables

    def finish(self) -> "Tables":
        return Tables(self)


def build_string_pool(strings: list[str]) -> tuple[bytes, dict[str, int]]:
    """All strings in one block, each ended by a zero. A string that is the tail of another
    one uses that tail. Offset 0 is kept for "no string"."""
    encoded = {s: s.encode("utf-8") for s in strings}
    pool = bytearray(b"\0")
    offsets: dict[bytes, int] = {}
    previous: bytes | None = None
    for data in sorted(set(encoded.values()), key=lambda b: b[::-1], reverse=True):
        if not data:
            continue
        if previous is not None and previous.endswith(data):
            offsets[data] = offsets[previous] + len(previous) - len(data)
        else:
            offsets[data] = len(pool)
            pool += data + b"\0"
        previous = data
    if b"" in encoded.values():
        if len(pool) == 1:
            pool += b"\0"
        offsets[b""] = pool.index(b"\0", 1)  # an empty string, but not "no string"
    return bytes(pool), {s: offsets[b] for s, b in encoded.items()}


class Tables:
    """The final arrays as plain numbers, the struct layouts and the byte count."""

    def __init__(self, p: Packer) -> None:
        self.variant, self.opt, self.named = p.variant, p.opt, p.named
        by_id = sorted(p.strings, key=p.strings.get)  # type: ignore[arg-type]
        self.pool, offsets = build_string_pool(by_id)
        ref_of = {p.strings[s]: offsets[s] for s in by_id}
        ref_of[-1] = 0
        self.strref = "uint16_t" if len(self.pool) <= 0xFFFF else "uint32_t"

        string_fields = {"key", "label", "path"}
        self.rows = [{k: (ref_of[v] if k in string_fields else v) for k, v in row} for row in p.rows]
        self.refs = list(p.refs.items)
        self.runs = [
            {"first_ref": r[0], "kind": r[1], "first_number": r[2], "devices": r[3], "rows": r[4]} for r in p.runs
        ]
        self.run_refs = list(p.run_refs.items)
        self.maps = p.maps
        self.option_values = p.option_values
        self.option_labels = [ref_of[i] for i in p.option_labels]
        self.conditions = p.conditions
        self.ranges = [{"low": a, "high": b} for a, b in p.ranges]
        self.sensitive = [{"start": a, "end": b} for a, b in p.sensitive.items]
        self.b0 = [{"row": r, "index": i, "flags": f} for r, i, f in p.b0.items]
        self.rf = [
            {"kind": e[0], "cls": e[1], "prefix": e[2], **({"name": ref_of[e[3]]} if self.opt["text"] else {})}
            for e in p.rf.items
        ]
        self.gate_indexes = sorted(int(i) for i in facts.GATE_INDEXES)
        self.gate_ranges = sorted((int(a), int(b)) for a, b in facts.GATE_RANGES)
        if any(not 0 <= a < b <= 0xFFFF for a, b in self.gate_ranges) or any(not 0 <= i <= 0xFFFF for i in self.gate_indexes):
            raise PackError("a gate constant is out of range")
        self.dropped_conditions = p.dropped_conditions
        self.max_name_bytes, self.max_setting_bytes = p.max_name_bytes, p.max_setting_bytes
        if len(self.rows) >= REF_RELATIVE or max(len(self.refs), len(self.runs), len(self.run_refs)) > 0xFFFF:
            raise PackError("too many rows, row indexes or runs for 16 bit indexes")
        if max(len(self.option_values), len(self.conditions), len(self.sensitive), len(self.b0), len(self.rf)) >= 0xFFFF:
            raise PackError("a shared table is too long for 16 bit indexes")

        row_fields = [
            ("uint16_t", "addr", "address of the setting of the first device"),
            ("uint16_t", "bits", "width in bits (low 12 bits) and bit offset (high 4 bits)"),
            ("uint16_t", "options", "position in kOptionValues, or kNone"),
            ("uint8_t", "type", "Type"),
            ("uint8_t", "flags", "kFlag..."),
            ("uint8_t", "stride", "address step to the next device"),
            ("uint8_t", "rf_class", "device class byte: address minus addr, 0 if none"),
            ("uint8_t", "range", "position in kRanges, or 0xFF"),
            ("uint8_t", "named", "Named, 0 if the setting has no build-time name"),
        ]
        if self.opt["keys"]:
            row_fields += [
                ("StrRef", "key", "key and base template"),
                ("uint16_t", "key_start", "key number of the first device"),
                ("uint8_t", "key_step", "key number step to the next device"),
            ]
        if self.opt["show_if"]:
            row_fields.append(("uint16_t", "show_if", "position in kConditions, or kNone"))
        if self.opt["text"]:
            row_fields += [("StrRef", "label", ""), ("StrRef", "path", "menu path template, parts split by 0x1f")]
        rf_fields = [("uint16_t", "prefix", "enrolment prefix 0..999, or kNone"), ("uint8_t", "kind", "Kind"), ("uint8_t", "cls", "class byte")]
        if self.opt["text"]:
            rf_fields.append(("StrRef", "name", ""))
        self.layouts = {
            "Row": Layout("Row", row_fields, self.strref),
            "Run": Layout(
                "Run",
                [
                    ("uint16_t", "first_ref", "position in kRefs of the run's row indexes"),
                    ("uint8_t", "kind", "Kind (kNone: panel settings)"),
                    ("uint8_t", "first_number", "number of the first device"),
                    ("uint8_t", "devices", "how many devices the run repeats for"),
                    ("uint8_t", "rows", "settings per device"),
                ],
                self.strref,
            ),
            "Map": Layout(
                "Map",
                [
                    ("uint16_t", "settings", "number of settings (ids are 0 .. settings - 1)"),
                    ("uint16_t", "first_run", "position in kRunRefs of the map's runs, in id order"),
                    ("uint16_t", "runs", "number of runs"),
                    ("uint16_t", "first_sensitive", "position in kSensitiveRanges"),
                    ("uint16_t", "first_b0", "position in kB0Routes"),
                    ("uint16_t", "first_rf", "position in kRfClasses"),
                    ("uint8_t", "panel_type", ""),
                    ("uint8_t", "revision", ""),
                    ("uint8_t", "sensitive", "number of sensitive ranges"),
                    ("uint8_t", "b0", "number of B0 routes"),
                    ("uint8_t", "rf", "number of device classes"),
                ],
                self.strref,
            ),
            "Range": Layout("Range", [("int32_t", "low", ""), ("int32_t", "high", "")], self.strref),
            "AddrRange": Layout("AddrRange", [("uint16_t", "start", ""), ("uint16_t", "end", "one past the last byte")], self.strref),
            "B0Route": Layout(
                "B0Route",
                [("uint16_t", "row", "position in kRows"), ("uint16_t", "index", "B0 index or table"), ("uint8_t", "flags", "kB0Table, kB0Verified")],
                self.strref,
            ),
            "RfClass": Layout("RfClass", rf_fields, self.strref),
        }
        ref_size = Layout.SIZES[self.strref]
        self.arrays: list[tuple[str, str, int, list[Any]]] = [
            ("kRows", "Row", self.layouts["Row"].size, self.rows),
            ("kRefs", "uint16_t", 2, self.refs),
            ("kRuns", "Run", self.layouts["Run"].size, self.runs),
            ("kRunRefs", "uint16_t", 2, self.run_refs),
            ("kMaps", "Map", self.layouts["Map"].size, self.maps),
            ("kOptionValues", "uint16_t", 2, self.option_values),
            *([("kOptionLabels", "StrRef", ref_size, self.option_labels)] if self.opt["text"] else []),
            *([("kConditions", "uint16_t", 2, self.conditions)] if self.opt["show_if"] else []),
            ("kRanges", "Range", self.layouts["Range"].size, self.ranges),
            ("kSensitiveRanges", "AddrRange", self.layouts["AddrRange"].size, self.sensitive),
            ("kB0Routes", "B0Route", self.layouts["B0Route"].size, self.b0),
            ("kRfClasses", "RfClass", self.layouts["RfClass"].size, self.rf),
        ]

    # ------------------------------------------------------------ sizes

    def sizes(self) -> dict[str, Any]:
        tables = {name: {"entries": len(items), "bytes": max(1, len(items)) * size} for name, _, size, items in self.arrays}
        tables["kStrings"] = {"entries": self.pool.count(b"\0") - 1, "bytes": len(self.pool)}
        return {
            "variant": self.variant,
            "maps": len(self.maps),
            "settings": sum(m["settings"] for m in self.maps),
            "strref_bytes": Layout.SIZES[self.strref],
            "row_bytes": self.layouts["Row"].size,
            "tables": tables,
            "rodata_bytes": sum(t["bytes"] for t in tables.values()),
            "max_name_bytes": self.max_name_bytes,
            "max_setting_bytes": self.max_setting_bytes,
            "conditions_on_missing_keys": self.dropped_conditions,
        }

    # ------------------------------------------------------------ unpack (the check)

    def _text(self, ref: int) -> str:
        end = self.pool.index(b"\0", ref)
        return self.pool[ref:end].decode("utf-8")

    def unpack(self, map_index: int) -> list[dict[str, Any]]:
        """Every setting of one map, read back from the packed arrays only."""
        m = self.maps[map_index]
        out: list[dict[str, Any]] = []
        for run_index in self.run_refs[m["first_run"] : m["first_run"] + m["runs"]]:
            run = self.runs[run_index]
            first_id = len(out)
            for n in range(run["devices"]):
                number = run["first_number"] + n
                for position in range(run["rows"]):
                    row = self.rows[self.refs[run["first_ref"] + position]]
                    item: dict[str, Any] = {
                        "type": TYPES[row["type"]],
                        "addr": row["addr"] + n * row["stride"],
                        "bits": row["bits"] & 0xFFF,
                        "bitoff": row["bits"] >> 12,
                        "sensitive": bool(row["flags"] & FLAG_SENSITIVE),
                        "show": bool(row["flags"] & FLAG_SHOW),
                        "device": None if run["kind"] == 0 else (KINDS[run["kind"]], number),
                        "min": None if row["range"] == 0xFF else self.ranges[row["range"]]["low"],
                        "max": None if row["range"] == 0xFF else self.ranges[row["range"]]["high"],
                        "named": row["named"],
                    }
                    item["rf_class_addr"] = item["addr"] + row["rf_class"] if row["rf_class"] else None
                    at = row["options"]
                    if at == NONE16:
                        item["options"] = None
                    else:
                        count = self.option_values[at]
                        values = self.option_values[at + 1 : at + 1 + count]
                        if self.opt["text"]:
                            labels = [self._text(r) for r in self.option_labels[at + 1 : at + 1 + count]]
                            item["options"] = list(zip(values, labels))
                        else:
                            item["options"] = values
                    if self.opt["keys"]:
                        numbered = row["flags"] & FLAG_NUMBERED
                        key_number = row["key_start"] + n * row["key_step"] if numbered else None
                        item["key"], item["base"] = split_key_and_base(self._text(row["key"]), key_number)
                    if self.opt["show_if"]:
                        item["show_if"] = []
                        at = row["show_if"]
                        if at != NONE16:
                            for e in range(self.conditions[at]):
                                ref, value = self.conditions[at + 1 + 2 * e : at + 3 + 2 * e]
                                if ref == NONE16:
                                    target = None
                                elif ref & REF_RELATIVE:
                                    target = ("id", first_id + n * run["rows"] + (ref & 0x7FFF))
                                else:
                                    target = ("row", ref)
                                item["show_if"].append((target, value))
                    if self.opt["text"]:
                        item["label"] = self._text(row["label"])
                        path = self._text(row["path"])
                        item["path"] = tuple(part.replace(NUM, str(number)) for part in path.split(SEG)) if path else ()
                    out.append(item)
        return out

    def check(self, map_index: int, smap: Any) -> None:
        """Fail unless the packed map equals what the loader gives, setting by setting."""
        m = self.maps[map_index]
        unpacked = self.unpack(map_index)
        if len(unpacked) != len(smap.settings):
            raise PackError("the packed map has a different number of settings")
        ids = {id(s): n for n, s in enumerate(smap.settings)}
        panel_row = {}  # row index -> id, for condition targets that are panel settings
        first_id = 0
        for run_index in self.run_refs[m["first_run"] : m["first_run"] + m["runs"]]:
            run = self.runs[run_index]
            if run["kind"] == 0:
                for position in range(run["rows"]):
                    panel_row.setdefault(self.refs[run["first_ref"] + position], first_id + position)
            first_id += run["devices"] * run["rows"]
        for n, (got, s) in enumerate(zip(unpacked, smap.settings)):
            want: dict[str, Any] = {
                "type": s.type,
                "addr": s.addr,
                "bits": s.bits,
                "bitoff": s.bitoff,
                "sensitive": s.sensitive,
                "show": s.show,
                "device": (s.device["kind"], s.device["number"]) if s.device else None,
                "min": s.min,
                "max": s.max,
                "rf_class_addr": s.rf_class_addr,
            }
            if s.options is None or not s.options:
                want["options"] = None
            elif self.opt["text"]:
                want["options"] = list(s.options.items())
            else:
                want["options"] = list(s.options)
            if self.opt["keys"]:
                want["key"], want["base"] = s.key, s.base
            if self.opt["text"]:
                want["label"], want["path"] = s.label, tuple(s.path)
            for field, value in want.items():
                if got[field] != value:
                    raise PackError(f"setting {n} ({s.key}): {field} is {got[field]!r}, the map says {value!r}")
            if self.opt["show_if"]:
                seen = []
                for target, value in got["show_if"]:
                    if target is None:
                        seen.append((None, value))
                    elif target[0] == "id":
                        seen.append((target[1], value))
                    else:
                        seen.append((panel_row[target[1]], value))
                asked = []
                for key, value in s.show_if:
                    found = smap.get(key)
                    asked.append((None if found is None else ids[id(found)], value))
                if seen != asked:
                    raise PackError(f"setting {n} ({s.key}): conditions differ from the map")
        ranges = self.sensitive[m["first_sensitive"] : m["first_sensitive"] + m["sensitive"]]
        if [(r["start"], r["end"]) for r in ranges] != [tuple(r) for r in smap.sensitive_ranges()]:
            raise PackError("the sensitive ranges differ from the map")
        classes = self.rf[m["first_rf"] : m["first_rf"] + m["rf"]]
        want_classes = []
        for kind, table in smap.rf_classes_by_kind.items():
            for number, info in table.items():
                prefix = info.get("prefix")
                entry = {"kind": KINDS.index(kind), "cls": number, "prefix": NONE16 if prefix is None else int(prefix)}
                if self.opt["text"]:
                    entry["name"] = info.get("name")
                want_classes.append(entry)
        got_classes = [
            {**c, **({"name": self._text(c["name"]) if c["name"] else None} if self.opt["text"] else {})} for c in classes
        ]
        if got_classes != want_classes:
            raise PackError("the device classes differ from the map")

    # ------------------------------------------------------------ C++ text

    def header(self, table_id: int) -> str:
        named = "\n".join(f"  {name} = {n + 1}," for n, name in enumerate(self.named))
        types = ", ".join(f"k{t.title().replace('_', '')} = {n}" for n, t in enumerate(TYPES))
        kinds = ", ".join(f"k{k.title()} = {n}" for n, k in enumerate(KINDS))
        structs = "\n\n".join(layout.declare() for layout in self.layouts.values())
        arrays = "\n".join(
            f"extern const {ctype} {name}[{max(1, len(items))}];\ninline constexpr uint32_t {name}Count = {len(items)};"
            for name, ctype, _, items in self.arrays
        )
        aliases, alias_rows, inputs = zone_alias_text()
        gate_ranges = ", ".join(f"{{0x{a:X}, 0x{b:X}}}" for a, b in self.gate_ranges)
        gate_indexes = ", ".join(f"0x{i:X}" for i in self.gate_indexes)
        return f"""// Generated by tools/mapgen/mapgen.py ({self.variant} variant). Do not edit.
// Packed from the pinned settings maps in third_party/visonic-maps.
#pragma once

#include <cstdint>

// 1: the tables hold setting labels, menu paths, option names and device class names.
#define VISONIC_MAP_HAS_TEXT {int(self.opt["text"])}

namespace visonic_map {{

inline constexpr uint16_t kFormatVersion = {FORMAT_VERSION};

using StrRef = {self.strref};  // offset into kStrings; 0 means no string

enum class Type : uint8_t {{ {types} }};
enum class Kind : uint8_t {{ {kinds} }};
inline constexpr uint8_t kTypeCount = {len(TYPES)};
inline constexpr uint8_t kKindCount = {len(KINDS)};

// Settings the firmware names at build time (today's entity list). 0 is "no name".
enum class Named : uint8_t {{
  kNotNamed = 0,
{named}
}};
inline constexpr uint8_t kNamedCount = {len(self.named)};

// Per-device sensor settings by a short name (tools/mapgen/facts.py ZONE_ALIASES, the one
// place they are written; the ESPHome schema reads the same list).
enum class ZoneAlias : uint8_t {{ {aliases}, kCount }};
inline constexpr uint8_t kZoneAliasCount = {len(facts.ZONE_ALIASES)};
struct ZoneAliasRow {{
  const char *text;
  bool is_switch;
  // The candidates in order; kNotNamed ends the list.
  Named named[{facts.ZONE_ALIAS_CANDIDATES}];
}};
inline constexpr ZoneAliasRow kZoneAliases[kZoneAliasCount] = {{
{alias_rows}
}};
// The inputs of one contact device: a write that would leave both at kContactInputOff is refused.
struct ContactInputs {{
  Named a;
  Named b;
}};
inline constexpr ContactInputs kContactInputs[] = {{{inputs}}};
inline constexpr uint32_t kContactInputsCount = {len(facts.CONTACT_INPUTS)};
inline constexpr uint8_t kContactInputOff = {facts.CONTACT_INPUT_OFF};

// The longest key, base key or menu path in these tables, and the widest setting, in bytes.
inline constexpr uint16_t kMaxNameBytes = {self.max_name_bytes};
inline constexpr uint16_t kMaxSettingBytes = {self.max_setting_bytes};

inline constexpr uint16_t kNone = 0xFFFF;
inline constexpr uint8_t kFlagSensitive = {FLAG_SENSITIVE};  // a code or another secret
inline constexpr uint8_t kFlagShow = {FLAG_SHOW};
inline constexpr uint8_t kFlagRecord = {FLAG_RECORD};  // device record field: changed by enrol and remove only
inline constexpr uint8_t kFlagNumbered = {FLAG_NUMBERED};  // the key has a number slot
inline constexpr uint16_t kRefRelative = 0x{REF_RELATIVE:X};  // condition target by position in the same device
inline constexpr uint8_t kB0Table = {B0_TABLE};
inline constexpr uint8_t kB0Verified = {B0_VERIFIED};

// Marks inside key and path templates.
inline constexpr char kMarkNumber = {ord(NUM)};
inline constexpr char kMarkKeyOpen = {ord(KEY_OPEN)};
inline constexpr char kMarkKeyClose = {ord(KEY_CLOSE)};
inline constexpr char kMarkBaseOpen = {ord(BASE_OPEN)};
inline constexpr char kMarkBaseClose = {ord(BASE_CLOSE)};
inline constexpr char kMarkPathPart = {ord(SEG)};

{structs}

// ---- The gate's constants. They hold for every panel and depend on no table, so they
// ---- are compile-time values: a build with no map at all still has them.

// The download code: two bytes that some maps do not list as a setting.
inline constexpr uint16_t kDownloadCodeAddr = 0x{facts.DOWNLOAD_CODE_ADDR:X};
inline constexpr uint16_t kDownloadCodeBytes = {facts.DOWNLOAD_CODE_BYTES};
// Address ranges that hold a code on every panel.
inline constexpr AddrRange kGateRanges[] = {{{gate_ranges}}};
inline constexpr uint32_t kGateRangesCount = {len(self.gate_ranges)};
// B0 setting indexes and table ids that hold a code, a password or a key. Ascending.
inline constexpr uint16_t kGateIndexes[] = {{{gate_indexes}}};
inline constexpr uint32_t kGateIndexesCount = {len(self.gate_indexes)};

// True when any byte of [addr, addr + nbytes) lies in a range of kGateRanges, and for
// every range that is not wholly inside the 16 bits of panel memory: an address or a
// length that does not fit, or a range that runs past the top. Such a range names
// memory inside the space once somebody cuts it down, so it is never let through.
constexpr bool gate_address(uint32_t addr, uint32_t nbytes) {{
  const uint64_t end = static_cast<uint64_t>(addr) + (nbytes != 0 ? nbytes : 1);
  if (end > 0x10000)
    return true;
  for (const AddrRange &range : kGateRanges) {{
    if (addr < range.end && range.start < end)
      return true;
  }}
  return false;
}}

// True when the B0 index or table id is in kGateIndexes.
constexpr bool gate_index(uint32_t index) {{
  for (const uint16_t listed : kGateIndexes) {{
    if (listed == index)
      return true;
  }}
  return false;
}}

// ---- The tables.

{arrays}
extern const char kStrings[{len(self.pool)}];
inline constexpr uint32_t kStringsSize = {len(self.pool)};

// Bytes of read-only data the tables take (the sum of all of them).
inline constexpr uint32_t kTableBytes = {self.sizes()["rodata_bytes"]};
// Changes whenever any table changes: lets a host tool tell which tables a firmware holds.
inline constexpr uint32_t kTableId = 0x{table_id:08X};

}}  // namespace visonic_map
"""

    def source(self, header_name: str) -> str:
        out = [
            f"// Generated by tools/mapgen/mapgen.py ({self.variant} variant). Do not edit.",
            "// Packed from the pinned settings maps in third_party/visonic-maps.",
            f'#include "{header_name}"',
            "",
            "namespace visonic_map {",
            "",
        ]
        for name, ctype, _, items in self.arrays:
            layout = self.layouts.get(ctype)
            cells = [layout.value(i) if layout else str(i) for i in items] or (["{}"] if layout else ["0"])
            out.append(f"const {ctype} {name}[{max(1, len(items))}] = {{")
            line = " "
            for cell in cells:
                if len(line) + len(cell) > 118:
                    out.append(line)
                    line = " "
                line += cell + ","
            out.append(line)
            out.append("};")
            out.append("")
        # the last zero of the pool is the one the literal adds by itself
        out.append(f"const char kStrings[{len(self.pool)}] =")
        line = ""
        for byte in self.pool[:-1]:
            plain = 0x20 <= byte <= 0x7E and byte not in b'"\\?'
            line += chr(byte) if plain else f"\\{byte:03o}"
            if len(line) > 100:
                out.append(f'  "{line}"')
                line = ""
        out.append(f'  "{line}";')
        out.append("")
        out.append("}  // namespace visonic_map")
        return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------- entry points


def build(
    maps: list[str] | tuple[str, ...] = DEFAULT_MAPS,
    *,
    variant: str = DEFAULT_VARIANT,
    name: str = TABLE_NAME,
    map_dir: str | Path = MAP_DIR,
    split_panel_runs: bool = True,
) -> dict[str, Any]:
    """Pack ``maps`` and return ``{"header": text, "source": text, "report": dict}``.

    Nothing is written. Raises ``PackError`` when a name is not a map, an input is not the
    pinned file, a map cannot be packed, or the packed form does not unpack to the resolved
    map. This is the call for a build system that places the two files itself (ESPHome
    codegen). An empty list gives tables with no map in them.
    """
    if variant not in VARIANTS:
        raise PackError(f"variant must be one of {', '.join(VARIANTS)}")
    names = list(dict.fromkeys(maps))
    problems = check_names(names, Path(map_dir))
    if problems:
        raise PackError(" ".join(problems))
    packer = Packer(variant, Path(map_dir), split_panel_runs)
    for map_name in names:
        packer.add_map(map_name)
    tables = packer.finish()
    for index, (_, smap, _) in enumerate(packer.loaded):
        tables.check(index, smap)
    source = tables.source(f"{name}.h")
    table_id = zlib.crc32(source.encode("utf-8"))
    report = tables.sizes()
    report["table_id"] = f"0x{table_id:08X}"
    report["format_version"] = FORMAT_VERSION
    report["map_names"] = [n for n, _, _ in packer.loaded]
    report["panels"] = [f"{m['panel_type']}/{m['revision']}" for m in tables.maps]
    report["settings_per_map"] = [m["settings"] for m in tables.maps]
    report["runs_per_map"] = [m["runs"] for m in tables.maps]
    report["template_rows_per_map"] = [sum(len(r.rows) for r in runs) for _, _, runs in packer.loaded]
    report["b0_routes_per_map"] = [m["b0"] for m in tables.maps]
    report["inputs_sha256"] = dict(sorted(packer.inputs.items()))
    return {"header": tables.header(table_id), "source": source, "report": report}


def zone_alias_text() -> tuple[str, str, str]:
    """The C++ of facts.ZONE_ALIASES and facts.CONTACT_INPUTS: enum members, table rows, pairs.

    Raises ``PackError`` when a row names a setting the `Named` enum does not have, has no
    candidate or too many, or an alias is not a lower-case identifier or appears twice.
    """
    named = set(facts.NAMED)
    seen: set[str] = set()
    members, rows = [], []
    for alias, _label, is_switch, names in facts.ZONE_ALIASES:
        if not re.fullmatch(r"[a-z][a-z0-9_]*", alias) or alias in seen:
            raise PackError(f"zone alias {alias!r} is not a lower-case identifier, or is listed twice")
        seen.add(alias)
        if not 1 <= len(names) <= facts.ZONE_ALIAS_CANDIDATES or any(n not in named for n in names):
            raise PackError(f"zone alias {alias!r}: 1 to {facts.ZONE_ALIAS_CANDIDATES} candidates, each in facts.NAMED")
        members.append("k" + "".join(part.title() for part in alias.split("_")))
        cells = [f"Named::{n}" for n in names] + ["Named::kNotNamed"] * (facts.ZONE_ALIAS_CANDIDATES - len(names))
        rows.append(f'    {{"{alias}", {"true" if is_switch else "false"}, {{{", ".join(cells)}}}}},')
    pairs = []
    for a, b in facts.CONTACT_INPUTS:
        if a not in named or b not in named:
            raise PackError(f"contact inputs {a}, {b}: each must be in facts.NAMED")
        pairs.append(f"{{Named::{a}, Named::{b}}}")
    if members:
        members[0] += " = 0"
    return ", ".join(members), "\n".join(rows), ", ".join(pairs)


def write_if_changed(path: Path, text: str) -> bool:
    """Write a file only when its content differs, so an unchanged table is not compiled again."""
    if path.is_file() and path.read_text(encoding="utf-8") == text:
        return False
    path.write_text(text, encoding="utf-8")
    return True


def report_text(report: dict[str, Any]) -> str:
    return json.dumps(report, indent=1) + "\n"


def generate(maps: list[str] | tuple[str, ...], out_dir: str | Path, *, name: str = TABLE_NAME, **options: Any) -> dict[str, Any]:
    """``build`` and write ``<name>.h``, ``<name>.cpp`` and ``<name>.size.json`` to ``out_dir``.

    Returns the size report. ``options`` are those of ``build``.
    """
    built = build(maps, name=name, **options)
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    write_if_changed(out / f"{name}.h", built["header"])
    write_if_changed(out / f"{name}.cpp", built["source"])
    write_if_changed(out / f"{name}.size.json", report_text(built["report"]))
    return built["report"]


def summary(report: dict[str, Any]) -> str:
    return (
        f"{report['variant']}: {report['maps']} map(s) [{', '.join(report['map_names']) or 'none'}], "
        f"{report['settings']} settings, {report['tables']['kRows']['entries']} rows, "
        f"{report['rodata_bytes']} bytes of tables, id {report['table_id']}"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Pack panel settings maps into const C++ tables.")
    parser.add_argument("maps", nargs="*", help="map names, for example pmax_8_63. 'all' packs every map. None gives empty tables")
    parser.add_argument("--out-dir", help="where to write the three files")
    parser.add_argument("--variant", choices=list(VARIANTS), default=DEFAULT_VARIANT)
    parser.add_argument("--name", default=TABLE_NAME, help="file name stem of the output")
    parser.add_argument("--map-dir", default=str(MAP_DIR), help="the pinned map directory (it needs SHA256SUMS beside it)")
    parser.add_argument("--one-panel-run", action="store_true", help="do not cut panel settings at menu table borders")
    parser.add_argument("--list", action="store_true", help="print the map names that can be packed and stop")
    args = parser.parse_args(argv)
    map_dir = Path(args.map_dir)
    if args.list:
        print("\n".join(available_maps(map_dir)))
        return 0
    if not args.out_dir:
        parser.error("--out-dir is required")
    names = args.maps
    if names == ["all"]:
        names = available_maps(map_dir)
    try:
        report = generate(
            names,
            args.out_dir,
            variant=args.variant,
            name=args.name,
            map_dir=map_dir,
            split_panel_runs=not args.one_panel_run,
        )
    except (PackError, resolver.ChainError, OSError, ValueError) as err:
        print(f"mapgen: {err}", file=sys.stderr)
        return 1
    print(summary(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

# Mirrors the reference tree's settings map loader.
"""Read a panel settings map from third_party/visonic-maps and resolve its parent chain.

This is the build-time reader of the table generator. It does not import the reference
integration. `tests/test_reference.py` proves that it gives the same result as the
reference loader for every map in the pinned directory.

A map file is either a full map (it has "settings") or an overlay: it names a parent with
"extends" and lists rows to remove, rows to change and rows to add. A parent may be an
overlay too. Standard library only, so any Python that runs ESPHome can run it.
"""

from __future__ import annotations

import gzip
import json
import re
from pathlib import Path
from typing import Any

MAX_CHAIN = 64
_BARE_NAME = re.compile(r"[a-z0-9_]{1,64}")
_OVERLAY_ONLY = ("extends", "remove", "change", "add")
_TRAILING_NUMBER = re.compile(r"[+_ ]\d+$")


class ChainError(ValueError):
    """A parent is missing, a name is not a bare name, or the chain loops."""


# ---------------------------------------------------------------------------- the chain


def read_json(path: Path) -> Any:
    opener = gzip.open if path.name.endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8") as handle:
        return json.load(handle)


def row_ids(rows: list[dict[str, Any]]) -> list[str]:
    """How an overlay names a row of its parent: the key, then key#2, key#3 for repeats."""
    count: dict[str, int] = {}
    out = []
    for row in rows:
        key = row["key"]
        count[key] = count.get(key, 0) + 1
        out.append(key if count[key] == 1 else f"{key}#{count[key]}")
    return out


def apply_overlay(parent: dict[str, Any], overlay: dict[str, Any]) -> dict[str, Any]:
    """The full map that `overlay` describes on top of the resolved `parent`.

    Removes and changes come first and keep the parent's order. Then each add block is put
    in at its index, in the order listed. Any other key of the overlay replaces the parent's.
    """
    rows = parent["settings"]
    position = {ident: n for n, ident in enumerate(row_ids(rows))}

    def find(ident: Any) -> int:
        if not isinstance(ident, str) or ident not in position:
            raise ChainError(f"the overlay names a row its parent does not have: {ident!r}")
        return position[ident]

    gone = {find(ident) for ident in overlay.get("remove") or ()}
    edits: dict[int, dict[str, Any]] = {}
    for entry in overlay.get("change") or ():
        if not (isinstance(entry, list) and len(entry) == 2 and isinstance(entry[0], list)):
            raise ChainError("a change entry is [[id, ...], {field: value}]")
        idents, fields = entry
        if not isinstance(fields, dict) or "key" in fields:
            raise ChainError("a change is an object and may not change the key")
        for ident in idents:
            n = find(ident)
            edits[n] = {**edits.get(n, {}), **fields}
    if gone & edits.keys():
        raise ChainError("the overlay removes and changes the same row")

    out = [({**row, **edits[n]} if n in edits else row) for n, row in enumerate(rows) if n not in gone]
    for block in overlay.get("add") or ():
        if not (isinstance(block, list) and len(block) == 2 and isinstance(block[0], int)):
            raise ChainError("an add entry is [index, [rows]]")
        at, new_rows = block
        if not 0 <= at <= len(out) or not isinstance(new_rows, list):
            raise ChainError(f"add index {at} is out of range")
        for offset, row in enumerate(new_rows):
            if not isinstance(row, dict):
                raise ChainError("an added row must be an object")
            if "from" in row:
                # A copy with some fields replaced: of a parent row by id, or of the row
                # just before this one in the result (-1).
                origin = row["from"]
                if origin == -1 and at + offset > 0:
                    model = out[at + offset - 1]
                elif isinstance(origin, str):
                    model = rows[find(origin)]
                else:
                    raise ChainError(f"'from' must be a row id or -1, got {origin!r}")
                row = {**model, **{k: v for k, v in row.items() if k != "from"}}
            if not isinstance(row.get("key"), str):
                raise ChainError("an added row needs a key")
            out.insert(at + offset, row)

    result = {k: v for k, v in parent.items() if k != "settings"}
    for key, value in overlay.items():
        if key not in _OVERLAY_ONLY and key != "settings":
            result[key] = value
    result["settings"] = out
    return result


def parent_file(map_dir: Path, name: Any) -> Path:
    if not isinstance(name, str) or not _BARE_NAME.fullmatch(name):
        raise ChainError(f"'extends' must be a bare map name, got {name!r}")
    for suffix in (".json", ".json.gz"):
        candidate = map_dir / f"{name}{suffix}"
        if candidate.is_file():
            return candidate
    raise ChainError(f"parent map {name!r} is missing from {map_dir}")


def resolve(path: Path) -> tuple[dict[str, Any], list[Path]]:
    """The full map in `path` as plain data, and the files it was built from, leaf first."""
    path = Path(path)
    chain = [path]
    documents = []
    current = path
    while True:
        data = read_json(current)
        if not isinstance(data, dict):
            raise ValueError(f"{current} is not a settings map")
        documents.append(data)
        if "extends" not in data:
            break
        if "settings" in data:
            raise ChainError(f"{current} has both 'extends' and 'settings'")
        if len(chain) > MAX_CHAIN:
            raise ChainError(f"{path}: more than {MAX_CHAIN} parents")
        current = parent_file(path.parent, data["extends"])
        if current in chain:
            raise ChainError(f"{path}: the chain loops at {current.name}")
        chain.append(current)
    full = documents.pop()
    if not isinstance(full.get("settings"), list):
        raise ValueError(f"{chain[-1]} is not a settings map")
    for overlay in reversed(documents):
        full = apply_overlay(full, overlay)
    return full, chain


# ---------------------------------------------------------------------------- the loaded map


def squash(text: str) -> str:
    """Text with every whitespace character taken out."""
    return "".join(str(text).split())


def _label_form(text: str) -> str:
    return " ".join(str(text).split()).casefold()


class Setting:
    """One row of a resolved map. Two settings are equal only when they are the same object."""

    __slots__ = (
        "key", "label", "path", "type", "addr", "bits", "bitoff", "options", "min", "max",
        "show", "sensitive", "show_if", "base", "device", "rf_class_addr",
    )  # fmt: skip

    def __init__(self, row: dict[str, Any], options: dict[int, str] | None, device: dict[str, Any] | None) -> None:
        self.key: str = row["key"]
        self.label: str = row.get("label") or ""
        self.path: tuple[str, ...] = tuple(row.get("path") or ())
        self.type: str = row["type"]
        self.addr = int(row["addr"])
        self.bits = int(row["bits"])
        self.bitoff = int(row.get("bitoff") or 0)
        self.options = options
        self.min = row.get("min")
        self.max = row.get("max")
        self.show = bool(row.get("show", True))
        self.sensitive = bool(row.get("sensitive", False))
        self.show_if: tuple[tuple[str, int], ...] = tuple((k, int(v)) for k, v in (row.get("show_if") or ()))
        self.base: str = row.get("base") or row["key"].strip()
        self.device = device
        self.rf_class_addr = row.get("rf_class_addr")
        # The field "default" is never read here: for code settings it holds factory digits.

    @property
    def nbytes(self) -> int:
        return max(1, (self.bitoff + self.bits + 7) // 8)

    @property
    def end(self) -> int:
        return self.addr + self.nbytes


class SettingsMap:
    """Every setting of one panel type and revision, in the order of the resolved map."""

    def __init__(self, data: dict[str, Any], chain: list[Path] | None = None) -> None:
        self.panel_type = data.get("panel_type")
        self.revision = data.get("revision")
        self.chain = list(chain or [])

        shared_options: dict[tuple, dict[int, str]] = {}
        shared_devices: dict[tuple[str, int], dict[str, Any]] = {}
        rows = []
        for row in data["settings"]:
            options = None
            raw_options = row.get("options")
            if raw_options:
                ident = tuple(raw_options.items())
                if ident not in shared_options:
                    shared_options[ident] = {int(k): v for k, v in raw_options.items()}
                options = shared_options[ident]
            device = None
            raw_device = row.get("device")
            if raw_device:
                ident = (raw_device["kind"], int(raw_device["number"]))
                if ident not in shared_devices:
                    shared_devices[ident] = {"kind": ident[0], "number": ident[1]}
                device = shared_devices[ident]
            rows.append(Setting(row, options, device))
        self.settings: tuple[Setting, ...] = tuple(rows)

        # A key can occur twice. A lookup gives the first one.
        self._first: dict[str, Setting] = {}
        self._devices: dict[tuple[str, int], list[Setting]] = {}
        for s in self.settings:
            self._first.setdefault(s.key, s)
            if s.device is not None:
                self._devices.setdefault((s.device["kind"], s.device["number"]), []).append(s)
        # Some keys carry stray whitespace. A lookup without it must still find them,
        # unless a key that is spelled that way exists.
        self._squashed: dict[str, Setting] = {}
        for s in self.settings:
            tight = squash(s.key)
            if tight != s.key and tight not in self._first:
                self._squashed.setdefault(tight, s)

        # Device classes: class byte -> prefix and name, per device kind. "rf_classes" is
        # the zone table and wins over a "zone" entry of the per-kind object.
        zone_classes = {int(k): dict(v) for k, v in (data.get("rf_classes") or {}).items()}
        self.rf_classes_by_kind: dict[str, dict[int, dict[str, Any]]] = {
            kind: {int(k): dict(v) for k, v in table.items()}
            for kind, table in (data.get("rf_classes_by_kind") or {}).items()
        }
        self.rf_classes_by_kind["zone"] = zone_classes
        self._ranges: list[tuple[int, int]] | None = None

    @classmethod
    def load(cls, path: str | Path) -> "SettingsMap":
        data, chain = resolve(Path(path))
        return cls(data, chain)

    # ---- lookups

    def get(self, key: str) -> Setting | None:
        found = self._first.get(key)
        if found is None and isinstance(key, str):
            tight = squash(key)
            found = self._first.get(tight) or self._squashed.get(tight)
        return found

    def device_numbers(self, kind: str) -> list[int]:
        return sorted(number for k, number in self._devices if k == kind)

    def for_device(self, kind: str, number: int) -> list[Setting]:
        return list(self._devices.get((str(kind).lower(), int(number)), ()))

    def device_setting(self, kind: str, number: int, name: str) -> Setting:
        """One setting of a device by base key, key or label. The first rule that fits
        exactly one setting wins. KeyError for none, ValueError when a rule fits several."""
        items = self._devices.get((str(kind).lower(), int(number)))
        if not items:
            raise KeyError(f"no {kind} {number}")
        name = str(name)
        tight = squash(name)
        rules = (
            lambda s: s.base == name or s.key == name,
            lambda s: squash(s.base) == tight or squash(s.key) == tight,
            lambda s: squash(s.base).casefold() == tight.casefold(),
            lambda s: _TRAILING_NUMBER.sub("", s.base).casefold() == tight.casefold(),
            lambda s: _label_form(s.label) == _label_form(name),
        )
        for rule in rules:
            hits = [s for s in items if rule(s)]
            if len(hits) == 1:
                return hits[0]
            if hits:
                raise ValueError(f"{name!r} fits several settings of {kind} {number}")
        raise KeyError(f"{kind} {number} has no setting {name!r}")

    def zone(self, name: str, zone: int) -> Setting:
        return self.device_setting("zone", zone, name)

    # ---- the bytes that hold codes

    def sensitive_ranges(self) -> list[tuple[int, int]]:
        """Merged (start, one past the end) ranges of every setting flagged sensitive."""
        if self._ranges is None:
            merged: list[list[int]] = []
            for start, end in sorted((s.addr, s.end) for s in self.settings if s.sensitive):
                if merged and start <= merged[-1][1]:
                    merged[-1][1] = max(merged[-1][1], end)
                else:
                    merged.append([start, end])
            self._ranges = [(a, b) for a, b in merged]
        return list(self._ranges)

    def is_sensitive(self, addr: int, nbytes: int = 1) -> bool:
        low, high = int(addr), int(addr) + max(1, int(nbytes))
        return any(low < end and start < high for start, end in self.sensitive_ranges())

#!/usr/bin/env python3
"""Write what the reference integration says about every setting of some maps.

    python3 -B tools/mapgen/expect.py pmax_8_63 [more maps] --out FILE

Test time only. The native test `tests/native/test_map.cpp` reads the file and asks the C++
lookup the same questions, so the generated table and the lookup are compared with the
reference loader and engine, row by row. The answers come from the reference tree and its
own map files, not from this tool's resolver. The run fails when the tree is missing.

The file is the repo's fixture format: JSON Lines, flat objects, at most 24 fields a line.
It is build output and is not committed. Line kinds, by `q` (`m` is the map's position):

    map    name, ptype, rev, settings
    row    one setting: every field the table holds for it
    text   its label, menu path and option names (lists joined by a line feed)
    acc    is it a secret, and the route to it (with and without unproven indexes)
    key    a key as somebody might type it -> the id it finds, or -1
    dev    a device -> the ids of its settings
    sens   an address span -> inside the map's sensitive ranges, and refused by the gate
    idx    a B0 index -> refused
    name   a build-time name and a zone -> id
    rfp    a device kind and an enrolment prefix -> class byte
    rfc    a device kind and a class byte -> prefix and name
    chk    a value for a setting -> ok, secret, record, unsupported or bad, and the bytes.
           `by_name` marks text that is not a number: the name of an option, or nothing
    dec    bytes of a setting -> the decoded value
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import mapgen  # noqa: E402
import reference  # noqa: E402

facts = mapgen.facts

KINDS = mapgen.KINDS
MAX_FIELDS = 24


def squash(text: str) -> str:
    return "".join(text.split())


class Asker:
    """The reference loader and engine for one map."""

    def __init__(self, loader: Any, engine: Any, map_dir: Path, name: str, index: int) -> None:
        self.loader, self.engine, self.name, self.m = loader, engine, name, index
        self.smap = loader.SettingsMap.load(map_dir / f"{name}.json")
        self.ids = {id(s): n for n, s in enumerate(self.smap.settings)}
        # An engine that is never opened: only its routing and secrecy rules are used.
        self.eng = engine.PanelConfigEngine("127.0.0.1", 9, map_dir=map_dir)
        loaded = self.eng._load_maps(self.smap.panel_type, self.smap.revision)  # noqa: SLF001
        self.eng._map, self.eng._index = self.smap, loaded[1]  # noqa: SLF001
        self.named = self._names()
        self.lines: list[dict[str, Any]] = []

    def _names(self) -> dict[int, int]:
        """id(setting) -> number of its build-time name, worked out from the entity rules."""
        out: dict[int, int] = {}
        smap = self.smap
        for number, name in enumerate(facts.NAMED, 1):
            found = smap.get(name)
            if found is not None and found.device is None and squash(found.key) == name:
                out[id(found)] = number
            for zone in smap.device_numbers("zone"):
                hits = [s for s in smap.for_zone(zone) if squash(s.base) == name]
                if name in facts.ZONE_BASICS:
                    try:
                        hits = [smap.zone(name, zone)]
                    except (KeyError, ValueError):
                        pass
                for s in hits:
                    out[id(s)] = number
        return out

    def add(self, q: str, **fields: Any) -> None:
        line = {"q": q, "m": self.m, **{k: v for k, v in fields.items() if v is not None}}
        if len(line) > MAX_FIELDS:
            raise SystemExit(f"expect: a {q} line has {len(line)} fields, the reader takes {MAX_FIELDS}")
        self.lines.append(line)

    def id_of(self, setting: Any) -> int:
        return -1 if setting is None else self.ids[id(setting)]

    # ------------------------------------------------------------ per setting

    def rows(self, with_text: bool) -> None:
        smap, eng = self.smap, self.eng
        self.add("map", name=self.name, ptype=smap.panel_type, rev=smap.revision, settings=len(smap.settings))
        for n, s in enumerate(smap.settings):
            asked = []
            for key, value in s.show_if:
                target = smap.get(key)
                asked.append(f"{'?' if target is None else self.ids[id(target)]}:{value}")
            self.add(
                "row", id=n, type=s.type, addr=s.addr, bits=s.bits, bitoff=s.bitoff, nbytes=s.nbytes, end=s.end,
                partial=s.partial, kind=s.kind or "", number=s.number or 0, sensitive=s.sensitive, show=s.show,
                rfc=s.rf_class_addr or 0, min=s.min, max=s.max, named=self.named.get(id(s), 0),
                record=bool(self.engine._RECORD_FIELD.search(s.base)), writable=s.writable,  # noqa: SLF001
                options=",".join(str(v) for v in (s.options or {})), key=s.key, base=s.base, show_if=",".join(asked),
            )  # fmt: skip
            if with_text:
                self.add("text", id=n, label=s.label, path="\n".join(s.path), olabels="\n".join((s.options or {}).values()))
            routes = []
            for trust in (False, True):
                eng._trust_unverified = trust  # noqa: SLF001
                routes.append(eng._route(s) or ("none", 0, 0))  # noqa: SLF001
            eng._trust_unverified = False  # noqa: SLF001
            self.add(
                "acc", id=n, secret=eng._secret(s), route=routes[0][0], index=routes[0][1], element=routes[0][2],  # noqa: SLF001
                route_u=routes[1][0], index_u=routes[1][1], element_u=routes[1][2],
            )  # fmt: skip

    # ------------------------------------------------------------ lookups

    def keys(self) -> None:
        smap = self.smap
        keys = list(dict.fromkeys(s.key for s in smap.settings))
        tried: set[str] = set()

        def ask(key: str) -> None:
            if key in tried or any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in key):
                return
            tried.add(key)
            self.add("key", key=key, id=self.id_of(smap.get(key)))

        for key in keys:
            ask(key)
        for n, key in enumerate(keys):
            ask(squash(key))
            if n % 5 == 0:
                for other in (f" {key}", f"{key} ", key[: len(key) // 2] + " " + key[len(key) // 2 :], key.lower(), key + "0", key[:-1]):
                    ask(other)
            digits = [i for i, ch in enumerate(key) if ch.isdigit()]
            if digits and n % 3 == 0:
                last = digits[-1]
                start = last
                while start > 0 and key[start - 1].isdigit():
                    start -= 1
                number = int(key[start : last + 1])
                head, tail = key[:start], key[last + 1 :]
                # a leading zero, off the step, far past the last device, no number, a sign, twice
                for other in (f"{head}0{number}{tail}", f"{head}{number + 5}{tail}", f"{head}{number + 7}{tail}",
                              f"{head}{number * 10 + 7000}{tail}", f"{head}{tail}", f"{head}-{number}{tail}",
                              f"{head}{number}{number}{tail}"):  # fmt: skip
                    ask(other)
        for key in ("", " ", "EE_", "NO_SUCH_KEY", "EE_ZONE_TYPE", "EE_ZONE_TYPE+", "EE_ZONE_TYPE+64", "EE_ZONE_TYPE+ 12", "x" * 300):
            ask(key)

    def devices(self) -> None:
        smap = self.smap
        for kind in KINDS[1:]:
            numbers = smap.device_numbers(kind)
            for number in [*numbers, 0, (max(numbers) + 1) if numbers else 1, 200]:
                found = smap.for_device(kind, number) if number else []
                self.add("dev", kind=kind, number=number, ids=",".join(str(self.ids[id(s)]) for s in found))
        self.add("dev", kind="", number=0, ids=",".join(str(n) for n, s in enumerate(smap.settings) if s.device is None))
        zones = smap.device_numbers("zone")
        ids: dict[tuple[int, int], int] = {}
        for s in smap.settings:
            number = self.named.get(id(s))
            if number:
                ids.setdefault((number, s.number or 0), self.ids[id(s)])
        for number in range(len(facts.NAMED) + 2):
            for zone in [0, *zones, (max(zones) + 1) if zones else 1]:
                self.add("name", name=number, zone=zone, id=ids.get((number, zone), -1))
        for kind, table in smap.rf_classes_by_kind.items():
            prefixes = {info.get("prefix") for info in table.values() if info.get("prefix")}
            for prefix in sorted(prefixes | {"000", "104", "999", "555"}):
                found = smap.rf_class_for_prefix(prefix, kind)
                self.add("rfp", kind=kind, prefix=int(prefix), cls=-1 if found is None else found)
            for cls in sorted({*table, 0, 255}):
                info = smap.rf_class_info(cls, kind)
                prefix = None if info is None else info.get("prefix")
                self.add("rfc", kind=kind, cls=cls, known=info is not None, prefix=-1 if prefix is None else int(prefix),
                         cname=None if info is None else info.get("name"))  # fmt: skip

    def gate(self) -> None:
        smap = self.smap
        code = self.engine.DOWNLOAD_CODE_ADDR
        spans = {(s.addr, s.nbytes) for s in smap.settings}
        for start, end in smap.sensitive_ranges():
            spans |= {(start - 1, 1), (start, 1), (end - 1, 1), (end, 1), (start - 1, 2), (end - 1, 2), (end, 2), (start - 2, 2), (start, 0)}
        spans |= {(0, 1), (0, 0), (0, 0xFFFF), (0xFFFF, 1), (code, 2), (code, 0), (code - 1, 1), (code + 1, 1), (code + 2, 1), (code - 1, 2), (code - 2, 2)}
        for addr, count in sorted(a for a in spans if a[0] >= 0):
            in_map = smap.is_sensitive(addr, count)
            # The reference masks the map's ranges and these two bytes, always.
            self.add("sens", addr=addr, n=count, sensitive=in_map, secret=in_map or (addr < code + 2 and code < addr + max(1, count)))
        if self.m == 0:
            for index in range(0x150):
                refused = True
                try:
                    self.engine.PanelConfigEngine._check_index(index, self.engine.PanelConfigError)  # noqa: SLF001
                    refused = False
                except self.engine.PanelConfigError:
                    pass
                self.add("idx", index=index, secret=refused)

    # ------------------------------------------------------------ values

    def _check(self, n: int, s: Any, value: Any, allow: bool) -> None:
        """What a write must give: the engine's refusals first, then the loader's own answer."""
        fields: dict[str, Any] = {"id": n, "allow": allow}
        if isinstance(value, bool):
            fields.update(v_kind="bool", v_bool=value)
        elif isinstance(value, int):
            if not -(2**63) <= value < 2**63:
                return
            fields.update(v_kind="int", v_int=value)
        else:
            if any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in value):
                return
            fields.update(v_kind="str", v_str=value)
        if self.eng._secret(s) and not allow:  # noqa: SLF001
            verdict = "secret"
        elif self.engine._RECORD_FIELD.search(s.base):  # noqa: SLF001
            verdict = "record"
        else:
            try:
                fields["x_raw"] = self.smap.encode(s, value, bytes(s.nbytes)).hex()
                verdict = "ok"
            except NotImplementedError:
                verdict = "unsupported"
            except ValueError:
                verdict = "bad"
        if isinstance(value, str) and s.type in ("BYTE", "BITS", "BYTES"):
            # Text that is not a number is the name of an option, to the reference and to
            # the port. A build without display text holds no names: the line says so, and
            # there the port must refuse what the reference accepts by name.
            if not self.loader._INT_TEXT.fullmatch(value.strip()):  # noqa: SLF001
                fields["by_name"] = True
        self.add("chk", x=verdict, **fields)

    def _names_of(self, n: int, s: Any) -> None:
        """Options given by their text, the ways a person might type them."""
        labels = list((s.options or {}).values())
        if not labels or s.type not in ("BYTE", "BITS", "BYTES"):
            return
        # Every setting: its first and last option by their exact text. Every seventh
        # setting: each option, in the forms below.
        chosen = labels[:24] if n % 7 == 0 else list(dict.fromkeys([labels[0], labels[-1]]))
        tried: set[str] = set()

        def ask(text: str) -> None:
            if text not in tried:
                tried.add(text)
                self._check(n, s, text, False)

        for label in chosen:
            ask(label)
            if n % 7:
                continue
            ask(label.upper())
            ask("  " + "   ".join(label.lower().split()) + " ")
            bare = self.loader._ORDINAL.sub("", label.strip())  # noqa: SLF001
            if bare != label.strip():
                ask(bare)
                ask(bare.swapcase())
            ask(label + "x")
            ask(label[:-1])
            words = label.split()
            if len(words) > 1:
                ask("".join(words))  # the spaces inside a name are part of it
                ask(words[0])
        if n % 7 == 0:
            for text in ("no such option", ".", "1.", "x1", "0 x", "one"):
                ask(text)

    def values(self) -> None:
        smap = self.smap
        for n, s in enumerate(smap.settings):
            secret = self.eng._secret(s)  # noqa: SLF001
            top = 1 << min(s.bits, 33)
            numbers = {-1, 0, 1, 2, top - 1, top, top + 1, 255, 256, 65535, 65536}
            if s.min is not None:
                numbers |= {s.min - 1, s.min, s.max, s.max + 1}
            for v in list(s.options or {})[:40]:
                numbers |= {v - 1, v, v + 1}
            for value in sorted(numbers):
                self._check(n, s, value, False)
            if n % 4 == 0:
                for value in (True, False, " 1 ", "0x1", "+0", "-1", "1x", ""):
                    self._check(n, s, value, False)
            self._names_of(n, s)
            if secret:
                for value in (0, 1, top - 1, top):
                    self._check(n, s, value, True)
            width = s.nbytes * 2
            if s.type == "CODE":
                # made-up digit strings: around the width, a letter, the range ends
                for text in ("0" * width, "9" * width, "0" * (width - 1), "0" * (width + 1), "0" * (width - 1) + "a", "", "5" * width, " " + "1" * width + " "):
                    self._check(n, s, text, True)
                for value in (0, 7, 10**width - 1, 10**width, -1):
                    self._check(n, s, value, True)
            if s.type in ("CODE_HEX", "ACCOUNT"):
                for text in ("0" * width, "f" * width, "A" * width, "0" * (width - 1), "0" * (width + 1), "g" * width, ""):
                    self._check(n, s, text, True)
            if s.type == "STRING":
                for text in ("", "A", "x" * (s.nbytes - 1), "x" * s.nbytes, "a b~", "a\x7fb"):
                    self._check(n, s, text, True)
            if s.type == "TIME":
                for text in ("00:00", "23:59", "24:00", "12:60", " 7 : 5 ", "7", "123:00", "ab:cd", ""):
                    self._check(n, s, text, True)
            if s.type in ("RFID", "PHONE", "PIN", "IP_STRING") and n % 8 == 0:
                self._check(n, s, "0" * width, True)

            # Decode: made-up bytes in a few patterns. Never a value from a panel.
            if n % 3 == 0 or s.type not in ("BYTE", "BITS"):
                size = s.nbytes
                patterns = [bytes(size), b"\xff" * size, bytes((17 * (i + 1)) & 0xFF for i in range(size)),
                            bytes([0x12, 0x34, 0x56, 0x78, 0x90] * 13)[:size], bytes(size + 1)]  # fmt: skip
                if s.type == "STRING":
                    patterns += [b"Hall  ".ljust(size, b"\x00")[:size], (b"Ab" + b"\xff" * size)[:size], (b"A\x80\xfeB \x00C" + bytes(size))[:size]]
                for raw in patterns:
                    fields: dict[str, Any] = {"id": n, "raw": raw.hex()}
                    try:
                        value = smap.decode(s, raw)
                        if isinstance(value, int):
                            if value >= 2**63:
                                continue
                            fields.update(x_ok=True, x_kind="int", x_int=value)
                        else:
                            if any(ord(ch) < 0x20 for ch in value):
                                continue
                            fields.update(x_ok=True, x_kind="str", x_str=value)
                    except NotImplementedError:
                        fields.update(x_ok=False, x_why="unsupported")
                    except ValueError:
                        fields.update(x_ok=False, x_why="bad")
                    self.add("dec", **fields)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("maps", nargs="+")
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    try:
        commit = reference.guard()
    except reference.ReferenceError_ as err:
        print(f"expect: {err}", file=sys.stderr)
        return 1
    before = reference.pyc_files()
    loader, engine = reference.load()
    map_dir = reference.PANEL_CONFIG / "maps"
    body: list[dict[str, Any]] = []
    for index, name in enumerate(dict.fromkeys(args.maps)):
        asker = Asker(loader, engine, map_dir, name, index)
        asker.rows(with_text=True)
        asker.keys()
        asker.devices()
        asker.gate()
        asker.values()
        body += asker.lines
    if reference.pyc_files() != before:
        print("expect: the run changed bytecode files in the reference tree", file=sys.stderr)
        return 1
    head = {"schema": 1, "kind": "map_expect", "oracle_tag": reference.TAG, "oracle_commit": commit,
            "maps": ",".join(dict.fromkeys(args.maps)), "count": len(body),
            "derived_from": "outputs of the reference Python tree at the oracle tag"}  # fmt: skip
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", encoding="ascii", newline="\n") as handle:
        handle.write(json.dumps(head) + "\n")
        for line in body:
            handle.write(json.dumps(line, ensure_ascii=True) + "\n")
    print(f"expect: {len(body)} lines for {head['maps']} written to {mapgen.display_path(out)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

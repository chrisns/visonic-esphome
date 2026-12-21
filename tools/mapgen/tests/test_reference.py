#!/usr/bin/env python3
"""The generator's inputs, its resolver and its pinned facts against the reference integration.

    python3 -B tools/mapgen/tests/test_reference.py

Needs the reference tree at tag esphome-port-oracle-1 (see tools/mapgen/reference.py). It
fails when the tree is missing: a silent skip would leave the port unproven. It writes
nothing into that tree, and its last test shows that.
"""

from __future__ import annotations

import hashlib
import io
import multiprocessing
import sys
import tarfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import mapgen  # noqa: E402
import reference  # noqa: E402

facts, resolver = mapgen.facts, mapgen.resolver

MAP_DIR = mapgen.MAP_DIR
# The maps that list no setting at the download code address. Only the gate's constant
# protects those two bytes there.
NO_DOWNLOAD_CODE_ROW = ["pmax_7_21", "pmax_7_34", "pmax_7_5", "pmax_7_52", "pmax_7_7", "pmax_8_117", "pmax_8_92"]

_PYC_BEFORE: list[str] = []
_COMMIT = ""


def setUpModule() -> None:
    global _COMMIT
    _COMMIT = reference.guard()
    _PYC_BEFORE.extend(reference.pyc_files())


def setting_fields(s) -> tuple:
    device = (s.device["kind"], s.device["number"]) if s.device else None
    options = None if s.options is None else list(s.options.items())
    return (s.key, s.label, tuple(s.path), s.type, s.addr, s.bits, s.bitoff, options, s.min, s.max, s.show,
            s.sensitive, tuple(s.show_if), s.base, device, s.rf_class_addr, s.nbytes, s.end)  # fmt: skip


class PinnedCopy(unittest.TestCase):
    def test_every_pinned_file_is_the_file_at_the_tag(self) -> None:
        archive = reference.git("archive", "--format=tar", reference.TAG, reference.MAPS_IN_TREE, text=False)
        at_tag = {}
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
            for member in tar.getmembers():
                if member.isfile():
                    at_tag[Path(member.name).name] = hashlib.sha256(tar.extractfile(member).read()).hexdigest()
        here = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in MAP_DIR.iterdir() if p.is_file()}
        self.assertEqual(here, at_tag)
        self.assertEqual(mapgen.load_manifest(MAP_DIR), at_tag)
        self.assertEqual(len(at_tag), 310)

    def test_the_readme_names_the_commit(self) -> None:
        text = (MAP_DIR.parent / "README.md").read_text(encoding="utf-8")
        self.assertIn(_COMMIT, text)
        self.assertIn(reference.TAG, text)


def same(got, want, what) -> None:
    if got != want:
        raise AssertionError(f"{what}: {str(got)[:200]!r} is not {str(want)[:200]!r}")


def compare_one_map(name: str) -> tuple[int, int]:
    """One map through this tool's resolver and through the reference loader.

    The chain, every field of every setting, and every lookup the generator uses. Returns
    how many settings and how many lookups were compared. Runs in a worker process.
    """
    loader, _ = reference.load()
    ref_dir = reference.PANEL_CONFIG / "maps"
    # 1. The resolved document, as plain data. Ours from the pinned copy, theirs from their tree.
    want_doc = loader.resolve_map(ref_dir / f"{name}.json")
    got_doc, chain = resolver.resolve(MAP_DIR / f"{name}.json")
    same(got_doc == want_doc, True, f"{name}: the resolved document")
    want_chain = [p.name for p in loader._resolve(ref_dir / f"{name}.json")[1]]  # noqa: SLF001
    same([p.name for p in chain], want_chain, f"{name}: the chain")

    # 2. The loaded model.
    want = loader.SettingsMap.load(ref_dir / f"{name}.json")
    got = resolver.SettingsMap.load(MAP_DIR / f"{name}.json")
    same((got.panel_type, got.revision), (want.panel_type, want.revision), f"{name}: panel")
    same(len(got.settings), len(want.settings), f"{name}: number of settings")
    want_id = {id(s): n for n, s in enumerate(want.settings)}
    got_id = {id(s): n for n, s in enumerate(got.settings)}
    for n, (a, b) in enumerate(zip(got.settings, want.settings)):
        same(setting_fields(a), setting_fields(b), f"{name}: setting {n}")
    lookups = 0

    # 3. Lookups by key: as written, without whitespace, and some that must miss.
    def same_key(key: str) -> None:
        a, b = got.get(key), want.get(key)
        same(None if a is None else got_id[id(a)], None if b is None else want_id[id(b)], f"{name}: get({key!r})")

    keys = list(dict.fromkeys(s.key for s in want.settings))
    for n, key in enumerate(keys):
        same_key(key)
        same_key(resolver.squash(key))
        if n % 7 == 0:
            for other in (f" {key}", f"{key} ", key[: len(key) // 2] + " " + key[len(key) // 2 :], key.lower(), key + "0", key[:-1]):
                same_key(other)
        lookups += 2
    for key in ("", " ", "NO_SUCH_KEY", "EE_ZONE_TYPE", "EE_ZONE_TYPE+"):
        same_key(key)

    # 4. Devices and the zone lookups the generator makes for the three basics.
    for kind in ("zone", "keyfob", "keypad", "siren", "pendant", "user", "pgm", "x10", "nothing"):
        numbers = want.device_numbers(kind)
        same(got.device_numbers(kind), numbers, f"{name}: numbers of {kind}")
        for number in [*numbers, 0, 999]:
            same(
                [got_id[id(s)] for s in got.for_device(kind, number)],
                [want_id[id(s)] for s in want.for_device(kind, number)],
                f"{name}: {kind} {number}",
            )
    for basic in facts.ZONE_BASICS:
        for number in [*want.device_numbers("zone"), 0, 999]:
            outcomes = []
            for smap, ids in ((got, got_id), (want, want_id)):
                try:
                    outcomes.append(ids[id(smap.zone(basic, number))])
                except (KeyError, ValueError) as err:
                    outcomes.append(type(err).__name__)
            same(outcomes[0], outcomes[1], f"{name}: zone({basic!r}, {number})")
            lookups += 1

    # 5. The ranges that hold codes, and the device classes.
    same(got.sensitive_ranges(), want.sensitive_ranges(), f"{name}: sensitive ranges")
    for start, end in want.sensitive_ranges():
        for addr, count in ((start - 1, 1), (start, 1), (end - 1, 1), (end, 1), (start - 1, 2), (end - 1, 2), (start, 0)):
            same(got.is_sensitive(addr, count), want.is_sensitive(addr, count), f"{name}: is_sensitive({addr}, {count})")
    same(
        {k: dict(v) for k, v in got.rf_classes_by_kind.items()},
        {k: dict(v) for k, v in want.rf_classes_by_kind.items()},
        f"{name}: device classes",
    )
    same(list(got.rf_classes_by_kind), list(want.rf_classes_by_kind), f"{name}: order of the class tables")
    return len(got.settings), lookups


class ResolverEqualsReference(unittest.TestCase):
    """Every map of the pinned directory, several at a time in worker processes."""

    def test_all_maps(self) -> None:
        names = mapgen.available_maps(MAP_DIR)
        self.assertEqual(len(names), 286)
        with multiprocessing.get_context("spawn").Pool() as pool:
            counts = pool.map(compare_one_map, names, chunksize=4)
        self.assertEqual(sum(settings for settings, _ in counts), 885082)
        self.assertGreater(sum(lookups for _, lookups in counts), 1_500_000)


class FactsEqualReference(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.loader, cls.engine = reference.load()

    def test_the_index_list_is_both_of_the_reference_lists(self) -> None:
        cloud_side = reference.literal(reference.INTEGRATION / "direct" / "pl31" / "arbiter.py", "SENSITIVE_B0_INDEXES")
        self.assertEqual(frozenset(facts.GATE_INDEXES), self.engine.SENSITIVE_INDEXES)
        self.assertEqual(frozenset(facts.GATE_INDEXES), cloud_side)
        self.assertEqual(len(facts.GATE_INDEXES), len(set(facts.GATE_INDEXES)))
        self.assertEqual(len(cloud_side), 16)

    def test_the_download_code_address(self) -> None:
        self.assertEqual(facts.DOWNLOAD_CODE_ADDR, self.engine.DOWNLOAD_CODE_ADDR)
        # The reference adds exactly these two bytes to a map's ranges when it masks frames.
        self.assertEqual(facts.GATE_RANGES, ((self.engine.DOWNLOAD_CODE_ADDR, self.engine.DOWNLOAD_CODE_ADDR + 2),))
        self.assertEqual(facts.DOWNLOAD_CODE_BYTES, 2)

    def test_record_field_rule_and_zone_basics(self) -> None:
        self.assertEqual(facts.RECORD_FIELD.pattern, self.engine._RECORD_FIELD.pattern)  # noqa: SLF001
        self.assertEqual(facts.RECORD_FIELD.flags, self.engine._RECORD_FIELD.flags)  # noqa: SLF001
        self.assertEqual(facts.ZONE_BASICS, tuple(base for _, base in self.engine._ZONE_BASICS))  # noqa: SLF001

    def test_named_settings_are_todays_entity_list(self) -> None:
        entities = reference.PANEL_CONFIG / "entities.py"
        self.assertEqual(list(facts.ZONE_NAMED), reference.literal(entities, "ZONE_ENTITIES"))
        self.assertEqual(list(facts.PANEL_NAMED), reference.literal(entities, "PANEL_ENTITIES"))
        # 47 from the reference's lists, then the alias settings it has no entity for.
        self.assertEqual(facts.ALIAS_NAMED, ("EE_DET_MOTION_PIR_SENSITIVITY",))
        self.assertEqual(len(facts.NAMED), 47 + len(facts.ALIAS_NAMED))
        self.assertTrue(all(name.isidentifier() and name.isascii() for name in facts.NAMED))

    def test_which_maps_do_not_list_the_download_code(self) -> None:
        ref_dir = reference.PANEL_CONFIG / "maps"
        address = self.engine.DOWNLOAD_CODE_ADDR
        without = []
        for name in mapgen.available_maps(MAP_DIR):
            smap = self.loader.SettingsMap.for_panel(ref_dir, *map(int, name.split("_")[1:]))
            if not (smap.is_sensitive(address, 1) and smap.is_sensitive(address + 1, 1)):
                without.append(name)
        self.assertEqual(sorted(without), NO_DOWNLOAD_CODE_ROW)

    def test_the_generated_header_carries_the_same_constants(self) -> None:
        header = mapgen.build(["pmax_8_63"])["header"]
        indexes = ", ".join(f"0x{i:X}" for i in sorted(self.engine.SENSITIVE_INDEXES))
        self.assertIn(f"inline constexpr uint16_t kGateIndexes[] = {{{indexes}}};", header)
        self.assertIn(f"inline constexpr uint16_t kDownloadCodeAddr = 0x{self.engine.DOWNLOAD_CODE_ADDR:X};", header)
        low, high = self.engine.DOWNLOAD_CODE_ADDR, self.engine.DOWNLOAD_CODE_ADDR + 2
        self.assertIn(f"inline constexpr AddrRange kGateRanges[] = {{{{0x{low:X}, 0x{high:X}}}}};", header)
        # An empty build has them too: they do not depend on any table.
        empty = mapgen.build([])["header"]
        for line in header.splitlines():
            if "kGate" in line or "kDownloadCode" in line:
                self.assertIn(line, empty)


class ZZNothingWasWritten(unittest.TestCase):
    """Runs last (the classes run in name order): the reference tree is as it was."""

    def test_no_bytecode_and_no_change_in_the_reference_tree(self) -> None:
        self.assertEqual(reference.pyc_files(), _PYC_BEFORE)
        self.assertEqual(reference.guard(), _COMMIT)


if __name__ == "__main__":
    unittest.main(verbosity=1)

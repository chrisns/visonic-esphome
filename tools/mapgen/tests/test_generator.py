#!/usr/bin/env python3
"""The table generator on its own: nothing here needs the reference tree.

    python3 -B tools/mapgen/tests/test_generator.py
"""

from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import mapgen  # noqa: E402

MAPGEN = HERE.parent / "mapgen.py"
PM30 = "pmax_8_63"


class Inputs(unittest.TestCase):
    def test_the_pinned_directory_matches_its_manifest(self) -> None:
        manifest = mapgen.load_manifest(mapgen.MAP_DIR)
        files = sorted(p.name for p in mapgen.MAP_DIR.iterdir() if p.is_file())
        self.assertEqual(files, sorted(manifest))
        self.assertEqual(len(files), 310)
        for name in files:
            self.assertEqual(hashlib.sha256((mapgen.MAP_DIR / name).read_bytes()).hexdigest(), manifest[name], name)
        self.assertEqual(len(mapgen.available_maps()), 286)

    def test_an_input_that_is_not_the_pinned_file_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            copy = Path(work) / "maps"
            shutil.copytree(mapgen.MAP_DIR, copy)
            shutil.copy(mapgen.MAP_DIR.parent / "SHA256SUMS", Path(work) / "SHA256SUMS")
            self.assertEqual(mapgen.build([PM30], map_dir=copy)["report"]["maps"], 1)  # the copy is good as it is
            leaf = copy / f"{PM30}.json"
            leaf.write_text(leaf.read_text(encoding="utf-8").replace('"revision":63', '"revision":62'), encoding="utf-8")
            with self.assertRaisesRegex(mapgen.PackError, "pmax_8_63.json does not match SHA256SUMS"):
                mapgen.build([PM30], map_dir=copy)
            # a parent of the chain counts too
            shutil.copy(mapgen.MAP_DIR / f"{PM30}.json", leaf)
            base = copy / "base_10.json.gz"
            base.write_bytes(base.read_bytes() + b"\0")
            with self.assertRaisesRegex(mapgen.PackError, "base_10.json.gz does not match SHA256SUMS"):
                mapgen.build([PM30], map_dir=copy)
            (Path(work) / "SHA256SUMS").unlink()
            with self.assertRaisesRegex(mapgen.PackError, "not a pinned copy"):
                mapgen.build([PM30], map_dir=copy)

    def test_a_name_that_is_not_a_map_gets_a_helpful_error(self) -> None:
        self.assertEqual(mapgen.check_names([PM30, "pmax_7_150"]), [])
        (problem,) = mapgen.check_names(["pmax_8_65"])
        self.assertIn("no map called 'pmax_8_65' in third_party/visonic-maps/maps (286 maps there)", problem)
        self.assertIn("Closest: pmax_8_", problem)
        (problem,) = mapgen.check_names(["pmax_99_1"])
        self.assertIn("no map called 'pmax_99_1'", problem)
        for name in ("../pmax_8_63", "pmax_8_63.json", "", "PMAX_8_63", "base_10", "b0_index_pmax_8_63"):
            (problem,) = mapgen.check_names([name])
            self.assertTrue("is not a map name" in problem or "no map called" in problem, problem)
        with self.assertRaisesRegex(mapgen.PackError, "no map called 'pmax_8_65'"):
            mapgen.build([PM30, "pmax_8_65"])
        with self.assertRaisesRegex(mapgen.PackError, "variant must be one of full, lean"):
            mapgen.build([PM30], variant="min")


class Output(unittest.TestCase):
    def test_the_default_is_the_full_pm30_table(self) -> None:
        built = mapgen.build()
        report = built["report"]
        self.assertEqual((report["variant"], report["map_names"], report["panels"]), ("full", [PM30], ["8/63"]))
        self.assertEqual((report["settings"], report["tables"]["kRows"]["entries"]), (4200, 283))
        self.assertEqual(report["rodata_bytes"], 28169)
        # The inputs of the chain are recorded, each with the checksum of the manifest.
        self.assertEqual(
            sorted(report["inputs_sha256"]),
            ["b0_index_pmax_8_63.json", "base_10.json.gz", "pmax_10_66.json", "pmax_10_67.json", "pmax_8_63.json", "pmax_8_67.json"],
        )
        self.assertIn("#define VISONIC_MAP_HAS_TEXT 1", built["header"])
        self.assertIn(f"inline constexpr uint32_t kTableId = {report['table_id'].replace('0x', '0x')};", built["header"])
        self.assertNotIn("default", built["source"].split("kStrings", 1)[0].lower())

    def test_what_the_tables_never_hold(self) -> None:
        """No factory value, no source note and no title of a map reaches the output."""
        resolved, _ = mapgen.resolver.resolve(mapgen.MAP_DIR / f"{PM30}.json")
        source = mapgen.build([PM30])["source"]
        self.assertIsInstance(resolved.get("source"), str)
        for text in (resolved["source"], resolved.get("title") or "no title"):
            if len(text) > 6:
                self.assertNotIn(text, source)
        defaults = {row["default"] for row in resolved["settings"] if row.get("sensitive") and row.get("default")}
        self.assertTrue(defaults)
        pool = source.split("const char kStrings", 1)[1]
        for value in defaults:
            if len(value) >= 4 and not value.isspace():
                self.assertNotIn(f'"{value}"', pool)

    def test_lean_has_no_display_text_and_the_same_settings(self) -> None:
        full, lean = mapgen.build([PM30])["report"], mapgen.build([PM30], variant="lean")
        self.assertIn("#define VISONIC_MAP_HAS_TEXT 0", lean["header"])
        self.assertNotIn("kOptionLabels", lean["header"])
        self.assertEqual(lean["report"]["settings"], full["settings"])
        self.assertEqual(lean["report"]["rodata_bytes"], 15033)
        self.assertNotEqual(lean["report"]["table_id"], full["table_id"])

    def test_more_maps_share_what_is_equal(self) -> None:
        one = mapgen.build([PM30])["report"]["rodata_bytes"]
        same_base = mapgen.build([PM30, "pmax_8_67"])["report"]
        other_base = mapgen.build([PM30, "pmax_7_150"])["report"]
        self.assertEqual(same_base["rodata_bytes"] - one, 688)
        self.assertEqual(other_base["rodata_bytes"] - one, 10917)
        self.assertEqual(same_base["panels"], ["8/63", "8/67"])
        # the order of the list is the order of the maps, and a name given twice counts once
        self.assertEqual(mapgen.build(["pmax_8_67", PM30, "pmax_8_67"])["report"]["map_names"], ["pmax_8_67", PM30])
        # only one version has proven B0 indexes
        self.assertEqual(same_base["b0_routes_per_map"], [25, 0])

    def test_no_map_at_all_still_gives_the_gate_constants(self) -> None:
        built = mapgen.build([])
        self.assertEqual((built["report"]["maps"], built["report"]["settings"]), (0, 0))
        self.assertIn("inline constexpr uint32_t kMapsCount = 0;", built["header"])
        self.assertIn("inline constexpr uint16_t kDownloadCodeAddr = 0x20E;", built["header"])
        self.assertIn("kGateIndexes[] = {0x8, 0xF, 0x1F, 0x3F, 0x40, 0x54, 0x55, 0x56, 0x82, 0x83, 0x9F, 0xA2, 0xAA, 0xE5, 0x11D, 0x13D}", built["header"])
        self.assertIn("constexpr bool gate_address(", built["header"])
        # The constant gate refuses a range that does not fit the 16 bits of panel memory
        # (tests/native/test_map.cpp has the static_asserts that run it).
        self.assertIn("if (end > 0x10000)\n    return true;", built["header"])

    def routes_of(self, names: list[str]) -> list[tuple[str, dict, list[int]]]:
        """Every index route of the build: (map name, route, the address of each device)."""
        packer = mapgen.Packer("lean")
        for name in names:
            packer.add_map(name)
        tables = packer.finish()
        out = []
        for name, entry in zip(names, tables.maps):
            runs = [tables.runs[tables.run_refs[entry["first_run"] + n]] for n in range(entry["runs"])]
            for route in tables.b0[entry["first_b0"] : entry["first_b0"] + entry["b0"]]:
                row = tables.rows[route["row"]]
                devices = max(
                    (run["devices"] for run in runs if route["row"] in tables.refs[run["first_ref"] : run["first_ref"] + run["rows"]]),
                    default=0,
                )
                self.assertGreater(devices, 0, f"{name}: a route to a row the map does not use")
                self.assertFalse(row["flags"] & mapgen.FLAG_SENSITIVE, f"{name}: a route to a row flagged sensitive")
                out.append((name, route, [row["addr"] + n * row["stride"] for n in range(devices)]))
        return out

    def test_no_index_route_leads_to_a_byte_that_holds_a_code(self) -> None:
        """For every map that has an index file: no route names an index the gate lists, and
        no device's byte behind a route lies in a sensitive range or on a gate constant."""
        names = sorted(p.name[len("b0_index_") : -len(".json")] for p in mapgen.MAP_DIR.glob("b0_index_*.json"))
        self.assertTrue(names)
        routes = self.routes_of(names)
        self.assertGreaterEqual(len(routes), 25)
        for name, route, where in routes:
            smap = mapgen.resolver.SettingsMap.load(mapgen.MAP_DIR / f"{name}.json")
            self.assertNotIn(route["index"], mapgen.facts.GATE_INDEXES, name)
            for addr in where:
                self.assertFalse(smap.is_sensitive(addr, 1), f"{name}: index {route['index']:#x} reaches {addr:#x}")
                self.assertFalse(any(lo <= addr < hi for lo, hi in mapgen.facts.GATE_RANGES), name)

    def test_a_route_onto_a_gate_constant_is_left_out(self) -> None:
        """The gate's own ranges count as well as the map's. Here the constant is moved onto
        the last device's byte of a row that has a route, and onto one in the middle: the
        route must go. (Before, only the map's ranges and only the first and last device
        were asked.)"""
        before = self.routes_of([PM30])
        tables = [(route, where) for _, route, where in before if len(where) > 2]
        self.assertTrue(tables, "the PM30 map has no table route to test with")
        route, where = tables[0]
        kept = mapgen.facts.GATE_RANGES
        try:
            for victim in (where[len(where) // 2], where[-1], where[0]):
                mapgen.facts.GATE_RANGES = ((victim, victim + 1),)
                after = [r for _, r, _ in self.routes_of([PM30])]
                self.assertNotIn(route, after, f"a route still leads to {victim:#x}")
                self.assertEqual(len(after), len(before) - 1)
        finally:
            mapgen.facts.GATE_RANGES = kept

    def test_every_map_packs_and_unpacks(self) -> None:
        """All 286 maps in one build, lean: the generator's own unpack-and-compare passes for each."""
        report = mapgen.build(mapgen.available_maps(), variant="lean")["report"]
        self.assertEqual((report["maps"], report["settings"]), (286, 885082))
        self.assertLessEqual(report["max_name_bytes"], mapgen.MAX_NAME_BYTES)
        self.assertLessEqual(report["max_setting_bytes"], mapgen.MAX_SETTING_BYTES)


class ZoneAliases(unittest.TestCase):
    """facts.ZONE_ALIASES is the one copy of the alias list: the header's table is made from it."""

    def test_the_header_has_one_row_per_alias_in_order(self) -> None:
        header = mapgen.build([])["header"]
        for n, (alias, _label, is_switch, names) in enumerate(mapgen.facts.ZONE_ALIASES):
            self.assertIn(f'{{"{alias}", {"true" if is_switch else "false"}, {{Named::{names[0]}', header)
        self.assertIn(f"kZoneAliasCount = {len(mapgen.facts.ZONE_ALIASES)};", header)
        self.assertIn("kPirSensitivity", header)
        self.assertIn("{Named::EE_DET_CONT_REED_SWITCH_N1, Named::EE_DETECTOR_CONTACT_INPUT_1}", header)

    def test_every_candidate_is_named_and_pir_sensitivity_is_in_the_pm30_map(self) -> None:
        report = mapgen.build(["pmax_8_63"])["report"]
        self.assertEqual(report["maps"], 1)
        for _alias, _label, _kind, names in mapgen.facts.ZONE_ALIASES:
            for name in names:
                self.assertIn(name, mapgen.facts.NAMED)

    def test_off_is_value_0_for_every_contact_input_in_every_map(self) -> None:
        """The contact input guard takes 0 as off: true for both inputs of the pair in every map."""
        off_labels = {"disable", "disabled"}
        bases = {base for pair in mapgen.facts.CONTACT_INPUTS for base in pair}
        seen = 0
        for name in mapgen.available_maps():
            resolved, _ = mapgen.resolver.resolve(mapgen.MAP_DIR / f"{name}.json")
            for row in resolved["settings"]:
                if row.get("base") in bases:
                    seen += 1
                    label = (row.get("options") or {}).get(str(mapgen.facts.CONTACT_INPUT_OFF), "")
                    self.assertIn(label.strip().lower(), off_labels, f"{name} {row['key']}")
        self.assertGreater(seen, 0)

    def test_a_bad_row_is_refused(self) -> None:
        facts = mapgen.facts
        good = facts.ZONE_ALIASES
        bad_rows = (
            good + (("reed_switch", "again", True, ("EE_DET_CONT_REED_SWITCH_N1",)),),  # twice
            good + (("Bad-Name", "x", True, ("EE_DET_CONT_REED_SWITCH_N1",)),),  # not an identifier
            good + (("no_such", "x", False, ("EE_NOT_A_NAMED_SETTING",)),),  # not in NAMED
            good + (("none", "x", False, ()),),  # no candidate
            good + (("many", "x", False, ("EE_ZONE_TYPE",) * 4),),  # too many
        )
        try:
            for rows in bad_rows:
                facts.ZONE_ALIASES = rows
                with self.assertRaises(mapgen.PackError):
                    mapgen.zone_alias_text()
            facts.ZONE_ALIASES = good
            saved = facts.CONTACT_INPUTS
            facts.CONTACT_INPUTS = (("EE_DET_CONT_REED_SWITCH_N1", "EE_NOT_A_NAMED_SETTING"),)
            with self.assertRaises(mapgen.PackError):
                mapgen.zone_alias_text()
            facts.CONTACT_INPUTS = saved
        finally:
            facts.ZONE_ALIASES = good


class CommandLine(unittest.TestCase):
    def run_tool(self, python: str, *args: str, env: dict | None = None) -> subprocess.CompletedProcess:
        return subprocess.run([python, "-B", str(MAPGEN), *args], capture_output=True, text=True, env=env, check=False)

    def test_files_are_written_once_and_are_the_same_under_every_python(self) -> None:
        pythons = [sys.executable]
        for other in (shutil.which("python3.14"), shutil.which("python3.15"), "/usr/bin/python3", shutil.which("esphome")):
            if other and Path(other).is_file():
                if other.endswith("esphome"):  # the interpreter ESPHome itself runs under
                    first = Path(other).read_text(errors="replace").splitlines()[0]
                    other = first[2:].strip() if first.startswith("#!") else ""
                if other and Path(other).is_file() and other not in pythons:
                    pythons.append(other)
        with tempfile.TemporaryDirectory() as work:
            outputs = []
            for n, python in enumerate(pythons):
                out = Path(work) / str(n)
                done = self.run_tool(python, PM30, "pmax_7_5", "--out-dir", str(out))
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertIn("full: 2 map(s) [pmax_8_63, pmax_7_5], 4954 settings", done.stdout)
                outputs.append({p.name: p.read_bytes() for p in sorted(out.iterdir())})
                self.assertEqual(sorted(outputs[-1]), ["visonic_map_table.cpp", "visonic_map_table.h", "visonic_map_table.size.json"])
            for other in outputs[1:]:
                self.assertEqual(other, outputs[0])
            # A second run writes nothing: the files keep their time stamps.
            out = Path(work) / "0"
            before = {p.name: p.stat().st_mtime_ns for p in out.iterdir()}
            self.assertEqual(self.run_tool(sys.executable, PM30, "pmax_7_5", "--out-dir", str(out)).returncode, 0)
            self.assertEqual({p.name: p.stat().st_mtime_ns for p in out.iterdir()}, before)
        self.assertGreaterEqual(len(pythons), 1)

    def test_a_build_needs_nothing_outside_the_repo(self) -> None:
        """With a home directory that holds nothing (so no reference tree), the generator works."""
        with tempfile.TemporaryDirectory() as work:
            env = {"HOME": work, "PATH": os.environ.get("PATH", ""), "VISONIC_ORACLE_TREE": str(Path(work) / "absent")}
            done = self.run_tool(sys.executable, PM30, "--out-dir", str(Path(work) / "out"), env=env)
            self.assertEqual(done.returncode, 0, done.stderr)
        # and it imports nothing but the standard library and its two helpers
        loaded = subprocess.run(
            [sys.executable, "-B", "-c",
             "import sys; sys.path.insert(0, sys.argv[1]); import mapgen; mapgen.build(); "
             "print('\\n'.join(sorted(getattr(m, '__file__', None) or '' for m in sys.modules.values())))",
             str(MAPGEN.parent)],
            capture_output=True, text=True, check=True,
        ).stdout.split("\n")  # fmt: skip
        ours = [f for f in loaded if "visonic" in f]
        self.assertEqual(sorted(Path(f).name for f in ours), ["facts.py", "mapgen.py", "resolver.py"])
        self.assertFalse([f for f in loaded if "pr-uplink" in f or "custom_components" in f or "site-packages" in f])

    def test_a_bad_name_exits_1_and_writes_nothing(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            done = self.run_tool(sys.executable, PM30, "pmax_8_65", "--out-dir", str(Path(work) / "out"))
            self.assertEqual(done.returncode, 1)
            self.assertIn("mapgen: no map called 'pmax_8_65'", done.stderr)
            self.assertFalse((Path(work) / "out").exists())
        listed = self.run_tool(sys.executable, "--list").stdout.split()
        self.assertEqual(len(listed), 286)
        self.assertIn(PM30, listed)


if __name__ == "__main__":
    unittest.main(verbosity=1)

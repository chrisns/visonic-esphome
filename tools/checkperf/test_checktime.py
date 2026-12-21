"""checktime.py reads the phases off mk/checkperf.mk, sums a jobshell log per target and phase,
compares two logs, and lists the live runs by their wall time."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import checktime  # noqa: E402


class CheckTime(unittest.TestCase):
    def test_the_quiet_targets_are_those_of_the_plan(self) -> None:
        quiet = checktime.quiet_targets()
        self.assertIn("fixt-gate", quiet)
        self.assertIn("camera-emu", quiet)  # on a continued line
        self.assertNotIn("mutants", quiet)

    def test_targets_are_summed_and_put_in_their_phase(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            now, old = Path(tmp) / "now.tsv", Path(tmp) / "old.tsv"
            now.write_text("fixt-gate\t0\t100\t0\nfixt-gate\t100\t150\t1\ntest\t0\t30\t0\nb/x/a.o\t0\t1\t0\nb/x/b.o\t0\t2\t0\njunk\n")
            old.write_text("fixt-gate\t0\t300\t0\ntest\t0\t40\t0\n")
            self.assertEqual(checktime.busy_per_target(now), {"fixt-gate": 150.0, "test": 30.0, "b/x/*.o": 3.0})
            lines = checktime.targets_report(now, None, ["fixt-gate"])
            self.assertEqual(lines[0], "quiet phase: 1 targets, 150 s summed")
            self.assertIn("wide phase: 2 targets, 33 s summed", lines)
            compared = checktime.targets_report(now, old, ["fixt-gate"])
            self.assertEqual(compared[0], "quiet phase: 1 targets, 150 s summed (before 300 s)")
            self.assertTrue(any(line.split()[-2:] == ["-150.0", "fixt-gate"] for line in compared), compared)

    def test_live_runs_are_listed_longest_first(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            for name, wall, ok in (("short", 10.5, True), ("long", 270.0, False), ("old", None, True)):
                (Path(tmp) / name).mkdir()
                data = {"scenario": name, "passed": ok, **({"wall_s": wall} if wall is not None else {})}
                (Path(tmp) / name / "verdict.json").write_text(json.dumps(data))
            lines = checktime.scenarios_report([Path(tmp)])
            self.assertEqual(lines[0], "3 live runs, 280 s of them timed")
            self.assertEqual(lines[1].split(), ["270.0", "s", "long", "(failed)"])
            self.assertEqual(lines[2].split(), ["10.5", "s", "short"])
            self.assertIn("old", lines[3])


if __name__ == "__main__":
    unittest.main()

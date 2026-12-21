"""plan.py must be able to fail: a command lost from make check, a target of check placed in no
phase, a quiet target that the wide phase reaches, and an ESPHome build outside its lane.

Each case is a scratch tree: the working tree's Makefile and mk/ copied, one planted line added,
everything else linked. Nothing is built: plan.py only reads make's dry run.

    python3 -B -m unittest discover -s tools/checkperf
"""

from __future__ import annotations

import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import plan  # noqa: E402


class Planted(unittest.TestCase):
    def tree(self, planted: str) -> Path:
        scratch = Path(tempfile.mkdtemp(prefix="checkperf-test-"))
        self.addCleanup(shutil.rmtree, scratch, True)
        tree = scratch / "tree"
        tree.mkdir()
        for entry in plan.ROOT.iterdir():
            if entry.name == "Makefile":
                shutil.copy2(entry, tree / "Makefile")
            elif entry.name == "mk":
                shutil.copytree(entry, tree / "mk")
            elif entry.name != ".git":
                (tree / entry.name).symlink_to(entry)
        with open(tree / "mk" / "checkperf.mk", "a") as mk:
            mk.write(planted)
        return tree

    def test_the_tree_itself_passes(self) -> None:
        self.assertEqual(plan.verify(self.tree("")), [])

    def test_a_variable_set_on_the_calling_command_line_does_not_reach_the_dry_runs(self) -> None:
        # make exports a variable set on its command line to the recipes it runs, so
        # `make check-wide CHECK_SERIAL=1` ran check-plan with CHECK_SERIAL=1 in its environment.
        planted = "ifneq ($(filter check,$(MAKECMDGOALS)),)\nifeq ($(CHECK_SERIAL),)\nmutants: | planted-extra\nendif\nendif\nplanted-extra:\n\ttrue extra\n"
        saved = {k: os.environ.get(k) for k in ("CHECK_SERIAL", "CHECK_J")}
        os.environ.update(CHECK_SERIAL="1", CHECK_J="1")
        try:
            self.assertEqual(plan.verify(self.tree("")), [])
            problems = plan.verify(self.tree(planted))
        finally:
            for k, v in saved.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v
        self.assertTrue(any("that CHECK_SERIAL=1 does not" in p for p in problems), problems)

    def test_a_target_in_no_phase_fails(self) -> None:
        problems = plan.verify(self.tree("check: planted-unplaced\nplanted-unplaced:\n\ttrue planted\n"))
        self.assertTrue(any(p.startswith("planted-unplaced: make check runs it, and it is in no phase") for p in problems), problems)

    def test_a_quiet_target_that_the_wide_phase_reaches_fails(self) -> None:
        # The quiet chain waits for the wide phase, so make finds the loop and drops an edge.
        problems = plan.verify(self.tree("mutants: stall-gate\n"))
        self.assertTrue(any("circular dependency" in p for p in problems), problems)

    def test_an_esphome_build_outside_its_lane_fails(self) -> None:
        problems = plan.verify(self.tree("check: planted-build\ncheck-wide: planted-build\nplanted-build:\n\ttests/esphome/esphome.sh compile x.yaml\n"))
        self.assertTrue(any(p.startswith("planted-build: runs or reads an ESPHome build in the wide phase") for p in problems), problems)

    def test_every_script_that_runs_an_esphome_build_is_seen(self) -> None:
        """perf: the camera's build script compiles an ESPHome node in tests/esphome/build
        (it was a quiet target, out of reach of this rule); it may run in the wide phase only in the lane."""
        for command in ("tests/camera/build.sh", "tests/esphome/esphome.sh compile x.yaml", "tests/ha6b/build_host.sh"):
            self.assertTrue(plan.ESPHOME_RE.search(command), command)
        self.assertFalse(plan.ESPHOME_RE.search("tests/cloud_rig/build.sh"), "the cloud rig is a native build")

    def test_work_pulled_in_by_an_order_only_prerequisite_fails(self) -> None:
        problems = plan.verify(self.tree("ifneq ($(filter check,$(MAKECMDGOALS)),)\nifeq ($(CHECK_SERIAL),)\nmutants: | planted-extra\nendif\nendif\nplanted-extra:\n\ttrue extra\n"))
        self.assertTrue(any("that CHECK_SERIAL=1 does not" in p for p in problems), problems)

    def test_a_lost_command_is_seen(self) -> None:
        kept = plan.dry_run(self.tree(""), ["check"])
        lost = plan.dry_run(self.tree("FUZZ_TARGETS := line\n"), ["check"])
        self.assertTrue(set(kept) - set(lost), "dropping eight fuzz targets lost no command")
        self.assertIn("fuzz-smoke", {t for t, _ in set(kept) - set(lost)})


if __name__ == "__main__":
    unittest.main()

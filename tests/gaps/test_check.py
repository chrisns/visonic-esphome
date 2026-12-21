"""The gap check's own tests: each way an entry can be wrong fails it."""

from __future__ import annotations

import copy
import unittest
from pathlib import Path

import check

SRC = '{"mo_14_", vt::Divergence::kState, "x", "y"},\n{"mo_28_", vt::Divergence::kState, "x", "y"},\n'
OUT = "ok   t_one\nok   t_two\n"
MK = "FIXT_LIVE := live_one\n"
GOOD = {"gaps": [
    {"trace": "mo_14_", "kind": "judged", "rule": "r", "native": ["t_one"], "live": ["live_one"]},
    {"trace": "mo_28_", "kind": "control", "rule": "r", "native": [], "live": []},
]}


class GapCheck(unittest.TestCase):
    def setUp(self) -> None:
        import tempfile
        self.tmp = tempfile.TemporaryDirectory()
        self.scen = Path(self.tmp.name)
        (self.scen / "live_one.json").write_text("{}")

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def run_check(self, cov: dict, src: str = SRC, out: str = OUT, mk: str = MK) -> list[str]:
        return check.problems(cov, src, out, mk, self.scen)

    def test_a_good_table_passes(self) -> None:
        self.assertEqual(self.run_check(GOOD), [])

    def test_each_fault_fails(self) -> None:
        def bad(edit) -> list[str]:
            cov = copy.deepcopy(GOOD)
            edit(cov)
            return self.run_check(cov)
        self.assertTrue(bad(lambda c: c["gaps"].pop(0)))                                  # a gap with no entry
        self.assertTrue(bad(lambda c: c["gaps"].append({"trace": "mo_99_", "kind": "control", "rule": "r"})))
        self.assertFalse(bad(lambda c: c["gaps"].append({"trace": "mo_99_", "kind": "closed", "rule": "r", "native": ["t_two"]})))
        self.assertTrue(bad(lambda c: c["gaps"].append({"trace": "mo_99_", "kind": "closed", "rule": "r", "native": ["t_gone"]})))
        self.assertTrue(bad(lambda c: c["gaps"][0].update(kind="closed")))                # closed while still pinned
        self.assertTrue(bad(lambda c: c["gaps"][0].update(rule="")))                      # no rule
        self.assertTrue(bad(lambda c: c["gaps"][0].update(native=[], live=[])))           # judged by nothing
        self.assertTrue(bad(lambda c: c["gaps"][0].update(native=["t_missing"])))         # a test that did not pass
        self.assertTrue(bad(lambda c: c["gaps"][0].update(live=["no_such"])))             # no scenario file
        self.assertTrue(bad(lambda c: c["gaps"][0].update(kind="listed")))                # listed with no reason
        self.assertTrue(bad(lambda c: c["gaps"][1].update(native=["t_one"])))             # a control with judges
        self.assertTrue(self.run_check(GOOD, mk="nothing here\n"))                        # a scenario no target runs
        self.assertTrue(self.run_check(GOOD, src=""))                                     # the walker's table not found


if __name__ == "__main__":
    unittest.main()

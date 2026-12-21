"""check.py's own tests: it must be able to fail on each thing it checks."""

from __future__ import annotations

import unittest

import check

TABLE = {"rows": [
    {"id": "a", "status": "ready", "tests": ["fm_a"]},
    {"id": "b", "status": "pending", "waits_for": "Phase 4", "owner": "Phase 4", "when_ready": {"test": "fm_b"}},
]}
SOURCE = "VT_TEST(fm_a) {}"


class Check(unittest.TestCase):
    def test_the_good_case(self) -> None:
        self.assertEqual(check.check(TABLE, "ok  fm_a\n", SOURCE)[0], [])

    def test_a_ready_row_whose_test_failed_or_did_not_run(self) -> None:
        self.assertTrue(check.check(TABLE, "FAIL [fm_a] x\nok  fm_a\n", SOURCE)[0])
        self.assertTrue(check.check(TABLE, "", SOURCE)[0])

    def test_a_pending_row_whose_test_passes_now(self) -> None:
        self.assertTrue(check.check(TABLE, "ok  fm_a\nok  fm_b\n", SOURCE)[0])

    def test_a_pending_row_that_does_not_say_what_it_waits_for(self) -> None:
        bad = {"rows": [{"id": "b", "status": "pending"}]}
        self.assertTrue(check.check(bad, "", "")[0])

    def test_a_test_that_belongs_to_no_row(self) -> None:
        self.assertTrue(check.check(TABLE, "ok  fm_a\nok  fm_c\n", SOURCE + "VT_TEST(fm_c) {}")[0])


if __name__ == "__main__":
    unittest.main()

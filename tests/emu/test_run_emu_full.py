"""The judge of run_emu_full.py on planted logs: the D1 pin holds only where it should.

    python3 -B -m unittest -q test_run_emu_full      (from tests/emu)
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_emu_full as full  # noqa: E402

PREFS = "[D][preferences:254]: Writing 1 items: 0 cached, 1 written, 0 failed"
PROBE = "[I][emu_probe:052]: EMU heap t_ms=240405 report=48 free=1 min_free=1 largest=1"
SLOW = "[W][visonic:310]: a loop pass spent {us} us in the core: over the 20 ms budget"
OVER = "a loop pass of the hub went over its 20 ms budget after setup: ['x']"


class Pin(unittest.TestCase):
    def test_a_slow_pass_right_after_a_store_write_is_pinned(self) -> None:
        left, pinned = full.pin_store_write("\n".join([PREFS, SLOW.format(us=27805)]), [OVER, "other"])
        self.assertEqual(left, ["other"])
        self.assertEqual(len(pinned), 1)

    def test_probe_lines_between_do_not_break_the_pin(self) -> None:
        left, pinned = full.pin_store_write("\n".join([PREFS, PROBE, SLOW.format(us=29532)]), [OVER])
        self.assertEqual(left, [])
        self.assertEqual(len(pinned), 1)

    def test_a_slow_pass_with_no_store_write_before_it_fails(self) -> None:
        left, pinned = full.pin_store_write("\n".join(["[D][visonic.core:093]: cloud request", SLOW.format(us=27805)]), [OVER])
        self.assertEqual(left, [OVER])
        self.assertEqual(pinned, [])

    def test_a_slow_pass_over_the_ceiling_fails(self) -> None:
        left, pinned = full.pin_store_write("\n".join([PREFS, SLOW.format(us=full.PIN_CEILING_US + 1)]), [OVER])
        self.assertEqual(left, [OVER])
        self.assertEqual(pinned, [])

    def test_the_pin_fails_when_its_line_is_gone(self) -> None:
        left, pinned = full.pin_store_write(PREFS, [])
        self.assertEqual(len(left), 1)
        self.assertIn("was not seen", left[0])
        self.assertEqual(pinned, [])


class KeepAlive(unittest.TestCase):
    def record(self, tmp: Path, rows: list[dict]) -> Path:
        import json
        path = tmp / "panel.jsonl"
        path.write_text("".join(json.dumps(r) + "\n" for r in rows))
        return path

    def test_an_unanswered_keepalive_is_counted(self) -> None:
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            rows = [{"t_ms": 1000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 1100, "ch": "panel", "dir": "tx", "hex": "0d0243ba0a"},
                    {"t_ms": 2000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 2100, "ch": "panel", "dir": "tx", "hex": "0db001170601"},
                    {"t_ms": 9000, "ch": "note", "k": "control", "text": "state"}]
            self.assertEqual(full.keepalives_answered(self.record(Path(d), rows)), (2, 1))

    def test_an_ack_after_the_panels_next_frame_does_not_count(self) -> None:
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            rows = [{"t_ms": 1000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 1050, "ch": "panel", "dir": "rx", "hex": "0da5000400"},
                    {"t_ms": 1100, "ch": "panel", "dir": "tx", "hex": "0d0243ba0a"},
                    {"t_ms": 2000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 2010, "ch": "panel", "dir": "tx", "hex": "0d"},
                    {"t_ms": 2011, "ch": "panel", "dir": "tx", "hex": "0243ba0a"},
                    {"t_ms": 9000, "ch": "note", "k": "control", "text": "state"}]
            self.assertEqual(full.keepalives_answered(self.record(Path(d), rows)), (2, 1))

    def test_the_judge_fails_a_missed_keepalive(self) -> None:
        found = {"reports": 5, "last": {"t_ms": "600000", "min_free": "200000", "largest": "100000",
                                        "loop_max_gap_settled_ms": "10"},
                 "tasks": {"loopTask": 5000, "visonic_https": 5000}, "log_tail": "setup() finished", "over_budget": []}
        panel = {"state": {"enrolled": True}, "counts": {"keepalive_sent": 3}, "violations": {"count": 0},
                 "keepalives_answered": [3, 2]}
        problems = full.judge(found, "rst:0x1\n", panel, {"hellos": 1, "polls": 5}, full._Done({}), 600000, True, True, 10,
                              steps=("powerlink",), clock="wall")
        self.assertTrue([p for p in problems if "acknowledged 2 of" in p])

    def test_the_judge_fails_when_the_panel_violations_could_not_be_read(self) -> None:
        found = {"reports": 5, "last": {"t_ms": "600000", "min_free": "200000", "largest": "100000",
                                        "loop_max_gap_settled_ms": "10"},
                 "tasks": {"loopTask": 5000, "visonic_https": 5000}, "log_tail": "setup() finished", "over_budget": []}
        panel = {"state": {"enrolled": True}, "counts": {"keepalive_sent": 3}, "violations": {"error": "timed out"},
                 "keepalives_answered": [3, 3]}
        problems = full.judge(found, "rst:0x1\n", panel, {"hellos": 1, "polls": 5}, full._Done({}), 600000, True, True, 10,
                              steps=("powerlink",), clock="wall")
        self.assertTrue([p for p in problems if "violations could not be read" in p])


class Clock(unittest.TestCase):
    def test_the_wall_pass_does_not_judge_the_settled_gap_and_the_jump_pass_does(self) -> None:
        found = {"reports": 5, "last": {"t_ms": "600000", "min_free": "200000", "largest": "100000",
                                        "loop_max_gap_settled_ms": "80"},
                 "tasks": {"loopTask": 5000, "visonic_https": 5000}, "log_tail": "setup() finished", "over_budget": []}
        log = "rst:0x1 (POWERON_RESET)\n"
        cloud = {"hellos": 1, "polls": 5}
        driver = full._Done({})
        wall = full.judge(found, log, {}, cloud, driver, 600000, True, True, 10, steps=(), clock="wall")
        jump = full.judge(found, log, {}, cloud, driver, 600000, True, True, 10, steps=(), clock="jump")
        self.assertFalse([p for p in wall if "stood still" in p])
        self.assertTrue([p for p in jump if "stood still" in p])

    def test_a_second_boot_banner_is_a_reset(self) -> None:
        found = {"reports": 5, "last": {"t_ms": "600000", "min_free": "200000", "largest": "100000",
                                        "loop_max_gap_settled_ms": "10"},
                 "tasks": {"loopTask": 5000, "visonic_https": 5000}, "log_tail": "setup() finished", "over_budget": []}
        log = "rst:0x1 (POWERON_RESET)\nrst:0x8 (TG1WDT_SYS_RESET)\n"
        problems = full.judge(found, log, {}, {"hellos": 1, "polls": 5}, full._Done({}), 600000, True, True, 10, steps=())
        self.assertTrue([p for p in problems if "boot banners" in p])


if __name__ == "__main__":
    unittest.main()

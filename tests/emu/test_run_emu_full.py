"""The judge of run_emu_full.py on planted logs.

    python3 -B -m unittest -q test_run_emu_full      (from tests/emu)
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_emu_full as full  # noqa: E402

class SlowPass(unittest.TestCase):
    def test_a_slow_pass_fails_even_right_after_a_store_write(self) -> None:
        log = "\n".join(["rst:0x1", "[C] setup() finished", "[D][preferences:376]: Writing 1 items: 0 cached, 1 written, 0 failed",
                         "[W][visonic:310]: a loop pass spent 27805 us in the core: over the 20 ms budget"])
        found = {**full.run_emu.parse(log), "reports": 5, "tasks": {"loopTask": 5000, "visonic_https": 5000},
                 "last": {"t_ms": "600000", "min_free": "200000", "largest": "100000", "loop_max_gap_settled_ms": "10"}}
        problems = full.judge(found, log, {}, {"hellos": 1, "polls": 5}, full._Done({}), 600000, True, True, 10, steps=())
        self.assertTrue([p for p in problems if p.startswith("a loop pass of the hub went over its 20 ms budget")])


class RequestOpen(unittest.TestCase):
    def test_a_request_is_open_until_its_outcome_is_recorded(self) -> None:
        import json
        import tempfile
        sent = {"ch": "cloud", "dir": "rx", "conn": 1, "id": 6027, "step": "status"}
        reply = {"ch": "cloud", "dir": "tx", "conn": 1, "id": 6027}
        ended = {"ch": "note", "event": "step", "conn": 1, "id": 6027, "outcome": "answered"}
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "cloud.jsonl"
            self.assertFalse(full.request_open(path))
            for rows, tail, want in (([sent], "", True), ([sent, reply], '{"ch": "no', True), ([sent, reply, ended], "", False),
                                     ([sent, ended, {**sent, "id": 6029}], "", True), ([sent, {**ended, "conn": 2}], "", True)):
                path.write_text("".join(json.dumps(r) + "\n" for r in rows) + tail)
                self.assertEqual(full.request_open(path), want, rows)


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

    def test_one_ack_for_two_frames_leaves_a_debt(self) -> None:
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            rows = [{"t_ms": 1000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 1050, "ch": "panel", "dir": "rx", "hex": "0da5000400"},
                    {"t_ms": 1100, "ch": "panel", "dir": "tx", "hex": "0d0243ba0a"},
                    {"t_ms": 2000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                    {"t_ms": 2010, "ch": "panel", "dir": "tx", "hex": "0d"},
                    {"t_ms": 2011, "ch": "panel", "dir": "tx", "hex": "0243ba0a"},
                    {"t_ms": 9000, "ch": "note", "k": "control", "text": "state"}]
            self.assertEqual(full.keepalives_answered(self.record(Path(d), rows)), (2, 0))

    def test_both_acks_after_the_panels_next_frame_count_but_not_when_late(self) -> None:
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            for second, want in ((1300, 1), (5001, 0)):
                rows = [{"t_ms": 1000, "ch": "panel", "dir": "rx", "hex": "0dab03001e00"},
                        {"t_ms": 1050, "ch": "panel", "dir": "rx", "hex": "0da5000400"},
                        {"t_ms": 1100, "ch": "panel", "dir": "tx", "hex": "0d0243ba"},
                        {"t_ms": 1101, "ch": "panel", "dir": "tx", "hex": "0a"},
                        {"t_ms": second, "ch": "panel", "dir": "tx", "hex": "0d0243ba0a"},
                        {"t_ms": 9000, "ch": "note", "k": "control", "text": "state"}]
                self.assertEqual(full.keepalives_answered(self.record(Path(d), rows)), (1, want))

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

"""Checks on the committed oracle traces. No pyvisonic needed: these only read files.

Run from the repo root:  python3 -B -m unittest discover -s tools/oracle/tests -t tools/oracle

The traces must stay readable by the C++ fixture reader (tests/native/vt_jsonl.h), which
takes flat objects of at most 24 fields. That limit is repeated here so that a change to the
harness fails on the machine that made it, before any C++ is built.
"""

from __future__ import annotations

import glob
import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tools", "oracle"))

from mock_panel import registry  # noqa: E402
from scenarios import SCENARIOS  # noqa: E402

MAX_FIELDS = 24
TRACES = sorted(glob.glob(os.path.join(ROOT, "tests", "scenarios", "mo_*.jsonl")))


def lines(path: str) -> list[dict]:
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


class Traces(unittest.TestCase):
    def test_every_scenario_has_a_trace_and_every_trace_a_scenario(self) -> None:
        want = {f"mo_{n + 1:02d}_{name}.jsonl" for n, name in enumerate(SCENARIOS)}
        have = {os.path.basename(p) for p in TRACES}
        self.assertEqual(want, have)

    def test_lines_are_flat_and_small_enough_for_the_cpp_reader(self) -> None:
        for path in TRACES:
            for n, o in enumerate(lines(path), start=1):
                self.assertLessEqual(len(o), MAX_FIELDS, f"{os.path.basename(path)} line {n}")
                for key, value in o.items():
                    self.assertIsInstance(value, (str, int, bool), f"{os.path.basename(path)} line {n} key {key}")

    def test_headers(self) -> None:
        for path in TRACES:
            head = lines(path)[0]
            self.assertEqual((head["schema"], head["kind"], head["oracle_tag"]), (1, "scenario", "esphome-port-oracle-1"))
            name = head["name"]
            self.assertIn(name, SCENARIOS)
            self.assertEqual(head["description"], SCENARIOS[name]["description"])
            self.assertGreater(len(head["description"]), 80)
            for item in head["leans_on"].split():
                ident, tag = item[:-1].split("(")
                self.assertEqual(registry.BY_ID[ident].tag.lower(), tag)
            self.assertEqual(head["hash_seed"], 0)
            self.assertNotIn("panel_overrides", head)       # a committed trace is never an ad hoc run

    def test_body_lines(self) -> None:
        for path in TRACES:
            last = 0
            for o in lines(path)[1:]:
                self.assertIn(o["ch"], ("panel", "state", "host", "note"))
                self.assertGreaterEqual(o["t_us"], last)
                self.assertEqual(o["t_ms"], o["t_us"] // 1000)
                last = o["t_us"]
                if o["ch"] == "panel":
                    self.assertIn(o["dir"], ("tx", "rx"))
                    if "hex" in o:
                        self.assertEqual(o["hex"], o["hex"].lower())
                        bytes.fromhex(o["hex"])
                    else:
                        self.assertEqual(o["k"], "link")
                        self.assertIn(o["ctl"], ("open", "close", "baud"))
                elif o["ch"] == "state":
                    self.assertIn(o["k"], ("master", "zone", "internal"))
                elif o["ch"] == "host":
                    self.assertIn((o["dir"], o["k"]), (("tx", "event"), ("rx", "command")))

    def test_every_run_ended_clean(self) -> None:
        for path in TRACES:
            end = [o for o in lines(path) if o.get("k") == "end"]
            self.assertEqual(len(end), 1, path)
            self.assertEqual((end[0]["fatal"], end[0]["missed"], end[0]["unexpected_violations"]), (0, "", ""), os.path.basename(path))

    def test_codes_are_the_fixture_codes(self) -> None:
        """Download code 5678 and user code 1234, the frozen fixture values (docs/design/INDEX.md section 12).
        The only other codes on the wire are ones a scenario gives on purpose or pyvisonic guesses."""
        given_wrong = {"access_denied": "1111"}
        seen = {"login": 0, "enrol": 0, "bypass": 0, "arm": 0, "mute": 0, "siren": 0}
        for path in TRACES:
            head = lines(path)[0]
            for o in lines(path)[1:]:
                if o.get("ch") != "panel" or o.get("dir") != "tx" or "hex" not in o or o.get("garbled"):
                    continue
                b = bytes.fromhex(o["hex"])
                if len(b) < 8 or b[0] != 0x0D:
                    continue
                where = f"{os.path.basename(path)} frame {o['n']}"
                if b[1] == 0x24 and not o.get("oracle_only"):
                    self.assertEqual(b[4:6].hex(), given_wrong.get(head["name"], "5678"), where)
                    seen["login"] += 1
                elif b[1] == 0xAB and b[2] == 0x0A and b[4] == 0x00:
                    self.assertEqual(b[5:7].hex(), "5678", where)
                    seen["enrol"] += 1
                elif b[1] == 0xB0 and b[3] == 0x19 and b[2] in (0x00, 0x04):
                    self.assertEqual(b[5:7].hex(), "5678", where)
                    seen["bypass"] += 1
                elif b[1] == 0xA1:
                    self.assertEqual(b[5:7].hex(), "1234", where)
                    seen["mute" if b[4] == 0x0B else "arm"] += 1
                elif b[1] == 0xB0 and b[2] == 0x00 and b[3] in (0x3E, 0x47, 0x41):
                    self.assertEqual(b[5:7].hex(), "1234", where)
                    seen["siren"] += b[3] != 0x41
        for what, count in seen.items():
            self.assertGreater(count, 0, f"no {what} frame in any trace")

    def test_event_log_lines_are_oracle_only(self) -> None:
        """Ruling R-39: the event log is not ported. MO-34 is the one trace that has it."""
        for path in TRACES:
            name = lines(path)[0]["name"]
            tagged = 0
            for o in lines(path)[1:]:
                is_a0 = o.get("ch") == "panel" and o.get("hex", "").startswith("0da0")
                is_host = o.get("ch") == "host" and "event_log" in (o.get("cmd"), o.get("ev"))
                if is_a0 or is_host:
                    self.assertEqual(name, "event_log", os.path.basename(path))
                    self.assertIs(o.get("oracle_only"), True, f"{os.path.basename(path)} t_us {o['t_us']}")
                    tagged += 1
            if name == "event_log":
                self.assertGreaterEqual(tagged, 9)        # the command, the request, four A0 frames, three entries

    def test_oracle_only_is_only_ever_true(self) -> None:
        for path in TRACES:
            for o in lines(path)[1:]:
                if "oracle_only" in o:
                    self.assertIs(o["oracle_only"], True)
                    self.assertIn(o["ch"], ("panel", "host"))

    def test_the_commands_the_port_gates_each_have_a_trace(self) -> None:
        """Mute, panic and the siren trigger (gate G-N03), and an arm with the caller's code in Standard mode."""
        commands: dict[str, set[str]] = {}
        coded = set()
        for path in TRACES:
            name = lines(path)[0]["name"]
            for o in lines(path)[1:]:
                if o.get("ch") == "host" and o.get("k") == "command":
                    commands.setdefault(o["cmd"], set()).add(name)
                    if o["args"].startswith("code="):
                        coded.add((name, o["cmd"]))
        for cmd in ("mute", "panic", "trigger", "arm_away", "disarm", "bypass", "image"):
            self.assertIn(cmd, commands)
        self.assertIn(("standard_mode_arm_and_disarm", "arm_away"), coded)
        self.assertIn(("standard_mode_arm_and_disarm", "disarm"), coded)

    def test_only_synthetic_identity(self) -> None:
        # The fake panel id must be the only one that can appear: it is in block 12 of the memory read.
        for path in TRACES:
            for o in lines(path):
                if o.get("ch") == "panel" and o.get("dir") == "rx" and o.get("hex", "").startswith("0d3f240b"):
                    self.assertIn("1a2b3c", o["hex"])


if __name__ == "__main__":
    unittest.main()

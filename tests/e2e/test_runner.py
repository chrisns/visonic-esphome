#!/usr/bin/env python3
"""The runner's own tests (tests/e2e/runner.py). Standard library only.

    python3 -B tests/e2e/test_runner.py [-v]

What they prove:
  * a run that the runner is killed out of leaves no process behind: not after SIGKILL,
    which the runner cannot catch, and not after SIGTERM;
  * a process that ignores SIGTERM is killed all the same, by the runner when it is
    there (and the run then fails and says why) and by the guardian when it is not;
  * the test can tell: with the guardian made inert the same kill does leave processes
    behind, the test sees them, and then ends them itself;
  * a scenario that cannot pass makes the runner exit 1, and one that passes makes it exit 0;
  * any address that is not loopback is refused, on the command line and in a scenario,
    before a process is started;
  * the panel-side script lines of every committed oracle trace have a control command.

They need the ESPHome host program (make host-build).
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RUNNER = [sys.executable, "-B", str(HERE / "runner.py")]
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))
import runner  # noqa: E402


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    # A process that has ended and has not been collected by its parent still has a pid.
    done = subprocess.run(["ps", "-o", "stat=", "-p", str(pid)], capture_output=True, text=True, check=False)
    return bool(done.stdout.strip()) and not done.stdout.strip().startswith("Z")


def in_group(group: int) -> list[int]:
    done = subprocess.run(["ps", "-A", "-o", "pid=,pgid=,stat="], capture_output=True, text=True, check=False)
    found = []
    for line in done.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] == str(group) and not parts[2].startswith("Z"):
            found.append(int(parts[0]))
    return found


def listening(port: int) -> bool:
    try:
        socket.create_connection(("127.0.0.1", port), timeout=0.5).close()
        return True
    except OSError:
        return False


class StartedRun:
    """A runner that has started everything and is waiting, and what it started."""

    def __init__(self, test: unittest.TestCase, *extra: str) -> None:
        self.dir = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        self.status_file = self.dir / "status.json"
        self.proc = subprocess.Popen([*RUNNER, str(HERE / "scenarios" / "hold.json"), "--out", str(self.dir / "out"),
                                      "--status", str(self.status_file), *extra], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 30
        while not self.status_file.exists() and time.monotonic() < deadline and self.proc.poll() is None:
            time.sleep(0.05)
        test.assertTrue(self.status_file.exists(), "the runner did not start its processes")
        time.sleep(0.3)  # the status file is written in one go, but let the last process settle
        self.status = json.loads(self.status_file.read_text())
        self.pids = {name: self.status[name] for name in ("guardian", "panel", "cloud", "shim", "firmware")}
        test.addCleanup(self.cleanup)

    def cleanup(self) -> None:
        # Whatever the test did, nothing of this run may outlive it.
        for pid in [self.proc.pid, *self.pids.values()]:
            try:
                os.kill(pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass
        if self.proc.stdout:
            self.proc.stdout.close()

    def wait_all_gone(self, seconds: float) -> list[str]:
        """The names of the processes still alive after waiting up to `seconds`."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            left = [name for name, pid in self.pids.items() if alive(pid)]
            if not left and not in_group(self.status["pgid"]):
                return []
            time.sleep(0.1)
        return [name for name, pid in self.pids.items() if alive(pid)]


class NothingIsLeftBehind(unittest.TestCase):
    def test_a_runner_killed_with_sigkill_leaves_no_process(self) -> None:
        run = StartedRun(self)
        for name, pid in run.pids.items():
            self.assertTrue(alive(pid), f"{name} should be running before the kill")
        ports = run.status["ports"]
        self.assertTrue(listening(ports["control_port"]) and listening(ports["shim_port"]))
        os.kill(run.proc.pid, signal.SIGKILL)  # the runner gets no chance to clean up
        run.proc.wait(timeout=5)
        self.assertEqual(run.wait_all_gone(12), [], "processes outlived a runner that was killed")
        self.assertEqual(in_group(run.status["pgid"]), [])
        # Their ports are free again.
        for key in ("uart_port", "control_port", "tcp_port", "https_port", "shim_port"):
            self.assertFalse(listening(ports[key]), f"something still listens on the {key}")
        log = (Path(run.status["out"]) / "guardian.log").read_text()
        self.assertIn("still running", log)

    def test_a_runner_ended_with_sigterm_cleans_up_and_says_it_failed(self) -> None:
        run = StartedRun(self)
        os.kill(run.proc.pid, signal.SIGTERM)
        self.assertEqual(run.proc.wait(timeout=20), 1)
        self.assertEqual(run.wait_all_gone(5), [])
        self.assertIn("interrupted", run.proc.stdout.read().decode())
        verdict = json.loads((Path(run.status["out"]) / "verdict.json").read_text())
        self.assertFalse(verdict["passed"])

    def test_control_without_a_working_guardian_the_kill_does_leave_processes(self) -> None:
        # The same kill with the guardian made inert. If this found nothing left behind,
        # the two tests above would prove nothing.
        run = StartedRun(self, "--inert-guardian")
        os.kill(run.proc.pid, signal.SIGKILL)
        run.proc.wait(timeout=5)
        time.sleep(2.0)
        # (The shim ends by itself when the runner's end of its input closes. The others do not.)
        survivors = [name for name in ("panel", "cloud", "firmware") if alive(run.pids[name])]
        self.assertEqual(survivors, ["panel", "cloud", "firmware"], "with no guardian these should have survived")
        os.killpg(run.status["pgid"], signal.SIGKILL)  # end them ourselves
        self.assertEqual(run.wait_all_gone(5), [])


# A program that takes the place of the host program and will not end when asked to.
# It is a /bin/sh script, not Python: the runner starts it with DYLD_INSERT_LIBRARIES set to
# the net fence, and a hardened Python (as on GitHub's macOS runners) can refuse to start
# with that, while macOS drops the variable for its own /bin/sh. The sleeps inherit the
# ignored signals and share the process group, so SIGKILL to the group ends them all.
STUBBORN = """#!/bin/sh
trap '' TERM INT HUP
echo "net_fence: active"
echo "[I][visonic:000]: boot self-test: PASS"
while :; do sleep 0.2; done
"""


def stubborn_program() -> Path:
    path = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-")) / "stubborn"
    path.write_text(STUBBORN)
    path.chmod(0o755)
    return path


def _firmware_text(run: "StartedRun") -> str:
    out = Path(run.status["out"])
    text = ""
    for name in ("firmware.log", "firmware.raw"):
        try:
            text += (out / name).read_text(errors="replace")
        except OSError:
            pass
    return text


class AProcessThatIgnoresSigterm(unittest.TestCase):
    def test_the_runner_kills_it_and_says_so(self) -> None:
        out = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        status = out / "status.json"
        done = subprocess.run([*RUNNER, str(HERE / "scenarios" / "boot.json"), "--out", str(out / "out"), "--status", str(status),
                               "--program", str(stubborn_program())], capture_output=True, text=True, check=False, timeout=60)
        # The scenario itself was met (the line came), and the run still fails: a process had to be killed.
        self.assertEqual(done.returncode, 1, done.stdout + done.stderr)
        self.assertIn("ignored SIGTERM and had to be killed: firmware", done.stderr)
        pids = json.loads(status.read_text())
        self.assertFalse(alive(pids["firmware"]), "the process that ignored SIGTERM is still running")
        self.assertEqual(in_group(pids["pgid"]), [])

    def test_the_guardian_kills_it_when_the_runner_is_gone(self) -> None:
        # The runner is killed, so the guardian is alone with a process that ignores SIGTERM.
        # It must go on to SIGKILL after its grace period.
        run = StartedRun(self, "--program", str(stubborn_program()))
        self.assertTrue(alive(run.pids["firmware"]))
        # The stub sets SIG_IGN before it prints its self-test line. Under a loaded machine 0.3 s
        # was not always enough for that (night check 4, 20 Dec 2026), so wait for the line.
        deadline = time.monotonic() + 20
        while "boot self-test: PASS" not in _firmware_text(run) and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertIn("boot self-test: PASS", _firmware_text(run), "the stub never said it ignores SIGTERM")
        os.kill(run.proc.pid, signal.SIGKILL)
        run.proc.wait(timeout=5)
        self.assertEqual(run.wait_all_gone(15), [], "a process that ignores SIGTERM outlived the runner")
        self.assertEqual(in_group(run.status["pgid"]), [])
        log = (Path(run.status["out"]) / "guardian.log").read_text()
        self.assertIn("ignored SIGTERM", log)
        self.assertIn("Sending SIGKILL to the group", log)


class Verdicts(unittest.TestCase):
    def run_scenario(self, name: str, *extra: str) -> subprocess.CompletedProcess:
        out = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        return subprocess.run([*RUNNER, str(HERE / "scenarios" / name), "--out", str(out), *extra], capture_output=True, text=True, check=False)

    def test_a_scenario_that_passes_exits_0_and_leaves_the_transcripts(self) -> None:
        out = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        done = subprocess.run([*RUNNER, str(HERE / "scenarios" / "boot.json"), "--out", str(out)], capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("boot: pass", done.stdout)
        for name in ("firmware.log", "panel.jsonl", "panel-verdict.json", "cloud.jsonl", "cloud-verdict.jsonl", "shim.log", "verdict.json"):
            self.assertTrue((out / name).exists(), name)
        self.assertIn("boot self-test: PASS", (out / "firmware.log").read_text())
        self.assertIn("net_fence: active", (out / "firmware.log").read_text())
        self.assertTrue(json.loads((out / "cloud-verdict.jsonl").read_text().splitlines()[-1])["ok"])

    def test_a_scenario_that_cannot_pass_exits_1_and_says_why(self) -> None:
        done = self.run_scenario("never.json")
        self.assertEqual(done.returncode, 1, done.stdout + done.stderr)
        self.assertIn("did not log", done.stderr)
        self.assertIn("never: FAIL", done.stdout)

    def test_a_missing_program_is_a_setup_error(self) -> None:
        done = self.run_scenario("boot.json", "--program", "/nonexistent/program")
        self.assertEqual(done.returncode, 2)
        self.assertIn("make host-build", done.stderr)


class CloudStopsFirst(unittest.TestCase):
    """A run that ends between a hang-up and the redial it is owed: the mock cloud is stopped before the host program."""

    def stopped(self, args: list[str]) -> bool:
        with tempfile.TemporaryDirectory() as tmp:
            run = runner.Run(Path(tmp))
            run.procs = {name: subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"]) for name in ("cloud", "firmware")}
            try:
                runner.stop_cloud_first(run, args)
                self.assertIsNone(run.procs["firmware"].poll())  # still there to dial again
                return run.procs["cloud"].poll() is not None
            finally:
                for proc in run.procs.values():
                    proc.kill()
                    proc.wait()

    def test_only_a_cloud_that_waits_for_its_needs_is_stopped_early(self) -> None:
        self.assertTrue(self.stopped(["--until-met", "400"]))
        self.assertFalse(self.stopped([]))


class LoopGate(unittest.TestCase):
    """fixt (test review F6): the loop gate of the integrated firmware can fail, each way."""

    PLANTED = "[x] loop report: a 80 ms stall planted on the loop thread (negative control)\n"

    @staticmethod
    def log(*windows: tuple[int, int, int]) -> str:
        lines = ["[x] integration test: PowerLink reached"]
        for gap, slow, rt in windows:
            lines.append(f"[x] loop report: window_ms=5000 passes=300 max_tick_gap_ms={gap} max_pass_us=900 "
                         f"passes_over_budget={slow} realtime={rt}")
        return "\n".join(lines) + "\n"

    def test_the_loop_gate_passes_only_a_loop_that_kept_time(self) -> None:
        spec = {"after_log": "PowerLink reached", "max_tick_gap_ms": 50, "min_reports": 3}
        self.assertEqual(runner.loop_gate_judge(spec, self.log((20, 0, 1), (22, 0, 1), (19, 0, 1))), [])
        self.assertTrue(runner.loop_gate_judge(spec, self.log((20, 0, 1), (85, 0, 1), (19, 0, 1))))   # a stall
        self.assertTrue(runner.loop_gate_judge(spec, self.log((20, 0, 1), (22, 1, 1), (19, 0, 1))))   # a pass over budget
        self.assertTrue(runner.loop_gate_judge(spec, self.log((20, 0, 1), (22, 0, 0), (19, 0, 1))))   # time-shared
        self.assertTrue(runner.loop_gate_judge(spec, self.log((20, 0, 1))))                           # too few windows
        self.assertTrue(runner.loop_gate_judge(spec, "[x] loop report: nothing else\n"))             # never started


    def test_a_negative_control_ends_only_once_the_gate_has_failed(self) -> None:
        """perf (round 2): loop_gate.end_when_caught ends a run early only when the gate has its
        reports and one of them breaks the gap limit, so the run can only fail by it."""
        spec = {"after_log": "PowerLink reached", "max_tick_gap_ms": 50, "min_reports": 3}
        self.assertFalse(runner.loop_gate_caught(spec, self.log((20, 0, 1), (22, 0, 1), (19, 0, 1))))  # kept time
        self.assertFalse(runner.loop_gate_caught(spec, self.log((20, 0, 1), (85, 0, 1))))             # too few reports yet
        self.assertFalse(runner.loop_gate_caught(spec, self.log((20, 0, 1), (49, 0, 1), (19, 0, 1))))  # under the limit
        self.assertFalse(runner.loop_gate_caught(spec, "[x] loop report: window_ms=1 passes=1 max_tick_gap_ms=90 max_pass_us=1 "
                                                       "passes_over_budget=0 realtime=1\n" * 5))      # before the start line
        # A gap before the stall is planted (load on the machine) must not end the run: the stall
        # would then never be planted, and the negative control would prove nothing.
        self.assertFalse(runner.loop_gate_caught(spec, self.log((20, 0, 1), (85, 0, 1), (19, 0, 1))))
        early = self.log((20, 0, 1), (85, 0, 1), (19, 0, 1)) + self.PLANTED + self.log((20, 0, 1)).split("\n", 1)[1]
        self.assertFalse(runner.loop_gate_caught(spec, early), "a gap before the planted stall")
        caught = self.log((20, 0, 1), (19, 0, 1)) + self.PLANTED + self.log((85, 0, 1)).split("\n", 1)[1]
        self.assertTrue(runner.loop_gate_caught(spec, caught))
        self.assertTrue(runner.loop_gate_judge(spec, caught), "whatever ends the run early, the gate itself fails it")

    def test_the_wait_stops_when_the_gate_has_caught_its_gap(self) -> None:
        class Proc:
            def poll(self):
                return None

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "firmware.raw").write_text(self.log((20, 0, 1), (19, 0, 1)) + self.PLANTED + self.log((85, 0, 1)).split("\n", 1)[1])
            run = SimpleNamespace(out=out, procs={"firmware": Proc()})
            spec = {"after_log": "PowerLink reached", "max_tick_gap_ms": 50, "min_reports": 3}
            begun = time.monotonic()
            self.assertIsNone(runner.wait_for_log(run, "integration test: PASS", 30, stop=lambda log: runner.loop_gate_caught(spec, log)))
            self.assertLess(time.monotonic() - begun, 5, "the wait must end when the gate has caught its gap")
            begun = time.monotonic()
            self.assertIsNone(runner.wait_for_log(run, "integration test: PASS", 0.5))
            self.assertGreaterEqual(time.monotonic() - begun, 0.5, "with no stop test, the wait runs to its time")

    def test_only_the_negative_control_ends_early(self) -> None:
        """end_when_caught belongs to the planted stall alone: a scenario that must pass may not end early."""
        for path in sorted((runner.HERE / "scenarios").glob("*.json")):
            scenario = json.loads(path.read_text())
            if scenario.get("loop_gate", {}).get("end_when_caught"):
                self.assertIn("VCORE_LOOP_STALL_MS", scenario.get("firmware", {}).get("env", {}), path.name)
                self.assertNotIn("known_problems", scenario, path.name)


class KnownProblems(unittest.TestCase):
    """fixt (F6): a pin hides only its own problem, never the loop gate, and fails when unseen."""

    def test_pins(self) -> None:
        known = [{"match": "image_ack_late", "why": "a finding"}]
        self.assertEqual(runner.pin_known(known, ["mock: image_ack_late x"])[0], [])
        self.assertEqual(len(runner.pin_known(known, ["mock: image_ack_late x", "something new"])[0]), 1)
        self.assertEqual(len(runner.pin_known(known, [])[0]), 1)                                    # gone: re-pin
        self.assertEqual(len(runner.pin_known([{"match": "gap", "why": "w"}], ["loop gate: the largest gap was 90 ms"])[0]), 2)


class MockVerdicts(unittest.TestCase):
    """Finding M1 of the Phase 1 harness review: what the mocks recorded is judged in every
    kind of run. Before, a `boot` run passed on one log line whatever the program did."""

    BREAKER = str(HERE / "rule_breaker.py")

    def run_breaker(self, what: str) -> tuple[subprocess.CompletedProcess, Path]:
        out = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        env = {**os.environ, "VCORE_BREAK": what, "PYTHONDONTWRITEBYTECODE": "1"}
        # The runner starts --program by its path, inside net_fence. A shebang that goes
        # through /usr/bin/env (or any other system path) makes macOS drop
        # DYLD_INSERT_LIBRARIES, and the run fails "without net_fence" whatever the breaker
        # does. So the program the runner sees names this interpreter on its first line.
        python = os.path.realpath(sys.executable)
        self.assertFalse(python.startswith(("/usr/bin/", "/bin/", "/System/")),
                         f"{python} is a system path that drops net_fence: run the tests with another Python (PY=...)")
        program = out.parent / f"{out.name}-breaker"
        program.write_text(f"#!{python} -B\nimport runpy\nrunpy.run_path({self.BREAKER!r}, run_name='__main__')\n")
        program.chmod(0o755)
        self.addCleanup(program.unlink)
        done = subprocess.run([*RUNNER, str(HERE / "scenarios" / "boot.json"), "--out", str(out), "--program", str(program)],
                              capture_output=True, text=True, check=False, env=env)
        return done, out

    def test_a_program_that_breaks_a_rule_of_the_mock_panel_fails_a_boot_run(self) -> None:
        done, out = self.run_breaker("ack")
        self.assertEqual(done.returncode, 1, done.stdout + done.stderr)
        self.assertIn("broken rules: ack_unsolicited", done.stderr)
        # It did log the line the run waits for: only the mock's verdict failed it.
        self.assertIn("boot self-test: PASS", (out / "firmware.log").read_text())

    def test_the_same_program_breaking_nothing_passes(self) -> None:
        done, out = self.run_breaker("none")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        verdict = json.loads((out / "panel-verdict.json").read_text())
        self.assertEqual(verdict["state"]["profile"], "firmware")  # the default for every run (M7)

    def facts(self, rules: str = "", summary: dict | None = None) -> dict:
        count = len(rules.split())
        return {"panel": {"state": {"dropped": 0, "unsatisfied": 0, "profile": "firmware"},
                          "violations": {"count": count, "rules": rules, "first": rules}},
                "cloud_summary": {"ok": True, "findings": 0, "requirements": 1, "requirements_unmet": 0} if summary is None else summary}

    def test_judge_mocks(self) -> None:
        self.assertEqual(runner.judge_mocks({}, self.facts()), [])
        self.assertTrue(runner.judge_mocks({}, self.facts("login_while_armed")))
        allowed = {"panel": {"allow_violations": ["login_while_armed"], "why": {"login_while_armed": "a reason"}}}
        self.assertEqual(runner.judge_mocks(allowed, self.facts("login_while_armed")), [])
        self.assertTrue(runner.judge_mocks({"panel": {"allow_violations": ["login_while_armed"]}}, self.facts("login_while_armed")))
        self.assertTrue(runner.judge_mocks({}, self.facts(summary={})))  # no cloud verdict
        self.assertTrue(runner.judge_mocks({}, self.facts(summary={"ok": False, "findings": 0})))
        self.assertTrue(runner.judge_mocks({}, self.facts(summary={"ok": True, "findings": 2})))
        dropped = self.facts()
        dropped["panel"]["state"]["dropped"] = 1
        self.assertTrue(runner.judge_mocks({}, dropped))
        oracle = self.facts()
        oracle["panel"]["state"]["profile"] = "oracle"
        self.assertTrue(runner.judge_mocks({}, oracle))


class NothingSetAside(unittest.TestCase):
    """Phase 7: no failed gate attempt is ever set aside and run again.

    Before, a run that failed on the loop gap alone was set aside when a sleeping thread of the
    same program had also been woken late. With the loop thread in the real-time class that
    thread says nothing about the loop, and an 80 ms stall planted in the firmware was set aside
    in 2 of 6 attempts on 18 Dec 2026 (the Phase 7 report section 1)."""

    PLANTED = dict(bytes=25584, expected=25584, adapter_rx=25584, tapped=25584, tapped_crc32="18dabf3f", acks_left=0,
                   max_tick_gap_ms=96, ring_model_lost=0, job="ok", max_pass_ms=0, over_budget=0, reentered=0, protocol_errors=0,
                   disconnects=0, probe_worst_late_ms=54, loop_rt=1, planted_stall_ms=80)

    def test_a_gap_failure_is_run_once_and_counts(self) -> None:
        calls = []
        line = "gate self-test RESULT: FAIL mode=worker " + " ".join(f"{k}={v}" for k, v in self.PLANTED.items())

        def fake_run(scenario, out, program, status, inert):
            calls.append(1)
            out.mkdir(parents=True, exist_ok=True)
            (out / "verdict.json").write_text(json.dumps({
                "scenario": scenario["name"], "passed": False, "result_line": line, "runner_timer_worst_late_ms": 40.0,
                "panel_bytes_sent": 25584, "panel_crc32": "18dabf3f", "cloud_summary": {},
                "problems": ["the loop stood still for 96 ms (limit 50)", "the host program's own verdict is FAIL: ..."]}))
            return ["the loop stood still for 96 ms (limit 50)", "the host program's own verdict is FAIL: ..."]

        saved = runner.run_scenario
        runner.run_scenario = fake_run
        try:
            with tempfile.TemporaryDirectory() as tmp:
                code = runner.main([str(HERE / "scenarios" / "gate_tls_slow_5.json"), "--out", tmp])
                verdict = json.loads((Path(tmp) / "verdict.json").read_text())
        finally:
            runner.run_scenario = saved
        self.assertEqual(code, 1)
        self.assertEqual(len(calls), 1, "a failed gate attempt was run again")
        self.assertEqual(verdict.get("attempts"), 1)
        self.assertEqual(verdict.get("discarded", []), [])
        self.assertFalse(hasattr(runner, "noise_reason"), "the set-aside rule is back")


def _passing_gate_facts(**over: object) -> tuple[dict, dict]:
    """A gate run that passes, as gate_tls_slow_5 did on 18 Dec 2026, with fields replaced."""
    got = dict(mode="worker", bytes=25584, expected=25584, adapter_rx=25584, tapped=25584, tapped_crc32="18dabf3f", acks_sent=6,
               acks_left=0, max_tick_gap_ms=17, ticks=540, ring_model_lost=0, job="ok", job_limit_ms=25000, job_reported_after_ms=5010,
               job_freed_after_ms=5010, reply_bytes=188, stream_ms=9190, max_pass_ms=0, over_budget=0, reentered=0, protocol_errors=0,
               disconnects=0, probe_worst_late_ms=25, loop_rt=1, planted_stall_ms=0)
    got.update(over)
    verdict = "FAIL" if int(got["max_tick_gap_ms"]) >= 50 else "PASS"
    line = f"gate self-test RESULT: {verdict} " + " ".join(f"{k}={v}" for k, v in got.items() if v is not None)
    scenario = {"name": "gate_tls_slow_5", "kind": "stall_gate", "_plan": {"total": 25584},
                "gate": {"zone": 4, "pictures": 2, "stall_s": 5, "job_ms": 25000, "expect_job": "ok", "expect": "pass"}}
    facts = {"result_line": line, "panel_bytes_sent": 25584, "panel_crc32": "18dabf3f",
             "cloud_summary": {"ok": True, "findings": 0, "tls_failures": 0, "polls": 1, "polls_bad": 0, "faults_applied": 1},
             "panel": {"state": {"captures_done": 1}, "violations": {"rules": ""}, "counts": {"image_acknowledged": 3, "image_resent": 0},
                       "judge": {"image_acks": 3, "image_ack_latency_max_ms": 32}}}
    return scenario, facts


class RealTimeLoop(unittest.TestCase):
    """Phase 7: a gate run counts only when the loop thread ran in the real-time class
    (components/visonic/va_realtime.h). A time-shared loop's gap measures the machine."""

    def test_the_fixture_passes(self) -> None:
        self.assertEqual(runner.gate_judge(*_passing_gate_facts()), [])

    def test_a_time_shared_loop_fails(self) -> None:
        self.assertTrue(any("real-time" in p for p in runner.gate_judge(*_passing_gate_facts(loop_rt=0))))
        self.assertTrue(any("real-time" in p for p in runner.gate_judge(*_passing_gate_facts(loop_rt=None))))

    def test_the_negative_control_needs_it_too(self) -> None:
        scenario, facts = _passing_gate_facts(loop_rt=0, mode="inline", max_tick_gap_ms=5037, ring_model_lost=17294)
        scenario["gate"]["expect"] = "fail"
        self.assertTrue(any("real-time" in p for p in runner.gate_judge(scenario, facts)))


class PlantedStall(unittest.TestCase):
    """Phase 7: the gap's own negative control. A run with an 80 ms stall planted on the loop
    thread must fail at the first attempt, and the gap check must be among the reasons."""

    def verdict(self, **over: object) -> dict:
        got = dict(NothingSetAside.PLANTED)
        got.update(over)
        return {"passed": False, "attempts": 1, "discarded": [],
                "result_line": "gate self-test RESULT: FAIL mode=worker " + " ".join(f"{k}={v}" for k, v in got.items()),
                "problems": [f"the loop stood still for {got['max_tick_gap_ms']} ms (limit 50)", "the host program's own verdict is FAIL: ..."]}

    def test_a_proper_failure_is_accepted(self) -> None:
        self.assertEqual(runner.planted_stall_judge(self.verdict(), 80), [])

    def test_anything_else_is_not(self) -> None:
        self.assertTrue(runner.planted_stall_judge({**self.verdict(), "passed": True}, 80))
        self.assertTrue(runner.planted_stall_judge({**self.verdict(), "attempts": 2}, 80))
        self.assertTrue(runner.planted_stall_judge({**self.verdict(), "discarded": ["x"]}, 80))
        self.assertTrue(runner.planted_stall_judge(self.verdict(max_tick_gap_ms=45), 80))      # the stall did not show
        self.assertTrue(runner.planted_stall_judge(self.verdict(planted_stall_ms=0), 80))      # it was never planted
        self.assertTrue(runner.planted_stall_judge(self.verdict(loop_rt=0), 80))
        other = self.verdict()
        other["problems"] = ["bytes lost or gained: ...", "the host program's own verdict is FAIL: ..."]
        self.assertTrue(runner.planted_stall_judge(other, 80), "a control the gap check did not catch proves nothing about it")
        knock_on = self.verdict()
        knock_on["problems"] = knock_on["problems"] + ["an image was acknowledged 370 ms after its last byte ..."]
        self.assertEqual(runner.planted_stall_judge(knock_on, 80), [], "what a real stall knocks on is allowed")


class StreamBytes(unittest.TestCase):
    """Harness review M5: what crossed the line is measured by the mock panel (the bytes it
    sent and their CRC-32), and the program under test has to show the same CRC-32 at its
    tap. A count alone can be right while the bytes are wrong."""

    GOOD = {"bytes": "300", "expected": "300", "adapter_rx": "300", "tapped": "300", "tapped_crc32": "1a2b3c4d"}

    def test_the_mock_sides_count_and_hash_decide(self) -> None:
        facts = {"panel_bytes_sent": 300, "panel_crc32": "1a2b3c4d"}
        self.assertEqual(runner.bytes_judge(dict(self.GOOD), facts, 300), [])
        self.assertTrue(runner.bytes_judge({**self.GOOD, "tapped_crc32": "1a2b3c4e"}, facts, 300))   # same count, other bytes
        self.assertTrue(runner.bytes_judge({k: v for k, v in self.GOOD.items() if k != "tapped_crc32"}, facts, 300))
        self.assertTrue(runner.bytes_judge(dict(self.GOOD), {**facts, "panel_bytes_sent": 299}, 300))  # the plan
        self.assertTrue(runner.bytes_judge({**self.GOOD, "tapped": "301"}, facts, 300))

    def test_the_mock_panels_hash_is_of_what_it_sent(self) -> None:
        lines = [{"ch": "panel", "dir": "rx", "hex": "0d02"}, {"ch": "panel", "dir": "tx", "hex": "ffff"},
                 {"ch": "panel", "dir": "rx", "hex": "43ba0a"}, {"ch": "panel", "dir": "rx", "hex": "00", "heard": False}]
        count, crc = runner.panel_stream(lines)
        self.assertEqual((count, crc), (5, f"{zlib.crc32(bytes.fromhex('0d0243ba0a')):08x}"))


class Pending(unittest.TestCase):
    """Finding M9: negative cases of the definition of done that cannot run yet are committed
    as `pending` scenarios. Each is counted here and fails, with what it waits for."""

    def test_every_pending_scenario_fails_and_says_what_it_waits_for(self) -> None:
        pending = [p for p in sorted((HERE / "scenarios").glob("*.json")) if json.loads(p.read_text()).get("kind") == "pending"]
        names = {p.stem for p in pending}
        for wanted in ("cl_hangup_every_few_seconds", "cl_request_during_local_command", "ce_config_write_refused_while_armed"):
            self.assertIn(wanted, names)
        for path in pending:
            scenario = json.loads(path.read_text())
            self.assertTrue(scenario.get("waits_for") and scenario.get("definition_of_done"), path.name)
            done = subprocess.run([*RUNNER, str(path)], capture_output=True, text=True, check=False)
            self.assertEqual(done.returncode, 2, path.name)
            self.assertIn("PENDING", done.stderr)
            self.assertIn(scenario["waits_for"][:40], done.stderr)


class LoopbackOnly(unittest.TestCase):
    def refused(self, *args: str) -> str:
        status = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-")) / "status.json"
        done = subprocess.run([*RUNNER, *args, "--status", str(status)], capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 2, done.stdout + done.stderr)
        self.assertFalse(status.exists(), "a process was started for an address that is not loopback")
        self.assertIn("127.0.0.0/8", done.stderr)
        return done.stderr

    def test_an_address_on_the_command_line_that_is_not_loopback_is_refused(self) -> None:
        scenario = str(HERE / "scenarios" / "boot.json")
        for address in ("192.0.2.1", "0.0.0.0", "localhost", "::1", "127.0.0.1.example", "10.0.0.1", ""):
            self.assertIn(f"'{address}'", self.refused(scenario, "--bind", address))

    def test_an_address_in_a_scenario_that_is_not_loopback_is_refused(self) -> None:
        folder = Path(tempfile.mkdtemp(prefix="vcore-e2e-test-"))
        for address in ("192.0.2.1", "0.0.0.0", "example.invalid"):
            scenario = folder / "outside.json"
            scenario.write_text(json.dumps({"kind": "boot", "bind": address}))
            self.refused(str(scenario))

    def test_the_guard_itself(self) -> None:
        self.assertEqual(runner.require_loopback("127.0.0.1", "x"), "127.0.0.1")
        self.assertEqual(runner.require_loopback("127.9.8.7", "x"), "127.9.8.7")
        for address in ("128.0.0.1", "127.0.0", "127.0.0.1 ", "0x7f.0.0.1", "127.1", "1.127.0.0"):
            with self.assertRaises(runner.SetupError):
                runner.require_loopback(address, "x")


class TraceSteps(unittest.TestCase):
    def test_every_panel_step_of_every_committed_trace_has_a_control_command(self) -> None:
        traces = sorted((ROOT / "tests" / "scenarios").glob("mo_*.jsonl"))
        self.assertGreaterEqual(len(traces), 50)
        total, unknown = 0, []
        for trace in traces:
            steps, missing = runner.steps_from_trace(trace)
            total += len(steps)
            unknown += [f"{trace.name}: {text}" for text in missing]
            self.assertEqual(steps, sorted(steps, key=lambda step: step["at_s"]))
        self.assertEqual(unknown, [], "script lines of the oracle with no command on the mock panel's control port")
        self.assertGreater(total, 15)
        # One of each form, as the control port takes it.
        steps, _ = runner.steps_from_trace(ROOT / "tests" / "scenarios" / "mo_03_zone_open_close.jsonl")
        self.assertIn("zone 2 open", [step["panel"] for step in steps])
        self.assertIn("zone 2 close", [step["panel"] for step in steps])


if __name__ == "__main__":
    unittest.main(verbosity=2)

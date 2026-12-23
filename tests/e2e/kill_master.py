#!/usr/bin/env python3
"""Phase 3b kill tests of the host binary (boot-recovery.md BR-15, BR-13, BR-16, BR-12).

For each case: the mock panel (firmware profile) and the host program that runs the master
(tests/esphome/vcore-host-master.yaml) on loopback; the program is killed with SIGKILL at a
moment named by its own log (at the login, mid enrol, after an arm was written, inside a
capture), then started again over the same preference directory. The case passes when, after
the restart, the master is running again, the mock panel holds no open session, and the mock
recorded none of the rules a restart could break: a login inside the session gap, a login
while armed, more logins than a start may make. An arm is never written twice.

    python3 -B tests/e2e/kill_master.py --program PATH [--out DIR] [case ...]

127.0.0.1 only. Every process is started in the runner's guardian group and stopped by it.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import signal
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import runner  # noqa: E402  the live runner's process handling, reused as it is

# The rules of the mock panel a restart of the master must not break (mock-panel.md section 3).
FORBIDDEN = ("session_gap", "login_while_armed", "start_login_max", "login_in_session")

CASES = {
    # name: (log line to kill at, extra wait after it in s, env for the first run, what the restart must reach)
    "at_login": (r"master mode: DOWNLOAD", 0.0, {}, r"master test: PowerLink reached|master mode: POWERLINK"),
    "mid_enrol": (r"master mode: STANDARD_PLUS", 2.2, {}, r"master mode: POWERLINK"),
    "mid_command": (r"master test: arm away answered SUCCESS", 0.0, {"VCORE_MASTER_TEST": "arm_cycle"}, r"master limited mode reason|master mode: POWERLINK"),
    "mid_image": (r"master mode: POWERLINK", 0.0, {}, r"master mode: POWERLINK"),
}


def wait_log(path: Path, pattern: str, seconds: float, after: int = 0) -> bool:
    deadline = time.monotonic() + seconds
    rx = re.compile(pattern)
    while time.monotonic() < deadline:
        if path.exists() and rx.search(path.read_text(errors="replace")[after:]):
            return True
        time.sleep(0.1)
    return False


def wait_sent(control_port: int, seconds: float) -> bool:
    """True once the mock panel has received an arm or disarm command (A1)."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if int(runner.control(control_port, "counts").get("rx_a1", 0)) > 0:
            return True
        time.sleep(0.02)
    return False


def arms_written(record: Path) -> int:
    """The arms among the A1 commands the panel received. A1 is the disarm too, with 00 as its fifth byte."""
    rows = [json.loads(line) for line in record.read_text().splitlines() if line.strip()]
    frames = [bytes.fromhex(row["hex"]) for row in rows if row.get("dir") == "tx" and row.get("hex", "").startswith("0da1")]
    return sum(len(frame) > 4 and frame[4] != 0 for frame in frames)


def run_case(name: str, program: Path, out: Path) -> list[str]:
    kill_at, extra, env_first, reach = CASES[name]
    out.mkdir(parents=True, exist_ok=True)
    (out / "prefs").mkdir(exist_ok=True)
    fence = runner.ESPHOME_TESTS / "build" / "net_fence.dylib"
    if not fence.is_file():
        # fixt (test review F9): built here as the runner builds it. Without it the program
        # does not start at all and every case failed for that alone.
        import subprocess
        fence.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["/usr/bin/clang", "-dynamiclib", "-O1", "-o", str(fence), str(runner.ESPHOME_TESTS / "net_fence.c")], check=True)
    problems: list[str] = []
    run = runner.Run(out)
    try:
        run.start_guardian()
        run.start("panel", [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                            "--profile", "firmware", "--record", str(out / "panel.jsonl")], runner.TOOLS, stderr_file="panel.err")
        ports = run.ready("panel")
        runner.require_loopback(str(ports.get("host", "")), "the mock panel's address")
        env = dict(os.environ)
        env.update(ESPHOME_PREFDIR=str(out / "prefs"), DYLD_INSERT_LIBRARIES=str(fence), VCORE_PANEL_PORT=str(ports["uart_port"]))
        # The first-flash step: a new device with a full login bucket (tools/first_boot.py).
        import subprocess
        subprocess.run([sys.executable, "-B", str(runner.TOOLS / "first_boot.py"), str(out / "prefs" / "vcore-host-master.prefs")],
                       check=True, stdout=subprocess.DEVNULL)
        first = dict(env, **env_first)
        log1 = out / "first.raw"
        run.start("firmware", [str(program)], out, env=first, stdout_file="first.raw")
        if not wait_log(log1, kill_at, 150):
            return [f"the first run never logged '{kill_at}'"]
        if name == "mid_image":
            runner.control(ports["control_port"], "capture 4 3")
            time.sleep(4.0)  # inside the capture: the panel is sending its first file
        if name == "mid_command" and not wait_sent(ports["control_port"], 5):
            return ["the arm never reached the mock panel"]
        time.sleep(extra)
        run.procs["firmware"].send_signal(signal.SIGKILL)
        run.procs["firmware"].wait(timeout=5)
        before = runner.control(ports["control_port"], "state")
        sent = int(runner.control(ports["control_port"], "counts").get("rx_a1", 0))
        # Restart over the same preferences, with no test cycle: nothing may be replayed.
        log2 = out / "second.raw"
        run.start("firmware", [str(program)], out, env=env, stdout_file="second.raw")
        if not wait_log(log2, reach, 150):
            problems.append(f"after the restart the program never logged '{reach}'")
        time.sleep(3.0)
        state = runner.control(ports["control_port"], "state")
        violations = runner.control(ports["control_port"], "violations")
        counts = runner.control(ports["control_port"], "counts")
        (out / "panel-verdict.json").write_text(json.dumps({"before_restart": before, "state": state, "violations": violations,
                                                            "counts": counts}, indent=1) + "\n")
        if state.get("session", "none") != "none":
            problems.append(f"the mock panel still holds a session after the restart: {state.get('session')}")
        rules = str(violations.get("rules", ""))
        for rule in FORBIDDEN:
            if rule in rules:
                problems.append(f"the mock panel recorded '{rule}' ({violations.get('first', '')})")
        # The test cycle disarms about 0.3 s after its arm, so on a slow machine the kill can come after both.
        if name == "mid_command" and int(counts.get("rx_a1", 0)) != sent:
            problems.append(f"the restart wrote {int(counts.get('rx_a1', 0)) - sent} arm or disarm commands of its own")
        runner.control(ports["control_port"], "quit")
    except (runner.SetupError, OSError, ValueError) as err:
        problems.append(f"setup: {err}")
    finally:
        run.stop_all()
        for raw in ("first.raw", "second.raw"):
            if (out / raw).exists():
                (out / raw.replace(".raw", ".log")).write_text(re.sub(r"\x1b\[[0-9;]*m", "", (out / raw).read_text(errors="replace")))
                (out / raw).unlink()
    if name == "mid_command" and not problems and (arms := arms_written(out / "panel.jsonl")) != 1:
        problems.append(f"the arm was written {arms} times, not once")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--program", type=Path, required=True)
    ap.add_argument("--out", type=Path, default=None)
    ap.add_argument("cases", nargs="*", default=list(CASES))
    args = ap.parse_args()
    base = (args.out or Path(tempfile.mkdtemp(prefix="kill_master_"))).resolve()
    failed = 0
    for name in args.cases:
        out = base / name
        if out.exists():
            for f in sorted(out.rglob("*"), reverse=True):
                f.unlink() if f.is_file() else f.rmdir()
        problems = run_case(name, args.program.resolve(), out)
        print(f"kill_master: {name}: {'pass' if not problems else 'FAIL'}")
        for p in problems:
            print(f"  {p}")
        failed += bool(problems)
    print(f"kill_master: {len(args.cases) - failed} of {len(args.cases)} cases passed (transcripts in {base})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""The live host runner: one scenario, end to end, on this machine.

It starts the mock panel's TCP server and the mock cloud on loopback ports that the system
picks, a TLS shim in front of the mock cloud's HTTPS port, and the ESPHome host program
pointed at them. It plays the scenario's steps, waits for the verdict, collects what each
side wrote into one directory, stops everything and says pass or fail.

    runner.py SCENARIO.json [--out DIR] [--program PATH] [--status FILE]
    runner.py --list
    runner.py --steps-from-trace TRACE.jsonl     the panel steps of an oracle trace, as scenario steps

Exit status: 0 pass, 1 fail, 2 the run could not be set up (a bad scenario, a missing
program, an address that is not loopback).

What ends up in the output directory:
    firmware.log          the host program's log, without colour codes
    panel.jsonl           the mock panel's recording of both directions of the serial line
    panel-verdict.json    the mock panel's own state, counters and broken rules at the end
    cloud.jsonl           the mock cloud's transcript
    cloud-verdict.jsonl   the mock cloud's verdict. Its last line is the summary
    shim.log              the TLS shim's connections
    verdict.json          what this runner concluded, and why, and its wall time (wall_s)

Rules it keeps (tests/e2e/test_runner.py proves each):
  * 127.0.0.1 only. Any other address, in the scenario or on the command line, is refused
    before a process is started. The mocks bind loopback in their own code, the host
    program runs inside net_fence, and its open sockets are checked while it runs.
  * No process is left behind, however the runner ends. Everything it starts is in the
    process group of guardian.py, which ends the group when the runner's pipe closes.
  * It never builds, uploads or contacts anything. The program must have been built
    (make host-build).

A real-time limit on a shared machine: the stall gate requires that the host program's
loop never stands still for 50 ms. A time-shared thread on a Mac can be woken tens of
milliseconds late by the machine alone (timer coalescing, a clamped QoS, a busy machine). So
in the gate the host program puts its loop thread in the real-time class
(components/visonic/va_realtime.h), says so in its result line (loop_rt=1), and the runner
fails a gate run that did not. Nothing is ever set aside and run again: every attempt counts.
A thread inside the program that only sleeps 5 ms at a time (probe_worst_late_ms) and a timer
of the runner's own still record how busy the machine was. They decide nothing.

Standard library only. Design: docs/design/trace-format.md section 5.4,
docs/design/mock-panel.md section 5, docs/design/mock-cloud.md section 12.

Derived in part from pyvisonic: the layout of the two image acknowledgement frames.
The keep-alive request mirrors the reference tree.
"""

from __future__ import annotations

import argparse
import base64
import heapq
import ipaddress
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS = ROOT / "tools"
ESPHOME_TESTS = ROOT / "tests" / "esphome"
PROGRAM = ESPHOME_TESTS / ".esphome" / "build" / "vcore-host" / ".pioenvs" / "vcore-host" / "program"
LOOPBACK = "127.0.0.1"
ANSI = re.compile(r"\x1b\[[0-9;]*m")


class SetupError(Exception):
    """The run cannot start. Exit status 2."""


class Failed(Exception):
    """The run started and did not pass. Exit status 1."""


def require_loopback(address: str, what: str) -> str:
    """The local-only rule, before anything is started. A name is not an address."""
    try:
        ok = re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", address) is not None and ipaddress.IPv4Address(address).is_loopback
    except ValueError:
        ok = False
    if not ok:
        raise SetupError(f"{what} is '{address}'. This runner only uses addresses in 127.0.0.0/8, and a name is not one")
    return address


def py_env() -> dict:
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


# ---------------------------------------------------------------------------- processes


class Run:
    """The processes of one run, and the one way each of them is started and stopped."""

    def __init__(self, out: Path, inert_guardian: bool = False) -> None:
        self.out = out
        self.killed: list[str] = []  # processes that ignored SIGTERM and had to be killed
        self.procs: dict[str, subprocess.Popen] = {}
        self.guardian: subprocess.Popen | None = None
        self.group = 0
        self.inert = inert_guardian

    def start_guardian(self) -> None:
        args = [sys.executable, "-B", str(HERE / "guardian.py"), "--log", str(self.out / "guardian.log")]
        if self.inert:
            args.append("--inert")
        self.guardian = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, process_group=0, env=py_env())
        ready = self._ready_line(self.guardian, "the guardian", 10)
        self.group = int(ready["pgid"])

    def start(self, name: str, args: list[str], cwd: Path, env: dict | None = None, stdin=None, stdout_file: str | None = None,
              stderr_file: str | None = None) -> subprocess.Popen:
        """Start one process in the guardian's group. Never anywhere else."""
        if self.guardian is None or self.guardian.poll() is not None:
            raise SetupError("the guardian is not running: nothing is started without it")
        out = open(self.out / stdout_file, "wb") if stdout_file else subprocess.PIPE
        err = open(self.out / stderr_file, "wb") if stderr_file else subprocess.STDOUT
        proc = subprocess.Popen(args, cwd=cwd, env=env or py_env(), stdin=stdin, stdout=out, stderr=err, process_group=self.group)
        self.procs[name] = proc
        return proc

    @staticmethod
    def _ready_line(proc: subprocess.Popen, what: str, seconds: float) -> dict:
        """The first line a tool prints once it is ready: one JSON object."""
        import select

        deadline = time.monotonic() + seconds
        line = b""
        while time.monotonic() < deadline:
            if proc.poll() is not None and not line:
                break
            ready, _, _ = select.select([proc.stdout], [], [], 0.1)
            if ready:
                line = proc.stdout.readline()
                if line:
                    break
        try:
            return json.loads(line)
        except ValueError:
            raise SetupError(f"{what} did not say it was ready (it said: {line[:200]!r})") from None

    def ready(self, name: str, seconds: float = 20) -> dict:
        return self._ready_line(self.procs[name], name, seconds)

    def stop(self, name: str, sig: int = signal.SIGTERM, grace: float = 4.0) -> int | None:
        """Ask one process to end, and make it end if it does not."""
        proc = self.procs.get(name)
        if proc is None:
            return None
        if proc.poll() is None:
            try:
                proc.send_signal(sig)
                proc.wait(timeout=grace)
            except subprocess.TimeoutExpired:
                self.killed.append(name)
                proc.kill()  # it ignored the signal
                proc.wait(timeout=5)
            except ProcessLookupError:
                pass
        return proc.returncode

    def stop_all(self) -> list[str]:
        """Everything, in good order, then the guardian. Returns the names of all that had to be killed hard."""
        for name in reversed(list(self.procs)):
            proc = self.procs[name]
            if proc.poll() is None:
                try:
                    proc.terminate()
                except ProcessLookupError:
                    pass
        deadline = time.monotonic() + 4
        for name, proc in self.procs.items():
            try:
                proc.wait(timeout=max(0.05, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                self.killed.append(name)
                proc.kill()
                proc.wait(timeout=5)
        for proc in self.procs.values():
            for stream in (proc.stdin, proc.stdout):
                if stream is not None:
                    try:
                        stream.close()
                    except OSError:
                        pass
        if self.guardian is not None:
            try:
                self.guardian.stdin.close()  # this is what tells it the run is over
            except OSError:
                pass
            try:
                self.guardian.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.guardian.kill()
        return self.killed

    def left_behind(self) -> list[int]:
        """Processes still in the run's group. After stop_all there must be none."""
        if not self.group:
            return []
        done = subprocess.run(["ps", "-A", "-o", "pid=,pgid="], capture_output=True, text=True, check=False)
        return [int(p) for p, g in (line.split() for line in done.stdout.splitlines() if len(line.split()) == 2) if g == str(self.group)]


class NoiseProbe(threading.Thread):
    """How late this machine wakes a 5 ms timer of the runner's own, while a run is on."""

    def __init__(self) -> None:
        super().__init__(daemon=True)
        self.worst_ms = 0.0
        self.running = True

    def run(self) -> None:
        while self.running:
            before = time.monotonic()
            time.sleep(0.005)
            late = (time.monotonic() - before - 0.005) * 1000
            if late > self.worst_ms:
                self.worst_ms = late

    def stop(self) -> float:
        self.running = False
        return self.worst_ms


# The gate's limit on the time between two loop passes.
GAP_LIMIT_MS = 50
# The first image acknowledgement, from the last byte of a file to the F4 07, as the mock panel
# measures it: parity.md T18 (the oracle's time or up to 150 ms later) plus the 100 ms of
# timing-contract.md T-A06. The firmware profile of the mock records `image_ack_late` past it too.
IMAGE_ACK_LIMIT_MS = 250
# The mock panel's profile when a scenario names none (docs/design/mock-panel.md section 3c).
DEFAULT_PANEL_PROFILE = "firmware"
# The mock cloud's profile when a scenario names none: no connection expected. A scenario in
# which the firmware talks to the cloud names its profile and what it must have done.
DEFAULT_CLOUD_PROFILE = "no_cloud"


def free_loopback_port() -> int:
    """A port on 127.0.0.1 that is free now, for a process that must be told it in advance."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind((LOOPBACK, 0))
        return probe.getsockname()[1]


def control(port: int, command: str) -> dict:
    """One command to the mock panel's control port."""
    with socket.create_connection((LOOPBACK, port), timeout=5) as sock:
        sock.sendall((command + "\n").encode("ascii"))
        return json.loads(sock.makefile().readline())


def firmware_log(out: Path) -> str:
    raw = out / "firmware.raw"
    return ANSI.sub("", raw.read_text(errors="replace")) if raw.exists() else ""


def wait_for_log(run: Run, pattern: str, seconds: float, stop=None) -> re.Match | None:
    """Until the host program's log holds the pattern. None if it ended, or the time ran out, first,
    or `stop` (a test on the log so far) came true first."""
    expr = re.compile(pattern)
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        log = firmware_log(run.out)
        found = expr.search(log)
        if found:
            return found
        if stop is not None and stop(log):
            return None
        if run.procs["firmware"].poll() is not None:
            return expr.search(firmware_log(run.out))
        time.sleep(0.1)
    return None


def stop_cloud_first(run: Run, cloud_args: list[str]) -> None:
    """The host program is done. A mock cloud started with --until-met is stopped while the program still runs: it waits
    a few seconds for a redial it is owed (tools/mock_cloud/cli.py), and a request in flight ends by its own stop, not as
    a link the program lost. A redial that never comes stays unmet in its verdict."""
    if "--until-met" in cloud_args:
        run.stop("cloud", grace=10.0)


def foreign_sockets(pid: int) -> list[str]:
    """Sockets of a process that are not loopback. There must be none."""
    done = subprocess.run(["lsof", "-nP", "-a", "-p", str(pid), "-i"], capture_output=True, text=True, check=False)
    return [line for line in done.stdout.splitlines()[1:] if "127.0.0.1" not in line and "[::1]" not in line]


# ---------------------------------------------------------------------------- the stall gate


# The quiet the stand-in leaves between two frames of its own. The mock panel drops a frame
# that starts less than 100 ms after the one before (docs/design/mock-panel.md R01). 150 ms
# is what pyvisonic leaves.
ACK_GAP_MS = 150


class DrySched:
    """Virtual time for a dry run of the mock panel's own model."""

    def __init__(self) -> None:
        self.now = 0
        self.queue: list = []
        self.count = 0

    def now_ns(self) -> int:
        return self.now

    def call_at_ns(self, when_ns, fn, *args):
        self.count += 1
        entry = [max(when_ns, self.now), self.count, fn, args, False]
        heapq.heappush(self.queue, entry)

        class Handle:
            def cancel(_self) -> None:
                entry[4] = True

        return Handle()

    def run_until_quiet(self, quiet_ns: int) -> None:
        """Run timers until the next one is further away than `quiet_ns`."""
        while self.queue:
            while self.queue and self.queue[0][4]:
                heapq.heappop(self.queue)
            if not self.queue or self.queue[0][0] - self.now > quiet_ns:
                return
            when, _, fn, args, _ = heapq.heappop(self.queue)
            self.now = when
            fn(*args)


def plan_capture(switches: dict, zone: int, pictures: int) -> dict:
    """What the mock panel will send for one capture, and what it wants to hear back.

    This is a dry run of the mock panel's own code on virtual time, with the switches of
    the scenario. It gives the acknowledgement frames the panel needs after each file (built
    with the mock's wire code) and the count of bytes after which each is due. The stand-in
    in the firmware then needs no knowledge of frames at all.
    """
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(TOOLS))
    from mock_panel import wire  # noqa: PLC0415
    from mock_panel.panel import MockPanel  # noqa: PLC0415
    from mock_panel.tcp_server import config_from_args  # noqa: PLC0415

    cfg = config_from_args([f"{key}={value}" for key, value in switches.items()])
    sched = DrySched()
    sent: list[bytes] = []
    panel = MockPanel(sched, cfg, on_tx=lambda frame: sent.append(frame.data))
    quiet = 1_000_000_000  # the panel waits far longer than this for an acknowledgement
    panel.start_capture(zone, pictures, requested=False)

    def from_master(frame: bytes, wait_ns: int = 0) -> None:
        start = sched.now + wait_ns
        end = start + len(frame) * wire.byte_ns(cfg.baud)
        sched.call_at_ns(end, panel.rx_bytes, frame, cfg.baud, start, end)
        sched.run_until_quiet(quiet)

    acks = []
    seen = 0
    for _ in range(pictures + 1):
        sched.run_until_quiet(15_000_000_000)  # up to the first frame of the next file, then to its end
        sched.run_until_quiet(quiet)
        header = next((f for f in sent[seen:] if f[1:3] == bytes([0xF4, 0x03])), None)
        if header is None:
            raise SetupError("the dry run of the mock panel sent no image header")
        zone_bcd, uid, image = header[7], header[8], header[9]
        seen = len(sent)
        # First acknowledgement: when the whole file has arrived.
        acks.append((sum(map(len, sent)), wire.f4_frame(bytes([0xF4, 0x07, 0x00, 0x01, 0x04, zone_bcd, uid, image, 0x00]))))
        from_master(acks[-1][1])
        # Second: when the panel's answer to the first has arrived (docs/design/mock-panel.md I05).
        # The panel wants quiet between two frames from its master (rule R01), so not at once.
        acks.append((sum(map(len, sent)), wire.f4_frame(bytes([0xF4, 0x10, 0x00, 0x01, 0x04, 0x00, zone_bcd, uid, image]))))
        from_master(acks[-1][1], ACK_GAP_MS * 1_000_000)
    sched.run_until_quiet(60_000_000_000)
    if panel.violations or panel.capture is not None or not panel.captures_done or not panel.captures_done[-1]["acknowledged"]:
        raise SetupError(f"the dry run of the capture did not end cleanly: {panel.violations[:3]}")
    return {"total": sum(map(len, sent)), "acks": acks, "frames": len(sent)}


def keepalive_request(https_port: int) -> bytes:
    """The keep-alive poll of docs/design/mock-cloud.md section 6, byte for byte.

    The firmware has no uplink yet. These bytes are made here and handed to the host
    program, whose worker sends them unchanged. The mock cloud judges them as it would
    judge the firmware's own request.
    """
    token = base64.b64encode(os.urandom(32)).decode("ascii")
    body = ('{"account":"000000","hw_ver":"plink3_1","iface":"eth0","panel_id":"1A2B3C","sw_ver":"7.6.94.14",'
            '"token":{"value":"%s"},"upgrade_status":21,"var_ver":"uk","version":3}' % token)
    head = ("POST /scripts/update.php HTTP/1.1\r\n"
            f"Host: {LOOPBACK}:{https_port}\r\n"
            "Accept: */*\r\n"
            "Content-Type: application/x-www-form-urlencoded\r\n"
            f"Content-Length: {len(body)}\r\n"
            "Connection: close\r\n\r\n")
    return (head + body).encode("ascii")


def fields(line: str) -> dict:
    return dict(pair.split("=", 1) for pair in line.split() if "=" in pair)


def gate_prepare(scenario: dict, ports: dict) -> dict:
    gate = scenario["gate"]
    plan = plan_capture(scenario.get("panel", {}).get("set", {}), int(gate["zone"]), int(gate["pictures"]))
    scenario["_plan"] = plan
    return {
        "VCORE_SELFTEST": "gate-inline" if gate.get("inline") else "gate",
        "VCORE_GATE_REQUEST": keepalive_request(ports["https_port"]).hex(),
        "VCORE_GATE_ACKS": ";".join(f"{count}:{frame.hex()}" for count, frame in plan["acks"]),
        "VCORE_GATE_BYTES": str(plan["total"]),
        "VCORE_GATE_ACK_GAP_MS": str(ACK_GAP_MS),
        "VCORE_GATE_JOB_MS": str(int(gate.get("job_ms", 20000))),
        "VCORE_GATE_EXPECT": gate.get("expect_job", "ok"),
    }


def judge_mocks(scenario: dict, facts: dict) -> list[str]:
    """What the two mocks say about the run, for every kind of scenario.

    The mock panel: every rule it saw broken fails the run, unless the scenario lists that rule
    under `panel.allow_violations` (each with its reason, in `panel.why`). A frame it dropped or
    a reply it still owed fails the run unless the scenario allows it the same way. The mock
    cloud: its verdict must exist, have no finding, and be ok, unless the scenario says
    `cloud.expect_ok: false`. A scenario states what the run must have done with the cloud
    through the mock's own `--require` (docs/design/mock-cloud.md section 11).
    """
    problems: list[str] = []
    panel_spec = scenario.get("panel", {})
    allowed = set(panel_spec.get("allow_violations", []))
    for key in allowed | set(panel_spec.get("allow", [])):
        if key not in panel_spec.get("why", {}):
            problems.append(f"the scenario allows '{key}' and does not say why (panel.why)")
    panel = facts.get("panel") or {}
    if not panel:
        problems.append("the mock panel gave no verdict")
    else:
        rules = [r for r in panel["violations"].get("rules", "").split() if r]
        broken = sorted({r.split(":")[0] for r in rules} - allowed)
        if panel["violations"].get("count", 0) and broken:
            problems.append(f"the mock panel recorded broken rules: {' '.join(broken)} ({panel['violations'].get('first', '')})")
        for what in ("dropped", "unsatisfied"):
            if int(panel["state"].get(what, 0)) and what not in panel_spec.get("allow", []):
                problems.append(f"the mock panel has {panel['state'][what]} {what} at the end: {panel.get(what, {}).get('items', '')}")
        if panel["state"].get("profile") != panel_spec.get("profile", DEFAULT_PANEL_PROFILE):
            problems.append(f"the mock panel ran the '{panel['state'].get('profile')}' profile, not the one the scenario names")
    summary = facts.get("cloud_summary") or {}
    cloud_spec = scenario.get("cloud", {})
    if facts.get("cloud_exit") not in (None, 0) and scenario.get("cloud", {}).get("expect_ok", True):
        problems.append(f"the mock cloud exited with status {facts['cloud_exit']}: its verdict is a failure")
    if not summary:
        problems.append("the mock cloud wrote no verdict")
    else:
        if summary.get("findings", 0):
            problems.append(f"the mock cloud has {summary['findings']} findings: cloud-verdict.jsonl names them")
        if cloud_spec.get("expect_ok", True) and not summary.get("ok"):
            problems.append(f"the mock cloud's verdict is not ok: {summary.get('requirements_unmet')} of {summary.get('requirements')} requirements unmet")
    return problems


def panel_stream(lines: list[dict]) -> tuple[int, str]:
    """What the mock panel put on the line to the master, from its own recording: the count of
    bytes and their CRC-32, in the order sent. Frames nobody heard are left out."""
    stream = b"".join(bytes.fromhex(line["hex"]) for line in lines
                      if line.get("ch") == "panel" and line.get("dir") == "rx" and "hex" in line and line.get("heard", True))
    return len(stream), f"{zlib.crc32(stream):08x}"


def bytes_judge(got: dict, facts: dict, plan_total: int) -> list[str]:
    """Harness review M5: zero bytes lost, judged on the mock's side. The mock panel's count
    and CRC-32 of what it sent are the measure (`panel_stream`). The firmware must show the same
    CRC-32 at its tap, which it cannot do without the bytes; its counts must agree too."""
    problems = []
    sent_by_mock, crc_by_mock = facts["panel_bytes_sent"], facts.get("panel_crc32", "")
    if sent_by_mock != plan_total:
        problems.append(f"the mock panel sent {sent_by_mock} bytes, the dry run said {plan_total}")
    if not crc_by_mock or got.get("tapped_crc32", "") != crc_by_mock:
        problems.append(f"the bytes differ: the mock panel sent {sent_by_mock} with CRC-32 {crc_by_mock or 'unknown'}, the firmware's "
                        f"tap saw CRC-32 {got.get('tapped_crc32', 'none')}")
    for key in ("bytes", "adapter_rx", "tapped"):
        if int(got.get(key, -1)) != sent_by_mock:
            problems.append(f"bytes lost or gained: the mock panel sent {sent_by_mock}, the firmware's '{key}' is {got.get(key)}")
    return problems


def pin_known(known: list[dict], problems: list[str]) -> tuple[list[str], list[str]]:
    """fixt (test review F6): a scenario may name problems that are known findings, each a
    regular expression with its reason, so that a run shows them without hiding anything else.
    Returns (what still fails the run, what was pinned). Every problem must match a pin or it
    fails the run; every pin must match a problem or the run fails until it is pinned again;
    the loop gate can never be pinned."""
    left: list[str] = []
    pinned: list[str] = []
    seen = [False] * len(known)
    for problem in problems:
        hit = None
        if not problem.startswith("loop gate:"):
            hit = next((i for i, k in enumerate(known) if re.search(k["match"], problem)), None)
        if hit is None:
            left.append(problem)
        else:
            seen[hit] = True
            pinned.append(f"{problem} [pinned: {known[hit]['why']}]")
    for i, k in enumerate(known):
        if not seen[i]:
            left.append(f"a pinned problem was not seen: '{k['match']}'. It is gone or it moved: pin it again or take the pin out")
    return left, pinned


LOOP_REPORT = re.compile(r"loop report: window_ms=(\d+) passes=(\d+) max_tick_gap_ms=(\d+) max_pass_us=(\d+) "
                         r"passes_over_budget=(\d+) realtime=(\d)")
# visonic_hub.cpp logs this when VCORE_LOOP_STALL_MS plants its stall (the negative control).
LOOP_PLANTED = re.compile(r"loop report: a \d+ ms stall planted on the loop thread")


def loop_gate_judge(spec: dict, log: str) -> list[str]:
    """fixt (test review F6): the stall gate on the integrated firmware. The hub logs its loop in
    windows (VCORE_LOOP_REPORT_MS, visonic_hub.cpp). Every window after `after_log` must have
    its largest gap between ticks under `max_tick_gap_ms`, no pass over the 20 ms budget, and
    the loop thread in the real-time class; and there must be at least `min_reports` of them,
    so that a run that logged none proves nothing."""
    problems: list[str] = []
    start = re.search(spec.get("after_log", ""), log)
    if start is None:
        return [f"loop gate: the host program never logged '{spec.get('after_log')}'"]
    windows = [tuple(int(x) for x in m.groups()) for m in LOOP_REPORT.finditer(log, start.end())]
    limit = int(spec.get("max_tick_gap_ms", 50))
    if len(windows) < int(spec.get("min_reports", 5)):
        problems.append(f"loop gate: {len(windows)} loop reports after the start of the gate, {spec.get('min_reports', 5)} needed")
    worst = max((w[2] for w in windows), default=0)
    if worst >= limit:
        problems.append(f"loop gate: the largest gap between loop passes was {worst} ms, the limit is {limit} ms")
    slow = sum(w[4] for w in windows)
    if slow:
        problems.append(f"loop gate: {slow} loop passes over the 20 ms budget")
    if any(w[5] != 1 for w in windows):
        problems.append("loop gate: the loop thread was not in the real-time class")
    return problems


def loop_gate_caught(spec: dict, log: str) -> bool:
    """perf (round 2): the loop gate has already failed on its gap, whatever comes after. True
    when the log holds the `min_reports` windows the gate needs after `after_log` and one of them
    has a gap at or over `max_tick_gap_ms`. A scenario whose loop gate says `end_when_caught`
    (a negative control, which must fail on the gap) ends there instead of running on to its
    `wait_for` line: the rest of the run cannot change its verdict, and loop_gate_judge still
    judges every window it logged. Only a gap logged after the firmware says it planted the
    stall counts: a gap from load before then would end the run with the stall never planted."""
    start = re.search(spec.get("after_log", ""), log)
    if start is None:
        return False
    planted = LOOP_PLANTED.search(log, start.end())
    if planted is None:
        return False
    windows = [int(m.group(3)) for m in LOOP_REPORT.finditer(log, start.end())]
    after = [int(m.group(3)) for m in LOOP_REPORT.finditer(log, planted.end())]
    return len(windows) >= int(spec.get("min_reports", 5)) and max(after, default=0) >= int(spec.get("max_tick_gap_ms", 50))


def gate_judge(scenario: dict, facts: dict) -> list[str]:
    """Every reason the gate did not pass. Empty when it did."""
    gate = scenario["gate"]
    plan = scenario["_plan"]
    problems = []
    result = facts["result_line"]
    if not result:
        return ["the host program logged no 'gate self-test RESULT' line"]
    got = fields(result)
    verdict = "PASS" if "RESULT: PASS" in result else "FAIL"
    summary = facts["cloud_summary"]
    panel = facts["panel"]
    stalled_ms = int(float(gate.get("stall_s", 0)) * 1000)
    if got.get("loop_rt") != "1":
        # Phase 7: a time-shared loop thread's gap measures the machine, not the firmware.
        problems.append(f"the loop thread was not in the real-time class (loop_rt={got.get('loop_rt', 'missing')}): its gap would "
                        "measure the machine. Was VCORE_GATE_REALTIME=0 set, or did the kernel refuse the class?")

    if gate.get("expect", "pass") == "fail" and int(got.get("probe_worst_late_ms", 0)) > stalled_ms // 2:
        # Then it was the machine that stood still, not the loop that was blocked.
        problems.append(f"the negative control's own timer thread was held up for {got.get('probe_worst_late_ms')} ms: the machine stalled, which is not what the control is to show")
    if gate.get("expect", "pass") == "fail":
        # The negative control: the job ran on the loop thread. The loop must have stood
        # still for about the whole stall, which on a UART would have lost bytes.
        if verdict != "FAIL":
            problems.append("the negative control PASSED: the gate cannot tell a blocked loop from a free one")
        if int(got.get("max_tick_gap_ms", 0)) < stalled_ms - 500:
            problems.append(f"the negative control did not block the loop for the stall: largest tick gap {got.get('max_tick_gap_ms')} ms")
        if int(got.get("ring_model_lost", 0)) <= 0:
            problems.append("the negative control lost no byte in the model of the UART ring")
        # And the mock panel, timing the acknowledgements itself, saw them come late.
        if "image_ack_late" not in panel.get("violations", {}).get("rules", ""):
            problems.append("the mock panel did not measure the negative control's image acknowledgements as late")
        return problems

    if verdict != "PASS":
        problems.append(f"the host program's own verdict is FAIL: {result.split('RESULT:', 1)[1].strip()}")
    problems += bytes_judge(got, facts, plan["total"])
    if int(got.get("max_tick_gap_ms", 9999)) >= GAP_LIMIT_MS:
        problems.append(f"the loop stood still for {got.get('max_tick_gap_ms')} ms (limit {GAP_LIMIT_MS})")
    # The mock panel's side: every picture acknowledged in the order it demands, no rule broken.
    # How late the acknowledgements were, measured by the mock panel and not by the program under test.
    measured = panel.get("judge", {})
    if int(measured.get("image_acks", 0)) < int(gate["pictures"]) + 1:
        problems.append(f"the mock panel measured {measured.get('image_acks', 0)} first image acknowledgements, not {int(gate['pictures']) + 1}")
    if int(measured.get("image_ack_latency_max_ms", 0)) > int(gate.get("image_ack_ms", IMAGE_ACK_LIMIT_MS)):
        problems.append(f"an image was acknowledged {measured.get('image_ack_latency_max_ms')} ms after its last byte, as the mock panel "
                        f"measured it (limit {gate.get('image_ack_ms', IMAGE_ACK_LIMIT_MS)} ms)")
    if panel["counts"].get("image_acknowledged", 0) != int(gate["pictures"]) + 1:
        problems.append(f"the mock panel counts {panel['counts'].get('image_acknowledged', 0)} acknowledged files, not {int(gate['pictures']) + 1}")
    if panel["state"].get("captures_done") != 1 or panel["counts"].get("image_resent", 0) != 0:
        problems.append("the capture did not finish in one go: " + json.dumps({k: panel["counts"].get(k) for k in ("capture_finished", "image_resent", "image_given_up")}))
    # The job: outstanding for the stall, then ended as the scenario says.
    want_job = gate.get("expect_job", "ok")
    if got.get("job") != want_job:
        problems.append(f"the HTTPS job ended '{got.get('job')}', the scenario expects '{want_job}'")
    reported = int(got.get("job_reported_after_ms", 0))
    limit = int(gate.get("job_ms", 20000))
    if want_job == "ok" and reported < stalled_ms - 300:
        problems.append(f"the job was answered after {reported} ms: the mock cloud did not stall for {stalled_ms} ms")
    if want_job == "timeout" and not limit - 200 <= reported <= limit + 1500:
        problems.append(f"the job hit its limit of {limit} ms after {reported} ms")
    if want_job == "timeout" and not limit - 200 <= int(got.get("job_freed_after_ms", 0)) <= limit + 1500:
        problems.append(f"the worker was freed {got.get('job_freed_after_ms')} ms after the start, not at the job's limit of {limit} ms")
    if int(got.get("stream_ms", 0)) < reported:
        problems.append("the stream ended before the job did: the job was not outstanding while the panel streamed")
    # The mock cloud's side: it applied its fault, saw one poll, and found nothing wrong with it.
    if not summary:
        problems.append("the mock cloud wrote no verdict")
    else:
        if summary.get("faults_applied", 0) < 1:
            problems.append("the mock cloud applied no fault: nothing was stalled")
        if summary.get("findings", 0) != 0 or summary.get("tls_failures", 0) != 0:
            problems.append(f"the mock cloud has findings: {summary}")
        if want_job == "ok" and (summary.get("polls") != 1 or summary.get("polls_bad") != 0 or not summary.get("ok")):
            problems.append(f"the mock cloud did not see one good poll: {summary}")
    return problems


# ---------------------------------------------------------------------------- scenarios


def load_scenario(path: Path) -> dict:
    try:
        scenario = json.loads(path.read_text())
    except (OSError, ValueError) as err:
        raise SetupError(f"cannot read the scenario {path}: {err}") from err
    if scenario.get("kind") == "pending":
        # A negative case of the definition of done that cannot run yet. It is committed so
        # that it is counted, and it fails with what it waits for (tests/e2e/README.md).
        raise SetupError(f"{path.name}: PENDING, cannot run yet: {scenario.get('waits_for', 'no reason given')}")
    if scenario.get("kind") not in ("boot", "stall_gate"):
        raise SetupError(f"{path.name}: kind must be 'boot', 'stall_gate' or 'pending'")
    scenario.setdefault("name", path.stem)
    require_loopback(scenario.get("bind", LOOPBACK), f"{path.name}: bind")
    return scenario


TRACE_STEPS = (
    (re.compile(r"panel: zone_event (\d+) True"), "zone {0} open"),
    (re.compile(r"panel: zone_event (\d+) False"), "zone {0} close"),
    (re.compile(r"panel: zone_motion (\d+)"), "zone {0} motion"),
    (re.compile(r"panel: zone_tamper (\d+) True"), "zone {0} tamper_on"),
    (re.compile(r"panel: zone_tamper (\d+) False"), "zone {0} tamper_off"),
    (re.compile(r"panel: keypad_disarm"), "keypad disarm"),
    (re.compile(r"panel: keypad_arm (\w+)"), "keypad arm_{0}"),
    (re.compile(r"panel: trigger_alarm (\w+)"), "alarm {0}"),
    (re.compile(r"panel: start_capture (\d+) (\d+)"), "capture {0} {1}"),
    (re.compile(r"panel: flood ([\d.]+) ([\d.]+)"), "flood {0} {1}"),
    (re.compile(r"panel: add_zone (\d+)"), "zone {0} add"),
    (re.compile(r"panel: remove_zone (\d+)"), "zone {0} remove"),
    (re.compile(r"panel: ask_to_enrol"), "enrol_request"),
    (re.compile(r"panel: open_session (\w+)"), "session open {0}"),
    (re.compile(r"panel: set_trouble True"), "trouble battery on"),  # the script's one argument is the battery flag
    (re.compile(r"panel: set_trouble False"), "trouble battery off"),
    (re.compile(r"panel switch: (\w+) = (\S+)"), "set {0} {1}"),
)
# A set of frame classes is written by the oracle as Python text and taken by the control port as hex.
CLASS_SET = re.compile(r"panel switch: (\w+) = frozenset\((?:\{([\d, ]*)\})?\)")


def steps_from_trace(path: Path) -> tuple[list[dict], list[str]]:
    """The panel-side script lines of an oracle trace as runner steps, and the lines with no control command."""
    steps, unknown = [], []
    for raw in path.read_text().splitlines()[1:]:
        line = json.loads(raw)
        if line.get("ch") != "note" or line.get("k") != "script" or not line.get("text", "").startswith("panel"):
            continue
        classes = CLASS_SET.fullmatch(line["text"])
        if classes:
            listed = " ".join(f"{int(number):02x}" for number in (classes.group(2) or "").replace(",", " ").split())
            steps.append({"at_s": line["t_us"] / 1e6, "panel": f"set {classes.group(1)} {listed}".rstrip()})
            continue
        for pattern, command in TRACE_STEPS:
            found = pattern.fullmatch(line["text"])
            if found:
                steps.append({"at_s": line["t_us"] / 1e6, "panel": command.format(*found.groups())})
                break
        else:
            unknown.append(line["text"])
    return steps, unknown


def play_steps(run: Run, scenario: dict, ports: dict, started: float) -> None:
    """The scenario's own steps, in order. A step is one act on a mock, at a time or after a log line."""
    for step in scenario.get("steps", []):
        if "after_log" in step:
            if wait_for_log(run, step["after_log"], float(step.get("timeout_s", 30))) is None:
                raise Failed(f"the host program never logged '{step['after_log']}'")
        if "at_s" in step:
            time.sleep(max(0.0, started + float(step["at_s"]) - time.monotonic()))
        if "panel" in step:
            answer = control(ports["control_port"], step["panel"])
            if not answer.get("ok"):
                raise Failed(f"the mock panel refused '{step['panel']}': {answer.get('error')}")
        if "cloud_signal" in step:
            run.procs["cloud"].send_signal(getattr(signal, "SIG" + step["cloud_signal"]))


def run_scenario(scenario: dict, out: Path, program: Path, status: Path | None, inert_guardian: bool) -> list[str]:
    """Run one scenario. Returns the reasons it did not pass (empty: it passed)."""
    if not program.is_file() or not os.access(program, os.X_OK):
        raise SetupError(f"{program} is missing. Build it first: make host-build")
    fence = ESPHOME_TESTS / "build" / "net_fence.dylib"
    if not fence.is_file():
        fence.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["/usr/bin/clang", "-dynamiclib", "-O1", "-o", str(fence), str(ESPHOME_TESTS / "net_fence.c")], check=True)
    bind = require_loopback(scenario.get("bind", LOOPBACK), "the scenario's bind address")
    out.mkdir(parents=True, exist_ok=True)
    for stale in ("firmware.raw", "firmware.log", "panel.jsonl", "cloud.jsonl", "cloud-verdict.jsonl", "verdict.json", "shim.log"):
        (out / stale).unlink(missing_ok=True)
    (out / "prefs").mkdir(exist_ok=True)
    run = Run(out, inert_guardian)
    begun = time.monotonic()
    probe = NoiseProbe()
    problems: list[str] = []
    facts: dict = {"result_line": "", "cloud_summary": {}, "panel": {}, "panel_bytes_sent": 0, "panel_crc32": ""}
    stopping = {"signal": 0}

    def on_signal(number, _frame):
        stopping["signal"] = number
        raise KeyboardInterrupt

    for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(number, on_signal)
    try:
        run.start_guardian()
        # ---- the mock panel
        panel_args = [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                      "--record", str(out / "panel.jsonl")]
        panel_args += ["--profile", scenario.get("panel", {}).get("profile", DEFAULT_PANEL_PROFILE)]
        for key, value in scenario.get("panel", {}).get("set", {}).items():
            panel_args += ["--set", f"{key}={value}"]
        run.start("panel", panel_args, TOOLS, stderr_file="panel.err")
        ports = run.ready("panel")
        require_loopback(str(ports.get("host", "")), "the mock panel's address")
        # ---- the mock cloud
        cloud = scenario.get("cloud", {})
        # The shim's port is fixed before the mock starts, so that the mock accepts a Host
        # header that names it (front_ports, docs/design/mock-cloud.md).
        shim_port = free_loopback_port()
        cloud_args = [sys.executable, "-B", "-m", "mock_cloud", "--profile", cloud.get("profile", DEFAULT_CLOUD_PROFILE), "--bind", bind,
                      "--tcp-port", "0", "--https-port", "0", "--verdict", str(out / "cloud-verdict.jsonl"),
                      "--transcript", str(out / "cloud.jsonl"), "--set", f"front_ports={shim_port}", *cloud.get("args", [])]
        run.start("cloud", cloud_args, TOOLS, stderr_file="cloud.err")
        cloud_ready = run.ready("cloud", 30)
        require_loopback(str(cloud_ready.get("host", "")), "the mock cloud's address")
        ports.update(tcp_port=cloud_ready["tcp_port"], https_port=cloud_ready["https_port"])
        # ---- the TLS shim in front of the mock cloud's HTTPS port
        run.start("shim", [sys.executable, "-B", str(HERE / "tls_shim.py"), "--to-port", str(ports["https_port"]), "--port", str(shim_port)], HERE,
                  stdin=subprocess.PIPE, stderr_file="shim.log")
        ports["shim_port"] = run.ready("shim")["port"]
        # ---- the host program
        env = dict(os.environ)
        env.update(ESPHOME_PREFDIR=str(out / "prefs"), DYLD_INSERT_LIBRARIES=str(fence), VCORE_PANEL_PORT=str(ports["uart_port"]),
                   VCORE_HTTPS_PORT=str(ports["shim_port"]), VCORE_CLOUD_PORT=str(ports["tcp_port"]))  # Phase 4: the session port
        env.update(scenario.get("firmware", {}).get("env", {}))
        # A scenario may ask for the first-flash step on a store it starts blank: the marker
        # that makes it a new device with a full login bucket (tools/first_boot.py).
        node = scenario.get("firmware", {}).get("first_boot")
        if node:
            subprocess.run([sys.executable, "-B", str(TOOLS / "first_boot.py"), str(out / "prefs" / f"{node}.prefs")], check=True,
                           stdout=subprocess.DEVNULL)
        if scenario["kind"] == "stall_gate":
            env.update(gate_prepare(scenario, ports))
        run.start("firmware", [str(program)], out, env=env, stdout_file="firmware.raw")
        if status is not None:
            status.write_text(json.dumps({"runner": os.getpid(), "guardian": run.guardian.pid, "pgid": run.group, "out": str(out),
                                          "ports": ports, **{name: proc.pid for name, proc in run.procs.items()}}))
        started = time.monotonic()
        probe.start()
        # ---- the scenario itself
        play_steps(run, scenario, ports, started)
        wanted = scenario.get("wait_for", r"gate self-test RESULT" if scenario["kind"] == "stall_gate" else r"boot self-test: PASS")
        gate_spec = scenario.get("loop_gate", {})
        caught = (lambda log: loop_gate_caught(gate_spec, log)) if gate_spec.get("end_when_caught") else None
        found = wait_for_log(run, wanted, float(scenario.get("timeout_s", 60)), stop=caught)
        if found is None and caught is not None and caught(firmware_log(out)):
            problems.append(f"the run ended after {time.monotonic() - started:.0f} s, before '{wanted}': the loop gate had caught "
                            "its gap (loop_gate.end_when_caught)")
        elif found is None:
            problems.append(f"the host program did not log '{wanted}' within {scenario.get('timeout_s', 60)} s")
        else:
            stop_cloud_first(run, cloud_args)
        foreign = foreign_sockets(run.procs["firmware"].pid) if run.procs["firmware"].poll() is None else []
        if foreign:
            problems.append(f"the host program holds a socket that is not loopback: {foreign[0]}")
        # ---- what each side has to say
        try:
            facts["panel"] = {name: control(ports["control_port"], name) for name in ("state", "violations", "counts", "judge", "dropped", "unsatisfied")}
            (out / "panel-verdict.json").write_text(json.dumps(facts["panel"], indent=1) + "\n")
            control(ports["control_port"], "quit")
        except (OSError, ValueError) as err:
            problems.append(f"the mock panel's control port did not answer: {err}")
        run.stop("firmware")
        run.stop("panel")
        facts["cloud_exit"] = run.stop("cloud")  # SIGTERM: it writes its verdict and prints its summary
        verdict_file = out / "cloud-verdict.jsonl"
        if verdict_file.exists() and verdict_file.read_text().strip():
            facts["cloud_summary"] = json.loads(verdict_file.read_text().strip().splitlines()[-1])
        log = firmware_log(out)
        (out / "firmware.log").write_text(log)
        results = [line for line in log.splitlines() if "self-test RESULT:" in line and "gate" in line]
        facts["result_line"] = results[-1] if results else ""
        if (out / "panel.jsonl").exists():
            recorded = [json.loads(raw) for raw in (out / "panel.jsonl").read_text().splitlines()[1:]]
            facts["panel_bytes_sent"], facts["panel_crc32"] = panel_stream(recorded)
        if "net_fence: active" not in log:
            problems.append("the host program ran without net_fence")
        if "net_fence: refused" in log:
            problems.append("the host program tried to reach outside loopback")
        if scenario["kind"] == "stall_gate":
            problems += gate_judge(scenario, facts)
        if "loop_gate" in scenario:
            problems += loop_gate_judge(scenario["loop_gate"], log)  # fixt (F6)
        # What the mocks recorded is judged in every scenario, not only in the gate.
        problems += [p for p in judge_mocks(scenario, facts) if p not in problems]
    except Failed as err:
        problems.append(str(err))
    except KeyboardInterrupt:
        problems.append(f"interrupted by signal {stopping['signal'] or 'SIGINT'}")
    finally:
        noise_ms = round(probe.stop(), 1)
        hard = run.stop_all()
        time.sleep(0.1)
        left = run.left_behind()
        if hard:
            problems.append(f"ignored SIGTERM and had to be killed: {', '.join(hard)}")
        if left and not inert_guardian:
            problems.append(f"processes were left behind: {left}")
        (out / "firmware.raw").unlink(missing_ok=True)
        pinned: list[str] = []
        if "known_problems" in scenario:
            problems, pinned = pin_known(scenario["known_problems"], problems)  # fixt (F6)
        summary = {"scenario": scenario.get("name"), "passed": not problems, "pinned": pinned, "problems": problems, "result_line": facts["result_line"],
                   "cloud_summary": facts["cloud_summary"], "panel_bytes_sent": facts["panel_bytes_sent"], "panel_crc32": facts["panel_crc32"],
                   "runner_timer_worst_late_ms": noise_ms, "wall_s": round(time.monotonic() - begun, 1)}
        (out / "verdict.json").write_text(json.dumps(summary, indent=1) + "\n")
    return problems


def planted_stall_judge(verdict: dict, stall_ms: int) -> list[str]:
    """Phase 7: the gap's negative control. A gate run with a stall of `stall_ms` planted on the
    loop thread must have failed at its first attempt, with the gap check among the reasons, the
    loop thread real-time and the stall actually planted. Every reason it did not."""
    problems = []
    got = fields(verdict.get("result_line", ""))
    if verdict.get("passed"):
        problems.append(f"a run with a {stall_ms} ms stall planted on the loop thread PASSED: the gate cannot see it")
    if verdict.get("attempts", 1) != 1 or verdict.get("discarded"):
        problems.append(f"the run was attempted {verdict.get('attempts')} times: an attempt was set aside")
    if got.get("planted_stall_ms") != str(stall_ms):
        problems.append(f"the stall was not planted (planted_stall_ms={got.get('planted_stall_ms', 'missing')})")
    if got.get("loop_rt") != "1":
        problems.append("the loop thread was not real-time")
    if int(got.get("max_tick_gap_ms", 0)) < stall_ms:
        problems.append(f"the largest gap was {got.get('max_tick_gap_ms')} ms, under the planted {stall_ms} ms")
    # The gap check itself must have caught it. What the stall knocked on (an acknowledgement
    # that came late, a file the mock panel sent again) may be there too: a real stall does that.
    if not any(p.startswith("the loop stood still") for p in verdict.get("problems", [])):
        problems.append("the gap check did not name the stall among the run's problems")
    return problems


def summarise(dirs: list[Path]) -> int:
    """What a set of finished gate runs showed, in one line, with nothing left out."""
    gaps, lost, probes, failed = [], 0, [], []
    for folder in dirs:
        try:
            verdict = json.loads((folder / "verdict.json").read_text())
        except (OSError, ValueError):
            failed.append(f"{folder.name}: no verdict")
            continue
        got = fields(verdict.get("result_line", ""))
        if not verdict.get("passed"):
            failed.append(folder.name)
        probes.append(int(got.get("probe_worst_late_ms", 0)))
        if got.get("mode") == "worker":
            gaps.append(int(got.get("max_tick_gap_ms", 0)))
            lost += abs(int(got.get("expected", 0)) - int(got.get("bytes", -1)))
    if failed:
        print(f"stall gate: FAILED: {', '.join(failed)}", file=sys.stderr)
        return 1
    print(f"stall gate: {len(gaps)} runs against the two mocks with the job on the worker thread: {lost} bytes lost, largest gap "
          f"between loop passes {max(gaps)} ms (limit {GAP_LIMIT_MS}). The control with the job on the loop thread failed as it must. "
          f"Every attempt counted, none was set aside. Meanwhile a time-shared thread of the same program was woken up to "
          f"{max(probes)} ms late: what the loop would have suffered without the real-time class")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("scenario", nargs="?", type=Path)
    parser.add_argument("--out", type=Path, help="where the transcripts go (default: a new temporary directory)")
    parser.add_argument("--program", type=Path, default=PROGRAM, help="the ESPHome host program to run")
    parser.add_argument("--bind", default=LOOPBACK, help="only an address in 127.0.0.0/8 is accepted")
    parser.add_argument("--status", type=Path, help="write the process ids of the run to this file once all are started")
    parser.add_argument("--inert-guardian", action="store_true", help=argparse.SUPPRESS)  # for the runner's own test
    parser.add_argument("--list", action="store_true", help="the scenarios in tests/e2e/scenarios")
    parser.add_argument("--steps-from-trace", type=Path, help="print the panel steps of an oracle trace")
    parser.add_argument("--summary", nargs="+", type=Path, metavar="DIR", help="one line about the runs in these output directories")
    parser.add_argument("--expect-planted-stall", nargs=2, metavar=("MS", "DIR"),
                        help="check that the finished run in DIR failed on its planted stall of MS ms, and on nothing else")
    args = parser.parse_args(argv)
    try:
        require_loopback(args.bind, "--bind")
        if args.summary:
            return summarise(args.summary)
        if args.expect_planted_stall:
            ms, folder = int(args.expect_planted_stall[0]), Path(args.expect_planted_stall[1])
            found = planted_stall_judge(json.loads((folder / "verdict.json").read_text()), ms)
            for line in found:
                print(f"e2e: {folder.name}: the planted stall control did not hold: {line}", file=sys.stderr)
            if not found:
                print(f"e2e: {folder.name}: the {ms} ms stall planted on the loop thread failed the gate at the first attempt, caught by the gap check")
            return 1 if found else 0
        if args.list:
            for path in sorted((HERE / "scenarios").glob("*.json")):
                print(f"{path.name:32} {json.loads(path.read_text()).get('about', '')}")
            return 0
        if args.steps_from_trace:
            steps, unknown = steps_from_trace(args.steps_from_trace)
            print(json.dumps({"steps": steps, "no_control_command_for": unknown}, indent=1))
            return 0
        if args.scenario is None:
            parser.error("a scenario file is needed")
        scenario = load_scenario(args.scenario)
        scenario.setdefault("bind", args.bind)
        out = (args.out or Path(tempfile.mkdtemp(prefix=f"vcore-e2e-{scenario['name']}-"))).resolve()
        # Every attempt counts (Phase 7): there is one.
        problems = run_scenario(scenario, out, args.program, args.status, args.inert_guardian)
        verdict = json.loads((out / "verdict.json").read_text())
        verdict.update(attempts=1, discarded=[])
        (out / "verdict.json").write_text(json.dumps(verdict, indent=1) + "\n")
    except SetupError as err:
        print(f"e2e: cannot run: {err}", file=sys.stderr)
        return 2
    for line in problems:
        print(f"e2e: {scenario['name']}: FAIL: {line}", file=sys.stderr)
    verdict = json.loads((out / "verdict.json").read_text())
    if verdict["result_line"]:
        print("  " + verdict["result_line"].split("]: ", 1)[-1])
    print(f"e2e: {scenario['name']}: {'pass' if not problems else 'FAIL'} (transcripts in {out})")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

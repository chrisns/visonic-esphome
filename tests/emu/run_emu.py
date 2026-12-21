#!/usr/bin/env python3
"""The emulated target: the esp32dev image under Espressif's QEMU, measured from inside.

    run_emu.py [--seconds S] [--icount N] [--out DIR] [--flash-image PATH]

What runs, all on this machine, loopback only:

    QEMU (machine esp32, the vcore-emu image)
      UART0 -> a file: the firmware's log, where emu_probe writes its readings
      UART1 -> a TCP socket of this script (the bridge) -> the mock panel's UART port, in
               the mock's record framing (docs/design/core-contracts.md section 11)
      Ethernet (OpenCores MAC) -> QEMU's user network with restrict=on: the guest reaches
               nothing outside QEMU. One port forward on 127.0.0.1 to the API port (6053),
               which this script opens once to see that the network stack and the API are up.

The readings (tests/emu/components/emu_probe): free heap, lowest free heap since boot, largest
free block, every task's stack high water, and the longest the main loop stood still (since
boot, and since the probe's settle time). The gates are checked on the last report:

    lowest free heap since boot, less WIFI_WORST_BYTES, >= MIN_FREE_HEAP   spike A section 6
    largest free block           >= MIN_LARGEST_BLOCK spike A section 6
    every task's stack, unused   >= MIN_STACK_FREE (ours) or MIN_STACK_FREE_IDF (the IDF's), Phase 7
    loop standing still, settled <  MAX_LOOP_GAP_MS   core-contracts.md: the 50 ms gap of the stall gate
    no hub pass over its 20 ms budget after setup     core-contracts.md (the hub's own warning line)
UART1: the bridge counts what it carried. Whether the firmware read those bytes is not shown
from inside the image: the skeleton logs no received count.

Exit status: 0 every gate holds, 1 a gate failed or the run did not get far enough, 2 the run
could not be set up (no QEMU, no image).

What the emulator cannot show: Wi-Fi (its heap was measured on the real board,
the heap measurement of 18 Dec 2026), the radio's interrupts, the real flash timing, and
TLS against the real cloud. Timing: without --icount the guest's clock is the host's, and an
emulated CPU that runs slower than the real one makes every pass look longer. With --icount N
one guest instruction takes 2^N ns of guest time, whatever the host is doing.

Standard library only. It never contacts the ESP32 or anything off this machine.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import select
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
TOOLS = REPO / "tools"
QEMU = Path(os.environ.get("VCORE_QEMU", "qemu-system-xtensa"))
BUILD = REPO / "tests/esphome/.esphome/build/vcore-emu/build"
LOOPBACK = "127.0.0.1"
FLASH_BYTES = 4 * 1024 * 1024   # esp32dev: 4 MB, as the partition table of the image says
API_PORT_IN_GUEST = 6053

# The gates.
MIN_FREE_HEAP = 25 * 1024
MIN_LARGEST_BLOCK = 20 * 1024
# Stack never used, per task: the tasks whose stacks this firmware sets (the loop task and the
# HTTPS worker) must keep 1 KB; the ESP-IDF's own tasks (IPC, idle, lwIP, timers, events, the
# Ethernet receive task) are sized by the IDF and must keep 256 bytes. Phase 7's numbers.
OUR_TASKS = ("loopTask", "visonic_https")
MIN_STACK_FREE = 1024
MIN_STACK_FREE_IDF = 256
MAX_LOOP_GAP_MS = 50
# What Wi-Fi took on the real board, at its worst since boot (the heap measurement
# 2026-12-18.md: about 54,000 bytes). The emulator has Ethernet instead, so the heap gate is
# applied to the emulator's figure less this.
WIFI_WORST_BYTES = 54000

# Guest time. 3: one instruction is 8 ns, the ESP32's 240 MHz at two cycles an instruction (flash
# cache misses and memory waits). That is slower than the chip's best, so a gap measured here
# errs long rather than short. Without -icount the guest runs on the host's clock: on a
# loaded host the interrupt watchdog then fires before the app starts (seen 18 Dec 2026), and
# every gap measures the host.
ICOUNT_SHIFT = 3
# Panel events played on the mock's control port while the image runs, one every few seconds,
# so that UART1 carries traffic: zone 2 opens and closes.
PANEL_STEPS = ("zone 2 open", "zone 2 close")

REC_DATA, REC_BAUD = 0x01, 0x02
ANSI = re.compile(r"\x1b\[[0-9;]*m")


def loopback(host: str) -> str:
    if host != LOOPBACK:
        raise SystemExit(f"run_emu: {host} is not {LOOPBACK}. Refused.")
    return host


def free_port() -> int:
    with socket.socket() as s:
        s.bind((loopback(LOOPBACK), 0))
        return s.getsockname()[1]


def make_flash(src: Path, dst: Path) -> None:
    data = src.read_bytes()
    if len(data) > FLASH_BYTES:
        raise SystemExit(f"run_emu: {src} is larger than the {FLASH_BYTES} byte flash")
    dst.write_bytes(data + b"\xff" * (FLASH_BYTES - len(data)))


class Bridge(threading.Thread):
    """UART1 of the guest (raw bytes, QEMU connects to us) <-> the mock panel (records)."""

    def __init__(self, panel_port: int, baud: int) -> None:
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.bind((loopback(LOOPBACK), 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.panel_port = panel_port
        self.baud = baud
        self.to_panel = 0
        self.from_panel = 0
        self.running = True
        self.error = ""

    def run(self) -> None:
        try:
            self.listener.settimeout(60)
            guest, _ = self.listener.accept()
            panel = socket.create_connection((loopback(LOOPBACK), self.panel_port), timeout=10)
            panel.sendall(bytes([REC_BAUD, 0, 4]) + self.baud.to_bytes(4, "big"))
            pending = b""
            while self.running:
                ready, _, _ = select.select([guest, panel], [], [], 0.2)
                if guest in ready:
                    data = guest.recv(512)
                    if not data:
                        break
                    self.to_panel += len(data)
                    panel.sendall(bytes([REC_DATA]) + len(data).to_bytes(2, "big") + data)
                if panel in ready:
                    data = panel.recv(4096)
                    if not data:
                        break
                    pending += data
                    while len(pending) >= 3 and len(pending) >= 3 + int.from_bytes(pending[1:3], "big"):
                        kind, size = pending[0], int.from_bytes(pending[1:3], "big")
                        body, pending = pending[3:3 + size], pending[3 + size:]
                        if kind == REC_DATA:
                            self.from_panel += len(body)
                            guest.sendall(body)
        except OSError as err:
            self.error = str(err)


def api_listening(port: int) -> bool:
    """True when the guest's API port holds a connection open. QEMU's port forward accepts at
    once whatever the guest does; when nothing listens in the guest, the guest refuses and the
    forward closes the connection (recv gives b""). A listening API sends nothing and waits."""
    try:
        with socket.create_connection((loopback(LOOPBACK), port), timeout=2) as s:
            s.settimeout(2)
            try:
                return s.recv(1) != b""
            except socket.timeout:
                return True
    except OSError:
        return False


def control(port: int, command: str) -> None:
    """One command on the mock panel's control port. A refusal is not this script's business."""
    try:
        with socket.create_connection((loopback(LOOPBACK), port), timeout=3) as s:
            s.sendall((command + "\n").encode("ascii"))
            s.recv(4096)
    except OSError:
        pass


# The probe's settle time (tests/esphome/vcore-emu.yaml, emu_probe.settle). The boot hold of the
# visonic hub (at most 30 s in that YAML, with a blank store and no panel state) is over by then.
SETTLE_MS = 45000


def settled_reports(path: Path) -> int:
    """How many probe reports came after the probe's settle time."""
    try:
        text = path.read_bytes().decode("utf-8", "replace")
    except OSError:
        return 0
    return sum(1 for m in re.finditer(r"EMU heap t_ms=(\d+)", text) if int(m.group(1)) > SETTLE_MS)


def parse(log: str) -> dict:
    heap = [dict(pair.split("=", 1) for pair in line.split("EMU heap ", 1)[1].split()) for line in log.splitlines() if "EMU heap " in line]
    tasks: dict[str, int] = {}
    for line in log.splitlines():
        m = re.search(r"EMU task name=(\S+) stack_free_min=(\d+)", line)
        if m:
            tasks[m.group(1)] = int(m.group(2))  # the last report wins: a high water only falls
    finished = "setup() finished" if "setup() finished" in log else ""
    # The hub's own budget (core-contracts.md: 20 ms a pass), after setup: its warning line.
    after = log.split("setup() finished", 1)[1] if finished else ""
    over = [line.strip() for line in after.splitlines() if "over the 20 ms budget" in line]
    return {"reports": len(heap), "last": heap[-1] if heap else {}, "tasks": tasks, "log_tail": finished, "over_budget": over[:1]}


def judge(found: dict, api_open: bool, from_panel: int, min_free_heap: int = MIN_FREE_HEAP) -> list[str]:
    problems = []
    last = found["last"]
    if found["reports"] < 3:
        return [f"the probe reported {found['reports']} times, fewer than 3: the image did not get far enough"]
    if int(last["min_free"]) - WIFI_WORST_BYTES < min_free_heap:
        problems.append(f"lowest free heap since boot {last['min_free']} bytes, less Wi-Fi's {WIFI_WORST_BYTES}, is under {min_free_heap}")
    if found.get("over_budget"):
        problems.append(f"a loop pass of the hub went over its 20 ms budget after setup: {found['over_budget']}")
    if int(last["largest"]) < MIN_LARGEST_BLOCK:
        problems.append(f"largest free block {last['largest']} bytes, under {MIN_LARGEST_BLOCK}")
    if not found["tasks"]:
        problems.append("no task was listed: the stack high water marks are unknown")
    for name in OUR_TASKS:
        if name not in found["tasks"]:
            problems.append(f"task {name} was not listed")
    for name, free in sorted(found["tasks"].items()):
        floor = MIN_STACK_FREE if name in OUR_TASKS else MIN_STACK_FREE_IDF
        if free < floor:
            problems.append(f"task {name} has {free} bytes of stack never used, under {floor}")
    if int(last["t_ms"]) <= SETTLE_MS:
        problems.append(f"no report came after the settle time of {SETTLE_MS} ms: the settled gap was not measured")
    if "setup() finished" not in found.get("log_tail", ""):
        problems.append("setup() never finished: the boot hold did not end")
    if int(last["loop_max_gap_settled_ms"]) >= MAX_LOOP_GAP_MS:
        problems.append(f"the main loop stood still for {last['loop_max_gap_settled_ms']} ms after settling (limit {MAX_LOOP_GAP_MS})")
    if not api_open:
        problems.append("the API port did not answer through the port forward: the guest's network did not come up")
    if from_panel == 0:
        problems.append("the guest received no byte from the mock panel over UART1")
    return problems


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=900, help="the most wall-clock time the run may take")
    ap.add_argument("--reports", type=int, default=12, help="end after this many reports of the probe after its settle time")
    ap.add_argument("--icount", type=int, default=ICOUNT_SHIFT,
                    help="QEMU -icount shift: one instruction is 2^N ns of guest time. -1: off, the guest runs on the host's clock")
    ap.add_argument("--out", type=Path, default=REPO / "tests/emu/build")
    ap.add_argument("--flash-image", type=Path, default=BUILD / "firmware.factory.bin")
    ap.add_argument("--panel-baud", type=int, default=9600)
    ap.add_argument("--rejudge", type=Path, help="judge the log and result of a finished run in this directory again")
    ap.add_argument("--min-free-heap", type=int, default=MIN_FREE_HEAP, help="with --rejudge: the heap floor to judge against")
    args = ap.parse_args(argv)
    if args.rejudge:
        done = json.loads((args.rejudge / "result.json").read_text())
        found = parse((args.rejudge / "uart0.log").read_text(errors="replace"))
        problems = judge(found, done["api_port_open"], done["uart1_from_panel"], args.min_free_heap)
        for line in problems:
            print(f"emu: FAIL: {line}", file=sys.stderr)
        return 1 if problems else 0
    if not QEMU.is_file():
        print(f"run_emu: no QEMU at {QEMU}", file=sys.stderr)
        return 2
    if not args.flash_image.is_file():
        print(f"run_emu: no image at {args.flash_image}. Build it: make emu-build", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    flash = args.out / "flash.bin"
    make_flash(args.flash_image, flash)
    # SIGTERM ends the run like the time limit does: the finally below stops QEMU and the mock.
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    procs: list[subprocess.Popen] = []
    log_path = args.out / "uart0.log"
    try:
        panel = subprocess.Popen([sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                                  "--profile", "firmware", "--set", f"baud={args.panel_baud}"],
                                 cwd=TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "panel.err", "w"), text=True,
                                 start_new_session=True)
        procs.append(panel)
        ready = json.loads(panel.stdout.readline())
        loopback(ready["host"])
        bridge = Bridge(int(ready["uart_port"]), args.panel_baud)
        bridge.start()
        api_port = free_port()
        cmd = [str(QEMU), "-machine", "esp32", "-display", "none", "-monitor", "none", "-no-reboot",
               "-serial", f"file:{log_path}", "-serial", f"tcp:{LOOPBACK}:{bridge.port}",
               "-drive", f"file={flash},if=mtd,format=raw",
               "-nic", f"user,model=open_eth,restrict=on,hostfwd=tcp:{LOOPBACK}:{api_port}-:{API_PORT_IN_GUEST}"]
        if args.icount >= 0:
            # sleep=off: when the guest idles, its clock jumps to its next timer at once. With
            # sleep=on it would follow the host's clock while idle, and a host that descheduled
            # QEMU would show as a loop that stood still (a 55 ms gap, 18 Dec 2026).
            cmd[1:1] = ["-icount", f"shift={args.icount},sleep=off"]
        (args.out / "qemu.cmd").write_text(" ".join(cmd) + "\n")
        # UART0 goes to a file: QEMU's stdio back end writes nothing when its output is not a terminal.
        with open(args.out / "qemu.out", "wb") as qemu_out:
            qemu = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=qemu_out, stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(qemu)
            started = time.monotonic()
            api_open = False
            step = 0
            while time.monotonic() - started < args.seconds and qemu.poll() is None:
                time.sleep(1)
                if settled_reports(log_path) >= args.reports:
                    break
                if int(time.monotonic() - started) % 5 == 0:
                    control(int(ready["control_port"]), PANEL_STEPS[step % len(PANEL_STEPS)])
                    step += 1
                if not api_open and time.monotonic() - started > 10:
                    api_open = api_listening(api_port)
        bridge.running = False
    finally:
        for proc in procs:
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                    proc.wait(timeout=5)
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
    log = ANSI.sub("", log_path.read_bytes().decode("utf-8", "replace"))
    log_path.write_text(log)
    found = parse(log)
    problems = judge(found, api_open, bridge.from_panel)
    result = {"passed": not problems, "problems": problems, "icount": args.icount, "seconds": args.seconds, **found,
              "uart1_to_panel": bridge.to_panel, "uart1_from_panel": bridge.from_panel, "api_port_open": api_open,
              "gates": {"min_free_heap": MIN_FREE_HEAP, "min_largest_block": MIN_LARGEST_BLOCK, "min_stack_free": MIN_STACK_FREE, "min_stack_free_idf": MIN_STACK_FREE_IDF,
                        "max_loop_gap_ms": MAX_LOOP_GAP_MS}}
    (args.out / "result.json").write_text(json.dumps(result, indent=1) + "\n")
    last = found["last"]
    if last:
        print(f"emu: heap free {last['free']}, lowest {last['min_free']} (gate {MIN_FREE_HEAP} plus Wi-Fi's {WIFI_WORST_BYTES}), largest block {last['largest']} "
              f"(gate {MIN_LARGEST_BLOCK}); loop stood still at most {last['loop_max_gap_ms']} ms since boot, "
              f"{last['loop_max_gap_settled_ms']} ms after settling (gate {MAX_LOOP_GAP_MS}); {len(found['tasks'])} tasks, least stack "
              f"never used {min(found['tasks'].values()) if found['tasks'] else '?'} bytes (gates {MIN_STACK_FREE} ours, "
              f"{MIN_STACK_FREE_IDF} the IDF's); UART1 "
              f"{bridge.from_panel} bytes in, {bridge.to_panel} out; API port {'open' if api_open else 'closed'}")
    for name, free in sorted(found["tasks"].items(), key=lambda kv: kv[1]):
        print(f"  task {name:16} stack never used {free} bytes")
    for line in problems:
        print(f"emu: FAIL: {line}", file=sys.stderr)
    print(f"emu: {'pass' if not problems else 'FAIL'} (log and result in {args.out})")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

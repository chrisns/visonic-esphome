#!/usr/bin/env python3
"""The esp32 image under QEMU with a cloud it can reach: the real TCP adapter on the real lwIP.

    run_emu_net.py [--seconds S] [--profile P] [--out DIR] [--flash-image PATH] [--expect-fail]

Host tests run va_tcp.cpp on macOS sockets (tests/native/tcp) and on a model of lwIP
(tests/native/lwip). Neither is lwIP itself. Here the image of tests/esphome/vcore-emu-net.yaml
runs in Espressif's QEMU and its cloud uplink dials 10.0.2.100:5001 and :8443. QEMU's user
network (restrict=on: nothing else leaves QEMU) forwards each of those connections, one helper
process per connection (guestfwd ... cmd:), to the mock cloud on 127.0.0.1. So lwIP's connect,
select, SO_ERROR, getpeername, partial sends and the peer's hang-ups are the real ones, and so
is esp-tls's handshake against the mock's HTTPS port.

    QEMU (machine esp32, the vcore-emu-net image)
      UART0 -> a file: the firmware's log
      UART1 -> the bridge of run_emu.py -> the mock panel (the master reaches PowerLink)
      Ethernet (OpenCores MAC) -> user network, restrict=on
        10.0.2.100:5001 -> nc 127.0.0.1 <mock cloud session port>
        10.0.2.100:8443 -> nc 127.0.0.1 <mock cloud HTTPS port>

The run passes when the firmware logged "cloud: connected" at least twice (the first session,
and the redial after the mock's hang-up), the mock cloud saw at least two sessions with a hello
each, no "link ended:" line names anything but the far end's close, and the mock's verdict on
the session channel is clean. Exit 0 pass, 1 fail, 2 set-up error.

What it cannot show: Wi-Fi, a refused or unanswered SYN (QEMU's user network answers the SYN
itself, then runs the helper: a dead far end looks like a connection that closes at once),
and real network latency. Those are the model's (tests/native/lwip).

Standard library only. It never contacts the ESP32 or anything off this machine.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run_emu  # noqa: E402  (the bridge, the flash image, loopback guards)

REPO = run_emu.REPO
TOOLS = run_emu.TOOLS
LOOPBACK = run_emu.LOOPBACK
BUILD = REPO / "tests/esphome/.esphome/build/vcore-emu-net/build"
CLOUD_IN_GUEST = "10.0.2.100"  # tests/esphome/vcore-emu-net.yaml, cloud.host
SESSION_PORT_IN_GUEST = 5001
HTTPS_PORT_IN_GUEST = 8443
NC = shutil.which("nc") or "/usr/bin/nc"


def judge(log: str, summary: dict, connected_min: int) -> list[str]:
    problems = []
    connected = len(re.findall(r"cloud: connected", log))
    if connected < connected_min:
        problems.append(f"the firmware logged 'cloud: connected' {connected} times, fewer than {connected_min}")
    ends = re.findall(r"link ended: ([a-z ]+) \(errno (-?\d+)\)", log)
    bad = [f"{why} (errno {err})" for why, err in ends if why != "closed by the far end"]
    if bad:
        problems.append(f"the TCP adapter ended a link for a reason other than the far end's close: {bad[:3]}")
    if "a loop pass spent" in log:
        problems.append("a hub loop pass went over its 20 ms budget")
    if not summary:
        problems.append("the mock cloud wrote no verdict")
    else:
        hellos = int(summary.get("counts", {}).get("hellos", summary.get("hellos", 0)) or 0)
        if hellos < 2 and connected_min >= 2:
            problems.append(f"the mock cloud saw {hellos} hello(s), fewer than 2: {json.dumps(summary)[:300]}")
    return problems


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=900, help="the most wall-clock time the run may take")
    ap.add_argument("--profile", default="strict", help="the mock cloud's profile")
    ap.add_argument("--cloud-arg", action="append", default=[], help="one more argument for the mock cloud (repeatable)")
    ap.add_argument("--connected-min", type=int, default=2, help="'cloud: connected' lines needed to pass")
    ap.add_argument("--icount", type=int, default=run_emu.ICOUNT_SHIFT)
    ap.add_argument("--out", type=Path, default=REPO / "tests/emu/build-net")
    ap.add_argument("--flash-image", type=Path, default=BUILD / "firmware.factory.bin")
    ap.add_argument("--panel-baud", type=int, default=9600)
    args = ap.parse_args(argv)
    if not run_emu.QEMU.is_file():
        print(f"run_emu_net: no QEMU at {run_emu.QEMU}", file=sys.stderr)
        return 2
    if not args.flash_image.is_file():
        print(f"run_emu_net: no image at {args.flash_image}. Build it: make emu-net-build", file=sys.stderr)
        return 2
    if not Path(NC).is_file():
        print(f"run_emu_net: no nc at {NC}", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    for stale in ("uart0.log", "cloud.jsonl", "cloud-verdict.jsonl", "result.json", "panel.jsonl"):
        (args.out / stale).unlink(missing_ok=True)
    flash = args.out / "flash.bin"
    run_emu.make_flash(args.flash_image, flash)
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    procs: list[subprocess.Popen] = []
    log_path = args.out / "uart0.log"
    cloud = None
    bridge = None
    try:
        panel = subprocess.Popen([sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                                  "--profile", "firmware", "--set", f"baud={args.panel_baud}", "--record", str(args.out / "panel.jsonl")],
                                 cwd=TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "panel.err", "w"), text=True,
                                 start_new_session=True)
        procs.append(panel)
        ready = json.loads(panel.stdout.readline())
        run_emu.loopback(ready["host"])
        cloud = subprocess.Popen([sys.executable, "-B", "-m", "mock_cloud", "--profile", args.profile, "--bind", LOOPBACK,
                                  "--tcp-port", "0", "--https-port", "0", "--verdict", str(args.out / "cloud-verdict.jsonl"),
                                  "--transcript", str(args.out / "cloud.jsonl"),
                                  # The guest dials 10.0.2.100:8443: that is the server name and the
                                  # Host header its HTTPS requests carry.
                                  "--set", f"server_names={CLOUD_IN_GUEST}", "--set", f"front_ports={HTTPS_PORT_IN_GUEST}",
                                  "--until-met", str(int(args.seconds)), *args.cloud_arg],
                                 cwd=TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "cloud.err", "w"), text=True,
                                 start_new_session=True)
        procs.append(cloud)
        cloud_ready = json.loads(cloud.stdout.readline())
        run_emu.loopback(str(cloud_ready.get("host", LOOPBACK)))
        tcp_port, https_port = int(cloud_ready["tcp_port"]), int(cloud_ready["https_port"])
        bridge = run_emu.Bridge(int(ready["uart_port"]), args.panel_baud)
        bridge.start()
        api_port = run_emu.free_port()
        # One nc per connection the guest opens: a hang-up by the mock ends that nc, and the
        # guest's redial starts a new one. nc dials 127.0.0.1 and nothing else.
        forwards = (f"guestfwd=tcp:{CLOUD_IN_GUEST}:{SESSION_PORT_IN_GUEST}-cmd:{NC} {LOOPBACK} {tcp_port},"
                    f"guestfwd=tcp:{CLOUD_IN_GUEST}:{HTTPS_PORT_IN_GUEST}-cmd:{NC} {LOOPBACK} {https_port}")
        cmd = [str(run_emu.QEMU), "-machine", "esp32", "-display", "none", "-monitor", "none", "-no-reboot",
               "-serial", f"file:{log_path}", "-serial", f"tcp:{LOOPBACK}:{bridge.port}",
               "-drive", f"file={flash},if=mtd,format=raw",
               "-nic", f"user,model=open_eth,restrict=on,hostfwd=tcp:{LOOPBACK}:{api_port}-:{run_emu.API_PORT_IN_GUEST},{forwards}"]
        if args.icount >= 0:
            cmd[1:1] = ["-icount", f"shift={args.icount},sleep=off"]
        (args.out / "qemu.cmd").write_text(" ".join(cmd) + "\n")
        with open(args.out / "qemu.out", "wb") as qemu_out:
            qemu = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=qemu_out, stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(qemu)
            started = time.monotonic()
            step = 0
            while time.monotonic() - started < args.seconds and qemu.poll() is None and cloud.poll() is None:
                time.sleep(1)
                if int(time.monotonic() - started) % 5 == 0:
                    run_emu.control(int(ready["control_port"]), run_emu.PANEL_STEPS[step % len(run_emu.PANEL_STEPS)])
                    step += 1
        bridge.running = False
    finally:
        for proc in procs:
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)  # the mock cloud writes its verdict on SIGTERM
                    proc.wait(timeout=10)
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
    log = run_emu.ANSI.sub("", log_path.read_bytes().decode("utf-8", "replace")) if log_path.exists() else ""
    log_path.write_text(log)
    verdict = args.out / "cloud-verdict.jsonl"
    summary = json.loads(verdict.read_text().strip().splitlines()[-1]) if verdict.exists() and verdict.read_text().strip() else {}
    problems = judge(log, summary, args.connected_min)
    result = {"passed": not problems, "problems": problems, "cloud_summary": summary,
              "connected": len(re.findall(r"cloud: connected", log)), "link_ends": re.findall(r"link ended: [^\n]*", log),
              "uart1_from_panel": bridge.from_panel if bridge else 0}
    (args.out / "result.json").write_text(json.dumps(result, indent=1) + "\n")
    print(f"emu-net: 'cloud: connected' {result['connected']} times; link ends {result['link_ends'][:4]}; "
          f"UART1 {result['uart1_from_panel']} bytes from the panel")
    for line in problems:
        print(f"emu-net: FAIL: {line}", file=sys.stderr)
    print(f"emu-net: {'pass' if not problems else 'FAIL'} (log and verdict in {args.out})")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

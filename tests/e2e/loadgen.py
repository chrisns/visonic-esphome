#!/usr/bin/env python3
"""Artificial load for the stall gate's reliability runs (the Phase 7 report section 1).

    loadgen.py --workers N --seconds S [--spawn]

N worker processes, each alternating a burst of computation (5 to 60 ms) with a short sleep
(1 to 15 ms). Bursts that sleep look like a build: the scheduler cannot tell them from an
interactive program and gives them the same priority as the host program. With --spawn each
worker also starts a short-lived process now and then, as a compiler driver does.

It ends by itself after S seconds (a hard limit, at most 3600), and when its parent goes
away. Every worker is in this process's group and is ended with it. It opens no socket.
"""

from __future__ import annotations

import argparse
import os
import random
import signal
import subprocess
import sys
import time


def worker(seed: int, until: float, spawn: bool, parent: int) -> None:
    rng = random.Random(seed)
    junk = bytearray(4 << 20)  # 4 MiB to walk through, so that the caches are disturbed too
    while time.monotonic() < until and os.getppid() == parent:
        burst_end = time.monotonic() + rng.uniform(0.005, 0.060)
        i = rng.randrange(len(junk))
        while time.monotonic() < burst_end:
            for _ in range(2000):
                junk[i] = (junk[i] + 1) & 0xFF
                i = (i + 4099) % len(junk)
        if spawn and rng.random() < 0.05:
            subprocess.run(["/usr/bin/true"], check=False)
        time.sleep(rng.uniform(0.001, 0.015))


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--workers", type=int, default=16)
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--spawn", action="store_true")
    args = ap.parse_args(argv)
    seconds = min(max(args.seconds, 1.0), 3600.0)
    until = time.monotonic() + seconds
    me = os.getpid()
    children = []
    for n in range(max(1, min(args.workers, 64))):
        pid = os.fork()
        if pid == 0:
            try:
                worker(n, until, args.spawn, me)
            finally:
                os._exit(0)
        children.append(pid)

    def end(*_: object) -> None:
        for pid in children:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass

    signal.signal(signal.SIGTERM, lambda *_: (end(), sys.exit(0)))
    try:
        for pid in children:
            os.waitpid(pid, 0)
    finally:
        end()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

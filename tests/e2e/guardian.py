#!/usr/bin/env python3
"""The guardian of an end-to-end run: it makes sure no process outlives the runner.

The runner starts this first, with a pipe to its standard input, and puts every process it
starts afterwards into this process's group. The guardian then only waits for the pipe to
close. That happens when the runner closes it, and also when the runner dies in any way at
all, a SIGKILL included, because the operating system closes a dead process's pipes.

When the pipe closes, the guardian ends everybody in its group: SIGTERM first, so that a
mock can write its verdict, then SIGKILL after a grace period for whatever ignored that.
The SIGKILL goes to the whole group, the guardian included. That is its last act.

It prints one JSON line with its group id when it is ready. Standard library only.

    guardian.py [--grace SECONDS] [--log FILE] [--inert]

--inert is for the runner's own test: the guardian then makes the group and does nothing
when the pipe closes, which is what "no guardian" looks like. A test uses it to show that
it can tell a run that leaves processes behind from one that does not.
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import subprocess
import sys
import time


def members(group: int) -> list[int]:
    """Every process in the group but this one."""
    # `ps` runs in a group of its own, or it would count itself among the members.
    done = subprocess.run(["ps", "-A", "-o", "pid=,pgid="], capture_output=True, text=True, check=False, process_group=0)
    found = []
    for line in done.stdout.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[1] == str(group) and int(parts[0]) != os.getpid():
            found.append(int(parts[0]))
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--grace", type=float, default=3.0)
    parser.add_argument("--log")
    parser.add_argument("--inert", action="store_true")
    args = parser.parse_args()
    group = os.getpgrp()
    if group != os.getpid():
        print("guardian: it must be started as the leader of a process group of its own", file=sys.stderr)
        return 2
    # What ends the others must not end the guardian before its work is done.
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGPIPE):
        signal.signal(sig, signal.SIG_IGN)
    print(json.dumps({"guardian": 1, "pid": os.getpid(), "pgid": group}), flush=True)

    def note(text: str) -> None:
        if args.log:
            with open(args.log, "a", encoding="ascii") as handle:
                handle.write(f"{time.strftime('%H:%M:%S')} {text}\n")

    sys.stdin.buffer.read()  # until the runner closes the pipe, or is gone
    left = members(group)
    if args.inert:
        note(f"inert: the pipe closed with {len(left)} process(es) in the group, and nothing was done about them")
        return 0
    if not left:
        note("the pipe closed and the group was already empty")
        return 0
    note(f"the pipe closed with {len(left)} process(es) still running: {left}. Sending SIGTERM")
    os.killpg(group, signal.SIGTERM)
    deadline = time.monotonic() + args.grace
    while time.monotonic() < deadline:
        left = members(group)
        if not left:
            note("all of them ended on SIGTERM")
            return 0
        time.sleep(0.05)
    note(f"{len(left)} process(es) ignored SIGTERM: {left}. Sending SIGKILL to the group")
    os.killpg(group, signal.SIGKILL)  # this process too
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

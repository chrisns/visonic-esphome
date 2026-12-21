#!/usr/bin/env python3
"""Where the time of make check goes: per target, per phase, and per live scenario.

    tools/checktime targets LOG [--before OLD_LOG]   per target of a jobshell log, by phase
    tools/checktime scenarios [DIR ...]              the wall time of each live run (verdict.json)

`targets` reads the log that tools/checkperf/jobshell.sh writes with CHECKPERF_LOG set
(make check CHECKPERF_LOG=/abs/times.tsv). Each target's time is the sum of its commands; its
phase is quiet when it is in CHECK_QUIET of mk/checkperf.mk, wide otherwise. The quiet phase
runs one target at a time, so its wall time is the sum of its targets. With --before, a second
log of the same goal, each target gets its old time and the difference.

`scenarios` reads the verdict.json of every run of tests/e2e/runner.py under the directories
given (default: tests/e2e/build and tests/native/build/cloud_rig/runs) and prints its wall_s,
longest first. A verdict written before runner.py recorded wall_s has none and is listed as such.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def quiet_targets(mk: Path = ROOT / "mk" / "checkperf.mk") -> list[str]:
    """The words of CHECK_QUIET, read from mk/checkperf.mk (continued lines included)."""
    text = mk.read_text().replace("\\\n", " ")
    found = re.search(r"^CHECK_QUIET\s*:=(.*)$", text, re.M)
    return found.group(1).split() if found else []


def busy_per_target(log: Path) -> dict[str, float]:
    """The summed time of each target's commands in a jobshell log (target, start, end, status)."""
    busy: dict[str, float] = defaultdict(float)
    for line in log.read_text().splitlines():
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        try:
            start, end = float(parts[1]), float(parts[2])
        except ValueError:
            continue
        busy[re.sub(r"/[^/]+\.o$", "/*.o", parts[0])] += end - start
    return dict(busy)


def targets_report(log: Path, before: Path | None, quiet: list[str]) -> list[str]:
    now = busy_per_target(log)
    old = busy_per_target(before) if before else {}
    lines = []
    for phase, names in (("quiet", [t for t in now if t in quiet]), ("wide", [t for t in now if t not in quiet])):
        total = sum(now[t] for t in names)
        head = f"{phase} phase: {len(names)} targets, {total:.0f} s summed"
        if before:
            was = sum(old.get(t, 0.0) for t in set(names) | {t for t in old if (t in quiet) == (phase == "quiet")})
            head += f" (before {was:.0f} s)"
        lines.append(head)
        for target in sorted(names, key=now.get, reverse=True):
            row = f"  {now[target]:8.1f}  {target}"
            if before:
                row = f"  {now[target]:8.1f}  {old.get(target, 0.0):8.1f}  {now[target] - old.get(target, 0.0):+8.1f}  {target}"
            lines.append(row)
    return lines


def scenarios_report(dirs: list[Path]) -> list[str]:
    runs = []
    for folder in dirs:
        for verdict in sorted(folder.glob("**/verdict.json")):
            try:
                data = json.loads(verdict.read_text())
            except (OSError, ValueError):
                continue
            runs.append((data.get("wall_s"), data.get("scenario") or verdict.parent.name, data.get("passed")))
    timed = sorted((r for r in runs if r[0] is not None), key=lambda r: -float(r[0]))
    lines = [f"  {float(w):8.1f} s  {name}{'' if ok else '  (failed)'}" for w, name, ok in timed]
    lines += [f"  {'no wall_s':>10}  {name}" for w, name, _ in runs if w is None]
    total = sum(float(r[0]) for r in timed)
    return [f"{len(runs)} live runs, {total:.0f} s of them timed"] + lines


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="mode", required=True)
    t = sub.add_parser("targets")
    t.add_argument("log", type=Path)
    t.add_argument("--before", type=Path)
    s = sub.add_parser("scenarios")
    s.add_argument("dirs", nargs="*", type=Path)
    a = ap.parse_args(argv)
    if a.mode == "targets":
        if not busy_per_target(a.log):
            print(f"checktime: {a.log} holds no timed command", file=sys.stderr)
            return 1
        print("\n".join(targets_report(a.log, a.before, quiet_targets())))
        return 0
    dirs = a.dirs or [ROOT / "tests" / "e2e" / "build", ROOT / "tests" / "native" / "build" / "cloud_rig" / "runs"]
    print("\n".join(scenarios_report([d for d in dirs if d.is_dir()])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

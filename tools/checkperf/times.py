#!/usr/bin/env python3
"""Sum the log of tools/checkperf/jobshell.sh per target.

    make check-wide CHECKPERF_LOG=/abs/times.tsv
    python3 -B tools/checkperf/times.py /abs/times.tsv [--top N]

For each target: the time its commands ran (summed), when its first command started and its
last ended, counted from the first command of the log. Pattern-built objects of one directory
are summed as one line (dir/*.o). The wall time is from the first start to the last end; the
busy time is the sum over every command, so busy / wall is how many ran at once on average.
"""

from __future__ import annotations

import argparse
import re
import sys
from collections import defaultdict
from pathlib import Path


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("log", type=Path)
    ap.add_argument("--top", type=int, default=40)
    a = ap.parse_args(argv)
    rows = []
    for line in a.log.read_text().splitlines():
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        target, start, end, status = parts[0], float(parts[1]), float(parts[2]), int(parts[3])
        rows.append((re.sub(r"/[^/]+\.o$", "/*.o", target), start, end, status))
    if not rows:
        print("times: the log is empty", file=sys.stderr)
        return 1
    t0 = min(r[1] for r in rows)
    busy: dict[str, float] = defaultdict(float)
    first: dict[str, float] = {}
    last: dict[str, float] = {}
    failed: set[str] = set()
    for target, start, end, status in rows:
        busy[target] += end - start
        first[target] = min(first.get(target, start), start)
        last[target] = max(last.get(target, end), end)
        if status != 0:
            failed.add(target)
    wall = max(last.values()) - t0
    total = sum(busy.values())
    print(f"wall {wall / 60:.1f} min, busy {total / 60:.1f} min ({total / wall:.1f} at once on average), {len(busy)} targets")
    print(f"{'busy s':>8} {'from':>7} {'to':>7}  target")
    for target in sorted(busy, key=busy.get, reverse=True)[: a.top]:
        mark = "  FAILED" if target in failed else ""
        print(f"{busy[target]:8.1f} {first[target] - t0:7.0f} {last[target] - t0:7.0f}  {target}{mark}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

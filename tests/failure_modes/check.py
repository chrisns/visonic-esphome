#!/usr/bin/env python3
"""The failure-mode table against the native suite's output.

    check.py TABLE.json SUITE_OUTPUT.txt TEST_SOURCE.cpp [MORE_SOURCES.cpp ...]

A `ready` row passes when every one of its tests printed `ok  <name>`. A `pending` row must say
what it waits for and which test it will get; if that test already passes, the row fails until
the table calls it ready (so that a merged phase cannot leave its row marked pending). Every
fm_ test in the source must belong to a row. Exit 0 when all of that holds.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path


def check(table: dict, output: str, source: str) -> tuple[list[str], list[str]]:
    passed = set(re.findall(r"^ok\s+(\S+)", output, re.M))
    failed = set(re.findall(r"^FAIL \[([^]|\s]+)", output, re.M))
    problems, lines = [], []
    named = set()
    for row in table["rows"]:
        if row["status"] == "ready":
            tests = row.get("tests", [])
            if not tests:
                problems.append(f"{row['id']}: ready with no test")
            for name in tests:
                named.add(name)
                if name in failed or name not in passed:
                    problems.append(f"{row['id']}: {name} did not pass")
            lines.append(f"  tested   {row['id']:24} {len(tests)} test(s)")
        elif row["status"] == "pending":
            when = row.get("when_ready", {})
            if not row.get("waits_for") or not when.get("test") or not row.get("owner"):
                problems.append(f"{row['id']}: pending without waits_for, owner and when_ready.test")
            elif when["test"] in passed:
                problems.append(f"{row['id']}: {when['test']} passes now; mark the row ready")
            named.add(when.get("test", ""))
            lines.append(f"  PENDING  {row['id']:24} waits for {row.get('owner')}")
        else:
            problems.append(f"{row['id']}: status '{row['status']}' is neither ready nor pending")
    for name in re.findall(r"VT_TEST\((fm_\w+)\)", source):
        if name not in named:
            problems.append(f"{name} belongs to no row of the table")
    return problems, lines


def main(argv: list[str]) -> int:
    table = json.loads(Path(argv[0]).read_text())
    # fixt: the fm_ tests may live in more than one source file (tests/native/test_fixt.cpp too).
    problems, lines = check(table, Path(argv[1]).read_text(), "\n".join(Path(a).read_text() for a in argv[2:]))
    ready = sum(1 for r in table["rows"] if r["status"] == "ready")
    print(f"failure modes: {ready} of {len(table['rows'])} rows tested on the host today, "
          f"{len(table['rows']) - ready} pending (each names the phase it waits for)")
    for line in lines:
        print(line)
    for line in problems:
        print(f"failure modes: {line}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

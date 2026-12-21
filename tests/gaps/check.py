#!/usr/bin/env python3
"""Test review F3: every pinned trace gap says what it leaves unjudged and what judges it.

    check.py coverage.json test_master3b.cpp out.txt MK_DIR

Fails (exit 1) when the gaps of the parity walk (the kKnownGaps table of test_master3b.cpp)
and the entries of coverage.json differ, when an entry has no design rule, when a 'judged'
entry names no judge, when a native judge did not pass in out.txt (the sanitizer suite's
output), when a live judge has no scenario file or is run by no make target of mk/, or when
a 'listed' entry does not say why it is not judged. A trace that is no longer pinned
must be marked 'closed'; its extra judges must still pass. Standard library only.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

KINDS = ("judged", "listed", "control", "closed")


def problems(coverage: dict, master_src: str, out: str, mk_text: str, scenarios: Path) -> list[str]:
    found: list[str] = []
    pinned = set(re.findall(r'\{"(mo_\d+_)", vt::Divergence::', master_src))
    entries = {g.get("trace", ""): g for g in coverage.get("gaps", [])}
    if not pinned:
        found.append("no pinned gap found in the walker's table: has its form changed?")
    for trace in sorted(pinned - set(entries)):
        found.append(f"{trace}: a pinned gap with no entry in coverage.json")
    for trace in sorted(set(entries) - pinned):
        if entries[trace].get("kind") != "closed":
            found.append(f"{trace}: an entry for a trace that is not a pinned gap (mark it 'closed')")
    for trace in sorted(set(entries) & pinned):
        if entries[trace].get("kind") == "closed":
            found.append(f"{trace}: 'closed' but the walker still pins it")
    passed = set(re.findall(r"^ok +(\S+)$", out, re.MULTILINE))
    for trace, g in sorted(entries.items()):
        kind = g.get("kind")
        if kind not in KINDS:
            found.append(f"{trace}: kind must be one of {KINDS}")
            continue
        if not g.get("rule"):
            found.append(f"{trace}: no design rule")
        native, live = g.get("native", []), g.get("live", [])
        if kind == "judged" and not native and not live:
            found.append(f"{trace}: 'judged' but no test or scenario judges it")
        if kind == "listed" and not g.get("why_not_judged"):
            found.append(f"{trace}: 'listed' but it does not say why it is not judged")
        if kind == "control" and (native or live):
            found.append(f"{trace}: a control trace names judges; make it 'judged'")
        for name in native:
            if name not in passed:
                found.append(f"{trace}: the native test {name} did not pass")
        for name in live:
            if not (scenarios / f"{name}.json").is_file():
                found.append(f"{trace}: no scenario tests/e2e/scenarios/{name}.json")
            elif not re.search(rf"\b{re.escape(name)}\b", mk_text):
                found.append(f"{trace}: no make target runs the scenario {name}")
    return found


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    coverage = json.loads(Path(argv[0]).read_text())
    master_src = Path(argv[1]).read_text()
    out = Path(argv[2]).read_text()
    mk_dir = Path(argv[3])
    mk_text = "\n".join(p.read_text() for p in sorted(mk_dir.glob("*.mk")))
    scenarios = Path(argv[1]).resolve().parents[1] / "e2e" / "scenarios"
    found = problems(coverage, master_src, out, mk_text, scenarios)
    for line in found:
        print(f"gap-coverage: {line}", file=sys.stderr)
    if found:
        return 1
    kinds = [g["kind"] for g in coverage["gaps"]]
    print(f"gap-coverage: {len(kinds) - kinds.count('closed')} pinned gaps: {kinds.count('judged')} judged elsewhere, "
          f"{kinds.count('listed')} listed with their reason, {kinds.count('control')} control traces; "
          f"{kinds.count('closed')} closed gaps whose extra judges still pass")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

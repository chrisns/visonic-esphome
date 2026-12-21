#!/usr/bin/env python3
"""Dry run of the scrubber over capture files. Prints counts and class labels, never a payload.

    python3 -B tools/exporter/dryrun.py                 the December logs and the preserved all.log, from
                                                        VISONIC_LIVE_LOGS and VISONIC_PRESERVED_LOG
    python3 -B tools/exporter/dryrun.py FORMAT:PATH ...  other files (FORMAT is a parser in sources.py)

Scrubbed traces and the count tables go under private/scrubbed/ only (git-ignored). Nothing here
writes to tests/vectors: promotion of a capture into a committed fixture is a separate decision.

The output is written in one step at the end, after every source has been scrubbed and proved.
A run that fails at any point leaves private/scrubbed/ as it was. A run that succeeds replaces
everything there: the traces and tables of an earlier run do not stay beside the new ones.
"""
from __future__ import annotations

import oracle

oracle.ensure_interpreter()

import glob  # noqa: E402
import json  # noqa: E402
import os  # noqa: E402
import re  # noqa: E402
import sys  # noqa: E402
from collections import Counter  # noqa: E402
from pathlib import Path  # noqa: E402

import scrub  # noqa: E402
import sources  # noqa: E402

OUT = oracle.PRIVATE / "scrubbed"
# A glob of raw live logs to scrub, from VISONIC_LIVE_LOGS. There is no default: live logs are private.
DECEMBER = os.environ.get("VISONIC_LIVE_LOGS", "")
# One preserved all.log capture, from VISONIC_PRESERVED_LOG. No default either: it is private too.
PRESERVED = os.environ.get("VISONIC_PRESERVED_LOG", "")
# Source ids from capture inventory G section 1. Output names use these, never a path.
KNOWN = {"run2": "D2", "run6": "D3", "run7": "D4", "run8": "D5", "run10": "D6", "run11": "D7", "all": "S1", "bridge": "S4"}


def source_id(path: Path, used: set[str]) -> str:
    match = re.search(r"(run\d+|all|bridge)\.log$", path.name)
    name = KNOWN.get(match.group(1)) if match else None
    if name is None or name in used:
        name = f"X{len(used) + 1}"
    used.add(name)
    return name


def denylisted(value: str | None) -> bool:
    """True when the value is a line of the denylist. The line is compared, never shown."""
    if not value:
        return False
    return value.upper() in {line.upper() for line in scrub.denylist_values()}


def run_one(kind: str, path: Path, name: str, rules) -> dict:
    skipped = sources.Skipped()
    records = list(sources.PARSERS[kind](path, skipped))
    own = sources.dominant_panel_id(records)
    ours = denylisted(own)
    # A capture whose panel id is not this installation's gets no cloud frame through at all.
    scrubber = scrub.Scrubber(own_ids=frozenset({own}) if ours else frozenset())
    gaps: dict[str, list[int]] = {}
    lines = sources.scrub_capture(records, scrubber, gaps)
    sources.prove_trace(lines, scrubber, rules, name)
    report = scrubber.report
    for kind_ in ("uart", "cloud"):
        total = sum(1 for r in records if (r.link == "panel") == (kind_ == "uart") and r.link != "https")
        if report.total(kind=kind_) != total:
            raise SystemExit(f"{name}: conservation failed for {kind_} records")
    header = {"schema": 1, "kind": "trace", "oracle_tag": oracle.TAG, "source": name, "scrubbed": True, "count": len(lines),
              "dropped_ids_rx": ",".join(str(i) for i in gaps.get("rx", [])), "dropped_ids_tx": ",".join(str(i) for i in gaps.get("tx", []))}
    # Nothing is written here. main() writes every trace and both tables in one step, after every source has passed.
    return {"name": name, "records": len(records), "kept": len(lines), "skipped": dict(skipped.counts), "report": report,
            "id_is_ours": ours, "cloud_frames": sum(1 for r in records if r.link == "cloud"), "trace": sources.trace_text(header, lines)}


def tables(results: list[dict]) -> str:
    """Markdown count tables for docs/design/scrubber.md. Class labels and numbers only."""
    names = [r["name"] for r in results]
    out = []

    def table(title: str, kind: str, direction: str, wanted: tuple[str, ...]) -> None:
        rows: dict[str, Counter] = {}
        for result in results:
            for (k, d, label, action, _rule), n in result["report"].rows.items():
                if k == kind and d == direction and action in wanted:
                    rows.setdefault(label, Counter())[result["name"]] += n
        if not rows:
            return
        out.append(f"\n**{title}**\n")
        out.append("| Class | " + " | ".join(names) + " |")
        out.append("|---|" + "---|" * len(names))
        for label in sorted(rows):
            out.append(f"| `{label}` | " + " | ".join(str(rows[label][n]) for n in names) + " |")
        out.append("| total | " + " | ".join(str(sum(rows[label][n] for label in rows)) for n in names) + " |")

    keep = (scrub.KEEP, scrub.REWRITE)
    table("UART, panel to bridge: frames that survive", "uart", "rx", keep)
    table("UART, panel to bridge: frames dropped", "uart", "rx", (scrub.DROP,))
    table("UART, bridge to panel: frames that survive", "uart", "tx", keep)
    table("UART, bridge to panel: frames dropped", "uart", "tx", (scrub.DROP,))
    table("Cloud to bridge: frames that survive (rebuilt under the fake id)", "cloud", "rx", keep)
    table("Cloud to bridge: frames dropped", "cloud", "rx", (scrub.DROP,))
    table("Bridge to cloud: frames that survive (rebuilt under the fake id)", "cloud", "tx", keep)
    table("Bridge to cloud: frames dropped", "cloud", "tx", (scrub.DROP,))

    out.append("\n**Decisions by rule**\n")
    out.append("| Record | Direction | Outcome | Rule | " + " | ".join(names) + " |")
    out.append("|---|---|---|---|" + "---|" * len(names))
    rules: dict[tuple, Counter] = {}
    for result in results:
        for (k, d, _label, action, rule), n in result["report"].rows.items():
            if k != "cloud-inner":
                rules.setdefault((k, d, action, rule), Counter())[result["name"]] += n
    for key in sorted(rules):
        out.append("| " + " | ".join(key) + " | " + " | ".join(str(rules[key][n]) for n in names) + " |")

    out.append("\n**Lines and bytes the parser did not turn into a record**\n")
    reasons = sorted({reason for r in results for reason in r["skipped"]})
    out.append("| Reason | " + " | ".join(names) + " |")
    out.append("|---|" + "---|" * len(names))
    for reason in reasons:
        out.append(f"| {reason} | " + " | ".join(str(r["skipped"].get(reason, 0)) for r in results) + " |")
    out.append("\n**Totals**\n")
    out.append("| | " + " | ".join(names) + " |")
    out.append("|---|" + "---|" * len(names))
    out.append("| frame records parsed | " + " | ".join(str(r["records"]) for r in results) + " |")
    out.append("| trace lines written | " + " | ".join(str(r["kept"]) for r in results) + " |")
    out.append("| panel id is this installation's | " + " | ".join("yes" if r["id_is_ours"] else ("no" if r["cloud_frames"] else "n/a") for r in results) + " |")
    return "\n".join(out) + "\n"


def main() -> int:
    oracle.guard()
    before = oracle.fingerprint()
    jobs: list[tuple[str, Path]] = []
    if len(sys.argv) > 1:
        for arg in sys.argv[1:]:
            kind, _, path = arg.partition(":")
            if kind not in sources.PARSERS or not path:
                raise SystemExit("arguments are FORMAT:PATH, with FORMAT one of " + ", ".join(sorted(sources.PARSERS)))
            jobs.append((kind, Path(path).expanduser()))
    else:
        jobs = [("december", Path(p)) for p in sorted((glob.glob(DECEMBER) if DECEMBER else []), key=lambda p: (len(p), p))] + ([("december", Path(PRESERVED).expanduser())] if PRESERVED else [])
    for _kind, path in jobs:
        if "live" in path.resolve().parts and "scratchpad" in str(path.resolve()):
            raise SystemExit("refusing a path under scratchpad/live/")
    rules = scrub.denylist_patterns()
    used: set[str] = set()
    results = [run_one(kind, path, source_id(path, used), rules) for kind, path in jobs if path.is_file()]
    text = tables(results)
    scrub.scan(text.encode(), rules, "the count tables")
    if oracle.fingerprint() != before:
        raise SystemExit("the reference tree changed during the dry run")
    files = {f"{r['name']}.jsonl": r["trace"] for r in results}
    files["COUNTS.md"] = text
    files["REPORT.jsonl"] = "".join(json.dumps({"source": r["name"], **row}) + "\n" for r in results for row in r["report"].as_lines())
    sources.publish_private(files)  # all of it or none of it
    print(text)
    print(f"dry run: {len(results)} source(s); traces, COUNTS.md and REPORT.jsonl are under private/scrubbed/")
    return 0


if __name__ == "__main__":
    sys.exit(main())

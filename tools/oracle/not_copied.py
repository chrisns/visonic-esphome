"""What the oracle does that the firmware must not copy, as data.

pyvisonic breaks rules that the firmware has to keep: it logs in on an armed panel, it logs
in again and again after a refusal or a stall. A trace
records what it did. Until 18 Dec 2026 a master had to do the same to pass a replay, and the
list of exceptions lived in prose (the Phase 1 harness review, B2).

Now there are two marks in a trace and one table beside the traces.

  `nc` on a line     "not copied". The panel judged this frame of the master's to break a
                     rule (mock_panel/panel.py, FRAME_RULES), or the frame follows from one
                     that did (it went into a session that should never have been opened, or
                     after a login that was not let in). The value is the rule. What the panel
                     answered to such a frame carries the mark, and so does the master's
                     acknowledgement of that answer. A replay neither expects these frames
                     nor feeds these answers. A master that sends one has failed.

  a region           A stretch of a trace where the oracle is no reference at all for a
                     correct master, because the correct master is somewhere else by then.
                     It is given by hand, per scenario, in scenarios.py (`no_oracle`), with
                     what replaces the comparison there.

  the table          tests/scenarios/parity/not_copied.jsonl: one row for each rule in each
                     trace with its counts, and one for each region. It is written when the
                     traces are recorded, and the check that regenerates the traces
                     regenerates it too. So a change to what is exempted shows as a changed
                     count in a committed file.

Nothing here is read by the firmware. The mock panel makes the marks. The trace walker
(tests/native/vt_trace.h) reads them from the trace itself.
"""

from __future__ import annotations

import json
import os
from typing import Any

# For each rule that marks a frame: what forbids the frame, and what a correct master does
# instead. A rule that turns up in a trace and is not here stops the recording.
RULES: dict[str, tuple[str, str]] = {
    "login_while_armed": (
        "S3",
        "It reads the panel state before any login. Armed, arming, in entry delay or in alarm: it sends no login, shows the "
        "state it read and waits for a disarmed panel (gate G-N04, parity.md D10)"),
    "login_during_image": (
        "S3",
        "It sends no login while a capture is on its way (gate G-K01i)"),
    "write_while_armed": (
        "S3",
        "It refuses the write itself and sends nothing (gate G-K01g)"),
    "session_gap": (
        "S5",
        "It waits ten seconds after the EXIT that ended a session before it logs in, so the panel never answers not ready "
        "(ruling R-29, parity.md F3)"),
    "login_repeat_denied": (
        "S9",
        "It stops after three refused logins and falls back to Standard mode. It never tries another code "
        "(gates G-N06 and G-N07, ruling R-24, parity.md D4 and D16)"),
    "login_budget": (
        "S9",
        "It takes a token of its login budget for every login and sends none without one (gate G-N06)"),
    "foreign_frame_in_session": (
        "S4",
        "It sends nothing but session frames while its own download session is open"),
    "command_in_installer": (
        "S5",
        "It holds a command for the ten seconds after its own session and sends it then (gate G-K10)"),
    "start_login_max": (
        "S9",
        "It makes at most four logins in one start (kStartLoginMax, timing row T-N21), each after an EXIT and the gap, "
        "and then falls back to Standard mode with the fault download_failed (boot-recovery.md rows R14 and R15)"),
    "ack_form": (
        "mock-panel.md L08",
        "It answers the panel's keep-alive with the five-byte form while it is enrolled, as pyvisonic does"),
    "ack_unsolicited": (
        "parity.md D19",
        "It acknowledges a good frame that wants it, once"),
    "min_gap": (
        "mock-panel.md R01",
        "It carries the time of the probe's last write across the hand-over and leaves the gap (parity.md F2)"),
    "glue": (
        "mock-panel.md D06",
        "It leaves 200 ms between the 3C and its first command (timing-contract.md T-E04)"),
    "image_ack_order": (
        "ruling R-02",
        "It sends the second image acknowledgement only after the panel has answered the first (parity.md D7)"),
    "acked_damaged_image": (
        "ruling R-31",
        "It checks the file against the CRC of its header and asks for a damaged file again (parity.md D20)"),
    "image_ack_early": (
        "parity.md D20",
        "It acknowledges a file when the last frame of the file has arrived"),
    "b0_during_image": (
        "S4",
        "It holds its polls while an image is arriving (line-scheduler.md, image stream mode)"),
    "a2_during_image": (
        "S4",
        "It holds its polls while an image is arriving"),
    "malformed_frame": (
        "mock-panel.md R13",
        "It sends every command in the form of pyvisonic's send table"),
    "bad_checksum": (
        "mock-panel.md L07",
        "It sends frames whose checksum the panel accepts"),
    "unknown_frame": (
        "mock-panel.md L11",
        "It sends only frame types the panel knows"),
    "forbidden_command": (
        "S7",
        "It keeps the gate: a command whose flag is off sends no frame"),
    "image_ack_wrong": (
        "mock-panel.md I07",
        "It names the image it is acknowledging"),
    "image_ack_late": (
        "parity.md T18",
        "It acknowledges an image inside the limit"),
}

REGION_KEYS = ("begin", "until", "then", "why")
REGION_OPTIONAL = ("forbid", "require", "expect", "most")


def _find(rows: list[dict[str, Any]], selector: str, start: int) -> int:
    """The index of the first row from `start` on that a selector names, or -1."""
    kind, _sep, arg = selector.partition(":")
    for at in range(start, len(rows)):
        row = rows[at]
        if kind == "nc" and row.get("ch") == "panel" and row.get("dir") == "tx" and row.get("nc") == arg:
            return at
        if kind == "damaged" and row.get("ch") == "panel" and row.get("dir") == "rx" and row.get("damaged"):
            return at
        if kind == "login" and row.get("ch") == "panel" and row.get("dir") == "tx" and row.get("hex", "").startswith("0d24") \
                and "oracle_only" not in row:
            logins = sum(1 for r in rows[start:at + 1] if r.get("ch") == "panel" and r.get("dir") == "tx"
                         and r.get("hex", "").startswith("0d24") and "oracle_only" not in r)
            if logins == int(arg):
                return at
        if kind == "rx" and row.get("ch") == "panel" and row.get("dir") == "rx" and row.get("hex", "").startswith(arg):
            return at
        if kind == "script" and row.get("ch") == "note" and row.get("k") == "script" and row.get("text", "").startswith(arg):
            return at
        if kind == "cmd" and row.get("ch") == "host" and row.get("k") == "command" and row.get("cmd") == arg:
            return at
        if kind == "link" and row.get("ch") == "panel" and row.get("k") == "link" and row.get("ctl") == arg:
            return at
    return -1


def amend_states(scenario_id: str, scenario: dict[str, Any], rows: list[dict[str, Any]]) -> None:
    """Write the firmware's deliberate state differences (`amend`) over pyvisonic's state lines.

    Each entry names its rule in parity.md, the values a master state line must have (`match`),
    the values it gets (`set`) and how many lines that is (`lines`). Any other number stops the
    run: the reference changed, and the rule has to be looked at again.
    """
    for spec in scenario.get("amend", []):
        hit = [r for r in rows if r.get("ch") == "state" and r.get("k") == "master"
               and all(key in r and r[key] == value for key, value in spec["match"].items())]
        if len(hit) != spec["lines"]:
            raise SystemExit(f"{scenario_id}: amendment {spec['rule']} matches {len(hit)} state lines, not {spec['lines']}")
        for row in hit:
            for key, value in spec["set"].items():
                if key not in row:
                    raise SystemExit(f"{scenario_id}: amendment {spec['rule']} sets `{key}`, which the line has not")
                row[key] = value


def mark_regions(scenario_id: str, scenario: dict[str, Any], rows: list[dict[str, Any]]) -> None:
    """Put the `no_oracle` regions of a scenario into its trace as `note` lines, `k: region`.

    Each region line says what replaces the comparison inside it:
      forbid   frame types (hex, with a space between) that the master must not send there
      require  values of the decoded state that must hold there, as `key=value` with spaces between
      expect   frame types of which at least one must be sent there
      most     `TT=N`: no more than N frames of type TT may be sent there
      then     `stop`: the walk ends with the region. `resume`: it goes on after it
      frames   how many frames of the oracle the region takes out of the comparison
    """
    made = 0
    search_from = 0
    for spec in scenario.get("no_oracle", []):
        for key in REGION_KEYS:
            if key not in spec:
                raise SystemExit(f"{scenario_id}: a no_oracle region needs `{key}`")
        begin = _find(rows, spec["begin"], search_from)
        if begin < 0:
            raise SystemExit(f"{scenario_id}: the region that begins at `{spec['begin']}` matches no line of the trace")
        end = len(rows) if spec["until"] == "end" else _find(rows, spec["until"], begin + 1)
        if end < 0:
            raise SystemExit(f"{scenario_id}: the region that ends at `{spec['until']}` has no such line after its beginning")
        made += 1
        name = f"{scenario_id}:region{made}"
        inside = [r for r in rows[begin:end] if r.get("ch") == "panel" and r.get("dir") == "tx" and "hex" in r and "oracle_only" not in r]
        stamp = {"t_ms": rows[begin]["t_ms"], "t_us": rows[begin]["t_us"], "ch": "note", "k": "region"}
        first = {**stamp, "ctl": "begin", "id": name, "then": spec["then"], "frames": len(inside),
                 "not_copied": sum(1 for r in inside if "nc" in r), "why": spec["why"]}
        for key in REGION_OPTIONAL:
            if spec.get(key):
                first[key] = spec[key]
        last_time = rows[end]["t_us"] if end < len(rows) else rows[-1]["t_us"]
        last = {"t_ms": last_time // 1000, "t_us": last_time, "ch": "note", "k": "region", "ctl": "end", "id": name}
        rows.insert(end, last)
        rows.insert(begin, first)
        search_from = end + 2


def table_rows(traces: list[str]) -> list[dict[str, Any]]:
    """The table: for each trace, one row per rule that marks lines in it and one per region."""
    out: list[dict[str, Any]] = []
    for path in traces:
        with open(path, encoding="utf-8") as f:
            lines = [json.loads(line) for line in f if line.strip()]
        ident = lines[0]["id"]
        by_rule: dict[str, dict[str, Any]] = {}
        for row in lines[1:]:
            rule = row.get("nc")
            if rule is None or row.get("ch") != "panel":
                continue
            if rule not in RULES:
                raise SystemExit(f"{ident}: a line is marked `nc: {rule}` and tools/oracle/not_copied.py has no entry for that rule")
            entry = by_rule.setdefault(rule, {"tx": 0, "acks": 0, "rx": 0, "first_n": row["n"], "last_n": row["n"]})
            if row["dir"] == "rx":
                entry["rx"] += 1
            elif row["hex"].startswith("0d02"):
                entry["acks"] += 1
            else:
                entry["tx"] += 1
            entry["last_n"] = row["n"]
        for rule in sorted(by_rule):
            invariant, instead = RULES[rule]
            out.append({"row": f"{ident}:{rule}", "scenario": ident, "what": "frames", "rule": rule, "forbidden_by": invariant,
                        **by_rule[rule], "instead": instead})
        for row in lines[1:]:
            if row.get("ch") == "note" and row.get("k") == "region" and row.get("ctl") == "begin":
                out.append({"row": row["id"], "scenario": ident, "what": "region", "frames": row["frames"], "not_copied": row["not_copied"],
                            "forbid": row.get("forbid", ""), "require": row.get("require", ""), "expect": row.get("expect", ""),
                            "most": row.get("most", ""),
                            "then": row["then"], "from_t_us": row["t_us"], "why": row["why"]})
    return out


def write_table(traces: list[str], path: str) -> None:
    from mock_panel.trace import ORACLE_TAG, SCHEMA, dumps  # noqa: PLC0415

    rows = table_rows(sorted(traces))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(dumps({"schema": SCHEMA, "kind": "parity_not_copied", "oracle_tag": ORACLE_TAG, "rows": len(rows),
                       "traces": len(traces)}) + "\n")
        for row in rows:
            f.write(json.dumps(row, separators=(",", ":"), ensure_ascii=True) + "\n")

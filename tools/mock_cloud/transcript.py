"""Transcript and verdict in the repo's fixture format: JSON Lines, flat objects.

Values are strings, integers or booleans. Bytes are lower-case hex. 'tx' and
'rx' are from the firmware's point of view (docs/design/README.md), so bytes
the mock RECEIVES are 'tx' and bytes the mock SENDS are 'rx'.
"""
from __future__ import annotations

import json
import time
from typing import Any

from . import behaviours

ORACLE_TAG = "esphome-port-oracle-1"


def _flat(obj: dict[str, Any]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for k, v in obj.items():
        if isinstance(v, (bytes, bytearray)):
            v = bytes(v).hex()
        elif isinstance(v, float):
            v = int(round(v))
        elif v is None:
            continue
        elif not isinstance(v, (str, int, bool)):
            raise TypeError(f"transcript value for {k!r} is not flat: {type(v).__name__}")
        out[k] = v
    return out


class Transcript:
    """Collects trace lines, findings, step and film results. Optionally writes the trace as it goes."""

    def __init__(self, path: str | None = None, **header: Any) -> None:
        self._t0 = time.monotonic()
        self._fh = open(path, "w", encoding="ascii", buffering=1) if path else None  # noqa: SIM115
        self.lines: list[dict[str, Any]] = []
        self.findings: list[dict[str, Any]] = []
        self.steps: list[dict[str, Any]] = []
        self.films: list[dict[str, Any]] = []
        self.counters: dict[str, int] = {}
        self.needs: list[dict[str, Any]] = []  # the requirement lines of the verdict, set when the run is judged
        self.header = _flat({"schema": 1, "kind": "mock_cloud_transcript", "oracle_tag": ORACLE_TAG, **header})
        self._write(self.header)

    def now_ms(self) -> int:
        return int((time.monotonic() - self._t0) * 1000)

    def _write(self, obj: dict[str, Any]) -> None:
        if self._fh is not None:
            self._fh.write(json.dumps(obj, separators=(",", ":"), sort_keys=False) + "\n")

    def _line(self, ch: str, **fields: Any) -> dict[str, Any]:
        obj = _flat({"t_ms": self.now_ms(), "ch": ch, **fields})
        self.lines.append(obj)
        self._write(obj)
        return obj

    # 'tx': the client sent it, the mock received it. 'rx': the mock sent it.
    def client_sent(self, ch: str, data: bytes, **fields: Any) -> None:
        self._line(ch, dir="tx", hex=data, **fields)

    def mock_sent(self, ch: str, data: bytes, **fields: Any) -> None:
        self._line(ch, dir="rx", hex=data, **fields)

    def note(self, about: str, event: str, **fields: Any) -> None:
        self._line("note", about=about, event=event, **fields)

    def state(self, **fields: Any) -> None:
        self._line("state", **fields)

    def count(self, name: str, by: int = 1) -> None:
        self.counters[name] = self.counters.get(name, 0) + by

    def finding(self, key: str, about: str, answer: str, detail: str = "", tag: str | None = None, **fields: Any) -> None:
        """A rule was broken. key is a behaviour key; answer says what the mock did on the wire.

        The tag is that of the behaviour. A caller gives another when the wire answer came from a
        switch set to a belief the behaviour's own tag does not cover.
        """
        tag = tag or behaviours.tag(key)
        obj = self._line("note", about=about, event="finding", rule=key, tag=tag, answer=answer, detail=detail, **fields)
        self.findings.append(obj)

    def step(self, **fields: Any) -> None:
        obj = self._line("note", about="cloud", event="step", **fields)
        self.steps.append(obj)

    def film(self, **fields: Any) -> None:
        obj = self._line("note", about="https", event="film", **fields)
        self.films.append(obj)

    def close(self) -> None:
        if self._fh is not None:
            self._fh.close()
            self._fh = None

    # ------------------------------------------------------------ verdict

    def steps_failed(self) -> int:
        return sum(1 for s in self.steps if not s.get("pass", False))

    def films_failed(self) -> int:
        return sum(1 for f in self.films if f.get("state") not in ("succeeded", "partial"))

    def films_ok(self) -> int:
        return len(self.films) - self.films_failed()

    def summary(self) -> dict[str, Any]:
        """The last line of the verdict. It has 24 keys, which is all the C++ fixture reader takes on one line.

        ok is true only when every requirement line is met. Those lines hold what the profile
        demands of a run, and the four things demanded of every run: no rule broken, no request
        that ended wrongly, no failed capture, no redial still awaited. A run that was never
        judged against requirements is not ok.
        """
        steps_failed, films_failed = self.steps_failed(), self.films_failed()
        unmet = sum(1 for n in self.needs if not n["met"])
        c = self.counters
        return _flat({
            "kind": "summary",
            "ok": bool(self.needs) and unmet == 0,
            "requirements": len(self.needs),
            "requirements_unmet": unmet,
            "findings": len(self.findings),
            "steps": len(self.steps),
            "steps_failed": steps_failed,
            "films": len(self.films),
            "films_failed": films_failed,
            "sessions": c.get("sessions", 0),
            "hellos": c.get("hellos", 0),
            "hangups": c.get("hangups", 0),
            "redials": c.get("redials", 0),
            "id_clashes": c.get("id_clashes", 0),
            "retransmits": c.get("retransmits", 0),
            "resends": c.get("resends", 0),
            "polls": c.get("polls", 0),
            "polls_bad": c.get("polls_bad", 0),
            "max_poll_gap_ms": c.get("max_poll_gap_ms", 0),
            "offline_events": c.get("offline_events", 0),
            "film_posts": c.get("film_posts", 0),
            "https_connections": c.get("https_connections", 0),
            "tls_failures": c.get("tls_failures", 0),
            "faults_applied": c.get("faults_applied", 0),
        })

    def verdict_lines(self) -> list[dict[str, Any]]:
        """Header, one line per step, film, finding and requirement, then the summary line (always last)."""
        head = dict(self.header)
        head["kind"] = "mock_cloud_verdict"
        out = [head]
        for s in self.steps:
            out.append({"kind": "step", **{k: v for k, v in s.items() if k not in ("ch", "about", "event")}})
        for f in self.films:
            out.append({"kind": "film", **{k: v for k, v in f.items() if k not in ("ch", "about", "event")}})
        for f in self.findings:
            out.append({"kind": "finding", **{k: v for k, v in f.items() if k not in ("ch", "event")}})
        out.extend(self.needs)
        out.append(self.summary())
        return out

    def write_verdict(self, path: str) -> None:
        with open(path, "w", encoding="ascii") as fh:
            for obj in self.verdict_lines():
                fh.write(json.dumps(obj, separators=(",", ":")) + "\n")

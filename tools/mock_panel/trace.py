"""Writer and reader for scenario traces in the repo's fixture format.

One flat JSON object a line. Values are strings, integers or booleans only. Bytes are
lower-case hex with no spaces. The schema is in docs/design/trace-format.md.
"""

from __future__ import annotations

import json
from typing import Any, Iterator

SCHEMA = 1
ORACLE_TAG = "esphome-port-oracle-1"
_LEAD = ("t_ms", "t_us", "ch", "dir", "k", "hex")


def _check(key: str, value: Any) -> Any:
    if isinstance(value, bool) or isinstance(value, int) or isinstance(value, str):
        return value
    raise TypeError(f"trace field {key!r} must be a string, an integer or a boolean, not {type(value).__name__}")


def dumps(obj: dict[str, Any]) -> str:
    """Stable key order: the leading keys first, then the rest sorted."""
    ordered: dict[str, Any] = {}
    for key in _LEAD:
        if key in obj:
            ordered[key] = _check(key, obj[key])
    for key in sorted(obj):
        if key not in ordered:
            ordered[key] = _check(key, obj[key])
    return json.dumps(ordered, separators=(",", ":"), ensure_ascii=True)


class TraceWriter:
    def __init__(self, path: str, kind: str, **header: Any) -> None:
        self._f = open(path, "w", encoding="utf-8", newline="\n")  # noqa: SIM115
        self.lines = 0
        self.frames = 0
        first = {"schema": SCHEMA, "kind": kind, "oracle_tag": ORACLE_TAG, **header}
        self._f.write(dumps(first) + "\n")

    def write(self, t_ns: int, ch: str, **fields: Any) -> None:
        us = t_ns // 1000
        self._f.write(dumps({"t_ms": us // 1000, "t_us": us, "ch": ch, **fields}) + "\n")
        self.lines += 1

    def frame(self, t_ns: int, direction: str, data: bytes, **fields: Any) -> int:
        self.frames += 1
        self.write(t_ns, "panel", dir=direction, hex=bytes(data).hex(), n=self.frames, **fields)
        return self.frames

    def close(self) -> None:
        self._f.close()


def read(path: str) -> Iterator[dict[str, Any]]:
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                yield json.loads(line)


class TraceBuffer:
    """A trace kept in memory until the run is over, then written in one go.

    Some things about a line are only known later: which frame an acknowledgement turned out
    to answer, that a frame broke a rule of the panel (the panel judges a frame when its last
    byte has arrived, and the line was made when the first one left), that a frame was never
    acknowledged at all. `write` and `frame` hand the line back, so the caller can add to it.
    """

    def __init__(self, kind: str, **header: Any) -> None:
        self.header: dict[str, Any] = {"schema": SCHEMA, "kind": kind, "oracle_tag": ORACLE_TAG, **header}
        self.rows: list[dict[str, Any]] = []
        self.lines = 0
        self.frames = 0

    def write(self, t_ns: int, ch: str, **fields: Any) -> dict[str, Any]:
        us = t_ns // 1000
        row = {"t_ms": us // 1000, "t_us": us, "ch": ch, **fields}
        self.rows.append(row)
        self.lines += 1
        return row

    def frame(self, t_ns: int, direction: str, data: bytes, **fields: Any) -> dict[str, Any]:
        self.frames += 1
        return self.write(t_ns, "panel", dir=direction, hex=bytes(data).hex(), n=self.frames, **fields)

    def save(self, path: str) -> None:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(dumps(self.header) + "\n")
            for row in self.rows:
                f.write(dumps(row) + "\n")

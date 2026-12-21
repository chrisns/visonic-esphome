"""Command line of the mock panel.

    python3 -B -m mock_panel serve [--uart-port N] [--control-port N] [--record FILE] [--set SWITCH=VALUE ...]
    python3 -B -m mock_panel table        the behaviour table, as markdown
    python3 -B -m mock_panel table --write    put that table into docs/design/mock-panel.md, section 3
    python3 -B -m mock_panel counts       how many behaviours carry each provenance tag
    python3 -B -m mock_panel profile      the firmware profile: each switch, its value and why

Run from the tools/ directory, or with tools/ on PYTHONPATH.
"""

from __future__ import annotations

import sys

from . import registry


def main() -> int:
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        print(__doc__)
        return 0
    cmd = sys.argv[1]
    if cmd == "serve":
        from . import tcp_server  # noqa: PLC0415

        return tcp_server.main(sys.argv[2:])
    if cmd == "table":
        if "--write" in sys.argv:
            import os  # noqa: PLC0415

            doc = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", "..", "docs", "design", "mock-panel.md"))
            with open(doc, encoding="utf-8") as f:
                text = f.read()
            begin, end = "<!-- table:begin -->", "<!-- table:end -->"
            head, rest = text.split(begin)
            tail = rest.split(end)[1]
            text = head + begin + "\n" + registry.counts_line() + "\n\n" + registry.markdown_table() + "\n" + end + tail
            begin, end = "<!-- profile:begin -->", "<!-- profile:end -->"
            if begin in text:
                head, rest = text.split(begin)
                text = head + begin + "\n" + registry.profile_table() + "\n" + end + rest.split(end)[1]
            with open(doc, "w", encoding="utf-8") as f:
                f.write(text)
            return 0
        print(registry.markdown_table())
        return 0
    if cmd == "profile":
        print(registry.profile_table())
        return 0
    if cmd == "counts":
        c = registry.counts()
        print(registry.counts_line())
        return 0
    raise SystemExit(f"unknown command {cmd!r}")


if __name__ == "__main__":
    raise SystemExit(main())

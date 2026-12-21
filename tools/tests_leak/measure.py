#!/usr/bin/env python3
"""Measure how often the leak guard would raise a false alarm on this tree.

    python3 -B tools/tests_leak/measure.py [--ids N] [--addresses N] [--seed S] [--with-untracked]

It makes N random 3-byte ids and N random hardware addresses, none of which is in the tree on
purpose, and searches every tracked file for each of them, in every form and view of
tools/leak_check.py, archives included. Any hit is a false alarm.
The output is a count per form, split between third_party/ and the rest. No denylist is read.

This is a measurement, not a test: it takes about a second per value. The figures quoted in
docs/design/scrubber.md section 12 came from it.
"""
from __future__ import annotations

import argparse
import random
import sys
from collections import Counter
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import leak_check  # noqa: E402


def corpus(top: Path, untracked: bool) -> list[tuple[str, list[tuple[str, bytes, bytes, bool]]]]:
    """Every piece of content the guard would read, with its views made once."""
    out = []
    for name, data in leak_check.tree_items(top, untracked):
        pieces = []
        names = [name.encode("utf-8", "surrogateescape")]
        for _where, content, text_only, member in leak_check.unpack(name, data):
            if member:
                names.append(member)
            for label, view, binary_ok in leak_check.views(content, text_only):
                pieces.append((label, view, view.lower(), binary_ok))
        for one in names:
            for label, view, binary_ok in leak_check.views(one, True):
                pieces.append((label + " [name]", view, view.lower(), binary_ok))
        out.append((name, pieces))
    return out


def hits(value: str, tree) -> dict[str, set[str]]:
    """form -> the files in which that form of the value was found."""
    found: dict[str, set[str]] = {}
    for form in leak_check.forms(value):
        for name, pieces in tree:
            for label, view, lowered, binary_ok in pieces:
                if form.binary and not binary_ok:
                    continue
                if leak_check._found(form, lowered if form.lowered else view):
                    found.setdefault(form.name + label.replace(" [name]", ""), set()).add(name)
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--ids", type=int, default=300)
    parser.add_argument("--addresses", type=int, default=100)
    parser.add_argument("--seed", type=int, default=20261217)
    parser.add_argument("--with-untracked", action="store_true", help="also read untracked files that are not ignored, as --all does")
    args = parser.parse_args()
    top = Path(leak_check.git("rev-parse", "--show-toplevel").decode().strip())
    import os  # noqa: PLC0415

    os.chdir(top)
    tree = corpus(top, args.with_untracked)
    size = sum(len(view) for _name, pieces in tree for label, view, _low, _b in pieces if label == "")
    print(f"tree: {len(tree)} {'tracked and untracked' if args.with_untracked else 'tracked'} files, {size / 1e6:.1f} MB to search after unpacking")
    rng = random.Random(args.seed)
    kinds = {
        "3-byte id": [f"{rng.getrandbits(24):06X}" for _ in range(args.ids)],
        "hardware address": [":".join(f"{rng.getrandbits(8):02x}" for _ in range(6)) for _ in range(args.addresses)],
    }
    for kind, values in kinds.items():
        per_form: Counter = Counter()
        per_form_vendored: Counter = Counter()
        per_file: dict[str, Counter] = {}
        tripped = tripped_vendored = 0
        for value in values:
            found = hits(value, tree)
            if kind == "hardware address":
                for form, files in hits(value.replace(":", ""), tree).items():
                    found.setdefault(form, set()).update(files)
            vendored = {form for form, files in found.items() if any(f.startswith("third_party/") for f in files)}
            tripped += bool(found)
            tripped_vendored += bool(vendored)
            per_form.update(found.keys())
            per_form_vendored.update(vendored)
            for form, files in found.items():
                per_file.setdefault(form, Counter()).update(files)
        count = len(values)
        print(f"\n{kind}: {count} random values")
        print(f"  values with any false alarm: {tripped} ({100 * tripped / count:.1f}%), in third_party/: {tripped_vendored} ({100 * tripped_vendored / count:.1f}%)")
        for form, n in sorted(per_form.items(), key=lambda item: (-item[1], item[0])):
            print(f"    {form}: {n} ({100 * n / count:.1f}%), in third_party/: {per_form_vendored[form]}")
            for name, times in per_file[form].most_common(4):
                print(f"        {times} in {name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

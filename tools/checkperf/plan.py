#!/usr/bin/env python3
"""What `make check` runs: every command of every target it reaches, read from make itself.

    plan.py commands [--ref REF] [GOAL ...]   every (target, command) pair, sorted (default goal: check)
    plan.py targets  [--ref REF] [GOAL ...]   the targets with a command, one per line
    plan.py diff BASE [GOAL ...]              BASE's pairs against the working tree's: what was lost, what is new
    plan.py same BASE [GOAL ...]              as diff, and exit 1 unless both sets are identical
    plan.py verify                            the phases of mk/checkperf.mk hold every target of check (make check-plan)

How: `make -n -B -i -d GOAL MAKE=:` in the tree. -B makes every target out of date, so every
command of every target that GOAL reaches is printed, files made by pattern rules included,
and -d says which target each command belongs to. MAKE=: keeps the recursive makes of
make-selftest from running (their lines still run, as `:`, so the files they redirect into are
emptied; mk/checkperf.mk runs make-selftest and inventory-planted after check-plan), and -i keeps a line of theirs that make runs even under -n (it
names $(MAKE)) from stopping the targets that wait for it. Nothing is built or tested. A make that drops a circular
dependency fails this tool: a dropped edge would change the order of the run.

With --ref (and for BASE), the Makefile and mk/ of that commit are laid in a scratch
directory beside links to everything else of the working tree, and make runs there. Paths
of either directory are written as <repo> in the output, so that the two compare.

The order of the commands is not compared: `make check` may run them in another order, and
in parallel. What is compared is the set of commands, each with the target it belongs to.
Comment lines (`@# ...`) are left out: they run nothing. A command split over lines with a
backslash is compared joined, as the shell reads it.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BANNER = re.compile(
    r"^(GNU Make|Built for|This program built|Copyright|This is free|There is NO|PARTICULAR PURPOSE|Reading makefiles|"
    r"Reading makefile|Updating makefiles|Updating goal targets|Considering target file|Live child|Putting child|Reaping (winning|losing) child|"
    r"Removing child|Got a SIGCHLD|Successfully remade|make(\[\d+\])?: )"
)
REMAKE = re.compile(r"^\s*Must remake target [`'](.*)'\.$")


def tree_at(ref: str, scratch: Path) -> Path:
    """A directory that is the working tree, except Makefile and mk/, which are those of `ref`."""
    tree = scratch / "tree"
    tree.mkdir(parents=True)
    archive = subprocess.run(["git", "-C", str(ROOT), "archive", ref, "Makefile", "mk"], capture_output=True, check=True)
    subprocess.run(["tar", "-x", "-C", str(tree)], input=archive.stdout, check=True)
    for entry in ROOT.iterdir():
        if entry.name in ("Makefile", "mk", ".git"):
            continue
        (tree / entry.name).symlink_to(entry)
    return tree


class PlanError(Exception):
    """make cannot give the plan: a dropped circular dependency, or a target with no rule."""


def make_env() -> dict[str, str]:
    """The environment of an inner make: none of the job server or flags of a make that runs us."""
    # make exports the variables set on its command line, so `make check-wide CHECK_SERIAL=1`
    # would hand CHECK_SERIAL to the dry runs and make the phased plan the serial one.
    dropped = ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES", "CHECK_SERIAL", "CHECK_J", "CHECKPERF_LOG")
    env = {k: v for k, v in os.environ.items() if k not in dropped}
    env.update(CHECKPERF_DRY="1", PYTHONDONTWRITEBYTECODE="1")
    return env


def dry_run(tree: Path, goals: list[str], extra: tuple[str, ...] = ()) -> list[tuple[str, str]]:
    run = subprocess.run(
        ["make", "-n", "-B", "-i", "-d", "MAKE=:", *extra, *goals], cwd=tree, capture_output=True, text=True, env=make_env(),
        check=False,
    )
    circular = [line for line in run.stderr.splitlines() if "Circular" in line]
    if circular:
        raise PlanError("make dropped a circular dependency, so the order is not what the Makefile says: " + "; ".join(circular))
    unknown = [line for line in run.stderr.splitlines() if "No rule to make target" in line]
    if unknown:
        raise PlanError("; ".join(unknown))
    pairs: list[tuple[str, str]] = []
    target = "(no target)"
    command: list[str] = []

    def flush() -> None:
        if command:
            # A line split with a backslash is one shell line: make keeps the split in a rule
            # and joins it in a `define`. Compare the joined form.
            text = re.sub(r"[ \t]*\\\n[ \t]*", " ", "\n".join(command))
            for path in sorted({str(tree.resolve()), str(tree), str(ROOT.resolve()), str(ROOT)}, key=len, reverse=True):
                text = text.replace(path, "<repo>")
            if not text.startswith("#"):
                pairs.append((target, text))
            command.clear()

    for line in run.stdout.splitlines():
        found = REMAKE.match(line)
        if found:
            flush()
            target = found.group(1)
            continue
        if line.startswith("\t") and command:
            command.append(line)  # the continuation of a command split over lines
            continue
        flush()
        if line.startswith((" ", "\t")) or not line or BANNER.match(line):
            continue  # make's own debug output
        command.append(line)
    flush()
    return sorted(set(pairs))


def pairs_of(ref: str | None, goals: list[str]) -> list[tuple[str, str]]:
    if ref is None:
        return dry_run(ROOT, goals)
    scratch = Path(tempfile.mkdtemp(prefix="checkperf-"))
    try:
        return dry_run(tree_at(ref, scratch), goals)
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


def variable(name: str, tree: Path = ROOT) -> list[str]:
    """The words of a make variable of the tree's Makefile, read from make itself."""
    with tempfile.TemporaryDirectory(prefix="checkperf-") as scratch:
        probe = Path(scratch) / "print.mk"
        probe.write_text(f"include Makefile\n__checkperf_print:\n\t@echo $({name})\n")
        run = subprocess.run(["make", "-s", "-f", str(probe), "__checkperf_print"], cwd=tree, capture_output=True, text=True,
                             env=make_env(), check=True)  # fmt: skip
    return run.stdout.split()


# A target whose commands run one of these builds or reads a build directory of tests/esphome.
ESPHOME_RE = re.compile(
    r"(esphome\.sh|run_host\.sh|layout_proof\.sh|maps_proof\.sh|observer_builds\.sh|panel_link\.sh|validate\.sh|tls_proof\.sh|"
    r"secrets_proof\.py|build_host\.sh|run_emu\.py|size_gate\.py|camera/build\.sh)(?!:)\b"
)


def verify(tree: Path = ROOT) -> list[str]:
    """What is wrong with the phases of `make check` (mk/checkperf.mk), or nothing."""
    problems: list[str] = []
    try:
        phased = dry_run(tree, ["check"])
        serial = dry_run(tree, ["check"], ("CHECK_SERIAL=1",))
    except PlanError as error:
        return [str(error)]
    # check-wide is the end of the wide phase: its one command says so.
    phased = [(t, c) for t, c in phased if t != "check-wide"]
    if set(phased) != set(serial):
        problems.append(
            f"make check runs {len(set(phased) ^ set(serial))} commands that CHECK_SERIAL=1 does not, or the other way: "
            "an order-only prerequisite of mk/checkperf.mk pulls in work"
        )
    work = {t for t, _ in phased}
    wide = {t for t, _ in dry_run(tree, ["check-wide"])}
    quiet = variable("CHECK_QUIET", tree)
    lane = set(variable("CHECK_ESPHOME", tree)) | set(variable("CHECK_ESPHOME_READERS", tree))
    for target in sorted(work - wide - set(quiet)):
        if all(c.startswith("echo ") for t, c in phased if t == target):
            continue  # an aggregate that waits for quiet targets and only says so
        problems.append(f"{target}: make check runs it, and it is in no phase. Add it to CHECK_WIDE, or to CHECK_QUIET if time judges it")
    for target in quiet:
        if target not in work:
            problems.append(f"{target}: in CHECK_QUIET, but make check does not run it")
        if target in wide:
            problems.append(f"{target}: in CHECK_QUIET, and the wide phase reaches it, so it would not run on a quiet machine")
    for target, command in phased:
        if target in wide and target not in lane and ESPHOME_RE.search(command):
            problems.append(f"{target}: runs or reads an ESPHome build in the wide phase, outside CHECK_ESPHOME: {command[:100]}")
    return problems


def show(pairs: list[tuple[str, str]]) -> str:
    return "\n".join(f"{t}\t{c.replace(chr(10), ' ')}" for t, c in pairs)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("mode", choices=["commands", "targets", "diff", "same", "verify"])
    ap.add_argument("args", nargs="*")
    ap.add_argument("--ref", help="the commit whose Makefile and mk/ to read (commands, targets)")
    a = ap.parse_args(argv)
    if a.mode == "verify":
        problems = verify()
        for line in problems:
            print(f"check-plan: {line}", file=sys.stderr)
        if not problems:
            print(f"check-plan: every target of make check is in one phase; {len(variable('CHECK_QUIET'))} run quiet, one at a time")
        return 1 if problems else 0
    if a.mode in ("commands", "targets"):
        pairs = pairs_of(a.ref, a.args or ["check"])
        if a.mode == "commands":
            print(show(pairs))
        else:
            print("\n".join(sorted({t for t, _ in pairs})))
        return 0
    if not a.args:
        ap.error(f"{a.mode} needs the base commit")
    base, goals = a.args[0], a.args[1:] or ["check"]
    old, new = set(pairs_of(base, goals)), set(pairs_of(None, goals))
    lost, added = sorted(old - new), sorted(new - old)
    for t, c in lost:
        print(f"only in {base}\t{t}\t{c.replace(chr(10), ' ')}")
    for t, c in added:
        print(f"only now\t{t}\t{c.replace(chr(10), ' ')}")
    targets_old, targets_new = {t for t, _ in old}, {t for t, _ in new}
    print(
        f"plan: {' '.join(goals)}: {len(old)} commands in {len(targets_old)} targets at {base}, {len(new)} in "
        f"{len(targets_new)} now; {len(lost)} only at {base}, {len(added)} only now"
    )
    return 1 if a.mode == "same" and (lost or added) else 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except PlanError as error:
        sys.exit(f"plan: {error}")
    except BrokenPipeError:
        sys.exit(0)

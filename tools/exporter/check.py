#!/usr/bin/env python3
"""Self-check for the vector exporter and the scrubber.

    python3 -B tools/exporter/check.py

It fails unless all of these hold:
    1. the reference tree is clean and at tag esphome-port-oracle-1;
    2. the unit tests of the scrubber and of the export pass, the canary tests included;
    3. a fresh export into a temporary directory is byte for byte what is in tests/vectors/
       (so the committed vectors can be rebuilt from the tagged tree and the id ledger);
    4. every family of that export, and of tests/vectors/, has at least one vector, as many as its
       header and the manifest say, and no family is missing;
    5. docs/design/test-triage.md and docs/design/vector-format.md are current;
    6. tools/fixture_check.py passes: every code field in every fixture holds a fixture value;
    7. tools/leak_check.sh --all passes;
    8. no file in the reference tree was created, changed or removed by any of the above.

The export runs the reference tests, so the whole check takes about three minutes.
"""
from __future__ import annotations

import oracle

oracle.ensure_interpreter()

import filecmp  # noqa: E402
import json  # noqa: E402
import os  # noqa: E402
import shutil  # noqa: E402
import subprocess  # noqa: E402
import sys  # noqa: E402
import tempfile  # noqa: E402
from pathlib import Path  # noqa: E402


def run(label: str, cmd: list[str], cwd: Path, env: dict | None = None) -> bool:
    done = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, check=False)
    tail = (done.stdout + done.stderr).strip().splitlines()[-6:]
    print(f"[{'ok' if done.returncode == 0 else 'FAIL'}] {label}")
    if done.returncode:
        print("\n".join("      " + line for line in tail))
    return done.returncode == 0


def family_errors(directory: Path) -> list[str]:
    """What is wrong with the families in a directory of vectors. An empty list when nothing is.

    A family file that holds a header and no vector would let a C++ test read it, compare nothing
    and pass. So would a family that is not there at all, if the test skips a missing file.
    """
    import families  # noqa: PLC0415 - loads the reference, which --help and the guard do not need

    errors = []
    try:
        rows = [json.loads(line) for line in (directory / "MANIFEST.jsonl").read_text().splitlines()]
    except (OSError, ValueError):
        return ["MANIFEST.jsonl is missing or unreadable"]
    listed = {row["fn"]: row for row in rows[1:]}
    if rows[0].get("families") != len(families.FAMILIES) or rows[0].get("count") != sum(row.get("count", 0) for row in rows[1:]):
        errors.append("the manifest header does not add up")
    for name in families.FAMILIES:
        path = directory / f"{name}.jsonl"
        if name not in listed:
            errors.append(f"{name} is not in the manifest")
        if not path.is_file():
            errors.append(f"{name}.jsonl is missing")
            continue
        lines = path.read_text().splitlines()
        vectors = len(lines) - 1
        if vectors < 1:
            errors.append(f"{name} has no vector")
        declared = json.loads(lines[0]).get("count") if lines else None
        if declared != vectors or (name in listed and listed[name].get("count") != vectors):
            errors.append(f"{name}: the count in the header or the manifest is not the {vectors} vectors in the file")
    return errors


def families_ok(label: str, directory: Path) -> bool:
    errors = family_errors(directory)
    print(f"[{'ok' if not errors else 'FAIL'}] every family has vectors: {label}")
    for line in errors[:10]:
        print("      " + line)
    return not errors


def main() -> int:
    try:
        commit = oracle.guard()
    except oracle.OracleError as err:
        print(f"[FAIL] reference tree: {err}")
        return 1
    print(f"[ok] reference tree is clean at {oracle.TAG} ({commit[:12]})")
    before = oracle.fingerprint()
    work = Path(tempfile.mkdtemp(prefix="visonic-check-"))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTEST_DISABLE_PLUGIN_AUTOLOAD="1")
    env.pop("PL31_CAPTURE", None)
    py = [sys.executable, "-B"]
    ok = True
    try:
        ok &= run("scrubber and export unit tests", [*py, "-m", "pytest", "-p", "no:cacheprovider", "-c", os.devnull, f"--rootdir={oracle.HERE}", "-q",
                                                     str(oracle.HERE / "test_scrub.py"), str(oracle.HERE / "test_export.py")], work, env)
        fresh = work / "vectors"
        exported = run("export from the tagged tree", [*py, str(oracle.HERE / "export.py"), "--out", str(fresh)], work, env)
        ok &= exported
        ok &= families_ok("tests/vectors", oracle.VECTORS)
        if exported:
            ok &= families_ok("the fresh export", fresh)
            ours = sorted(p.name for p in oracle.VECTORS.glob("*") if p.is_file())
            theirs = sorted(p.name for p in fresh.glob("*") if p.is_file())
            differ = [n for n in ours if n in theirs and not filecmp.cmp(oracle.VECTORS / n, fresh / n, shallow=False)]
            same = ours == theirs and not differ
            print(f"[{'ok' if same else 'FAIL'}] tests/vectors matches a fresh export ({len(ours)} files)")
            if not same:
                print(f"      only committed: {sorted(set(ours) - set(theirs))}; only fresh: {sorted(set(theirs) - set(ours))}; differ: {differ}")
            ok &= same
        ok &= run("docs/design/test-triage.md is current", [*py, str(oracle.HERE / "triage.py"), "--check"], work, env)
        ok &= run("docs/design/vector-format.md is current", [*py, str(oracle.HERE / "formatdoc.py"), "--check"], work, env)
        ok &= run("fixture check over the repository", [*py, str(oracle.REPO / "tools" / "fixture_check.py")], oracle.REPO, env)
        ok &= run("leak check over the repository", ["bash", str(oracle.REPO / "tools" / "leak_check.sh"), "--all"], oracle.REPO, env)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    untouched = oracle.fingerprint() == before
    try:
        untouched = untouched and oracle.guard() == commit
    except oracle.OracleError:
        untouched = False
    print(f"[{'ok' if untouched else 'FAIL'}] the reference tree was not touched")
    ok &= untouched
    print("check: PASSED" if ok else "check: FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

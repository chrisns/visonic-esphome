#!/usr/bin/env python3
"""Export the golden vectors from the Python reference at tag esphome-port-oracle-1.

    python3 -B tools/exporter/export.py [--out DIR]

Steps:
    1. Refuse to run unless the reference tree is clean and at the tag.
    2. Run the reference tests with recorder.py loaded. It notes the inputs of the pure functions.
    3. Scrub every recorded input (families.py gates, scrub.py rules). Drop what no rule passes.
    4. Add the designed inputs (designed.py).
    5. Ask the reference for the output of every input that is left.
    6. Read every byte of every vector again (the proof), then scan for denylist values.
    7. Write one JSON Lines file per function family, a manifest and the scrub report.

The default output is tests/vectors/. check.py exports into a temporary directory and compares.

Vector ids are stable. ids.jsonl, beside this file, is the ledger: one line per vector that ever
existed, with the family, the number and a digest of the vector's inputs. A vector whose inputs are
in the ledger keeps its number. A vector with new inputs takes the next free number of its family.
A number whose vector is gone is retired: it stays in the ledger and is never given out again.
Only a run that writes tests/vectors/ adds lines to the ledger. Any other run uses it read-only,
so a vector the ledger does not know shows up in check.py as a difference.

Step 7 is all or nothing (publish.py): after a failure the output directory is as it was.
"""
from __future__ import annotations

import oracle

oracle.ensure_interpreter()

import argparse  # noqa: E402
import hashlib  # noqa: E402
import logging  # noqa: E402
import json  # noqa: E402
import os  # noqa: E402
import shutil  # noqa: E402
import subprocess  # noqa: E402
import sys  # noqa: E402
import tempfile  # noqa: E402
from collections import Counter  # noqa: E402
from pathlib import Path  # noqa: E402

import designed  # noqa: E402
import families  # noqa: E402
import fixture  # noqa: E402
import publish  # noqa: E402
import scrub  # noqa: E402

logging.disable(logging.CRITICAL)  # the reference logs what it drops: not wanted on a terminal

HARVEST = ("tests/pl31", "tests/panel_config")
HARD = {"synthetic-without-fixture-code", "media-signature", "cloud-id"}
DERIVED = "outputs of the reference Python tree at the oracle tag"
FAKE_IDS = {fixture.PANEL_ID, fixture.PANEL_ID.lower(), "", None}
MODULE_ORDER = ("codec", "dc09", "arb", "sess", "frm", "film", "ka", "smap", "eng")
LEDGER = oracle.HERE / "ids.jsonl"
META_KEYS = ("id", "fn", "src", "synthetic")


class ExportError(RuntimeError):
    pass


# ---- step 2: harvest --------------------------------------------------------------------------


def harvest(workdir: Path) -> tuple[list[dict], dict]:
    """Run the reference tests with the recorder. Returns the recorded lines and the test outcomes."""
    procs = []
    for n, target in enumerate(HARVEST):
        out = workdir / f"recorded-{n}.jsonl"
        env = dict(os.environ, PYTHONPATH=str(oracle.HERE), PYTHONDONTWRITEBYTECODE="1", PYTEST_DISABLE_PLUGIN_AUTOLOAD="1",
                   VISONIC_RECORD_OUT=str(out))
        env.pop("PL31_CAPTURE", None)
        cmd = [sys.executable, "-B", "-m", "pytest", "-p", "no:cacheprovider", "-p", "pytest_asyncio.plugin", "-p", "recorder",
               "-o", "asyncio_mode=auto", f"--rootdir={oracle.TREE}", "-c", os.devnull, "-q", str(oracle.TREE / target)]
        log = open(workdir / f"pytest-{n}.log", "w")  # noqa: SIM115
        procs.append((subprocess.Popen(cmd, cwd=workdir, env=env, stdout=log, stderr=subprocess.STDOUT), out, log))
    lines: list[dict] = []
    outcomes: dict[str, dict[str, int]] = {}
    for proc, out, log in procs:
        code = proc.wait()
        log.close()
        if code != 0:
            raise ExportError(f"the reference tests did not pass under the recorder (pytest exit {code}, log in {workdir})")
        for text in out.read_text().splitlines():
            row = json.loads(text)
            if "outcomes" in row:
                outcomes.update(row["outcomes"])
            else:
                lines.append(row)
    baseline = json.loads((oracle.HERE / "baseline.json").read_text())
    if outcomes != baseline:
        raise ExportError("test outcomes under the recorder differ from the plain run in baseline.json")
    return lines, outcomes


# ---- step 6: the proof ------------------------------------------------------------------------


def _hex_parts(value) -> list[bytes]:
    """The byte strings in one value: each list item, and the items joined (chunks of one stream)."""
    if not isinstance(value, str) or len(value) < 8:
        return []
    out = []
    for part in value.split(","):
        if part and len(part) % 2 == 0:
            try:
                out.append(bytes.fromhex(part))
            except ValueError:
                pass
    if len(out) > 1:
        out.append(b"".join(out))
    return [data for data in out if len(data) >= 4]


def proof_rule(scrubber: scrub.Scrubber, vector: dict, synthetic: bool) -> str:
    """'' when every byte string in the vector passes, else the rule that fails."""
    codec = scrubber.codec
    worst = ""
    for value in vector.values():
        for data in _hex_parts(value):
            if fixture.JPEG_MAGIC in data or fixture.RIFF_MAGIC in data:
                return "media-signature"
            start = data.find(b"\x0d")
            while start >= 0:
                found = scrub.carve(data, start)
                if found is not None and not scrubber._structure(found):
                    verdict = scrubber._uart(found, synthetic)
                    if verdict.action != scrub.KEEP:
                        if verdict.rule in HARD or not synthetic:
                            return verdict.rule
                        worst = worst or verdict.rule
                start = data.find(b"\x0d", start + 1)
            start = data.find(b"\x0a")
            while start >= 0:
                head = data[start + 5 : start + 9]
                if len(head) == 4 and all(c in b"0123456789ABCDEFabcdef" for c in head):
                    total = codec.PL31_HEADER_LEN + 1 + int(head, 16)
                    try:
                        frame = codec.parse_frame(data[start : start + total])
                    except codec.Pl31Error:
                        frame = None
                    if frame is not None and frame.panel_id != fixture.PANEL_ID:
                        if not synthetic:
                            return "cloud-id-not-the-fixture"
                        if frame.panel_id not in FAKE_IDS:
                            return "cloud-id"
                start = data.find(b"\x0a", start + 1)
    return ""


# ---- steps 3 to 5 -----------------------------------------------------------------------------


def canonical(inputs: dict) -> str:
    return json.dumps(inputs, sort_keys=True)


_KEY_LETTERS = str.maketrans("0123456789abcdef", "ghijklmnopqrstuv")


def input_key(inputs: dict) -> str:
    """What the ledger knows a vector by: a digest of its inputs. Outputs and flags are not part of it.

    48 bits, written in sixteen letters that are not hex digits. Ten thousand random hex strings in
    a tracked file would give the leak guard's hex forms that many chances to match by accident.
    """
    return hashlib.sha256(canonical(inputs).encode("ascii")).hexdigest()[:12].translate(_KEY_LETTERS)


class Ledger:
    """The numbers that vectors were given, per family. Numbers are never reused."""

    HEAD = {"schema": 1, "kind": "vector-ids", "note": "one line per vector that ever existed: family, number, and a digest of its inputs "
            "in the letters g to v. Written by tools/exporter/export.py. Never edit, never delete a line"}

    def __init__(self, text: str = "") -> None:
        self.numbers: dict[str, dict[str, int]] = {}
        self.added = 0
        for line in text.splitlines()[1:]:
            row = json.loads(line)
            known = self.numbers.setdefault(row["fn"], {})
            if row["key"] in known or row["n"] in known.values():
                raise ExportError(f"the id ledger names a vector of {row['fn']} twice")
            known[row["key"]] = row["n"]

    @classmethod
    def load(cls, path: Path = LEDGER) -> "Ledger":
        if not path.is_file():
            raise ExportError(f"the id ledger {path.name} is missing: vector ids could not be kept stable")
        return cls(path.read_text(encoding="ascii"))

    def number(self, family: str, key: str) -> int:
        known = self.numbers.setdefault(family, {})
        if key not in known:
            known[key] = max(known.values(), default=0) + 1
            self.added += 1
        return known[key]

    def text(self) -> str:
        lines = [json.dumps(self.HEAD)]
        for family in families.FAMILIES:
            for key, n in sorted(self.numbers.get(family, {}).items(), key=lambda item: item[1]):
                lines.append(json.dumps({"fn": family, "n": n, "key": key}))
        return "\n".join(lines) + "\n"

    @classmethod
    def from_vectors(cls, directory: Path) -> "Ledger":
        """Rebuild the ledger from vector files. Retired numbers are not in them and are lost."""
        ledger = cls()
        for family in families.FAMILIES:
            known = ledger.numbers.setdefault(family, {})
            for line in (directory / f"{family}.jsonl").read_text(encoding="ascii").splitlines()[1:]:
                row = json.loads(line)
                inputs = {k: v for k, v in row.items() if k not in META_KEYS and not k.startswith("x_")}
                known[input_key(inputs)] = int(row["id"].rsplit("-", 1)[1])
            if len(set(known.values())) != len(known):
                raise ExportError(f"{family}: two vectors share a number")
        return ledger


def build_vectors(recorded: list[dict]) -> tuple[dict[str, list[dict]], Counter, Counter]:
    """Returns vectors per family, the per-rule count for recorded inputs, and the frame tally."""
    report = scrub.Report()
    scrubber = scrub.Scrubber(report)
    counts: Counter = Counter()  # (family, outcome, rule) for distinct recorded inputs
    tally: dict[str, tuple[str, str, str]] = {}  # distinct recorded frame -> (label, action, rule)

    real_frame = families._frame

    def counting_frame(sc, hexed):
        if hexed not in tally:
            verdict = sc.uart(bytes.fromhex(hexed), "vector", count=False)
            tally[hexed] = (verdict.label, verdict.action, verdict.rule)
        return real_frame(sc, hexed)

    families._frame = counting_frame
    kept: dict[str, dict[str, dict]] = {name: {} for name in families.FAMILIES}
    seen: dict[str, set] = {name: set() for name in families.FAMILIES}
    try:
        for row in recorded:
            fam = families.FAMILIES[row["fn"]]
            if "bad" in row:
                counts[(fam.name, "dropped", "not-representable")] += 1  # calls, not distinct inputs: nothing to compare
                continue
            key = canonical(row["in"])
            if key in seen[fam.name]:
                continue
            seen[fam.name].add(key)
            inputs = row["in"]
            if not fam.recorded:
                raise ExportError(f"{fam.name} is generator-only but was recorded")
            rule = "allowed"
            if fam.gate is not None:
                try:
                    clean = fam.gate(scrubber, dict(inputs))
                except families.Drop as drop:
                    counts[(fam.name, "dropped", drop.rule)] += 1
                    continue
                if any(clean.get(k) != v for k, v in inputs.items() if k in clean):
                    rule = "rewritten"
                inputs = clean
            counts[(fam.name, "kept", rule)] += 1
            kept[fam.name][canonical(inputs)] = {"src": "tests", "in": inputs, "rule": rule}
    finally:
        families._frame = real_frame

    for name, items in designed.build().items():
        for inputs in items:
            kept[name].setdefault(canonical(inputs), {"src": "designed", "in": inputs})

    out: dict[str, list[dict]] = {}
    for name, fam in families.FAMILIES.items():
        vectors = []
        for key in sorted(kept[name]):
            entry = kept[name][key]
            result = fam.replay(dict(entry["in"]))
            clash = set(entry["in"]) & set(result)
            if clash or any(not k.startswith("x_") for k in result):
                raise ExportError(f"{name}: output keys must start with x_")
            if any(k in META_KEYS or k.startswith("x_") for k in entry["in"]):
                raise ExportError(f"{name}: an input key has a reserved name")
            vector = {**entry["in"], **result}
            rule = proof_rule(scrubber, vector, synthetic=False)
            synthetic = False
            if rule:
                if entry["src"] == "tests":
                    # the inputs passed their gate but the reference's output holds a frame the rules do not pass
                    counts[(name, "kept", entry["rule"])] -= 1
                    counts[(name, "dropped", "output:" + rule)] += 1
                    continue
                synthetic = True
                hard = proof_rule(scrubber, vector, synthetic=True)
                if hard:
                    raise ExportError(f"{name}: a designed vector fails the proof ({hard})")
            vectors.append({"src": entry["src"], "synthetic": synthetic, "vector": vector, "key": input_key(entry["in"])})
        out[name] = vectors
    frame_counts: Counter = Counter()
    for label_, action, rule in tally.values():
        frame_counts[(label_, action, rule)] += 1
    return out, counts, frame_counts


def audit_literals() -> Counter:
    """Count the hex literals in the reference test sources by the rule their class would meet.

    The same count as capture inventory G section 1f, made by a rule so it can be
    repeated: a literal of at least 3 bytes is taken as a frame or a frame body when its first byte
    (after an optional 0d) is a class the scrubber names. Only the class bytes are looked at.
    """
    import ast  # noqa: PLC0415
    import re  # noqa: PLC0415

    named = scrub.PLAIN_CLASSES | scrub.MEMORY_CLASSES | scrub.PROXY_CLASSES | {0x09, 0x24, 0x3E, 0xA1, 0xAB, 0xAD, 0xB0, 0xF4}
    out: Counter = Counter()
    hexy = re.compile(r"\s*(?:[0-9a-fA-F]{2}\s*){3,}")
    for path in sorted((oracle.TREE / "tests").rglob("*.py")):
        for node in ast.walk(ast.parse(path.read_text())):
            if not (isinstance(node, ast.Constant) and isinstance(node.value, str) and hexy.fullmatch(node.value)):
                continue
            data = bytes.fromhex(node.value)
            body = data[1:] if data[0] == 0x0D and len(data) > 3 else data
            cls, sub, third = body[0], body[1], body[2] if len(body) > 2 else 0
            if cls not in named:
                rule = "not a panel frame"
            elif cls == 0x3F:
                rule = "drop 3f"
            elif cls in scrub.MEMORY_CLASSES:
                rule = "drop 3d, 3b, 33"
            elif cls in scrub.PROXY_CLASSES:
                rule = "drop proxy class"
            elif cls == 0xF4:
                rule = "drop f4 03, f4 05" if sub in scrub.F4_IMAGE else "allowed" if sub in scrub.F4_CONTROL else "drop f4 other"
            elif cls == 0xB0:
                if sub in (0x00, 0x04):
                    rule = "drop b0 write"
                elif sub in (0x02, 0x03) and third in (scrub.B0_SETTINGS, scrub.B0_TABLE):
                    rule = f"review b0 cmd {third:02x} reply"
                else:
                    rule = "allowed" if sub in (0x01, 0x02, 0x03) else "drop b0 other type"
            elif cls == 0x3E:
                rule = "review 3e"
            elif cls in (0xA1, 0x24) or (cls == 0xAB and sub == 0x0A):
                rule = "rewrite a1, 24, ab 0a"
            elif cls in (0xAB, 0xAD):
                rule = "allowed" if sub in scrub.SUBTYPE_ALLOWED[cls] else "drop ab or ad sub-type"
            else:
                rule = "allowed"
            out[rule] += 1
    return out


# ---- step 7 -----------------------------------------------------------------------------------


def _check_flat(obj: dict, where: str) -> None:
    for key, value in obj.items():
        if isinstance(value, bool) or isinstance(value, int):
            continue
        if not isinstance(value, str):
            raise ExportError(f"{where}: {key} is not a string, integer or boolean")
        if any(ord(ch) > 126 or (ord(ch) < 32 and ch not in "\t\n\r") for ch in value):
            raise ExportError(f"{where}: {key} holds a character outside printable ASCII")


def render(vectors: dict[str, list[dict]], counts: Counter, frame_counts: Counter, commit: str, literals: Counter | None = None,
           ledger: Ledger | None = None) -> dict[str, str]:
    """File name -> content for everything that goes into the output directory.

    A family with no vector is an error: a file with a header and nothing under it would let a
    C++ test pass without testing anything.
    """
    ledger = Ledger() if ledger is None else ledger
    files: dict[str, str] = {}
    manifest = []
    per_module: Counter = Counter()
    order = sorted(families.FAMILIES.values(), key=lambda f: (MODULE_ORDER.index(f.module), f.order))
    for fam in order:
        per_module[fam.module] += 1
        number = per_module[fam.module]
        rows = vectors[fam.name]
        if not rows:
            raise ExportError(f"{fam.name} has no vectors")
        lines = [json.dumps({"schema": 1, "kind": "vectors", "oracle_tag": oracle.TAG, "oracle_commit": commit, "fn": fam.name,
                             "reflects": fam.reflects, "count": len(rows), "derived_from": DERIVED})]
        # Lines go in the order of their numbers. A vector the ledger has not seen is numbered here,
        # in the order of its inputs, after every number the family has ever used.
        numbered = [(ledger.number(fam.name, row["key"]), row) for row in rows]
        numbered.sort(key=lambda pair: pair[0])
        for n, row in numbered:
            line = {"id": f"{fam.module}-{number:02d}-{n:04d}", "fn": fam.name, "src": row["src"]}
            if row["synthetic"]:
                line["synthetic"] = True
            line.update(row["vector"])
            _check_flat(line, fam.name)
            lines.append(json.dumps(line))
        files[f"{fam.name}.jsonl"] = "\n".join(lines) + "\n"
        manifest.append({"fn": fam.name, "file": f"{fam.name}.jsonl", "ids": f"{fam.module}-{number:02d}", "count": len(rows),
                         "from_tests": sum(r["src"] == "tests" for r in rows), "designed": sum(r["src"] == "designed" for r in rows),
                         "synthetic": sum(r["synthetic"] for r in rows), "reflects": fam.reflects})
    head = {"schema": 1, "kind": "manifest", "oracle_tag": oracle.TAG, "oracle_commit": commit, "families": len(manifest),
            "count": sum(m["count"] for m in manifest)}
    files["MANIFEST.jsonl"] = "\n".join(json.dumps(x) for x in [head, *manifest]) + "\n"
    report = [{"schema": 1, "kind": "scrub-report", "oracle_tag": oracle.TAG, "unit": "distinct inputs recorded from the reference tests"}]
    for (name, outcome, rule), n in sorted(counts.items()):
        if n:
            report.append({"what": "input", "fn": name, "outcome": outcome, "rule": rule, "count": n})
    for (label_, action, rule), n in sorted(frame_counts.items()):
        report.append({"what": "frame", "class": label_, "outcome": action, "rule": rule, "count": n})
    for rule, n in sorted((literals or Counter()).items()):
        report.append({"what": "literal", "rule": rule, "count": n})
    files["SCRUB-REPORT.jsonl"] = "\n".join(json.dumps(x) for x in report) + "\n"
    return files


def export(out_dir: Path, keep_work: bool = False, designed_only: bool = False) -> dict:
    commit = oracle.guard()
    before = oracle.fingerprint()
    keeps_ledger = out_dir.resolve() == oracle.VECTORS.resolve()
    ledger = Ledger.load()
    workdir = Path(tempfile.mkdtemp(prefix="visonic-export-"))
    try:
        recorded, outcomes = ([], {}) if designed_only else harvest(workdir)
        vectors, counts, frame_counts = build_vectors(recorded)
        files = render(vectors, counts, frame_counts, commit, audit_literals(), ledger)
        rules = scrub.denylist_patterns()
        for name, content in files.items():
            scrub.scan(content.encode("ascii"), rules, name)
            scrub.scan(name.encode("ascii"), rules, "a file name")
        if oracle.fingerprint() != before or oracle.guard() != commit:
            raise ExportError("the reference tree changed during the export")
        # Nothing is on disk yet. From here the output directory changes as a whole or not at all.
        publish.replace_files(out_dir, files)
        if keeps_ledger and ledger.added:
            publish.replace_files(LEDGER.parent, {LEDGER.name: ledger.text()}, owned=(LEDGER.name,))
    finally:
        if not keep_work:
            shutil.rmtree(workdir, ignore_errors=True)
    return {"files": len(files), "vectors": sum(len(v) for v in vectors.values()), "recorded_calls": len(recorded),
            "tests_passed": sum(o["passed"] for o in outcomes.values()), "counts": counts, "frames": frame_counts,
            "new_ids": ledger.added, "ledger_written": keeps_ledger and bool(ledger.added)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out", type=Path, default=oracle.VECTORS)
    parser.add_argument("--keep-work", action="store_true", help="keep the temporary directory with the pytest logs")
    parser.add_argument("--designed-only", action="store_true", help="development aid: skip the reference tests. Never for tests/vectors")
    parser.add_argument("--rebuild-ledger", action="store_true",
                        help="write ids.jsonl again from the vectors in tests/vectors, and do nothing else. Numbers retired earlier are forgotten")
    args = parser.parse_args()
    if args.rebuild_ledger:
        try:
            ledger = Ledger.from_vectors(oracle.VECTORS)
        except (ExportError, OSError) as err:
            print(f"export: FAILED: {err}", file=sys.stderr)
            return 1
        publish.replace_files(LEDGER.parent, {LEDGER.name: ledger.text()}, owned=(LEDGER.name,))
        print(f"export: {LEDGER.name} rebuilt from {sum(len(v) for v in ledger.numbers.values())} vectors")
        return 0
    if args.designed_only and args.out.resolve() == oracle.VECTORS.resolve():
        parser.error("--designed-only must not write to tests/vectors")
    try:
        done = export(args.out, args.keep_work, args.designed_only)
    except (ExportError, oracle.OracleError, scrub.Leak) as err:
        print(f"export: FAILED: {err}", file=sys.stderr)
        return 1
    dropped = sum(n for (_f, outcome, _r), n in done["counts"].items() if outcome == "dropped")
    print(f"export: {done['vectors']} vectors in {done['files'] - 2} families written to {args.out}")
    if done["new_ids"]:
        print(f"export: {done['new_ids']} vectors were new to the id ledger" + ("" if done["ledger_written"] else " (ledger not written: this is not tests/vectors)"))
    print(f"export: {done['tests_passed']} reference tests passed under the recorder, {done['recorded_calls']} calls recorded, "
          f"{dropped} recorded inputs dropped by a rule (see SCRUB-REPORT.jsonl)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

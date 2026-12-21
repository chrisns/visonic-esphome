"""Tests for the export itself: stable vector ids, no empty family, and output that is all or nothing.

Run through check.py, or directly with the reference interpreter:
    python -B -m pytest -p no:cacheprovider tools/exporter/test_export.py

No capture file is opened here. The dry-run test makes its own two logs from invented frames.
"""
from __future__ import annotations

import json
import os
import sys
from collections import Counter
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import check  # noqa: E402
import dryrun  # noqa: E402
import export  # noqa: E402
import families  # noqa: E402
import oracle  # noqa: E402
import publish  # noqa: E402
import scrub  # noqa: E402
import sources  # noqa: E402
import test_scrub  # noqa: E402

COMMIT = "0" * 40


@pytest.fixture(scope="module")
def designed_vectors():
    """Every family's designed vectors, with outputs from the reference. No test of the reference is run."""
    vectors, counts, frame_counts = export.build_vectors([])
    return vectors, counts, frame_counts


def rendered(vectors, ledger=None) -> dict[str, str]:
    return export.render(vectors, Counter(), Counter(), COMMIT, None, ledger)


def ids_of(text: str) -> dict[str, str]:
    """vector id -> the rest of its line, for one vector file."""
    out = {}
    for line in text.splitlines()[1:]:
        row = json.loads(line)
        out[row.pop("id")] = json.dumps(row, sort_keys=True)
    return out


# ---- stable ids -------------------------------------------------------------------------------


def test_a_vector_keeps_its_id_when_others_come_and_go(designed_vectors):
    vectors = {name: list(rows) for name, rows in designed_vectors[0].items()}
    family = "frm_parse_b0"
    ledger = export.Ledger()
    before = ids_of(rendered(vectors, ledger)[f"{family}.jsonl"])
    numbers = sorted(int(i.rsplit("-", 1)[1]) for i in before)
    assert numbers == list(range(1, len(numbers) + 1))  # a new ledger counts from one

    gone = vectors[family].pop(3)  # one vector is removed from the middle
    changed = dict(vectors[family][10])  # and one comes back with other inputs
    changed["vector"] = {**changed["vector"], "frame": changed["vector"]["frame"] + "00"}
    changed["key"] = export.input_key({k: v for k, v in changed["vector"].items() if not k.startswith("x_")})
    old_10 = vectors[family][10]
    vectors[family][10] = changed
    after = ids_of(rendered(vectors, ledger)[f"{family}.jsonl"])

    gone_id = next(i for i, line in before.items() if json.loads(line)["frame"] == gone["vector"]["frame"])
    old_id = next(i for i, line in before.items() if json.loads(line)["frame"] == old_10["vector"]["frame"])
    new_id = next(i for i, line in after.items() if json.loads(line)["frame"] == changed["vector"]["frame"])
    assert gone_id not in after and old_id not in after  # both numbers are retired
    assert int(new_id.rsplit("-", 1)[1]) == len(numbers) + 1  # the changed vector takes the next free number
    assert {i: line for i, line in after.items() if i != new_id} == {i: line for i, line in before.items() if i not in (gone_id, old_id)}

    vectors[family].append(gone)  # the same inputs again: the same vector, so the same id
    assert ids_of(rendered(vectors, ledger)[f"{family}.jsonl"])[gone_id] == before[gone_id]
    fresh = dict(changed, key="never-seen-before")
    vectors[family].append(fresh)
    last = ids_of(rendered(vectors, ledger)[f"{family}.jsonl"])
    assert max(int(i.rsplit("-", 1)[1]) for i in last) == len(numbers) + 2  # never a retired number again


def test_the_ledger_reads_back_what_it_wrote_and_refuses_a_number_given_twice(designed_vectors):
    ledger = export.Ledger()
    rendered(designed_vectors[0], ledger)
    again = export.Ledger(ledger.text())
    assert again.numbers == ledger.numbers and again.added == 0
    rendered(designed_vectors[0], again)
    assert again.added == 0 and again.text() == ledger.text()
    lines = ledger.text().splitlines()
    with pytest.raises(export.ExportError):
        export.Ledger("\n".join([*lines, lines[1]]) + "\n")
    with pytest.raises(export.ExportError):
        export.Ledger.load(Path("/nonexistent/ids.jsonl"))


def test_the_committed_ledger_covers_the_committed_vectors():
    ledger = export.Ledger.load()
    rebuilt = export.Ledger.from_vectors(oracle.VECTORS)
    for family, known in rebuilt.numbers.items():
        have = ledger.numbers.get(family, {})
        assert {key: have.get(key) for key in known} == known, family  # every live vector has its number in the ledger
        assert len(set(have.values())) == len(have)
    assert "0" not in "".join(key for known in ledger.numbers.values() for key in known)  # digests are written without hex digits


# ---- no empty family --------------------------------------------------------------------------


def test_a_family_without_vectors_fails_the_export(designed_vectors):
    vectors = dict(designed_vectors[0])
    assert all(vectors[name] for name in families.FAMILIES)
    vectors["film_crc"] = []
    with pytest.raises(export.ExportError, match="film_crc has no vectors"):
        rendered(vectors)


def test_the_check_refuses_an_export_with_an_empty_missing_or_miscounted_family(designed_vectors, tmp_path):
    files = rendered(designed_vectors[0])
    for name, content in files.items():
        (tmp_path / name).write_text(content)
    assert check.family_errors(tmp_path) == []

    victim = tmp_path / "film_crc.jsonl"
    whole = victim.read_text()
    victim.write_text(whole.splitlines()[0] + "\n")  # a header and nothing under it
    assert any("film_crc" in e and "no vector" in e for e in check.family_errors(tmp_path))
    victim.write_text("\n".join(whole.splitlines()[:-1]) + "\n")  # one line short of its own count
    assert any("film_crc" in e and "count" in e for e in check.family_errors(tmp_path))
    victim.unlink()
    assert any("film_crc" in e and "missing" in e for e in check.family_errors(tmp_path))
    victim.write_text(whole)
    manifest = tmp_path / "MANIFEST.jsonl"
    rows = manifest.read_text().splitlines()
    manifest.write_text("\n".join(r for r in rows if '"fn": "ka_body"' not in r) + "\n")
    assert any("ka_body" in e for e in check.family_errors(tmp_path))


# ---- all or nothing ---------------------------------------------------------------------------


def snapshot(directory: Path) -> dict[str, bytes]:
    return {p.name: p.read_bytes() for p in sorted(directory.iterdir())} if directory.is_dir() else {}


def leftovers(directory: Path) -> list[str]:
    return sorted(p.name for p in directory.parent.iterdir() if p.name.startswith("." + directory.name))


def test_replace_files_puts_the_new_set_in_place(tmp_path):
    out = tmp_path / "vectors"
    out.mkdir()
    (out / "a.jsonl").write_text("old a\n")
    (out / "b.jsonl").write_text("old b\n")
    (out / "notes.txt").write_text("not ours\n")
    publish.replace_files(out, {"a.jsonl": "new a\n", "c.jsonl": "new c\n"})
    assert snapshot(out) == {"a.jsonl": b"new a\n", "c.jsonl": b"new c\n", "notes.txt": b"not ours\n"}
    assert leftovers(out) == []
    publish.replace_files(tmp_path / "fresh", {"x.jsonl": "x\n"})
    assert snapshot(tmp_path / "fresh") == {"x.jsonl": b"x\n"}
    with pytest.raises(ValueError):
        publish.replace_files(out, {"../escape.jsonl": "x"})
    with pytest.raises(ValueError):
        publish.replace_files(out, {"notes.txt": "x"})


@pytest.mark.parametrize("fail_at", range(1, 7))
def test_replace_files_leaves_the_directory_as_it_was_when_a_step_fails(tmp_path, monkeypatch, fail_at):
    """Fail the Nth move for every N. After each failure the old files are all there and nothing else is."""
    out = tmp_path / "vectors"
    out.mkdir()
    for name in ("a.jsonl", "b.jsonl", "c.jsonl"):
        (out / name).write_text(f"old {name}\n")
    (out / "notes.txt").write_text("not ours\n")
    before = snapshot(out)
    real, calls = os.replace, {"n": 0}

    def failing(src, dst):
        calls["n"] += 1
        if calls["n"] == fail_at:
            raise OSError("disk full")
        return real(src, dst)

    monkeypatch.setattr(publish.os, "replace", failing)
    with pytest.raises(OSError):
        publish.replace_files(out, {"a.jsonl": "new a\n", "d.jsonl": "new d\n", "e.jsonl": "new e\n"})
    monkeypatch.setattr(publish.os, "replace", real)
    assert calls["n"] >= fail_at  # the step was reached: three moves out, then three moves in. The undo moves count too
    assert snapshot(out) == before and leftovers(out) == []


def test_replace_files_leaves_nothing_when_a_write_fails(tmp_path, monkeypatch):
    out = tmp_path / "fresh"
    real = Path.write_bytes

    def failing(self, data):
        if self.name == "b.jsonl":
            raise OSError("disk full")
        return real(self, data)

    monkeypatch.setattr(Path, "write_bytes", failing)
    with pytest.raises(OSError):
        publish.replace_files(out, {"a.jsonl": "a\n", "b.jsonl": "b\n"})
    assert not out.exists() and leftovers(out) == []


def test_one_trace_is_written_whole_or_not_at_all(tmp_path, monkeypatch):
    monkeypatch.setattr(oracle, "PRIVATE", tmp_path / "private")
    target = tmp_path / "private" / "scrubbed" / "D2.jsonl"
    sources.write_private(target, {"schema": 1}, [{"t_ms": 0}])
    first = target.read_bytes()

    class Unwritable:
        pass

    with pytest.raises(TypeError):
        sources.write_private(target, {"schema": 1}, [{"t_ms": 0}, {"bad": Unwritable()}])
    assert target.read_bytes() == first and [p.name for p in target.parent.iterdir()] == ["D2.jsonl"]


def test_a_dry_run_that_fails_on_its_second_source_writes_nothing(tmp_path, monkeypatch):
    """Two logs. The second holds a denylist value where no rule removes it, so the proof refuses it.

    Before this was fixed the first trace was already on disk when the second one failed.
    """
    private = tmp_path / "private"
    monkeypatch.setattr(oracle, "PRIVATE", private)
    monkeypatch.setattr(dryrun, "OUT", private / "scrubbed")
    deny = tmp_path / "denylist"
    deny.write_text(f"{test_scrub.CANARY_ID}\n")
    monkeypatch.setenv("VISONIC_DENYLIST", str(deny))
    good = tmp_path / "live-x-run2.log"
    good.write_text(test_scrub.december_log())
    status = test_scrub.pf("a5 00 04" + (bytes.fromhex(test_scrub.CANARY_ID) * 3)[:8].hex() + "43")
    bad = tmp_path / "live-x-run6.log"
    bad.write_text(test_scrub.december_log() + test_scrub.december_line("12:00:03.000", "pl31.arbiter", f"[uplink] RX panel a5: {status.hex(' ')}"))

    earlier = private / "scrubbed"
    earlier.mkdir(parents=True)
    (earlier / "COUNTS.md").write_text("tables of an earlier run\n")
    (earlier / "S1.jsonl").write_text("{}\n")
    before = snapshot(earlier)

    monkeypatch.setattr(sys, "argv", ["dryrun.py", f"december:{good}", f"december:{bad}"])
    with pytest.raises(scrub.Leak):
        dryrun.main()
    assert snapshot(earlier) == before and leftovers(earlier) == []

    monkeypatch.setattr(sys, "argv", ["dryrun.py", f"december:{good}"])
    assert dryrun.main() == 0
    assert sorted(snapshot(earlier)) == ["COUNTS.md", "D2.jsonl", "REPORT.jsonl"]  # the earlier run's S1 is gone too
    assert test_scrub.CANARY_ID.encode() not in b"".join(snapshot(earlier).values()).upper()

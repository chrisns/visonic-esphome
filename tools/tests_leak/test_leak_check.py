"""Tests for tools/leak_check.py. Every value here is invented.

    python3 -B -m unittest discover -s tools/tests_leak

The guard is run as a program against repositories that the tests make in a temporary directory,
so the staged content, the hooks and a linked worktree are the real thing. No git command here
touches this repo: every one runs inside the temporary directory, with the user's and the system's
git configuration switched off (a global hook would otherwise run on the test commits).

LEAK_CHECK_UNDER_TEST can name another copy of leak_check.py, to show which tests an older copy fails.
"""
from __future__ import annotations

import base64
import bz2
import gzip
import io
import lzma
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
GUARD = Path(os.environ.get("LEAK_CHECK_UNDER_TEST") or REPO / "tools" / "leak_check.py").resolve()

# Invented stand-ins: a panel id, a hardware address in two spellings, and a piece of text.
PANEL = "C4D9E7"
ADDRESS = "5a:c3:9e:71:d2:4b"
ADDRESS_BARE = "5ac39e71d24b"
WORDS = "quince-lane-ap"
DENYLIST = f"# invented values\n{PANEL}\n\n{ADDRESS}\n{ADDRESS_BARE}\n{WORDS}\n"
LINE = {PANEL: 2, ADDRESS: 4, ADDRESS_BARE: 5, WORDS: 6}


def encodings(value: str) -> dict[str, bytes]:
    """One value in every form the guard is meant to see. Keys are file-name safe."""
    text = value.encode()
    out = {
        "as-written": text, "upper-case": text.upper(), "lower-case": text.lower(),
        "text-as-hex": text.hex().encode(), "text-as-hex-spaced": text.hex(" ").encode(),
        "text-as-hex-upper": text.upper().hex().upper().encode(),
        "text-as-decimal": ", ".join(str(b) for b in text).encode(),
        "text-in-base64": base64.b64encode(text),
        "text-in-base64-shifted": base64.b64encode(b"k" + text + b"zz"),
        "text-percent": "".join(f"%{b:02X}" for b in text).encode(),
        "text-utf16-le": value.encode("utf-16-le"), "text-utf16-be": value.encode("utf-16-be"),
        "text-utf16-bom": value.encode("utf-16"), "text-utf32": value.encode("utf-32-le"),
        "text-json-escapes": "".join(f"\\u{b:04x}" for b in text).encode(),
        "text-octal-escapes": "".join(f"\\{b:03o}" for b in text).encode(),
        "text-character-references": "".join(f"&#{b};" for b in text).encode(),
    }
    compact = value.replace(":", "")
    if len(compact) % 2 or any(c not in "0123456789abcdefABCDEF" for c in compact):
        return out
    raw = bytes.fromhex(compact)
    back = raw[::-1]
    out.update({
        "pairs-bare": raw.hex().encode(), "pairs-upper": raw.hex().upper().encode(), "pairs-space": raw.hex(" ").encode(),
        "pairs-colon": raw.hex(":").encode(), "pairs-dash": raw.hex("-").encode(), "pairs-comma": ", ".join(f"{b:02x}" for b in raw).encode(),
        "pairs-underscore": raw.hex("_").encode(), "pairs-dot": ".".join(f"{b:02x}" for b in raw).encode(),
        "pairs-semicolon": ";".join(f"{b:02x}" for b in raw).encode(),
        "c-array": ", ".join(f"0x{b:02X}" for b in raw).encode(), "backslash-x": "".join(f"\\x{b:02x}" for b in raw).encode(),
        "backslash-x-doubled": "".join(f"\\\\x{b:02x}" for b in raw).encode(),
        "percent": "".join(f"%{b:02x}" for b in raw).encode(),
        "octal-escapes": "".join(f"\\{b:03o}" for b in raw).encode(),
        "json-escapes": "".join(f"\\u{b:04x}" for b in raw).encode(),
        "pairs-reversed": back.hex().encode(), "pairs-reversed-colon": back.hex(":").encode(),
        "raw": raw, "raw-reversed": back,
        "decimal-list": ", ".join(str(b) for b in raw).encode(), "decimal-list-spaces": " ".join(str(b) for b in raw).encode(),
        "decimal-list-padded": " ".join(f"{b:03d}" for b in raw).encode(),
        "decimal-list-reversed": ",".join(str(b) for b in back).encode(),
        "integer": str(int.from_bytes(raw, "big")).encode(), "integer-low-byte-first": str(int.from_bytes(raw, "little")).encode(),
        "integer-zero-padded": f"{int.from_bytes(raw, 'big'):020d}".encode(),
        "base64-of-bytes": base64.b64encode(raw), "base64-of-bytes-reversed": base64.b64encode(back),
        "base64-of-bytes-in-a-blob": base64.b64encode(bytes(range(40, 57)) + raw + bytes(range(90, 99))),
        "base64-of-bytes-in-a-blob-shifted": base64.b64encode(bytes(range(40, 58)) + raw + bytes(range(90, 99))),
        "base64-of-bytes-in-a-wrapped-blob": base64.encodebytes(bytes(range(40, 110)) + raw + bytes(range(1, 30))),
        "pairs-wrapped-between-pairs": (raw.hex()[:2] + "\n" + raw.hex()[2:]).encode(),
        "pairs-wrapped-inside-a-pair": (raw.hex()[:3] + "\n  " + raw.hex()[3:]).encode(),
        "pairs-spaced-and-wrapped": (raw.hex(" ")[:5] + "\n        " + raw.hex(" ")[6:]).encode(),
        "hex-dump-xxd": dump_xxd(bytes(range(15)) + raw + bytes(range(60, 90))),
        "hex-dump-xxd-odd": dump_xxd(bytes(range(14)) + raw + bytes(range(60, 90))),
        "hex-dump-canonical": dump_canonical(bytes(range(15)) + raw + bytes(range(60, 90))),
        "hex-dump-od": dump_od(bytes(range(15)) + raw + bytes(range(60, 90))),
    })
    return out


def dump_xxd(data: bytes) -> bytes:
    lines = []
    for at in range(0, len(data), 16):
        row = data[at : at + 16]
        groups = " ".join(row[i : i + 2].hex() for i in range(0, len(row), 2))
        lines.append(f"{at:08x}: {groups:<39}  " + "".join(chr(b) if 32 <= b < 127 else "." for b in row))
    return "\n".join(lines).encode() + b"\n"


def dump_canonical(data: bytes) -> bytes:
    lines = []
    for at in range(0, len(data), 16):
        row = data[at : at + 16]
        left, right = row[:8].hex(" "), row[8:].hex(" ")
        lines.append(f"{at:08x}  {left:<23}  {right:<23}  |" + "".join(chr(b) if 32 <= b < 127 else "." for b in row) + "|")
    return "\n".join(lines).encode() + b"\n"


def dump_od(data: bytes) -> bytes:
    return "\n".join(f"{at:07o} " + data[at : at + 16].hex(" ") for at in range(0, len(data), 16)).encode() + b"\n"


BINARY_ONLY = {"raw", "raw-reversed", "text-utf16-le", "text-utf16-be", "text-utf16-bom", "text-utf32"}
NOT_A_NAME = BINARY_ONLY | {"text-in-base64-shifted", "base64-of-bytes-in-a-blob", "base64-of-bytes-in-a-blob-shifted",
                            "base64-of-bytes-in-a-wrapped-blob", "pairs-wrapped-between-pairs", "pairs-wrapped-inside-a-pair",
                            "pairs-spaced-and-wrapped", "hex-dump-xxd", "hex-dump-xxd-odd", "hex-dump-canonical", "hex-dump-od"}


def wrapped(form: str, planted: bytes) -> bytes:
    """The planted bytes inside a file that looks like the place such a form turns up."""
    if form in ("raw", "raw-reversed"):
        return bytes([0, 1, 2, 0xFE]) + planted + bytes([0xFF, 0x80, 3])
    if form in BINARY_ONLY or form.startswith("hex-dump"):
        return planted
    return b'{"note": "x ' + planted + b' y"}\n'


def gz(data: bytes, name: str = "") -> bytes:
    out = io.BytesIO()
    with gzip.GzipFile(filename=name, mode="wb", fileobj=out, mtime=0) as handle:
        handle.write(data)
    return out.getvalue()


def zipped(members: dict[str, bytes], comment: bytes = b"", method: int = zipfile.ZIP_DEFLATED) -> bytes:
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", method) as archive:
        for name, data in members.items():
            archive.writestr(name, data)
        archive.comment = comment
    return out.getvalue()


def tarred(members: dict[str, bytes], links: dict[str, str] | None = None) -> bytes:
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w", format=tarfile.USTAR_FORMAT) as archive:
        for name, data in members.items():
            info = tarfile.TarInfo(name)
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
        for name, target in (links or {}).items():
            info = tarfile.TarInfo(name)
            info.type, info.linkname = tarfile.SYMTYPE, target
            archive.addfile(info)
    return out.getvalue()


class Sandbox:
    """A throwaway repository with its own denylist, cut off from every other git configuration."""

    def __init__(self, test: unittest.TestCase, denylist: str | None = DENYLIST) -> None:
        self.root = Path(tempfile.mkdtemp(prefix="leak-guard-test-")).resolve()
        test.addCleanup(shutil.rmtree, self.root, True)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        self.denylist = self.root / "denylist"
        if denylist is not None:
            self.denylist.write_text(denylist)
        keep = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env = {**keep, "HOME": str(self.root), "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1",
                    "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid", "GIT_COMMITTER_NAME": "t",
                    "GIT_COMMITTER_EMAIL": "t@example.invalid", "VISONIC_DENYLIST": str(self.denylist), "PYTHONDONTWRITEBYTECODE": "1"}
        self.git("init", "-q", "-b", "main")
        self.git("config", "core.hooksPath", str(self.repo / ".git" / "hooks"))

    def git(self, *args: str, cwd: Path | None = None, check: bool = True) -> subprocess.CompletedProcess:
        assert str(cwd or self.repo).startswith(str(self.root)), "a test git command outside the sandbox"
        done = subprocess.run(["git", *args], cwd=cwd or self.repo, env=self.env, capture_output=True, text=True, check=False)
        if check and done.returncode:
            raise AssertionError(f"git {' '.join(args)}: {done.stderr}")
        return done

    def write(self, name: str, data: bytes, cwd: Path | None = None) -> Path:
        path = (cwd or self.repo) / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def stage(self, files: dict[str, bytes], cwd: Path | None = None) -> None:
        for name, data in files.items():
            self.write(name, data, cwd)
        self.git("add", "-f", "--", *files, cwd=cwd)

    def guard(self, *args: str, cwd: Path | None = None, env: dict | None = None) -> subprocess.CompletedProcess:
        return subprocess.run([sys.executable, "-B", str(GUARD), *args], cwd=cwd or self.repo, env=env or self.env,
                              capture_output=True, text=True, check=False)

    def install_tool(self) -> None:
        """Put the guard where the hook scripts look for it, and commit it."""
        tools = self.repo / "tools"
        tools.mkdir(exist_ok=True)
        shutil.copy(GUARD, tools / "leak_check.py")
        shutil.copy(REPO / "tools" / "leak_check.sh", tools / "leak_check.sh")
        self.git("add", "tools")
        self.git("commit", "-q", "--no-verify", "-m", "tools")

    def install_hooks(self, hooks_dir: Path | None = None) -> None:
        hooks_dir = hooks_dir or self.repo / ".git" / "hooks"
        hooks_dir.mkdir(parents=True, exist_ok=True)
        for name in ("pre-commit", "commit-msg"):
            done = self.guard("--print-hook", name)
            assert done.returncode == 0, done.stderr
            (hooks_dir / name).write_text(done.stdout)
            (hooks_dir / name).chmod(0o755)


def named(stderr: str, prefix: str) -> bool:
    return any(prefix in line for line in stderr.splitlines())


class Denylist(unittest.TestCase):
    """The guard must never pass because it had nothing to look for."""

    def run_with(self, content: bytes | None) -> subprocess.CompletedProcess:
        box = Sandbox(self, denylist=None)
        if content is not None:
            box.denylist.write_bytes(content)
        box.stage({"a.txt": b"nothing here\n"})
        return box.guard()

    def test_a_missing_denylist_refuses(self):
        self.assertEqual(self.run_with(None).returncode, 2)

    def test_a_missing_default_denylist_warns_and_still_checks_names(self):
        box = Sandbox(self, denylist=None)
        box.env.pop("VISONIC_DENYLIST")
        box.env["HOME"] = str(box.root / "home")
        box.stage({"a.txt": b"nothing here\n"})
        done = box.guard()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("no denylist", done.stderr)
        box.stage({"x/secrets.yaml": b"clean\n"})
        self.assertEqual(box.guard().returncode, 1)
        box.env["VISONIC_REQUIRE_DENYLIST"] = "1"
        self.assertEqual(box.guard().returncode, 2)

    def test_an_empty_denylist_refuses(self):
        for content in (b"", b"\n\n", b"# only a comment\n   \n#another\n"):
            done = self.run_with(content)
            self.assertEqual(done.returncode, 2, content)
            self.assertIn("refusing to pass", done.stderr)

    def test_a_denylist_that_cannot_be_read_refuses(self):
        self.assertEqual(self.run_with(b"\xff\xfe\x00not utf-8\x80\n").returncode, 2)
        box = Sandbox(self, denylist=None)
        box.denylist.mkdir()
        box.stage({"a.txt": b"x\n"})
        self.assertEqual(box.guard().returncode, 2)
        if os.geteuid() != 0:
            box = Sandbox(self)
            box.denylist.chmod(0)
            box.stage({"a.txt": b"x\n"})
            self.assertEqual(box.guard().returncode, 2)

    def test_a_line_too_short_to_search_for_refuses(self):
        self.assertEqual(self.run_with(b"C4D9E7\nab\n").returncode, 2)

    def test_the_variable_set_to_nothing_falls_back_and_an_unknown_argument_is_refused(self):
        box = Sandbox(self)
        box.stage({"a.txt": b"x\n"})
        self.assertEqual(box.guard("--everything").returncode, 2)
        self.assertEqual(box.guard("--commit-msg").returncode, 2)

    def test_a_good_denylist_passes_clean_content_and_never_prints_a_value(self):
        box = Sandbox(self)
        box.stage({"a.txt": b"nothing here\n"})
        self.assertEqual(box.guard().returncode, 0)
        box.stage({"b.txt": PANEL.encode()})
        done = box.guard()
        self.assertEqual(done.returncode, 1)
        for value in (PANEL, ADDRESS, ADDRESS_BARE, WORDS):
            self.assertNotIn(value.lower(), (done.stdout + done.stderr).lower())
        self.assertIn("denylist line 2", done.stderr)


class EveryForm(unittest.TestCase):
    """Each value, in each form, in a file's content, in a file's name and inside archives."""

    def check_all_flagged(self, files: dict[str, bytes], tag: str) -> None:
        box = Sandbox(self)
        box.stage(files)
        done = box.guard()
        self.assertEqual(done.returncode, 1, done.stderr)
        missed = [name for name in files if not named(done.stderr, name)]
        self.assertEqual(missed, [], f"{tag}: not caught")

    def test_in_file_contents(self):
        for n, value in enumerate((PANEL, ADDRESS, WORDS)):
            files = {f"v{n}/content-{form}.dat": wrapped(form, planted) for form, planted in encodings(value).items()}
            self.check_all_flagged(files, f"value {n}")

    def test_in_file_names(self):
        for n, value in enumerate((PANEL, ADDRESS, WORDS)):
            files = {}
            for form, planted in encodings(value).items():
                if form in NOT_A_NAME:
                    continue
                text = planted.decode("ascii")
                files[f"n{n}/{form}/x {text} y.txt" if "decimal" in form else f"n{n}/{form}/x-{text}.txt"] = b"clean\n"
            box = Sandbox(self)
            box.stage(files)
            done = box.guard()
            self.assertEqual(done.returncode, 1, done.stderr)
            missed = [name for name in files if not named(done.stderr, f"NAME of: {name}")]
            self.assertEqual(missed, [], f"value {n}: a name that was not caught")

    def test_inside_archives(self):
        for n, value in enumerate((PANEL, ADDRESS, WORDS)):
            files = {}
            for form, planted in encodings(value).items():
                body = wrapped(form, planted)
                files[f"a{n}/{form}.json.gz"] = gz(body)
                files[f"a{n}/{form}.zip"] = zipped({"inner/data.bin": body})
                files[f"a{n}/{form}.tar"] = tarred({"inner/data.bin": body})
            self.check_all_flagged(files, f"value {n}")

    def test_inside_every_kind_of_container_and_in_their_names(self):
        body = b"id " + PANEL.encode() + b"\n"
        clean = b"nothing\n"
        hidden = "x-" + bytes.fromhex(PANEL).hex("_") + ".txt"
        files = {
            "k/plain.gz": gz(body), "k/two-members.gz": gz(clean) + gz(body), "k/name-in-header.gz": gz(clean, name=hidden),
            "k/data.bz2": bz2.compress(body), "k/data.xz": lzma.compress(body),
            "k/stored.zip": zipped({"a.txt": body}, method=zipfile.ZIP_STORED), "k/deflated.zip": zipped({"a.txt": body}),
            "k/pkg-1.0-py3-none-any.whl": zipped({"pkg/__init__.py": clean, "pkg-1.0.dist-info/RECORD": body}),
            "k/member-name.zip": zipped({hidden: clean}), "k/comment.zip": zipped({"a.txt": clean}, comment=body),
            "k/plain.tar": tarred({"a.txt": body}), "k/member-name.tar": tarred({hidden: clean}),
            "k/link-target.tar": tarred({"a.txt": clean}, links={"link": "../" + hidden}),
            "k/bundle.tar.gz": gz(tarred({"a.txt": body})), "k/bundle.tgz": gz(tarred({"deep/b.bin": gz(body)})),
            "k/zip-in-zip.zip": zipped({"inner.zip": zipped({"a.txt": body})}),
            "k/no-extension": gz(body), "k/wrong-extension.txt": zipped({"a.txt": body}),
        }
        self.check_all_flagged(files, "containers")

    def test_what_cannot_be_opened_or_is_too_deep_fails_the_check(self):
        body = b"clean\n"
        deep = body
        for _ in range(6):
            deep = gz(deep)
        box = Sandbox(self)
        box.stage({"deep.gz": deep, "cut.gz": gz(b"clean " * 400)[:-12], "broken.zip": zipped({"a": body})[:-30] + b"PK\x05\x06" + bytes(18)})
        done = box.guard()
        self.assertEqual(done.returncode, 1)
        for name in ("deep.gz", "cut.gz"):
            self.assertTrue(named(done.stderr, f"cannot look inside {name}"), done.stderr)
        box = Sandbox(self)
        box.stage({"four-deep.gz": gz(gz(gz(gz(body))))})
        self.assertEqual(box.guard().returncode, 0)


class CleanInput(unittest.TestCase):
    """Content that is near a value and is not one must pass."""

    def test_near_misses_pass(self):
        raw = bytes.fromhex(PANEL)
        number = int.from_bytes(raw, "big")
        long_run = "00112233445566778899aabbccddeeff"
        files = {
            "other-id.txt": b"panel 1A2B3C, address 98:35:69:ab:f6:79\n",
            "one-digit-off.txt": (PANEL[:-1] + "8 " + ADDRESS[:-1] + "c").encode(),
            "longer-number.txt": f"{number}7 1{number} {number / 10} 3.{number}\n".encode(),
            "odd-position-in-a-long-hex-run.txt": (long_run + "0" + raw.hex() + "0" + long_run).encode(),
            "three-raw-bytes-as-text.txt": b"the three letters KLM are not an id",
            "base64-inside-a-word.txt": (b"x" + base64.b64encode(raw) + b"y and Zm9v" + base64.b64encode(raw)[:3]),
            "split-by-text.txt": (raw.hex()[:4] + " and then " + raw.hex()[4:]).encode(),
            "fixture.jsonl": b'{"id": "codec-01-0001", "frame": "0da500040021000000000000432f0a", "panel_id": "1A2B3C"}\n',
            "numbers.csv": b"196,217,230\n196;218;231\n",
            "clean.gz": gz(b"nothing to see\n"), "clean.zip": zipped({"a.txt": b"nothing\n"}), "clean.tar": tarred({"a.txt": b"nothing\n"}),
            "binary.bin": bytes(range(0x40)) * 16 + bytes(range(0x80, 0x100)),
        }
        box = Sandbox(self, denylist="C4D9E7\n5a:c3:9e:71:d2:4b\n5ac39e71d24b\n4B4C4D\n")
        box.stage(files)
        done = box.guard()
        self.assertEqual((done.returncode, done.stderr), (0, ""))

    def test_the_same_places_fail_when_the_value_is_really_there(self):
        """The controls for the test above: each bound still catches the plain case."""
        raw = bytes.fromhex(PANEL)
        long_run = "00112233445566778899aabbccddeeff"
        files = {
            "whole-byte-position-in-a-long-hex-run.txt": (long_run + raw.hex() + long_run).encode(),
            "odd-position-in-a-short-run.txt": ("p0" + raw.hex()).encode()[1:],
            "three-raw-bytes-in-binary.bin": b"\x00\x01KLM\xff\xfe",
            "base64-standing-alone.txt": b'key = "' + base64.b64encode(raw) + b'"',
            "number.json": f'{{"store": {int.from_bytes(raw, "big")}}}'.encode(),
        }
        box = Sandbox(self, denylist="C4D9E7\n4B4C4D\n")
        box.stage(files)
        done = box.guard()
        self.assertEqual(done.returncode, 1)
        self.assertEqual([name for name in files if not named(done.stderr, name)], [])


class WhatGitWillCommit(unittest.TestCase):
    def test_the_staged_content_is_read_not_the_working_tree(self):
        box = Sandbox(self)
        box.stage({"notes.txt": f"the id is {PANEL}\n".encode()})
        box.write("notes.txt", b"the id is gone\n")  # cleaned on disk after staging: the index still holds it
        done = box.guard()
        self.assertEqual(done.returncode, 1, "the staged blob holds the value and was passed")
        self.assertTrue(named(done.stderr, "found in: notes.txt"))

    def test_a_value_only_in_the_working_tree_does_not_block_the_commit_and_all_sees_it(self):
        box = Sandbox(self)
        box.stage({"notes.txt": b"clean\n"})
        box.write("notes.txt", PANEL.encode())
        self.assertEqual(box.guard().returncode, 0)
        self.assertEqual(box.guard("--all").returncode, 1)

    def test_a_staged_symbolic_link_is_read_as_its_target(self):
        box = Sandbox(self)
        os.symlink("../captures/" + bytes.fromhex(PANEL).hex() + "/run.vtap", box.repo / "latest")
        box.git("add", "latest")
        done = box.guard()
        self.assertEqual(done.returncode, 1)
        self.assertTrue(named(done.stderr, "found in: latest"))
        self.assertEqual(box.guard("--all").returncode, 1)

    def test_staged_deletions_are_not_read_and_renames_are(self):
        box = Sandbox(self)
        box.stage({"old.txt": b"clean and long enough to be seen as the same file after a rename\n" * 4})
        box.git("commit", "-q", "-m", "one")
        box.git("mv", "old.txt", bytes.fromhex(PANEL).hex("_") + ".txt")
        self.assertEqual(box.guard().returncode, 1)
        box.git("reset", "-q", "--hard")
        box.git("rm", "-q", "old.txt")
        self.assertEqual(box.guard().returncode, 0)

    def test_nothing_staged_passes_and_a_first_commit_is_read(self):
        box = Sandbox(self)
        self.assertEqual(box.guard().returncode, 0)
        box.stage({"a.bin": b"\x00" + bytes.fromhex(PANEL) + b"\xff"})
        self.assertEqual(box.guard().returncode, 1)

    def test_all_reads_untracked_files_and_leaves_ignored_ones(self):
        box = Sandbox(self)
        box.stage({".gitignore": b"/private/\n", "a.txt": b"clean\n"})
        box.git("commit", "-q", "-m", "one")
        self.assertEqual(box.guard("--all").returncode, 0)
        box.write("private/capture.txt", PANEL.encode())
        self.assertEqual(box.guard("--all").returncode, 0)
        box.write("scratch/notes.txt", ADDRESS.upper().encode())
        done = box.guard("--all")
        self.assertEqual(done.returncode, 1)
        self.assertTrue(named(done.stderr, "found in: scratch/notes.txt"))

    def test_branch_and_tag_names_are_read(self):
        box = Sandbox(self)
        box.stage({"a.txt": b"clean\n"})
        box.git("commit", "-q", "-m", "one")
        self.assertEqual(box.guard().returncode, 0)
        box.git("tag", "capture-" + PANEL.lower())
        self.assertEqual(box.guard().returncode, 1)
        box.git("tag", "-d", "capture-" + PANEL.lower())
        box.git("checkout", "-q", "-b", "fix/" + bytes.fromhex(PANEL).hex("-"))
        done = box.guard("--all")
        self.assertEqual(done.returncode, 1)
        self.assertIn("branch or tag", done.stderr)

    def test_names_that_are_never_committed(self):
        refused = ["secrets.yaml", "sub/secrets.yaml", "bench/capture-1.vtap", "docs/notes/live-run12.log", "tests/e2e/cert.pem",
                   "tools/mock_cloud/key.pem", "x/server.key", "x/ca.crt", "x/trace.pcap", ".env", "x/.env.local", "x/.token", "x/Device.PEM",
                   "spikes/_warm/esp32.log"]
        allowed = ["tests/esphome/secrets_proof.py", "docs/keys.md", "a/logbook.txt"]
        box = Sandbox(self)
        box.stage({name: b"clean\n" for name in refused + allowed})
        done = box.guard()
        self.assertEqual(done.returncode, 1)
        self.assertEqual([n for n in refused if not named(done.stderr, f"never committed (secrets, key, certificate, capture or log): {n}")], [])
        self.assertEqual([n for n in allowed if named(done.stderr, f": {n}")], [])


class CommitMessage(unittest.TestCase):
    def test_a_message_with_a_value_is_refused_in_every_form(self):
        box = Sandbox(self)
        box.stage({"a.txt": b"clean\n"})
        message = box.root / "MSG"
        message.write_text("Tidy the fixtures\n\nNothing private here.\n")
        self.assertEqual(box.guard("--commit-msg", str(message)).returncode, 0)
        for form, planted in encodings(PANEL).items():
            if form in BINARY_ONLY:
                continue
            message.write_bytes(b"Replaced the real id\n\nIt was\n" + planted + b"\nbefore.\n")
            done = box.guard("--commit-msg", str(message))
            self.assertEqual(done.returncode, 1, form)
            self.assertIn("the commit message", done.stderr)
        self.assertEqual(box.guard("--commit-msg", str(box.root / "no-such-file")).returncode, 2)

    def test_the_hooks_stop_a_real_commit(self):
        box = Sandbox(self)
        box.install_tool()
        box.install_hooks()
        box.stage({"a.txt": b"clean\n"})
        self.assertEqual(box.git("commit", "-q", "-m", "a clean commit", check=False).returncode, 0)
        box.stage({"b.txt": b"clean too\n"})
        done = box.git("commit", "-q", "-m", f"replaced the real id {PANEL} with the fixture id", check=False)
        self.assertNotEqual(done.returncode, 0, "a commit message with the value went through")
        self.assertIn("the commit message", done.stderr)
        self.assertEqual(box.git("commit", "-q", "-m", "second clean commit", check=False).returncode, 0)
        box.stage({"c.txt": ADDRESS.encode()})
        done = box.git("commit", "-q", "-m", "third", check=False)
        self.assertNotEqual(done.returncode, 0, "staged content with the value went through")
        box.git("reset", "-q", "--hard")
        box.write("a.txt", PANEL.encode())  # not staged: commit -a stages it on the way
        done = box.git("commit", "-q", "-a", "-m", "fourth", check=False)
        self.assertNotEqual(done.returncode, 0, "commit -a with the value went through")
        self.assertEqual(box.git("log", "--oneline").stdout.count("\n"), 3)


class LinkedWorktree(unittest.TestCase):
    def setUp(self):
        self.box = Sandbox(self)
        self.box.install_tool()
        self.tree = self.box.root / "linked"
        self.box.git("worktree", "add", "-q", str(self.tree), "-b", "side")
        self.assertTrue((self.tree / ".git").is_file())

    def test_the_guard_reads_the_index_of_the_worktree_it_runs_in(self):
        box = self.box
        box.stage({"w.txt": PANEL.encode()}, cwd=self.tree)
        self.assertEqual(box.guard(cwd=self.tree).returncode, 1)
        self.assertEqual(box.guard().returncode, 0, "the main worktree has nothing staged")
        box.git("reset", "-q", "--hard", cwd=self.tree)
        box.write("untracked.txt", ADDRESS_BARE.encode(), cwd=self.tree)
        self.assertEqual(box.guard("--all", cwd=self.tree).returncode, 1)

    def chain(self, pre_commit: str, commit_msg: str | None) -> None:
        """Stand in for the machine's global hooks directory, which is where git looks."""
        hooks = self.box.root / "global-hooks"
        hooks.mkdir(exist_ok=True)
        (hooks / "pre-commit").write_text("#!/bin/bash\n" + pre_commit)
        (hooks / "pre-commit").chmod(0o755)
        if commit_msg:
            (hooks / "commit-msg").write_text(commit_msg)
            (hooks / "commit-msg").chmod(0o755)
        self.box.git("config", "core.hooksPath", str(hooks))

    def test_the_chain_scripts_find_the_repo_hooks_from_a_linked_worktree(self):
        box = self.box
        box.install_hooks(box.repo / ".git" / "hooks")
        self.chain(box.guard("--print-hook", "global-pre-commit").stdout, box.guard("--print-hook", "global-commit-msg").stdout)
        for where in (box.repo, self.tree):
            box.stage({"leak.txt": PANEL.encode()}, cwd=where)
            self.assertNotEqual(box.git("commit", "-q", "-m", "x", cwd=where, check=False).returncode, 0, f"staged value committed in {where.name}")
            box.git("reset", "-q", "--hard", cwd=where)
            box.stage({"fine.txt": b"clean\n"}, cwd=where)
            self.assertNotEqual(box.git("commit", "-q", "-m", ADDRESS, cwd=where, check=False).returncode, 0, f"message committed in {where.name}")
            self.assertEqual(box.git("commit", "-q", "-m", "clean", cwd=where, check=False).returncode, 0)

    def test_a_chain_that_tests_for_dot_git_slash_hooks_skips_a_linked_worktree(self):
        """Why the chain script matters: this is the test the global hook made on 17 Dec 2026."""
        box = self.box
        box.install_hooks(box.repo / ".git" / "hooks")
        self.chain('if [[ -f .git/hooks/pre-commit ]]; then .git/hooks/pre-commit "$@" || exit 1; fi\n', None)
        box.stage({"leak.txt": PANEL.encode()})
        self.assertNotEqual(box.git("commit", "-q", "-m", "x", check=False).returncode, 0)
        box.stage({"leak.txt": PANEL.encode()}, cwd=self.tree)
        self.assertEqual(box.git("commit", "-q", "-m", "x", cwd=self.tree, check=False).returncode, 0,
                         "the old chain is expected to miss a linked worktree")


if __name__ == "__main__":
    unittest.main()

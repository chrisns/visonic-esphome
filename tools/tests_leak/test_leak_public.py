"""Tests for tools/leak_public.py. Every value here is invented, and each one is built at run
time so that this file itself carries none of the patterns the scan looks for.

    python3 -B -m unittest discover -s tools/tests_leak
"""
from __future__ import annotations

import contextlib
import gzip
import io
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
import leak_public  # noqa: E402

MAC = ":".join(["5a", "c3", "9e", "71", "d2", "4b"])
PANEL = "C4D9" + "E7"
LAN = ".".join(["192", "168", "7", "23"])
DASH = "—"


class Box:
    """A scratch tree with an optional allow list: scan() reads it instead of the repo."""

    def __init__(self, case: unittest.TestCase, allow: str = ""):
        self._dir = tempfile.TemporaryDirectory()
        case.addCleanup(self._dir.cleanup)
        self.root = Path(self._dir.name)
        self.allow = self.root / "allow.txt"
        self.allow.write_text(allow)

    def put(self, rel: str, data: str | bytes) -> str:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(data, str):
            data = data.encode()
        path.write_bytes(data)
        return rel

    def scan(self, *rels: str, full: bool = False) -> tuple[int, str]:
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            status = leak_public.scan(list(rels), root=self.root, allow_file=self.allow, full=full)
        return status, out.getvalue()


class ThirdParty(unittest.TestCase):
    def test_a_mac_inside_a_gzip_map_is_found(self):
        box = Box(self)
        rel = box.put("third_party/visonic-maps/maps/base_x.json.gz", gzip.compress(f'{{"t": "{MAC}"}}'.encode()))
        status, out = box.scan(rel)
        self.assertEqual(status, 1)
        self.assertIn(f"{rel}:1: mac", out)

    def test_a_plain_map_file_is_scanned(self):
        box = Box(self)
        rel = box.put("third_party/visonic-maps/maps/pmax_x.json", f'{{"ip": "{LAN}"}}\n')
        self.assertEqual(box.scan(rel)[0], 1)

    def test_the_tracked_list_includes_third_party(self):
        self.assertTrue(any(p.startswith("third_party/visonic-maps/") for p in leak_public.tracked()))


class Fixtures(unittest.TestCase):
    def test_a_test_file_with_an_unlisted_mac_is_found(self):
        box = Box(self, allow="mac tests/* " + ":".join(["00", "11", "22", "33", "44", "55"]) + "\n")
        rel = box.put("tests/native/x.cpp", f"// {MAC}\n")
        self.assertEqual(box.scan(rel)[0], 1)

    def test_a_listed_fixture_value_passes_in_its_file_only(self):
        box = Box(self, allow=f"panel tests/native/x.cpp {PANEL}\n")
        ok = box.put("tests/native/x.cpp", f'panel_id: "{PANEL}"\n')
        other = box.put("tools/y.py", f'panel_id: "{PANEL}"\n')
        self.assertEqual(box.scan(ok)[0], 0)
        self.assertEqual(box.scan(other)[0], 1)

    def test_a_value_allowance_that_matches_nothing_fails_a_full_scan(self):
        box = Box(self, allow=f"lan tools/gone.py {LAN}\n")
        rel = box.put("tools/clean.py", "x = 1\n")
        status, out = box.scan(rel, full=True)
        self.assertEqual(status, 1)
        self.assertIn("unused allowance", out)

    def test_a_tracked_tree_has_no_blanket_tests_or_tools_exemption(self):
        for rule, glob, value in leak_public.allow_list(leak_public.ALLOW_FILE):
            if rule in ("lan", "mac", "panel") and glob in ("tests/*", "tools/*") and not value:
                self.fail(f"blanket exemption: {rule} {glob}")


class Prose(unittest.TestCase):
    def test_a_dash_in_docs_markdown_is_found(self):
        box = Box(self)
        rel = box.put("docs/design/x.md", f"one {DASH} two\n")
        self.assertEqual(box.scan(rel)[0], 1)


APACHE = "Apa" + "che"
SPDX = "SP" + "DX-License-Identifier"
LICENCE = "lic" + "ence"
MIT = "M" + "IT"


class Licence(unittest.TestCase):
    """Only LICENSE and third_party/ may name a licence: anything else is a finding."""

    def test_each_licence_word_is_found_in_source_and_prose(self):
        for rel, text in (("components/visonic_core/x.cpp", f"// {APACHE} 2.0\n"),
                          ("tools/x.py", f"# {SPDX}: x\n"),
                          ("README.md", f"## {LICENCE.title()}\n"),
                          ("site/content/x.md", f"pyvisonic, {MIT}.\n"),
                          ("tests/x.json", '{"' + "lic" + 'ense": "x"}\n'),
                          ("docs/x.md", "GP" + "L-3.0-only\n")):
            box = Box(self)
            status, out = box.scan(box.put(rel, text))
            self.assertEqual(status, 1, rel)
            self.assertIn(f"{rel}:1: licence", out)

    def test_the_licence_file_and_third_party_may_name_one(self):
        box = Box(self)
        rels = [box.put("LICENSE", f"{MIT} {LICENCE}\n{APACHE}\n"),
                box.put("third_party/lib/LICENSE.txt", f"{APACHE} {LICENCE}\n")]
        self.assertEqual(box.scan(*rels)[0], 0)

    def test_ordinary_words_are_not_licence_words(self):
        box = Box(self)
        rel = box.put("docs/x.md", "Submit, emit, MITM, transmitted, a notice.\n"
                      "API_RESPONSE_LIMIT and Commit are fine.\n")
        self.assertEqual(box.scan(rel)[0], 0)


class Home(unittest.TestCase):
    def test_an_httpdocs_path_without_a_tilde_is_found(self):
        box = Box(self)
        rel = box.put("tools/x.py", 'p = Path.home() / "' + 'http' + 'docs/thing/.venv"\n')
        status, out = box.scan(rel)
        self.assertEqual(status, 1)
        self.assertIn("home", out)


if __name__ == "__main__":
    unittest.main()

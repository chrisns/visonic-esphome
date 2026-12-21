"""Tests for tools/fixture_check.py. Every value here is invented.

    python3 -B -m unittest discover -s tools/tests_leak

Each test writes a small fixture into a temporary directory and runs the check on it. The code
9753 plays a real code: it is not a fixture value, so the check must refuse it wherever a code sits.
"""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(REPO / "tools"))

import fixture_check  # noqa: E402

REAL = "9753"  # stands for a real code
USER, DOWNLOAD = "1234", "5678"


def frame(body_hex: str) -> str:
    """0d body checksum 0a, with the standard checksum of the reference codec."""
    body = bytes.fromhex(body_hex.replace(" ", ""))
    cs = 0xFF - (sum(body) % 0xFF)
    return (b"\x0d" + body + bytes([0 if cs == 0xFF else cs, 0x0A])).hex()


# One frame of each class that carries a code, with the code as a placeholder.
CODE_FRAMES = {
    "arm (a1)": ("a1 00 00 05 {c} 07 00 00 00 00 43", USER),
    "mute (a1)": ("a1 00 00 0b {c} 00 00 00 00 00 43", USER),
    "login (24)": ("24 00 00 {c} 00 00 00 00 00 00", DOWNLOAD),
    "login with payload (09)": ("09 {c}", DOWNLOAD),
    "enrol (ab 0a)": ("ab 0a 00 00 {c} 00 00 00 00 00 43", DOWNLOAD),
    "event log request (a0)": ("a0 00 00 00 {c} 00 00 00 00 00 43", USER),
    "bypass (aa)": ("aa {c} 12 34 56 78 00 00 00 00 43", USER),
    "settings write (b0 00 35)": ("b0 00 35 0a {c} 01 ff 08 ff 03 6b 00 05 43", DOWNLOAD),
    "siren mode (b0 00 47)": ("b0 00 47 09 {c} 00 ff 08 0c 02 01 07 43", USER),
    "code-bearing setting in a reply (b0 03 35)": ("b0 03 35 0a ff 08 ff 05 08 00 04 {c} 21 43", USER),
    "code in panel memory (3f)": ("3f 11 01 02 {c}", USER),
}


class Run:
    def __init__(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def check(self, name: str, text: str) -> list[str]:
        path = self.dir / name
        path.write_text(text)
        return [f.what for f in fixture_check.check_file(str(path), Counter())]

    def jsonl(self, *rows: dict) -> list[str]:
        return self.check("f.jsonl", "".join(json.dumps(r) + "\n" for r in rows))


class CodeFields(unittest.TestCase):
    def setUp(self):
        self.run = Run()
        self.addCleanup(self.run.tmp.cleanup)

    def test_a_fixture_code_passes_in_every_code_bearing_class(self):
        for what, (layout, code) in CODE_FRAMES.items():
            with self.subTest(what):
                self.assertEqual(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame(layout.format(c=code))}), [])

    def test_a_real_code_fails_in_every_code_bearing_class(self):
        for what, (layout, _code) in CODE_FRAMES.items():
            with self.subTest(what):
                found = self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame(layout.format(c=REAL))})
                self.assertTrue(found, f"{what}: a real code passed")

    def test_a_real_code_fails_in_a_trace_line_and_inside_a_stream_of_chunks(self):
        arm = frame(CODE_FRAMES["arm (a1)"][0].format(c=REAL))
        self.assertTrue(self.run.jsonl({"t_ms": 0, "ch": "panel", "dir": "tx", "hex": arm}))
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "chunks": f"{arm[:12]},{arm[12:]}"}))

    def test_the_wrong_code_for_the_class_fails(self):
        """Siren mode takes the user code (py_types_sending.py:94). The download code there is a mistake."""
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("b0 00 47 09 5678 00 ff 08 0c 02 01 07 43")}))
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("24 00 00 1234 00 00 00 00 00 00")}))

    def test_a_code_bearing_frame_in_a_layout_the_check_does_not_know_fails(self):
        for body in ("24 01 00 5678 00 00 00 00 00 00", "a1 01 00 05 1234 07 00 00 00 00 43", "ab 0a 00 07 5678 00 00 00 00 00 43",
                     "09 56 78 00", "aa 1234 12 34 56 78 00 00 00 00 44"):
            with self.subTest(body):
                self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame(body)}), body)

    def test_a_settings_reply_that_cannot_be_read_as_records_fails(self):
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("b0 03 42 0c ff 08 0c 20 01 02 03 04 05 06 07 08 43")}))

    def test_a_one_byte_login_payload_holds_no_code(self):
        self.assertEqual(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("09 00")}), [])
        self.assertEqual(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("09 43")}), [])
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "frame": frame("09 97")}))

    def test_a_frame_hidden_after_a_fixture_login_is_read_on_its_own(self):
        login = bytes.fromhex(frame("24 00 00 5678"))[1:-2]  # the first bytes of a login that read as a whole frame
        hidden = frame((login + bytes.fromhex(frame("24 00 00 5678"))[-2:] + bytes(4)).hex())
        self.assertEqual(self.run.jsonl({"id": "x-1", "fn": "f", "frame": hidden}), [])


class OtherFields(unittest.TestCase):
    def setUp(self):
        self.run = Run()
        self.addCleanup(self.run.tmp.cleanup)

    def test_ids_accounts_hosts_tokens_and_addresses(self):
        good = {"id": "x-1", "fn": "f", "panel_id": "1A2B3C", "account": "000000", "x_host": "127.0.0.1", "rand": (bytes(32)).hex()}
        self.assertEqual(self.run.jsonl(good), [])
        for key, value in (("panel_id", "C4D9E7"), ("account", "123456"), ("x_host", "panel.example.net"), ("rand", "ab" * 32),
                           ("text", "mac 5a:c3:9e:71:d2:4b seen"), ("text", "GET https://cloud.example.net/x")):
            with self.subTest(key):
                self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", key: value}), key)

    def test_a_cloud_frame_with_another_panel_id_fails_and_a_masked_fixture_id_passes(self):
        other = '"VIS-BBA"0003L000000#C4D9E7[x]'.encode().hex()
        masked = '"VIS-BBA"0003L000000#****3C[x]'.encode().hex()
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "raw": other}))
        self.assertEqual(self.run.jsonl({"id": "x-1", "fn": "f", "raw": masked}), [])
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "raw": '"VIS-BBA"0003L000000#****E7[x]'.encode().hex()}))

    def test_k_is_a_line_kind_on_a_trace_line_and_a_key_elsewhere(self):
        self.assertEqual(self.run.jsonl({"t_ms": 0, "ch": "note", "k": "script", "text": "start"}), [])
        self.assertTrue(self.run.jsonl({"t_ms": 0, "ch": "note", "k": "c0ffee", "text": "start"}))
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "k": "9f86d081884c7d659a2feaa0c55ad015"}))

    def test_a_sensitive_name_with_no_rule_fails(self):
        self.assertTrue(self.run.jsonl({"id": "x-1", "fn": "f", "installer_pin": "0000"}))

    def test_a_private_or_bench_header_fails_unless_it_says_synthetic(self):
        self.assertTrue(self.run.jsonl({"schema": 1, "kind": "bench_trace", "oracle_tag": "none"}))
        self.assertEqual(self.run.jsonl({"schema": 1, "kind": "bench_trace", "oracle_tag": "none", "synthetic": True}), [])

    def test_yaml_codes_and_credentials(self):
        self.assertEqual(self.run.check("ok.yaml", 'visonic:\n  panel:\n    user_code: "1234"\n    download_code: "5678"\nwifi:\n  password: dummy-password\n'), [])
        self.assertTrue(self.run.check("a.yaml", 'visonic:\n  panel:\n    user_code: "9753"\n'))
        self.assertTrue(self.run.check("b.yaml", 'substitutions:\n  the_code: "9753"\n'))
        self.assertTrue(self.run.check("c.yaml", "wifi:\n  password: hunter22\n"))
        self.assertTrue(self.run.check("d.md", 'Text.\n\n```yaml\nvisonic:\n  panel:\n    user_code: "9753"\n```\n'))

    def test_a_zone_setting_address_under_key_is_not_a_credential(self):
        self.assertEqual(self.run.check("e.md", 'Text.\n\n```yaml\ndata:\n  key: "zone:7:shock_sensitivity"\n  value: "12"\n```\n'), [])
        self.assertTrue(self.run.check("f.md", 'Text.\n\n```yaml\ndata:\n  key: "zone:7:hunter22 x"\n```\n'))
        self.assertTrue(self.run.check("g.yaml", "api:\n  encryption:\n    key: zone:7\n"))


class Exceptions(unittest.TestCase):
    def test_the_guessed_codes_come_from_the_oracle_seed(self):
        codes = fixture_check.guessed_codes(4)
        self.assertEqual(codes[:3], ("5650", "aaaa", "bbbb"))
        self.assertEqual(len(codes), 7)
        self.assertTrue(all(10 <= int(c[:2], 16) <= 240 and 10 <= int(c[2:], 16) <= 240 for c in codes[3:]))
        self.assertNotIn(REAL.lower(), codes)


class TheRepository(unittest.TestCase):
    def test_runs_as_a_program_on_one_clean_file(self):
        done = subprocess.run([sys.executable, "-B", str(REPO / "tools" / "fixture_check.py"), "tests/vectors/codec_crc16.jsonl"],
                              cwd=REPO, capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)


if __name__ == "__main__":
    unittest.main()

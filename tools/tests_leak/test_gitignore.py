"""The root .gitignore keeps the usual carriers of secrets and captures out of `git add`.

Only two git commands run here, both read-only: `check-ignore --no-index` and `ls-files -ci`.
"""
from __future__ import annotations

import subprocess
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(REPO / "tools"))

import leak_check  # noqa: E402

# The first five are the paths the Phase 1 security review found were not ignored.
IGNORED = [
    "secrets.yaml", "bench/capture-1.vtap", "docs/notes/live-run12.log", "tests/e2e/cert.pem", "tools/mock_cloud/key.pem",
    "tests/esphome/validate/secrets.yaml", "components/secrets.yml", ".env", "tools/.env.local", ".token", "bench/.token",
    "bench/s1.pcap", "bench/s1.pcapng", "tools/mock_cloud/server.key", "tools/mock_cloud/ca.crt", "x/ca.cer", "x/ca.der",
    "x/store.p12", "x/store.pfx", "x/store.jks", "live-20261215-run2.log", "tests/e2e/build.log", "spikes/_warm/other.log", "spikes/a/notes.txt",
    "docs/internal/runbook.md",
    "bench/firmware/firmware.elf", "bench/firmware/vtap.ota.bin", "bench/firmware/vtap.factory.bin", "firmware.bin",
    "private/anything", "tests/esphome/.esphome/storage/vcore.yaml.validated.json",
]
NOT_IGNORED = [
    "tools/leak_check.py", "tests/vectors/codec_crc16.jsonl",
    "tests/esphome/secrets_proof.py", "tests/esphome/validate/bad-secrets-api-key-is-ota-password.yaml", "docs/design/scrubber.md",
    "third_party/visonic-maps/maps/base_8.json.gz", "tests/esphome/vcore-host.yaml", "docs/keys.md",
]


def git(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", "--no-optional-locks", *args], cwd=REPO, capture_output=True, text=True, check=False)


@unittest.skipUnless((REPO / ".git").exists(), "not a git checkout")
class Gitignore(unittest.TestCase):
    def test_carriers_of_secrets_and_captures_are_ignored(self):
        missed = [path for path in IGNORED if git("check-ignore", "-q", "--no-index", path).returncode != 0]
        self.assertEqual(missed, [], "not ignored by the root .gitignore")

    def test_ordinary_files_and_the_two_tracked_logs_are_not_ignored(self):
        caught = [path for path in NOT_IGNORED if git("check-ignore", "-q", "--no-index", path).returncode == 0]
        self.assertEqual(caught, [], "ignored, and should not be")

    def test_no_tracked_file_matches_an_ignore_rule(self):
        done = git("ls-files", "-ci", "--exclude-standard")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.split("\n")[:-1], [], "tracked files that the ignore rules now match")

    def test_every_name_the_guard_refuses_is_also_ignored(self):
        """One list is in leak_check.py and one in .gitignore. They must not drift apart."""
        for pattern in leak_check.NEVER_COMMITTED:
            sample = "some/dir/" + pattern.replace("*", "sample")
            if pattern == "denylist":
                continue  # refused by the guard only: the word is too common to ignore everywhere
            self.assertEqual(git("check-ignore", "-q", "--no-index", sample).returncode, 0, f"{pattern} is refused by the guard and not ignored")
        for path in leak_check.NEVER_COMMITTED_EXCEPT:
            self.assertNotEqual(git("check-ignore", "-q", "--no-index", path).returncode, 0, path)
            self.assertFalse(leak_check.never_committed(path))


if __name__ == "__main__":
    unittest.main()

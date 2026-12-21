"""The recording survives SIGTERM.

The runner asks the mock panel to quit on its control port and then sends SIGTERM to make
sure it ends. On a loaded machine the signal can arrive before the panel has got round to
closing its recording. Python's default for SIGTERM ends the process at once, and the file
buffer (128 KiB on Python 3.14 and later, more than a whole gate run writes) is lost: the
recording is empty and the stall gate reports that the mock sent 0 bytes. The server must
end on SIGTERM as it ends on quit: close the recording, then exit.
"""

from __future__ import annotations

import json
import os
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2]


class Sigterm(unittest.TestCase):
    def test_sigterm_keeps_the_recording(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mock_panel_sigterm_") as tmp:
            path = os.path.join(tmp, "rec.jsonl")
            env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
            proc = subprocess.Popen([sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                                     "--record", path], cwd=TOOLS, env=env, stdout=subprocess.PIPE, text=True)
            try:
                ready = json.loads(proc.stdout.readline())
                self.assertEqual(ready["host"], "127.0.0.1")
                proc.send_signal(signal.SIGTERM)
                proc.wait(timeout=10)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
                proc.stdout.close()
            lines = Path(path).read_text().splitlines()
            self.assertTrue(lines, "SIGTERM lost the whole recording")
            self.assertEqual(json.loads(lines[0])["kind"], "recording")
            self.assertEqual(proc.returncode, 0, "the mock panel should end cleanly on SIGTERM")


if __name__ == "__main__":
    unittest.main()

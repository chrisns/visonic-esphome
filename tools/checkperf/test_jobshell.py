"""jobshell.sh keeps make's job pipe from a child that would leave it non-blocking.

A scratch makefile, run with -j2: one target sets the job pipe non-blocking, as a child of an
ESPHome build did in the first parallel run of make check, and four others sleep, so that make
must wait on the pipe. With /bin/bash as SHELL make stops with "read jobs pipe: Resource
temporarily unavailable"; with jobshell.sh it finishes. A line that runs make keeps the pipe.

    python3 -B -m unittest discover -s tools/checkperf
"""

from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

SHELL = Path(__file__).resolve().parent / "jobshell.sh"
NONBLOCK = (
    "\t@python3 -B -c 'import os,re; r,w=map(int,re.search(r\"jobserver-fds=(\\d+),(\\d+)\",os.environ[\"MAKEFLAGS\"]).groups()); "
    "os.set_blocking(r,False)' 2>/dev/null || true\n"
)


def run(makefile: str, shell: str) -> subprocess.CompletedProcess[str]:
    env = {k: v for k, v in os.environ.items() if k not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES", "CHECKPERF_LOG")}
    with tempfile.TemporaryDirectory(prefix="checkperf-jobshell-") as scratch:
        (Path(scratch) / "Makefile").write_text(makefile)
        return subprocess.run(["make", "-j2", f"SHELL={shell}"], cwd=scratch, capture_output=True, text=True, env=env, check=False)


class JobPipe(unittest.TestCase):
    MAKEFILE = "all: nb a b c d\nnb:\n" + NONBLOCK + "a b c d:\n\t@sleep 1\n"

    def test_bash_alone_lets_the_child_stop_make(self) -> None:
        done = run(self.MAKEFILE, "/bin/bash")
        self.assertIn("read jobs pipe", done.stderr)

    def test_jobshell_keeps_the_pipe_from_the_child(self) -> None:
        done = run(self.MAKEFILE, f"{SHELL} $@")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertNotIn("read jobs pipe", done.stderr)

    def test_a_line_that_runs_make_keeps_the_pipe(self) -> None:
        # The inner line names make too, so it keeps what the inner make was given.
        makefile = "all: sub\nsub:\n\t@$(MAKE) -s inner\ninner:\n\t@: make; case \"$$MAKEFLAGS\" in *jobserver-fds*) echo kept;; *) echo lost;; esac\n"
        done = run(makefile, f"{SHELL} $@")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.strip(), "kept")

    def test_a_failing_line_fails_its_target(self) -> None:
        done = run("all:\n\t@false\n", f"{SHELL} $@")
        self.assertNotEqual(done.returncode, 0)


if __name__ == "__main__":
    unittest.main()

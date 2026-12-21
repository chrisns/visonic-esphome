"""A build directory that does not exist yet: one make run builds what the suites need.

The objects of the generated settings table (tests/native/build/gen/full/visonic_map_table.cpp)
were found through vpath, and make looks a vpath directory up before the rule that writes the
table has run. On a clean tree `make test` stopped at "No rule to make target
.../riscv/visonic_map_table.o" and passed when run again; `noheap` had the same rule.

    python3 -B -m unittest discover -s tools/checkperf
"""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class FreshTree(unittest.TestCase):
    def test_the_generated_table_objects_build_in_one_run(self) -> None:
        build = Path(tempfile.mkdtemp(prefix="checkperf-fresh-"))
        self.addCleanup(shutil.rmtree, build, True)
        build.rmdir()  # make must create it, as on a clean tree
        env = {k: v for k, v in os.environ.items() if k not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES")}
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        goals = [f"{build}/riscv/visonic_map_table.o", f"{build}/noheap/visonic_map_table.o"]
        run = subprocess.run(["make", "-s", f"B={build}", *goals], cwd=ROOT, capture_output=True, text=True, env=env, check=False)
        self.assertEqual(run.returncode, 0, run.stderr[-600:])
        for goal in goals:
            self.assertTrue(Path(goal).is_file(), goal)


if __name__ == "__main__":
    unittest.main()

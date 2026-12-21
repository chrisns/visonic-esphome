"""Ruling R-33: the three-way differential of the frame readers is committed and current.

Run from the repo root:  python3 -B -m unittest discover -s tools/oracle/tests -t tools/oracle

tests/scenarios/parity/reader_diff.jsonl is what tools/oracle/reader_diff.py says today: a
change to the vectors, to the pinned pyvisonic or to the differential shows as a failure here,
and the ruling in ruling R-33 has to be looked at again.
"""

from __future__ import annotations

import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "oracle"))

import reader_diff  # noqa: E402


class ReaderDiff(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.result = reader_diff.run()

    def test_the_committed_table_is_what_the_differential_says_today(self) -> None:
        with open(reader_diff.OUT, encoding="utf-8") as f:
            committed = f.read()
        self.assertEqual(committed, "\n".join(reader_diff.lines(self.result)) + "\n")

    def test_pyvisonic_acknowledges_a_known_frame_whose_checksum_fails(self) -> None:
        """The evidence for the damaged-frame half of R-33: the master that runs live does."""
        reader = reader_diff.PyvisonicReader()
        good = bytes.fromhex("0dab03001e00312e31350000432a0a")  # the panel's keep-alive, standard checksum
        whole = reader_diff.PyvisonicReader()
        whole.feed(good, None)
        self.assertEqual(whole.frames, [good])
        bad = good[:-2] + bytes([good[-2] ^ 0x10]) + good[-1:]
        reader.feed(bad, None)
        self.assertEqual((reader.frames, reader.acked_bad), ([], [bad]))
        # Cut short, it is never completed, and nothing is acknowledged.
        cut = reader_diff.PyvisonicReader()
        cut.feed(good[:7], 0)
        cut.feed(bytes.fromhex("0d0243ba0a"), 2500)
        self.assertEqual((cut.acked_bad, cut.acked_unknown), ([], []))

    def test_pyvisonic_cannot_read_the_master_side_image_acknowledgements(self) -> None:
        """Why the one reader reads F4 07 and F4 10 as fixed 13-byte frames wherever it reads the
        master's bytes: pyvisonic's table has no entry for them (capture inventory G 2d)."""
        ack = bytes.fromhex("0df407000a000000000000430a")[:-2]
        reader = reader_diff.PyvisonicReader()
        reader.feed(ack + bytes([0x00, 0x0A]), None)
        self.assertEqual(reader.frames, [])

    def test_the_differential_covers_both_vector_files(self) -> None:
        totals = self.result["totals"]
        self.assertEqual(totals["uplink.vectors"], 773)       # codec_panel_reader
        self.assertGreater(totals["config.vectors"], 1300)     # frm_reader
        sides = {row["side"] for row in self.result["rows"]}
        self.assertEqual(sides, {"pyvisonic_only", "uplink_only", "config_only"})


if __name__ == "__main__":
    unittest.main()

"""The scanner's own tests: each encoding, planted in a real log line, must be found, and the
look-alikes that a log does hold (longer hex runs, counts, CRCs) must not be."""

from __future__ import annotations

import unittest

import scan

LINE = "[12:00:01][D][visonic:042]: a line that a firmware log could hold, with %s in it"


class EveryEncodingIsFound(unittest.TestCase):
    def test_each_planted_needle_is_found_under_its_own_name(self) -> None:
        patterns = scan.all_needles()
        self.assertGreater(len(patterns), 120)
        for name, value in scan.FIXTURES.items():
            for label, text in scan.encodings(name, value).items():
                hits = scan.scan(LINE % text, patterns)
                self.assertIn(label, [h[1] for h in hits], f"{label} ({text!r}) was not found")

    def test_a_clean_log_has_no_hit(self) -> None:
        clean = "\n".join([
            "[I][visonic.selftest:648]: gate self-test RESULT: PASS bytes=25584 tapped_crc32=18dabf3f max_tick_gap_ms=17",
            "[I][visonic:124]: build: mode=master zones=36 (generated code 56434f52) table=eea795f8",
            "[C][visonic:258]: Build secrets: download code set, user code set, panel id set",
            "frame 0D A5 00 04 ** ** 43 0A, 12345 bytes, id 0x1A2B3C4D",
        ])
        self.assertEqual(scan.scan(clean), [])

    # fixt: the host logger stamps each line with the wall clock. A line logged at 19:12:34
    # is not the user code 1234; the same digits in the line's own text still are.
    def test_the_clock_stamp_of_a_line_is_not_read(self) -> None:
        self.assertEqual(scan.scan("[19:12:34][I][visonic.master:070]: panel state: DISARMED"), [])
        self.assertEqual(scan.scan("[12:34:56.789][I][visonic:001]: boot"), [])
        hits = scan.scan("[19:12:34][I][visonic:001]: code 12:34")
        self.assertIn("user code: hex upper, colon", [h[1] for h in hits])


if __name__ == "__main__":
    unittest.main()

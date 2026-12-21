"""Self-tests of the wire-level pieces."""

from __future__ import annotations

import unittest

from mock_panel import images, wire


class Wire(unittest.TestCase):
    def test_checksum_forms(self) -> None:
        self.assertEqual(wire.frame(b"\x02").hex(), "0d02fd0a")
        self.assertEqual(wire.frame(b"\x02\x43").hex(), "0d0243ba0a")
        self.assertEqual(wire.frame(b"\x02\x43", plus_one=True).hex(), "0d0243bb0a")
        self.assertEqual(wire.frame(b"\x0f").hex(), "0d0ff00a")
        for payload in (b"\x00", b"\xff", bytes(range(40)), b"\xab\x03" + bytes(9) + b"\x43"):
            self.assertEqual(wire.checksum_plus_one(payload), (wire.checksum(payload) + 1) & 0xFF or 1)

    def test_image_crc(self) -> None:
        # The fixed frame the panel sends, quoted in a comment at py_types_receiving.py:82.
        self.assertEqual(wire.f4_frame(bytes([0xF4, 0x01, 0x00, 0x00, 0x00])).hex(), "0df401000000e4c00a")

    def test_reader_lengths(self) -> None:
        r = wire.MasterFrameReader()
        stream = (
            wire.frame(b"\x02") + wire.frame(b"\x02\x43") + wire.frame(b"\x0f")
            + wire.frame(bytes.fromhex("24 00 00 56 78 00 00 00 00 00 00"))
            + wire.frame(bytes.fromhex("3e 0a 02 80 00 b0 00 00 00 00 00"))          # holds 0a in the body
            + wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
            + wire.frame(bytes.fromhex("b0 01 17 07 01 ff 08 ff 02 0a 24 43"))        # 0a as a tag
            + wire.frame(bytes.fromhex("e1 01 00 43"))
            + wire.f4_frame(bytes.fromhex("f4 07 00 01 04 04 0a 0a 00"))              # 0a twice in the body
            + wire.frame(bytes.fromhex("3d 38 0a 01 01"))
        )
        frames = r.feed(stream)
        self.assertEqual([len(f.data) for f in frames], [4, 5, 4, 14, 14, 15, 15, 7, 13, 8])
        self.assertTrue(all(f.cs != wire.CS_BAD for f in frames))
        self.assertEqual((r.garbage, r.unknown), (0, 0))
        self.assertEqual(frames[3].start, 13)
        self.assertEqual(frames[-1].end, len(stream))

    def test_reader_split_and_noise(self) -> None:
        r = wire.MasterFrameReader()
        whole = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
        self.assertEqual(r.feed(b"\x55\xaa" + whole[:7]), [])
        got = r.feed(whole[7:] + b"\x00")
        self.assertEqual([f.data for f in got], [whole])
        self.assertEqual(r.garbage, 3)
        self.assertEqual(got[0].start, -7)

    def test_wrong_baud_reads_as_noise(self) -> None:
        frame = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
        for tx, rx in ((9600, 38400), (38400, 9600)):
            seen = wire.resample(frame, tx, rx)
            self.assertNotEqual(seen, frame)
            self.assertEqual(wire.MasterFrameReader().feed(seen), [])
            self.assertEqual(seen, wire.resample(frame, tx, rx))            # deterministic
        self.assertEqual(wire.resample(frame, 9600, 9600), frame)
        # A slow sender read fast gives a few values over and over, as the July tap shows.
        self.assertLessEqual(len(set(wire.resample(frame * 4, 9600, 38400))), 8)

    def test_byte_time(self) -> None:
        self.assertEqual(wire.byte_ns(9600), 1_042_000)
        self.assertEqual(wire.byte_ns(38400), 260_000)

    def test_synthetic_files(self) -> None:
        j = images.jpeg(420, 4, 0x0F, 1)
        self.assertEqual(len(j), 420)
        self.assertEqual((j[:2], j[-2:]), (b"\xff\xd8", b"\xff\xd9"))
        self.assertNotEqual(j, images.jpeg(420, 4, 0x0F, 2))
        w = images.wav(300, 4, 0x0F)
        self.assertEqual(len(w), 300)
        self.assertEqual((w[:4], w[8:12]), (b"RIFF", b"WAVE"))


if __name__ == "__main__":
    unittest.main()

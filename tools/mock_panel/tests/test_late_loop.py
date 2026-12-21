"""The byte order on the wire when the panel's event loop runs late.

Byte pacing hands each frame over in pieces, each at the moment its last byte would have
left a real UART. On a busy machine the loop can be woken after several of those moments
have passed. Every piece is then due at once, and the pieces must still leave in the order
of the frame. The stall gate judges the firmware on a CRC-32 of the stream, so a mock that
reorders two pieces fails a correct firmware with "the bytes differ".

The loop's clock is made coarse here (10 ms steps, as on a machine whose timers coalesce)
so that late pieces share one due time. That is the case asyncio's timer heap does not
keep in order.
"""

from __future__ import annotations

import asyncio
import unittest

from mock_panel import PanelConfig
from mock_panel.panel import TxFrame
from mock_panel.tcp_server import REC_DATA, MockPanelServer


class _Sink:
    """Stands in for the asyncio writer of the UART client: keeps every record written."""

    def __init__(self) -> None:
        self.records: list[bytes] = []

    def write(self, data: bytes) -> None:
        self.records.append(data)

    def is_closing(self) -> bool:
        return False

    def stream(self) -> bytes:
        out = b""
        for rec in self.records:
            self.assert_data(rec)
            out += rec[3:]
        return out

    @staticmethod
    def assert_data(rec: bytes) -> None:
        if rec[0] != REC_DATA or int.from_bytes(rec[1:3], "big") != len(rec) - 3:
            raise AssertionError(f"not one whole DATA record: {rec[:8].hex()}")


class LateLoop(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self) -> None:
        self.server = MockPanelServer(PanelConfig(), 0, 0, pace="byte")
        await self.server.start()
        self.sink = _Sink()
        self.server._writer = self.sink  # type: ignore[assignment]
        self.server.master_baud = 38400
        loop = asyncio.get_running_loop()
        real_time = loop.time
        self.addCleanup(setattr, loop, "time", real_time)
        loop.time = lambda: round(real_time(), 2)  # type: ignore[method-assign]

    async def asyncTearDown(self) -> None:
        self.server._writer = None
        await self.server.close()

    async def test_pieces_of_a_late_frame_leave_in_order(self) -> None:
        data = bytes(range(256)) * 4
        now = self.server.sched.now_ns()
        # The frame should have started a second ago: every piece is overdue.
        frame = TxFrame(data=data, note="late", baud=38400, start_ns=now - 1_000_000_000, end_ns=now - 700_000_000)
        self.server._frame_started(frame)
        await asyncio.sleep(0.15)
        self.assertEqual(len(self.sink.stream()), len(data))
        self.assertEqual(self.sink.stream(), data, "the pieces of one frame left out of order")

    async def test_frames_that_follow_each_other_keep_their_order(self) -> None:
        now = self.server.sched.now_ns()
        frames = []
        start = now - 2_000_000_000
        for n in range(8):
            data = bytes([n]) * 40 + bytes(range(40))
            end = start + len(data) * 260_417
            frames.append(TxFrame(data=data, note=f"f{n}", baud=38400, start_ns=start, end_ns=end))
            start = end
        for frame in frames:
            self.server._frame_started(frame)
        await asyncio.sleep(0.15)
        self.assertEqual(self.sink.stream(), b"".join(f.data for f in frames))


if __name__ == "__main__":
    unittest.main()

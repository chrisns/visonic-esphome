"""Self-test of the TCP server: loopback only, real time, a fraction of a second."""

from __future__ import annotations

import asyncio
import json
import os
import tempfile
import unittest

from mock_panel import PanelConfig, wire
from mock_panel.tcp_server import REC_BAUD, REC_DATA, REC_NOTE, MockPanelServer, record
from mock_panel.trace import read as read_trace

STATUS = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))


async def _records(reader: asyncio.StreamReader, quiet_s: float = 0.25) -> list[tuple[int, bytes]]:
    """Everything the server sends until it has been quiet for a while."""
    out = []
    while True:
        try:
            head = await asyncio.wait_for(reader.readexactly(3), quiet_s)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError):
            return out
        out.append((head[0], await reader.readexactly(int.from_bytes(head[1:], "big"))))


def _data(records: list[tuple[int, bytes]]) -> bytes:
    return b"".join(p for k, p in records if k == REC_DATA)


class Tcp(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self) -> None:
        self.tmp = tempfile.mkdtemp(prefix="mock_panel_test_")
        self.trace_path = os.path.join(self.tmp, "recording.jsonl")
        self.server = MockPanelServer(PanelConfig(), 0, 0, pace="byte", record_path=self.trace_path)
        await self.server.start()

    async def asyncTearDown(self) -> None:
        await self.server.close()
        if os.path.exists(self.trace_path):
            os.remove(self.trace_path)
        os.rmdir(self.tmp)

    async def _uart(self, baud: int = 9600) -> tuple[asyncio.StreamReader, asyncio.StreamWriter]:
        reader, writer = await asyncio.open_connection("127.0.0.1", self.server.uart_port)
        writer.write(record(REC_BAUD, baud.to_bytes(4, "big")))        # what the host adapter sends on connect
        await writer.drain()
        return reader, writer

    async def _control(self, *commands: str) -> list[dict]:
        reader, writer = await asyncio.open_connection("127.0.0.1", self.server.control_port)
        replies = []
        for command in commands:
            writer.write((command + "\n").encode())
            await writer.drain()
            replies.append(json.loads(await reader.readline()))
        writer.close()
        return replies

    async def test_binds_loopback_only(self) -> None:
        for srv in (self.server._uart, self.server._control):
            self.assertEqual({s.getsockname()[0] for s in srv.sockets}, {"127.0.0.1"})

    async def test_data_baud_and_control(self) -> None:
        reader, writer = await self._uart()
        writer.write(record(REC_DATA, STATUS))
        await writer.drain()
        got = await _records(reader)
        self.assertEqual(_data(got)[:5].hex(), "0d0243ba0a")
        self.assertEqual(_data(got)[5:7].hex(), "0da5")
        self.assertGreater(len(got), 2)                    # byte pacing: the frames arrive in pieces

        # The master moves to 38400 without telling the panel: what it sends is now noise.
        writer.write(record(REC_BAUD, (38400).to_bytes(4, "big")) + record(REC_DATA, STATUS))
        await writer.drain()
        self.assertEqual(await _records(reader), [])
        # And what the panel sends at 9600 arrives as noise too.
        (reply,) = await self._control("zone 2 open")
        self.assertTrue(reply["ok"])
        noise = _data(await _records(reader))
        self.assertTrue(noise)
        self.assertEqual(wire.MasterFrameReader().feed(noise), [])

        writer.write(record(REC_BAUD, (9600).to_bytes(4, "big")))
        await writer.drain()
        state, bad, _set = await self._control("state", "nonsense", "set exit_delay_s 7")
        self.assertEqual((state["ok"], state["open"], state["master_baud"], state["client"]), (True, "0200000000000000", 9600, True))
        self.assertFalse(bad["ok"])
        self.assertEqual(self.server.cfg.exit_delay_s, 7)
        writer.close()

    async def test_control_commands_for_zones_siren_and_enrolment(self) -> None:
        replies = await self._control("zone 9 add", "zone 9 open", "state", "zone 9 remove", "state")
        self.assertTrue(all(r["ok"] for r in replies), replies)
        self.assertEqual((replies[2]["open"], replies[4]["open"]), ("0001000000000000", "0000000000000000"))
        self.assertNotIn(9, self.server.panel.zones)
        quiet, _alarm, state, muted, after = await self._control("keypad mute", "alarm siren", "state", "keypad mute", "state")
        self.assertFalse(quiet["ok"])                                    # nothing was sounding
        self.assertEqual((state["alarm"], muted["ok"], after["alarm"]), ("siren", True, "none"))
        reader, writer = await self._uart()
        (asked,) = await self._control("enrol_request")
        self.assertTrue(asked["ok"])
        self.assertIn(wire.frame(bytes.fromhex("ab 0a 00 01 00 00 00 00 00 00 00 43"), plus_one=True), _data(await _records(reader)))
        (switch,) = await self._control("set command_when_not_enrolled deny")
        self.assertTrue(switch["ok"])
        self.assertEqual(self.server.cfg.command_when_not_enrolled, "deny")
        writer.write(record(REC_DATA, wire.frame(bytes.fromhex("a1 00 00 05 12 34 07 00 00 00 00 43"))))
        await writer.drain()
        self.assertEqual(_data(await _records(reader)).hex(), "0d08f70a")
        writer.close()

    async def test_set_takes_every_kind_of_switch_and_reset_forgets_zone_state(self) -> None:
        replies = await self._control(
            "set image_bad_crc 1:1 2:3", "set alarm_capture_zones 4 9", "set mute_classes ab b0",
            "set image_07_without_10 wait", "set bell_time_s 12.5", "zone 2 open", "reset", "state",
        )
        self.assertTrue(all(r["ok"] for r in replies), replies)
        self.assertEqual(replies[-1]["open"], "0000000000000000")        # the reset forgot the open zone
        cfg = self.server.cfg
        self.assertEqual(cfg.image_bad_crc, frozenset())                  # and the switches went back too
        await self._control("set image_bad_crc 1:1 2:3", "set alarm_capture_zones 4 9", "set mute_classes ab b0")
        cfg = self.server.cfg
        self.assertEqual(cfg.image_bad_crc, frozenset({(1, 1), (2, 3)}))
        self.assertEqual(cfg.alarm_capture_zones, (4, 9))
        self.assertEqual(cfg.mute_classes, frozenset({0xAB, 0xB0}))

    async def test_panel_outlives_the_client(self) -> None:
        reader, writer = await self._uart()
        writer.write(record(REC_DATA, wire.frame(bytes.fromhex("24 00 00 56 78 00 00 00 00 00 00"))))
        await writer.drain()
        await _records(reader)
        writer.close()
        await asyncio.sleep(0.05)
        (state,) = await self._control("state")
        self.assertEqual((state["session"], state["client"], state["status"]), ("24", False, 7))
        reader, writer = await self._uart()                # a new master finds the session still open
        writer.write(record(REC_DATA, wire.frame(b"\x0f")))
        await writer.drain()
        self.assertEqual(_data(await _records(reader)).hex(), "0d02fd0a")
        writer.close()

    async def test_second_client_and_bad_records_are_refused(self) -> None:
        reader, writer = await self._uart()
        reader2, writer2 = await asyncio.open_connection("127.0.0.1", self.server.uart_port)
        head = await reader2.readexactly(3)
        self.assertEqual(head[0], REC_NOTE)
        writer2.close()
        # A record type the mock does not know is skipped, and the link carries on.
        writer.write(record(0x55, b"x") + record(REC_DATA, STATUS))
        await writer.drain()
        self.assertEqual(_data(await _records(reader))[:5].hex(), "0d0243ba0a")
        self.assertEqual(self.server.skipped_records, 1)
        # A record longer than 1024 bytes is a protocol error: the mock closes the link.
        writer.write(bytes([REC_DATA]) + (2000).to_bytes(2, "big"))
        await writer.drain()
        self.assertEqual((await reader.read(3))[:1], bytes([REC_NOTE]))
        writer.close()

    async def test_a_baud_record_takes_effect_when_the_masters_transmit_has_drained(self) -> None:
        """core-contracts.md section 7, the one set_baud contract: a rate change never overtakes
        bytes handed over before it (core review, finding 7). 200 bytes at 9600 take 208 ms on
        the wire. A BAUD record written straight after them waits for them, and a DATA record
        after the BAUD goes at the new rate once they have left."""
        reader, writer = await self._uart()
        filler = bytes(200)                                     # not a frame: the panel never answers it
        writer.write(record(REC_DATA, filler) + record(REC_BAUD, (38400).to_bytes(4, "big")))
        await writer.drain()
        await asyncio.sleep(0.05)
        (early,) = await self._control("state")
        self.assertEqual(early["master_baud"], 9600)            # the 200 bytes are still on the wire
        await asyncio.sleep(0.3)
        (late,) = await self._control("state")
        self.assertEqual(late["master_baud"], 38400)
        self.assertEqual(self.server.counts.get("baud record while the transmit was busy"), 1)
        writer.close()
        await self.server.close()
        links = [o for o in read_trace(self.trace_path) if o.get("k") == "link" and o.get("ctl") == "baud"]
        self.assertEqual([o["baud"] for o in links], [9600, 38400])
        data = next(o for o in read_trace(self.trace_path) if o.get("ch") == "panel" and o.get("dir") == "tx" and "hex" in o)
        self.assertGreaterEqual(links[1]["t_us"] - data["t_us"], 200 * 10 * 1_000_000 // 9600 - 1000)

    async def test_data_before_any_baud_record_is_taken_at_9600(self) -> None:
        reader, writer = await asyncio.open_connection("127.0.0.1", self.server.uart_port)
        writer.write(record(REC_DATA, STATUS))
        await writer.drain()
        self.assertEqual(_data(await _records(reader))[:5].hex(), "0d0243ba0a")
        writer.close()

    async def test_recording(self) -> None:
        reader, writer = await self._uart()
        writer.write(record(REC_DATA, STATUS))
        await writer.drain()
        await _records(reader)
        writer.close()
        await self.server.close()
        lines = list(read_trace(self.trace_path))
        self.assertEqual((lines[0]["schema"], lines[0]["kind"]), (1, "recording"))
        frames = [o for o in lines if o.get("ch") == "panel" and "hex" in o]
        self.assertEqual([(o["dir"], o["hex"][:4]) for o in frames], [("tx", "0da2"), ("rx", "0d02"), ("rx", "0da5")])
        for o in lines:
            for value in o.values():
                self.assertIsInstance(value, (str, int, bool))


if __name__ == "__main__":
    unittest.main()

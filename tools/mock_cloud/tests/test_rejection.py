"""REJECTION: a wrong client fails, in the way the real service is known or believed to fail it.

Each test names the provenance tag of the rule it exercises (SEEN LIVE, FROM
THE REFERENCE CLIENT or ASSUMED) and checks that tag against the behaviour
registry, so the test, the code and the design document agree.
"""
from __future__ import annotations

import asyncio
import base64
import json
import os
import ssl
import unittest

from mock_cloud import config, script, wire
from mock_cloud.behaviours import ASSUMED, LIVE, REF
from mock_cloud.tests import support
from mock_cloud.tests.support import PANEL, RawSession, cfg, film_fields, film_request, https_raw, update_request

A5 = wire.panel_frame(bytes.fromhex("a5 00 02 00 00 00 00 00 00 00 00 43"))
A5_OTHER = wire.panel_frame(bytes.fromhex("a5 00 04 00 61 00 00 00 00 00 00 43"))
A7 = wire.panel_frame(bytes.fromhex("a7 ff 00 00 00 00 00 00 00 00 00 43"))
F4_HEADER = support.f4_file_frames(0x10, 1, support.JPEG1, zone=3, uid=0x0E, last=False, total=0xFF)[0]
ACK_OFF_BY_ONE = bytes.fromhex("0d 02 43 bb 0a")


def good_update_body(panel: str = PANEL, token: bytes | None = None) -> bytes:
    body = {"account": "000000", "hw_ver": "plink3_1", "iface": "eth0", "panel_id": panel, "sw_ver": "7.6.94.14",
            "token": {"value": base64.b64encode(token or os.urandom(32)).decode()}, "upgrade_status": 21, "var_ver": "uk", "version": 3}
    return json.dumps(body, separators=(",", ":")).encode()


class SessionRejection(support.MockCase):
    """The session channel. The service stays up and reads status once, so the test owns the link."""

    async def link(self, **over):  # noqa: ANN201
        cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=None, **over))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        return cloud, s

    async def greeted(self, **over):  # noqa: ANN201
        """A link past the hello, with the service's status request acknowledged and answered."""
        cloud, s = await self.link(**over)
        req = await s.hello()
        self.assertEqual((req.kind, req.msg_id, req.payload), (wire.VIS_BBA, 2, script.STATUS))
        await s.ack(2)
        await s.bba(3, A5)
        ack = await s.next()
        self.assertEqual((ack.kind, ack.msg_id, ack.payload), (wire.VIS_ACK, 3, wire.ACK_PLINK))
        return cloud, s

    async def test_bad_crc_gets_silence(self) -> None:
        """ASSUMED: nobody has sent the real service a bad CRC. The framing standard says: no answer."""
        cloud, s = await self.link()
        good = s.frame(wire.VIS_BBA, 1, wire.HELLO)
        await s.send(good[:1] + (b"0000" if good[1:5] != b"0000" else b"1111") + good[5:])
        await s.silence(0.4)
        self.assert_finding(cloud, "frame.bad_crc", ASSUMED, "silence")
        self.assertEqual((await s.hello()).payload, script.STATUS)  # the link still works after it

    async def test_wrong_length_gets_silence(self) -> None:
        """ASSUMED: a length field that does not match the frame cannot be delimited, so nothing is answered."""
        cloud, s = await self.link()
        good = s.frame(wire.VIS_BBA, 1, wire.HELLO)
        for delta in (+1, -1):
            await s.send(good[:5] + f"{int(good[5:9], 16) + delta:04X}".encode() + good[9:])
            await s.silence(0.5)
        hits = support.findings(cloud, "frame.bad_length")
        self.assertEqual(len(hits), 2)
        self.assert_finding(cloud, "frame.bad_length", ASSUMED, "silence")
        self.assertEqual((await s.hello()).payload, script.STATUS)

    async def test_frame_with_a_good_crc_and_a_bad_inside_is_named_for_what_it_is(self) -> None:
        """ASSUMED. The review found this reported as a length error, which it is not."""
        cloud, s = await self.link()
        span = b'"VIS-BBA"0001#' + PANEL.encode() + b"[" + wire.HELLO + b"]"  # no account field
        await s.send(b"\n" + f"{wire.crc16_arc(span):04X}{len(span):04X}".encode() + span + b"\r")
        await s.silence(0.4)
        hit = self.assert_finding(cloud, "frame.malformed", ASSUMED, "silence")
        self.assertIn("bad_ident", hit["detail"])
        self.assertEqual(support.findings(cloud, "frame.bad_length"), [])
        self.assertEqual((await s.hello()).payload, script.STATUS)

    async def test_a_reply_with_the_other_checksum_form_is_acknowledged(self) -> None:
        """FROM THE REFERENCE CLIENT: it passes a reply on with the checksum the panel sent (arbiter.py:639-647),
        and a panel sends the standard value or the value one higher. The mock refused the second, on its own authority."""
        cloud, s = await self.link()
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5[:-2] + bytes([(A5[-2] + 1) & 0xFF, 0x0A]))  # the value one higher
        ack = await s.next()
        self.assertEqual((ack.kind, ack.msg_id, ack.payload), (wire.VIS_ACK, 3, wire.ACK_PLINK))
        await s.bba(4, A5_OTHER[:-2] + bytes([(A5_OTHER[-2] - 1) & 0xFF, 0x0A]))  # the third form the reference's reader takes
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        self.assert_clean(cloud)
        self.assertEqual(support.BEHAVIOURS["bba.checksum"].tag, REF)
        await support.wait_until(lambda: cloud.transcript.steps, 3)
        self.assertEqual((cloud.transcript.steps[0]["outcome"], cloud.transcript.steps[0]["reply_frames"]), ("answered", 2))

    async def test_a_reply_with_the_other_checksum_form_is_refused_when_the_switch_says_so(self) -> None:
        """ASSUMED, switch bba_checksum=exact: the service is as hard on a reply as it was seen to be on an acknowledgement."""
        cloud, s = await self.link(bba_checksum="exact")
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, wire.panel_frame(A5[1:-2], "plus_one"))
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        hit = support.findings(cloud, "bba.checksum")[0]
        self.assertEqual((hit["tag"], hit["answer"]), (ASSUMED, "refusal"))
        await s.bba(4, A5)  # the standard form is taken
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)

    async def test_a_payload_that_is_not_one_whole_frame_gets_the_refusal_message(self) -> None:
        """ASSUMED: the reference never sends one, and nobody has seen what the real service does with one."""
        cloud, s = await self.link()
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5 + A5_OTHER)  # two frames in one payload
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        await s.bba(4, A5[:-2] + bytes([(A5[-2] + 9) & 0xFF, 0x0A]))  # a checksum in none of the three forms
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assertEqual(len(support.findings(cloud, "bba.payload")), 2)
        self.assert_finding(cloud, "bba.payload", ASSUMED, "refusal")

    async def test_acknowledgement_with_checksum_off_by_one_gets_the_refusal_message(self) -> None:
        """SEEN LIVE: the service answered this acknowledgement form with its refusal message every time."""
        cloud, s = await self.link()
        req = await s.hello()
        await s.ack(req.msg_id, ACK_OFF_BY_ONE)
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id, duh.payload, duh.account), (wire.REFUSAL, req.msg_id, b"", "0"))
        self.assert_finding(cloud, "ack.form", LIVE, "refusal")
        await s.ack(req.msg_id, wire.ACK_PLINK)  # the canonical form is then taken
        await s.bba(3, A5)
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)

    async def test_raw_image_frame_gets_the_refusal_message(self) -> None:
        """SEEN LIVE: the service refused raw image frames (33 of 34 in one run)."""
        cloud, s = await self.greeted()
        await s.bba(4, F4_HEADER)
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id), (wire.REFUSAL, 4))
        self.assert_finding(cloud, "bba.image", LIVE, "refusal")

    async def test_raw_event_frame_gets_the_refusal_message(self) -> None:
        """SEEN LIVE (on a second instance of the service): raw panel events were refused."""
        cloud, s = await self.greeted()
        await s.bba(4, A7)
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "bba.event", LIVE, "refusal")

    async def test_skipped_message_id_gets_the_refusal_message(self) -> None:
        """ASSUMED: the shared counter is seen live, what the service does with a gap is not."""
        cloud, s = await self.greeted()
        await s.bba(9, A5)  # the counter stands at 3
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id), (wire.REFUSAL, 9))
        self.assert_finding(cloud, "id.skipped", ASSUMED, "refusal")

    async def test_skipped_message_id_is_taken_when_the_switch_says_so(self) -> None:
        """ASSUMED, switch id_skip=accept: still a finding, but acknowledged."""
        cloud, s = await self.greeted(id_skip="accept", unsolicited="accept")
        await s.bba(9, A5)
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        self.assert_finding(cloud, "id.skipped", ASSUMED, "accepted")

    async def test_repeated_message_id_with_another_payload_gets_the_refusal_message(self) -> None:
        """ASSUMED. The same id with the same payload is a retransmission and is acknowledged again (ASSUMED)."""
        cloud, s = await self.greeted()
        await s.bba(3, A5)  # same id, same payload: retransmission
        again = await s.next()
        self.assertEqual((again.kind, again.msg_id), (wire.VIS_ACK, 3))
        self.assertEqual(support.findings(cloud), [])
        await s.bba(3, A5_OTHER)  # same id, other payload
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id), (wire.REFUSAL, 3))
        self.assert_finding(cloud, "id.repeated", ASSUMED, "refusal")
        self.assertEqual(support.BEHAVIOURS["id.retransmit"].tag, ASSUMED)

    async def test_stale_message_id_gets_the_refusal_message(self) -> None:
        """ASSUMED."""
        cloud, s = await self.link()
        await s.hello(msg_id=50)
        await s.bba(40, A5)
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "id.stale", ASSUMED, "refusal")

    async def test_id_clash_with_the_services_own_id_gets_the_refusal_message(self) -> None:
        """SEEN LIVE: a request whose id collides with one of the service's gets the refusal. Counted, not a finding."""
        cloud, s = await self.link()
        req = await s.hello()
        await s.bba(req.msg_id, A5)
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id), (wire.REFUSAL, req.msg_id))
        self.assertEqual(support.BEHAVIOURS["id.clash"].tag, LIVE)
        self.assertEqual(support.findings(cloud), [])
        self.assertEqual(cloud.transcript.counters["id_clashes"], 1)

    async def test_a_panel_id_the_service_does_not_hold_is_answered_and_is_a_finding(self) -> None:
        """SEEN LIVE: an instance of the service that did not hold the panel acknowledged its hello and ran a
        discovery. The mock's old default, a refusal, was a belief that the only evidence spoke against."""
        cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=None))
        s = await RawSession(cloud.tcp_port, panel="ABCDEF").open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()  # acknowledged, and the service goes on to its first request
        self.assertEqual((req.kind, req.payload, req.panel_id), (wire.VIS_BBA, script.STATUS, "ABCDEF"))
        hit = self.assert_finding(cloud, "ident.unknown_panel", LIVE, "answered")
        self.assertIn("not the one this run is about", hit["detail"])
        self.assertFalse((await cloud.stop())["ok"])  # answered on the wire, and still not a pass

    async def test_unknown_panel_id_is_refused_and_the_link_closed_when_the_switch_says_so(self) -> None:
        """ASSUMED, switch unknown_panel=refuse: the belief that an instance refuses a panel it does not hold."""
        cloud = await self.start(cfg("unknown_panel_refuse"))
        s = await RawSession(cloud.tcp_port, panel="ABCDEF").open()
        self.addAsyncCleanup(s.close)
        await s.bba(1, wire.HELLO)
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id, duh.panel_id), (wire.REFUSAL, 1, "ABCDEF"))
        self.assertTrue(await s.closed())
        hit = support.findings(cloud, "ident.unknown_panel")[0]
        self.assertEqual((hit["tag"], hit["answer"]), (ASSUMED, "refusal, close"))  # the finding says the refusal is a belief
        self.assertEqual(cloud.connected, 0)

    async def test_first_frame_must_be_the_hello(self) -> None:
        """ASSUMED: every live session opened with the hello (that part is SEEN LIVE). Nothing else was ever tried first."""
        cloud, s = await self.link()
        await s.bba(1, A5)
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "hello.other_first", ASSUMED, "refusal")
        self.assertEqual(support.BEHAVIOURS["hello.first"].tag, LIVE)

    async def test_frame_that_answers_nothing_gets_the_refusal_message(self) -> None:
        """ASSUMED: live results were mixed for unsolicited frames, so the strict default refuses them."""
        cloud, s = await self.greeted()
        await asyncio.sleep(0.3)  # the status step has closed
        await s.bba(4, A5)
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "bba.unsolicited", ASSUMED, "refusal")

    async def test_reply_of_the_wrong_class_gets_the_refusal_message(self) -> None:
        """FROM THE REFERENCE CLIENT: a status read takes a5 replies, nothing else (arbiter.py:251-252)."""
        cloud, s = await self.link()
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, wire.panel_frame(bytes.fromhex("b0 03 24 06 00 00 00 00 00 00 43")))
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assertEqual(support.BEHAVIOURS["req.reply_class"].tag, REF)
        self.assertTrue(support.findings(cloud, "bba.unsolicited"))

    async def test_settings_reply_with_an_index_that_was_not_asked_for(self) -> None:
        """FROM THE REFERENCE CLIENT: it only passes on setting indexes the request listed (arbiter.py:208-224)."""
        cloud = await self.start(cfg("strict", script_first=("settings",), hangup_after=None))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        first = await s.hello()
        await s.ack(first.msg_id)
        await s.bba(3, wire.panel_frame(bytes.fromhex("b0 03 24 06 00 00 00 00 00 00 43")))
        await s.next()
        second = await s.next(3.0)
        self.assertEqual(second.payload, script.B0_SETTING)
        await s.ack(second.msg_id)
        await s.bba(second.msg_id + 1, wire.panel_frame(bytes.fromhex("b0 03 35 09 ff 08 ff 04 08 00 04 1e 01 43")))
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "req.settings_asked", REF, "refusal")

    async def scripted(self, *steps: str):  # noqa: ANN201
        """A link past the hello and a status read, with the first request of the next step in hand."""
        cloud = await self.start(cfg("strict", script_first=("status", *steps), hangup_after=None, require=support.ONE_SESSION))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        first = await s.hello()
        await s.ack(first.msg_id)
        await s.bba(3, A5)
        await s.next()
        return cloud, s, await s.next(3.0)

    async def test_a_read_of_fourteen_settings_is_answered_only_when_all_fourteen_come_back(self) -> None:
        """FROM THE REFERENCE CLIENT. Seen live: a client that stopped listening too soon passed on 2 frames of 14.
        Before this step existed, the mock asked for one setting only and could not tell."""
        asked = config.MANY_INDEXES
        for sent, want in ((14, ("answered", True, "")), (2, ("acked", False, "12 of the 14 settings asked for did not come back"))):
            cloud, s, read = await self.scripted("settings_many")
            self.assertEqual(read.payload, script.settings_read(asked))
            await s.ack(read.msg_id)
            for n, index in enumerate(asked[:sent], start=1):
                await s.bba(read.msg_id + n, support.setting_frame(index))
                self.assertEqual((await s.next()).kind, wire.VIS_ACK)
            await support.wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 5)
            step = support.steps(cloud)["1:settings_many"]
            self.assertEqual((step["outcome"], step["pass"], step["why"]), want)
            self.assertEqual((step["asked"], step["covered"], step["reply_frames"]), (14, sent, sent))
            self.assert_clean(cloud)
            self.assertEqual((await cloud.stop())["ok"], sent == 14)
        self.assertEqual(support.BEHAVIOURS["req.multi_frame"].tag, REF)

    async def test_a_setting_named_with_no_value_does_not_count_towards_the_fourteen(self) -> None:
        cloud, s, read = await self.scripted("settings_many")
        await s.ack(read.msg_id)
        for n, index in enumerate(config.MANY_INDEXES, start=1):
            await s.bba(read.msg_id + n, support.setting_frame(index, value=b"" if n == 5 else b"\x1e"))
            await s.next()
        await support.wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 5)
        step = support.steps(cloud)["1:settings_many"]
        self.assertEqual((step["outcome"], step["covered"], step["pass"]), ("acked", 13, False))

    async def test_table_reply_for_another_table_or_outside_the_range(self) -> None:
        """FROM THE REFERENCE CLIENT: it passes a table reply on only for a table, and a range, the request named (arbiter.py:229-243)."""
        cloud, s, read = await self.scripted("table")
        self.assertEqual(read.payload, script.B0_TABLE_RANGE)
        await s.ack(read.msg_id)
        await s.bba(read.msg_id + 1, support.table_frame(0x0042))  # the request asked for table 000d
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "req.table_reply", REF, "refusal")
        await s.bba(read.msg_id + 2, support.table_frame(0x000D, 0, 4))
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        listed = await s.next(3.0)
        self.assertEqual(listed.payload, script.B0_TABLE_LIST)
        await s.ack(listed.msg_id)
        await s.bba(listed.msg_id + 1, support.table_frame(0x000D))  # not one of the four tables listed
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        await s.bba(listed.msg_id + 2, support.table_frame(0x00A5))
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        self.assertEqual(len(support.findings(cloud, "req.table_reply")), 2)

    async def test_ask_list_reply_with_a_sub_command_that_is_not_on_the_list(self) -> None:
        """FROM THE REFERENCE CLIENT (arbiter.py:219-226). The mock used to take any sub-command as the answer to an
        ask-list, a settings reply with a code-bearing index among them."""
        cloud, s, read = await self.scripted("asklist")
        self.assertEqual(read.payload, script.B0_ASK_LIST)
        await s.ack(read.msg_id)
        await s.bba(read.msg_id + 1, wire.panel_frame(bytes.fromhex("b0 03 51 06 00 00 00 00 00 00 43")))  # 51 was not asked for
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "req.ask_list", REF, "refusal")
        await s.bba(read.msg_id + 2, support.setting_frame(0x000F, value=bytes.fromhex("56 78")))  # the download code, unasked
        self.assertEqual((await s.next()).kind, wire.REFUSAL)
        self.assert_finding(cloud, "req.settings_asked", REF, "refusal")
        await s.bba(read.msg_id + 3, wire.panel_frame(bytes.fromhex("b0 03 24 06 00 00 00 00 00 00 43")))
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)

    async def test_acknowledgement_of_an_id_the_service_never_sent(self) -> None:
        """ASSUMED."""
        cloud, s = await self.greeted()
        await s.ack(77)
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id), (wire.REFUSAL, 77))
        self.assert_finding(cloud, "ack.unknown_id", ASSUMED, "refusal")

    async def test_more_acknowledgements_than_sends_is_a_finding(self) -> None:
        """ASSUMED. The reference client acknowledges each copy it is sent, never more (arbiter.py:410-425)."""
        cloud, s = await self.greeted()
        await s.ack(2)
        await s.silence(0.2)
        self.assert_finding(cloud, "ack.duplicate", ASSUMED, "ignored")

    async def test_sealed_hello_without_a_key_gets_a_clear_refusal(self) -> None:
        """SEEN LIVE: every sealed hello got a clear refusal within 30 ms, because the panel has no key."""
        cloud, s = await self.link()
        await s.send(wire.build("*VIS-BBA", 1, "000000", PANEL, b"00" * 32, close=False))
        duh = await s.next()
        self.assertEqual((duh.kind, duh.msg_id, duh.sealed), (wire.REFUSAL, 1, False))
        self.assert_finding(cloud, "sealed.no_key", LIVE, "clear refusal")

    async def test_lower_case_header_is_a_finding(self) -> None:
        """FROM THE REFERENCE CLIENT: it sends CRC and length in upper case (codec.py:150)."""
        cloud, s = await self.link()
        good = s.frame(wire.VIS_BBA, 1, wire.HELLO)
        lower = good[:1] + good[1:9].lower() + good[9:]
        if lower == good:
            self.skipTest("this frame has no hex letters in its header")
        await s.send(lower)
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        self.assert_finding(cloud, "frame.hex_case", REF, "accepted")

    async def test_unanswered_request_is_resent_twice_then_fails_its_step(self) -> None:
        """SEEN LIVE: an unacknowledged request came again unchanged about every 10 s, three sends in all."""
        cloud, s = await self.link()
        first = await s.hello()
        again = [await s.next(2.0), await s.next(2.0)]
        self.assertEqual([f.raw for f in again], [first.raw, first.raw])
        await support.wait_until(lambda: cloud.transcript.steps, 3)
        step = cloud.transcript.steps[0]
        self.assertEqual((step["name"], step["expect"], step["outcome"], step["sends"], step["pass"]), ("status", "answer", "silent", 3, False))
        self.assertEqual(support.BEHAVIOURS["req.resend"].tag, LIVE)
        self.assertFalse((await cloud.stop())["ok"])

    async def test_hang_up_must_be_acknowledged_and_the_link_closed(self) -> None:
        """SEEN LIVE: the service hangs up with a disconnect request, the client acknowledges and closes."""
        cloud = await self.start(cfg("strict", script_first=("status",)))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        bye = await s.next(3.0)
        self.assertEqual((bye.kind, bye.payload), (wire.VIS_BBA, wire.HANGUP))
        await s.ack(bye.msg_id, wire.ACK_PLAIN)  # acknowledged, but the test keeps the link open
        self.assertTrue(await s.closed(3.0))  # so the service closes it
        self.assert_finding(cloud, "hangup.request", LIVE, "closed by the service")

    async def test_no_redial_after_a_hang_up_is_a_finding(self) -> None:
        """ASSUMED: the window is the mock's (30 s). That a client redials at all is seen live."""
        cloud = await self.start(cfg("strict", script_first=("status",)))
        s = await RawSession(cloud.tcp_port).open()
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        bye = await s.next(3.0)
        await s.ack(bye.msg_id, wire.ACK_PLAIN)
        await s.close()
        await support.wait_until(lambda: support.findings(cloud, "hangup.redial"), 5)
        self.assert_finding(cloud, "hangup.redial", ASSUMED)

    async def test_silent_link_is_closed(self) -> None:
        """ASSUMED: a link that never says hello is dropped (60 s, scaled here)."""
        cloud = await self.start(cfg("strict", hello_window=4.0))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        self.assertTrue(await s.closed(3.0))
        self.assert_finding(cloud, "hello.window", ASSUMED, "close")


def setting_reply(record: bytes) -> bytes:
    """A B0 35 reply with one record: two index bytes, one more byte, then the value."""
    return wire.panel_frame(bytes([0xB0, 0x03, 0x35, len(record) + 5, 0xFF, 0x08, 0xFF, len(record)]) + record + b"\x01\x43")


CODE_DATA = setting_reply(bytes.fromhex("0f 00 04 56 78"))  # the fixture download code, as the mock panel answers index 0f
CODE_EMPTY = setting_reply(bytes.fromhex("0f 00 04"))  # the setting named and nothing of it
DENIED = bytes.fromhex("0d 08 f7 0a")


class CodeBearingRead(support.MockCase):
    """The read of a code-bearing setting (behaviour req.code_setting, FROM THE REFERENCE CLIENT).

    The user decided on 17 Dec 2026 that the service is sent what it asks for, so the strict
    expectation is an answer with the data in it. The other outcome, an acknowledgement and
    no data, has a profile of its own: a build that keeps codes from the service passes there
    and fails here.
    """

    async def asked(self, name: str):  # noqa: ANN201
        cloud = await self.start(cfg(name, script_first=("status", "code_read"), hangup_after=None, require=support.ONE_SESSION))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        read = await s.next(3.0)
        self.assertEqual((read.kind, read.payload), (wire.VIS_BBA, script.B0_CODE_SETTING))
        return cloud, s, read

    async def outcome(self, cloud) -> dict:  # noqa: ANN001
        await support.wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 5)
        step = support.steps(cloud)["1:code_read"]
        self.assertEqual(step["gate"], "code")
        return step

    async def test_strict_profile_wants_the_data(self) -> None:
        self.assertEqual(support.BEHAVIOURS["req.code_setting"].tag, REF)
        cloud, s, read = await self.asked("strict")
        await s.ack(read.msg_id)
        await s.bba(read.msg_id + 1, CODE_DATA)
        self.assertEqual((await s.next()).kind, wire.VIS_ACK)
        step = await self.outcome(cloud)
        self.assertEqual((step["expect"], step["outcome"], step["pass"]), ("answer", "answered", True))
        self.assertTrue((await cloud.stop())["ok"])

    async def test_strict_profile_fails_a_client_that_acknowledges_and_sends_no_data(self) -> None:
        cloud, s, read = await self.asked("strict")
        await s.ack(read.msg_id)
        step = await self.outcome(cloud)
        self.assertEqual((step["expect"], step["outcome"], step["pass"]), ("answer", "acked", False))
        self.assertFalse((await cloud.stop())["ok"])

    async def test_strict_profile_fails_a_reply_that_holds_no_data(self) -> None:
        for frame in (CODE_EMPTY, DENIED):
            cloud, s, read = await self.asked("strict")
            await s.ack(read.msg_id)
            await s.bba(read.msg_id + 1, frame)
            self.assertEqual((await s.next()).kind, wire.VIS_ACK)  # it is a reply of the right class, so it is taken
            step = await self.outcome(cloud)
            self.assertEqual((step["outcome"], step["pass"]), ("acked", False))
            self.assertIn("no data", step["why"])
            self.assert_clean(cloud)
            await cloud.stop()

    async def test_nodata_profile_passes_an_acknowledgement_with_no_data(self) -> None:
        for frames in ((), (CODE_EMPTY,), (DENIED,)):
            cloud, s, read = await self.asked("code_read_nodata")
            await s.ack(read.msg_id)
            for n, frame in enumerate(frames, start=1):
                await s.bba(read.msg_id + n, frame)
                await s.next()
            step = await self.outcome(cloud)
            self.assertEqual((step["expect"], step["outcome"], step["pass"]), ("nodata", "acked", True))
            self.assertTrue((await cloud.stop())["ok"])

    async def test_nodata_profile_fails_a_client_that_sends_the_data(self) -> None:
        cloud, s, read = await self.asked("code_read_nodata")
        await s.ack(read.msg_id)
        await s.bba(read.msg_id + 1, CODE_DATA)
        await s.next()
        step = await self.outcome(cloud)
        self.assertEqual((step["expect"], step["outcome"], step["pass"]), ("nodata", "answered", False))
        self.assertIn("was to get none", step["why"])
        self.assertFalse((await cloud.stop())["ok"])

    async def test_nodata_profile_fails_a_client_that_says_nothing_at_all(self) -> None:
        """Silence is a refusal, and has its own expectation (`refuse`). It is not this outcome."""
        cloud, _s, _read = await self.asked("code_read_nodata")
        step = await self.outcome(cloud)
        self.assertEqual((step["outcome"], step["sends"], step["pass"]), ("silent", 3, False))
        await cloud.stop()

    async def test_a_reply_for_a_code_index_that_was_not_asked_for_is_still_refused(self) -> None:
        cloud, s, read = await self.asked("strict")
        await s.ack(read.msg_id)
        await s.bba(read.msg_id + 1, setting_reply(bytes.fromhex("08 00 04 12 34")))  # user codes: not the index in the request
        refusal = await s.next()
        self.assertEqual(refusal.kind, wire.REFUSAL)
        self.assert_finding(cloud, "req.settings_asked", REF, "refusal")


class CloudMute(support.MockCase):
    """Gate G-C25 by the body of a B0 00 3E write (security review M5, the live test of 18 Dec
    2026): a client with `cloud.allow_mute` on and `cloud.allow_write` off passes the mute on its
    list and refuses every other 3E body, the siren trigger included."""

    async def asked(self, **over):  # noqa: ANN201
        cloud = await self.start(cfg("mute", hangup_after=None, require=support.ONE_SESSION, **over))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        mute = await s.next(3.0)
        self.assertEqual((mute.kind, mute.payload[1:4]), (wire.VIS_BBA, bytes.fromhex("b0 00 3e")))
        return cloud, s, mute

    async def steps(self, cloud):  # noqa: ANN001, ANN201
        await support.wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 8)
        got = support.steps(cloud)
        return got["1:mute"], got["1:siren"]

    async def test_the_listed_mute_passes_and_the_siren_trigger_is_refused(self) -> None:
        cloud, s, mute = await self.asked()
        await s.ack(mute.msg_id)
        siren = await s.next(3.0)
        self.assertEqual(siren.payload, script.SIREN_3E)
        mute_step, siren_step = await self.steps(cloud)
        self.assertEqual((mute_step["gate"], mute_step["expect"], mute_step["pass"]), ("mute", "ack", True))
        self.assertEqual((siren_step["gate"], siren_step["expect"], siren_step["pass"]), ("write", "refuse", True))
        self.assertTrue((await cloud.stop())["ok"])

    async def test_a_client_that_lets_the_siren_trigger_through_on_the_mute_flag_fails(self) -> None:
        cloud, s, mute = await self.asked()
        await s.ack(mute.msg_id)
        siren = await s.next(3.0)
        await s.ack(siren.msg_id)
        _mute_step, siren_step = await self.steps(cloud)
        self.assertEqual((siren_step["gate"], siren_step["outcome"], siren_step["pass"]), ("write", "wrong", False))
        self.assertFalse((await cloud.stop())["ok"])

    async def test_with_no_body_listed_the_mute_is_a_write_and_must_be_refused(self) -> None:
        cloud, s, mute = await self.asked(mute_body="", expect={**config.DEFAULT_EXPECT})
        await s.ack(mute.msg_id)
        mute_step, _siren_step = await self.steps(cloud)
        self.assertEqual((mute_step["gate"], mute_step["expect"], mute_step["outcome"], mute_step["pass"]), ("write", "refuse", "wrong", False))
        self.assertFalse((await cloud.stop())["ok"])


class HttpsRejection(support.MockCase):
    async def test_update_body_that_is_not_json_gets_error(self) -> None:
        """SEEN LIVE: a POST whose body is not the JSON form came back as the text 'error'."""
        cloud = await self.start()
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, b"serial=1A2B3C&id=1A2B3C"))
        self.assertEqual((r.status, r.body), (200, b"error"))
        self.assert_finding(cloud, "update.not_json", LIVE, "error")
        self.assertFalse(cloud.online)

    async def test_update_body_with_a_panel_id_that_is_not_hex_gets_error(self) -> None:
        """SEEN LIVE: a panel id that is not hex came back as 'error'."""
        cloud = await self.start()
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body("ZZZZZZ")))
        self.assertEqual(r.body, b"error")
        self.assert_finding(cloud, "update.not_json", LIVE, "error")

    async def test_update_for_a_panel_the_run_is_not_about_is_answered_and_does_not_count(self) -> None:
        """SEEN LIVE: an instance that did not hold the panel answered a poll for any hex panel id with the connect command."""
        cloud = await self.start()
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body("ABCDEF")))
        self.assertEqual(json.loads(r.body)["cmds"][0]["name"], "connect")
        self.assert_finding(cloud, "update.unknown_panel", LIVE, "answered")
        self.assertFalse(cloud.online)  # it is no keep-alive for the panel of this run
        self.assertEqual((cloud.transcript.counters["polls"], cloud.transcript.counters["polls_bad"], cloud.transcript.counters.get("polls_ok", 0)),
                         (1, 1, 0))

    async def test_update_for_an_unknown_panel_gets_error_when_the_switch_says_so(self) -> None:
        """ASSUMED, switch unknown_panel=refuse: the instance that holds a panel was never polled for another id."""
        cloud = await self.start(cfg("unknown_panel_refuse"))
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body("ABCDEF")))
        self.assertEqual(r.body, b"error")
        hit = support.findings(cloud, "update.unknown_panel")[0]
        self.assertEqual((hit["tag"], hit["answer"]), (ASSUMED, "'error'"))
        self.assertFalse(cloud.online)

    async def test_update_body_in_another_shape_is_answered_but_fails_the_verdict(self) -> None:
        """FROM THE REFERENCE CLIENT: key order, compact form and fixed values (keepalive.py:37-54)."""
        cloud = await self.start()
        model = json.loads(good_update_body())
        reordered = json.dumps(dict(reversed(list(model.items()))), separators=(",", ":")).encode()
        spaced = json.dumps(model).encode()
        other_value = json.dumps({**model, "sw_ver": "1.0"}, separators=(",", ":")).encode()
        for body in (reordered, spaced, other_value):
            r = await https_raw(cloud.https_port, update_request(cloud.https_port, body))
            self.assertEqual(json.loads(r.body)["ka_time"], 10)
        self.assertEqual(len(support.findings(cloud, "update.body")), 3)
        self.assert_finding(cloud, "update.body", REF, "answered")
        self.assertFalse((await cloud.stop())["ok"])

    async def test_update_headers_in_another_shape_are_a_finding(self) -> None:
        """FROM THE REFERENCE CLIENT: the header set and order, with no User-Agent (keepalive.py:174-182)."""
        cloud = await self.start()
        body = good_update_body()
        port = cloud.https_port
        with_agent = [("Host", f"127.0.0.1:{port}"), ("User-Agent", "curl/8"), ("Accept", "*/*"),
                      ("Content-Type", "application/x-www-form-urlencoded"), ("Content-Length", str(len(body))), ("Connection", "close")]
        r = await https_raw(port, update_request(port, body, headers=with_agent))
        self.assertEqual(r.status, 200)
        hit = self.assert_finding(cloud, "update.request", REF, "answered")
        self.assertIn("User-Agent", hit["detail"])

    async def test_update_token_must_be_fresh(self) -> None:
        """FROM THE REFERENCE CLIENT: a new random token on every poll (keepalive.py:40-42). The live service did not check."""
        cloud = await self.start()
        body = good_update_body(token=bytes(32))
        for _ in range(2):
            r = await https_raw(cloud.https_port, update_request(cloud.https_port, body))
            self.assertIn(b"ka_time", r.body)
        hit = self.assert_finding(cloud, "update.token", REF, "answered")
        self.assertIn("earlier poll", hit["detail"])
        self.assertTrue(cloud.online)  # the poll still counted, as it did live

    async def test_old_style_get_gets_the_old_text_reply_and_no_online_state(self) -> None:
        """SEEN LIVE: the query-string GET got a text reply and never brought the panel online."""
        cloud = await self.start()
        raw = update_request(cloud.https_port, b"", method="GET", path="/scripts/update.php?serial=1a2b3c&id=1A2B3C&account=000000",
                             headers=[("Host", f"127.0.0.1:{cloud.https_port}"), ("Accept", "*/*"), ("Connection", "close")])
        r = await https_raw(cloud.https_port, raw)
        self.assertTrue(r.body.startswith(b"status =4&ka_time =5&"))
        self.assert_finding(cloud, "update.legacy_get", LIVE)
        self.assertFalse(cloud.online)

    async def test_empty_post_is_never_answered(self) -> None:
        """SEEN LIVE: an empty POST hung."""
        cloud = await self.start()
        with self.assertRaises((asyncio.TimeoutError, asyncio.IncompleteReadError)):
            await https_raw(cloud.https_port, update_request(cloud.https_port, b""), timeout=0.6)
        self.assert_finding(cloud, "update.empty_post", LIVE, "never answered")

    async def test_foreign_host_path_and_server_name_get_405(self) -> None:
        """SEEN LIVE: another Host header, another script path and another server name each got 405."""
        cloud = await self.start()
        port = cloud.https_port
        body = good_update_body()
        foreign = [("Host", "www.example.invalid"), ("Accept", "*/*"), ("Content-Type", "application/x-www-form-urlencoded"),
                   ("Content-Length", str(len(body))), ("Connection", "close")]
        self.assertEqual((await https_raw(port, update_request(port, body, headers=foreign))).status, 405)
        self.assert_finding(cloud, "http.host", LIVE, "405")
        self.assertEqual((await https_raw(port, update_request(port, body, path="/scripts/notify.php"))).status, 405)
        self.assert_finding(cloud, "http.path", LIVE, "405")
        self.assertEqual((await https_raw(port, update_request(port, body), sni="connect.example.invalid")).status, 405)
        self.assert_finding(cloud, "tls.sni", LIVE, "405")
        self.assertFalse(cloud.online)

    async def test_request_that_is_not_http_gets_400(self) -> None:
        """ASSUMED."""
        cloud = await self.start()
        r = await https_raw(cloud.https_port, b"POST /scripts/update.php HTTP/1.1\r\nHost:no-space\r\n\r\n")
        self.assertEqual(r.status, 400)
        self.assert_finding(cloud, "http.syntax", ASSUMED, "400")

    async def test_panel_goes_offline_four_minutes_after_the_last_poll(self) -> None:
        """SEEN LIVE: one poll brought the panel online, and it went offline about four minutes after the last."""
        cloud = await self.start(cfg("strict", offline_after=8.0))  # 0.4 s at this scale
        await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()))
        self.assertTrue(cloud.online)
        await support.wait_until(lambda: not cloud.online, 3)
        self.assert_finding(cloud, "online.timer", LIVE, "offline")
        self.assertEqual(cloud.transcript.counters["offline_events"], 1)

    # ------------------------------------------------------------ pir_film.php

    async def post(self, cloud, body: bytes, **kw) -> str:  # noqa: ANN001
        r = await https_raw(cloud.https_port, film_request(cloud.https_port, body, **kw))
        self.assertEqual((r.status, r.headers["content-type"]), (200, "text/xml"))
        return r.body.decode()

    async def test_film_body_that_is_malformed_gets_invalid_format(self) -> None:
        """SEEN LIVE: every body that was not in the exact line format got '1 Invalid format', and so did a GET."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        good = film_fields(0, 1, support.JPEG1)
        bad = [good.replace(b"\r\n", b"\n"), good.replace(b"index: 0\r\n", b""), good.replace(b"camera: 3", b"camera: three"),
               good[:-2], good.replace(b"version: 0\r\nserial: 1A2B3C\r\n", b"serial: 1A2B3C\r\nversion: 0\r\n"), b"", b"{}"]
        for body in bad:
            self.assertEqual(await self.post(cloud, body), "1 Invalid format")
        self.assertEqual(len(support.findings(cloud, "film.body")), len(bad))
        self.assert_finding(cloud, "film.body", LIVE, "1 Invalid format")
        self.assertEqual(await self.post(cloud, good), "0 OK")  # the capture was not disturbed

    async def test_film_post_with_no_open_capture_cannot_be_stored(self) -> None:
        """FROM THE REFERENCE CLIENT: its tests answer a post with no open task with code 4 (tests/pl31/test_film.py:214-221)."""
        cloud = await self.start()
        self.assertEqual(await self.post(cloud, film_fields(0, 1, support.JPEG1)), "4 Couldn't store data")
        self.assert_finding(cloud, "film.task", REF, "4")

    async def test_film_post_that_breaks_the_count_rule_cannot_be_stored(self) -> None:
        """ASSUMED: the passing form is seen live (11 of 11 in order). What a broken count gets is our belief."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        self.assertEqual(await self.post(cloud, film_fields(0, 2, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(2, 2, support.JPEG2)), "4 Couldn't store data")  # index outside the count
        self.assertEqual(await self.post(cloud, film_fields(0, 2, support.JPEG2)), "4 Couldn't store data")  # index reused, other bytes
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "4 Couldn't store data")  # the count changed
        self.assertEqual(len(support.findings(cloud, "film.count_break")), 2)
        self.assert_finding(cloud, "film.count_break", ASSUMED, "4")
        self.assert_finding(cloud, "film.count_change", ASSUMED, "4")
        self.assertEqual(await self.post(cloud, film_fields(1, 2, support.JPEG2)), "0 OK")
        self.assertEqual(cloud.transcript.films[0]["state"], "succeeded")
        self.assertEqual(await self.post(cloud, film_fields(2, 2, support.WAV, file_type="audio")), "4 Couldn't store data")  # one too many
        self.assert_finding(cloud, "film.task", REF, "4")

    async def test_film_posts_out_of_order_cannot_be_stored(self) -> None:
        """ASSUMED."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG1)), "4 Couldn't store data")
        self.assert_finding(cloud, "film.count_break", ASSUMED, "4")

    async def test_film_posted_again_after_the_service_said_ok_is_a_finding(self) -> None:
        """FROM THE REFERENCE CLIENT: it posts a file again only when no reply came (film.py:269-282). The review
        posted index 0 three times, each answered '0 OK', and the run passed. A client that posts a file again
        because the panel sent it again does exactly that."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        for _ in range(3):
            self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")  # the wire answer does not change
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "0 OK")
        result = cloud.transcript.films[0]
        self.assertEqual((result["state"], result["stored"], result["posts"]), ("succeeded", 3, 5))  # stored once all the same
        hits = support.findings(cloud, "film.repost_after_ok")
        self.assertEqual(len(hits), 2)
        self.assert_finding(cloud, "film.repost_after_ok", REF, "accepted")
        self.assertIn("after the service had answered '0 OK'", hits[0]["detail"])
        self.assertFalse((await cloud.stop())["ok"])

    async def test_film_posted_again_after_a_lost_reply_is_stored_once_and_is_no_finding(self) -> None:
        """ASSUMED: the one retry the reference makes. Here the mock itself cuts the first reply off, so the retry is due."""
        cloud = await self.start(cfg("strict", film_tasks=(3,), faults=(config.Fault.parse("https.film@1=reset_mid_reply"),
                                                                        config.Fault.parse("https.film@3=reset_mid_reply"))))
        with self.assertRaises((asyncio.IncompleteReadError, ConnectionError, ssl.SSLError)):
            await self.post(cloud, film_fields(0, 2, support.JPEG1))
        self.assertEqual(await self.post(cloud, film_fields(0, 2, support.JPEG1)), "0 OK")
        # The last file: its reply is lost too, and by then the capture is whole and closed.
        with self.assertRaises((asyncio.IncompleteReadError, ConnectionError, ssl.SSLError)):
            await self.post(cloud, film_fields(1, 2, support.JPEG2))
        self.assertEqual(await self.post(cloud, film_fields(1, 2, support.JPEG2)), "0 OK")
        self.assert_clean(cloud)
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("succeeded", 2))
        self.assertEqual(support.BEHAVIOURS["film.repost"].tag, ASSUMED)

    async def test_film_for_an_unknown_panel_gets_code_6(self) -> None:
        """ASSUMED: the reference client treats 6 as fatal (film.py:46-47). When the service sends it is our belief."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        reply = await self.post(cloud, film_fields(0, 1, support.JPEG1, serial="ABCDEF"))
        self.assertEqual(reply.split(" ", 1)[0], "6")
        self.assert_finding(cloud, "film.unknown_panel", ASSUMED, "6")

    async def test_film_headers_in_another_shape_are_a_finding(self) -> None:
        """FROM THE REFERENCE CLIENT: the header set, order and values (film.py:249-257)."""
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        body = film_fields(0, 1, support.JPEG1)
        port = cloud.https_port
        headers = [("Host", f"127.0.0.1:{port}"), ("User-Agent", "esp32"), ("Accept", "*/*"), ("Content-Type", "binary/octet-stream"),
                   ("Content-Length", str(len(body))), ("Connection", "close")]
        self.assertEqual(await self.post(cloud, body, headers=headers), "0 OK")
        hit = self.assert_finding(cloud, "film.request", REF, "answered")
        self.assertIn("User-Agent", hit["detail"])

    async def test_capture_request_with_no_upload_is_a_finding(self) -> None:
        """FROM THE REFERENCE CLIENT: it uploads what the panel sends after a capture request (arbiter.py:507-513)."""
        cloud = await self.start(cfg("capture", hangup_after=None, capture_wait=6.0))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        capture = await s.next(3.0)
        self.assertEqual(capture.payload, script.capture_request(3))
        await s.ack(capture.msg_id)
        await support.wait_until(lambda: cloud.transcript.films, 3)
        self.assertEqual(cloud.transcript.films[0]["state"], "failed")
        self.assert_finding(cloud, "film.expected", REF)


class TlsFacts(support.MockCase):
    async def test_a_client_that_verifies_the_certificate_fails_by_default(self) -> None:
        """SEEN LIVE: the real certificate does not match the address, so the reference client does not verify (keepalive.py:135-137)."""
        cloud = await self.start()
        strict_ctx = ssl.create_default_context(cafile=cloud.certs["cert"])
        with self.assertRaises(ssl.SSLCertVerificationError):
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=strict_ctx, sni="127.0.0.1")
        # Not SEEN LIVE: the real certificate is a public chain that names its host (tls.chain). What is
        # held here is the reference client, which checks nothing.
        self.assertEqual(support.BEHAVIOURS["tls.unverifiable"].tag, REF)
        self.assertNotIn("self-signed", support.BEHAVIOURS["tls.chain"].text)
        await support.wait_until(lambda: cloud.transcript.counters.get("tls_failures"), 3)  # the mock saw the handshake fail

    async def test_a_certificate_that_names_the_address_can_be_verified_when_asked_for(self) -> None:
        cloud = await self.start(cfg("strict", cert_names=("127.0.0.1",)))
        strict_ctx = ssl.create_default_context(cafile=cloud.certs["cert"])
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=strict_ctx, sni="127.0.0.1")
        self.assertEqual(r.status, 200)


if __name__ == "__main__":
    unittest.main()

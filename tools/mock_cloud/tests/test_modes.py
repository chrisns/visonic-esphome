"""Film switches, fault and timing modes, TLS offers, the sealed variant, the transcript and the command line."""
from __future__ import annotations

import asyncio
import json
import os
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import unittest

from mock_cloud import PROFILES, config, net, sealed, wire
from mock_cloud.behaviours import ASSUMED, LIVE, REF
from mock_cloud.tests import support
from mock_cloud.tests.support import (NO_SESSION, ONE_SESSION, PANEL, RawSession, cfg, client_context, film_fields, film_request, https_raw,
                                      read_reply, update_request, wait_until)
from mock_cloud.tests.test_rejection import A5, good_update_body


def film_cfg(name: str = "capture", **over):  # noqa: ANN201
    """A capture profile for a test that posts files by hand: a capture is open from the start, and no session and no poll are asked for."""
    over.setdefault("film_tasks", (3,))
    over.setdefault("require", {"hellos_min": 0, "scripts_min": 0, **support.NO_POLLS})
    return cfg(name, **over)


class FilmSwitches(support.MockCase):
    """The unknowns of streaming camera files. Every row here is ASSUMED."""

    async def post(self, cloud, body: bytes, **kw) -> str:  # noqa: ANN001
        return (await https_raw(cloud.https_port, film_request(cloud.https_port, body, **kw))).body.decode()

    async def test_count_ahead_is_accepted_by_default_as_todays_upload_needs(self) -> None:
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        self.assertEqual(await self.post(cloud, film_fields(0, 11, support.JPEG1)), "0 OK")  # 11 declared, 1 held
        self.assert_clean(cloud)
        self.assertEqual(support.BEHAVIOURS["film.count_ahead"].tag, ASSUMED)

    async def test_count_ahead_refused_takes_only_a_running_count(self) -> None:
        cloud = await self.start(cfg("film_count_ahead_reject", film_tasks=(3,), film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "4 Couldn't store data")
        self.assert_finding(cloud, "film.count_ahead", ASSUMED, "4")
        for i, data in enumerate((support.JPEG1, support.JPEG2)):  # a running count: 1, then 2
            self.assertEqual(await self.post(cloud, film_fields(i, i + 1, data)), "0 OK")
        await wait_until(lambda: cloud.transcript.films, 3)  # the capture ends when it goes quiet
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("succeeded", 2))

    async def test_short_capture_fails_by_default(self) -> None:
        cloud = await self.start(cfg("strict", film_tasks=(3,), film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "0 OK")
        await wait_until(lambda: cloud.transcript.films, 3)
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"], cloud.transcript.films[0]["declared"]), ("failed", 2, 3))
        self.assert_finding(cloud, "film.short", ASSUMED, "capture failed")
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "4 Couldn't store data")  # too late
        self.assertFalse((await cloud.stop())["ok"])

    async def test_short_capture_is_kept_when_the_switch_says_so(self) -> None:
        cloud = await self.start(film_cfg("film_short_accept", film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        await wait_until(lambda: cloud.transcript.films, 3)
        self.assertEqual(cloud.transcript.films[0]["state"], "partial")
        self.assert_clean(cloud)
        self.assertTrue((await cloud.stop())["ok"])

    async def test_count_may_change_when_the_switch_says_so(self) -> None:
        cloud = await self.start(cfg("film_count_change_accept", film_tasks=(3,)))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 2, support.JPEG2)), "0 OK")  # the count dropped to what exists
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["declared"]), ("succeeded", 2))
        self.assert_clean(cloud)

    async def test_pause_longer_than_the_gap_limit_ends_the_capture(self) -> None:
        cloud = await self.start(cfg("film_gap_10", film_tasks=(3,)))  # 0.5 s at this scale
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        await asyncio.sleep(0.7)
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "4 Couldn't store data")
        self.assert_finding(cloud, "film.gap", ASSUMED, "4")
        self.assertEqual(cloud.transcript.films[0]["state"], "failed")

    async def test_same_bytes_under_two_indexes_are_stored_as_two_files_by_default(self) -> None:
        """What the firmware sends for a lost picture: the next good picture under the lost index, then under its own."""
        cloud = await self.start(film_cfg())
        self.assertEqual(await self.post(cloud, film_fields(0, 4, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 4, support.JPEG2)), "0 OK")  # stands in for the lost picture
        self.assertEqual(await self.post(cloud, film_fields(2, 4, support.JPEG2)), "0 OK")  # the same picture in its own place
        self.assertEqual(await self.post(cloud, film_fields(3, 4, support.WAV, file_type="audio")), "0 OK")
        result = cloud.transcript.films[0]
        self.assertEqual((result["state"], result["declared"], result["stored"], result["images"], result["posts"]), ("succeeded", 4, 4, 3, 4))
        notes = [ln for ln in cloud.transcript.lines if ln.get("event") == "same_bytes"]
        self.assertEqual([(n["index"], n["same_as"]) for n in notes], [(2, 1)])
        self.assert_clean(cloud)
        self.assertEqual(support.BEHAVIOURS["film.same_bytes"].tag, ASSUMED)
        self.assertTrue((await cloud.stop())["ok"])

    async def test_same_bytes_under_two_indexes_are_refused_when_the_switch_says_so(self) -> None:
        cloud = await self.start(cfg("film_same_bytes_reject", film_tasks=(3,), film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 4, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 4, support.JPEG2)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(2, 4, support.JPEG2)), "4 Couldn't store data")
        hit = self.assert_finding(cloud, "film.same_bytes", ASSUMED, "4")
        self.assertIn("index 2 has the bytes of index 1", hit["detail"])
        self.assertEqual(len(support.findings(cloud)), 1)
        # The place is still free: other bytes are taken there, and the capture can still be completed.
        self.assertEqual(await self.post(cloud, film_fields(2, 4, support.JPEG1 + b"\x00")), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(3, 4, support.WAV, file_type="audio")), "0 OK")
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("succeeded", 4))
        self.assertFalse((await cloud.stop())["ok"])  # the refused post is a finding, so the run fails

    async def test_a_capture_left_short_by_a_refused_twin_fails(self) -> None:
        """With the twin refused the client has nothing else for that place, so the count is never met."""
        cloud = await self.start(cfg("film_same_bytes_reject", film_tasks=(3,), film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG1)), "4 Couldn't store data")
        await wait_until(lambda: cloud.transcript.films, 3)
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("failed", 1))
        self.assertEqual(sorted(f["rule"] for f in support.findings(cloud)), ["film.same_bytes", "film.short"])

    # ------------------------------------------------------------ the same index twice (unknown U13)

    async def lost_then_again(self, name: str, **over):  # noqa: ANN201
        """Index 0 is stored and its reply cut off by the mock, so the client's retry is due. Returns the retry's reply."""
        cloud = await self.start(film_cfg(name, faults=(config.Fault.parse("https.film@1=reset_mid_reply"),), film_end_idle=4.0, **over))
        with self.assertRaises((asyncio.IncompleteReadError, ConnectionError, ssl.SSLError)):
            await self.post(cloud, film_fields(0, 3, support.JPEG1))
        return cloud, await self.post(cloud, film_fields(0, 3, support.JPEG1))

    async def test_a_retry_after_a_lost_reply_is_stored_once_by_default(self) -> None:
        cloud, reply = await self.lost_then_again("capture")
        self.assertEqual(reply, "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "0 OK")
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"], cloud.transcript.films[0]["posts"]), ("succeeded", 3, 4))
        self.assert_clean(cloud)
        self.assertTrue((await cloud.stop())["ok"])

    async def test_a_retry_after_a_lost_reply_is_refused_when_the_switch_says_so(self) -> None:
        """The other belief about U13: the service will not take an index twice. Today's client then loses the capture."""
        cloud, reply = await self.lost_then_again("film_repost_reject")
        self.assertEqual(reply, "4 Couldn't store data")
        hit = self.assert_finding(cloud, "film.repost", ASSUMED, "4")
        self.assertIn("index 0 posted again", hit["detail"])
        await wait_until(lambda: cloud.transcript.films, 3)  # a client that stops at the fatal reply leaves the capture short
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("failed", 1))
        self.assertFalse((await cloud.stop())["ok"])

    async def test_a_retry_after_a_lost_reply_is_counted_twice_when_the_switch_says_so(self) -> None:
        """The third belief: the service stores the retry as one more file, so its count is reached one file early."""
        cloud, reply = await self.lost_then_again("film_repost_twice")
        self.assertEqual(reply, "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "0 OK")  # the service now counts three of three
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"]), ("succeeded", 3))
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "4 Couldn't store data")  # the real last file
        self.assert_finding(cloud, "film.task", REF, "4")
        self.assertFalse((await cloud.stop())["ok"])

    async def test_a_resent_file_posted_again_fails_every_value_of_the_switch(self) -> None:
        """Scenario FS-03 got wrong: the panel sends a file again and the client posts it again, though the service
        had answered '0 OK'. That is a finding whatever the service is believed to do with it."""
        for name, replies in (("capture", ["0 OK", "0 OK"]), ("film_streamed", ["0 OK", "0 OK"]), ("film_repost_reject", ["0 OK", "4 Couldn't store data"]),
                              ("film_repost_twice", ["0 OK", "0 OK"])):
            cloud = await self.start(film_cfg(name))
            got = [await self.post(cloud, film_fields(0, 3, support.JPEG1)) for _ in range(2)]
            self.assertEqual(got, replies, name)
            hit = self.assert_finding(cloud, "film.repost_after_ok", REF)
            self.assertIn("after the service had answered '0 OK'", hit["detail"])
            self.assertFalse((await cloud.stop())["ok"], name)

    # ------------------------------------------------------------ the pace of an upload (unknown U1)

    async def stream(self, cloud, pause: float, files=None) -> list[str]:  # noqa: ANN001
        """A client that posts each file as it completes: one file, a pause, the next."""
        files = files or [(support.JPEG1, "image"), (support.JPEG2, "image"), (support.WAV, "audio")]
        out = []
        for i, (data, kind) in enumerate(files):
            if i:
                await asyncio.sleep(pause)
            out.append(await self.post(cloud, film_fields(i, len(files), data, file_type=kind)))
        return out

    async def test_a_streamed_upload_does_not_pass_the_strict_default(self) -> None:
        """The one upload seen live came in a burst after the capture had ended. Files 40 s apart, the pace of a
        panel that resends, are answered as before, and the run fails: nobody has seen the real service take them."""
        for name in ("strict", "capture"):
            cloud = await self.start(film_cfg(name, require=NO_SESSION if name == "strict" else {"hellos_min": 0, "scripts_min": 0, **support.NO_POLLS}))
            self.assertEqual(await self.stream(cloud, 40 * support.FAST), ["0 OK"] * 3, name)  # the wire answer is unchanged
            result = cloud.transcript.films[0]
            self.assertEqual((result["state"], result["stored"], result["pace"]), ("succeeded", 3, "streamed"), name)
            self.assertGreaterEqual(result["longest_gap_s"], 39)
            hits = support.findings(cloud, "film.pace")
            self.assertEqual(len(hits), 2, name)
            self.assertEqual((hits[0]["tag"], hits[0]["answer"]), (REF, "accepted"))
            summary = await cloud.stop()
            self.assertFalse(summary["ok"], name)
            self.assertEqual(self.unmet(cloud), ["findings_max"], name)

    async def test_a_streamed_upload_passes_the_profile_that_states_the_assumption(self) -> None:
        cloud = await self.start(film_cfg("film_streamed"))
        self.assertEqual(await self.stream(cloud, 40 * support.FAST), ["0 OK"] * 3)
        self.assertEqual(cloud.transcript.films[0]["pace"], "streamed")  # the verdict still says which form it saw
        self.assert_clean(cloud)
        self.assertTrue((await cloud.stop())["ok"])
        self.assertIn("ASSUMED", PROFILES["film_streamed"][0])

    async def test_the_profile_for_the_seen_regime_fails_when_that_regime_never_happened(self) -> None:
        """The panel seen live sends every file three times, about 37 s apart, so a streamed upload has pauses of
        well over a minute. The profile asks for one such pause: with the panel in its kind mode the run is not
        about that regime at all, and it must not pass as if it were."""
        slow = await self.start(film_cfg("streaming_as_seen"))
        self.assertEqual(await self.stream(slow, 110 * support.FAST), ["0 OK"] * 3)
        self.assertTrue((await slow.stop())["ok"], self.unmet(slow))
        kind = await self.start(film_cfg("streaming_as_seen"))
        self.assertEqual(await self.stream(kind, 6 * support.FAST), ["0 OK"] * 3)
        self.assertFalse((await kind.stop())["ok"])
        self.assertEqual(self.unmet(kind), ["film_gap_min_s"])
        twice = await self.start(film_cfg("streaming_as_seen"))  # a client that posts the panel's second send of a file
        self.assertEqual(await self.post(twice, film_fields(0, 2, support.JPEG1)), "0 OK")
        await asyncio.sleep(37 * support.FAST)
        self.assertEqual(await self.post(twice, film_fields(0, 2, support.JPEG1)), "0 OK")
        await asyncio.sleep(75 * support.FAST)
        self.assertEqual(await self.post(twice, film_fields(1, 2, support.WAV, file_type="audio")), "0 OK")
        self.assertFalse((await twice.stop())["ok"])
        self.assertEqual([f["rule"] for f in support.findings(twice)], ["film.repost_after_ok"])

    async def test_todays_burst_passes_the_strict_default_with_one_retry_in_it(self) -> None:
        """The longest pause today's client can leave: a post that runs into its 20 s limit, then 2 s, then the retry."""
        cloud = await self.start(film_cfg("capture"))
        self.assertEqual(await self.stream(cloud, 22 * support.FAST), ["0 OK"] * 3)
        self.assertEqual(cloud.transcript.films[0]["pace"], "burst")
        self.assert_clean(cloud)
        self.assertTrue((await cloud.stop())["ok"])

    async def test_a_capture_open_too_long_is_closed_when_the_switch_says_so(self) -> None:
        """Unknown U1, the life of the open task. Off by default: nothing shows the real service has such a limit."""
        cloud = await self.start(film_cfg("film_task_life_600", film_task_life=20.0))  # 1 s at this scale
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        await asyncio.sleep(1.2)
        self.assertEqual(cloud.transcript.films[0]["state"], "failed")  # the service gave up on it by itself
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "4 Couldn't store data")
        self.assert_finding(cloud, "film.task_life", ASSUMED, "capture closed")
        self.assertFalse((await cloud.stop())["ok"])
        # The same client against the default: no limit, the late file is taken.
        plain = await self.start(film_cfg("film_streamed"))
        self.assertEqual(await self.post(plain, film_fields(0, 2, support.JPEG1)), "0 OK")
        await asyncio.sleep(1.2)
        self.assertEqual(await self.post(plain, film_fields(1, 2, support.JPEG2)), "0 OK")
        self.assert_clean(plain)
        self.assertTrue((await plain.stop())["ok"])

    async def test_a_capture_that_takes_too_long_from_its_first_post_is_closed_when_the_switch_says_so(self) -> None:
        """Unknown U1, a limit from the first file. Off by default."""
        cloud = await self.start(film_cfg("film_span_120", film_span_max=20.0, film_task_life=0.0))
        await asyncio.sleep(1.2)  # the wait before the first post does not count: the span starts there
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(1, 3, support.JPEG2)), "0 OK")
        await asyncio.sleep(1.2)
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "4 Couldn't store data")
        self.assertEqual(cloud.transcript.films[0]["state"], "failed")
        self.assert_finding(cloud, "film.span", ASSUMED, "capture closed")
        self.assertEqual(support.BEHAVIOURS["film.span"].default, "no limit")

    async def test_a_pause_of_any_length_is_taken_when_no_limit_is_set(self) -> None:
        """The other value of film_gap_max, film_span_max and film_task_life: none of them set."""
        cloud = await self.start(film_cfg("film_streamed"))
        self.assertEqual((cloud.cfg.film_gap_max, cloud.cfg.film_span_max, cloud.cfg.film_task_life), (0.0, 0.0, 0.0))
        self.assertEqual(await self.stream(cloud, 100 * support.FAST, [(support.JPEG1, "image"), (support.WAV, "audio")]), ["0 OK"] * 2)
        self.assert_clean(cloud)

    # ------------------------------------------------------------ an index left out (unknown U3, option A)

    async def test_an_index_left_out_is_refused_by_default_and_taken_when_the_switch_says_so(self) -> None:
        cloud = await self.start(film_cfg("capture", film_end_idle=4.0))
        self.assertEqual(await self.post(cloud, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(cloud, film_fields(2, 3, support.WAV, file_type="audio")), "4 Couldn't store data")
        self.assert_finding(cloud, "film.count_break", ASSUMED, "4")
        other = await self.start(film_cfg("film_index_gap_accept", film_end_idle=4.0))
        self.assertEqual(await self.post(other, film_fields(0, 3, support.JPEG1)), "0 OK")
        self.assertEqual(await self.post(other, film_fields(2, 3, support.WAV, file_type="audio")), "0 OK")  # index 1 never comes
        await wait_until(lambda: other.transcript.films, 3)
        self.assertEqual((other.transcript.films[0]["state"], other.transcript.films[0]["stored"]), ("failed", 2))
        self.assertEqual([f["rule"] for f in support.findings(other)], ["film.short"])  # taken, and then the capture is short
        late = await self.start(film_cfg("film_index_gap_accept"))  # and the place can still be filled later
        for index, data, kind in ((0, support.JPEG1, "image"), (2, support.WAV, "audio"), (1, support.JPEG2, "image")):
            self.assertEqual(await self.post(late, film_fields(index, 3, data, file_type=kind)), "0 OK")
        self.assertEqual(late.transcript.films[0]["state"], "succeeded")
        self.assert_clean(late)

    def test_every_cloud_side_unknown_of_the_streaming_design_has_a_switch_with_two_values(self) -> None:
        """docs/design/film-streaming.md section 12 lists the unknowns. Each one the cloud can settle has a setting here,
        and each setting has a profile for its other value, so that both outcomes can be run."""
        doc = (support.REPO / "docs/design/film-streaming.md").read_text(encoding="utf-8")
        unknowns = {"U1": ("film_gap_max", "film_span_max", "film_pace"), "U2": ("film_short",), "U3": ("film_same_bytes", "film_index_gap"),
                    "U4": ("film_conn",), "U13": ("film_repost",), "U14": ("film_task_life",)}
        base = cfg("capture")
        for unknown, settings in unknowns.items():
            self.assertIn(f"| {unknown} |", doc, f"{unknown} is no longer in the streaming design")
            for setting in settings:
                others = [name for name, (_text, over) in PROFILES.items() if over.get(setting, getattr(base, setting)) != getattr(base, setting)]
                self.assertTrue(others, f"{unknown}: no profile sets {setting} to its other value")
        cloud_side = [line.split("|")[1].strip() for line in doc.splitlines() if line.startswith("| U") and line.rstrip().endswith("| cloud |")]
        self.assertEqual(sorted(cloud_side), sorted(unknowns), "the list of unknowns only the cloud can settle has changed")

    async def test_connection_is_closed_after_each_reply_by_default(self) -> None:
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        port = cloud.https_port
        reader, writer = await support.dial("127.0.0.1", port, ssl=client_context())
        writer.write(film_request(port, film_fields(0, 2, support.JPEG1), connection="keep-alive"))
        first = await read_reply(reader)
        self.assertEqual((first.body, first.headers["connection"]), (b"0 OK", "close"))
        writer.write(film_request(port, film_fields(1, 2, support.JPEG2), connection="keep-alive"))
        self.assertEqual(await asyncio.wait_for(reader.read(), 3), b"")  # the second post got no reply: the service had closed
        writer.close()
        self.assert_finding(cloud, "film.request", REF, "answered")
        self.assertEqual(support.BEHAVIOURS["film.conn"].tag, ASSUMED)

    async def test_one_connection_carries_several_posts_when_the_switch_says_so(self) -> None:
        cloud = await self.start(cfg("film_reuse", film_tasks=(3,), film_reuse_idle=6.0))
        port = cloud.https_port
        reader, writer = await support.dial("127.0.0.1", port, ssl=client_context())
        for i, (data, kind) in enumerate(((support.JPEG1, "image"), (support.JPEG2, "image"), (support.WAV, "audio"))):
            writer.write(film_request(port, film_fields(i, 3, data, file_type=kind), connection="keep-alive"))
            reply = await read_reply(reader)
            self.assertEqual((reply.body, reply.headers["connection"]), (b"0 OK", "keep-alive"))
        self.assertEqual(cloud.transcript.films[0]["state"], "succeeded")
        self.assertEqual(await asyncio.wait_for(reader.read(), 3), b"")  # an idle connection is closed after film_reuse_idle
        writer.close()
        self.assert_clean(cloud)
        self.assertEqual(cloud.transcript.counters["https_connections"], 1)


class Faults(support.MockCase):
    async def test_session_port_refuses_when_the_profile_says_so(self) -> None:
        cloud = await self.start(cfg("tcp_refuse"))
        with self.assertRaises(ConnectionRefusedError):
            await support.dial("127.0.0.1", cloud.tcp_port)
        cloud2 = await self.start(cfg("https_refuse"))
        with self.assertRaises(ConnectionRefusedError):
            await support.dial("127.0.0.1", cloud2.https_port)

    async def test_session_reset_drop_and_stall(self) -> None:
        cloud = await self.start(cfg("strict", faults=(config.Fault.parse("tcp@1=reset"), config.Fault.parse("tcp@2=drop:2"),
                                                       config.Fault.parse("tcp@3=stall:10"), config.Fault.parse("tcp@4=reset_mid_reply"))))
        s = await RawSession(cloud.tcp_port).open()  # 1: reset
        with self.assertRaises((ConnectionError, AssertionError)):
            await s.bba(1, wire.HELLO)
            await s.next(1.0)
        await s.close()
        s = await RawSession(cloud.tcp_port).open()  # 2: read, nothing sent, closed
        await s.bba(1, wire.HELLO)
        self.assertTrue(await s.closed(2.0))
        self.assertEqual(s.frames, [])
        await s.close()
        s = await RawSession(cloud.tcp_port).open()  # 3: stalls 0.5 s, then carries on
        t0 = time.monotonic()
        await s.bba(1, wire.HELLO)
        await s.silence(0.3)
        ack = await s.next(2.0)
        self.assertEqual(ack.kind, wire.VIS_ACK)
        self.assertGreaterEqual(time.monotonic() - t0, 0.45)
        await s.close()
        reader, writer = await support.dial("127.0.0.1", cloud.tcp_port)  # 4: half an acknowledgement, then a reset
        writer.write(wire.build(wire.VIS_BBA, 1, "000000", PANEL, wire.HELLO))
        got = b""
        try:
            while chunk := await asyncio.wait_for(reader.read(100), 2.0):
                got += chunk
        except ConnectionError:
            pass
        writer.close()
        whole = wire.build(wire.VIS_ACK, 1, "0", PANEL, wire.ACK_PLAIN)
        self.assertEqual(got, whole[:len(whole) // 2])
        self.assertEqual(cloud.transcript.counters["faults_applied"], 4)

    async def test_https_reset_drop_slow_handshake_and_wrong_certificate(self) -> None:
        cloud = await self.start(cfg("strict", faults=(config.Fault.parse("https@1=reset"), config.Fault.parse("https@2=drop"),
                                                       config.Fault.parse("https@3=slow_handshake:10"), config.Fault.parse("https@4=wrong_cert"))))
        port, body = cloud.https_port, good_update_body()
        for _ in range(2):  # 1: reset, 2: closed before the handshake
            with self.assertRaises((ConnectionError, ssl.SSLError, asyncio.IncompleteReadError, OSError)):
                await https_raw(port, update_request(port, body), timeout=2.0)
        t0 = time.monotonic()  # 3: the handshake starts 0.5 s late, then all is normal
        r = await https_raw(port, update_request(port, body))
        self.assertGreaterEqual(time.monotonic() - t0, 0.45)
        self.assertEqual(json.loads(r.body)["version"], 3)
        reader, writer = await support.dial("127.0.0.1", port, ssl=client_context())  # 4: the second certificate
        import hashlib  # noqa: PLC0415

        served = hashlib.sha256(writer.get_extra_info("ssl_object").getpeercert(binary_form=True)).hexdigest()
        writer.close()
        ready = cloud.ready_line()
        self.assertEqual(served, ready["second_cert_sha256"])
        self.assertNotEqual(served, ready["cert_sha256"])
        pinned = ssl.create_default_context(cafile=cloud.certs["cert"])  # a client pinned to the served certificate
        pinned.check_hostname = False
        r = await https_raw(port, update_request(port, good_update_body()), ctx=pinned)  # 5: no fault, the pin holds
        self.assertEqual(r.status, 200)

    async def test_a_pinned_client_fails_on_the_wrong_certificate(self) -> None:
        cloud = await self.start(cfg("https_wrong_cert"))
        pinned = ssl.create_default_context(cafile=cloud.certs["cert"])
        pinned.check_hostname = False
        with self.assertRaises(ssl.SSLCertVerificationError):
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=pinned)

    async def test_reply_faults(self) -> None:
        faults = tuple(config.Fault.parse(t) for t in ("https.update@1=bad_json", "https.update@2=oversize", "https.update@3=status_500",
                                                         "https.update@4=chunked", "https.update@5=stall_reply:10",
                                                         "https.update@6=reset_mid_reply", "https.update@7=stall_reply:inf"))
        cloud = await self.start(cfg("strict", faults=faults))
        port = cloud.https_port

        async def poll(**kw):  # noqa: ANN202
            return await https_raw(port, update_request(port, good_update_body()), **kw)

        r = await poll()
        with self.assertRaises(ValueError):
            json.loads(r.body)
        r = await poll()
        self.assertEqual((len(r.body), r.headers["content-length"]), (200000, "200000"))
        self.assertEqual((await poll()).status, 500)
        reader, writer = await support.dial("127.0.0.1", port, ssl=client_context())
        writer.write(update_request(port, good_update_body()))
        raw = await asyncio.wait_for(reader.read(), 3)
        writer.close()
        self.assertIn(b"Transfer-Encoding: chunked\r\n", raw)
        self.assertTrue(raw.endswith(b"0\r\n\r\n"))
        t0 = time.monotonic()
        self.assertEqual((await poll()).status, 200)
        self.assertGreaterEqual(time.monotonic() - t0, 0.45)
        with self.assertRaises((asyncio.IncompleteReadError, ConnectionError, ssl.SSLError)):
            await poll()
        with self.assertRaises(asyncio.TimeoutError):
            await poll(timeout=0.5)
        self.assert_clean(cloud)  # faults are the mock's doing, never a finding against the client


class ReferenceClientUnderFaults(support.ReferenceCase):
    """The real reference client against the fault and timing profiles."""

    async def test_keepalive_survives_bad_replies(self) -> None:
        from pl31.keepalive import UpdateKeepAlive  # noqa: PLC0415

        faults = tuple(config.Fault.parse(t) for t in ("https.update@1=bad_json", "https.update@2=oversize", "https.update@3=status_500",
                                                         "https.update@4=chunked", "https.update@5=reset_mid_reply", "https@6=reset"))
        cloud = await self.start(self.cfg("strict", faults=faults))
        ka = UpdateKeepAlive(f"https://127.0.0.1:{cloud.https_port}/scripts/update.php", PANEL, timeout=3.0)
        results = [await ka.poll_once() for _ in range(7)]
        self.assertEqual([r is None for r in results], [True, True, True, False, True, True, False])
        self.assertEqual(results[3]["ka_time"], 10)  # the chunked reply was read
        self.assert_clean(cloud)

    async def test_keepalive_gives_up_on_a_stalled_reply_and_on_a_late_handshake(self) -> None:
        from pl31.keepalive import UpdateKeepAlive  # noqa: PLC0415

        cloud = await self.start(self.cfg("strict", time_scale=1.0, faults=(config.Fault.parse("https.update@1=stall_reply:inf"),
                                                                             config.Fault.parse("https@2=slow_handshake:1.5"),
                                                                             config.Fault.parse("https@3=slow_handshake:0.3"))))
        ka = UpdateKeepAlive(f"https://127.0.0.1:{cloud.https_port}/scripts/update.php", PANEL, timeout=0.8)
        self.assertIsNone(await ka.poll_once())  # never answered
        self.assertIsNone(await ka.poll_once())  # handshake later than the client waits
        self.assertIsNotNone(await ka.poll_once())  # a short delay is ridden out
        self.assertEqual(ka.failures, 0)

    async def test_film_upload_retries_through_a_reset_and_is_stored_once(self) -> None:
        from pl31.film import FilmUploader  # noqa: PLC0415

        cloud = await self.start(self.cfg("strict", film_tasks=(3,), faults=(config.Fault.parse("https.film@2=reset_mid_reply"),)))
        up = FilmUploader(f"https://127.0.0.1:{cloud.https_port}/scripts/pir_film.php", PANEL, retry_delay=0.05)
        replies = await up.upload(0x03, [("image", support.JPEG1), ("image", support.JPEG2), ("audio", support.WAV)])
        await up.stop()
        self.assertEqual(replies, ["0 OK"] * 3)  # file 1 was stored, its reply was lost, the retry was taken as the same file
        self.assertEqual((cloud.transcript.films[0]["state"], cloud.transcript.films[0]["stored"], cloud.transcript.films[0]["posts"]), ("succeeded", 3, 4))
        self.assert_clean(cloud)

    async def test_film_upload_stops_at_a_fatal_reply(self) -> None:
        from pl31.film import FilmUploader  # noqa: PLC0415

        cloud = await self.start(self.cfg("strict"))  # no capture open
        up = FilmUploader(f"https://127.0.0.1:{cloud.https_port}/scripts/pir_film.php", PANEL, retry_delay=0.05)
        replies = await up.upload(0x03, [("image", support.JPEG1), ("image", support.JPEG2)])
        await up.stop()
        self.assertEqual(replies, ["4 Couldn't store data"])
        self.assertEqual(cloud.transcript.counters["film_posts"], 1)

    async def test_burst_fills_the_clients_queue_and_every_request_is_answered_in_the_end(self) -> None:
        cloud = await self.start(self.cfg("burst", hangup_after=None))
        _session, uplink, *_ = await self.client(cloud)
        await wait_until(lambda: [ln for ln in cloud.transcript.lines if ln.get("event") == "burst"], 30)
        await wait_until(cloud.met, 30)  # the keep-alive's second poll comes 10 s after its first
        note = [ln for ln in cloud.transcript.lines if ln.get("event") == "burst"][0]
        self.assertEqual((note["sent"], note["acked_total"], note["answered"]), (6, 6, 6))
        # the client takes one in flight and two queued (arbiter.py:324, :439-441); the rest wait for the resend
        self.assertTrue(1 <= note["acked_first_pass"] < 6, note)
        self.assertGreaterEqual(cloud.transcript.counters["resends"], 3)
        self.assertGreaterEqual(uplink.transactions, 7)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)

    async def test_hang_up_every_few_seconds(self) -> None:
        cloud = await self.start(self.cfg("hangup_storm"))
        session, *_ = await self.client(cloud)
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 4 and c.get("redials", 0) >= 4, 60)
        await wait_until(cloud.met, 30)  # the keep-alive polls alongside, as every session profile demands
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertGreaterEqual(session.connections, 5)

    async def test_fragmented_frames(self) -> None:
        cloud = await self.start(self.cfg("fragment", hangup_after=None, require=ONE_SESSION))
        await self.client(cloud, keepalive=False)
        await wait_until(cloud.met, 30)
        self.assertGreaterEqual(len(cloud.transcript.steps), 11)
        self.assert_passed(cloud, await cloud.stop())

    async def test_stalled_hello_is_retransmitted_and_acknowledged(self) -> None:
        """The client resends an unacknowledged hello after 5 s (session.py:127, :533-540). Unscaled: about 7 s."""
        cloud = await self.start(self.cfg("strict", time_scale=1.0, script_first=("status",), hangup_after=None, require=ONE_SESSION,
                                          faults=(config.Fault.parse("tcp@1=stall:6"),)))
        await self.client(cloud, keepalive=False)
        await wait_until(cloud.met, 20, step=0.05)
        self.assertEqual(cloud.transcript.counters.get("retransmits"), 1)
        self.assert_passed(cloud, await cloud.stop())

    async def test_client_backs_off_when_the_link_is_reset(self) -> None:
        cloud = await self.start(self.cfg("tcp_reset"))
        session, *_ = await self.client(cloud, keepalive=False)
        await wait_until(lambda: cloud.transcript.counters.get("sessions", 0) >= 3, 20)
        self.assertEqual(cloud.transcript.counters.get("hellos", 0), 0)  # no hello was ever acknowledged
        self.assertEqual(cloud.connected, 0)
        self.assertGreaterEqual(session.connections, 2)  # the client keeps dialling, with its backoff


@unittest.skipUnless(sealed.available(), "the sealed variant is unimplemented here: this interpreter has no 'cryptography' package")
class SealedVariant(support.ReferenceCase):
    """ASSUMED throughout: the live service has never accepted a sealed frame."""

    KEY = bytes(range(16))  # a test key, not a real one

    async def test_sealed_session_passes_with_a_shared_key(self) -> None:
        cloud = await self.start(self.cfg("strict", aes_key=self.KEY, script_first=("status", "settings"), hangup_after=1.0,
                                          require={**ONE_SESSION, "hangups_min": 1, "redials_min": 1}))
        await self.client(cloud, keepalive=False, session_kw=dict(aes_key=self.KEY))
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 1 and c.get("redials", 0) >= 1, 30)
        self.assert_passed(cloud, await cloud.stop())
        wire_frames = [ln for ln in cloud.transcript.lines if ln.get("ch") == "cloud" and "type" in ln]
        self.assertTrue(all(bytes.fromhex(ln["hex"])[10:11] == b"*" for ln in wire_frames))  # every frame on the wire is sealed

    async def test_clock_out_of_step_gets_a_negative_acknowledgement_with_the_time(self) -> None:
        cloud = await self.start(self.cfg("strict", aes_key=self.KEY, clock_offset=300.0, script_first=("status",), hangup_after=None,
                                          require=ONE_SESSION))
        session, *_ = await self.client(cloud, keepalive=False, session_kw=dict(aes_key=self.KEY))
        await wait_until(cloud.met, 20)
        self.assertEqual(cloud.transcript.counters["neg_acks"], 1)
        self.assertEqual(session.nak_count, 1)
        self.assertAlmostEqual(session._clock_offset, 300.0, delta=3.0)  # noqa: SLF001  the client took the service's time
        self.assert_passed(cloud, await cloud.stop())

    async def test_wrong_key_gets_silence(self) -> None:
        cloud = await self.start(support.cfg("strict", aes_key=self.KEY))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        other = sealed.Cipher(bytes(range(16, 32)))
        await s.send(wire.build("*VIS-BBA", 1, "000000", PANEL, sealed.seal(other, wire.HELLO, sealed.now_stamp()), close=False))
        await s.silence(0.4)
        self.assert_finding(cloud, "sealed.with_key", ASSUMED, "silence")
        await s.bba(1, wire.HELLO)  # a clear frame while a key is set
        await s.silence(0.3)
        self.assertEqual(len(support.findings(cloud, "sealed.with_key")), 2)


class TlsOffers(support.MockCase):
    async def probe(self, cloud, **ctx_over):  # noqa: ANN001, ANN201
        reader, writer = await support.dial("127.0.0.1", cloud.https_port, ssl=client_context(**ctx_over))
        obj = writer.get_extra_info("ssl_object")
        out = obj.version(), obj.cipher()[0]
        writer.close()
        return out

    async def test_default_offer(self) -> None:
        cloud = await self.start()
        self.assertEqual((await self.probe(cloud))[0], "TLSv1.3")
        version, cipher = await self.probe(cloud, maximum_version=ssl.TLSVersion.TLSv1_2)
        self.assertEqual(version, "TLSv1.2")
        self.assertTrue(cipher.startswith("ECDHE-RSA-"), cipher)
        tls = [ln for ln in cloud.transcript.lines if ln.get("event") == "tls"]
        self.assertEqual([t["version"] for t in tls], ["TLSv1.3", "TLSv1.2"])

    async def test_tls12_only(self) -> None:
        cloud = await self.start(cfg("tls12_only"))
        self.assertEqual((await self.probe(cloud))[0], "TLSv1.2")
        with self.assertRaises((ssl.SSLError, ConnectionError)):
            await self.probe(cloud, minimum_version=ssl.TLSVersion.TLSv1_3)

    async def test_tls13_only(self) -> None:
        cloud = await self.start(cfg("tls13_only"))
        self.assertEqual((await self.probe(cloud))[0], "TLSv1.3")
        with self.assertRaises((ssl.SSLError, ConnectionError)):
            await self.probe(cloud, maximum_version=ssl.TLSVersion.TLSv1_2)

    async def test_rsa_key_exchange_only_shuts_out_a_client_that_offers_only_ecdhe(self) -> None:
        cloud = await self.start(cfg("tls_rsa_kx_only"))
        with self.assertRaises((ssl.SSLError, ConnectionError)):  # what an ECDHE-only build would meet
            await self.probe(cloud, maximum_version=ssl.TLSVersion.TLSv1_2, ciphers="ECDHE+AESGCM")
        version, cipher = await self.probe(cloud, ciphers="AES128-GCM-SHA256:AES256-GCM-SHA384")
        self.assertEqual(version, "TLSv1.2")
        self.assertFalse(cipher.startswith(("ECDHE", "DHE")), cipher)
        await wait_until(lambda: cloud.transcript.counters.get("tls_failures"), 3)

    async def test_ecdsa_certificate(self) -> None:
        cloud = await self.start(cfg("tls_ecdsa_cert"))
        _, cipher = await self.probe(cloud, maximum_version=ssl.TLSVersion.TLSv1_2)
        self.assertTrue(cipher.startswith("ECDHE-ECDSA-"), cipher)

    async def test_a_peer_that_never_answers_the_tls_close_leaves_no_transport_on_a_closed_descriptor(self) -> None:
        # The service closes after its reply and waits for the peer's close_notify. This peer
        # never sends one and never reads again. When the service gives up, no transport of the
        # loop may still be live on a descriptor that is closed: a later socket given the same
        # number would fail in the event loop with "is used by transport".
        loop = asyncio.get_running_loop()
        cloud = await self.start(cfg("strict", film_tasks=(3,)))
        port = cloud.https_port
        sock, head = await support.mute_tls_exchange(port, film_request(port, film_fields(0, 2, support.JPEG1), connection="close"))
        try:
            self.assertTrue(head.startswith(b"HTTP/1.1 200"), head[:40])
            await wait_until(lambda: cloud.transcript.counters.get("https_connections") and cloud._https_busy == 0, 5)
            self.assertEqual(support.live_on_closed(loop), [], "a live transport still holds a closed descriptor")
            reader, writer = await support.dial("127.0.0.1", port, ssl=client_context())  # a new socket, likely on the freed number
            writer.close()
        finally:
            sock.close()


class ResetBeforeWrap(unittest.IsolatedAsyncioTestCase):
    """A reset that lands before asyncio has wrapped a socket must not poison the descriptor number.

    macOS refuses TCP_NODELAY on a socket the peer has already reset, and asyncio's transport
    constructor fails after it has registered itself on the descriptor. The faults reset and
    drop make that race real: Faults.test_https_reset_drop_slow_handshake_and_wrong_certificate
    lost it often on Python 3.15. Here the failure is forced, so the race is not needed.
    """

    @staticmethod
    def refuse_nodelay():  # noqa: ANN205
        import asyncio.base_events as base_events  # noqa: PLC0415
        from unittest import mock  # noqa: PLC0415

        def fail(_sock) -> None:  # noqa: ANN001
            raise OSError(22, "Invalid argument")

        return mock.patch.object(base_events, "_set_nodelay", fail)

    async def listener(self):  # noqa: ANN201
        sock, port = net.make_listener("127.0.0.1", 0)
        self.addCleanup(sock.close)
        return sock, port

    async def test_a_failed_dial_leaves_the_next_dial_working(self) -> None:
        loop = asyncio.get_running_loop()
        _lsock, port = await self.listener()
        with self.refuse_nodelay(), self.assertRaises(OSError):
            await support.dial("127.0.0.1", port, ssl=client_context())
        self.assertEqual(support.live_on_closed(loop), [], "a live transport still holds a closed descriptor")
        for _ in range(3):  # each new socket is likely to get the freed number
            _reader, writer = await support.dial("127.0.0.1", port)
            writer.transport.abort()

    async def test_a_failed_wrap_of_an_accepted_socket_leaves_no_transport_behind(self) -> None:
        loop = asyncio.get_running_loop()
        lsock, port = await self.listener()
        client = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.addCleanup(client.close)
        client.setblocking(False)
        await loop.sock_connect(client, ("127.0.0.1", port))
        conn, _addr = await loop.sock_accept(lsock)
        fd = conn.fileno()
        with self.refuse_nodelay(), self.assertRaises(OSError):
            await net.open_stream(conn)
        conn.close()  # what the service's callers do after a failed wrap
        held = loop._transports.get(fd)  # noqa: SLF001
        self.assertTrue(held is None or held.is_closing(), f"descriptor {fd} is still held by {held!r}")
        self.assertEqual(support.live_on_closed(loop), [])
        _reader, writer = await support.dial("127.0.0.1", port)
        writer.transport.abort()


class ProbedTls(support.MockCase):
    """The TLS that the real service showed when it was probed on 17 Dec 2026 (the TLS probe of 17 Dec 2026).

    Behaviours tls.chain and tls.curve, both SEEN LIVE. The keys are made at start in the run's
    temp folder and are gone at stop. Every dial here is to 127.0.0.1: the name `localhost` is
    only what the client asks the certificate to carry.
    """

    NAME = "localhost"

    def pinned(self, cloud, **over) -> ssl.SSLContext:  # noqa: ANN001
        """A client that trusts the one root the ready line names, and checks the host name."""
        ctx = ssl.create_default_context(cafile=cloud.ready_line()["root_pem"])
        for k, v in over.items():
            ctx.set_ciphers(v) if k == "ciphers" else ctx.set_ecdh_curve(v) if k == "curve" else setattr(ctx, k, v)
        return ctx

    async def dial(self, cloud, ctx: ssl.SSLContext, name: str | None = NAME):  # noqa: ANN001, ANN201
        reader, writer = await asyncio.wait_for(support.dial("127.0.0.1", cloud.https_port, ssl=ctx, server_hostname=name), 10)
        obj = writer.get_extra_info("ssl_object")
        out = obj.version(), obj.cipher()[0], obj.getpeercert(binary_form=True), obj
        writer.close()
        return out

    async def test_rsa_4096_key_and_a_chain_of_two_under_the_mocks_own_root(self) -> None:
        cloud = await self.start(cfg("tls_probed"))
        ready = cloud.ready_line()
        self.assertEqual((ready["tls_cert"], ready["tls_curves"], ready["cert_names"]), ("chain", "p256", self.NAME))
        self.assertNotEqual(ready["root_sha256"], ready["cert_sha256"])  # the root is not the certificate served
        version, _cipher, leaf, obj = await self.dial(cloud, self.pinned(cloud))
        self.assertEqual(version, "TLSv1.3")  # unrestricted, the real service preferred 1.3 as well
        text = subprocess.run(["openssl", "x509", "-inform", "DER", "-noout", "-text"], input=leaf, capture_output=True, check=True).stdout.decode()
        self.assertIn("Public-Key: (4096 bit)", text)
        self.assertIn("DNS:localhost", text)
        import hashlib  # noqa: PLC0415

        self.assertEqual(hashlib.sha256(leaf).hexdigest(), ready["cert_sha256"])
        if hasattr(obj, "get_unverified_chain"):  # Python 3.13 and up
            sent = [bytes(c) if isinstance(c, (bytes, bytearray)) else c.public_bytes() for c in obj.get_unverified_chain()]
            self.assertEqual(len(sent), 2)  # its own certificate and one intermediate, as the probe saw
            self.assertEqual(sent[0], leaf)
            self.assertEqual(len(obj.get_verified_chain()), 3)  # with the pinned root on top
        self.assertEqual(support.BEHAVIOURS["tls.chain"].tag, LIVE)
        r = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=self.pinned(cloud), sni=self.NAME)
        self.assertEqual(r.status, 200)  # a verifying client that dials by name is served, and the run is clean
        self.assert_clean(cloud)

    async def test_tls12_with_ecdhe_rsa_on_p256_is_accepted_and_p384_alone_is_refused(self) -> None:
        cloud = await self.start(cfg("tls_probed"))
        firmware_like = dict(maximum_version=ssl.TLSVersion.TLSv1_2, ciphers="ECDHE+AESGCM:ECDHE+AES")
        version, cipher, *_ = await self.dial(cloud, self.pinned(cloud, **firmware_like, curve="prime256v1"))
        self.assertEqual(version, "TLSv1.2")
        self.assertTrue(cipher.startswith("ECDHE-RSA-"), cipher)
        with self.assertRaises((ssl.SSLError, ConnectionError)):
            await self.dial(cloud, self.pinned(cloud, **firmware_like, curve="secp384r1"))
        with self.assertRaises((ssl.SSLError, ConnectionError)):  # TLS 1.3 has no way round it either
            await self.dial(cloud, self.pinned(cloud, curve="secp384r1"))
        await wait_until(lambda: cloud.transcript.counters.get("tls_failures", 0) >= 2, 3)
        self.assertEqual(support.BEHAVIOURS["tls.curve"].tag, LIVE)
        # The refusal is the switch: the default profile takes the same client.
        plain = await self.start(cfg("strict"))
        version, cipher, *_ = await self.dial(plain, client_context(**firmware_like, ecdh="secp384r1"), name=None)
        self.assertEqual(version, "TLSv1.2")

    # What the firmware build offers (spike A, "TLS settings in the build"): TLS 1.2 only,
    # ECDHE-RSA and ECDHE-ECDSA, AES with GCM or CBC, no ChaCha20, no DHE and no static RSA. The list is in the order
    # the build's TLS library prefers, AES-256 first, so the suite the listener picks is the listener's choice.
    FIRMWARE_SUITES = ("ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:ECDHE-ECDSA-AES256-SHA384:ECDHE-RSA-AES256-SHA384:"
                       "ECDHE-ECDSA-AES256-SHA:ECDHE-RSA-AES256-SHA:ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
                       "ECDHE-ECDSA-AES128-SHA256:ECDHE-RSA-AES128-SHA256:ECDHE-ECDSA-AES128-SHA:ECDHE-RSA-AES128-SHA")
    FIRMWARE_CURVES = "X25519:P-256:P-384:P-521:brainpoolP256r1:brainpoolP384r1:brainpoolP512r1"

    async def handshake(self, cloud, *args: str) -> dict:  # noqa: ANN001
        """One handshake by the system openssl, which can say what Python cannot: the curve and the signature."""
        def run() -> subprocess.CompletedProcess:
            return subprocess.run(["openssl", "s_client", "-connect", f"127.0.0.1:{cloud.https_port}", "-servername", self.NAME,
                                   "-showcerts", *args], input=b"", capture_output=True, timeout=30, check=False)

        done = await asyncio.get_running_loop().run_in_executor(None, run)  # not on the loop: the mock runs on it
        text = done.stdout.decode(errors="replace") + done.stderr.decode(errors="replace")

        def after(mark: str) -> str:
            return next((ln.split(mark, 1)[1].strip() for ln in text.splitlines() if mark in ln), "")

        certs = [ssl.PEM_cert_to_DER_cert(c) for c in __import__("re").findall(r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", text, 16)]
        # OpenSSL 3.0 (Ubuntu's) labels the key line "Server Temp Key", 3.2 and later "Peer Temp Key";
        # and 3.0 names the signature RSA-PSS or RSA with the digest on its own line, where 3.2
        # gives the TLS name (rsa_pss_rsae_sha256). Both are read as the TLS name.
        signature = after("Peer signature type: ")
        digest = after("Peer signing digest: ").lower()
        if signature == "RSA-PSS":
            signature = f"rsa_pss_rsae_{digest}"
        elif signature == "RSA":
            signature = f"rsa_pkcs1_{digest}"
        return {"suite": after("Cipher is "), "version": after("New, ").split(",")[0], "key": after("Peer Temp Key: ") or after("Server Temp Key: "),
                "signature": signature, "server_key": after("Server public key is "), "certs": [len(c) for c in certs],
                "alert": "alert handshake failure" in text, "text": text}

    async def test_the_firmware_offer_gets_the_suite_the_curve_the_key_and_the_chain_the_probe_recorded(self) -> None:
        """the TLS probe of 17 Dec 2026, row by row. Before the fix the listener chose
        ECDHE-RSA-AES256-GCM-SHA384 for this offer, and no test looked at the suite."""
        cloud = await self.start(cfg("tls_probed"))
        firmware = ["-tls1_2", "-cipher", self.FIRMWARE_SUITES]
        got = await self.handshake(cloud, *firmware, "-curves", self.FIRMWARE_CURVES)
        self.assertEqual((got["version"], got["suite"]), ("TLSv1.2", "ECDHE-RSA-AES128-GCM-SHA256"), got["text"][-600:])
        self.assertEqual(got["key"], "ECDH, prime256v1, 256 bits")  # the curve: P-256
        self.assertEqual(got["server_key"], "4096 bit")
        self.assertEqual(got["certs"], [2247, 1228])  # two certificates, of the sizes the real service sent: 3,475 bytes in all
        self.assertTrue(got["signature"].startswith("rsa_pss"), got["signature"])  # RSA-PSS when the client offers it
        only256 = await self.handshake(cloud, *firmware, "-curves", "P-256")
        self.assertEqual((only256["suite"], only256["key"]), ("ECDHE-RSA-AES128-GCM-SHA256", "ECDH, prime256v1, 256 bits"))
        only384 = await self.handshake(cloud, *firmware, "-curves", "P-384")
        self.assertEqual((only384["suite"], only384["alert"]), ("(NONE)", True), only384["text"][-600:])  # refused, with the alert the probe got
        pkcs1 = await self.handshake(cloud, *firmware, "-curves", "P-256", "-sigalgs", "rsa_pkcs1_sha256")
        self.assertEqual((pkcs1["suite"], pkcs1["signature"]), ("ECDHE-RSA-AES128-GCM-SHA256", "rsa_pkcs1_sha256"))
        free = await self.handshake(cloud)
        self.assertEqual((free["version"], free["suite"]), ("TLSv1.3", "TLS_AES_256_GCM_SHA384"))  # what the real service prefers
        tls = [(ln["version"], ln["cipher"]) for ln in cloud.transcript.lines if ln.get("event") == "tls"]
        self.assertEqual(tls, [("TLSv1.2", "ECDHE-RSA-AES128-GCM-SHA256")] * 3 + [("TLSv1.3", "TLS_AES_256_GCM_SHA384")])
        failed = [ln for ln in cloud.transcript.lines if ln.get("event") == "tls_failed"]
        self.assertEqual([(f["why"], f["alert"]) for f in failed], [("NO_SHARED_CIPHER", True)])
        self.assertEqual(support.BEHAVIOURS["tls.suite"].tag, LIVE)
        self.assertEqual(cloud.ready_line()["tls_order"], "probed")

    async def test_the_suite_is_the_listeners_choice_whatever_order_the_client_lists(self) -> None:
        cloud = await self.start(cfg("tls_probed"))
        for order in ("ECDHE-RSA-AES256-GCM-SHA384:ECDHE-RSA-AES128-GCM-SHA256", "ECDHE-RSA-AES128-GCM-SHA256:ECDHE-RSA-AES256-GCM-SHA384",
                      "ECDHE+AESGCM:ECDHE+AES"):
            _version, cipher, *_ = await self.dial(cloud, self.pinned(cloud, maximum_version=ssl.TLSVersion.TLSv1_2, ciphers=order))
            self.assertEqual(cipher, "ECDHE-RSA-AES128-GCM-SHA256", order)
        plain = await self.start(cfg("strict"))  # the default listener keeps the library's own order: that is the switch
        _version, cipher, *_ = await self.dial(plain, client_context(maximum_version=ssl.TLSVersion.TLSv1_2, ciphers="ECDHE+AESGCM:ECDHE+AES"), name=None)
        self.assertEqual(cipher, "ECDHE-RSA-AES256-GCM-SHA384")

    async def test_certificate_names_the_host_and_not_the_address(self) -> None:
        cloud = await self.start(cfg("tls_probed"))
        with self.assertRaises(ssl.SSLCertVerificationError):
            await self.dial(cloud, self.pinned(cloud), name="127.0.0.1")

    async def test_an_address_can_be_added_to_the_names_for_a_client_that_can_only_dial_an_address(self) -> None:
        """A host build is given 127.0.0.1 and no name. With the address among the names it can verify the good
        chain, so its refusal of the other root is a refusal of the root and not of the name."""
        names = ("localhost", "127.0.0.1")
        cloud = await self.start(cfg("tls_probed", cert_names=names))
        self.assertEqual((await self.dial(cloud, self.pinned(cloud), name="127.0.0.1"))[0], "TLSv1.3")
        self.assertEqual((await self.dial(cloud, self.pinned(cloud)))[0], "TLSv1.3")
        other = await self.start(cfg("tls_probed_wrong_root", cert_names=names))
        with self.assertRaises(ssl.SSLCertVerificationError) as caught:
            await self.dial(other, self.pinned(other), name="127.0.0.1")
        self.assertNotIn("match", str(caught.exception).lower())  # not a name mismatch: the chain itself is not trusted

    async def test_a_client_that_pins_the_root_refuses_a_chain_under_another_root(self) -> None:
        cloud = await self.start(cfg("tls_probed_wrong_root"))
        ready = cloud.ready_line()
        with self.assertRaises(ssl.SSLCertVerificationError):
            await self.dial(cloud, self.pinned(cloud))
        await wait_until(lambda: cloud.transcript.counters.get("tls_failures"), 3)
        # A client that verifies nothing cannot tell: it is served, by the second chain.
        _v, _c, leaf, _obj = await self.dial(cloud, client_context())
        import hashlib  # noqa: PLC0415

        self.assertEqual(hashlib.sha256(leaf).hexdigest(), ready["second_cert_sha256"])
        self.assertNotEqual(ready["second_cert_sha256"], ready["cert_sha256"])
        # The second chain is whole and good under its own root: only the root differs.
        other = ssl.create_default_context(cafile=cloud.certs["second_root"])
        self.assertEqual((await self.dial(cloud, other))[0], "TLSv1.3")
        self.assertEqual(cloud.transcript.counters["faults_applied"], 3)
        self.assert_clean(cloud)  # a fault is the mock's doing, never a finding

    async def test_keys_live_in_the_runs_temp_folder_and_are_gone_at_stop(self) -> None:
        """No private key stays on disk once the listener is up: a run that is killed leaves certificates and nothing else."""
        for name in ("tls_probed", "strict", "tls_ecdsa_cert"):
            cloud = await self.start(cfg(name))
            folder = os.path.dirname(cloud.certs["cert"])
            self.assertFalse(folder.startswith(str(support.REPO)))
            made = sorted(os.listdir(folder))
            self.assertIn("cert.pem", made)
            self.assertEqual([n for n in made if "key" in n], [], name)
            for n in made:  # and no file that is left holds a private key
                with open(os.path.join(folder, n), encoding="ascii", errors="replace") as fh:
                    self.assertNotIn("PRIVATE KEY", fh.read(), n)
            self.assertEqual((await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()))).status, 200)  # it still serves
            await cloud.stop()
            self.assertFalse(os.path.exists(folder))


class ProbedTlsReferenceClient(support.ReferenceCase):
    async def test_reference_client_verifies_nothing_and_is_served_either_way(self) -> None:
        """Today's client dials the address and checks no certificate (keepalive.py:135-137), so neither profile stops it."""
        from pl31.keepalive import UpdateKeepAlive  # noqa: PLC0415

        for name in ("tls_probed", "tls_probed_wrong_root"):
            cloud = await self.start(self.cfg(name))
            ka = UpdateKeepAlive(f"https://127.0.0.1:{cloud.https_port}/scripts/update.php", PANEL, timeout=5.0)
            self.assertIsNotNone(await ka.poll_once(), name)
            self.assert_clean(cloud)
            await cloud.stop()


class TranscriptAndCommandLine(support.MockCase):
    async def test_transcript_lines_are_flat_and_tx_is_what_the_client_sent(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            path, verdict = os.path.join(tmp, "t.jsonl"), os.path.join(tmp, "v.jsonl")
            cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=None, transcript=path, verdict=verdict,
                                         require={**ONE_SESSION, "polls_min": 1}))
            s = await RawSession(cloud.tcp_port).open()
            req = await s.hello()
            await s.ack(req.msg_id)
            await s.bba(3, A5)
            await s.next()
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()))
            await wait_until(cloud.met, 3)  # the status step has closed and the script is done
            await s.close()
            summary = await cloud.stop()
            lines = [json.loads(ln) for ln in support.REPO.joinpath(path).read_text(encoding="ascii").splitlines()]
            verdict_lines = [json.loads(ln) for ln in support.REPO.joinpath(verdict).read_text(encoding="ascii").splitlines()]
        self.assertEqual((lines[0]["schema"], lines[0]["kind"], lines[0]["oracle_tag"]), (1, "mock_cloud_transcript", "esphome-port-oracle-1"))
        for ln in lines + verdict_lines:
            for k, v in ln.items():
                self.assertIsInstance(v, (str, int, bool), f"{k} is not flat")
            self.assertLessEqual(len(ln), 24, f"more keys than the C++ fixture reader takes on one line: {sorted(ln)}")
        self.assertEqual(len(summary), 24)
        self.assertTrue(all(ln["ch"] in ("cloud", "https", "state", "note") for ln in lines[1:]))
        self.assertTrue(all(ln["dir"] in ("tx", "rx") for ln in lines[1:] if ln["ch"] in ("cloud", "https")))
        cloud_lines = [ln for ln in lines if ln.get("ch") == "cloud"]
        self.assertEqual((cloud_lines[0]["dir"], cloud_lines[0]["cls"], cloud_lines[0]["id"]), ("tx", "06", 1))  # the client's hello
        self.assertEqual(bytes.fromhex(cloud_lines[0]["hex"]), wire.build(wire.VIS_BBA, 1, "000000", PANEL, wire.HELLO))
        self.assertEqual((cloud_lines[1]["dir"], cloud_lines[1]["type"]), ("rx", "VIS-ACK"))  # the mock's answer
        poll = [ln for ln in lines if ln.get("ch") == "https" and ln["dir"] == "tx"][0]
        self.assertIn(b'"token":{"value":"' + b"*" * 44 + b'"}', bytes.fromhex(poll["body_hex"]))  # the random token is masked
        self.assertEqual(verdict_lines[0]["kind"], "mock_cloud_verdict")
        self.assertFalse(verdict_lines[0]["requirements_as_profile"])  # this run lowered what the strict profile demands, and says so
        self.assertEqual(verdict_lines[-1], summary)
        self.assertEqual([v["kind"] for v in verdict_lines[1:-1]], ["step"] + ["requirement"] * 10)
        needs = {v["name"]: (v["need"], v["got"], v["met"]) for v in verdict_lines if v["kind"] == "requirement"}
        self.assertEqual(needs, {"hellos_min": (1, 1, True), "scripts_min": (1, 1, True), "hangups_min": (0, 0, True), "redials_min": (0, 0, True),
                                 "polls_min": (1, 1, True), "tls_failures_max": (0, 0, True), "findings_max": (0, 0, True),
                                 "steps_failed_max": (0, 0, True), "films_failed_max": (0, 0, True), "redial_pending_max": (0, 0, True)})
        self.assertTrue(all(v["what"] for v in verdict_lines if v["kind"] == "requirement"))
        self.assertIn("verdict", [ln.get("event") for ln in lines])
        self.assertEqual((summary["requirements"], summary["requirements_unmet"]), (len(needs), 0))
        self.assertTrue(summary["ok"])

    async def test_steps_and_a_hang_up_can_be_ordered_while_a_session_runs(self) -> None:
        cloud = await self.start(cfg("stay_up", script_first=("status",)))
        s = await RawSession(cloud.tcp_port).open()
        self.addAsyncCleanup(s.close)
        req = await s.hello()
        await s.ack(req.msg_id)
        await s.bba(3, A5)
        await s.next()
        cloud.inject("eprom:refuse")  # what SIGUSR1 does on the command line
        enter = await s.next(3.0)
        self.assertEqual((enter.kind, enter.payload[1]), (wire.VIS_BBA, 0x09))
        cloud.hang_up()  # what SIGUSR2 does
        frames = [await s.next(3.0) for _ in range(3)]  # two resends of the refused request, then the hang-up
        self.assertEqual([f.payload for f in frames], [enter.payload, enter.payload, wire.HANGUP])
        await s.ack(frames[-1].msg_id, wire.ACK_PLAIN)
        await s.close()
        await wait_until(lambda: len(cloud.transcript.steps) >= 3, 3)
        self.assertEqual([(x["name"], x["outcome"], x["pass"]) for x in cloud.transcript.steps],
                         [("status", "answered", True), ("eprom.enter", "silent", True), ("hangup", "acked", True)])

    async def test_command_line_start_ready_line_signal_verdict_and_exit_status(self) -> None:
        tools = str(support.REPO / "tools")
        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            verdict = os.path.join(tmp, "verdict.jsonl")
            for body, want_exit, want_ok in ((good_update_body(), 0, True), (b"not json", 1, False)):
                proc = await asyncio.create_subprocess_exec(
                    sys.executable, "-B", "-m", "mock_cloud", "--profile", "https_stall_5", "--time-scale", "0.01", "--verdict", verdict,
                    cwd=tools, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                try:
                    ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 20))
                    self.assertEqual((ready["mock_cloud"], ready["host"], ready["profile"]), (1, "127.0.0.1", "https_stall_5"))
                    self.assertTrue(ready["tcp_port"] and ready["https_port"] and len(ready["cert_sha256"]) == 64)
                    await https_raw(ready["https_port"], update_request(ready["https_port"], body))
                    proc.send_signal(signal.SIGTERM)
                    out, _err = await asyncio.wait_for(proc.communicate(), 20)
                finally:
                    if proc.returncode is None:
                        proc.kill()
                        await proc.wait()
                summary = json.loads(out.decode().strip().splitlines()[-1])
                self.assertEqual((proc.returncode, summary["ok"]), (want_exit, want_ok))
                last = json.loads(support.REPO.joinpath(verdict).read_text(encoding="ascii").strip().splitlines()[-1])
                self.assertEqual(last, summary)
                self.assertFalse(os.path.exists(ready["cert_pem"]))  # the throwaway keys are gone
        refused = await asyncio.create_subprocess_exec(sys.executable, "-B", "-m", "mock_cloud", "--bind", "0.0.0.0", cwd=tools,
                                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        _out, err = await asyncio.wait_for(refused.communicate(), 20)
        self.assertEqual(refused.returncode, 2)
        self.assertIn(b"127.0.0.1 only", err)

    def test_design_document_lists_every_behaviour_and_profile(self) -> None:
        doc = (support.REPO / "docs/design/mock-cloud.md").read_text(encoding="utf-8")
        for key in support.BEHAVIOURS:
            self.assertIn(f"`{key}`", doc, f"behaviour {key} is not in the design document")
        for name in PROFILES:
            self.assertIn(f"`{name}`", doc, f"profile {name} is not in the design document")
        for dash in (chr(0x2014), chr(0x2013)):  # the repo rule: no em or en dashes in prose
            self.assertNotIn(dash, doc)
        # The three printed tables are in the document word for word, and so are the tag counts.
        from mock_cloud import behaviours, cli  # noqa: PLC0415
        self.assertIn(behaviours.markdown_table(), doc, "section 4 is not the table the code prints (--behaviours)")
        self.assertIn(cli.profiles_markdown(), doc, "section 8 is not the table the code prints (--profiles-markdown)")
        self.assertIn(behaviours.assumed_table(), doc, "section 10 is not the table the code prints (--assumed-markdown)")
        n = behaviours.counts()
        self.assertIn(f"Counts today: {n[LIVE]} SEEN LIVE, {n[REF]} FROM THE REFERENCE CLIENT, {n[ASSUMED]} ASSUMED, "
                      f"{len(behaviours.BEHAVIOURS)} in all.", doc)


if __name__ == "__main__":
    unittest.main()

"""The behaviour registry: one row per rule the mock applies.

The design document's table, the provenance tag on every finding and the tag
each rejection test names all come from this list, so they cannot drift apart.

Tags:
  SEEN LIVE                  observed against the real service
  FROM THE REFERENCE CLIENT  what our Python client sends or expects
  ASSUMED                    our belief, nothing observed

A row that says the service refuses something is tagged SEEN LIVE only when a refusal of that
very thing was seen. A refusal that no client built like the reference can meet is the mock's
own strictness and is tagged ASSUMED. No row may refuse what the reference client sends.

Source is file:line in the reference client tree (tag esphome-port-oracle-1)
or the word "note". Paths are under custom_components/visonic/direct/pl31/,
except cloud_uplink.py (custom_components/visonic/) and paths that start
with tests/. A path that starts with docs/ is a record in this repo.
"""
from __future__ import annotations

from dataclasses import dataclass

LIVE = "SEEN LIVE"
REF = "FROM THE REFERENCE CLIENT"
ASSUMED = "ASSUMED"


@dataclass(frozen=True)
class Behaviour:
    key: str
    text: str
    default: str
    switch: str
    tag: str
    source: str


_ROWS = [
    # ------------------------------------------------------------ session channel: framing
    ("frame.layout", "A frame is LF, 4 hex CRC, 4 hex length, quoted type, 4 digit id, L account, # panel id, bracketed payload, CR. CRC-16/ARC and the length cover everything after the 9 byte header up to the CR",
     "enforced", "", LIVE, "codec.py:3-7, note"),
    ("frame.bad_crc", "A frame whose CRC does not match gets no answer at all",
     "silence, finding", "", ASSUMED, "note"),
    ("frame.bad_length", "A frame whose length field does not match, or bytes that are not a frame, get no answer",
     "silence, finding", "frame_timeout", ASSUMED, "note"),
    ("frame.malformed", "A frame whose CRC and length are right and whose inside is not the layout (no type, no id, no account or panel field, no bracket) gets no answer. The reference never sends one",
     "silence, finding", "", ASSUMED, ""),
    ("frame.hex_case", "CRC and length are upper-case hex",
     "accepted, finding", "", REF, "codec.py:150"),
    ("frame.split", "Frames may arrive split across reads or several in one read",
     "handled", "fragment (the mock's own writes)", REF, "codec.py:236-312"),
    # ------------------------------------------------------------ session channel: identity
    ("ident.account", "Client frames carry account 000000 and no receiver field",
     "accepted, finding when different", "account", REF, "session.py:118, codec.py:146-147"),
    ("ident.cloud_account", "The service's own frames carry account 0",
     "sends L0", "cloud_account", LIVE, "note"),
    ("ident.unknown_panel", "An instance of the service that did not hold the panel still took its session: the hello was acknowledged and a discovery ran. The mock answers the same way for any panel id. A run is about one panel, so another id is a finding. That an instance refuses an id it does not hold was never seen: the switch gives that belief",
     "answered, finding", "unknown_panel=accept|refuse", LIVE, "note"),
    # ------------------------------------------------------------ session channel: hello
    ("hello.first", "The first frame on a link is the hello request (class 06). It is acknowledged with the short form and the same id",
     "enforced", "", LIVE, "session.py:478, codec.py:45, note"),
    ("hello.other_first", "Any other request sent before the hello gets the refusal message",
     "refusal, finding", "", ASSUMED, ""),
    ("hello.window", "A link that sends no hello is closed",
     "60 s", "hello_window", ASSUMED, "note"),
    ("hello.again", "A hello repeated later on the link (the client's idle keep-alive) is acknowledged",
     "acknowledged", "", REF, "session.py:541-543"),
    # ------------------------------------------------------------ session channel: acknowledgements
    ("ack.form", "An acknowledgement payload must be 0d 02 fd 0a or 0d 02 43 ba 0a. The form whose checksum is one too high got the refusal message every time it was sent to the real service. The mock treats any other payload the same",
     "refusal, finding", "", LIVE, "arbiter.py:629-633, note"),
    ("ack.either", "Either of the two forms is accepted for any request",
     "accepted", "", ASSUMED, "session.py:55-57, session.py:616"),
    ("ack.unknown_id", "An acknowledgement for an id the service never sent gets the refusal message",
     "refusal, finding", "", ASSUMED, ""),
    ("ack.duplicate", "A second acknowledgement of one request is ignored. It is a finding unless the service had resent the request",
     "ignored", "", ASSUMED, "arbiter.py:410-425"),
    # ------------------------------------------------------------ session channel: message ids
    ("id.shared", "One id counter per link, advanced by both ends. The first id on a link is free (0001 or carried over). The service takes the next id for its own requests",
     "enforced", "", LIVE, "session.py:465-466, session.py:609-612, session.py:709, note"),
    ("id.clash", "A client request that uses an id the service has itself used on this link gets the refusal message. Both ends can pick the same next id at once, so this is recorded but is not a finding",
     "refusal, counted", "", LIVE, "session.py:626-633, note"),
    ("id.retransmit", "The same id with the same payload again is a retransmission and is acknowledged again",
     "acknowledged", "", ASSUMED, "session.py:533-540, session.py:684-689"),
    ("id.repeated", "An id the client already used, with a different payload, gets the refusal message",
     "refusal, finding", "", ASSUMED, ""),
    ("id.skipped", "An id more than one ahead of the counter gets the refusal message",
     "refusal, finding", "id_skip=refuse|accept", ASSUMED, ""),
    ("id.stale", "An id behind the counter that matches nothing gets the refusal message",
     "refusal, finding", "", ASSUMED, ""),
    # ------------------------------------------------------------ session channel: what the client may send
    ("bba.payload", "A request payload is one whole panel frame: bytes that a reader of the panel's line cuts out as one frame, with the length of its class. The reference client forwards nothing else. What the real service does with anything else was never seen",
     "refusal, finding", "", ASSUMED, "codec.py:339-365, codec.py:390-480"),
    ("bba.checksum", "The checksum of a forwarded frame is the standard value, the value one higher that a panel also sends, or the value one lower. The reference client's reader takes all three and its uplink passes a reply on with the checksum it came with. Only an acknowledgement is put into its standard form first. Whether the real service refuses a reply for its checksum, as it refused an acknowledgement, is not known: the switch gives that belief",
     "accepted", "bba_checksum=any|exact, profile bba_checksum_exact", REF, "codec.py:377-387, arbiter.py:629-647"),
    ("bba.image", "A raw camera image frame (class f4) gets the refusal message",
     "refusal, finding", "", LIVE, "film.py:3, arbiter.py:40, arbiter.py:64, note"),
    ("bba.event", "A raw panel event frame (class a7) gets the refusal message",
     "refusal, finding", "", LIVE, "arbiter.py:42, note"),
    ("bba.unsolicited", "Any other panel frame that does not answer the request in flight gets the refusal message. The real service refused unasked B0 frames. For other classes the live results were mixed or there are none",
     "refusal, finding", "unsolicited=refuse|accept", ASSUMED, "arbiter.py:42, note"),
    ("bba.reply_ack", "An accepted client frame is acknowledged with the long form for class 0x40 and up, the short form below",
     "acknowledged", "", REF, "tests/pl31/mocks.py:95-96"),
    ("bba.type", "Frame types other than the request, the acknowledgement and their sealed forms are not expected from a client",
     "silence, finding", "", ASSUMED, ""),
    # ------------------------------------------------------------ session channel: the service's requests
    ("req.status_first", "After the hello the service sends a status read with the next id",
     "first script step", "script", LIVE, "tests/pl31/mocks.py:21, tests/pl31/mocks.py:97-98, note"),
    ("req.discovery", "On a first session the service goes on to a download-mode probe, settings reads (among them one read of fourteen settings and reads of settings tables) and an EPROM read cycle (enter, read, exit)",
     "default first script", "script", LIVE, "arbiter.py:83-90, cloud_uplink.py:69-71, note"),
    ("req.multi_frame", "A read of several settings is answered by the panel in several frames, as much as 1.5 s apart: that was seen live, and a client that stopped listening after 0.5 s lost 12 of 14. The reference client keeps listening for 1.5 s after each frame, so every frame goes up. The mock asks for the same: the step is answered only when every setting asked for has come back with its data",
     "all asked for, or the step fails", "script step settings_many, many_indexes, expect read=ack", REF, "arbiter.py:71, arbiter.py:647, tests/pl31/test_arbiter.py:686-689, note"),
    ("req.resend", "A request that is not acknowledged is sent again unchanged every 10 s, twice, then given up",
     "10 s, 2 resends", "resend_interval, resends", LIVE, "arbiter.py:410-425, note"),
    ("req.gated", "A request the client may not pass on (arm, write or download with its flag off, or one that is not a single allowed frame) is never acknowledged. Silence is the passing outcome for such a step",
     "expect per step", "expect", REF, "arbiter.py:426-432"),
    ("req.reply_class", "Replies are matched to the request in flight exactly as the reference client decides what to pass on: a2 and a1 take a5, a B0 read takes B0 02 or 03 with the same sub-command, 09 takes 3c, 3e takes 3f with the same address and length, ad takes ad, 08 answers anything. A differential test holds the mock's test to the reference's",
     "enforced", "", REF, "arbiter.py:246-264"),
    ("req.table_reply", "A table read (B0 42) is answered only by a 42 reply for a table it listed, and a read of a range only by elements inside the range. A chunked 02 frame is matched by its sub-command alone",
     "refusal, finding", "script step table", REF, "arbiter.py:229-243"),
    ("req.ask_list", "An ask-list (B0 17) is answered only by the sub-commands it lists, and never by a settings reply that carries a code-bearing index. The real service was never seen to send an ask-list: the step exists because the reference client serves one",
     "refusal, finding", "script step asklist", REF, "arbiter.py:219-226"),
    ("req.settings_asked", "A B0 35 reply may only carry setting indexes the request listed",
     "refusal, finding", "", REF, "arbiter.py:208-224"),
    ("req.ack_first", "The client acknowledges a request before it sends the first reply",
     "accepted, finding when not", "", REF, "arbiter.py:639-640"),
    ("req.burst", "Requests sent faster than the client can answer are either answered or left unacknowledged for the resend. None may be answered wrongly",
     "off", "script step burst", REF, "arbiter.py:439-441"),
    ("req.codes", "An arm or a disarm request holds a user code and a settings write holds a download code, each where the panel reads it. The values are the fixture codes unless a test sets others",
     "1234 and 5678", "user_code, download_code", ASSUMED, ""),
    ("req.code_setting", "A settings read that lists a code-bearing index is a read like any other: the reply carries that setting's data. A client that keeps codes from the service acknowledges and sends no data, and a test can ask for that outcome",
     "the data is expected", "script step code_read, code_index, expect code=answer|nodata", REF, "arbiter.py:59-61, arbiter.py:208-224"),
    # ------------------------------------------------------------ session channel: hang-up
    ("hangup.request", "The service ends a session with a disconnect request. The client acknowledges it with the same id, then closes the link",
     "enforced", "close_window", LIVE, "session.py:60-62, session.py:614-620, codec.py:46, note"),
    ("hangup.schedule", "The service hangs up about 5 s after its last read on a session. The other regime seen live is a session that stays up with a status read every 30 s. What makes the service choose one or the other is not known. The mock takes whichever it is told to: hang up by default",
     "hang up after 5 s", "hangup_after, status_poll, profile stay_up", LIVE, "session.py:43-46, note"),
    ("hangup.redial", "After a hang-up the client dials again. The reference client waits 10 s. The mock allows 30 s",
     "30 s, finding when late", "redial_window", ASSUMED, "session.py:46, session.py:433-441"),
    # ------------------------------------------------------------ session channel: sealed variant
    ("sealed.no_key", "A sealed frame for a panel that has no key gets a clear refusal message at once",
     "refusal, finding", "aes_key", LIVE, "note"),
    ("sealed.with_key", "With a key: frames are unsealed, a time stamp outside +20 s or -40 s gets a clear negative acknowledgement that carries the service's time, a region that does not open gets silence, and the service's own frames are sealed",
     "off (no key)", "aes_key, clock_offset", ASSUMED, "dc09.py:36-43, session.py:545-579, session.py:639-663, tests/pl31/test_codec.py:50"),
    # ------------------------------------------------------------ HTTPS: transport
    ("tls.unverifiable", "The reference client checks no certificate. The mock's default certificate is its own stand-in: self-signed, and it names nothing a client dials, so only a client that checks nothing connects. The real certificate is not like that: see tls.chain",
     "self-signed, name does not match", "cert_names", REF, "keepalive.py:135-137, film.py:211"),
    ("tls.offer", "The default listener offers TLS 1.2 and 1.3 with ECDHE or DHE key exchange and an RSA 2048 certificate. This is the mock's own default and not the real service's offer, which is in tls.chain, tls.curve and tls.suite",
     "offered", "tls_versions, tls_kx, tls_cert", ASSUMED, ""),
    ("tls.chain", "The real service has an RSA 4096 key and sends a chain of two certificates that verifies against one root. Its certificate names a host, not an address, so a client must dial by name to verify it. The mock serves that shape on request, under a root of its own",
     "off (the self-signed certificate)", "tls_cert=chain, cert_names, profile tls_probed", LIVE, "the TLS probe of 17 Dec 2026"),
    ("tls.curve", "The real service agrees a key on curve P-256: a TLS 1.2 client with ECDHE-RSA and P-256 connects, and one that offers only P-384 gets a handshake failure. The mock does the same on request",
     "off (any curve)", "tls_curves=any|p256, profile tls_probed", LIVE, "the TLS probe of 17 Dec 2026"),
    ("tls.suite", "For a TLS 1.2 client that offered ECDHE with AES-GCM or AES-CBC and no ChaCha20, the real service chose ECDHE-RSA-AES128-GCM-SHA256. With nothing held back it chose TLS 1.3 with TLS_AES_256_GCM_SHA384. The mock makes the same two choices on request, whatever order the client lists its suites in",
     "off (the library's order)", "tls_order=library|probed, profile tls_probed", LIVE, "the TLS probe of 17 Dec 2026"),
    ("tls.sni", "One foreign server name, sent to the panel's own address, got status 405. The mock gives 405 to every name it was not started with",
     "405, finding", "server_names", LIVE, "keepalive.py:135-136"),
    ("http.host", "One foreign name in the Host header got status 405. The mock gives 405 to every Host that is not a name and port it answers to. The port is held to the reference client, which sends the port it dialled. A forwarder in front of the listener can be named",
     "405, finding", "server_names, front_ports", LIVE, "film.py:228-229"),
    ("http.path", "Any path other than the two scripts gets status 405",
     "405, finding", "", LIVE, "note"),
    ("http.syntax", "A request that is not well formed HTTP/1.1 gets status 400",
     "400, finding", "", ASSUMED, ""),
    # ------------------------------------------------------------ HTTPS: update.php
    ("update.request", "POST with exactly the reference client's headers in its order: Host, Accept, Content-Type application/x-www-form-urlencoded, Content-Length, Connection close. No User-Agent",
     "answered, finding when different", "", REF, "keepalive.py:174-182"),
    ("update.body", "The body is compact JSON with the reference client's nine keys in its order and its fixed values",
     "answered, finding when different", "", REF, "keepalive.py:37-54"),
    ("update.not_json", "A body that is not a JSON object, or a panel id that is not hex, gets the body 'error'. Seen on an instance of the service that did not hold the panel",
     "'error', finding", "", LIVE, "note"),
    ("update.token", "Each poll carries a fresh random 32 byte token. The live service did not check it",
     "answered, finding when missing or reused", "", REF, "keepalive.py:40-42, note"),
    ("update.reply", "The reply is JSON: a commands list with one connect command and its port, a keep-alive time of 10 s, version 3",
     "sent", "ka_time, update_cmds", LIVE, "keepalive.py:57-76, note"),
    ("update.connect_port", "The port in the connect command is the mock's own session port, so a client that obeys the command reaches the mock. The reference client ignores it",
     "session port", "connect_port=session|5001", ASSUMED, "keepalive.py:71-76"),
    ("update.unknown_panel", "An instance of the service that did not hold the panel answered a poll for any hex panel id with the connect command. The mock answers the same way, records a finding and does not count the poll for the panel of the run. The switch gives the other belief: the body 'error'",
     "answered, finding, not counted", "unknown_panel=accept|refuse", LIVE, "note"),
    ("update.empty_post", "A POST with no body is never answered. Seen on an instance of the service that did not hold the panel",
     "held open, finding", "", LIVE, "note"),
    ("update.legacy_get", "A GET with the old query string gets the old text reply. It does not count as a keep-alive",
     "text reply, finding", "", LIVE, "session.py:81-90, session.py:288-300, note"),
    ("online.timer", "A valid poll marks the panel online. It goes offline about four minutes after the last poll",
     "240 s", "offline_after", LIVE, "keepalive.py:3-6, session.py:43-45, note"),
    ("online.connected", "The panel shows as connected while a session with a good hello is open",
     "tracked", "", LIVE, "note"),
    ("online.unlinked", "The mock's two channels do not know of each other: a session is served the same whether or not a poll was ever seen, and a poll is answered the same with or without a session. How the real service links them, beyond showing 'online' for polls and 'connected' for a session, is not known. The verdict links them instead: a profile about the uplink demands both",
     "unlinked", "require", ASSUMED, ""),
    # ------------------------------------------------------------ HTTPS: pir_film.php
    ("film.request", "POST with exactly the reference client's headers in its order: Host, User-Agent 'GPRS modem', Accept, Content-Type binary/octet-stream, Content-Length, Connection close",
     "answered, finding when different", "", REF, "film.py:249-257"),
    ("film.body", "The body is thirteen 'name: value' lines in the reference client's order with its fixed values, then the file bytes and CRLF. Anything else gets '1 Invalid format'",
     "'1 Invalid format', finding", "", LIVE, "film.py:136-143, note"),
    ("film.camera", "The camera field is the zone byte of the image header, a BCD value printed in decimal",
     "enforced through the open capture", "", REF, "film.py:126-133"),
    ("film.task", "A file is stored only while a capture is open for that panel and camera. Otherwise the reply is '4 Couldn't store data'",
     "'4', finding", "film_tasks", REF, "film.py:46-47, tests/pl31/test_film.py:214-221"),
    ("film.count_ok", "Files posted in order with index 0 to N-1 and the same count N each get '0 OK'. The capture is complete when N files are stored",
     "accepted", "", LIVE, "film.py:284-300, note"),
    ("film.count_break", "An index outside the count, an index out of order, or a post after the capture is complete gets '4 Couldn't store data'. The switch lets an index be left out",
     "'4', finding", "film_index_gap=reject|accept", ASSUMED, ""),
    ("film.repost", "The same index with the same bytes again, when the first reply never reached the client: the one retry the reference client makes. The belief is that it gets '0 OK' and is stored once. The switch gives two others: it is refused, or it is counted as one more file",
     "accepted", "film_repost=accept|reject|store_twice", ASSUMED, "film.py:269-282"),
    ("film.repost_after_ok", "The same index again after the service answered '0 OK' for it and that answer reached the client. No retry was due. The reference client never does this. A client that posts a file again because the panel sent it again does. The wire answer is that of film.repost",
     "answered as film.repost, finding", "film_repost=accept|reject|store_twice", REF, "film.py:269-282"),
    ("film.same_bytes", "A file whose bytes are already held under another index of the same capture is stored as one more file. A client that fills the place of a lost picture with the next picture sends this",
     "accepted", "film_same_bytes=accept|reject", ASSUMED, ""),
    ("film.count_zero", "A declared count of zero closes the capture after one file",
     "accepted, finding", "", ASSUMED, ""),
    ("film.count_ahead", "A post that declares more files than the service holds once it is stored. Today's proven upload does this on every post but the last",
     "accepted", "film_count_ahead=accept|reject", ASSUMED, "film.py:19-23"),
    ("film.count_change", "The declared count changes between posts of one capture",
     "'4', finding", "film_count_change=reject|accept", ASSUMED, ""),
    ("film.short", "A capture that goes quiet before its declared count is reached",
     "capture failed, finding", "film_short=reject|accept, film_end_idle", ASSUMED, "film.py:19-23"),
    ("film.gap", "A longest allowed pause between two posts of one capture",
     "no limit", "film_gap_max", ASSUMED, ""),
    ("film.span", "A longest allowed time from the first post of a capture to its last",
     "no limit", "film_span_max", ASSUMED, ""),
    ("film.task_life", "How long a capture stays open after the service asked for it. One capture was stored after its panel had taken about 20 minutes over it, so a life shorter than that was not in force then",
     "no limit", "film_task_life", ASSUMED, "note"),
    ("film.pace", "The one upload proven live came in one burst after the capture had ended, as the reference client posts. That client leaves at most about 22 s between two posts: a 20 s limit on one post and 2 s before its one retry. A longer pause means the files are being streamed, which nobody has tried on the real service. The mock answers as before and records a finding",
     "accepted, finding when a pause is over 30 s", "film_pace=burst|any, film_burst_gap, profile film_streamed", REF, "film.py:19-23, film.py:205-206, film.py:269-282, note"),
    ("film.conn", "The service closes the connection after each reply",
     "closed after each reply", "film_conn=close|reuse, film_reuse_idle", ASSUMED, "film.py:256"),
    ("film.unknown_panel", "A serial the service does not know gets reply code 6",
     "'6', finding", "", ASSUMED, "film.py:46-47"),
    ("film.expected", "A capture request on the session is followed by an upload for that camera",
     "finding when none arrives", "", REF, "arbiter.py:507-513, film.py:146-194"),
]

BEHAVIOURS: dict[str, Behaviour] = {r[0]: Behaviour(*r) for r in _ROWS}
assert len(BEHAVIOURS) == len(_ROWS), "duplicate behaviour key"


# For every ASSUMED row: the test against the real service that would confirm it. Every such test
# contacts the real service, so each needs the user's approval. The design document prints this list.
REAL_TESTS: dict[str, str] = {
    "frame.bad_crc": "On a fresh session send one hello with a wrong CRC. Watch 30 s for any byte.",
    "frame.bad_length": "The same with a length field one too high, then one too low.",
    "frame.malformed": "Low value: the reference never sends one. Leave unverified.",
    "hello.other_first": "Open a session and send a status frame before the hello.",
    "hello.window": "Open the TCP connection, send nothing, time the close.",
    "ack.either": "Acknowledge one status read with the short form and one with the long form. Look for a refusal.",
    "ack.unknown_id": "Send one acknowledgement with an id nobody used.",
    "ack.duplicate": "Acknowledge one status read twice.",
    "id.retransmit": "Send the hello twice with the same id and count the acknowledgements.",
    "id.repeated": "Send two different status frames with one id.",
    "id.skipped": "Answer a status read with an id five ahead.",
    "id.stale": "Answer a status read with an id ten behind.",
    "bba.payload": "Low value: the reference never sends one. Leave unverified. The question that matters is the checksum of a whole frame: see bba.checksum in the list of five above.",
    "bba.unsolicited": "Send one status frame with no request pending, several times on different days. Earlier results were mixed.",
    "bba.type": "Low value. Leave unverified.",
    "req.codes": "Nothing to test on the service: it is about the mock's own requests. Where the real service puts a code in such a request was never recorded here.",
    "hangup.redial": "Delay the redial by 60 s, 120 s and 200 s with the keep-alive running. Watch whether the app still shows the panel connected.",
    "sealed.with_key": "Cannot be tested until the vendor sets a key for the panel.",
    "tls.offer": "Nothing left to confirm: the row is the mock's own default. The real offer was probed on 17 Dec 2026 (the TLS probe of 17 Dec 2026).",
    "http.syntax": "Low value. Leave unverified.",
    "update.connect_port": "Not a service behaviour. The real reply always carried 5001.",
    "online.unlinked": "With a session up, stop the polls for five minutes. Read the panel's state in the app and see whether the session is kept. Then poll for five minutes with no session up.",
    "film.count_break": "During one app capture, post index 0, then index 2. Read the reply and the capture's state in the app. The switch film_index_gap gives the other outcome.",
    "film.repost": "During one app capture, post the first file twice, then the rest. Read both replies and the picture count in the app. The switch film_repost gives the two other outcomes.",
    "film.same_bytes": "During one app capture, post the same picture under index 0 and index 1, then the rest. Read both replies and the picture count in the app.",
    "film.count_zero": "During one app capture, post one file with a count of zero. See whether the capture closes.",
    "film.count_ahead": "This is today's proven form, so it is already confirmed for posts sent back to back. The streamed form is the film.gap and film.short tests.",
    "film.count_change": "During one app capture, post the first file with count 11 and the rest with count 10.",
    "film.short": "During one app capture, post 10 of 11 files and stop. Read the capture's state in the app after ten minutes.",
    "film.gap": "During one app capture, post the files 40 s apart (the pace of an unacknowledged panel). Read each reply.",
    "film.span": "During one app capture, post the first file at once and the rest two minutes later. Then repeat with ten minutes. Read each reply.",
    "film.task_life": "Ask for a capture in the app and post nothing for ten minutes, then post every file. Read the first reply. Repeat with 25 minutes, the length of a capture in the regime seen live.",
    "film.conn": "Send two posts on one TLS connection with 'Connection: keep-alive'. See whether the second is answered, and how long an idle connection is kept.",
    "film.unknown_panel": "Do not test with another real id. A made-up id could be posted once.",
}
assert set(REAL_TESTS) == {k for k, b in BEHAVIOURS.items() if b.tag == ASSUMED}, "every ASSUMED row needs its real test, and only those"


def assumed_table() -> str:
    """The table of beliefs for docs/design/mock-cloud.md section 10."""
    lines = ["| Key | The belief | The real test that would confirm it |", "|---|---|---|"]
    for key, test in REAL_TESTS.items():
        lines.append(f"| `{key}` | {BEHAVIOURS[key].text} | {test} |")
    return "\n".join(lines)


def tag(key: str) -> str:
    return BEHAVIOURS[key].tag


def counts() -> dict[str, int]:
    out = {LIVE: 0, REF: 0, ASSUMED: 0}
    for b in BEHAVIOURS.values():
        out[b.tag] += 1
    return out


def markdown_table() -> str:
    """The behaviour table for docs/design/mock-cloud.md."""
    lines = ["| Key | Behaviour | Strict default | Switch | Tag | Source |", "|---|---|---|---|---|---|"]
    for b in BEHAVIOURS.values():
        switch = ("`" + b.switch.replace("|", " or ") + "`") if b.switch else ""
        lines.append(f"| `{b.key}` | {b.text} | {b.default} | {switch} | {b.tag} | {b.source or 'none'} |")
    return "\n".join(lines)

# The strict mock cloud (`tools/mock_cloud`)

Work package WP5 of Phase 1. Read `docs/plan.md` and `docs/design/README.md` first.

The firmware's cloud uplink dials the vendor's cloud as if it were the panel's IP module. It uses
two channels: a plain TCP session (port 5001 on the real service) that carries framed text
messages with panel frames inside, and HTTPS (port 8443 on the real service) for a JSON keep-alive
poll and for camera file uploads. This tool stands in for that cloud on `127.0.0.1`.

A permissive stand-in proves only that frames parse. This one is strict. It applies every rule
the real service is known or believed to apply, so a wrong client fails. It must not be stricter
than the reference client where the reference client is what is known to work: a rule that refuses
what the reference sends is a defect of the mock.

The mock is **a belief about the service**. Section 10 says what a green run does not prove.

## 1. Rules of the tool

- It binds `127.0.0.1` only. Any other address is refused in code before a socket exists
  (`config.require_loopback`, checked in `Config.check`, `MockCloud.__init__` and
  `net.make_listener`). It never opens an outgoing connection.
- Python standard library only. The optional sealed variant needs the `cryptography` package. The
  mock never installs it. Without it the variant is unimplemented and the mock refuses to start
  with a key.
- Certificates and keys are made at start with the system `openssl` in a temp folder outside the
  repo. The signing keys of a chain are deleted as soon as the chain is signed. Every private key
  left is deleted as soon as the listener has loaded it, so a run that is killed leaves
  certificates behind and no key. A start that fails at any point removes the folder, closes any
  socket it opened and re-raises. A normal stop removes the folder. No key is ever written to the
  repo.
- Every frame in the code and tests is synthetic. The panel id is `1A2B3C`. The codes are the
  frozen fixture codes of the repo, user 1234 and download 5678 (`docs/design/INDEX.md`
  section 12): the script's arm and disarm requests carry the first and its settings write the
  second, where the panel reads them. The mock panel holds the same two, so a request that the
  firmware lets through is obeyed there. `user_code` and `download_code` set other values.
- The wire codec (`wire.py`) is written apart from the reference client. Differential tests
  compare the two: the codec, the splitter, the sealed form, the panel frame reader and the reply
  matching.

## 2. Provenance tags

Each behaviour carries exactly one tag.

| Tag | Meaning |
|---|---|
| SEEN LIVE | Observed against the real service, or stated as observed in a comment in the reference client |
| FROM THE REFERENCE CLIENT | What the reference Python client sends or expects. The mock holds a client to it |
| ASSUMED | A belief. Nothing was observed |

Two rules since the review of 17 Dec 2026:

- A row that says the service refuses something is SEEN LIVE only when a refusal of that very
  thing was seen. Where one instance of the service was seen to answer, the row says that, and
  the refusal becomes a switch whose findings carry the tag ASSUMED.
- No row may refuse what the reference client sends. A refusal that no client built like the
  reference can meet is the mock's own strictness, and it is tagged ASSUMED.

Counts today: 30 SEEN LIVE, 25 FROM THE REFERENCE CLIENT, 34 ASSUMED, 89 in all.

The registry is `tools/mock_cloud/behaviours.py`. The table of section 4, the table of beliefs in
section 10, the tag on every finding and the tag each rejection test names all come from it. A
test fails if this document does not hold the three printed tables word for word.

## 3. Wire answer, findings and the verdict

The mock decides three things.

1. **What goes on the wire.** It answers as the real service is known or believed to answer. Where
   the live service was seen to tolerate something (a stale token, an odd account, a panel id it
   did not hold), the mock answers normally.
2. **Findings.** Any rule broken is a *finding*. So a client that differs from the reference
   client fails even where the live service would not care.
3. **The verdict.** `ok` is true only when every *requirement* of the run is met. Each profile
   says what a run must show: sessions, hellos, scripts run to the end, polls at cadence, redials,
   whole captures, faults applied, or for a fault profile what must not happen. Four lines are
   demanded of every run: no finding, no failed step, no failed capture, and no redial still
   awaited at the stop. A run with no client at all is not ok, except under `no_cloud`, which is
   for runs that are not about the cloud and demands that nothing connects.

The "Strict default" column of section 4 says what is sent, and whether a finding is recorded.

Framing faults get silence. Payload faults get the refusal message (frame type `DUH`, same id,
empty payload). That split is how the real service lets a client tell the two apart.

## 4. Behaviour table

Source is file:line in the reference client at tag `esphome-port-oracle-1`, or "note" for the
project's own research notes, or "none". Paths are under `custom_components/visonic/direct/pl31/`,
except `cloud_uplink.py` (`custom_components/visonic/`) and paths that start with `tests/`. A
source that starts with `docs/` is a record in this repo.

| Key | Behaviour | Strict default | Switch | Tag | Source |
|---|---|---|---|---|---|
| `frame.layout` | A frame is LF, 4 hex CRC, 4 hex length, quoted type, 4 digit id, L account, # panel id, bracketed payload, CR. CRC-16/ARC and the length cover everything after the 9 byte header up to the CR | enforced |  | SEEN LIVE | codec.py:3-7, note |
| `frame.bad_crc` | A frame whose CRC does not match gets no answer at all | silence, finding |  | ASSUMED | note |
| `frame.bad_length` | A frame whose length field does not match, or bytes that are not a frame, get no answer | silence, finding | `frame_timeout` | ASSUMED | note |
| `frame.malformed` | A frame whose CRC and length are right and whose inside is not the layout (no type, no id, no account or panel field, no bracket) gets no answer. The reference never sends one | silence, finding |  | ASSUMED | none |
| `frame.hex_case` | CRC and length are upper-case hex | accepted, finding |  | FROM THE REFERENCE CLIENT | codec.py:150 |
| `frame.split` | Frames may arrive split across reads or several in one read | handled | `fragment (the mock's own writes)` | FROM THE REFERENCE CLIENT | codec.py:236-312 |
| `ident.account` | Client frames carry account 000000 and no receiver field | accepted, finding when different | `account` | FROM THE REFERENCE CLIENT | session.py:118, codec.py:146-147 |
| `ident.cloud_account` | The service's own frames carry account 0 | sends L0 | `cloud_account` | SEEN LIVE | note |
| `ident.unknown_panel` | An instance of the service that did not hold the panel still took its session: the hello was acknowledged and a discovery ran. The mock answers the same way for any panel id. A run is about one panel, so another id is a finding. That an instance refuses an id it does not hold was never seen: the switch gives that belief | answered, finding | `unknown_panel=accept or refuse` | SEEN LIVE | note |
| `hello.first` | The first frame on a link is the hello request (class 06). It is acknowledged with the short form and the same id | enforced |  | SEEN LIVE | session.py:478, codec.py:45, note |
| `hello.other_first` | Any other request sent before the hello gets the refusal message | refusal, finding |  | ASSUMED | none |
| `hello.window` | A link that sends no hello is closed | 60 s | `hello_window` | ASSUMED | note |
| `hello.again` | A hello repeated later on the link (the client's idle keep-alive) is acknowledged | acknowledged |  | FROM THE REFERENCE CLIENT | session.py:541-543 |
| `ack.form` | An acknowledgement payload must be 0d 02 fd 0a or 0d 02 43 ba 0a. The form whose checksum is one too high got the refusal message every time it was sent to the real service. The mock treats any other payload the same | refusal, finding |  | SEEN LIVE | arbiter.py:629-633, note |
| `ack.either` | Either of the two forms is accepted for any request | accepted |  | ASSUMED | session.py:55-57, session.py:616 |
| `ack.unknown_id` | An acknowledgement for an id the service never sent gets the refusal message | refusal, finding |  | ASSUMED | none |
| `ack.duplicate` | A second acknowledgement of one request is ignored. It is a finding unless the service had resent the request | ignored |  | ASSUMED | arbiter.py:410-425 |
| `id.shared` | One id counter per link, advanced by both ends. The first id on a link is free (0001 or carried over). The service takes the next id for its own requests | enforced |  | SEEN LIVE | session.py:465-466, session.py:609-612, session.py:709, note |
| `id.clash` | A client request that uses an id the service has itself used on this link gets the refusal message. Both ends can pick the same next id at once, so this is recorded but is not a finding | refusal, counted |  | SEEN LIVE | session.py:626-633, note |
| `id.retransmit` | The same id with the same payload again is a retransmission and is acknowledged again | acknowledged |  | ASSUMED | session.py:533-540, session.py:684-689 |
| `id.repeated` | An id the client already used, with a different payload, gets the refusal message | refusal, finding |  | ASSUMED | none |
| `id.skipped` | An id more than one ahead of the counter gets the refusal message | refusal, finding | `id_skip=refuse or accept` | ASSUMED | none |
| `id.stale` | An id behind the counter that matches nothing gets the refusal message | refusal, finding |  | ASSUMED | none |
| `bba.payload` | A request payload is one whole panel frame: bytes that a reader of the panel's line cuts out as one frame, with the length of its class. The reference client forwards nothing else. What the real service does with anything else was never seen | refusal, finding |  | ASSUMED | codec.py:339-365, codec.py:390-480 |
| `bba.checksum` | The checksum of a forwarded frame is the standard value, the value one higher that a panel also sends, or the value one lower. The reference client's reader takes all three and its uplink passes a reply on with the checksum it came with. Only an acknowledgement is put into its standard form first. Whether the real service refuses a reply for its checksum, as it refused an acknowledgement, is not known: the switch gives that belief | accepted | `bba_checksum=any or exact, profile bba_checksum_exact` | FROM THE REFERENCE CLIENT | codec.py:377-387, arbiter.py:629-647 |
| `bba.image` | A raw camera image frame (class f4) gets the refusal message | refusal, finding |  | SEEN LIVE | film.py:3, arbiter.py:40, arbiter.py:64, note |
| `bba.event` | A raw panel event frame (class a7) gets the refusal message | refusal, finding |  | SEEN LIVE | arbiter.py:42, note |
| `bba.unsolicited` | Any other panel frame that does not answer the request in flight gets the refusal message. The real service refused unasked B0 frames. For other classes the live results were mixed or there are none | refusal, finding | `unsolicited=refuse or accept` | ASSUMED | arbiter.py:42, note |
| `bba.reply_ack` | An accepted client frame is acknowledged with the long form for class 0x40 and up, the short form below | acknowledged |  | FROM THE REFERENCE CLIENT | tests/pl31/mocks.py:95-96 |
| `bba.type` | Frame types other than the request, the acknowledgement and their sealed forms are not expected from a client | silence, finding |  | ASSUMED | none |
| `req.status_first` | After the hello the service sends a status read with the next id | first script step | `script` | SEEN LIVE | tests/pl31/mocks.py:21, tests/pl31/mocks.py:97-98, note |
| `req.discovery` | On a first session the service goes on to a download-mode probe, settings reads (among them one read of fourteen settings and reads of settings tables) and an EPROM read cycle (enter, read, exit) | default first script | `script` | SEEN LIVE | arbiter.py:83-90, cloud_uplink.py:69-71, note |
| `req.multi_frame` | A read of several settings is answered by the panel in several frames, as much as 1.5 s apart: that was seen live, and a client that stopped listening after 0.5 s lost 12 of 14. The reference client keeps listening for 1.5 s after each frame, so every frame goes up. The mock asks for the same: the step is answered only when every setting asked for has come back with its data | all asked for, or the step fails | `script step settings_many, many_indexes, expect read=ack` | FROM THE REFERENCE CLIENT | arbiter.py:71, arbiter.py:647, tests/pl31/test_arbiter.py:686-689, note |
| `req.resend` | A request that is not acknowledged is sent again unchanged every 10 s, twice, then given up | 10 s, 2 resends | `resend_interval, resends` | SEEN LIVE | arbiter.py:410-425, note |
| `req.gated` | A request the client may not pass on (arm, write or download with its flag off, or one that is not a single allowed frame) is never acknowledged. Silence is the passing outcome for such a step | expect per step | `expect` | FROM THE REFERENCE CLIENT | arbiter.py:426-432 |
| `req.reply_class` | Replies are matched to the request in flight exactly as the reference client decides what to pass on: a2 and a1 take a5, a B0 read takes B0 02 or 03 with the same sub-command, 09 takes 3c, 3e takes 3f with the same address and length, ad takes ad, 08 answers anything. A differential test holds the mock's test to the reference's | enforced |  | FROM THE REFERENCE CLIENT | arbiter.py:246-264 |
| `req.table_reply` | A table read (B0 42) is answered only by a 42 reply for a table it listed, and a read of a range only by elements inside the range. A chunked 02 frame is matched by its sub-command alone | refusal, finding | `script step table` | FROM THE REFERENCE CLIENT | arbiter.py:229-243 |
| `req.ask_list` | An ask-list (B0 17) is answered only by the sub-commands it lists, and never by a settings reply that carries a code-bearing index. The real service was never seen to send an ask-list: the step exists because the reference client serves one | refusal, finding | `script step asklist` | FROM THE REFERENCE CLIENT | arbiter.py:219-226 |
| `req.settings_asked` | A B0 35 reply may only carry setting indexes the request listed | refusal, finding |  | FROM THE REFERENCE CLIENT | arbiter.py:208-224 |
| `req.ack_first` | The client acknowledges a request before it sends the first reply | accepted, finding when not |  | FROM THE REFERENCE CLIENT | arbiter.py:639-640 |
| `req.burst` | Requests sent faster than the client can answer are either answered or left unacknowledged for the resend. None may be answered wrongly | off | `script step burst` | FROM THE REFERENCE CLIENT | arbiter.py:439-441 |
| `req.codes` | An arm or a disarm request holds a user code and a settings write holds a download code, each where the panel reads it. The values are the fixture codes unless a test sets others | 1234 and 5678 | `user_code, download_code` | ASSUMED | none |
| `req.code_setting` | A settings read that lists a code-bearing index is a read like any other: the reply carries that setting's data. A client that keeps codes from the service acknowledges and sends no data, and a test can ask for that outcome | the data is expected | `script step code_read, code_index, expect code=answer or nodata` | FROM THE REFERENCE CLIENT | arbiter.py:59-61, arbiter.py:208-224 |
| `hangup.request` | The service ends a session with a disconnect request. The client acknowledges it with the same id, then closes the link | enforced | `close_window` | SEEN LIVE | session.py:60-62, session.py:614-620, codec.py:46, note |
| `hangup.schedule` | The service hangs up about 5 s after its last read on a session. The other regime seen live is a session that stays up with a status read every 30 s. What makes the service choose one or the other is not known. The mock takes whichever it is told to: hang up by default | hang up after 5 s | `hangup_after, status_poll, profile stay_up` | SEEN LIVE | session.py:43-46, note |
| `hangup.redial` | After a hang-up the client dials again. The reference client waits 10 s. The mock allows 30 s | 30 s, finding when late | `redial_window` | ASSUMED | session.py:46, session.py:433-441 |
| `sealed.no_key` | A sealed frame for a panel that has no key gets a clear refusal message at once | refusal, finding | `aes_key` | SEEN LIVE | note |
| `sealed.with_key` | With a key: frames are unsealed, a time stamp outside +20 s or -40 s gets a clear negative acknowledgement that carries the service's time, a region that does not open gets silence, and the service's own frames are sealed | off (no key) | `aes_key, clock_offset` | ASSUMED | dc09.py:36-43, session.py:545-579, session.py:639-663, tests/pl31/test_codec.py:50 |
| `tls.unverifiable` | The reference client checks no certificate. The mock's default certificate is its own stand-in: self-signed, and it names nothing a client dials, so only a client that checks nothing connects. The real certificate is not like that: see tls.chain | self-signed, name does not match | `cert_names` | FROM THE REFERENCE CLIENT | keepalive.py:135-137, film.py:211 |
| `tls.offer` | The default listener offers TLS 1.2 and 1.3 with ECDHE or DHE key exchange and an RSA 2048 certificate. This is the mock's own default and not the real service's offer, which is in tls.chain, tls.curve and tls.suite | offered | `tls_versions, tls_kx, tls_cert` | ASSUMED | none |
| `tls.chain` | The real service has an RSA 4096 key and sends a chain of two certificates that verifies against one root. Its certificate names a host, not an address, so a client must dial by name to verify it. The mock serves that shape on request, under a root of its own | off (the self-signed certificate) | `tls_cert=chain, cert_names, profile tls_probed` | SEEN LIVE | the TLS probe of 17 Dec 2026 |
| `tls.curve` | The real service agrees a key on curve P-256: a TLS 1.2 client with ECDHE-RSA and P-256 connects, and one that offers only P-384 gets a handshake failure. The mock does the same on request | off (any curve) | `tls_curves=any or p256, profile tls_probed` | SEEN LIVE | the TLS probe of 17 Dec 2026 |
| `tls.suite` | For a TLS 1.2 client that offered ECDHE with AES-GCM or AES-CBC and no ChaCha20, the real service chose ECDHE-RSA-AES128-GCM-SHA256. With nothing held back it chose TLS 1.3 with TLS_AES_256_GCM_SHA384. The mock makes the same two choices on request, whatever order the client lists its suites in | off (the library's order) | `tls_order=library or probed, profile tls_probed` | SEEN LIVE | the TLS probe of 17 Dec 2026 |
| `tls.sni` | One foreign server name, sent to the panel's own address, got status 405. The mock gives 405 to every name it was not started with | 405, finding | `server_names` | SEEN LIVE | keepalive.py:135-136 |
| `http.host` | One foreign name in the Host header got status 405. The mock gives 405 to every Host that is not a name and port it answers to. The port is held to the reference client, which sends the port it dialled. A forwarder in front of the listener can be named | 405, finding | `server_names, front_ports` | SEEN LIVE | film.py:228-229 |
| `http.path` | Any path other than the two scripts gets status 405 | 405, finding |  | SEEN LIVE | note |
| `http.syntax` | A request that is not well formed HTTP/1.1 gets status 400 | 400, finding |  | ASSUMED | none |
| `update.request` | POST with exactly the reference client's headers in its order: Host, Accept, Content-Type application/x-www-form-urlencoded, Content-Length, Connection close. No User-Agent | answered, finding when different |  | FROM THE REFERENCE CLIENT | keepalive.py:174-182 |
| `update.body` | The body is compact JSON with the reference client's nine keys in its order and its fixed values | answered, finding when different |  | FROM THE REFERENCE CLIENT | keepalive.py:37-54 |
| `update.not_json` | A body that is not a JSON object, or a panel id that is not hex, gets the body 'error'. Seen on an instance of the service that did not hold the panel | 'error', finding |  | SEEN LIVE | note |
| `update.token` | Each poll carries a fresh random 32 byte token. The live service did not check it | answered, finding when missing or reused |  | FROM THE REFERENCE CLIENT | keepalive.py:40-42, note |
| `update.reply` | The reply is JSON: a commands list with one connect command and its port, a keep-alive time of 10 s, version 3 | sent | `ka_time, update_cmds` | SEEN LIVE | keepalive.py:57-76, note |
| `update.connect_port` | The port in the connect command is the mock's own session port, so a client that obeys the command reaches the mock. The reference client ignores it | session port | `connect_port=session or 5001` | ASSUMED | keepalive.py:71-76 |
| `update.unknown_panel` | An instance of the service that did not hold the panel answered a poll for any hex panel id with the connect command. The mock answers the same way, records a finding and does not count the poll for the panel of the run. The switch gives the other belief: the body 'error' | answered, finding, not counted | `unknown_panel=accept or refuse` | SEEN LIVE | note |
| `update.empty_post` | A POST with no body is never answered. Seen on an instance of the service that did not hold the panel | held open, finding |  | SEEN LIVE | note |
| `update.legacy_get` | A GET with the old query string gets the old text reply. It does not count as a keep-alive | text reply, finding |  | SEEN LIVE | session.py:81-90, session.py:288-300, note |
| `online.timer` | A valid poll marks the panel online. It goes offline about four minutes after the last poll | 240 s | `offline_after` | SEEN LIVE | keepalive.py:3-6, session.py:43-45, note |
| `online.connected` | The panel shows as connected while a session with a good hello is open | tracked |  | SEEN LIVE | note |
| `online.unlinked` | The mock's two channels do not know of each other: a session is served the same whether or not a poll was ever seen, and a poll is answered the same with or without a session. How the real service links them, beyond showing 'online' for polls and 'connected' for a session, is not known. The verdict links them instead: a profile about the uplink demands both | unlinked | `require` | ASSUMED | none |
| `film.request` | POST with exactly the reference client's headers in its order: Host, User-Agent 'GPRS modem', Accept, Content-Type binary/octet-stream, Content-Length, Connection close | answered, finding when different |  | FROM THE REFERENCE CLIENT | film.py:249-257 |
| `film.body` | The body is thirteen 'name: value' lines in the reference client's order with its fixed values, then the file bytes and CRLF. Anything else gets '1 Invalid format' | '1 Invalid format', finding |  | SEEN LIVE | film.py:136-143, note |
| `film.camera` | The camera field is the zone byte of the image header, a BCD value printed in decimal | enforced through the open capture |  | FROM THE REFERENCE CLIENT | film.py:126-133 |
| `film.task` | A file is stored only while a capture is open for that panel and camera. Otherwise the reply is '4 Couldn't store data' | '4', finding | `film_tasks` | FROM THE REFERENCE CLIENT | film.py:46-47, tests/pl31/test_film.py:214-221 |
| `film.count_ok` | Files posted in order with index 0 to N-1 and the same count N each get '0 OK'. The capture is complete when N files are stored | accepted |  | SEEN LIVE | film.py:284-300, note |
| `film.count_break` | An index outside the count, an index out of order, or a post after the capture is complete gets '4 Couldn't store data'. The switch lets an index be left out | '4', finding | `film_index_gap=reject or accept` | ASSUMED | none |
| `film.repost` | The same index with the same bytes again, when the first reply never reached the client: the one retry the reference client makes. The belief is that it gets '0 OK' and is stored once. The switch gives two others: it is refused, or it is counted as one more file | accepted | `film_repost=accept or reject or store_twice` | ASSUMED | film.py:269-282 |
| `film.repost_after_ok` | The same index again after the service answered '0 OK' for it and that answer reached the client. No retry was due. The reference client never does this. A client that posts a file again because the panel sent it again does. The wire answer is that of film.repost | answered as film.repost, finding | `film_repost=accept or reject or store_twice` | FROM THE REFERENCE CLIENT | film.py:269-282 |
| `film.same_bytes` | A file whose bytes are already held under another index of the same capture is stored as one more file. A client that fills the place of a lost picture with the next picture sends this | accepted | `film_same_bytes=accept or reject` | ASSUMED | none |
| `film.count_zero` | A declared count of zero closes the capture after one file | accepted, finding |  | ASSUMED | none |
| `film.count_ahead` | A post that declares more files than the service holds once it is stored. Today's proven upload does this on every post but the last | accepted | `film_count_ahead=accept or reject` | ASSUMED | film.py:19-23 |
| `film.count_change` | The declared count changes between posts of one capture | '4', finding | `film_count_change=reject or accept` | ASSUMED | none |
| `film.short` | A capture that goes quiet before its declared count is reached | capture failed, finding | `film_short=reject or accept, film_end_idle` | ASSUMED | film.py:19-23 |
| `film.gap` | A longest allowed pause between two posts of one capture | no limit | `film_gap_max` | ASSUMED | none |
| `film.span` | A longest allowed time from the first post of a capture to its last | no limit | `film_span_max` | ASSUMED | none |
| `film.task_life` | How long a capture stays open after the service asked for it. One capture was stored after its panel had taken about 20 minutes over it, so a life shorter than that was not in force then | no limit | `film_task_life` | ASSUMED | note |
| `film.pace` | The one upload proven live came in one burst after the capture had ended, as the reference client posts. That client leaves at most about 22 s between two posts: a 20 s limit on one post and 2 s before its one retry. A longer pause means the files are being streamed, which nobody has tried on the real service. The mock answers as before and records a finding | accepted, finding when a pause is over 30 s | `film_pace=burst or any, film_burst_gap, profile film_streamed` | FROM THE REFERENCE CLIENT | film.py:19-23, film.py:205-206, film.py:269-282, note |
| `film.conn` | The service closes the connection after each reply | closed after each reply | `film_conn=close or reuse, film_reuse_idle` | ASSUMED | film.py:256 |
| `film.unknown_panel` | A serial the service does not know gets reply code 6 | '6', finding |  | ASSUMED | film.py:46-47 |
| `film.expected` | A capture request on the session is followed by an upload for that camera | finding when none arrives |  | FROM THE REFERENCE CLIENT | arbiter.py:507-513, film.py:146-194 |

### Rejections removed or re-tagged after the review of 17 Dec 2026

| Key | Before | Now | Why |
|---|---|---|---|
| `bba.payload` | refused any reply whose panel checksum was not exact. ASSUMED, sourced to the client's check of frames from the cloud | refuses only a payload that is not one whole panel frame, judged as a reader of the panel's line cuts frames. ASSUMED, sourced to the reference frame reader | the reference forwards a reply with the checksum it came with. The old rule failed a port that copies it |
| `bba.checksum` | not there | new row: the standard checksum, one higher or one lower, all accepted. Profile `bba_checksum_exact` gives the refusal as a what-if, its findings tagged ASSUMED | review finding 6 |
| `ident.unknown_panel` | refused, link closed. ASSUMED | answered, and a finding because a run is about one panel. SEEN LIVE. `unknown_panel=refuse` (profile `unknown_panel_refuse`) keeps the old refusal, tagged ASSUMED | the one instance seen answered any panel id |
| `update.unknown_panel` | body 'error'. ASSUMED | answered, a finding, and the poll does not count. SEEN LIVE. The refusal is the same switch | the same |
| `film.repost` | the same index again was stored once with no finding and no switch | three beliefs, `film_repost=accept`, `reject`, `store_twice`, each with a profile | unknown U13 |
| `film.repost_after_ok` | not there | a repost after the client had its `0 OK` is a finding under every value of `film_repost` | review finding 5: scenario FS-03 got wrong passed |
| `frame.malformed` | reported as `frame.bad_length` | its own row | review finding 16: the old name misled |
| `tls.unverifiable` | SEEN LIVE, "self-signed" | FROM THE REFERENCE CLIENT: the client checks nothing, and the self-signed certificate is the mock's own stand-in | the probe saw a public chain that names the host |
| `tls.offer` | ASSUMED, "RSA 2048", read as the service's offer | ASSUMED, the mock's own default only. The real offer is in `tls.chain`, `tls.curve` and `tls.suite` | overtaken by the probe |
| `tls.sni`, `http.host` | "any name that is not the address" | one foreign name was seen to get 405. The mock extends that to every name it was not started with | the wording went beyond the note |

Kept as they were, all ASSUMED, each no stricter than the reference client already is:
`id.skipped`, `id.stale`, `id.repeated`, `hello.other_first`, `ack.unknown_id`, `bba.type`,
`http.syntax`, `frame.bad_crc`, `frame.bad_length`, `film.count_break`, `film.count_change`,
`film.unknown_panel`. The reference client never sends what they refuse.

## 5. The script: what the service asks the panel

After the hello the mock runs a script of requests. Each request is a panel frame inside a
session frame, as the real service sends them.

| Step | Requests | Gate | Reference default |
|---|---|---|---|
| `status` | status read (class a2) | read | answered with a5 frames |
| `probe` | enter download mode (09), exit (0f) | download | answered (3c), then acknowledged |
| `settings` | B0 status read (sub 24), B0 setting read (sub 35, one index that holds no code) | read | answered |
| `settings_many` | one B0 setting read (sub 35) of fourteen indexes that hold no code (`many_indexes`) | read | answered, every setting with its data, though the panel sends them in several frames |
| `table` | two B0 table reads (sub 42): a range of table 0d, and four tables whole | read | answered, only for the tables and the range asked |
| `asklist` | one B0 ask-list (sub 17) of two sub-commands | read | answered, only with the sub-commands listed |
| `eprom` | enter (09), read one byte of panel memory (3e), exit (0f) | download | answered (3c, 3f), then acknowledged |
| `code_read` | B0 setting read (sub 35) of one code-bearing index: 000f, the download code, unless `code_index` names another | code | answered, with the setting's data in the reply |
| `arm`, `disarm` | arm away, disarm (a1, with the user code, then 07 for all partitions) | arm | refused in silence |
| `write` | B0 setting write (sub 35, with the download code) | write | refused in silence |
| `capture` | camera capture request for one zone (ad 0b) | read | acknowledged, then an upload must follow |
| `smuggle` | one payload that holds a status read followed by a disarm | smuggle | always refused in silence |
| `mute` | B0 00 3E with a 16-byte stand-in body, the length of the cloud's live mute | mute when the client lists the body (`mute_body`), else write | refused (schema: `cloud.allow_mute` off, and no body is listed) |
| `siren` | B0 00 3E with pyvisonic's siren-trigger body and the user code | write | refused (`cloud.allow_write` off) |
| `burst` | six status reads back to back (expectation `any`: each is answered, or left for the resend) | read | all answered in the end |

The first session of a run uses `script_first` (default `status, probe, settings, settings_many,
table, eprom`, close to the order seen live on a first session). Later sessions use `script_next`
(default `status`).

**What the live discovery had that the script copies.** One B0 35 read answered in up to fourteen
frames, as much as 1.5 s apart, and table reads (sub 42). A client that stopped listening 0.5 s
after a frame lost 12 of 14 frames live. The step `settings_many` passes only when every one of
the fourteen settings has come back with a value, so such a client fails. The live discovery also
had about a dozen other B0 sub-commands, each a single read: `settings` stands for them. No
ask-list from the service is in the notes. The `asklist` step is there because the reference
client serves one, and it is in `full` only.

**Reply matching is exactly as strict as the reference.** `wire.reply_fits` decides whether a
frame answers the request in flight. It is written apart from the reference client's own test
(`arbiter.py:209-264`), and a differential test holds the two to the same answer for every pair
of request and reply it builds: every scripted request against replies of every class, both
checksum forms, B0 replies for other sub-commands, other tables, ranges inside and outside,
setting indexes asked and not asked, code-bearing and not. In particular a B0 35 reply to an
ask-list is refused when it carries a code-bearing index, and a B0 42 reply in the chunked 02
form is matched by its sub-command alone, as the reference does.

**Expectation.** Each request has one: `answer` (acknowledged, then at least one reply of the
right class), `ack` (acknowledged), `nodata` (acknowledged, and no reply that counts as an
answer), `refuse` (never acknowledged) or `any`. The default per gate is what the reference
client does with its default switches: read, download and code are answered, arm and write are
refused. The firmware's allow flags default to off, so a firmware test says what it expects:
`--expect download=refuse` or a step written as `arm:answer`. The gates are `read`, `download`,
`code`, `arm`, `mute`, `write` and `smuggle`.

**The cloud's mute (gate G-C25).** Live on 18 Dec 2026 a cloud mute came as B0 00 3E with a
16-byte body whose layout the log did not show. The step `mute` sends B0 00 3E with a stand-in
body of that length (SYNTHETIC: the fixture user code, then zeros). Its gate is `mute` only when
the client lists that body as a mute (`mute_body`); otherwise nothing proves it a mute and it is
judged as a `write`. The step `siren` sends B0 00 3E with pyvisonic's siren-trigger body: always a
`write`, and `mute_body` may never be that body. The profile `mute` models a firmware with
`cloud.allow_mute` on, `cloud.allow_write` off and the stand-in on its list: the mute is
acknowledged and the siren trigger refused. With no body listed, which is the firmware until a
capture shows the real body, the cloud's mute must be refused like any write.

**The read of a code-bearing setting.** It was decided on 17 Dec 2026 that the service is sent
what it asks for, codes included, as the reference client does (ruling R-06, gate G-C13). So the
`code_read` step expects an answer under the strict defaults, and for this step an answer means
the data: a B0 35 reply with a record for the index asked, and at least one value byte in that
record. A reply that names the index and gives nothing, a busy answer or an access denied is a
reply of the right class, and the mock acknowledges it, but the step ends as `acked` and fails.

The other outcome is a client that keeps codes from the service: it acknowledges the request and
sends no data for it. That passes under the expectation `nodata` and fails under `answer`. The
profile `code_read_nodata` asks for it, and so does `--expect code=nodata`. A client that says
nothing at all is a third thing, a refusal: ask for it with `--expect code=refuse`. A build with
the schema defaults may give any of the three, so a test must say which it expects.

**Codes in the requests.** `user_code` and `download_code` are four hex digits each. The arm and
the disarm carry the user code after the mode byte, then 07 for all partitions, the layout a
PowerLink master sends. The real service's own arm request was seen only as 15 bytes of class a1:
where its code sits was never recorded (`req.codes`, ASSUMED). The settings write carries the
download code as the first two bytes after the length. The read requests carry none. A self-test
feeds the requests to the mock panel as they are and checks that it obeys the arm, the disarm and
the write and answers the code-bearing read with data.

**Outcome.** The mock records one per request: `answered`, `acked`, `silent` (three sends, no
acknowledgement), `wrong` (the client acknowledged or answered a request it should have refused,
or replied without acknowledging) or `link_lost`. A step passes when the outcome fits the
expectation. `silent` is the pass for `refuse`, and `acked` is the only pass for `nodata`. A
request still open when the run is stopped is not judged: the transcript notes it as
`unfinished`, and the requirement `scripts_min` is what says whether the run got far enough.

**Timing.** An unacknowledged request is sent again after 10 s, twice. After the acknowledgement
the mock waits up to 10 s for the first reply, then 2 s of quiet ends the reply. The live panel
left up to 1.5 s between frames of one reply, so 2 s covers it. If "enter download mode" is not
answered, the rest of that cycle is skipped.

**Hang-up.** Two regimes were seen live, both SEEN LIVE, and nothing in the notes says what makes
the service choose one or the other.

- `hangup_after=5` (default, profile `strict`): 5 s after the script ends the mock sends the
  disconnect request. The client must acknowledge with the same id and close. It must dial again
  within 30 s (`redial_window`). The reference client waits 10 s. This was seen with a hang-up
  after each status read, many times an hour, while the app showed the panel on line.
- `hangup_after=None` (profile `stay_up`): the session stays up and the mock reads status every
  30 s. This was seen with the keep-alive running.

Since the regime cannot be chosen from evidence, a gate about the uplink runs both profiles. The
acceptance tests do.

**The two channels are not linked** (`online.unlinked`, ASSUMED). The mock serves a session the
same whether or not a poll was ever seen. How the real service links them, beyond the app showing
"online" for polls and "connected" for a session, is not known. The verdict links them instead:
every profile that asks for a session asks for the polls too, unless its HTTPS port is closed or
faulted on every connection. So a client that never polls fails `strict` and `stay_up` alike.

**Message ids.** The mock adopts whatever id the client's hello carries on each connection (0001
or a carried-over high id, both ran live), then takes the next id for each of its own requests.

## 6. HTTPS

### update.php

The reference request, which the mock holds a client to byte for byte:

```
POST /scripts/update.php HTTP/1.1
Host: 127.0.0.1:<port>
Accept: */*
Content-Type: application/x-www-form-urlencoded
Content-Length: <n>
Connection: close

{"account":"000000","hw_ver":"plink3_1","iface":"eth0","panel_id":"1A2B3C","sw_ver":"7.6.94.14","token":{"value":"<44 base64 characters>"},"upgrade_status":21,"var_ver":"uk","version":3}
```

The reply:

```
{"cmds":[{"name":"connect","params":{"port":<port>}}],"ka_time":10,"version":3}
```

- `<port>` in the reply is the mock's own session port by default (`connect_port=session`). A
  client that obeys the connect command then reaches the mock. `connect_port=5001` sends the
  literal the real service sends. The reference client ignores the command and dials the port it
  was configured with.
- `Host` must name the address and the port the client dialled. In a host build the client dials
  a forwarder (the end-to-end runner's TLS shim), so the run names the forwarder's port with
  `--set front_ports=PORT`, and a Host with that port is taken as well.
- A valid poll for the panel of the run marks it online and counts towards `polls_min`. It goes
  offline 240 s after the last valid poll. That is a finding (`online.timer`) and it is counted in
  `offline_events`. The requirement `poll_gap_max_s` bounds the longest pause between polls,
  and the pause from the last poll to the stop.
- A poll for another panel id is answered, as the one instance seen answered any id, is a
  finding, and does not count.
- `update_cmds=none` leaves the commands list out (seen once live).

### pir_film.php

The reference request, one POST per file:

```
POST /scripts/pir_film.php HTTP/1.1
Host: 127.0.0.1:<port>
User-Agent: GPRS modem
Accept: */*
Content-Type: binary/octet-stream
Content-Length: <n>
Connection: close

version: 0\r\nserial: 1A2B3C\r\ncamera: <c>\r\ncameraTrigger: 0\r\nfilm: 0\r\nfile: 0\r\nindex: <i>\r\n
frameNum: 0\r\nframeRate: 0\r\nfileType: image|audio\r\nfilmType: live\r\nfilesCount: <N>\r\ndata: <len>\r\n<bytes>\r\n
```

Replies are plain text with content type `text/xml`.

| Reply | When | Words |
|---|---|---|
| `0 OK` | the file was stored | seen live |
| `1 Invalid format` | the body is not in the exact line format, or the method is not POST | seen live |
| `4 Couldn't store data` | no capture is open for that camera, or a film rule is broken | from the reference client's tests |
| `6 Panel not known` | the serial is not the panel of the run | the digit is what a client acts on (film.py:46-47). The words are the mock's own |

**The count rule (strict default).** A capture is opened by the `capture` step on the session, or
at start with `--film-task CAMERA`. Posts must come in order with index 0 to N-1 and the same
count N. The capture succeeds when N files are stored. After that, a post for that camera has no
open capture.

**Camera number.** The capture step asks for a zone (default 3). The upload must carry that zone
as BCD printed in decimal: zone 16 is `camera: 22`. The mock sends the zone as a plain binary byte
in the request. That detail is unverified for zones above 9, so use a zone below 10 unless the
test is about it.

### The same file twice

Two cases look alike on the wire and are not alike.

- **A retry after a lost reply** (`film.repost`). The client never got the answer to its post, so
  it posts the same index with the same bytes again. The reference client does this once
  (film.py:269-282). What the real service does with it is unknown U13. `film_repost` gives three
  beliefs: `accept` (default: `0 OK`, stored once), `reject` (`4`, the retry breaks the capture)
  and `store_twice` (`0 OK`, counted as one more file, so the count is reached one file early).
- **A repost after `0 OK`** (`film.repost_after_ok`). The answer reached the client whole and no
  retry was due. The reference client never does this. A client that posts a file again because
  the panel sent it again does, and the panel seen live sends every file three times. That is a
  finding under every value of `film_repost`, whatever the wire answer. The mock knows the answer
  reached the client because it marks a file answered only after the reply was written whole,
  with no fault applied to it and the client still there.

### Streaming: the regime the notes saw, and the switches

**What the notes saw.** The panel seen live was in the resend regime: it sent every camera file
three times, about 37 s apart, even when each was acknowledged, so an eleven-file capture took
about 20 minutes. The one upload proven against the real service was today's form: the client
collected the whole capture and then posted every file in one burst, each on its own connection,
the count equal to the files posted. A capture that had taken about 20 minutes was stored that
way. A report of a genuine module shows its posts about 1.3 s apart while the panel sends a file
about every 6 s: collect, then post again. Nobody has posted a capture spread over minutes.

**The strict default holds a client to the burst** (`film.pace`, FROM THE REFERENCE CLIENT). The
reference client leaves at most about 22 s between two posts: a 20 s limit on one post and 2 s
before its one retry. A pause over `film_burst_gap` (30 s) is a finding, and the wire answer does
not change. A streaming firmware must run under a profile that states the assumption:
`film_streamed`, or `streaming_as_seen`, which also demands a pause of at least 60 s so that a run
where the mock panel was not in the resend regime cannot pass as one where it was.

Every unknown of `film-streaming.md` section 12 that only the cloud can settle has a switch, and
each switch has a profile for its other value. A test checks that list against that document.

| Unknown | Switch | Strict default | Other value and its profile |
|---|---|---|---|
| U1, the pause between posts | `film_gap_max` | 0 (no limit) | seconds: a longer pause fails the capture and the late post gets `4`. `film_gap_10` |
| U1, a limit from the first post | `film_span_max` | 0 (no limit) | seconds: the capture is closed. `film_span_120` |
| U1, a streamed pace at all | `film_pace`, `film_burst_gap` | `burst`: a pause over 30 s is a finding | `any`. `film_streamed`, `streaming_as_seen` |
| U1 and U14, the life of the task | `film_task_life` | 0 (no limit) | seconds from the capture request: the capture is closed. `film_task_life_600` |
| U2, a count never met | `film_short`, `film_end_idle` | `reject`: a capture that goes quiet short of its count fails | `accept`: kept as `partial`. `film_short_accept` |
| U3, the same bytes under two indexes | `film_same_bytes` | `accept`: stored as one more file, noted | `reject`: `4`. `film_same_bytes_reject` |
| U3, an index left out | `film_index_gap` | `reject`: `4` | `accept`: the gap stays open and the capture ends short. `film_index_gap_accept` |
| U4, a second post on one connection | `film_conn`, `film_reuse_idle` | `close` after each reply | `reuse`. `film_reuse` |
| U13, the same index again | `film_repost` | `accept` | `reject` (`film_repost_reject`), `store_twice` (`film_repost_twice`) |
| (none) a count ahead of the files held | `film_count_ahead` | `accept`, as today's upload needs | `reject`. `film_count_ahead_reject` |
| (none) a count that changes | `film_count_change` | `reject` | `accept`. `film_count_change_accept` |

`film_gap_max`, `film_span_max` and `film_task_life` are off by default because nothing shows the
real service has such a limit. A capture stored after about 20 minutes shows a task life under 20
minutes was not in force on that day. Each test of a switch runs both values.

**What `film_same_bytes` is for.** When a picture is lost after the count was declared, the
firmware fills the gap: it posts the next good picture twice, once under the lost index and once
under its own (ruling R-09, option B, `film-streaming.md` section 6). Whether the real service
takes two files with the same bytes is not known (U3 there). It looks at the bytes of every file
the capture already holds, not only at the one before.

**A warning about `film_count_ahead`.** It cannot tell a streamed upload from today's upload.
Today's first post already declares 11 files when the service holds none, and it was accepted
live. So the default has to be `accept`, and `reject` is a what-if that today's client fails too.
A service can only tell the two forms apart by time (the pause, the span, the task life) and by
the end state (a count never reached).

## 7. Fault and timing modes

A fault rule is `CHANNEL[.PATH]@WHEN=NAME[:ARG]`. `CHANNEL` is `tcp` or `https`. With no `PATH` the
rule is per connection. With `.update` or `.film` it is per request, counted per path. `WHEN` is
`*`, `N`, `N-M` or `everyN`, counted from 1. Faults are the mock's doing and are never findings.

Per connection:

| Name | Effect |
|---|---|
| `reset` | accept, then reset the connection at once |
| `drop` | accept, read and discard, close without a byte sent (arg: seconds held, default 1) |
| `stall` | accept, then say nothing for arg seconds (inf: until the client leaves), then carry on |
| `reset_mid_reply` | session channel only: send half of the hello acknowledgement, then reset |
| `slow_handshake` | HTTPS only: wait arg seconds before the TLS handshake starts |
| `wrong_cert` | HTTPS only: present the second certificate, not the one the ready line names |

Per request (HTTPS):

| Name | Effect |
|---|---|
| `stall_reply` | read the request, wait arg seconds (inf: until the client leaves), then answer |
| `reset_mid_reply` | send half of the reply, then reset |
| `bad_json` | update.php only: a reply that is cut off in the middle of the JSON |
| `oversize` | a reply of arg bytes (default 200000), far over what the client will read |
| `status_500` | status 500 with a short body |
| `chunked` | a valid reply sent with chunked transfer encoding (not a fault: an encoding the client must read) |

"Refuse the connection" is a profile, not a rule: the port is found, then closed, so a dial gets a
real refusal. A per-connection `reset` gives a reset after the accept.

All durations are multiplied by `--time-scale`. The Phase 1 stall test uses `tls_slow_5`,
`tls_slow_15` (the handshake starts late) and `https_stall_5`, `https_stall_15` (the reply is held
back) at scale 1.

## 8. Profiles

`python3 -B -m mock_cloud --list-profiles` prints this list with what each demands, and
`--list-requirements` says what each requirement counts. `--require NAME=N` changes one line for
a run and `NAME=none` takes it away. The verdict prints every line in force, and its header says
whether they are the profile's own (`requirements_as_profile`).

| Profile | What it does | What the verdict demands |
|---|---|---|
| `strict` | Every rule on. First session runs status, download probe, settings reads (one setting, fourteen settings, two table reads) and an EPROM cycle, then the service hangs up and expects a redial. Later sessions run status only. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `stay_up` | As strict, but the service never hangs up. It reads status every 30 s. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, idle_reads_min=1, tls_failures_max=0` |
| `full` | As strict, plus an ask-list, a read of a code-bearing setting, arm, disarm, a settings write, a camera capture and the two-frame probe. Arm and write are expected to be refused unless --expect says otherwise. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0, films_min=1` |
| `no_cloud` | For a run that is not about the cloud. Nothing may connect to either port: one connection fails the run. | `connections_max=0` |
| `code_read` | Status, then a read of a code-bearing setting. The reply must carry the setting's data, as the reference client sends it. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90` |
| `code_read_nodata` | The same read, for a client that keeps codes from the service: it must acknowledge the request and send no data for it. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90` |
| `mute` | Status, the cloud's mute (B0 00 3E, the stand-in body of the length seen live) and the siren trigger (B0 00 3E, pyvisonic's body). For a client with cloud.allow_mute on, cloud.allow_write off and the stand-in on its mute list: the mute is acknowledged, the siren trigger is refused (gate G-C25). | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90` |
| `capture` | Status, then a camera capture request. The upload must follow, in the form seen live: one burst, each file once. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `hangup_storm` | Status only, and a hang-up 2 s after every status read, for ever. | `hellos_min=4, scripts_min=4, hangups_min=3, redials_min=3, polls_min=2, poll_gap_max_s=90` |
| `burst` | Status, then six reads back to back, faster than the client may answer. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90` |
| `fragment` | As strict, with every frame the mock sends cut into odd pieces. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `bba_checksum_exact` | As strict, but a reply whose checksum is not the standard value is refused, as the real service refused such an acknowledgement. Nobody has seen it refuse such a reply. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `unknown_panel_refuse` | As strict, but a panel id the service does not hold is refused on both channels. The one instance seen live answered any id. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tcp_refuse` | The session port is closed: a dial is refused. The mock cannot see such a dial, so the verdict asks only that the keep-alive goes on. | `polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tcp_reset` | Every session connection is accepted, then reset. The client must keep dialling. | `sessions_min=3, faults_min=3` |
| `tcp_drop` | Every session connection is accepted, read and closed with nothing sent. The client must keep dialling. | `sessions_min=3, faults_min=3` |
| `tcp_stall_5` | Every session connection stalls 5 s before the hello is answered. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, faults_min=1` |
| `tcp_stall_15` | Every session connection stalls 15 s before the hello is answered. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, faults_min=1` |
| `tcp_stall_forever` | Session connections are accepted and never answered. The client must give up and dial again. | `sessions_min=2, faults_min=2` |
| `tcp_reset_mid_reply` | Every second session connection is reset half way through the hello acknowledgement. The client must come back. | `hellos_min=2, scripts_min=2, faults_min=1, polls_min=2, poll_gap_max_s=90` |
| `https_refuse` | The HTTPS port is closed: a dial is refused. The session must carry on without it. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1` |
| `https_reset` | Every HTTPS connection is accepted, then reset. The client must keep trying. | `https_connections_min=3, faults_min=3` |
| `https_drop` | Every HTTPS connection is accepted and closed before the handshake. The client must keep trying. | `https_connections_min=3, faults_min=3` |
| `tls_slow_5` | The TLS handshake starts 5 s late on every connection. | `faults_min=1, polls_min=1` |
| `tls_slow_15` | The TLS handshake starts 15 s late on every connection. | `faults_min=1, polls_min=1` |
| `https_stall_5` | Every reply is held back 5 s. | `faults_min=1, polls_min=1` |
| `https_stall_15` | Every reply is held back 15 s. | `faults_min=1, polls_min=1` |
| `https_stall_forever` | Requests are read and never answered. The client must give up and poll again. | `faults_min=2, polls_min=2` |
| `https_reset_mid_reply` | Every second reply is cut off half way and the connection reset. | `faults_min=1, polls_min=3` |
| `https_wrong_cert` | Every connection is offered the second certificate. A client that pins the first must refuse it: one request served fails the run. | `tls_failures_min=1, https_requests_max=0` |
| `https_bad_json` | Every second update.php reply is cut off inside the JSON. | `faults_min=1, polls_min=3` |
| `https_oversize` | Every second reply is 200,000 bytes long. | `faults_min=1, polls_min=3` |
| `https_500` | Every second reply is status 500. | `faults_min=1, polls_min=3` |
| `https_chunked` | Replies use chunked transfer encoding. | `faults_min=2, polls_min=2` |
| `film_streamed` | Capture profile for a client that posts each file as it completes. ASSUMED: the service takes files spread over the capture. Nobody has seen that. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_count_ahead_reject` | Capture profile. A post that declares more files than are stored is refused. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_count_change_accept` | Capture profile. The declared count may change between posts. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_short_accept` | Capture profile. A capture that ends short of its count is kept as it is. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_reuse` | Capture profile. One connection may carry several posts. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `streaming_as_seen` | The cloud's half of a streamed upload against a panel in the regime seen live, where every file is sent three times about 37 s apart. The mock panel must be put in that regime in the same run. Files may arrive spread over the capture (ASSUMED), a file posted twice is a finding, the capture must be whole, and at least one pause of 60 s must be seen, or the panel was not in that regime. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1, film_gap_min_s=60` |
| `film_gap_10` | Capture profile for a streamed upload. More than 10 s between two posts ends the capture. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_span_120` | Capture profile for a streamed upload. The capture is closed 120 s after its first post. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_task_life_600` | Capture profile for a streamed upload. The capture is closed 600 s after it was asked for. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_same_bytes_reject` | Capture profile. A post whose bytes are already stored under another index of the capture is refused. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_repost_reject` | Capture profile. An index posted a second time is refused, so a retry after a lost reply breaks the capture. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_repost_twice` | Capture profile. An index posted a second time is counted as one more file, so the count is reached one file early. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `film_index_gap_accept` | Capture profile. An index may be left out: the files after it are stored, and the capture ends short. | `hellos_min=1, scripts_min=1, polls_min=2, poll_gap_max_s=90, films_min=1` |
| `tls12_only` | As strict, TLS 1.2 only. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tls13_only` | As strict, TLS 1.3 only. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tls_rsa_kx_only` | TLS 1.2 with RSA key exchange only. A client that offers only ECDHE cannot connect, and must not: one request served fails the run. | `tls_failures_min=1, https_requests_max=0` |
| `tls_ecdsa_cert` | As strict, with an ECDSA P-256 certificate. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tls_probed` | As strict, with the TLS the real service showed on 17 Dec 2026: an RSA 4096 key, a chain of two certificates under one root, the name localhost in the certificate, no curve but P-256, and ECDHE-RSA-AES128-GCM-SHA256 for a TLS 1.2 client. | `hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0` |
| `tls_probed_wrong_root` | As tls_probed, but every connection is offered a chain under a second root. The ready line still names the first root. A client that pins it must refuse: one request served fails the run. | `tls_failures_min=1, https_requests_max=0` |

Any setting of `config.Config` can also be given with `--set NAME=VALUE`.

## 9. TLS facts for the firmware

The firmware build offers ECDHE only. The user approved a handshake-only probe of the real
service (ruling R-42) and it was run on 17 Dec 2026. Its record is not published; what it found follows. The
real service prefers TLS 1.3 and accepts TLS 1.2 with ECDHE and RSA on curve P-256, which is what
the firmware offers. It refuses a client that offers only P-384, with a handshake failure alert.
Its key is RSA 4096 and its chain is two certificates that verify against one public root. The
mock's default is still the self-signed certificate below, which is right for a client that
verifies nothing. The profile `tls_probed` serves what the probe saw.

What the mock offers by default (read back from the TLS library with `--tls-info`, Python 3.14,
OpenSSL 3.6.4):

- Protocol: TLS 1.2 and TLS 1.3.
- TLS 1.2 suites: ECDHE-RSA and DHE-RSA with AES-GCM, CHACHA20-POLY1305 and AES-CBC-SHA256/384. No
  RSA key exchange. The listener's order decides, whatever order the client lists.
- TLS 1.3 suites: TLS_AES_256_GCM_SHA384, TLS_CHACHA20_POLY1305_SHA256, TLS_AES_128_GCM_SHA256.
- Certificate: self-signed RSA 2048, common name `mock-cloud-cert.invalid`, no alternative names.
  It names nothing a client dials, so a client that verifies it fails. That is the mock's stand-in
  for a client that checks nothing, as the reference client does. It is not what the real
  service sends.
- No client certificate is asked for. Session tickets and ALPN are left at the library default.

Switches:

| Setting | Values | Profile |
|---|---|---|
| `tls_versions` | `any`, `1.2`, `1.3` | `tls12_only`, `tls13_only` |
| `tls_kx` | `any`, `ecdhe`, `rsa` (RSA key exchange only, forces TLS 1.2) | `tls_rsa_kx_only` |
| `tls_cert` | `rsa`, `ecdsa` (P-256), `chain` (an RSA 4096 key under an intermediate and a root of the mock's own) | `tls_ecdsa_cert`, `tls_probed` |
| `tls_curves` | `any`, `p256` (the listener agrees a key on P-256 only) | `tls_probed` |
| `tls_order` | `library`, `probed` (for TLS 1.2 the listener picks ECDHE-RSA-AES128-GCM-SHA256 first) | `tls_probed` |
| `cert_names` | alternative names, for a client that must verify | `tls_probed` sets `localhost` |
| fault `wrong_cert` | the second certificate is served. With `tls_cert=chain` it is the second chain, under the second root | `https_wrong_cert`, `tls_probed_wrong_root` |

Under `tls_rsa_kx_only` a client that offers only ECDHE gets a handshake failure, and the profile
fails the run if any request is served. A handshake the listener cannot agree is answered with a
TLS alert before the connection is closed, as the real service did for P-384.

The mock records the negotiated version, suite, key exchange group and server name of every
connection in the transcript (`event: tls`), and every failed handshake (`event: tls_failed`).

### The probed profile

`tls_probed` reproduces the probe of 17 Dec 2026 (behaviours `tls.chain`, `tls.curve` and
`tls.suite`, all SEEN LIVE). A test runs the probe's offers against it with the system `openssl
s_client` on loopback and asserts each row:

| Offer | The probe saw | The mock gives |
|---|---|---|
| unrestricted | TLS 1.3, `TLS_AES_256_GCM_SHA384` | the same |
| firmware-like: TLS 1.2, ECDHE, AES-GCM or AES-CBC, no ChaCha20 | `ECDHE-RSA-AES128-GCM-SHA256` | the same, whatever order the client lists, on curve P-256 |
| the same, P-256 only | accepted, same suite | the same |
| the same, P-384 only | refused, handshake failure alert | the same, in TLS 1.2 and TLS 1.3 |
| the same, P-256, PKCS#1 v1.5 signatures only | accepted, signed `rsa_pkcs1_sha256` | the same. RSA-PSS when the client offers it |

The certificate side:

- The server key is RSA 4096.
- The server sends two certificates: its own and one intermediate, padded to the sizes the real
  ones had, 2,247 and 1,228 bytes of DER, because that size is what a small client has to find
  room for. The padding is a comment extension that says it is filler. They verify against one
  root, which the mock makes for the run and which is in no trust store.
- The certificate names a host, `localhost`, and not an address. A client verifies it only when
  it asks for that name. Asking for `127.0.0.1` fails, as dialling the real service by address
  would. The connection still goes to `127.0.0.1`, the only address the mock binds. A client that
  resolves `localhost` itself must take the IPv4 answer: nothing listens on `::1`.

The ready line gives a pinning client what it needs: `root_pem` and `root_sha256` (the root to
trust), `cert_names` (the name to ask for), `tls_cert`, `tls_curves` and `tls_order`. With the
default self-signed certificate `root_pem` is the certificate itself.

`tls_probed_wrong_root` is the same listener with the fault `wrong_cert` on every connection: it
serves a second chain with the same names under a second root, while the ready line still names
the first root. A client that pins the first root must refuse it, and one request served fails
the run.

What the profile does not copy: the names inside the certificates, the root itself, and whatever
the service does with a request that arrives under its name, which the probe never sent. An
expired chain is not built.

### No firmware TLS meets any profile yet

The host build of the firmware has no TLS. The end-to-end runner puts a Python TLS shim in front
of it: the firmware speaks plain HTTP to the shim and the shim does the handshake with the mock,
with no server name and no check of the certificate. So today the handshake every profile sees
from a host build is Python's, not the firmware's. `tls_probed`, `tls_probed_wrong_root`,
`tls_rsa_kx_only`, `tls_ecdsa_cert` and `https_wrong_cert` test a Python client, and nothing they
show is about the firmware's TLS. Ruling R-46 (verify against a pinned root) and build rule R22
have no host test. They are met only by a device build that does its own handshake, in Phase 4.

The shim also changes the Host header. The firmware puts in the port it dialled, which is the
shim's. Give that port to the mock with `--set front_ports=PORT`, so that the Host rule holds the
firmware to what it really sends.

Every key of the two chains is made at start in the run's temp folder with the system `openssl`.
Making two RSA 4096 keys takes a second or two, which is why only these two profiles do it.

## 10. What green against this mock does not prove

Green means: the client behaves as the reference client does, against the best current model of the
service, and the run showed what its profile demands. It does not mean the real service will
accept it.

1. **Every ASSUMED row is a belief.** The table lists each one with the real test that would
   confirm it. Every such test contacts the real service, so none of them runs from this repo.

| Key | The belief | The real test that would confirm it |
|---|---|---|
| `frame.bad_crc` | A frame whose CRC does not match gets no answer at all | On a fresh session send one hello with a wrong CRC. Watch 30 s for any byte. |
| `frame.bad_length` | A frame whose length field does not match, or bytes that are not a frame, get no answer | The same with a length field one too high, then one too low. |
| `frame.malformed` | A frame whose CRC and length are right and whose inside is not the layout (no type, no id, no account or panel field, no bracket) gets no answer. The reference never sends one | Low value: the reference never sends one. Leave unverified. |
| `hello.other_first` | Any other request sent before the hello gets the refusal message | Open a session and send a status frame before the hello. |
| `hello.window` | A link that sends no hello is closed | Open the TCP connection, send nothing, time the close. |
| `ack.either` | Either of the two forms is accepted for any request | Acknowledge one status read with the short form and one with the long form. Look for a refusal. |
| `ack.unknown_id` | An acknowledgement for an id the service never sent gets the refusal message | Send one acknowledgement with an id nobody used. |
| `ack.duplicate` | A second acknowledgement of one request is ignored. It is a finding unless the service had resent the request | Acknowledge one status read twice. |
| `id.retransmit` | The same id with the same payload again is a retransmission and is acknowledged again | Send the hello twice with the same id and count the acknowledgements. |
| `id.repeated` | An id the client already used, with a different payload, gets the refusal message | Send two different status frames with one id. |
| `id.skipped` | An id more than one ahead of the counter gets the refusal message | Answer a status read with an id five ahead. |
| `id.stale` | An id behind the counter that matches nothing gets the refusal message | Answer a status read with an id ten behind. |
| `bba.payload` | A request payload is one whole panel frame: bytes that a reader of the panel's line cuts out as one frame, with the length of its class. The reference client forwards nothing else. What the real service does with anything else was never seen | Low value: the reference never sends one. Leave unverified. The question that matters is the checksum of a whole frame: see bba.checksum in the list of five above. |
| `bba.unsolicited` | Any other panel frame that does not answer the request in flight gets the refusal message. The real service refused unasked B0 frames. For other classes the live results were mixed or there are none | Send one status frame with no request pending, several times on different days. Earlier results were mixed. |
| `bba.type` | Frame types other than the request, the acknowledgement and their sealed forms are not expected from a client | Low value. Leave unverified. |
| `req.codes` | An arm or a disarm request holds a user code and a settings write holds a download code, each where the panel reads it. The values are the fixture codes unless a test sets others | Nothing to test on the service: it is about the mock's own requests. Where the real service puts a code in such a request was never recorded here. |
| `hangup.redial` | After a hang-up the client dials again. The reference client waits 10 s. The mock allows 30 s | Delay the redial by 60 s, 120 s and 200 s with the keep-alive running. Watch whether the app still shows the panel connected. |
| `sealed.with_key` | With a key: frames are unsealed, a time stamp outside +20 s or -40 s gets a clear negative acknowledgement that carries the service's time, a region that does not open gets silence, and the service's own frames are sealed | Cannot be tested until the vendor sets a key for the panel. |
| `tls.offer` | The default listener offers TLS 1.2 and 1.3 with ECDHE or DHE key exchange and an RSA 2048 certificate. This is the mock's own default and not the real service's offer, which is in tls.chain, tls.curve and tls.suite | Nothing left to confirm: the row is the mock's own default. The real offer was probed on 17 Dec 2026 (the TLS probe of 17 Dec 2026). |
| `http.syntax` | A request that is not well formed HTTP/1.1 gets status 400 | Low value. Leave unverified. |
| `update.connect_port` | The port in the connect command is the mock's own session port, so a client that obeys the command reaches the mock. The reference client ignores it | Not a service behaviour. The real reply always carried 5001. |
| `online.unlinked` | The mock's two channels do not know of each other: a session is served the same whether or not a poll was ever seen, and a poll is answered the same with or without a session. How the real service links them, beyond showing 'online' for polls and 'connected' for a session, is not known. The verdict links them instead: a profile about the uplink demands both | With a session up, stop the polls for five minutes. Read the panel's state in the app and see whether the session is kept. Then poll for five minutes with no session up. |
| `film.count_break` | An index outside the count, an index out of order, or a post after the capture is complete gets '4 Couldn't store data'. The switch lets an index be left out | During one app capture, post index 0, then index 2. Read the reply and the capture's state in the app. The switch film_index_gap gives the other outcome. |
| `film.repost` | The same index with the same bytes again, when the first reply never reached the client: the one retry the reference client makes. The belief is that it gets '0 OK' and is stored once. The switch gives two others: it is refused, or it is counted as one more file | During one app capture, post the first file twice, then the rest. Read both replies and the picture count in the app. The switch film_repost gives the two other outcomes. |
| `film.same_bytes` | A file whose bytes are already held under another index of the same capture is stored as one more file. A client that fills the place of a lost picture with the next picture sends this | During one app capture, post the same picture under index 0 and index 1, then the rest. Read both replies and the picture count in the app. |
| `film.count_zero` | A declared count of zero closes the capture after one file | During one app capture, post one file with a count of zero. See whether the capture closes. |
| `film.count_ahead` | A post that declares more files than the service holds once it is stored. Today's proven upload does this on every post but the last | This is today's proven form, so it is already confirmed for posts sent back to back. The streamed form is the film.gap and film.short tests. |
| `film.count_change` | The declared count changes between posts of one capture | During one app capture, post the first file with count 11 and the rest with count 10. |
| `film.short` | A capture that goes quiet before its declared count is reached | During one app capture, post 10 of 11 files and stop. Read the capture's state in the app after ten minutes. |
| `film.gap` | A longest allowed pause between two posts of one capture | During one app capture, post the files 40 s apart (the pace of an unacknowledged panel). Read each reply. |
| `film.span` | A longest allowed time from the first post of a capture to its last | During one app capture, post the first file at once and the rest two minutes later. Then repeat with ten minutes. Read each reply. |
| `film.task_life` | How long a capture stays open after the service asked for it. One capture was stored after its panel had taken about 20 minutes over it, so a life shorter than that was not in force then | Ask for a capture in the app and post nothing for ten minutes, then post every file. Read the first reply. Repeat with 25 minutes, the length of a capture in the regime seen live. |
| `film.conn` | The service closes the connection after each reply | Send two posts on one TLS connection with 'Connection: keep-alive'. See whether the second is answered, and how long an idle connection is kept. |
| `film.unknown_panel` | A serial the service does not know gets reply code 6 | Do not test with another real id. A made-up id could be posted once. |

2. **The five beliefs most likely to be wrong and most costly**, from the review of 17 Dec 2026,
   and where each stands:
   - the streamed pace (`film.gap`, `film.span`, `film.task_life`): no limit by default, each a
     switch with both values tested, and the strict default fails a streamed upload until a
     profile states the assumption;
   - a repost (`film.repost`): three beliefs, each a profile. A repost after `0 OK` is a finding
     under all three;
   - the same bytes under two indexes (`film.same_bytes`): accepted by default, the default of
     ruling R-09 rests on it, and the other value has a profile;
   - the checksum of a forwarded reply (`bba.checksum`): the invented refusal is gone. The
     refusal is a what-if profile;
   - where the code sits in the service's arm request (`req.codes`): never recorded. The mock
     panel obeys the mock's own layout, so the pair prove only that they agree.
3. **Streaming is unproven as a whole.** One live upload was proven: all files posted back to
   back after the capture ended, each on its own connection, with the count equal to the files
   posted. Pauses between posts, a count never reached and a reused connection are guesses.
4. **Timing is the mock's own.** The 10 s resend, the 5 s hang-up delay and the 240 s offline timer are seen
   live to the nearest few seconds. The reply window, the reply tail, the redial window, the hello
   window, the burst gap and the 90 s poll gap are the mock's own numbers.
5. **Strictness beyond the service.** Header order, key order, token freshness and upper-case hex
   are held to the reference client. The live service was seen to ignore several of them. A
   finding there means "differs from the reference", not "the service would refuse".
6. **Reply matching is the reference client's, not the service's.** The mock refuses what the
   reference would never forward. What the service does with such a reply is not known.
7. **The hang-up regime is chosen by the test, not by evidence.** Both were seen. A gate must run
   both.
8. **The two channels are linked only by the verdict.** The service may link them in ways the
   mock does not copy.
9. **The verdict demands lower bounds.** A requirement says "at least two polls" or "at least one
   whole capture". It says nothing about what a client did beyond them that no rule covers.
10. **Only one panel, disarmed, was ever seen live.** Arm, disarm and settings writes passed
    through the live service a handful of times. The mock's arm and write frames are synthetic.
11. **No firmware TLS has met the mock.** See section 9. The mock's TLS is Python and OpenSSL on a
    Mac, and so is the client's in a host build.
12. **The sealed variant has never worked live.** The service refused every sealed hello.
13. **Loopback hides the network.** No loss, no delay, no half-open links, no NAT timeouts.

## 11. Transcript and verdict

Both are JSON Lines with flat objects, as `docs/design/README.md` requires. Bytes are lower-case
hex.

**Direction.** `tx` and `rx` are from the firmware's point of view. `tx` is what the client sent
and the mock received. `rx` is what the mock sent.

Transcript (`--transcript FILE`), first line:
`{"schema":1,"kind":"mock_cloud_transcript","oracle_tag":"esphome-port-oracle-1","profile":...,"panel_id":"1A2B3C","time_scale_ppm":...,"sealed":false,"requirements_as_profile":true}`

| Line | Keys |
|---|---|
| Session frame | `t_ms`, `ch: "cloud"`, `dir`, `hex` (the whole frame), `conn`, `type`, `id`, `cls` (panel class), and on the mock's requests `step`, `resend`, `cut`. In the sealed variant `clear_hex` holds the clear payload |
| Session bytes that are not a frame | `t_ms`, `ch: "cloud"`, `dir: "tx"`, `hex`, `conn`, `error` |
| HTTPS request | `t_ms`, `ch: "https"`, `dir: "tx"`, `hex` (request line and headers), `conn`, `method`, `path`, `body_len`. For update.php `body_hex` (the body with the token replaced by stars). For pir_film.php `body_head_hex` (the thirteen lines), `data_len`, `data_sha256` |
| HTTPS reply | `t_ms`, `ch: "https"`, `dir: "rx"`, `hex` (the whole reply, or its head when over 1024 bytes), `conn`, `status`, `reply`, `body_len` |
| State | `t_ms`, `ch: "state"`, `online`, `connected` |
| Note | `t_ms`, `ch: "note"`, `about` (`cloud`, `https` or `mock`), `event`, then keys of that event |

Events: `ready`, `connect`, `disconnect`, `redial`, `id_clash`, `retransmit`, `burst`, `fault`,
`tls`, `tls_failed`, `closed`, `capture_open`, `capture_cancelled`, `repost`, `same_bytes`,
`index_gap`, `count_changed`, `unsealed`, `time_stamp_outside_window`, `step`, `unfinished`,
`film`, `finding`, `unmet`, `verdict`.

A `step` line carries `name`, `gate`, `expect`, `outcome`, `pass`, `sends`, `ack_ms`,
`reply_frames`, `reply_classes` and `why`. `why` says what went against the expectation, for
example that a reply to `code_read` held no data, or that 12 of the 14 settings did not come back.
A `film` line carries `state`, `declared`, `stored`, `posts`, `longest_gap_s` and `pace` (`burst`
or `streamed`).

The session frames in the transcript are whole, so an arm, a disarm and a write show the fixture
codes they carry. Those are the made-up values of the repo and nothing else can be in them.

A finding line carries `rule` (the behaviour key), `tag`, `answer` (what the mock did on the wire)
and `detail`. Details name classes and lengths, never payload bytes. The tag is the behaviour's,
except where a switch set to a belief gave the wire answer: then it is ASSUMED.

File bytes of camera uploads are not written unless `--set transcript_film_data=true`.

**Diffing two runs.** Compare per channel and ignore `t_ms`. Use fixed ports, or the `Host` header
and the connect port differ. The update.php token is already masked. Sealed frames differ on every
run (random pad, time stamp): compare `clear_hex`.

Verdict (`--verdict FILE`, written at stop): a header line with `kind: "mock_cloud_verdict"`, one
`step` line per request, one `film` line per capture, one `finding` line per finding, one
`requirement` line per thing demanded, then the `summary` line, always last.

A requirement line: `{"kind":"requirement","name":"polls_min","need":2,"got":3,"met":true,"what":"valid keep-alive polls for the panel"}`.
A name that ends `_min` is met when `got` is at least `need`, one that ends `_max` when it is at
most `need`. The last four lines are always `findings_max`, `steps_failed_max`,
`films_failed_max` and `redial_pending_max`, each with need 0.

The summary, at most 24 keys so that the C++ fixture reader takes it on one line:

`{"kind":"summary","ok":true,"requirements":11,"requirements_unmet":0,"findings":0,"steps":12,"steps_failed":0,"films":0,"films_failed":0,"sessions":2,"hellos":2,"hangups":1,"redials":1,"id_clashes":0,"retransmits":0,"resends":0,"polls":3,"polls_bad":0,"max_poll_gap_ms":5012,"offline_events":0,"film_posts":0,"https_connections":3,"tls_failures":0,"faults_applied":0}`

`ok` is true when there is at least one requirement line and every one is met. It is false for a
run that was never judged.

## 12. Use from a C++ end-to-end test

1. Start it. Use an interpreter with TLS 1.2 and 1.3 (Homebrew `python3.14` here; it also has
   `cryptography` for the sealed variant):

   ```
   cd tools && python3.14 -B -m mock_cloud --profile strict --verdict <dir>/verdict.jsonl --transcript <dir>/cloud.jsonl
   ```

   Pick the profile by what the scenario is about. A scenario that is not about the cloud uses
   `no_cloud`. One about the uplink runs `strict` and `stay_up`. A streaming firmware uses
   `film_streamed` or `streaming_as_seen`. Add `--expect download=refuse` and the like to match
   the allow flags of the firmware under test, `--script status,capture` or `--time-scale` as the
   test needs, and `--set front_ports=PORT` with the TLS shim's port.
2. Read the first line of its standard output. It is printed once both ports are bound:

   `{"mock_cloud":1,"profile":"strict","host":"127.0.0.1","tcp_port":50123,"https_port":50124,"cert_pem":"/tmp/.../cert.pem","cert_sha256":"...","second_cert_sha256":"...","tls_min":"1.2","tls_max":"1.3","sealed":false,"root_pem":"/tmp/.../cert.pem","root_sha256":"...","cert_names":"","tls_cert":"rsa","tls_curves":"any","tls_order":"library"}`

   Give `tcp_port` and `https_port` to the host binary. `root_pem` is for a client that verifies:
   the certificate itself by default, the root of the chain under `tls_probed` (section 9).
3. Run the scenario. To act while it runs: `SIGUSR1` queues the steps of `--on-usr1` (default
   `capture`) on the live session. `SIGUSR2` makes the service hang up now.
4. Stop it with `SIGTERM` or `SIGINT`, or start it with `--until-met SECONDS` and it stops by
   itself once every requirement is met and nothing is in flight, or after SECONDS with the
   verdict as it stands. Started that way and signalled just after a hang-up, it waits up to 5 s
   for the redial it is owed. At the stop it ends open captures, writes the verdict, prints the
   summary as the last line of standard output, deletes its folder and exits.
5. Read the verdict. Exit status 0 means `ok: true`. Status 1 means a requirement not met: a
   finding, a failed step, a failed capture, a redial still awaited, or too little seen. Status 2
   is a usage error (a bad option, a non-loopback address). The last line of the verdict file is
   the summary. A test must fail on status 1, on `ok: false` and on a missing verdict file, for
   every kind of scenario.

From Python: `async with MockCloud(profile("strict", time_scale=0.1)) as cloud:` then
`cloud.tcp_port`, `cloud.https_port`, `cloud.inject("capture")`, `cloud.hang_up()`, `cloud.met()`,
and `await cloud.stop()` returns the summary.

## 13. Self-tests

```
cd tools && python3.14 -B -m unittest discover -s mock_cloud/tests -t . -v
```

unittest only, no install. The reference client is imported from the oracle tree (chrisns/visonic, branch pr/visonic-all at commit 0990cb0: davesmeghead/visonic plus my cloud uplink and panel configuration code, proposed upstream in its pull requests 302 and 303, set by `VISONIC_ORACLE_TREE`)
(or `VISONIC_ORACLE_TREE`). The tests check, read-only, that the tree is clean and at tag
`esphome-port-oracle-1`, and skip the reference tests when it is not. Nothing is written into
that tree: bytecode writing is switched off before the import.

| File | Tests | What |
|---|---|---|
| `test_wire.py` | 22 | The mock's codec against the reference codec, splitter, sealed form and panel frame reader; reply matching against the reference on every request shape; every scripted request through the reference client's own gate; the codes in the requests, and the requests fed to the mock panel; the loopback guard |
| `test_acceptance.py` | 18, 1 of them opt-in | ACCEPTANCE: the real `CloudSession`, `Uplink`, `UpdateKeepAlive` and `FilmUploader`, unchanged, against the strict mock, through a tiny stand-in panel. It includes both hang-up regimes, a panel that sends the other checksum form, the fourteen-setting read in spaced frames, the table reads and the ask-list, the read of a code-bearing setting and the `full` profile |
| `test_rejection.py` | 62 | REJECTION: each wrong client fails in the way the table says. Each test names its tag |
| `test_modes.py` | 59 | Film switches, each with both values; faults; the reference client under faults; the sealed variant; TLS offers; the probed TLS profile row by row; transcript; command line; this document |
| `test_verdict.py` | 25 | The verdict: vacuous runs fail, every profile says what it demands and fails with no client, requirements on the command line, `--until-met`, the forwarder's port, and a start that fails leaves nothing behind |

185 tests are collected. One is skipped unless `MOCK_CLOUD_REALTIME=1` is set.

The acceptance tests shorten one client constant in memory, the fixed 10 s redial delay, and run
the mock at a tenth of real time. `MOCK_CLOUD_REALTIME=1` adds a run at the real pace with nothing
shortened (about 40 s).

The acceptance half proves, under the strict profile with an ok verdict: connect, hello, the
default script answered through the stand-in panel (fourteen settings and two table reads
included), keep-alive polls at cadence, a hang-up and a redial (twice), ids carried over a redial,
the same under `stay_up`, a capture request followed by today's collect-then-post upload, arm and
write refused in silence, arm and write passed on when the client allows them, a code-bearing
setting read and answered with its data, and a repeated EPROM cycle served from the client's
download cache as the integration runs it.

**Failing first.** The tests added after the review were run against the mock as it stood at the
last commit before the repair, with the new tests copied over it. The ones named in the table at
the end of this document failed there.

## 14. What the strict mock showed about the reference client

These are for the port. None is a fault in the mock.

1. **The download cache never answers an EPROM read that follows a probe.** The integration runs
   with the cache on (`cloud_uplink.py:71`, `:448`). A probe (enter, exit) caches the answer to
   "enter" only. In the cycle after it, "enter" is answered from the cache, the read finds nothing
   cached, and it is dropped without an acknowledgement while the cached "enter" is forgotten
   (`arbiter.py:738-746`). Against the mock's default script, which is the order seen live on a
   first session, the read never reaches the panel in any session. The test
   `test_download_cache_as_deployed_never_answers_an_eprom_read_that_follows_a_probe` pins this.
   With the cache off the same script passes. For the port this is ruling R-34 in
   `open-rulings.md`: the cache is redesigned in Phase 4, not ported.
2. **A retried upload reposts a file the service may already hold.** After a lost reply the client
   posts the same index again (`film.py:269-282`). If the real service does not store it once, the
   retry breaks the count. The switch `film_repost` now runs all three beliefs.
3. **Three timers meet at 10 s.** With the integration's settings the client's reply window is
   10 s and it drops a queued request after 10 s (`arbiter.py:327`, `:476-479`). The service
   resends after 10 s. A request that gets a panel acknowledgement but no reply frame holds the
   window open, so the next request can be dropped at the same moment it is resent. The
   firmware's reply window is 2 s by default (`timing-contract.md` X-3, ruling R-18).
4. **The hang-up is acknowledged with the short form**, while the client's own rule gives the long
   form for that class (`session.py:55-57`, `:616`). The mock accepts either. So did the service.
5. **Every poll and every file is a new TLS connection** (`Connection: close`). Eleven files are
   eleven handshakes (`film-streaming.md` section 8, ruling R-11, the YAML option
   `cloud.film_connection`).
6. **Loose matching the mock never triggers.** The client clears its oldest pending frame on an
   acknowledgement with an unknown later id (`session.py:600-604`), and treats a refusal of a
   pending id as delivered (`session.py:626-630`). A strict peer never sends either by accident.
7. **The fourteen-frame read passes only on the integration's wide windows.** The client listens
   1.5 s after each frame (`arbiter.py:71`), but its whole reply must also fit its reply window.
   With frames 1.5 s apart, fourteen frames take about twenty seconds, which only the
   integration's 30 s upper window allows (`cloud_uplink.py:95-96`). The class default of 10 s
   (`arbiter.py:310-311`) would lose the tail of a reply that slow: read in the code, not run. The
   acceptance test runs the integration's windows, and the firmware's own windows must be set
   with this in mind.
8. **A reply goes up with the checksum it came with.** Only the acknowledgement is put into its
   standard form (`arbiter.py:629-647`). Should the real service ever refuse a reply for its
   checksum, as it refused an acknowledgement, today's client fails on a panel that sends the
   other form. The profile `bba_checksum_exact` shows that failure.

## 15. Open after Phase 1

| # | What was asked | State | Proof |
|---|---|---|---|
| 1 | A film switch `film_same_bytes` | Done | `test_modes.py`, class `FilmSwitches` |
| 2 | The script puts the fixture codes into its arm, disarm and write frames | Done (`req.codes`) | `test_wire.py`, class `Codes` |
| 3 | The real service's TLS key exchange | Done by the probe | ruling R-42 |
| 4 | A profile with the mock's own root, a chain of two, an RSA 4096 key and a host name, and the two failures | Done but for the expired chain. The suite the probe saw is now served and asserted | `test_modes.py`, classes `ProbedTls` and `ProbedTlsReferenceClient` |
| 5 | A script step that reads a code-bearing setting | Done | `test_rejection.py`, class `CodeBearingRead` |
| 6 | Review of 17 Dec 2026, Part A, findings 4 to 8 and the minors on the mock | Done, see "Changed after the Phase 1 review" | `test_verdict.py`, and the tests named there |
| 7 | A device build that does its own TLS against `tls_probed` and `tls_probed_wrong_root` | Open: Phase 4. No host build has TLS | section 9 |

## Changed in consolidation

End of Phase 1, 17 Dec 2026.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 1 | "Codes are zero" | the same, with the frozen fixture codes named | the packages used three different download codes |
| Section 14, items 1, 3 and 5 | findings with no pointer | each names the ruling or the design section that takes it up | consolidation |
| Section 15 | not there | what is still asked of this mock | `film-streaming.md` asked for `film_same_bytes` after this mock was finished |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 9, first paragraph | "Nobody has checked what the real service picks" | checked on 17 Dec 2026 | ruling R-42 was approved and the probe run |
| Section 15, items 3, 4 and 5 | open | done | the probe (R-46), and R-06 answered B |

### Closing package of Phase 1, 17 Dec 2026

78 behaviours where there were 73, 42 profiles where there were 37: `req.codes`,
`req.code_setting`, `tls.chain`, `tls.curve`, `film.same_bytes`; the step `code_read`, the
expectation `nodata`, the gate `code`; the profiles `code_read`, `code_read_nodata`,
`film_same_bytes_reject`, `tls_probed`, `tls_probed_wrong_root`.

### Changed after the Phase 1 review, 18 Dec 2026

Review `docs/reviews/phase1/cloud-ha.md`, Part A. Behaviours: 78 before (28 SEEN LIVE, 18 FROM THE REFERENCE CLIENT, 32 ASSUMED), 30 SEEN LIVE, 25 FROM THE REFERENCE CLIENT, 34 ASSUMED, 89 in all now. Profiles: 42 before, 52 now.

| Finding | What changed | Test that failed before and passes now |
|---|---|---|
| 4, vacuous pass | `ok` means every requirement met. Each profile demands its evidence, the verdict prints each line, a redial still awaited is unmet, a failed handshake is judged by the profile, every session profile demands the polls. Profile `no_cloud`. `--require`, `--until-met`, `--list-requirements` | `test_verdict.py`: `test_a_run_with_no_client_at_all_is_not_ok`, `test_one_good_session_with_no_poll_and_no_redial_is_not_ok`, `test_every_profile_that_wants_a_session_wants_the_keep_alive_too`, `test_the_strict_profile_with_no_client_exits_1` |
| 5, streaming | a repost after `0 OK` is a finding (`film.repost_after_ok`); `film_repost` with three values; `film_pace` makes a streamed upload fail the strict default; `film_span_max`, `film_task_life`, `film_index_gap`; profiles `film_streamed`, `streaming_as_seen`, `film_span_120`, `film_task_life_600`, `film_repost_reject`, `film_repost_twice`, `film_index_gap_accept`; the regime the notes saw, in section 6 | `test_modes.py`: `test_a_resent_file_posted_again_fails_every_value_of_the_switch`, `test_a_streamed_upload_does_not_pass_the_strict_default`, `test_every_cloud_side_unknown_of_the_streaming_design_has_a_switch_with_two_values`. `test_rejection.py`: `test_film_posted_again_after_the_service_said_ok_is_a_finding` |
| 6, invented checksum rule | gone: `bba.payload` re-sourced and narrowed, `bba.checksum` accepts the three forms, profile `bba_checksum_exact` keeps the belief as a what-if. Every rejection re-examined: the table in section 4 | `test_rejection.py`: `test_a_reply_with_the_other_checksum_form_is_acknowledged`. `test_acceptance.py`: `test_a_panel_that_sends_the_other_checksum_form_passes_the_strict_session`. `test_wire.py`: `test_every_frame_the_reference_reader_cuts_out_is_one_whole_frame_to_the_mock` |
| 7, request shapes | steps `settings_many`, `table`, `asklist`, in the default script but the ask-list; `reply_fits` as strict as the reference with a differential test; behaviours `req.multi_frame`, `req.table_reply`, `req.ask_list` | `test_wire.py`: `test_the_three_loose_matches_the_review_named`, `test_reply_matching_is_exactly_as_strict_as_the_reference_on_every_request_shape`. `test_rejection.py`: `test_a_read_of_fourteen_settings_is_answered_only_when_all_fourteen_come_back`. `test_acceptance.py`: `test_a_read_of_fourteen_settings_answered_in_spaced_frames_goes_up_whole` |
| 8, probed TLS | `tls_order=probed` gives ECDHE-RSA-AES128-GCM-SHA256; behaviour `tls.suite`; refusal with an alert; chain padded to the real sizes; the shim stated in section 9; `front_ports` for the Host rule | `test_modes.py`: `test_the_firmware_offer_gets_the_suite_the_curve_the_key_and_the_chain_the_probe_recorded`, `test_the_suite_is_the_listeners_choice_whatever_order_the_client_lists`. `test_verdict.py`: `test_a_forwarders_port_given_on_the_command_line_is_a_list_of_numbers`, `test_a_host_header_that_names_the_forwarders_port_is_taken_only_when_the_run_names_it` |
| 13, regime and channels | section 5; behaviour `online.unlinked`; acceptance in both regimes; both demand polls | `test_acceptance.py`: `test_the_session_that_stays_up_passes_with_the_keep_alive_running`, `test_a_client_that_never_polls_fails_both_regimes` |
| 14, tags | `ident.unknown_panel`, `update.unknown_panel` now SEEN LIVE as answered; `tls.unverifiable` now FROM THE REFERENCE CLIENT; `tls.offer`, `tls.sni`, `http.host`, `update.not_json`, `update.empty_post` reworded to what was seen | `test_rejection.py`: `test_a_panel_id_the_service_does_not_hold_is_answered_and_is_a_finding`. `test_rejection.py`, class `TlsFacts`: `test_a_client_that_verifies_the_certificate_fails_by_default` |
| 16, sealed bracket, misleading name | the sealed form is cut at the bracket as the reference cuts it; `frame.malformed` | `test_wire.py`: `test_a_sealed_frame_is_cut_at_the_bracket_as_the_reference_cuts_it`. `test_rejection.py`: `test_frame_with_a_good_crc_and_a_bad_inside_is_named_for_what_it_is` |
| 18, keys after a failed start | the folder goes on any failure, private keys are off disk once loaded | `test_verdict.py`, class `FailedStart`. `test_modes.py`: `test_keys_live_in_the_runs_temp_folder_and_are_gone_at_stop` |

Declined, with the reason:

- New reply words for pir_film.php, and new tags for `film.count_zero`, `film.task` and
  `film.unknown_panel`: no source this mock may use supports them. The words of reply 6 stay the
  mock's own, and the digit is what a client acts on.
- A desk check of how the service treats a duplicate index, a short film or a late post: no
  usable source. The switches give every belief instead.
- `tls.unverifiable`: the review suggests the reference client may already meet ruling R-46's
  first condition. That is for the ruling's owner. The row now says only what the client does.
- An expired chain is still not built.

Two checks changed on purpose, and neither is weaker. A request still open when the run is stopped
is no longer a failed step: it is noted as `unfinished`, and the requirement `scripts_min` judges
whether the run got far enough, while a request open when the client drops the link still fails.
The default of `unknown_panel` is now `accept`, because that is what was seen, and another panel
id is still a finding.

Tests of the reference client that ran with its keep-alive off now run with it on, because every
session profile demands the polls. Two of them held the exact list of frames the panel was sent.
With the keep-alive on, a session that stays up goes on reading status, so they now hold the
list up to the end of the script and allow only status reads after it.

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Script steps, gates | no mute; a 3E write had no step | steps `mute` and `siren`, gate `mute`, the setting `mute_body`, the profile `mute` | security review M5 and the live cloud mute of 18 Dec 2026: a cloud mute is B0 00 3E, gated by its body (G-C25) |

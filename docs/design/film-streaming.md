# Film streaming

Status: design, written before any protocol code. Owner: WP4a.

Gate G0 decided that camera captures are **streamed**: each file is posted to the
cloud as it completes and is offered to Home Assistant at the same moment. Only about two files
are ever held. A whole capture is about 10 pictures of about 10.8 KB and one audio clip of about
11.3 KB, about 119 KB, and the board cannot hold that beside TLS (spike A section 7).

Today's Python collects the whole capture and posts it at the end, on purpose (film:19-23). So
this design changes cloud-facing behaviour that is proven. Section 5 says exactly where. Section
12 lists what only the real cloud and the real panel can prove, and section 13 the mock switches
that let both outcomes of each unknown be tested.

File keys and test ids are those of `timing-contract.md` section 0 and
`arbiter-manager-triage.md` section 10.

## 1. What a capture is on the wire

From film:7-17, tests/pl31/test_film.py:26-42 and D2 section 6.

| Item | Fact | Cite |
|---|---|---|
| Header, F4 03 | Sequence, zone (BCD), capture id, image id (0 is the audio clip), last flag, size (16 bits), total files, CRC-16 of the whole file. There is no index field: a file's place follows from its image id. | film:8-11, tests/pl31/test_film.py:26-32 |
| Total in the first header | 0xFF. Every later header carries the real count, and that includes a resend of the first file itself (MO-23: the resend of image 01 carries 02 where its first header had FF). So "the second header" is file 2 when the panel does not resend, and the first file's own resend when it does. | film:9-10, MO-23 |
| Data, F4 05 | Sequence (header sequence plus 0x10 per chunk), length, payload. | film:12 |
| Per-frame checksums | Not usable. The whole-file CRC is the one integrity check. | film:13-14 |
| Order | Pictures with ids 1 to 10, then the audio clip with id 0 as the last file. | film:16-17 |
| Acknowledgement | F4-07 (status 0 good, 1 resend) and F4-10 per file. | arb:76-80, mh:982-994 |
| Unacknowledged | The panel sends each file three times, about 37 to 40 s apart, then moves to the next (seen live, note: SPEC.md 13b, 13r). A capture then takes about 20 min. | |
| Acknowledged, on this panel today | The same three sends of every file, although each was acknowledged (seen live, note: SPEC.md 13r, LIVE-TEST-2026-12-17.md item 12). Nobody knows why (U10). So a resend of a file the firmware still holds is the normal case, not a fault, and section 4 is written for it. | |
| Acknowledged by a genuine module | The next header follows about 6 s later, with no resends (seen on the July tap, note: IMAGES-EVENTS-PLAN.md A1). | |
| A second request | The panel queues it and starts it when the first capture ends (seen live, same note, section 0). | |

## 2. The capture arena

One static arena replaces the separate in-flight image buffer and the spool (G0 section 2). The
master's image reassembler writes into it directly.

| Point | Design |
|---|---|
| Shape | `captures.slots` slots of `captures.slot_size` bytes each (`yaml-schema.md` section 3.7). Both are build options. Default 2 slots of 16,384 bytes: 32,768 bytes of static RAM. The linker enforces the cap. With 0 slots every capture is acknowledged and dropped. |
| Why fixed slots | Two files, no fragmentation, no allocator. A file takes one slot from its header to its release. |
| Largest file | One slot. A header that declares more is acknowledged as good and counted as lost: a status 1 would only make the panel send it again (D2 section 6.7). |
| Slot record | State, zone, capture id, image id, last flag, declared size, bytes received, CRC, origin, "cloud done", "offered at", pin count. About 24 bytes beside the data. The attempt count is not here: it is in the capture table, so that clearing a slot cannot lose it. |
| A bigger board | More slots lengthen the time a file stays fetchable and remove the need to pace. Nothing else changes. With PSRAM the whole capture fits and the post could again wait for the end. |
| Size gates | 32 KB is inside spike A's estimate for option B (31 to 40 KB). The static RAM gate is checked at the end of every phase. It is 152,500 bytes with the worker stack static (ruling R-45, settled by default on 17 Dec 2026. It was 144,000). |

**The capture table.** Captures are also tracked in a small static table that holds no
pictures. Every decision about a file is keyed on it: (zone, capture id, image id). It has
`kCaptureTableCap` (2) captures, the one in progress and the one before it, so that a resend
of a finished capture is still recognised. Per capture: the key, the declared count, the
origin. Per image id, 0 to 11: the attempt count (0 to 3), where the file is (never seen, in
slot n, left the arena), the status it was last acknowledged with, and four bits: offered to
Home Assistant, fetched by Home Assistant, posted to the cloud, lost. Two bytes per image id,
about 64 bytes in all. Until 17 Dec 2026 the attempt count lived in the slot record and the
table had only "posted" and "lost", so a file whose slot was cleared after a bad CRC forgot
how often it had been asked for, and a resend of a file that was still held had no rule at
all (design review, blocker 3).

A header whose zone byte is not BCD cannot be given a `camera` number for the cloud
(film:126-133 raises on it, and the upload ends). The firmware acknowledges such a capture
and offers it to Home Assistant with the byte's plain value as the zone. It posts nothing of it.

## 3. Where a capture comes from, and where it goes

| Origin | How it is known | Acknowledged | Offered to Home Assistant | Posted to the cloud |
|---|---|---|---|---|
| Cloud | The cloud's `AD 0B` was written for that zone within `kCaptureExpectMs` before the first header. | yes | yes | yes, as `filmType: live`, when `cloud.allow_images` is on (G-C23) |
| Home Assistant | The firmware's own image request for that zone was written within the same time. The request needs `home_assistant.allow_capture_request` (G-N23). | yes | yes | no |
| Panel | No request is pending for that zone: the panel started it, as it does in an alarm. | yes (G0 ruling) | yes | no |

The firmware posts only when the cloud opened the capture. A post for a capture the cloud did not
ask for is answered with the reply class that film.py treats as fatal (film:46-47,
tests/pl31/test_film.py:214-221): the server has no open task for it. Whether an alarm capture could be posted under
another film type is R-12.

The request tag outlives the cloud link. The cloud can hang up 5 s after a request and the
first header comes about 12 s after it (arb:66, note: SPEC.md 13p), and the Python keeps its
image window and its collector across a hang-up (arb:572-577). A capture that the cloud asked
for stays a cloud capture, and its files are posted over HTTPS whatever the 5001 link does.

The request tag carries the zone, so a cloud request for one zone and an alarm capture from
another zone at the same time are not mixed up. Two requests for the same zone are served in the
order they were written.

## 4. Per-file state machine

One instance per slot.

| State | Entered when | What happens | Leaves when |
|---|---|---|---|
| FREE | Start, or a release. The slot's bytes are zero. | | A header is accepted and this slot is chosen. |
| FILLING | F4 03 accepted. The record is filled from the header. | Data frames are appended. A frame out of sequence or beyond the declared size fails the file (film:107-110). | Bytes received equal the declared size. Or a failure. Or 40 s without a data frame (D1-3.5.16). |
| CHECK | The file is complete. | The CRC is tested. Good, or the header has no CRC: go on. Bad: section 6. | At once. |
| READY | The CRC is good. | 1. The image acknowledgement is scheduled (`kImageAckDelayMs`), unless pacing holds it (section 7). 2. An event tells Home Assistant (section 9). 3. If the origin is the cloud and the count is known, a post job is queued. If the count is not known yet (this is the first file), the file waits for the next header (section 5). | The post job starts, or the file needs no post. |
| POSTING | The HTTPS worker took the job. | One POST (section 5). The slot is pinned. | The job completes. |
| RETRY | The POST failed for the first time. | Wait `kFilmRetryDelayMs`, then one more POST. The next file's post waits behind it, so the order is kept. | The retry completes. |
| HELD | The cloud is done with the file (posted, failed twice, fatal reply, or never needed). | The file stays fetchable for Home Assistant. | `kCaptureFetchHoldMs` after its event (T-N08, `captures.fetch_hold`), or as soon as the slot is needed, whichever is first. A file that is being sent to a client is pinned until the transfer ends, for at most `kCaptureServePinMs` (5 s, T-H06). |
| (release) | | Every byte of the slot is set to zero. | FREE |

A POSTING or RETRY file whose job reaches `kFilmJobTimeoutMs` is given up by the core and
counts as a failed POST. Its slot stays pinned, and the worker stays busy, until the worker
lets the job go: the interface has no cancel, and the worker ends a job at its
`job_timeout_ms` (`core-contracts.md` section 2, items 8 and 9). Section 8 gives the bound.

**What a header does.** The capture table decides, by the place of that image id. Rules 2 to
4 are what makes the resend regime work.

| # | The header is for | What happens |
|---|---|---|
| 1 | an image id not seen before | It takes a slot, in this order: a FREE slot; a HELD slot (oldest first: Home Assistant then misses that file unless it gets a second chance, rule 4); none. "None" is the slow-uplink case of section 7. With the image acknowledgement held back as section 7 says, the panel does not send the next header, so "none" is normally not reached |
| 2 | an image id whose file is in a slot in FILLING | The panel has started the file again. The same slot is used and its bytes start again. A new header replaces a partial image (D2 section 7.3, T25) |
| 3 | an image id whose file is in a slot in READY, POSTING, RETRY or HELD | A resend of a file that is still held. It takes no slot and nothing is stored: its data frames are counted and dropped. When its last data frame has come it is acknowledged again, with the status the first copy got. If the first copy has not been acknowledged yet, because pacing holds its acknowledgement back (section 7), the resend gets none of its own: the one held acknowledgement answers both. No second event goes to Home Assistant and nothing is posted twice. One thing it can change: if the capture's count is not known yet and this header carries it, the count is set and the first file's post is released (section 5) |
| 4 | an image id whose file has left the arena | Never posted again. If Home Assistant has not fetched that file and a slot is FREE, the resend is stored again and offered again, with the same capture id and index: a second chance (section 9). It never takes a HELD slot from another file, and it is never paced. In every other case it is counted, dropped and acknowledged, as rule 3 |
| 5 | an image id marked lost after three bad copies | Counted, dropped and acknowledged with status 0 |
| 6 | a capture that is not in the table and is not the one before | A new capture (section 6, last row) |

The attempt count of a file is raised in the capture table each time a complete copy fails its
CRC. It is never reset by a slot being cleared.

## 5. What is sent, and in what order, against `film.py` today

The request for one file is the same bytes as today. The core builds them itself and a golden test
compares them with `film_body` and `_post` (plan, contract 2; flm-07, flm-08).

| | `film.py` today | Streaming |
|---|---|---|
| Request line, headers | `POST <path> HTTP/1.1`, `Host`, `User-Agent: GPRS modem`, `Accept`, `Content-Type: binary/octet-stream`, `Content-Length`, `Connection: close` (film:249-257) | The same. `Connection` may change with R-11. |
| Body | `version`, `serial`, `camera`, `cameraTrigger`, `film`, `file`, `index`, `frameNum`, `frameRate`, `fileType`, `filmType`, `filesCount`, `data`, then the bytes (film:136-143) | The same. |
| `camera` | The BCD zone byte printed in decimal (film:126-133) | The same. |
| `fileType` | `audio` if the image id is 0 or the data starts with RIFF, else `image` (film:71-73) | The same. |
| When the first POST leaves | After the capture has ended: last file, the files in hand reaching the header's total, a new capture, or the image window closing (film:19-21, film:170-172, arb:800-810) | When a header with the real count has arrived: the header of file 2, or the resend of file 1, whichever comes first. The panel is still sending. |
| `filesCount` | The number of files actually rebuilt, the same in every POST (film:286-289) | The total from the second header, the same in every POST. If the capture ends before a second header, 1. |
| `index` | The position in the sorted list of rebuilt files: pictures by id, audio last (film:186, film:288-289). Always 0 to N-1 with no gap. | The file's place in the capture: the picture with id k is index k-1, the audio clip is the last index. With no loss this is the same number as today. |
| Order of POSTs | Index 0 to N-1, one after the other (film:288-291) | The same order, because the panel sends the files in that order and a retry runs before the next file. |
| Time between POSTs | As fast as the server answers | The panel's pace: one file about every 6 to 13 s when acknowledged. |
| A lost or bad file | It is left out, and both the count and the indexes close up (film:21-23) | The count was already declared. Section 6. |
| A resend of a file that is still in hand | The newer copy replaces the older one before anything is posted (film:169). | The first good copy is kept. The resend is not stored, takes no slot, and is acknowledged again (section 4, rule 3). If it carries the count that was missing, the first post is released. |
| A resend of a file already posted, or of a finished capture | Ignored after the capture was handed over (film:165-167). | Not posted again (the capture table knows the id). Acknowledged to the panel as before (flm-14). Stored again only for Home Assistant, and only under rule 4 of section 4. |
| Retry | One, after 2 s (film:269-282) | The same. |
| Fatal reply (4, 5, 6) or two failures | The rest of the film is not posted (film:292-293) | The same. The panel is still acknowledged and Home Assistant still served. |
| One film at a time | A lock (film:219) | One HTTPS job at a time. |
| TLS | One connection per file (film:247-248) | One per file by default. R-11. |

So with a clean capture the cloud receives byte-identical requests in the same order with the
same count. Today's first POST already declares the full count while the server holds no file, so
declaring the count early is nothing the server can see. Four things differ on the wire. None
can be proven without the real cloud and the real panel. Until 17 Dec 2026 this section named
only the first two:

1. **Time.** The requests are spread over the capture, at the panel's pace, instead of arriving
   in a burst after it. A server that limits the pause between files, or the life of the open
   task, would notice.
2. **The end state after a loss.** The count is taken from the panel's header, not from the files
   in hand. If a file is then lost, the declared count is not met, or an index is missing. Today
   that cannot happen: the count is always what was sent.

3. **The keep-alive during a capture.** Today the keep-alive is a task of its own and polls
   every 10 to 30 s whatever the upload does (ka:228-232, cu:454, note: LIVE-TEST-2026-12-17.md
   item 8). In the firmware it shares the one worker with the film posts. During a capture its
   interval is stretched to at least 30 s (T-N17), and it can be as late as 90 s (T-N06,
   section 8).
4. **A bad file is asked for again.** The uplink today acknowledges every file as good and
   never sends status 1. The firmware sends status 1 for a file that fails its CRC (section
   6). A research note warns that status 1 "only makes the panel resend"
   (note: IMAGES-EVENTS-PLAN.md A1). That is what the rule wants, but nobody has watched this
   panel do it (U8, U15).

Everything else follows from those four.

## 6. A file that fails, and a file that never comes

The Python has two answers to a file whose CRC fails, in two places. The uplink acknowledges
every file as good once its byte count is reached, without looking at the CRC (arb:774-786), and
the film collector then drops a bad one (film:117-119). pyvisonic asks for it again: status 1, up
to three attempts, then status 0 so the panel moves on, and it keeps a bad audio clip because
the clip also marks the end of the capture (D2 section 6.4). The firmware has one reassembler, so
it needs one answer. Pick: pyvisonic's. It gets a good copy when one is to be had, and it has an
oracle. The resend request is a difference from what the uplink does live today.

| Case | Rule |
|---|---|
| CRC bad, attempt 1 or 2 | Raise the attempt count in the capture table. Clear the slot. Acknowledge with status 1 and F4-10. The panel sends the file again, and the new copy is a FILLING file like any other. |
| CRC bad, attempt 3, a picture | Clear the slot. Acknowledge with status 0 so the panel moves on. Mark the id as lost in the capture table. A later resend of it is rule 5 of section 4. |
| CRC bad, attempt 3, the audio clip | Keep it and treat it as good, as upstream does. |
| Chunk out of sequence or too long | Fail the file. Acknowledge with status 1 and F4-10 (D2 section 6.5). |
| Header declares more than a slot | Acknowledge with status 0. Mark the id as lost. |
| No data for 40 s on a file | Abandon the file. No acknowledgement. The panel's own resend brings it back. |
| No F4 frame for `kCaptureIdleMs` (45 s) | The capture is over. Files not seen are lost. |
| A header with another zone or another capture id | The capture before it is over (film:160-161: the key is the zone and the capture id together). |

What the cloud is told about a lost file, once the count has been declared, is R-09. The options:

| Option | What is posted | Risk |
|---|---|---|
| A. Leave the gap | Nothing for the lost index. The cloud gets N-1 files of a declared N. | The comment at film:21-23 says the server would wait for a file that never comes. What it does at the end of that wait is not known. |
| B. Fill the gap (recommended default) | The next good picture is posted twice: once under the lost index, once under its own. The count is met with valid files. | The clip has one repeated frame. Whether the server accepts two files with the same bytes is not known. No picture follows a lost last picture, so that case falls back to A. |
| C. Close up | Later files take lower indexes, as today. The last index is never posted. | Same as A for the count, and the audio clip is no longer the last index. |

A lost audio clip cannot be filled. The film is then one file short under every option.

## 7. When the uplink is slower than the panel

The panel fills a slot in about 3 s at 38,400 baud and about 12 s at 9,600. A post is one TLS
handshake and about 11 KB of upload. Normally the uplink keeps up. It does not when TLS stalls,
when a post is retried, or when a keep-alive is in the way.

The moment of decision: a file is READY in one slot, the other slot still holds a file the cloud
is not done with, and acknowledging the READY file would make the panel send the next header.

| Policy | What it does | Risk |
|---|---|---|
| Pace | Hold back the image acknowledgement of the READY file. The panel waits. When a slot is free again, acknowledge. | How long the panel waits before it does something else is known only as "it resends after about 37 s" (seen live). Inside that time nothing is known to go wrong. The capture takes longer, so image stream mode is held longer: B0 polls and config requests wait, and the decoded state gets older. |
| Drop | Acknowledge at once. Give up the cloud post of the READY file, so its slot can take the next header. | The cloud loses a file whose count was already declared (section 6). Home Assistant loses it too unless it had already fetched it. The panel is never slowed. |

**Changed on 20 Dec 2026 (finding F6): drop, never pace.** The panel's limit for F4-07
is 250 ms after the last byte of a file (`parity.md` T18, the mock panel's firmware profile),
not the 37 s of its resend. With every cloud call stalled 15 s the pacer held F4-07 for up to
3.9 s, and a file whose header found no slot got no acknowledgement at all
(`integ_gate_https_stall_15`, `integ_gate_tls_slow_15`). Now:

- The master never holds the image acknowledgement. F4-07 is written `kImageAckDelayMs` after
  the last byte whatever the cloud is doing, and F4-10 after the panel answers it (T-A05).
- A header that finds no slot (both slots wait on the poster or a fetch) is still read: the
  decoder follows the sequence and keeps a running CRC, writes nothing into the arena, and
  acknowledges the file good (a bad copy is refused for a resend, as a kept one is). The file
  is lost for Home Assistant. The panel's resend regime (every file three times) often gives a
  later copy that finds a slot; that copy is kept and offered as the first.
- A lost picture of a cloud capture is filled (section 6, option B, R-09): the next picture
  posted is posted first under each lost index below its own, in index order. Before the audio
  clip, the newest picture still in the arena fills them. A lost audio clip is not filled.
- In the line scheduler an owed F4-07 that falls due inside one minimum gap goes before an
  owed status ACK, which follows one gap later (an earlier run saw F4-07 541 ms late behind one).

`CloudSide::may_ack` and `kFilmPaceMaxMs` stay as names; the master no longer asks the pacer.
`captures.backpressure` is still parsed and not wired. The rest of this section is the design
as it was.

Old design: **pace first, then drop.** The acknowledgement is held for at most `kFilmPaceMaxMs`
(20 s). That is well under the panel's resend interval, so the panel never resends because of
pacing. After that the READY file is dropped for the cloud (it is marked lost, section 6) and
acknowledged. The file in POSTING is never dropped: its job cannot be taken back.

Which acknowledgement is held is part of R-10. The default holds both F4-07 and F4-10: sending
nothing is the one state of the panel that has been watched (it waits, then resends). Sending
F4-07 on time and holding only F4-10 would tell the panel the file is safe, but what the panel
does while it waits for F4-10 has never been seen.

`captures.backpressure: pace_then_drop | drop | pace` is a YAML option (`yaml-schema.md` section
3.7), so both policies can be tried on hardware.

## 8. HTTPS jobs

There is one worker task and one job in flight (plan, contract 2). TLS never runs on the loop
that reads the UART: that is what the stall test of Phase 1 proves (LS-30).

| Rule | Value |
|---|---|
| Job kinds | Keep-alive (the JSON POST of KA-07) and film file. |
| Priority | A keep-alive that is due goes before the next film file, and before a retry: the worker is idle in the 2 s wait before a retry, and a due keep-alive takes it then. A running job is never interrupted. |
| Keep-alive interval | The reply's value, clamped to 5 to 60 s (T-K01, T-K02). While a capture is being posted the interval is at least `kKeepAliveCaptureMs` (30 s, T-N17), so the worker is not spent on handshakes for keep-alives. |
| Bound on the gap | A new keep-alive attempt starts at most `kKeepAliveMaxGapMs` (90 s) after the last one started, whatever the film upload is doing. The longest interval is 60 s and a film job is given up after 20 s. The worker is free when it ends the job, and since 17 Dec 2026 it ends it at the request's `job_timeout_ms` at the latest (`core-contracts.md` section 2, item 9). So the bound needs one thing from Phase 4: every request carries its job limit as `job_timeout_ms`, with an `io_timeout_ms` sized to go with it (`plan-amendments-phase1.md` section G.5). With that, the worst case is a keep-alive of 10 s, an interval of 60 s and a film job of 20 s in the way: 90 s. The test asserts it (FS-09) with a mock that stalls at each of those calls. The cloud's offline timer is about 4 min (ka:3-6, ses:43-46). |
| Job limits | Keep-alive 10 s (T-K06). Film file 20 s (T-F02). At its limit the core gives the job up: the completion, if it ever comes, is dropped by id. The worker itself is bounded by `HttpsRequest::io_timeout_ms` for each transport call and by `job_timeout_ms` for the whole job (`core-contracts.md` section 2). |
| Handshakes | Every keep-alive and every film file is a new TLS connection. A capture of 11 files is 11 handshakes, while the panel is still sending (`mock-cloud.md` section 14, item 5). |
| Film retry | One, after 2 s, before the next file (T-F03). |
| Order of film files | Index order. A file never overtakes an earlier one. |

**One TLS connection for several files (R-11).** film.py opens a connection for every file and
asks the server to close it (film:247-257). The test server also closes
(tests/pl31/test_film.py:146). Whether the real server would answer a second request on the same
connection is not known:
it has never been tried. Each handshake costs time and a burst of heap, and with streaming the
handshakes overlap the panel's stream. Design: a build option `cloud.film_connection: per_file |
per_capture` (`yaml-schema.md` section 3.5). The
default is `per_file`, which is proven. `per_capture` sends `Connection: keep-alive` and falls
back to `per_file` for the rest of the capture at the first error. Keep-alive polls always use
their own connection.

## 9. The Home Assistant side

Stock Home Assistant, no custom integration (plan, "PIR captures"). This section owns the two
events and the fetch rules. `ha-surface.md` sections 8.3, 8.4 and 9 carry them into the surface
and add the `capture_index` action. The Phase 6 package uses them.

| Point | Design |
|---|---|
| Event per file | `esphome.visonic_capture_file`, fired when the file becomes READY, so the file is readable from that moment. Once per file. It is fired a second time, with the same fields, only when a resend gives Home Assistant a second chance at a file it did not fetch (section 4, rule 4): a fetch is safe to repeat. Flat string fields: `capture_id`, `zone`, `index` (1, 2, 3 in arrival order), `count` (empty until the panel has declared it, so empty for the first file), `type` (`image` or `audio`), `size`, `last` (`1` or `0`), `origin` (`ha`, `cloud`, `panel`), `path`. No picture bytes. |
| Event per capture | `esphome.visonic_capture`, fired when the capture ends on any path of `line-scheduler.md` section 6.2: `capture_id`, `zone`, `origin`, `files` (files that completed), `lost` (too large for a slot, a bad CRC three times, never sent, or dropped under section 7), `reason` (`last`, `idle`, `new_capture`, `cap`). It replaces `visonic_camera_clip` as the trigger for the clip automation. |
| `capture_id` | Opaque text. It must not repeat across restarts while Home Assistant may still hold files of an older capture: 8 hex characters from a boot nonce and a counter, as `ha-surface.md` asks. |
| Sensors | Events are lost when Home Assistant is not connected (spike B2, E3). The "capture active" sensor follows image stream mode, and a text sensor keeps the last capture. They show that something was missed. They do not bring the file back. |
| Fetch | `GET /capture/<capture_id>/<index>` on the capture endpoint (`esp_http_server`, spike B2). Read-only. The body is streamed from the slot in 1 KB chunks. No second copy. |
| Token | The secret is in the `X-Capture-Token` header, checked before the path in constant time. An empty configured token refuses everything (G-N15). The token is one fixed value for the life of a build, and it crosses the LAN in clear (Q13): whoever sees one request has it until the next build. On the Home Assistant side it lives in one file and never in an automation, a service call, an event or a URL (`ha-migration-map.md` piece P4). |
| How long a file is fetchable | Once, and briefly. From its event until `kCaptureFetchHoldMs` (30 s), or until its slot is needed, whichever is first. With two slots the slot is needed when the header after the next one arrives, so in practice a file is fetchable for about one file period: 6 to 13 s on the figures of the genuine module, and perhaps only the 3 s a file takes on the wire if this panel sends faster to a master that acknowledges in 100 ms (U9). |
| A second chance | The firmware keeps nothing for later, but the panel may send the file again. On this panel today every file comes three times, about 40 s apart. A resend of a file that Home Assistant did not fetch is stored again when a slot is free, and offered again (section 4, rule 4). The capture table has the "fetched" bit for this: it is set when a GET for the file has sent its last byte. This is a help, not a promise: it needs the panel to resend, and a slot to be free. A panel that stops resending once it is acknowledged gives no second chance |
| What lists the files | The action `capture_index` says what the endpoint would serve now. The Home Assistant package polls it while `Capture active` is on, so a file whose event was missed is still found while it is held (`ha-migration-map.md` piece P4). |
| A fetch in progress | Pins the slot for at most `kCaptureServePinMs` (5 s). A slower client gets a cut response, and the panel is not held up for it. |
| A slot never waits for Home Assistant | A slot becomes free through the cloud post or through the need for room. An unfetched file gives way. Pacing (section 7) is for the cloud post only. |
| After release | 404, and the bytes are zero. |
| If Home Assistant is slow | It misses files, unless a second chance brings them back. The clip it builds has fewer frames. It knows how many it fetched, and `files` in the capture event says how many there were. The cloud still gets every file of a capture the cloud asked for. An alarm capture is not posted to the cloud, so for a real alarm the two slots and a prompt Home Assistant are the only copy. |
| If Home Assistant is down | Events are dropped and nothing is fetched. The firmware does the same work: acknowledge, post, release. Nothing is kept for later. |
| Request | The action `request_capture` writes the master's image request. Up to `captures.request_queue` (5) requests wait behind an active capture, as today (ha:image_manager.py:413-421). |
| Two indexes | Home Assistant's `index` counts from 1 in arrival order. The cloud's `index` field counts from 0 in the capture's own order (section 5). They are two numbers on purpose. |

How stock Home Assistant fetches: one `shell_command` that runs curl, which reads the token
header from a file. The automation passes the capture id and the index and nothing else
(`ha-migration-map.md` section 3, piece P4). The stock `downloader` action can send a header
too, and until 17 Dec 2026 this section named it. It is not used: Home Assistant stores the
service data of every automation step in the trace and puts it on the bus as a `call_service`
event, so the token would end up on disk and in the user interface (cloud-ha review, finding
9). The stock template image platform cannot send a header, so it is not used either. Per-camera stills are stock
`local_file` camera entities on the Home Assistant side that show the last fetched file
(`ha-surface.md` section 9.6). The firmware has no still entity.

## 10. Captures the panel starts

In an alarm the panel sends captures from its cameras without being asked. Upstream neither
reassembles nor acknowledges them unless that zone was requested earlier on the same connection
(D2 section 6.2). The uplink acknowledges only inside a window the cloud opened (arb:651-656).
G0 ruling: the firmware reassembles and acknowledges every capture.

- They enter image stream mode like any other (`line-scheduler.md` section 6.2).
- They are offered to Home Assistant with `origin: panel`. This is the capture that matters most
  to the user, and the clip automation runs on it.
- They are not posted to the cloud (section 3).
- An alarm capture is never paced: with no cloud post there is nothing to wait for. A HELD file
  simply gives way to the next header.
- Several cameras: the panel sends one capture after the other. A new capture id closes the
  capture before it.

## 11. Privacy

The pictures are of the inside of the house.

| Rule | How |
|---|---|
| RAM only | The arena is static RAM. No capture byte is written to the store, to flash or to a log. The `Log` interface has no way to take arena bytes (G-N13). |
| Cleared after use | Every release sets the slot to zero. Park, a master restart and flood silence release every slot. |
| Two ways out only | The POST to the configured cloud host, and the GET with the token. |
| No bytes in events or sensors | Events carry ids, sizes and paths. |
| Nothing survives a reset | A reset loses the capture. The panel resends what was not acknowledged. |
| Build check | A core dump to flash would copy the arena. The build fails if core dumps to flash are enabled (`safety-gates.md` section 5, check m). |

This is invariant S10.

## 12. What only the real cloud and the real panel can prove

| # | Unknown | Why it matters | Who can prove it |
|---|---|---|---|
| U1 | Does the server accept files that arrive over one to two minutes, instead of in a burst? Is there a time limit from the first file, or on the open task? The only evidence there is points the other way, and it is weak: a third-party report of a genuine module shows its posts about 1.3 s apart, while the panel sends a file about every 6 s. That is collect, then post (note: IMAGES-EVENTS-PLAN.md, "Body format"). | The whole design. | cloud |
| U2 | Does the server need the declared count to be met? What does it do if one file never comes? | Section 6, R-09. | cloud |
| U3 | Does it accept the same bytes under two indexes? Does it accept a missing index? | Option B against option A. | cloud |
| U4 | Does it answer a second request on one connection? | R-11. | cloud |
| U5 | Which key exchange does it pick, and how long does a handshake take on the board? The first half was answered by a handshake-only probe of the real service on 17 Dec 2026 (record not published): the service accepts TLS 1.2 with ECDHE and RSA on curve P-256, which is what the build offers, and refuses P-384 alone. The second half is open, and heavier than assumed: the server's key is RSA 4096 and it sends a chain of two certificates, 3,475 bytes. | Whether the uplink keeps up at all. | hardware |
| U6 | How long does the panel wait for F4-07 before it resends? Does it accept a late F4-07 once it has started to resend? | The pacing limit. | panel |
| U7 | What does the panel do between an F4-07 and a late F4-10? | Which acknowledgement to hold. | panel |
| U8 | Does status 1 bring the file back at once, or at the resend interval? | The cost of the resend request in section 6. | panel |
| U9 | How fast does the panel send the next file when a single master acknowledges within 100 ms? | Whether two slots are enough. | panel |
| U10 | Why the panel resends every file today even when acknowledged (note: SPEC.md 13r). | Everything above assumes it stops. | panel |
| U11 | Does a cloud status read or a keep-alive during the stream disturb it, as a B0 request does? | `open-rulings.md` R-21. | panel |
| U12 | Can stock Home Assistant fetch with a header that no automation ever holds, and how fast after the event? The design is a `shell_command` with curl that reads the header from a file. Read in source: a shell command with template arguments runs with no shell, and curl reads a header file since 7.55. Not run. The curl on the live Home Assistant must be checked. The speed is not known. | Section 9. | Home Assistant on the bench |
| U13 | Does the server store a file once when the same index is posted twice with the same bytes? A retry after a lost reply does that (`mock-cloud.md` section 14, item 2). | Section 5, retry. If it does not, a retry breaks the count. | cloud |
| U14 | Does the server keep the on-demand task open for a capture that is streamed over 20 minutes? It does for 20 minutes of collecting followed by one burst, which is today (note: SPEC.md 13r). | In the resend regime a streamed capture lasts that long. | cloud |
| U15 | Does the panel treat status 1 differently from no acknowledgement at all? U8 asks only how fast it resends. | Section 6: status 1 is new on this panel. | panel |

## 13. Mock switches

So that both outcomes of each unknown can be tested locally. Defaults are today's belief.

Mock cloud (`tools/mock_cloud/`), film endpoint. `mock-cloud.md` section 6 owns the switches. The
first column gives its name. "to add" is a request to that package.

| Switch in `mock-cloud.md` | Values (strict default first) | Unknown |
|---|---|---|
| `film_tasks` (behaviour `film.task`) | a post with no open capture gets reply 4 | Section 3: only cloud captures are posted. |
| `film_gap_max` | 0 (no limit), seconds | U1: the pause between two posts of one capture. This and the next one are what tell a streamed upload from today's. |
| `film_short`, `film_end_idle` | `reject`, `accept` | U2: a capture that goes quiet before its count is met. |
| `film_count_ahead` | `accept`, `reject` | Not an unknown of streaming: today's first post already declares the full count (`mock-cloud.md`, the warning under the switch table). |
| `film_count_change` | `reject`, `accept` | Whether the count may differ between posts. Streaming sends the same count in every post, except when a capture ends after one file. |
| behaviour `film.count_break` | an index out of order gets reply 4 | U3, option A: with a gap the next index is "out of order" for a strict server. This is the main reason option B is the default. |
| `film_same_bytes` | `accept`, `reject` | U3, option B: the same bytes under two different indexes. `film.repost` covers the same index only. Built on 17 Dec 2026, with the profile `film_same_bytes_reject` (`mock-cloud.md` section 6). |
| `film_conn`, `film_reuse_idle` | `close`, `reuse` | U4. |
| fault rules `tls_slow_5`, `tls_slow_15`, `https_stall_5`, `https_stall_15` | | U5 and the stall test. |
| fault rules on the film path (a dropped connection, an error status, a canned reply) | | Retry and fatal replies, as the test server of tests/pl31/test_film.py:114-157 does. |

Mock panel (`tools/mock_panel/`), image side. `mock-panel.md` section 3 owns the switches and has
every one of these.

| Switch in `mock-panel.md` | Behaviour there | Values | Unknown |
|---|---|---|---|
| `image_resend_after_s`, `image_resend_count` | I04 | 37 s and 3 by default | U6 |
| `image_late_ack` | I12 | `accept`, `ignore`: whether an acknowledgement that arrives after the panel has begun to resend still counts | U6 |
| `image_ack_order` | I05 | on, off: an F4-10 that arrives before the panel has answered the F4-07 is dropped | X-2 of `timing-contract.md` |
| `image_07_without_10` | I05 | `resend` (the mock's default), `wait`, `abort`: what the panel does when the F4-10 does not follow | U7 |
| `image_on_status_1` | I06 | `resend_now`, at the resend interval, or not at all | U8 |
| `image_next_after_ack_s` | I08 | 6 s by default | U9 |
| `image_resend_always` | I13 | off, on: the panel resends every file even when acknowledged, as seen live | U10 |
| `image_breaks_on` | I11 | `b0` by default. A status request can be added. | U11 |
| `image_first_total_ff` | I14 | on, off | Section 5 |
| `image_bad_crc` | F13 | a set of (image id, which send) that arrive damaged | Section 6 |
| `image_oversize`, `image_oversize_bytes` | F14 | an image id, 24,000 bytes by default | Section 6 |
| `capture_on_alarm`, `capture_on_alarm_images`, `alarm_capture_zones` | I10 | on, with a zone list | Section 10 |
| `image_jpeg_bytes`, `image_audio_bytes` | I03 | the sizes seen live (10.8 KB, 11.3 KB), and one just above a slot | Section 2 |

## 14. Scenarios

On virtual time, in `tests/scenarios/fs_NN_<name>.jsonl`. The specification column names the
Python tests whose assertions still hold, and says where they are changed on purpose.

| Id | Scenario | Specification |
|---|---|---|
| FS-01 | The first file waits. Its header says total 0xFF. Nothing is posted until the second header gives the count. Then index 0 is posted with that count. | film:9-10 (no Python test: the Python never posts early) |
| FS-02 | A clean capture of 11 files: 11 POSTs in index order, each with count 11, pictures then audio. Never more than two slots in use. | flm-14, changed: per file, not at the end |
| FS-03 | A resent file that was already posted is acknowledged and not posted. It is stored again only as a second chance for Home Assistant (FS-25). A resent last file starts no second film. | flm-15, flm-14 (acknowledgement count) |
| FS-04 | A bad CRC: status 1 twice, then status 0 and the file is lost. A bad audio clip on the third attempt is kept. | D2 section 6.4; flm-04 for the reassembler |
| FS-05 | The capture goes quiet after the count was declared. After 45 s it is closed. What was posted stays posted. The lost-file policy runs. | flm-18, changed: the files were already posted |
| FS-06 | Slow uplink. The post of file k stalls. File k+1 is READY: its acknowledgement is held up to 20 s, then it is dropped for the cloud and acknowledged. The panel never resends inside the 20 s. | section 7 (no Python test) |
| FS-07 | A failed POST is retried once after 2 s, before the next file. Two failures end the cloud posting for this capture. The panel is still acknowledged. | flm-09, flm-10 |
| FS-08 | A fatal reply ends the cloud posting for this capture. | flm-11 |
| FS-09 | Keep-alive priority. A keep-alive that falls due during a capture goes before the next file. The gap between keep-alive attempts never exceeds 90 s. | plan Phase 4; ka-13 |
| FS-10 | The stall test with a full capture: TLS stalls of 5 s and 15 s, zero UART bytes lost, every image acknowledgement inside its limit. | plan Phase 1 (LS-30) |
| FS-11 | Home Assistant. One event per file with the right fields. A fetch with the token returns the exact bytes. Without it, 401. After release, 404. With Home Assistant away, the cloud still gets all files. | spike B2 F8, E3 |
| FS-12 | Origin. A cloud capture is posted. A Home Assistant capture and a panel capture are acknowledged and offered, and not posted. | flm-20, changed: they are now acknowledged; replaces arb-27 |
| FS-13 | A new capture id closes the capture before it. The same id after the idle time is a new capture. | flm-16, flm-19 |
| FS-14 | Two captures: their files never interleave in the POSTs. | flm-17 |
| FS-15 | A header that declares more than a slot: status 0, lost, nothing stored. | D2 section 6.7 |
| FS-16 | Park, a master restart or flood silence in the middle of a capture: every slot is cleared, no acknowledgement is written. | arb-44; replaces flm-12 |
| FS-17 | Privacy. After each release the slot is all zero. The store, the log sink and every event hold no picture byte. | section 11 |
| FS-18 | Connection reuse on and off, against each value of the mock's `film_conn`. | section 8 |
| FS-19 | Cloud posting off: every capture is acknowledged and offered, nothing is posted. | flm-21; replaces arb-28 |
| FS-20 | Golden request. Each POST is byte for byte what `film_body` and `_post` build. | flm-07, flm-08, flm-23 |
| FS-21 | Resend of a file that waits for the count. The mock panel has `image_resend_always` on. File 1 is READY with no count. Its own resend arrives with the real total: the count is set, index 0 is posted once, the resend takes no slot, Home Assistant gets one event. | section 4, rule 3 (no Python test: the Python posts at the end) |
| FS-22 | Resend of a file that is POSTING, with the post stalled. The other slot stays free for the next new file. The slow-uplink path is not entered. | section 4, rule 3 |
| FS-23 | Resend of a file that is HELD. Not stored, acknowledged, no second event. A whole capture of 11 files with three sends each ends with 11 POSTs and 11 events. | section 4, rule 3; flm-14 for the count |
| FS-24 | A file that is always damaged. Each copy fails its CRC and the slot is cleared each time. The attempt count survives: status 1, status 1, then status 0 and the file is lost. It is not asked for a fourth time. | section 6; D2 section 6.4 |
| FS-25 | Second chance. Home Assistant is away for the first send of a file. The file leaves the arena. Its resend arrives with a slot free: it is stored and offered again, fetched, and not posted again. With no slot free it is only acknowledged. | section 4, rule 4 |
| FS-26 | A zone byte that is not BCD: the capture is acknowledged and offered, and nothing is posted. The cloud link drops and returns between the request and the first header: the capture is still posted as a cloud capture. | section 2; section 3; flm-13 |

No `fs_` file exists yet. They are Phase 4 work.

The streaming design is not shown to work until these run with the mock panel in the regime
seen live, `image_resend_always` on, and not only in its default of one send per file
(cloud-ha review, finding 5). FS-21 to FS-25 do. That review also asks three things of the
mock cloud that this package cannot give itself: a switch that makes a second post of the
same index a finding (`film_repost`), limits on the span and the task life of a capture, and
a profile that turns the seen regime on in both mocks. They are listed in `INDEX.md`, in the
Phase 1 review log, for the package that owns `mock-cloud.md`.

A scenario that is meant to tell a streamed upload from today's must run against the mock
cloud's `film_gap_max` and `film_short` switches. The declared count cannot tell them apart:
today's first POST already declares the full count while the server holds no file (section 5,
and the warning in `mock-cloud.md` section 6). FS-01, FS-02, FS-05 and FS-06 are those scenarios.

## 15. Defaults that waited for a ruling, and how each stands

| Default in this file | Ruling | Needs a decision | State, 17 Dec 2026 |
|---|---|---|---|
| A lost file is filled with the next picture (section 6, option B) | R-09 | yes | settled by default |
| Pace for at most 20 s by holding both acknowledgements, then drop (section 7) | R-10 | no | project default |
| One TLS connection per file (section 8) | R-11 | no | project default |
| Only captures the cloud asked for are posted (section 3) | R-12 | yes | settled by default |
| 2 slots of 16,384 bytes, fetchable for 30 s (sections 2 and 9) | R-13 | yes | settled by default |
| A file that fails its CRC is asked for again (section 6) | R-31 | no | project default |
| The capture endpoint is plain HTTP on the LAN (section 9) | Q13 | yes | settled by default |
| The cloud's certificate is not verified (section 8, `cloud.tls_verify: none`) | R-46 | yes | open. Provisional: not verified, as today |

The design questions were answered on 17 Dec 2026, with no answer to these. The four
that needed a decision take their recommended default and are no longer provisional. What the real
cloud does with a filled gap or a streamed capture is still on the unverified list (section 12).

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No state, scenario id or switch name was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 8, bound on the gap | "It holds by construction: the longest interval is 60 s and the longest film job is 20 s" | it holds only once the worker has a whole-job limit, or an I/O timeout sized for it | `HttpsJobs` has a per-call I/O timeout only, and a given-up job holds the worker until the transport returns (`core-contracts.md` section 2) |
| Section 8, job limits | "A job that hits its limit is closed by the worker" | the core gives the job up. The worker is bounded per call | the same |
| Section 4 | nothing on a given-up job | its slot stays pinned until the worker returns | the same |
| Section 8, option | `film_connection`, "which `yaml-schema.md` does not have yet" | `cloud.film_connection`, now in the schema | the request was met in this pass |
| Section 9, last paragraph | "Whether the stock still-image platform can send a header was not tested" | the `downloader` action sends the header. Stills are `local_file` cameras in Home Assistant | the Home Assistant surface package read it in the source of Home Assistant 2026.11.0 |
| U12 | open | read in source, not run | the same |
| U13 | not there | a retry reposts a file the service may already hold | `mock-cloud.md` section 14, item 2 |
| Section 13, `film_same_bytes` | "to add" | "to add", and recorded in `mock-cloud.md` section 15 as not built | the mock cloud was finished before the request reached it |
| Section 14 | nothing on which switches a streaming test needs | `film_gap_max` and `film_short`, not the count | `mock-cloud.md` section 6 |
| Section 15 | not there | the defaults that wait for a ruling | so that a provisional default is marked as one |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| U5 | "Which key exchange does it pick" open | answered by the probe. The handshake cost on the board is open and heavier than assumed | the probe of 17 Dec 2026 (record not published): RSA 4096, a chain of two certificates |
| Section 15 | "Defaults that wait for a ruling ... Each is provisional until answered" | a state for each. R-09, R-12, R-13 and Q13 are settled by default. R-46 is new and open | the design answers, and the probe |

### After the closure packages, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 4, a job at its limit. Section 8, bound on the gap and job limits | the worker is free "when its transport call returns", and the bound needs "a deadline for the whole job inside the worker, or an I/O timeout small enough" | the worker ends a job at `job_timeout_ms`. Phase 4 must set it on every request and size `io_timeout_ms` with it | the firmware closure package added the whole-job limit |
| Section 13, `film_same_bytes` | "to add ... Not built" | built, with its profile | the mocks closure package |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (`docs/reviews/phase1/`). No state, scenario id or switch name was
changed. Scenarios FS-21 to FS-26 and unknowns U14 and U15 are new.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 1, header | a field "index" | none: the header has no index | design review, finding 28. `film.py:7-11` |
| Section 1 | "The real count comes with the second header" | with every later header, a resend of the first file included. A row for today's resend regime | design review, blocker 3 |
| Section 2, slot record and capture table | the attempt count in the slot record. The table had "posted" and "lost" bits | every decision keyed on (zone, capture id, image id) in the table: attempts, place, last status, offered, fetched, posted, lost | design review, blocker 3: a cleared slot lost the count, and a resend of a held file had no rule |
| Section 2 | nothing on a zone byte that is not BCD | acknowledged, offered, not posted | design review, finding 29 |
| Section 3 | nothing on a lost cloud link | the request tag survives it | design review, finding 14 |
| Section 4, choosing a slot | "a FREE slot; a HELD slot; none", for every header | six rules by the place of the image id. A resend of a held file takes no slot | design review, blocker 3 |
| Section 5 | "Two things differ on the wire" | four: the keep-alive cadence and status 1 added | design review, finding 16 |
| Section 5, resend row | one row, "a file already posted" | two rows: still in hand, and already posted | design review, blocker 3 |
| Section 6 | "A new capture id on the same zone" | another zone or another capture id | design review, finding 27. `film.py:160` |
| Section 8, priority | before the next film file | and before a retry | design review, finding 16: without it the 90 s bound read as 112 s |
| Section 9, fetch | the `downloader` action with the token as a header | a `shell_command` with curl that reads the token from a file | cloud-ha review, finding 9 |
| Section 9 | a file can be fetched for 6 to 13 s, nothing on a miss | fetchable once and briefly. A second chance on a resend. `capture_index` as the list | cloud-ha review, finding 10 |
| U1 | no evidence cited | the one report there is, which points to collect then post | design review, finding 16 |
| FS-03 | "not stored" | stored again only as a second chance | the second chance rule |

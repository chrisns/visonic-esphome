# Timing contract

Status: design, written before any protocol code. Owner: WP4a.

This file lists every timing constant, timeout, delay, gap, retry count, window, budget and cache
lifetime in the Python integration, and rules on each one for a single in-process master. It also lists the
pyvisonic rules from `docs/phase0/D1-reachability-control.md` section 3 that interact with these rows.
The line scheduler (`line-scheduler.md`) uses the names given here.

Nothing here was measured on a panel. Every value that is kept is a default, and the exit report
lists every panel-facing delay as unverified until hardware (plan, "What local green will and will
not prove").

**One value here differs from what runs live today** (two until 19 Dec 2026). The cloud reply
window (T-A11) is 2 s here and 10 s live. The ceiling for one cloud request (T-A12) is the live
30 s since the ruling of 19 Dec 2026 (row T-A12); it was 10 s. The plan's
default is "behaviour parity with what runs live", so this is a deliberate departure. It was
ruling R-18 (not published). It had no answer, so it was settled by default on 17 Dec 2026: 2 s and 10 s stand, and they are no longer
provisional. The reasons are in conflict X-3. Both are YAML options, so the live values can be put back with two
lines. Every other row that is kept starts from the live value.

## 0. How to read the tables

File keys. The Python integration is under the reference Python tree (`custom_components/visonic/` of chrisns/visonic, branch pr/visonic-all at commit 0990cb0: davesmeghead/visonic plus my cloud uplink and panel configuration code, proposed upstream in its pull requests 302 and 303, the "oracle tree").

| Key | File | Key | File |
|---|---|---|---|
| arb | `direct/pl31/arbiter.py` | mgr | `panel_config/manager.py` |
| ses | `direct/pl31/session.py` | eng | `panel_config/engine.py` |
| ka | `direct/pl31/keepalive.py` | tr | `panel_config/transport.py` |
| film | `direct/pl31/film.py` | frames | `panel_config/frames.py` |
| esp | `direct/pl31/esp.py` | cu | `cloud_uplink.py` |
| codec | `direct/pl31/codec.py` | | |

pyvisonic keys are the ones in D1 section 0 (`desp`, `seq`, `proto`, `mh`, `send`, `rec`, `img`,
`vis`, `cmc`, `cmi`, `cct`), all under `third_party/pyvisonic-4.1.6/src/pyvisonic/`.

D1 identifiers. D1 section 3 has six tables and no row numbers. This file names a D1 row as
`D1-3.s.n`: section 3.s, row n counted from the first data row. Example: `D1-3.1.1` is "Minimum gap
between sends, PowerMaster, 150 ms". The row counts are 23, 13, 5, 24, 20 and 17, which is the 102
rules that G0 quotes.

"Default / live" gives the constructor default and, where it differs, the value that runs live
(`ENGINE_OPTIONS` at mgr:103-108, the options table at cu:81-99 and the wiring at cu:411-451).
The live value is the starting point for the firmware unless the row says otherwise.

"Tuned" says what the value was fitted to:

| Code | Meaning |
|---|---|
| P | A panel behaviour. The code comment or the notes say "seen live". |
| C | A behaviour of the cloud. |
| W | Chosen with Wi-Fi and TCP latency in the path. |
| M | Chosen because two or three masters share the line and cannot see each other. |
| H | An artefact of asyncio, TCP or Home Assistant. |
| N | New in the firmware. No Python source. |

Ruling is for one master that owns the UART:

- **KEEP**: same rule, same default value.
- **TRANSFORM**: the need stays, the mechanism or the scope changes. The cell says into what.
- **DROP**: the problem cannot occur with one in-process master, or the code path is not ported.

"YAML" says whether the value must be overridable from the device YAML. "yes" means a documented
option. "adv" means a key under `advanced:`, for bench work. "no" means a compile-time constant.
`yaml-schema.md` section 5 says where each kind is set and derives the key from the C++ name, so
the names here are an interface: `kCloudBackoffInitialMs` is the key `cloud_backoff_initial`.
Bounds for an override are in section 5c. All C++ names are for `vc_timing.h` in
`components/visonic_core/`. All times are 64-bit monotonic milliseconds (plan, contract 1).

## 1. Cloud role: `arbiter.py` and its live overrides

| Id | Name | Default / live | Cite | Protects against | Tuned | Ruling | C++ constant | YAML |
|---|---|---|---|---|---|---|---|---|
| T-A01 | `HOLD_GRACE` | 3.0 s | arb:46, arb:606-610, arb:705 | A reply that arrives after its requester gave up. Seen live: a 3F came 1.2 s after the hold ended, was taken for a foreign download, and the cloud link was dropped for 105 s (tests/pl31/test_arbiter.py:903-911). | P, M | TRANSFORM into the late-reply grace of the in-flight slot (`line-scheduler.md` section 5). The fact about the panel stays. The hold API goes. | `kLateReplyGraceMs` = 3000 | adv |
| T-A02 | `IMAGE_FIRST` | 60 s | arb:66, arb:507-509 | Acking pictures that nobody asked for through the module. The first F4 came 12 s after the request live. | P, M | TRANSFORM. The firmware acknowledges every capture (G0 ruling), so the window no longer decides whether to acknowledge. It decides the origin tag: a capture whose first header arrives within this time of a cloud `AD 0B` is a cloud capture and is posted to the cloud. | `kCaptureExpectMs` = 60000 | adv |
| T-A03 | `IMAGE_GAP` | 45 s | arb:67, arb:653, arb:800-810 | A capture that never ends because its last file was lost. Each F4 frame keeps the window open this long. | P | KEEP as the capture idle timeout. It must stay above the panel's resend interval (about 37 to 40 s, seen live). | `kCaptureIdleMs` = 45000 | adv |
| T-A04 | `IMAGE_CAP` | 1500 s | arb:68, arb:508-509 | An image window that never closes. An unacknowledged 11 file capture takes about 20 min (seen live). | P | TRANSFORM. The value is kept. The start moves: in the Python the 1500 s run from the write of the image request (arb:508), about 12 s before the first header. Here they run from the first header, which is when image stream mode begins, because a capture the panel starts has no request. | `kCaptureCapMs` = 1500000 | adv |
| T-A05 | `F4_10_FALLBACK` | 1.5 s | arb:69, arb:831-836 | The panel dropping an F4-10 written straight after the F4-07. The code comment says the panel then resent every image three times (seen live 17 Dec 2026). The notes say the change was "not shown to help" (note: SPEC.md 13r). | P | KEEP. G0 default: two-step image acknowledgement. See conflict X-2. | `kImageAckStep2FallbackMs` = 1500 | yes |
| T-A06 | `IMAGE_ACK_DELAY` | 0.1 s | arb:70, arb:785 | Acknowledging before the panel has finished the image. A genuine module acknowledges about 0.1 s after the last F4-05 (note: IMAGES-EVENTS-PLAN.md A1). | P | KEEP. | `kImageAckDelayMs` = 100 | yes |
| T-A07 | `B0_REPLY_TAIL` | 1.5 s | arb:71, arb:647 | Cutting off a multi-frame B0 reply. A 14 setting read arrived as frames up to 1.5 s apart. A 0.5 s tail dropped 12 of 14 (seen live). | P | KEEP for every owner that expects more than one B0 frame. | `kB0ReplyTailMs` = 1500 | adv |
| T-A08 | `DOWNLOAD_CYCLE_IDLE` | 3.0 s | arb:72, arb:684-687 | A cloud download cycle that the cloud abandoned between its 09 and its 0F keeping the line busy for ever. | C | TRANSFORM into the idle limit of a session mode held by the cloud. The meaning changes: in the Python the 3 s only let another master back onto the line. Here the scheduler writes the 0F itself when they run out, so a cloud that is slower than 3 s between two requests of one cycle loses the cycle. `open-rulings.md` R-32. | `kCloudSessionIdleMs` = 3000 | adv |
| T-A09 | `LOCAL_BUSY_RETRY` | 0.2 s | arb:73, arb:482-485 | A cloud arm or write going out while Home Assistant's command lock is held. The uplink polls the lock. | M | DROP. A Home Assistant command is a higher priority class in the one queue. Nothing is polled. | none | no |
| T-A10 | `REPLY_TAIL` | 0.5 s | arb:92, arb:635-637, arb:647-649 | Waiting the whole window after a reply, or after the panel's ACK of a request that has no reply (0A, 0B, 0F, 24). | P | KEEP for cloud-owned requests that are not B0. | `kReplyTailMs` = 500 | adv |
| T-A11 | `window` | 2.0 s / 10 s | arb:310, arb:502, cu:95, cu:438 | Closing a cloud request before the panel has answered. The live value is five times the default. | W, M | TRANSFORM into the reply timeout of a cloud-owned in-flight slot. Start from the code default, not the live value: with one master the reply is not queued behind another master's traffic. See conflict X-3. | `kCloudReplyTimeoutMs` = 2000 | yes |
| T-A12 | `max_window` | 10 s / 30 s | arb:311, arb:502, cu:96, cu:439 | A request whose tail keeps being extended for ever. | W, M | KEEP as the hard limit of one cloud-owned slot, at the live 30 s. Test-owner ruling of 19 Dec 2026 (test review 2, package fixt): at 10 s a live fourteen-setting read, one frame every 1.5 s, was cut after seven frames and the cloud had to ask again; `review2_fourteen_frame_reply_at_1500_ms_stops_at_the_cloud_slot_hard_limit` now requires all fourteen, and a master poll behind the slot still waits no longer than the limit. | `kCloudSlotHardMs` = 30000 (was 10000) | yes |
| T-A13 | `ack_wait` | 0.5 s | arb:312, arb:515, arb:528-531 | The cloud waiting for a VIS-ACK when the panel sends no ACK of its own. The uplink then sends a synthetic one. | C | KEEP. A request is acknowledged only after it was written (S1). | `kCloudSynthAckMs` = 500 | adv |
| T-A14 | `stealth_idle` | 45 s | arb:322, arb:886, arb:892-900 | Staying paused for ever when the other master's download ends without a 0F. | M | DROP. The master's download is a mode with a known end. | none | no |
| T-A15 | `dedupe_for` | 30 s | arb:323, arb:420-425 | Writing a read twice when the cloud resends it after it was answered. Arms, writes and download requests are never rewritten while they are remembered. | C | KEEP. | `kCloudDedupeMs` = 30000 | adv |
| T-A16 | `max_queue` | 2 | arb:324, arb:439-441 | An unbounded backlog of cloud requests. An overflowing request is dropped unacknowledged so the cloud resends it. | C | KEEP. | `kCloudQueueCap` = 2 | no |
| T-A17 | `quiet_rx` | 0.3 s | arb:325, arb:450-454 | Writing into a frame that is still arriving, or into the tail of another master's exchange. | M, P | TRANSFORM into one admit rule for cloud and config requests: no receive byte for this long, and never while a frame is partly received. It is merged with T-E09. See conflict X-1. | `kQuietRxMs` = 300 | adv |
| T-A18 | partial frame age | 2.0 s | arb:453 | Treating a stale partial frame as a busy line for ever. | P | KEEP, as the same constant as `D1-3.2.8`. | `kPartialFrameMs` = 2000 | no |
| T-A19 | `quiet_after_frame` | 1.0 s | arb:326, arb:455-456, arb:600-601 | Colliding with the other master's ACK and follow-up, which the bridge cannot see. | M | DROP. The scheduler sends the ACK itself and knows when. The gap after it is `D1-3.1.1`. See conflict X-1. | none | no |
| T-A20 | `max_defer` | 10 s | arb:327, arb:476-479, arb:488-491 | Writing a stale request. The cloud resends about every 10 s (seen live 17 Dec 2026, note: LIVE-TEST-2026-12-17.md 8), so a request older than that is dropped unacknowledged. | C | KEEP. | `kCloudMaxDeferMs` = 10000 | adv |
| T-A21 | gate jitter | 0 to 0.1 s random | arb:493 | Falling into step with the other master's polls. | M | DROP. | none | no |
| T-A22 | `download_cache_ttl` | 0 (off) / 3600 s | arb:329, arb:363, arb:727-759, cu:71, cu:448 | One installer-programming event in the panel log for every cloud download cycle. The cloud runs a cycle about every 5 min (seen live). | C, P | KEEP the lifetime at the live value. The cache is in RAM and is empty after a restart. The cache mechanism itself is redesigned in Phase 4, not ported: as deployed, a read that follows a probe never reaches the panel (`open-rulings.md` R-34). | `kDownloadCacheTtlMs` = 3600000 | yes |
| T-A23 | cached reply delay | 0.1 s | arb:758 | The cached reply reaching the cloud before the ACK of its request. | C | KEEP. | `kCachedReplyDelayMs` = 100 | no |
| T-A24 | recent-request table | 32 entries | arb:563-564 | Unbounded memory for the resend check (T-A15). | H | KEEP as a fixed table. | `kCloudRecentCap` = 32 | no |

## 2. Cloud link: `session.py`, `keepalive.py`, `cloud_uplink.py`

| Id | Name | Default / live | Cite | Protects against | Tuned | Ruling | C++ constant | YAML |
|---|---|---|---|---|---|---|---|---|
| T-S01 | `CLOUD_DISCONNECT_RECONNECT` | 10 s | ses:46, ses:433-441 | Outlasting the cloud's offline timer (about 4 min). The cloud asks for a disconnect after each poll: 388 times in 5 h while the panel showed online (seen live). | C | KEEP. | `kCloudRedialAfterHangupMs` = 10000 | adv |
| T-S02 | `REPLAY_WINDOW` | 60 s | ses:49, ses:562-575 | An encrypted frame replayed on a later connection. | C | KEEP if encryption is built. Encryption has never worked against the real receiver (note: SPEC.md 13r). | `kReplayWindowMs` = 60000 | no |
| T-S03 | `MAX_CLOCK_OFFSET` | 3600 s | ses:50, ses:648-653 | A NAK that claims an absurd clock difference. | C | KEEP with T-S02. | `kMaxClockOffsetS` = 3600 | no |
| T-S04 | `connect_timeout` | 10 s | ses:126, ses:415-417 | A TCP connect that never completes. | W | KEEP as the limit of the non-blocking connect. | `kCloudConnectTimeoutMs` = 10000 | adv |
| T-S05 | `ack_timeout` | 5 s | ses:127, ses:535-540 | A frame of the client's that the cloud never acknowledged. It is resent. | C | KEEP. | `kCloudAckTimeoutMs` = 5000 | adv |
| T-S06 | `max_retries` | 2 resends | ses:128, ses:537-538 | Resending for ever. After the third attempt the link is closed. | C | KEEP. | `kCloudMaxResends` = 2 | no |
| T-S07 | `max_in_flight` | 1 | ses:129, ses:707 | More than one of the client's frames waiting for a VIS-ACK. | C | KEEP. | `kCloudMaxInFlight` = 1 | no |
| T-S08 | `rx_watchdog` | 120 s | ses:130, ses:531-532 | A link that is open and dead. | C | KEEP. | `kCloudRxWatchdogMs` = 120000 | adv |
| T-S09 | `keepalive_interval` | off / off | ses:131, ses:541-543, cu:91, cu:416 | An idle 5001 link. Off live: the cloud hangs up after each poll anyway. | C | KEEP, off by default. | `kCloudIdleHelloMs` = 0 | yes |
| T-S10 | `backoff_initial` | 10 s / 5 s | ses:133, cu:93, cu:417 | Redialling a failing cloud too fast. | C | KEEP at the live value. | `kCloudBackoffInitialMs` = 5000 | yes |
| T-S11 | `backoff_max`, doubling | 300 s, times 2 | ses:134, ses:396, ses:421, cu:94 | Same. | C | KEEP. | `kCloudBackoffMaxMs` = 300000 | yes |
| T-S12 | `stable_after` | 60 s | ses:135, ses:428, ses:388-392 | A growing backoff that never resets. A link that was up this long and ended normally starts again from the initial value. | C | KEEP. | `kCloudStableAfterMs` = 60000 | no |
| T-S13 | `resume_delay` | 5 s / 2 s | ses:136, ses:408, cu:68, cu:419 | Dialling the cloud the instant the panel link comes back, while it may still flap. | H, P | TRANSFORM. "Panel link up" becomes "the master is in a running mode". The wait stays at the live value. | `kCloudResumeDelayMs` = 2000 | adv |
| T-S14 | `update_timeout`, `ka_min` | 10 s, 5 s | ses:139-140, ses:356-360 | The old GET poll of update.php. Not used live: `update_url` is empty (cu:86, cu:415). | C | DROP with the GET poll path. The JSON keep-alive (T-K rows) is the proven one. | none | no |
| T-S15 | `tick` | 0.25 s | ses:141, ses:519-523 | Granularity of the asyncio timer loop. | H | DROP. Timers are driven by `tick(now_ms)`. | none | no |
| T-S16 | `stop` grace | 2.0 s | ses:248 | An asyncio task that will not end. | H | DROP. | none | no |
| T-S17 | acknowledged-id memory | 32 ids | ses:179, ses:598-599 | Treating a duplicate ACK as the ACK of another frame. | C | KEEP as a fixed ring. | `kCloudAckedRing` = 32 | no |
| T-S18 | DC-09 timestamp window | plus 20 s, minus 40 s | ses:558-561 | An encrypted frame with a stale timestamp. | C | KEEP with T-S02. | in the DC-09 module | no |
| T-K01 | `KA_MIN` | 5 s | ka:30, ka:57-68 | A reply that asks for a keep-alive faster than this. | C | KEEP. | `kKeepAliveMinMs` = 5000 | no |
| T-K02 | `KA_MAX` | 60 s | ka:31 | A reply that asks for a gap long enough to cross the offline timer. | C | KEEP. | `kKeepAliveMaxMs` = 60000 | no |
| T-K03 | `KA_DEFAULT` | 10 s | ka:32, ka:232 | A reply with no usable interval, and the wait after a failed poll. | C | KEEP. The interval runs from the end of one poll to the start of the next (ka:230-232). | `kKeepAliveDefaultMs` = 10000 | no |
| T-K04 | `WARN_AFTER` | 3 failures | ka:33, ka:207-213 | Log noise on a single failed poll. | H | KEEP. The same count drives a diagnostic for Home Assistant. | `kKeepAliveWarnAfter` = 3 | no |
| T-K05 | `MAX_REPLY` | 65536 bytes | ka:34, ka:87-117 | An endless reply. | H | TRANSFORM into a small static reply buffer. A live reply is under 100 bytes (note: SPEC.md 13). A longer reply fails the job. | `kHttpReplyMax` = 1024 | no |
| T-K06 | keep-alive `timeout` | 10 s | ka:129, ka:195 | A poll that hangs in DNS, TLS or the reply. | W | KEEP as the HTTPS job limit for a keep-alive. It is the time after which the core gives the job up. Phase 4 puts the same figure into the request as `job_timeout_ms`, and the worker then ends the job there too (`core-contracts.md` section 2, item 9). | `kKeepAliveJobTimeoutMs` = 10000 | adv |
| T-K07 | socket close wait | 1.0 s | ka:189, film:264 | An asyncio close that hangs. | H | DROP. The worker closes its own socket. | none | no |
| T-U01 | `STORE_SAVE_DELAY` | 10 s | cu:65, cu:330 | Writing the message id to disk on every frame. | H | TRANSFORM. Flash is written far less often: the store holds a reserved high-water mark and is written once per `kMsgIdReserve` ids. After a restart the id starts at the mark. | `kMsgIdReserve` = 100 | no |
| T-U02 | `ATTRIBUTE_REFRESH` | 30 s | cu:66, cu:332-335 | Entity attribute churn in Home Assistant. | H | DROP. The ESPHome sensors have their own throttle. | none | no |
| T-U03 | `RESTART_DELAY` | 60 s | cu:67, cu:505-506 | A crashed asyncio worker task. | H | DROP. The roles are state machines and cannot end. | none | no |
| T-U04 | `start_id` | 6000 | cu:92, cu:348-358 | Starting the message id at a value the cloud has just seen. | C | KEEP as the first id when the store is blank. | `kCloudStartId` = 6000 | yes |
| T-F01 | `FATAL_REPLIES` | "4", "5", "6" | film:47, film:292-293 | Posting the rest of a film that the server cannot store. | C | KEEP. | table in the film role | no |
| T-F02 | film `timeout` | 20 s | film:205, film:272 | A post that hangs. | W | KEEP as the HTTPS job limit for one file. Same note as T-K06: with `job_timeout_ms` set to this figure, a file that was given up stays pinned until the worker ends the job at that limit. | `kFilmJobTimeoutMs` = 20000 | adv |
| T-F03 | film retry | 1 retry after 2.0 s | film:206, film:269-282 | One lost post ending the film. | W | KEEP. While a file waits for its retry it holds an arena slot (`film-streaming.md` section 6). | `kFilmRetryDelayMs` = 2000, `kFilmAttempts` = 2 | adv |
| T-F04 | one film at a time | 1 | film:219, film:302-305 | Two films interleaving their files. | C | KEEP. It follows from one HTTPS job at a time. | none | no |

## 3. Config engine: `engine.py`, `manager.py`, `transport.py`

| Id | Name | Default / live | Cite | Protects against | Tuned | Ruling | C++ constant | YAML |
|---|---|---|---|---|---|---|---|---|
| T-E01 | `max_attempts` | 4 | eng:241, eng:394-424 | Trying for ever. After four failed attempts the operation ends as busy. | P, M | KEEP. | `kEngineMaxAttempts` = 4 | adv |
| T-E02 | `idle_quiet` | 1.0 s | eng:245, eng:440, eng:446 | Logging in while another exchange is still on the line. The check runs twice: before the guard and again inside it. | M, P | KEEP as a grant condition of session mode. With one master the second check is the same check. | `kSessionQuietMs` = 1000 | adv |
| T-E03 | `session_gap` | 0 / 10 s | eng:246, eng:484-493, mgr:104 | A login that follows another session too closely. The panel answers it with a 3C whose status byte is 07 and ignores the command. It also answers B0 requests with busy for some seconds (seen live). | P | KEEP, and make it line-global: it runs from the end of any session of any owner, the master's start-up download included. | `kSessionGapMs` = 10000 | yes |
| T-E04 | `command_delay` | 0 / 0.2 s | eng:247, eng:463-467, mgr:107 | The panel dropping a command that arrives glued to the ACK of its 3C. Four of four attempts failed without it (seen live). | P, M | KEEP. It was found while two masters both acknowledged the 3C. With one ACK the need may differ. See conflict X-5. | `kSessionCommandDelayMs` = 200 | yes |
| T-E05 | `idle_timeout` | 15 s | eng:252, eng:440 | Waiting for ever for a quiet line before a session. | M | TRANSFORM into the longest wait for a session grant. Then the attempt fails as busy. | `kSessionGrantWaitMs` = 15000 | adv |
| T-E06 | `login_timeout` | 2.0 s | eng:253, eng:451 | A login that the panel never answers. The 3C came within about 0.2 s live. | P, W | KEEP. | `kSessionLoginTimeoutMs` = 2000 | adv |
| T-E07 | `reply_timeout` | 2.0 s | eng:254, eng:469 | A session command that the panel ignored. | P, W | KEEP. | `kSessionReplyTimeoutMs` = 2000 | adv |
| T-E08 | `backoff` | 3 to 8 s random | eng:255, eng:412, eng:503 | Retrying a session into the same collision. The random part keeps two masters out of step. | M, P | TRANSFORM. Fixed 3 s. The random part is dropped. After a login the 10 s gap (T-E03) is the longer wait and governs. | `kSessionBackoffMs` = 3000 | adv |
| T-E09 | `b0_quiet` | 0.3 s | eng:256, eng:555, eng:561 | Sending a session-less request into another exchange. | M, P | TRANSFORM. Merged with T-A17 into `kQuietRxMs`. | `kQuietRxMs` = 300 | adv |
| T-E10 | `b0_idle_timeout` | 5 s | eng:257, eng:555 | Waiting for ever for a quiet line before a B0 request. | M | TRANSFORM into the longest time a config request waits for admission. See also T-M04. | `kConfigAdmitWaitMs` = 5000 | adv |
| T-E11 | `b0_timeout` | 3.0 s | eng:258, eng:567-570 | A B0 request with no reply. | P, W | KEEP as the reply timeout of a config-owned slot. See conflict X-3. | `kConfigB0ReplyTimeoutMs` = 3000 | adv |
| T-E12 | `b0_backoff` | 2 to 5 s random | eng:259, eng:601, eng:718-722 | Retrying a busy B0 request at once. | M, P | TRANSFORM. Fixed 2 s. | `kConfigB0BackoffMs` = 2000 | adv |
| T-E13 | `connect_timeout` | 5 s | eng:260, eng:439, tr:114 | A TCP connect to the bridge that hangs. | H | DROP. There is no TCP link to the panel. | none | no |
| T-E14 | `MAX_GAP`, `SESSION_MERGE_GAP`, block size | 16 bytes, 0xB0 bytes, 0xB0 bytes | eng:68, mgr:99, frames:49 | More sessions than needed. A wider merge reads more bytes in fewer sessions. A gap is never bridged over a sensitive byte (eng:909-930). | P | KEEP. These set how many logins an operation costs. | `kReadMergeGap` = 16, `kSessionMergeGap` = 176, `kMaxBlock` = 176 | no |
| T-E15 | attempt length | about 5 s worst, 3 s for B0 | eng:223-225 | Not a constant in the Python. It is the sum of T-E02, T-E06 and T-E07. | P | TRANSFORM into the watchdog of session mode: a holder that has not released by then is released by the scheduler. | `kSessionMaxHoldMs` = 8000 | adv |
| T-M01 | `OP_TIMEOUT` | 60 s | mgr:75, mgr:852, mgr:872 | One read or one change that never ends. | H | TRANSFORM into the deadline of a config job. An ESPHome action must answer within 30 s (G0 section 1, spike B2), so anything longer is start plus status. | `kConfigOpDeadlineMs` = 60000 | adv |
| T-M02 | `LONG_TIMEOUT` | 300 s | mgr:76, mgr:1004, mgr:1171 | A refresh, enrol or remove that never ends. | H | TRANSFORM as T-M01. | `kConfigLongDeadlineMs` = 300000 | adv |
| T-M03 | `OWN_SESSION_SETTLE` | 30 s | mgr:77, mgr:772-785, mgr:787-810 | The panel reading as installer or download mode for some seconds after the firmware's own session (seen live 17 Dec 2026). Inside this time that reading is a retryable busy, not a refusal. | P | KEEP, line-global: it applies after any session of any owner. | `kInstallerSettleMaxMs` = 30000 | yes |
| T-M04 | `LOCK_TIMEOUT` | 10 s | mgr:78, mgr:679-682 | The config engine waiting for ever behind a Home Assistant command. | M | DROP as a lock. The bound survives as T-E10. | none | no |
| T-M05 | `RELEASE_HOLD`, `RELEASE_STEP` | 10 s, 0.5 s | mgr:79-80, mgr:731-755 | An arm sent while the panel is still in installer programming after a session. The panel would drop it. The lock is kept until the panel reads normal, at most 10 s. | P | KEEP the 10 s, line-global, as the post-session hold on commands. TRANSFORM the 0.5 s poll into a state-change event. | `kPostSessionHoldMs` = 10000 | yes |
| T-M06 | `PYVISONIC_IDLE_WAIT`, `PYVISONIC_IDLE_STEP` | 1.0 s, 0.1 s | mgr:81-82, mgr:716-729 | Starting an attempt while pyvisonic has a frame queued or a reply pending. | M | DROP. The scheduler owns the queue and the in-flight slot. | none | no |
| T-M07 | `SESSION_FAILURE_LIMIT` | 3 passes | mgr:83, mgr:1070-1082 | An automatic refresh that opens a failing session every hour for ever. | P | KEEP. | `kSessionFailureLimit` = 3 | no |
| T-M08 | `FIRST_REFRESH_DELAY` | 90 s | mgr:87, mgr:1574-1575 | Reading configuration while the integration is still starting. | H, P | TRANSFORM. The delay runs from the moment the master is in a running mode and the state reads disarmed and idle. | `kConfigFirstRefreshMs` = 90000 | adv |
| T-M09 | `RETRY_DELAY`, `MAX_AUTO_FAILURES` | 300 s, 5 | mgr:88-89, mgr:1565, mgr:1574 | A failing background refresh that repeats without end. | H | KEEP. | `kConfigRetryMs` = 300000, `kConfigMaxAutoFailures` = 5 | no |
| T-M10 | `CORE_FRESH` | 120 s | mgr:90, mgr:1162-1168 | Reading the zone tables again when they were just read. | H | KEEP as a cache lifetime. | `kConfigCoreFreshMs` = 120000 | no |
| T-M11 | `BATCH` | 64 settings | mgr:91, mgr:994-997 | One engine call that holds the line too long. A command can get in between two batches. | P | KEEP as the job size. | `kConfigBatch` = 64 | no |
| T-M12 | `SESSION_READS`, `SESSION_BUDGET` | 6 raw reads, 3600 s | mgr:98, mgr:100, mgr:575-577, mgr:1034-1058 | Automatic refreshes putting the panel into installer programming more than a few times an hour. Any attempt uses the budget, a failed one too. | P | KEEP as the config share of the firmware-wide login budget (T-N01). | `kConfigAutoSessionReads` = 6, `kConfigAutoSessionPeriodMs` = 3600000 | yes |
| T-M13 | settle poll | 1.0 s | mgr:808 | Asking the safety check in a tight loop while waiting for the panel to settle. | H | TRANSFORM into a state-change event with the T-M03 deadline. | none | no |
| T-M14 | `HISTORY` | 20 entries | mgr:92, mgr:366 | Unbounded diagnostics history. | H | DROP. A last-result record replaces it. | none | no |
| T-M15 | person's share of logins | 16 logins in any hour | none: new in fixh (config-ha review F3) | A loop of Home Assistant jobs draining the login bucket to the user reserve, which locks the cloud and the automatic refresh out (R-04's reason). | P | NEW. Checked before an operation's first session only; a running operation is not cut. With T-M12 it stays within the refill of T-N01. | `kConfigUserLoginsPerHour` = 16 | no |
| T-P01 | `partial_timeout` | 1.0 s | tr:67, tr:184-187 | A partial frame that swallows the frames after it. | H, P | TRANSFORM. One reader, one value. See conflict X-4. | `kPartialFrameMs` = 2000 | no |
| T-P02 | `_INBOX_MAX` | 512 frames | tr:26, tr:79 | Unbounded memory for frames nobody waited for. | H | DROP. A reply is matched as it arrives. The matched frame is copied once and stays valid until the next expect (spike E, contract 2). | none | no |
| T-P03 | `_READ_SIZE`, `_CLOSE_WAIT`, idle poll | 4096 bytes, 1.0 s, 1 ms | tr:25, tr:27, tr:286 | TCP and asyncio details. | H | DROP. | none | no |
| T-P04 | command within 100 ms of the ACK | 100 ms | tr:128-130 | Nagle holding the command back after the ACK of the 3C. | W | DROP. No TCP. The live finding T-E04 replaced the belief behind it. | none | no |

## 4. The TCP bridge client: `esp.py` and `codec.py`

| Id | Name | Default / live | Cite | Protects against | Tuned | Ruling | C++ constant | YAML |
|---|---|---|---|---|---|---|---|---|
| T-B01 | `rx_idle` | 120 s | esp:44, esp:136-138 | A bridge link that is open and dead. No UART byte for this long drops the link and pauses the cloud. | H, P | TRANSFORM. The cloud role takes "panel unreachable" from the master's link state. The detector depends on the master's mode: in PowerLink the PowerLink-lost rule `D1-3.5.3` and the probe after it, in the other modes the silence rule `D1-3.6.3` (240 s). See conflict X-6. What Home Assistant is shown is a third, faster thing: the quiet-panel detector T-H08. | none of its own | no |
| T-B02 | `reconnect_delay`, `connect_timeout`, `may_connect_poll`, TCP keep-alive | 5 s, 10 s, 1.0 s, 30 s idle with 3 probes 10 s apart | esp:16, esp:42-47 | Loss of the TCP link to the bridge, and its few client slots. | H | DROP. | none | no |
| T-B03 | reassembler `max_gap` | 2.0 s | codec:400, codec:485-488 | A stale partial frame. | P | KEEP. Same constant as `D1-3.2.8`. | `kPartialFrameMs` = 2000 | no |

## 5. New constants with no Python source

These exist because the firmware has duties that Home Assistant or the second master carried, or
because G0 section 2 adds a rule. Every value is a proposal. `open-rulings.md` lists the ones a
person should confirm.

| Id | Name | Value | Why it exists | C++ constant | YAML |
|---|---|---|---|---|---|
| T-N01 | Login budget | 30 tokens, one refilled every 120 s of uptime | G0 section 2 and D1 section 11 point 7: a firmware-wide count of logins per hour. `line-scheduler.md` section 8. A start of the master begins only with `kLoginReserveUser` (2) tokens in the bucket and makes at most `kStartLoginMax` logins (T-N21). | `kLoginBudgetCap` = 30, `kLoginRefillMs` = 120000 | yes |
| T-N02 | Login reserves | automatic config and cloud logins need more than 4 tokens left. A person's config request needs more than 2. | The master's own recovery must not be starved by the other spenders. The user reserve is what a start of the master can always count on, so it is also the number of tokens a start needs before it begins. The automatic reserve is the same figure as `kStartLoginMax`: what automatic spenders and the cloud leave is always one whole start. | `kLoginReserveAuto` = 4, `kLoginReserveUser` = 2 | adv |
| T-N03 | State age for a login or a write | 5 s | S3: unknown or stale state means refuse. If the last decoded panel state is older, the master is asked for a fresh one first. | `kStateFreshMs` = 5000 | adv |
| T-N04 | State age for a session-less read | 120 s | Same rule, looser for reads. The figure is the length of upstream's watchdog period (`D1-3.5.4`). Only the number is borrowed: the rule does not wait for that watchdog, which never expires in PowerLink (erratum E-13). | `kStateStaleMs` = 120000 | adv |
| T-N05 | State poll after a session | first at 500 ms, then every 3 s, until the state is not installer or downloading | The post-session hold (T-M05) ends on a decoded state. Today that state arrives through pyvisonic's own polling. The firmware asks for it. Three ticks is the repeat upstream uses in the same place (`D1-3.4.18`). | `kSettlePollFirstMs` = 500, `kSettlePollMs` = 3000 | adv |
| T-N06 | Keep-alive gap bound | 90 s between keep-alive attempts whatever the film upload is doing | Plan Phase 4: a bounded gap well under the cloud's offline timer of about 4 min. It is a property the test FS-09 asserts. The worker has had a whole-job limit since 17 Dec 2026 (`HttpsRequest::job_timeout_ms`, `core-contracts.md` section 2.9), so the bound can hold by construction once Phase 4 gives every job a limit that fits it (`film-streaming.md` section 8). | `kKeepAliveMaxGapMs` = 90000 | adv |
| T-N07 | Image pacing limit | 20 s | How long the image acknowledgement may be held back while both arena slots are full. It must stay well under the panel's resend interval (T-A03). `film-streaming.md` section 7. Since 20 Dec 2026 (F6) the acknowledgement is never held: the master does not pace, so this limit is not used. | `kFilmPaceMaxMs` = 20000 | yes |
| T-N08 | Capture fetch lifetime | 30 s after the file's event, or until the slot is needed | How long a finished file stays fetchable by Home Assistant. `film-streaming.md` section 9. The YAML key is `captures.fetch_hold` (`yaml-schema.md` section 3.7). | `kCaptureFetchHoldMs` = 30000 | yes |
| T-N09 | Boot state read | 3 status requests, 5 s apart | Reading the panel state before any login. `boot-recovery.md` step B4. The 5 s is the probe wait `D1-3.6.5`. | `kBootStatePolls` = 3 | adv |
| T-N10 | Limited-mode retry | every 60 s while the state is not safe, then at once when it reads disarmed and idle | When the start-up download is put off under S3, or for want of tokens. `boot-recovery.md` section 3. It does not apply after a fault: T-N22 and T-N23. | `kStartupRetryMs` = 60000 | yes |
| T-N11 | Failed login limit per start | 3 | D1 4.2: upstream has no limit. Then Standard mode and the fault `denied`. Inside the limit of T-N21. | `kStartLoginFailLimit` = 3 | adv |
| T-N12 | Enrol attempt limit | 10 | `D1-3.4.22`: the upstream limit is dead code. Then Standard Plus. | `kEnrolMaxAttempts` = 10 | adv |
| T-N13 | Exit-download repeat limit | 5 repeats | D1 4.5: upstream repeats EXIT without limit. Then Reset. | `kExitDownloadMaxRepeats` = 5 | adv |
| T-N14 | Late-grace table | 2 entries | Bound for T-A01. | `kLateGraceCap` = 2 | no |
| T-N15 | Cloud session hard limit | 30 s | A cloud download cycle that keeps talking. Bound for session mode when the cloud holds it. | `kCloudSessionMaxHoldMs` = 30000 | adv |
| T-N16 | Park wait | 2 s | Shutdown and OTA hook: time allowed for the EXIT to leave before the update starts. | `kParkWaitMs` = 2000 | no |
| T-N17 | Keep-alive interval during a capture | at least 30 s | While film files are being posted the worker should not spend every tenth second on a keep-alive handshake. Still far under the offline timer. `film-streaming.md` section 8. | `kKeepAliveCaptureMs` = 30000 | adv |
| T-N18 | Master restart delay | 90 s | The same value as `D1-3.6.4`, named here because the YAML refers to it. Each restart spends logins. With the 7 s that pass before it, the panel hears nothing for 97 s, against an alive rule believed to be 100 s (`parity.md` F6). Copy or shorten is ruling R-37. Provisional: copy. | `kMasterRestartDelayMs` = 90000 | yes |
| T-N19 | Pre-emption wait | 500 ms | How long a Home Assistant command waits for the panel's ACK of the request in the slot before it is written anyway. The same length as T-A13. `line-scheduler.md` section 5.3. | `kPreemptAckWaitMs` = 500 | adv |
| T-N20 | Enrol retry period | 60 ticks, for every retry | Upstream picks 3 or 60 ticks from a flag that an unrelated acknowledgement can set (`reachability-crosscheck.md` section 11, E-02). The firmware does not copy the flag. It uses one number. 60 is what every oracle trace shows, and it puts the download code on the wire once a minute and not every 3 s. With the limit of T-N12 (10 attempts) the firmware waits about 10 minutes for the panel's first keep-alive before it settles for Standard Plus. Provisional: `open-rulings.md` R-40. | `kEnrolRetryTicks` = 60 | adv |
| T-N21 | Logins per start | 4, whatever went wrong | One login per stay in download mode, and every login is its own S3 decision (`boot-recovery.md` section 2a). Upstream allows 10 per start, 4 s apart (`D1-3.4.6`, MO-24). The firmware waits the session gap between tries, so 10 would take two minutes and leave ten installer events in the panel log. A start begins with 2 tokens (T-N02) and counts its failed logins across a wait for more, so 4 is the limit of failed logins with no completed download between them. | `kStartLoginMax` = 4 | adv |
| T-N22 | First retry after a failed start | 1 h | After `download_failed` the next automatic start. Without it a failing start retried at once and emptied the bucket (`boot-recovery.md` section 6). | `kStartFailedRetryMs` = 3600000 | adv |
| T-N23 | Retry after a fault | 24 h | Every automatic start after `denied`, and the second and later ones after `download_failed`. The 24 h for `denied` was in `boot-recovery.md` section 6 before, with no name. | `kStartFaultRetryMs` = 86400000 | adv |
| T-N24 | Master download hard limit | 90 s for one stay in the mode | The same value as `D1-3.4.8`, named here because it is the mode's watchdog and the bound on how long a Home Assistant command is refused with `busy` (`line-scheduler.md` section 6.3). A clean download takes 8 to 10 s. | `kMasterDownloadMaxHoldMs` = 90000 | no |
| T-N25 | Acknowledgement ring | 32 entries | The first poll of Standard mode is answered by 20 frames inside 0.3 s, and 18 acknowledgements are owed at once (MO-44). It was 8 (`line-scheduler.md` section 4.3). | `kAckRingCap` = 32 | no |

### 5b. Values owned by the Home Assistant surface

`ha-surface.md` section 12 and `yaml-schema.md` section 5 ask for these rows. The values and the
YAML keys are theirs. They are listed here so that every timing value has one home. None of them
is written to the panel line.

| Id | Name | Value | Why it exists | C++ constant | YAML |
|---|---|---|---|---|---|
| T-H01 | Boot hold | 20 s | How long setup waits for the first decoded status when the stored zone table is valid (`ha-surface.md` section 6). `boot-recovery.md` step B4 must fit inside it. | `kBootHoldMs` = 20000 | yes, as `boot.hold` |
| T-H02 | Boot hold for the zone list | 90 s | The longest that setup waits for the zone list when the stored table is not valid. The zone list comes from the start-up download, which S3 can put off (`boot-recovery.md` section 3). When the boot decides not to log in, the wait ends at that decision, about 14 s, because the list cannot be read now (`boot-recovery.md` section 2b). | `kBootHoldZoneListMs` = 90000 | yes, as `boot.hold_zone_list` |
| T-H03 | The master's verdict that the panel is silent | 240 s outside PowerLink. About 211 s in PowerLink, provisional under R-37 | This is when the master itself gives the panel up, the cloud link is paused and the keep-alive to the cloud stops. Outside PowerLink it is the silence rule `D1-3.6.3`: 240 s after the last byte. In PowerLink that rule never fires (erratum E-14): the verdict comes when the probe after PowerLink lost has failed, which is 101 ticks after the last keep-alive or B0 frame, the 90 s restart delay and four probe tries of 5 s (`boot-recovery.md` row R9). Until 17 Dec 2026 this was also when the "Panel link" sensor went off. The sensor now follows T-H08. | none of its own | no |
| T-H04 | Trigger hold | 120 s | How long a trigger-shaped zone stays on (`yaml-schema.md` section 3.3). | `kZoneTriggerHoldMs` = 120000 | yes, as `zones.trigger_hold` |
| T-H05 | Inline wait of an action | 20 s | How long an action waits for its result before it answers "started". Must stay under the 30 s limit of the API (spike B2). T-M01 and T-M02 are the job deadlines behind it. | `kActionInlineWaitMs` = 20000 | yes, as `actions.inline_wait` |
| T-H06 | Serve pin | 5 s | How long a capture file that is being sent to a client is pinned (`film-streaming.md` sections 4 and 9, `ha-surface.md` section 9.3). | `kCaptureServePinMs` = 5000 | adv |
| T-H07 | Job result keep time | 1 min, and until 4 newer jobs have replaced it | How long `job_status` can still answer for a finished job (`ha-surface.md` section 7.5). The job table has 4 entries. fixh: was 10 min; the config-ha review (F6) measured four quick failures holding the table for 599 s. | `kJobResultKeepMs` = 60000, `kJobTableCap` = 4 | no |
| T-H08 | Quiet panel | 60 s with no valid frame | When the "Panel link" sensor goes off. A detector for what Home Assistant is shown, and for nothing else: it restarts nothing, pauses nothing and refuses nothing (`line-scheduler.md` section 7.4). In every running mode the master asks for something at least every 15 to 20 s, so 60 s is three unanswered requests. The clock stops in flood silence, in the restart wait and while parked. New, no oracle. Provisional: ruling R-48, open for a decision, who asked for a phone alert 2 minutes after the link is lost. Without it the sensor follows T-H03. | `kPanelQuietMs` = 60000 | yes, as `timing.panel_quiet` |
| T-H09 | Time to send a capture request | 2 s | How long a client of the capture endpoint has to send its request line and its token header. A client that connects and says nothing is dropped then, so it cannot hold the one connection the endpoint serves (`ha-surface.md` section 9.1). | `kCaptureRequestReadMs` = 2000 | no |
| T-H10 | Capture end slack | 3 s | How long past its serve pin (T-H06), or past T-H09 for a request never read, a capture request whose end never came back still counts as in hand. The next client then takes it over (`ha-surface.md` section 9). On the ESP32 the end is handed from the server's task to the loop and that hand-over can time out (1 s); a chunk may outlast the pin by its own 1 s send wait. fixh, config-ha review F5. | `kCaptureEndSlackMs` = 3000 | no |

The time limits of a job itself are not surface values. They are T-M01 (`kConfigOpDeadlineMs`,
60 s) for one read or one change and T-M02 (`kConfigLongDeadlineMs`, 300 s) for a refresh, an
enrol or a remove. A job that reaches its limit is cancelled and ends with the error `timeout`.

### 5c. Bounds for an override

The generated table that the core and the YAML codegen share needs a lower and an upper bound for
every row marked "yes" or "adv". The rule: an override may be from half the default to four times
the default. These rows have their own bounds, because the rule would let them break something:

| Row | Bounds | Reason |
|---|---|---|
| T-A03 `kCaptureIdleMs` | 41 s to 120 s | Must stay above the panel's resend interval and above the 40 s image stall (X-8). |
| T-A05 `kImageAckStep2FallbackMs` | 150 ms to 5 s | Not below one minimum gap. |
| T-A11 `kCloudReplyTimeoutMs` | 500 ms to 10 s, and not above T-A12 | Today's schema minimum is 0.5 s (cu:161). |
| T-A12 `kCloudSlotHardMs` | T-A11 to 30 s | The live value is the ceiling. |
| T-A20 `kCloudMaxDeferMs` | 5 s to 10 s | Above the cloud's resend interval a stale request would be written. |
| T-A22 `kDownloadCacheTtlMs` | 0 (off) to 24 h | |
| T-E03 `kSessionGapMs` | 10 s to 60 s | Never below the proven value. |
| T-E04 `kSessionCommandDelayMs` | 150 ms to 1 s | Not below one minimum gap. |
| T-M03 `kInstallerSettleMaxMs` | 10 s to 120 s | |
| T-M05 `kPostSessionHoldMs` | 5 s to 10 s | S5: an arm waits at most 10 s. |
| T-N01 `kLoginBudgetCap` | 4 to 60, and never below `kStartLoginMax` | A full bucket must hold one whole start. |
| T-N21 `kStartLoginMax` | 1 to 10 | 10 is upstream's figure. |
| T-N22 `kStartFailedRetryMs`, T-N23 `kStartFaultRetryMs` | 10 min to 7 days, and T-N22 not above T-N23 | Below 10 min a failing start drains the bucket again. |
| T-H08 `kPanelQuietMs` | 45 s to 240 s | Not below three of the master's own requests. 240 s is the master's own verdict. |
| T-N03 `kStateFreshMs` | 1 s to 10 s | |
| T-N07 `kFilmPaceMaxMs` | 0 (never pace) to 30 s | Under the panel's resend interval. |
| T-N08 `kCaptureFetchHoldMs` | 5 s to 10 min | As `yaml-schema.md` section 3.7. |
| T-N18 `kMasterRestartDelayMs` | 30 s to 1000 s | Upstream allows 5 to 1000 s (D1-3.6.4). The lower bound is raised because each restart costs logins. |
| T-S10, T-S11 backoff | 1 s to 60 s, and the initial value to 1 h | |
| T-K01, T-K02 keep-alive clamp | not overridable | Kept under the offline timer by construction. |

## 6. pyvisonic rules that interact with these rows

Only the D1 rows that touch one of the rows here are listed. D1's own ruling stands for each. All 102
rows are in D1 section 3.

| D1 id | Rule (D1 wording) | Value | Interacts with | What the interaction is |
|---|---|---|---|---|
| D1-3.1.1 | Minimum gap between sends, PowerMaster | 150 ms | T-A17, T-A19, T-E04, T-E09 | The one pacing rule for every owner's frames. Conflict X-1. |
| D1-3.1.2 | Minimum gap, panel type unknown | 190 ms | boot | Applies before the type is known. With the type from the build it applies only until the first decoded frame. |
| D1-3.1.3 | PowerMaster ACK skips the gap | ACK at queue head | ACK policy | Part of the spaced ACK policy (`line-scheduler.md` section 3). |
| D1-3.1.4 | ACK to ACK spacing | 0.15 s | ACK policy, T-A06 | Same. With the prompt policy it is 0. |
| D1-3.1.5 | ACK requeue poll while spacing | 10 ms | ACK policy | D1 changes it into a timer. A command may still overtake a waiting ACK. |
| D1-3.1.7 | Reply gating | VITAL, IMMEDIATE, ACK only while a reply is awaited | in-flight slot | Becomes "one request in flight". A Home Assistant command pre-empts. |
| D1-3.1.8 | Reply timeout | 5 s | T-A11, T-E06, T-E07, T-E11 | Conflict X-3. |
| D1-3.1.9 | Reply timeout action | RESTORE or STATUS | in-flight slot | Applies to master-owned slots only. A cloud or config timeout must not make the master send RESTORE. |
| D1-3.1.11 | Post-send delay EXIT, STOP | 1.5 s each | T-E03, session release | Applies to the master's own EXIT and STOP. The 0F that closes a config or cloud session has no delay in the Python (eng:477-480). See `open-rulings.md` R-07. |
| D1-3.1.12 to 15 | Post-send delay INIT, ENROL, PANEL_DETAILS, PM_SETBAUD | 3.0, 2.5, 0.5, 2.5 s | every owner | Line silence states: nothing is written, ACKs included. |
| D1-3.1.17 | Post-send delays block every send | ACKs wait too | ACK policy, T-A06 | A panel frame that arrives during a delay is acknowledged up to 3 s late. An image acknowledgement can be late by the same amount. |
| D1-3.1.18 | STARTING mode priority lift | to ACK priority | queue classes | Kept as a class of its own (`line-scheduler.md` section 4). Upstream lifts four frames: EXIT, STOP, INIT and PANEL_DETAILS. The login DOWNLOAD_DL is not one of them. |
| D1-3.1.19 | Queue order inside one priority | creation time | queue | D1 changes it to a sequence number. The same number orders every owner. |
| D1-3.1.21 | Queue pressure warning | depth 100, age 30 s | T-A16 | D1 changes it to a fixed queue. The cloud share is T-A16. |
| D1-3.1.23 | Keep-alive reset on every send | any frame | session mode | A frame of any owner resets the master's keep-alive count, so no keep-alive falls due inside a session. This is what makes S4 hold without a special case. |
| D1-3.2.1 | ACK type | `02 43` or `02` | ACK policy | One ACK per frame, in this form. Conflict X-7. |
| D1-3.2.2 | Which frames are ACKed | per-type flag | arb:50, tr:29 | The two "not acknowledged" sets are copies of this flag. The receive table replaces both. |
| D1-3.2.8 | Partial frame reset | 2 s | T-A18, T-P01, T-B03 | Conflict X-4. |
| D1-3.2.10 | Bytes before the first send | ignored | boot | The boot sequence listens before it sends. See `boot-recovery.md` step B3. |
| D1-3.3.1 | Tick | 1.0 s | T-N05 | Tick-counted rules stay in ticks. |
| D1-3.4.3 | Panel details wait | 7 s | T-E06 | Master login reply wait. The config engine's is 2 s. Each owner keeps its own. |
| D1-3.4.5 | Hold after "download retry" | 10 passes | T-E03 | D1 honours the delay the frame carries. The session gap also applies. |
| D1-3.4.6 | Download logins | 10 per start | T-N01, T-N11, T-N21 | Not kept. The firmware makes at most `kStartLoginMax` (4) logins per start, one per stay in the mode, each after its own S3 decision. Each one spends a login token. |
| D1-3.4.7 to 10 | Download timers | 90 s, 90 s, 60 s, 3 s | master download mode, T-N24 | The limits inside one stay in the mode. The 3 s stall rule ends the stay: the firmware leaves the mode where upstream logs in again. The 90 s is also the mode's watchdog. |
| D1-3.4.16 | Kick out of download during B0 fetch | every 5 ticks | session mode | Must not fire while another owner holds session mode. |
| D1-3.4.18 | Exit download repeat | every 3 ticks | T-N05, T-N13 | Model for the settle poll. Gets a limit. |
| D1-3.4.20 to 23 | Enrol waits and attempts | 3 ticks, 60 ticks, 10 | T-N12, T-N20 | ENROL is not a login but carries the download code. The 3 tick wait is not what the oracle shows after a download: erratum E-02. The firmware uses T-N20. |
| D1-3.5.1 | Keep-alive period | 15 ticks | session mode | See D1-3.1.23. |
| D1-3.5.3 | Powerlink loss | more than 100 ticks | T-N01, T-B01, T-H03 | The default outcome is a full restart, which spends logins. In PowerLink this is also the rule that finds a silent panel: it always ends before the watchdog and before the silence rule (errata E-13 and E-14). |
| D1-3.5.4, D1-3.5.5 | Watchdog and its budget | 120 ticks, 10 in 86400 | T-N04 | The watchdog (D1-3.5.4) is kept for the modes where it can expire: Standard, limited mode and Standard Plus. One expiry drops the queue and asks for the state, and costs no login. In PowerLink it never expires, because D1-3.5.3 ends 20 ticks sooner (erratum E-13). The budget (D1-3.5.5) is dropped: the eleventh expiry restarts the master only in PowerLink, so no mode reaches it, and nothing is charged to the login budget for it (`boot-recovery.md` row R18). |
| D1-3.5.6 | Wrong mode or DOWNLOADING grace | 5 ticks, then 10 | T-M03, T-M05, session mode | This is the kick that today throws the config session out after about 5 s (D1 4.10). Suppressed while a mode is held and during the settle time. Kept for sessions nobody owns. |
| D1-3.5.8 | Periodic poll | every 45 ticks | T-N03, T-N04 | The normal source of fresh state. |
| D1-3.5.11 | B0 flush gap | 10 s | T-N05 | The settle poll is an URGENT state request, which upstream exempts from the gap (D1 section 1.7). |
| D1-3.5.14 | Panel state freshness | 1.0 s | T-N03 | A different meaning of "fresh": upstream coalesces reads. Both stay. |
| D1-3.5.15 | B0 hold during an image | 15 s after the last image frame | T-A03, image stream mode | Upstream's scope is kept for the master: the periodic poll and the deferred state read are held, and the reads the panel asks for and the state request after a command are sent (seq:1510-1526, b0c:844-861). The cloud's B0 requests and the config engine's are held as well: that part is this port's (R-21). Until 17 Dec 2026 this row said "Extended to every owner's B0 requests", which also held the master's urgent reads. |
| D1-3.5.16 | Image abandon | 40 s of silence | T-A03 | Conflict X-8. |
| D1-3.6.3 | Silence | 240 s | T-B01, T-H03 | Conflict X-6. It can fire outside PowerLink only (erratum E-14). |
| D1-3.6.4 | Restart delay | 90 s | T-N01, T-N18 | G0 default: copy it. Each restart spends logins. |
| D1-3.6.5, D1-3.6.6 | Probe wait and passes | 5.0 s, 2 passes | T-N09 | The boot state read reuses the probe. On a serial link a silent panel or a wrong baud is found here, not by the 30 pass rule D1-3.6.1 (erratum E-03). |
| D1-3.6.8 | Wait for a refusal after the baud command | 0.6 s | line silence | Inside the 2.5 s post-send delay of the baud command. Measured from the write of the command the oracle re-rates its port 650 ms later, because upstream polls every 0.1 s (erratum E-08). `parity.md` T17 gives the window. |
| D1-3.6.12 to 16 | Flood detect, silence, settled, reset | 30 frames in each of three 10 s windows, 120 to 180 s, 15 frames in 15 s, 600 s | every owner | Flood silence blocks every owner, ACKs included. Detection counts A5 frames and B0 subtypes 0x24 and 0x39 (rec:37-66), in PowerLink mode only (proto:394-399). It ends at 120 s with a restart at once, or at 180 s with a restart after `D1-3.6.4` (cmc:659-685). The silence is longer than the 100 s alive rule the mock panel models (`parity.md` F4). Copy or shorten, and whether a command may end it, is ruling R-36. Provisional: copy. |

## 7. Conflicts between this port's constants and pyvisonic's

Each conflict has one ruling. The loser is not built.

**X-1. Quiet-line gate against the minimum gap.** This port's gate waits for 0.3 s with no receive byte
(T-A17, T-E09) and 1.0 s after any frame that the other master will acknowledge (T-A19). pyvisonic
waits 150 ms after its own last send and does not look at the receive side at all (desp:302,
desp:313-317). Ruling: the 1.0 s rule is dropped, because it stands in for an ACK the bridge could
not see. The 150 ms rule applies to every frame of every owner. The 0.3 s rule is kept as an extra
admit condition for cloud and config requests only, because both were proven live with it. Master
frames follow pyvisonic alone, so that the oracle comparison holds. No owner starts a frame while
another frame is partly received. Hardware evidence may show the 0.3 s is not needed.

**X-2. Image acknowledgement.** Ours: F4-07 0.1 s after the last data frame, then F4-10 when the
panel acknowledges the F4-07 or after 1.5 s (arb:821-847). pyvisonic queues both at once at NORMAL
priority with no reply expected (mh:982-994, mh:1162-1163, proto:803-817), so they leave one
minimum gap apart, held back by reply gating and by any post-send delay. The comment at arb:831
and the docstring at tests/pl31/test_arbiter.py:367-369 say pyvisonic waits for the panel's ACK.
The pinned 4.1.6 source does not: the two sources disagree, and the source wins. Ruling: G0 default,
the two-step form, at ACK-level priority. The pyvisonic form is a configuration of the same
component (`image_ack: paired`), needed for oracle runs. Neither form is proven to stop the panel
resending (note: SPEC.md 13r).

**X-3. Reply timeout.** pyvisonic: 5 s since the last send (D1-3.1.8). Ours: 2 s for a cloud
request by default and 10 s live (T-A11), 2 s for a session login and command (T-E06, T-E07), 3 s
for a B0 request (T-E11). Ruling: each owner keeps its own timeout on its own slot. The master
keeps 5 s and its RESTORE action. The cloud starts at 2 s, not at the live 10 s, because a
cloud-owned slot now blocks the master's polls while it waits. A longer value is a YAML choice.
A second reason came from the mock cloud (`mock-cloud.md` section 14, item 3): with the live
10 s window three timers meet at 10 s (the reply window, the drop of a queued request T-A20 and
the cloud's own resend), so a request can be dropped at the moment it is resent. With 2 s only
T-A20 and the resend coincide. This departs from what runs live. It was settled by default on
17 Dec 2026 (R-18).

**X-4. Partial frame age.** `transport.py` drops a partial frame after 1.0 s (T-P01). The uplink
reassembler and pyvisonic use 2 s (T-B03, D1-3.2.8). Ruling: one reader, 2 s. It is the value
with an oracle.

**X-5. Command after a login reply.** The config engine waits 0.2 s after the 3C before its
command (T-E04). pyvisonic waits 0.5 s after PANEL_DETAILS and 150 ms after any send (D1 section
3.1, note under the table). Ruling: keep both, each for its own owner. The firmware also makes
sure the engine's command leaves at least one minimum gap after the ACK of the 3C. The 0.2 s was
found while two masters acknowledged the same 3C, so it is on the unverified list.

**X-6. Dead-link detection.** Ours: 120 s with no UART byte (T-B01). pyvisonic: 240 s (D1-3.6.3).
Ruling: one detector, pyvisonic's. The cloud role pauses when the master reports the panel
unreachable. Which rule of pyvisonic's that is depends on the mode (erratum E-14). Outside
PowerLink it is the 240 s rule, so the cloud learns of a silent panel 120 s later than today.
In PowerLink the 240 s rule never fires: PowerLink is declared lost 101 ticks after the last
keep-alive or B0 frame, the master waits its restart delay and the probe then fails. That is
about 211 s (T-H03), so the cloud learns about 90 s later than today. The figure moves with
ruling R-37, which may shorten the 90 s delay. For the master and the cloud role no detector
of its own is added. For what Home Assistant is shown, one is, since the Phase 1 review: the
quiet-panel detector T-H08 turns the "Panel link" sensor off after 60 s without a valid frame
and changes nothing else. The user asked for a phone alert 2 minutes after the link is lost,
and the master's own verdict comes after 3.5 to 4 minutes. Provisional: ruling R-48.

**X-7. ACK form and count.** `transport.py` acknowledges every frame with the plain `02` once it
has sent (tr:41-44, tr:203-213), while pyvisonic acknowledges the same frame with `02 43` or `02`
by type and mode (D1-3.2.1). Today the panel gets two ACKs. Ruling: one ACK, in pyvisonic's form.
Inside a session the frames are below 0x40, so the form is the plain one in both.

**X-8. Image stall against capture idle.** pyvisonic abandons an image after 40 s of silence
(D1-3.5.16). This port's capture window closes 45 s after the last F4 frame (T-A03). Ruling: keep both,
for different things. 40 s frees the in-flight image. 45 s ends the capture. The panel's resend
arrives after about 37 to 40 s, so a resent header can arrive just as the image is abandoned.
That is harmless: a new header replaces a partial image (D2 section 7.3, T25).

**X-9. Session gap against the master's own sequence.** This port's rule: no login within 10 s of a
session end (T-E03). pyvisonic sends EXIT, STOP and its login about 3 s apart at every start
(D1 section 1.1) and logs in twice in one start (D1 section 5.3). Ruling: the gap is line-global,
and since the Phase 1 review it applies between the master's own logins too. A stay in the
master's download mode holds one login. After a failed login the master leaves the mode, and
its next login is 10 s or more after that EXIT, where upstream logs in again after 4 s with
its decoder off (MO-24). The first login of a boot also waits the gap (R-29). After the mode
ends, the gap and the settle time apply to everyone.

## 8. Counts

Rows in sections 1 to 4 (the Python integration) by ruling, and section 5 (new):

| Ruling | Rows |
|---|---|
| KEEP | 54 |
| TRANSFORM | 21 |
| DROP | 18 |
| New (section 5) | 25 |
| Owned by the Home Assistant surface (section 5b) | 9 |

The counts are checked by `grep` over this file. A row that keeps one value and transforms another
(T-M05) is counted once, under the first word of its ruling cell.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No value of a row in sections 1 to 4 was changed.

| Row | Before | Now | Why |
|---|---|---|---|
| T-A11, T-A12 | 2 s and 10 s, noted in the row and in X-3 only | the same values, with a notice at the top of this file that they differ from the live 10 s and 30 s, and marked provisional | the Home Assistant surface package asked for the flag. The plan's default is parity with what runs live |
| T-A22 | "KEEP at the live value" | the lifetime is kept, the mechanism is redesigned in Phase 4 | the mock cloud showed that the deployed cache never answers a read that follows a probe (`mock-cloud.md` section 14, item 1) |
| T-K06, T-F02, T-N06 | "the HTTPS job limit", and the 90 s bound "holds by construction" in `film-streaming.md` | the limit is when the core gives up. The worker is bounded per call. The 90 s is asserted by a test | `HttpsJobs` has a per-call I/O timeout only (`core-contracts.md` section 2) |
| T-N20 | not there. The enrol retry was "3 ticks, then 60" by reference to D1 | 60 ticks, one number, `kEnrolRetryTicks` | erratum E-02: the 3 tick wait depends on a flag set by an unrelated frame |
| T-H04, T-H05 | C++ constant "surface constant" | `kZoneTriggerHoldMs`, `kActionInlineWaitMs` | every YAML timing key is derived from a C++ name (section 0), so each row needs one |
| T-H07 | not there | job result keep time and the size of the job table | the surface asked for rows for its job values. The job time limits were already T-M01 and T-M02 |
| Section 6, D1-3.6.5 and D1-3.6.8 | no note | notes for errata E-03 and E-08 | `reachability-crosscheck.md` section 11 |
| T-N18, D1-3.6.12 to 16 | no note | each names the strict rule of the mock panel that the copied value breaks, and its ruling (R-37, R-36) | `parity.md` section 6, F6 and F4 |

### After the design answers, 17 Dec 2026

No value changed.

| Row | Before | Now | Why |
|---|---|---|---|
| T-A11, T-A12 | "provisional: ruling R-18" | settled by default at 2 s and 10 s | no answer was given and the recommendation stands |
| T-N18, D1-3.6.12 to 16 | provisional under R-37 and R-36 | still provisional: both rulings stay open | they rest on the panel's alive rule, which only the bench can show |
| T-N01, T-N02 (login budget), T-N08 (fetch hold) | proposals under R-04 and R-13 | settled by default | the same |

### After the closure packages, 17 Dec 2026

No constant changed. The mocks package recorded the watchdog and the silence rule and found
that neither can fire in PowerLink (errata E-13 and E-14 in `reachability-crosscheck.md`).

| Row | Before | Now | Why |
|---|---|---|---|
| T-B01 | "The detector is `D1-3.6.3` (240 s)" | by mode: PowerLink lost and its probe in PowerLink, the 240 s rule elsewhere | erratum E-14 |
| T-H03 | value "240 s". "It is the master's silence rule `D1-3.6.3`" | 240 s outside PowerLink, about 211 s in PowerLink, counted from the last keep-alive or B0 frame. Provisional under R-37 | erratum E-14. The 211 s is 101 ticks, the 90 s restart delay and four probe tries of 5 s |
| T-N04 | "120 s is the master's watchdog period" | the number is borrowed from it and does not depend on it | erratum E-13 |
| T-N06 | "It does not hold by construction until the worker has a whole-job limit" | the worker has one. Phase 4 must set it for each job | the firmware closure package added `HttpsRequest::job_timeout_ms` |
| Section 6, D1-3.5.3 | interacts with T-N01 | also T-B01 and T-H03: in PowerLink it is what finds a silent panel | errata E-13 and E-14 |
| Section 6, D1-3.5.4 and D1-3.5.5 | interacts with T-N01 and T-N04. "The eleventh expiry costs a download" | the watchdog is kept outside PowerLink. The budget of ten in 24 h is dropped, and nothing is charged to the login budget | erratum E-13: the escalation needs an expiry in PowerLink, and there is none |
| Section 6, D1-3.6.3 | "Conflict X-6" | also that it fires outside PowerLink only | erratum E-14 |
| T-K06, T-F02 | "The worker itself is bounded per transport call, not per job". "A file that was given up stays pinned until the transport returns" | the request carries the same figure as `job_timeout_ms`, and the worker ends the job there | `HttpsRequest::job_timeout_ms` exists since the firmware closure package |
| X-6 | "one detector, pyvisonic's ... up to 120 s later than today" | one detector, pyvisonic's, and which rule it is depends on the mode. About 90 s later than today in PowerLink, 120 s later elsewhere | erratum E-14 |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (`docs/reviews/phase1/`). No C++ name was changed. Seven rows are
new: T-N21 to T-N25, T-H08 and T-H09.

| Row | Before | Now | Why |
|---|---|---|---|
| T-A04 | "KEEP as the hard limit of image stream mode, from mode entry" | TRANSFORM: the value is kept, the start moves from the request to the first header | design review, finding 18. `arbiter.py:508` |
| T-N21 to T-N24 | not there. "Upstream's limit of 10 per start stays". The 24 h retry had no name | 4 logins per start, 1 h and 24 h retries, 90 s for one stay in the mode | design review, blocker 1 and finding 4 |
| T-N25 | not there. The ring was 8, with no name | 32, `kAckRingCap` | design review, finding 5 |
| T-H03 | "Panel link timeout": when the sensor goes off | the master's own verdict. The sensor follows T-H08 | design review, finding 11 |
| T-H08 | not there | the quiet-panel detector, 60 s | the same. Provisional under R-48 |
| T-H09 | not there | 2 s to send a capture request | security review, minor m2 |
| T-N01, T-N02, T-N10, T-N11 | as before | each names its tie to `kStartLoginMax` or to the faults | design review, finding 4 |
| Section 5c | `kLoginBudgetCap` 4 to 60 | also never below `kStartLoginMax`. Bounds for the new rows | the same |
| D1-3.1.18 | "to ACK priority" | names the four frames that are lifted | design review, finding 20 |
| D1-3.4.6, D1-3.4.7 to 10 | 10 logins per start, "No extra watchdog is added" | 4. The 90 s is the mode's watchdog | design review, blocker 1 |
| D1-3.5.15 | "Extended to every owner's B0 requests" | upstream's scope for the master, this port's for the cloud and config | design review, finding 7 |
| D1-3.6.12 to 16 | no word on the mode or on the two ends | PowerLink only, and both ends | design review, finding 6 |
| X-6 | "No detector of its own is added" | one, for the sensor only | design review, finding 11 |
| X-9 | "Inside the master's own start-up download the upstream sequence is kept as it is" | one login per stay, and the gap between the master's own tries | design review, blocker 1 |
| Section 8 | 55 kept, 20 transformed, 20 new, 7 surface rows | 54, 21, 25 and 9 | the rows above |

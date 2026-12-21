# Triage of `arbiter.py` and `manager.py`, mechanism by mechanism

Status: design, written before any protocol code. Owner: WP4a.

The first plan marked most of the arbitration between the three masters as droppable. The review
found that much of it encodes how the panel behaves. This file rules on every function, timer,
flag, cache and constant of the two files, with the tests that pin each one. It ends with line
counts per class, so the droppable share is a measured number. Sections 4 to 9 do the same, more
briefly, for `session.py`, `keepalive.py`, `film.py`, `transport.py`, `esp.py` and the session
handling of `engine.py`.

## 0. How to read the tables

File keys are those of `timing-contract.md` section 0. `arb` is `direct/pl31/arbiter.py` (900
lines) and `mgr` is `panel_config/manager.py` (1,628 lines), both under
the reference Python tree (`custom_components/visonic/` of chrisns/visonic, branch pr/visonic-all at commit 0990cb0: davesmeghead/visonic plus my cloud uplink and panel configuration code, proposed upstream in its pull requests 302 and 303, the "oracle tree") at tag `esphome-port-oracle-1`.

The rows of tables 1 and 2 are contiguous and cover every line of the file. A row runs from its
first line to the line before the next row, so blank lines and comments belong to the row above
them. A script checks that the rows cover lines 1 to 900 and 1 to 1,628 exactly, that every
function, upper-case constant and instance field of the two files is named in this document, and
that every test of the eight test files has a fate in section 10.

**Class.** One question decides it: can the problem this mechanism solves occur when one process
owns the UART?

| Class | Meaning | Ruling that goes with it |
|---|---|---|
| a | Dual-master workaround. The problem is not knowing what another master sent or when, or locking against it, or undoing its side effects. It cannot occur with one in-process master. | DROP. Where a need survives (mutual exclusion, "Home Assistant first"), the last-but-one column says which ordinary rule of the scheduler now meets it. |
| b | Panel-inherent. The mechanism carries a fact about the panel: a time, an order, a state in which it drops or refuses things. | KEEP, or SUCCESSOR when the fact moves into a named firmware mechanism. |
| c | Cloud-inherent. The mechanism exists because of the cloud link: its protocol, its habits, and the gates on what it may do. | KEEP or SUCCESSOR. |
| d | Host glue: Home Assistant, asyncio or TCP. | SUCCESSOR when the firmware needs the function in another form, DROP when it does not. |
| n | Neutral: module docstring and imports. Not counted in the shares. | n/a |

Some rows mix classes. The class cell then says "c, with 6 lines a": the row's own class, and how
many of its lines were counted under another class. The counts in section 3 are per line.

**Pinned by (fate).** Test ids are defined in section 10: `arb-17` is the 17th test function of
`tests/pl31/test_arbiter.py`. The word in brackets is what happens to the test: a scenario id
(`LS-` in `line-scheduler.md`, `CL-` cloud role, `FS-` in `film-streaming.md`, `CE` config engine,
`BR-` in `boot-recovery.md`), a gate id (`G-` in `safety-gates.md`), "vector", or "dropped".
Vector families are named as the exporter names them (`vector-format.md` section 4).

## 1. `arbiter.py`

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor, or where the need is met | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| AR-00 | arb:1-38 | module docstring, imports, `log` | States the design: allowlist, queue, quiet-line gate, one write at a time, ACK only after the write. | n | n/a |   | none |
| AR-01 | arb:39-40 | `DEFAULT_NEVER_FORWARD` | Frame classes that never go to the cloud: panel ACK, AB, download classes, C0, E0, E1, F1, F4. | c | KEEP | Second barrier behind owner matching. Live it is narrowed by the download classes when cloud downloads are on (cu:444). | upl-01 (LS-01), arb-24 (LS-17) |
| AR-02 | arb:41-42 | `DEFAULT_UNSOLICITED` | Classes forwarded with no request. Empty: the cloud answers a raw A7 with DUH. | c | KEEP | Build-time table, empty. | arb-10 (CL-11), arb-11 (CL-11), upl-07 (LS-07), upl-08 (CL-11) |
| AR-03 | arb:43 | `DOWNLOAD_TYPES` | The download frame classes 25, 33, 3C, 3F. | b | KEEP | The set the scheduler delivers only to the holder of session mode. | arb-32 (dropped), arb-62 (LS-28), arb-69 (LS-07) |
| AR-04 | arb:44 | `EXIT_DOWNLOAD` | Class 0F, end of a download session. | b | KEEP |   | arb-32 (dropped), arb-56 (LS-15) |
| AR-05 | arb:45-46 | `HOLD_GRACE` | For 3 s after a hold the other master's late download frames still count as its own. | b | SUCCESSOR | Late-reply grace of the in-flight slot (`kLateReplyGraceMs`, T-A01). | arb-69 (LS-07), arb-70 (dropped) |
| AR-06 | arb:47 | `EEPROM_WRITE` | Class 3D. Never allowed from the cloud. Listed so that a write always expires the download cache. | c | KEEP |   | arb-01 (G-C01), arb-35 (G-C04) |
| AR-07 | arb:48 | `DOWNLOAD_BUSY` | Class 25, the panel's "busy, retry" answer to a login. | b | KEEP | Delivered to the session holder. Not forwarded. | arb-47 (dropped) |
| AR-08 | arb:49-50 | `NO_HOST_ACK` | Classes the other master does not acknowledge. Feeds the quiet-after-frame guess. | a | DROP | Need met by the receive table's ACK flag (D1-3.2.2), which the one ACK policy reads. | arb-53 (LS-14), arb-54 (LS-08), arb-62 (LS-28) |
| AR-09 | arb:51-55 | `ACCESS_DENIED`, `B0_ASK_LIST`, `B0_INVALID_COMMAND`, `B0_SETTINGS`, `B0_TABLE` | Frame class and B0 sub-command numbers. | b | KEEP |   | none |
| AR-10 | arb:56-61 | `SENSITIVE_B0_INDEXES` | The 16 setting indexes that hold a code, password or key. | c | KEEP | One table shared with the config engine (eng:85-87). Gate G-C13. | arb-50 (G-C13), eng-74 (unit) |
| AR-11 | arb:62-68 | `IMAGE_FRAME`, `IMAGE_FIRST`, `IMAGE_GAP`, `IMAGE_CAP` | Class F4 and the three image window times. | b | SUCCESSOR | Timers of image stream mode (T-A02 to T-A04). | arb-24 (LS-17), arb-27 (dropped), arb-55 (LS-18), flm-16 (FS-13), flm-18 (FS-05) |
| AR-12 | arb:69-70 | `F4_10_FALLBACK`, `IMAGE_ACK_DELAY` | Image acknowledgement times. | b | KEEP | Image acknowledger (T-A05, T-A06). | arb-24 (LS-17), arb-25 (LS-17), arb-26 (LS-17) |
| AR-13 | arb:71 | `B0_REPLY_TAIL` | Wait 1.5 s for more frames of a B0 reply. | b | KEEP | T-A07. | arb-23 (vector), arb-48 (vector) |
| AR-14 | arb:72 | `DOWNLOAD_CYCLE_IDLE` | A cloud download cycle counts as open for 3 s after its last frame. | c | SUCCESSOR | Idle limit of session mode when the cloud holds it (T-A08). | arb-58 (LS-15), arb-59 (dropped) |
| AR-15 | arb:73-75 | `LOCAL_BUSY_RETRY` | Poll step while Home Assistant's command lock is held. | a | DROP | Need met by priority classes: a Home Assistant command is ahead of every cloud request. | arb-65 (LS-05), arb-67 (LS-04) |
| AR-16 | arb:76-81 | `f4_image_acks` | Builds the F4-07 and F4-10 frames for one image. | b | KEEP | Codec function. Vector family `arb_image_acks`. | arb-24 (LS-17) |
| AR-17 | arb:82-90 | `READ`, `ARM`, `WRITE`, `DOWNLOAD`, `DOWNLOAD_REQUESTS`, `DOWNLOAD_SHORT_MAX`, `DOWNLOAD_SHORT_LEN`, `DOWNLOAD_LONG_LEN`, `NO_REPLY_REQUESTS` | Request kinds, the download request classes and their fixed lengths. | c | KEEP | Allowlist tables. Gates G-C01, G-C02. | arb-01 (G-C01), arb-04 (G-C06), arb-37 (vector) |
| AR-18 | arb:91-94 | `REPLY_TAIL` | Wait 0.5 s for more frames after a reply. | b | KEEP | T-A10. | arb-33 (LS-15), arb-42 (dropped) |
| AR-19 | arb:95-102 | `PanelTransport` | The seam to the TCP bridge: `write` and `on_panel_frame`. | d | SUCCESSOR | The scheduler's submit call with an owner tag and a matcher. | none |
| AR-20 | arb:103-137 | `classify_cloud_payload` | Returns the kind of an allowed cloud payload, or a refusal: class, exact length, checksum, one frame. | c | KEEP | Cloud role admit path. Gates G-C01 to G-C04. Vector family `arb_classify`, and `arb_single` for the one-frame test. | arb-01 (G-C01), arb-03 (G-C05, G-C06), arb-04 (G-C06), arb-05 (G-C04), arb-06 (G-C03), arb-35 (G-C04), arb-36 (vector), arb-37 (vector), arb-38 (vector) |
| AR-21 | arb:138-148 | `is_single_frame` | True when the frame reader reads the payload as exactly that one frame. | c | KEEP | Gate G-C04. It must use the same reader as the UART. | arb-05 (G-C04), arb-35 (G-C04), arb-36 (vector), arb-38 (vector) |
| AR-22 | arb:149-207 | `_b0_data`, `_u16s`, `b0_request_items`, `b0_reply_records` | Reads what a B0 request asks for and what records a B0 reply carries. | c | KEEP | Part of the cloud matcher. Vector families `arb_request_items` and `arb_reply_records`. The match itself is in `arb_is_reply`. | arb-48 (vector), arb-49 (LS-28), arb-50 (G-C13), arb-51 (vector), arb-52 (vector) |
| AR-23 | arb:208-245 | `_b0_reply_matches` | A B0 reply answers a cloud request only for the indexes, tables or sub-commands the request lists. A reply with a sensitive index goes up only if the cloud listed it. | c | KEEP | Cloud matcher, kept as it is. The user answered `open-rulings.md` R-06 with B on 17 Dec 2026: a reply with a sensitive index goes up when the cloud listed it. Gate G-C13 is this rule. | arb-13 (vector), arb-14 (vector), arb-21 (LS-02), arb-23 (vector), arb-48 (vector), arb-49 (LS-28), arb-50 (G-C13), arb-51 (vector), arb-52 (vector) |
| AR-24 | arb:246-266 | `is_reply` | The reply class for each request class. Access denied always counts. A 3F must match address and length. | c | KEEP | Cloud matcher. Vector family `arb_is_reply`, which also carries the B0 match of AR-23. | arb-12 (LS-02), arb-22 (LS-01), arb-39 (vector), arb-43 (LS-15) |
| AR-25 | arb:267-295 | `_Queued`, `_Recent`, `_Txn` | Records: a queued request, a remembered request, the request in flight. | c | KEEP | Queue entry, resend table entry and slot record of the cloud role. | none |
| AR-26 | arb:296-400 | `Uplink` docstring and `__init__` | Options, state and wiring. Takes over the session's ACKs and pauses the cloud if the panel link is down at start. | c, with 18 lines a | SUCCESSOR | Cloud role configuration. Each field is ruled in table 1b. | upl-18 (CL-07), ses-10 (CL-07) |
| AR-27 | arb:401-406 | `_now` | The asyncio loop clock. | d | SUCCESSOR | The core `Clock`. | none |
| AR-28 | arb:407-446 | `_on_cloud_request` | Admit path. Re-acknowledges a resend in flight, ignores a resend that is queued, re-acknowledges a remembered arm, write or download without writing it again, serves from the download cache, refuses without an ACK, bounds the queue. | c | KEEP | Cloud role admit path. Gates G-C05 to G-C11. | arb-01 (G-C01), arb-15 (CL-10), arb-16 (G-C09), arb-17 (G-C11), upl-04 (CL-02), upl-05 (CL-02) |
| AR-29 | arb:447-458 | `_gate_delay` | Seconds until the line is quiet enough: 0.3 s after the last byte, not inside a frame, 1.0 s after a frame the other master will acknowledge. | b, with 2 lines a | SUCCESSOR | Scheduler admit rule: no frame mid-reception, `kQuietRxMs`. The 1.0 s guess is dropped (T-A19). | arb-18 (LS-36), arb-19 (LS-04), arb-54 (LS-08) |
| AR-30 | arb:459-467 | `_cancel_gate`, `_gate_fired` | The gate timer. | b | SUCCESSOR | Scheduler admit timer. | arb-54 (LS-08), arb-67 (LS-04) |
| AR-31 | arb:468-517 | `_pump` | Writes the head of the queue when allowed. Drops a request older than 10 s unacknowledged. Waits while held and while Home Assistant sends a command. Opens the slot, the download cycle and the image window. | c, with 6 lines a | SUCCESSOR | Split between the scheduler (order, admit, one in flight) and the cloud role (deadline, drop without ACK). | arb-02 (LS-01), arb-09 (G-C08), arb-16 (G-C09), arb-19 (LS-04), arb-46 (CL-04), arb-60 (LS-14), arb-61 (LS-14), arb-65 (LS-05), arb-66 (LS-05), arb-67 (LS-04), upl-06 (CL-03) |
| AR-32 | arb:518-532 | `_send_txn_ack`, `_ack_fallback` | One VIS-ACK per request: the panel's ACK relayed, or a synthetic one after 0.5 s. | c | KEEP | T-A13. | arb-07 (LS-01), arb-08 (LS-01), arb-29 (vector), upl-01 (LS-01) |
| AR-33 | arb:533-548 | `_arm`, `_check_window` | The reply window timer. | c | SUCCESSOR | Timeout of the cloud-owned slot (T-A11, T-A12). | arb-12 (LS-02), upl-07 (LS-07) |
| AR-34 | arb:549-571 | `_finish` | Closes the request: synthetic ACK if none was sent, remembers it for the resend check, pumps the next. | c | KEEP |   | arb-16 (G-C09), arb-17 (G-C11), upl-05 (CL-02) |
| AR-35 | arb:572-578 | `_on_cloud_down` | Cloud link lost: clears the queue and the memory, closes the request. | c | KEEP | The slot goes to late-reply grace. | upl-06 (CL-03) |
| AR-36 | arb:579-593 | `on_panel_connection` | Holds the cloud link down while the TCP link to the bridge is down. | c | SUCCESSOR | Cloud paused while the master reports the panel unreachable. | upl-18 (CL-07), ses-07 (CL-07), ses-08 (CL-07), ses-09 (CL-07), ses-10 (CL-07), arb-44 (G-C21) |
| AR-37 | arb:594-662 | `on_panel_frame` | Routes each panel frame: relays the panel's ACK in canonical form, forwards a matching reply, feeds images, drops the rest. Also notes frames for the quiet guess and looks for a foreign download. | c, with 21 lines a and 8 lines b | SUCCESSOR | The scheduler's delivery rule (`line-scheduler.md` section 2) plus the cloud role's reply handling. | arb-07 (LS-01), arb-08 (LS-01), arb-10 (CL-11), arb-11 (CL-11), arb-12 (LS-02), arb-13 (vector), arb-14 (vector), arb-22 (LS-01), arb-24 (LS-17), arb-29 (vector), arb-32 (dropped), arb-62 (LS-28), upl-01 (LS-01) |
| AR-38 | arb:663-671 | `_local_busy_now` | Asks whether Home Assistant's command lock is held. | a | DROP | Need met by priority classes. | arb-65 (LS-05), arb-66 (LS-05), arb-67 (LS-04) |
| AR-39 | arb:672-689 | `busy` | Tells another local master why it must not take the line: request in flight or queued, gate pending, image on its way, download cycle open. | a | DROP | Need met by the grant conditions of session mode, which list the same states. | arb-53 (LS-14), arb-54 (LS-08), arb-55 (LS-18), arb-56 (LS-15), arb-57 (dropped), arb-58 (LS-15), arb-59 (dropped) |
| AR-40 | arb:690-709 | `held`, `hold` | Another local master holds cloud writes and forwarding for one attempt. Requests wait unacknowledged. | a | DROP | Need met by exclusive modes and the one in-flight slot. The 10 s drop rule lives in AR-31. | arb-60 (LS-14), arb-61 (LS-14), arb-62 (LS-28), arb-68 (G-C20), arb-69 (LS-07) |
| AR-41 | arb:710-722 | `expire_download_cache`, `_expire_download_cache` | Forgets the cached download answers when panel settings may have changed. A cycle already being served from cache stays off the panel. | c | KEEP | Called on a "panel changed" event from the scheduler. Gate G-C20. | arb-46 (CL-04), arb-64 (CL-04), arb-68 (G-C20), mgr-46 (CL-04), mgr-47 (CL-04) |
| AR-42 | arb:723-760 | `_dl_key`, `_serve_download_locally` | Answers a repeat download cycle from the cache: 09, each 3E by address and length, 0F. | c | SUCCESSOR | Redesigned in Phase 4, not ported (R-34). As deployed, a read that follows a probe finds nothing cached and is dropped, and the cached login is forgotten (arb:738-746), so that read never reaches the panel (`mock-cloud.md` section 14, item 1). Kept from it: the lifetime T-A22, and that a cycle served from cache takes no mode and spends no login. | arb-30 (CL-04), arb-31 (CL-04), arb-57 (dropped), arb-63 (CL-04), arb-68 (G-C20) |
| AR-43 | arb:761-787 | `_on_image_frame` | Counts the bytes of each image from its header and schedules the acknowledgement when it is complete. | b | SUCCESSOR | The one image reassembler reports "image complete". | arb-24 (LS-17), arb-26 (LS-17), flm-14 (FS-02) |
| AR-44 | arb:788-811 | `_film_frame`, `_image_window_end` | Feeds the capture rebuild and ends the capture when the image window closes. | b | SUCCESSOR | `film-streaming.md` sections 4 and 6. | flm-14 (FS-02), flm-16 (FS-13), flm-18 (FS-05), flm-22 (unit) |
| AR-45 | arb:812-820 | `_cancel_image_acks` | Drops pending image acknowledgements when the line is no longer the firmware's. | b | KEEP | Runs on flood silence, master download and park. | arb-44 (G-C21) |
| AR-46 | arb:821-850 | `_ack_image`, `_send_pending_f10` | Writes F4-07, then F4-10 when the panel acknowledges it or after 1.5 s. | b | KEEP | Image acknowledger, owner tag of its own. | arb-24 (LS-17), arb-25 (LS-17), arb-44 (G-C21), arb-45 (G-C21) |
| AR-47 | arb:851-859 | `_txn_reply` | Only the first 3C answers a cloud 09 or 24. | c | KEEP | Cloud matcher. | arb-41 (dropped), arb-43 (LS-15) |
| AR-48 | arb:860-869 | `_own_download` | Tells the cloud's own download frames from the other master's. | a | DROP | The scheduler knows who holds session mode. | arb-33 (LS-15), arb-34 (dropped), arb-40 (dropped), arb-41 (dropped), arb-42 (dropped), arb-47 (dropped) |
| AR-49 | arb:870-891 | `set_stealth`, `_apply_pause` | Drops the cloud link and blocks reconnect, clears the queue and the image acknowledgements. | c, with 2 lines a | SUCCESSOR | Cloud pause while the master is in download mode, in flood silence or reports the panel unreachable. The trigger is the mode, not a sniffed frame. See R-08. | upl-11 (dropped), upl-12 (LS-20), arb-32 (dropped), arb-44 (G-C21) |
| AR-50 | arb:892-900 | `_stealth_check` | Ends an automatic pause after 45 s without download traffic. | a | DROP | The mode has a known end. | upl-15 (dropped) |

### 1b. Fields of `Uplink` (arb:333-390)

Every option, flag, cache, timer and counter that `__init__` sets.

| Field | Line | Kind | Class | Ruling | Note |
|---|---|---|---|---|---|
| `session`, `panel` | arb:333-334 | wiring | d | SUCCESSOR | Cloud link state machine and scheduler handle. |
| `window`, `max_window`, `ack_wait` | arb:335-337 | timeouts | c | KEEP | T-A11 to T-A13. |
| `dry_run`, `dry_run_forward` | arb:338-339 | flags | c | KEEP | Gate G-C14. |
| `unsolicited_types`, `never_forward` | arb:340-341 | tables | c | KEEP | AR-01, AR-02. |
| `allowed` | arb:342 | flag set | c | KEEP | The three allow flags. Gates G-C05 to G-C07. |
| `auto_stealth`, `foreign_download_stealth`, `stealth_idle` | arb:343-345 | flags, timeout | a | DROP | Detection by sniffing. |
| `dedupe_for`, `max_queue`, `max_defer` | arb:346-347, 350 | timeout, bounds | c | KEEP | T-A15, T-A16, T-A20. |
| `quiet_rx` | arb:348 | gap | b | SUCCESSOR | T-A17. |
| `quiet_after_frame` | arb:349 | gap | a | DROP | T-A19. |
| `forward_images` | arb:351 | flag | c | SUCCESSOR | Becomes `cloud.allow_images`: post captures to the cloud (G-C23). It no longer switches the image acknowledgement. |
| `local_busy` | arb:353 | hook | a | DROP | AR-38. |
| `_held` | arb:355 | flag | a | DROP | AR-40. |
| `_dl_cycle_last` | arb:356 | timestamp | c | SUCCESSOR | Session mode held by the cloud. |
| `_image_until`, `_image_cap` | arb:357-358 | deadlines | b | SUCCESSOR | Image stream mode timers. |
| `image_frames`, `images_acked`, `transactions`, `refused`, `download_cache_hits` | arb:359-360, 370, 388-389 | counters | d | SUCCESSOR | Diagnostic sensors. |
| `download_cache_ttl`, `_dl_cache`, `_dl_local`, `_dl_local_last` | arb:364-366, 369 | cache | c | SUCCESSOR | AR-42: redesigned in Phase 4. |
| `_pending_f10` | arb:367 | timer and frame | b | KEEP | AR-46. |
| `_hold_grace_until` | arb:368 | deadline | b | SUCCESSOR | AR-05. |
| `_img`, `_img_ack_timers` | arb:371-372 | state, timers | b | SUCCESSOR | AR-43. |
| `_film`, `_image_timer` | arb:374-375 | collector, timer | b | SUCCESSOR | AR-44. |
| `stealth`, `_stealth_auto`, `_stealth_timer` | arb:377-378, 387 | flags, timer | a | DROP | The pause itself stays (AR-49). |
| `_last_download` | arb:379 | timestamp | a | DROP | AR-50. |
| `_last_host_ack_frame` | arb:380 | timestamp | a | DROP | AR-29. |
| `_txn` | arb:381 | slot | c | SUCCESSOR | The scheduler's in-flight slot. |
| `_queue` | arb:382 | queue | c | KEEP | Bound 2. |
| `_recent` | arb:383 | cache | c | KEEP | Resend table, 32 entries. |
| `_timer`, `_ack_timer` | arb:384-385 | timers | c | KEEP | AR-33, AR-32. |
| `_gate_timer` | arb:386 | timer | b | SUCCESSOR | AR-30. |
| `panel_up` | arb:390 | flag | c | SUCCESSOR | AR-36. |

## 2. `manager.py`

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor, or where the need is met | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| MG-00 | mgr:1-52 | module docstring, imports, `_LOGGER` | States the rules: disarmed and quiet for writes, codes never cached or logged, arming never held up, private state read only through `_private`. | n | n/a |   | none |
| MG-01 | mgr:53-55 | `_DATA_KEY`, `MAP_DIR` | Home Assistant data key and the folder of map files. | d | DROP | The map is a compiled table. | none |
| MG-02 | mgr:56-74 | `CORE_BASES`, `RECORD_BASES`, `CHIME_BASE`, `ID_MASK` | What every refresh reads for all zones, and what needs a session. | d | SUCCESSOR | The "Options and state" table of Phase 6. The master's own EPROM image already holds these. | none |
| MG-03 | mgr:75-76 | `OP_TIMEOUT`, `LONG_TIMEOUT` | Limits for one engine call. | d | SUCCESSOR | Job deadlines (T-M01, T-M02). | mgr-33 (CE) |
| MG-04 | mgr:77 | `OWN_SESSION_SETTLE` | The panel may read as busy for 30 s after the firmware's own session. | b | KEEP | Line-global settle time (T-M03). | mgr-11 (LS-12), mgr-12 (LS-12), mgr-13 (LS-12), mgr-14 (LS-12) |
| MG-05 | mgr:78 | `LOCK_TIMEOUT` | Wait at most 10 s for the integration's command lock. | a | DROP | Need met by the queue. The bound survives as `kConfigAdmitWaitMs`. | none |
| MG-06 | mgr:79-80 | `RELEASE_HOLD`, `RELEASE_STEP` | Keep the lock up to 10 s after a session, until the panel is out of installer mode. | b | KEEP | Line-global post-session hold on commands (T-M05). | mgr-37 (LS-11), mgr-38 (LS-11), mgr-48 (LS-11) |
| MG-07 | mgr:81-82 | `PYVISONIC_IDLE_WAIT`, `PYVISONIC_IDLE_STEP` | How long pyvisonic may take to finish what is in flight. | a | DROP | The scheduler owns the queue and the slot. | mgr-25 (dropped), mgr-26 (dropped), mgr-51 (dropped) |
| MG-08 | mgr:83 | `SESSION_FAILURE_LIMIT` | Three failed session passes and the automatic refresh gives a setting up. | b | KEEP | T-M07. | mgr-34 (G-K11), mgr-35 (CE) |
| MG-09 | mgr:84-86 | `CONFIG_MODES` | Configuration only in Powerlink or Standard Plus mode. | b | KEEP | Gate G-K01e. | mgr-21 (G-K01e), mgr-22 (G-K01e) |
| MG-10 | mgr:87-92 | `FIRST_REFRESH_DELAY`, `RETRY_DELAY`, `MAX_AUTO_FAILURES`, `CORE_FRESH`, `BATCH`, `HISTORY` | Background refresh policy and cache sizes. | d | SUCCESSOR | T-M08 to T-M11, T-M14. | none |
| MG-11 | mgr:93-101 | `SESSION_READS`, `SESSION_MERGE_GAP`, `SESSION_BUDGET` | An automatic refresh opens at most 6 sessions, at most once an hour. | b | KEEP | Config share of the login budget (T-M12, T-N01). | mgr-03 (CE), mgr-04 (CE), mgr-05 (CE), mgr-08 (G-K11), mgr-09 (CE) |
| MG-12 | mgr:102-109 | `ENGINE_OPTIONS` | The live engine settings: 10 s session gap, shared line, identify by index, 0.2 s command delay. | b, with 1 lines a | KEEP | T-E03, T-E04. The shared-line flag is dropped. | mgr-01 (unit) |
| MG-13 | mgr:110-130 | `SCOPE_ENABLED`, `SCOPE_ALL_ZONE`, `SCOPE_CORE`, `DEVICE_KINDS`, `ENROL_NOTE`, `_ENROL_ID`, `_RECORD_FIELD`, `_OPTION_TYPES`, `_CACHE_TYPES`, `_ENTITY_TYPES`, `BYTES_REFUSED` | Service surface constants. Two are gates: device record fields are read-only, multi-byte settings are never written. | d, with 7 lines b | SUCCESSOR | Action schema. Gates G-K04 and G-K15 keep the two rules. | mgr-42 (G-K04) |
| MG-14 | mgr:131-145 | `_PROGRAMMING_STATES`, `_MISSING`, `_READ_STATES` | The panel states that count as installer or download mode, and the states in which a read may run. | b, with 1 lines a | KEEP | State sets of S3 (gates G-K01g to G-K01i). | mgr-15 (G-K01g), mgr-16 (G-K01j) |
| MG-15 | mgr:146-159 | `_ENGINE_ERRORS` | Engine error to user text. | d | SUCCESSOR | Status code to action response. | mgr-07 (CE), mgr-15 (G-K01g) |
| MG-16 | mgr:160-167 | `PanelNotSafe`, `PyvisonicBusy` | Refusal, and the retryable "busy for this one attempt". | b | SUCCESSOR | `Status::kRefused` and `Status::kBusy`. The difference between the two is the point: armed is final, busy is retried. | mgr-15 (G-K01g), mgr-25 (dropped) |
| MG-17 | mgr:168-187 | `_private`, `_protocol` | Reads private attributes of the integration and pyvisonic. Refuses when one is missing. | a | DROP | No second program to look into. "Unknown means refuse" lives in gate G-N05. | mgr-23 (LS-33), mgr-24 (G-K01c) |
| MG-18 | mgr:188-198 | `_change_count` | Sessions plus B0 writes the engine has sent. A change means the cloud's download cache is stale. | c | SUCCESSOR | A "panel changed" event from the scheduler to the cloud role. | mgr-45 (CL-04), mgr-46 (CL-04), mgr-47 (CL-04) |
| MG-19 | mgr:199-225 | `_cloud_uplink`, `_uplink_busy`, `_uplink_call` | Finds the cloud uplink and calls its busy, hold and cache expiry. | a | DROP | One process. | mgr-43 (LS-14), mgr-44 (dropped), mgr-49 (dropped) |
| MG-20 | mgr:226-265 | `check_safe_to_configure` | Refuses unless a request may go to the panel now. Ten separate refusals. | b | KEEP | S3. Gates G-K01a to G-K01j. | mgr-15 (G-K01g), mgr-16 (G-K01j), mgr-21 (G-K01e), mgr-22 (G-K01e), mgr-23 (LS-33), mgr-24 (G-K01c) |
| MG-21 | mgr:266-298 | `pyvisonic_busy` | Says why pyvisonic still has work in flight: queue, expected replies, pending state update. | a | DROP | The scheduler knows. | mgr-25 (dropped), mgr-26 (dropped), mgr-51 (dropped) |
| MG-22 | mgr:299-316 | `_field`, `_plain` | Cache key of a setting, and JSON-safe values. | d | DROP |   | none |
| MG-23 | mgr:317-351 | `PANEL_CONFIG_OFF`, `PanelConfigOff`, `panel_config_enabled`, `async_get_manager` | Panel configuration is off unless the entry opts in. One manager per entry. | d | SUCCESSOR | Three YAML options, all off by default: `config.enabled` (G-K12), `config.allow_write` (G-N21) and `config.allow_enrol` (G-N22). | mgr-50 (G-K12) |
| MG-24 | mgr:352-394 | `PanelConfigManager` docstring and `__init__` | State: cache, listeners, interest, seeds, session counters, the engine, timers. | d, with 5 lines b and 5 lines a | SUCCESSOR | Each field is ruled in table 2b. | none |
| MG-25 | mgr:395-433 | `async_add_listener`, `_notify`, `register_interest` | Entities subscribe to cache changes and say which settings they show. | d | SUCCESSOR | ESPHome entity publish. | mgr-40 (dropped) |
| MG-26 | mgr:434-456 | `_readable`, `raw_value`, `_zone_setting` | A value may be cached only if it is a number and not a secret. | d, with 8 lines b | SUCCESSOR | The first function is gate G-K02. | mgr-20 (G-K18) |
| MG-27 | mgr:457-505 | `zone_record` | The device record of a zone, read from the panel or seeded from what pyvisonic knows. | d, with 24 lines a | SUCCESSOR | Reads the master's decoded zone table. | mgr-39 (dropped), mgr-41 (dropped) |
| MG-28 | mgr:506-545 | `_drop_seed`, `_sync_seeds`, `_class_from_coordinator` | Keeps the seeded device classes in step with the coordinator. | a | DROP | Need met by reading the master's own zone table in process. | mgr-39 (dropped), mgr-40 (dropped), mgr-41 (dropped) |
| MG-29 | mgr:546-574 | `_zone_settings`, `_unread` | Which settings apply to a zone's device, and which shown settings have no value yet. | d | SUCCESSOR | Phase 5 and 6. | mgr-04 (CE), mgr-42 (G-K04) |
| MG-30 | mgr:575-590 | `_budget_free`, `_up_to_date` | The hourly budget for automatic sessions, and whether the background refresh has anything to do. | b | KEEP | Gate G-K11. | mgr-03 (CE), mgr-04 (CE), mgr-08 (G-K11), mgr-34 (G-K11) |
| MG-31 | mgr:591-648 | `zone_settings`, `panel_settings`, `device_settings`, `diagnostics` | Lists for the entity platforms. Diagnostics never hold a code. | d | SUCCESSOR | Phase 6. | mgr-20 (G-K18), mgr-42 (G-K04) |
| MG-32 | mgr:649-658 | `_require_supported` | Only Ethernet entries are served. | d | DROP |   | none |
| MG-33 | mgr:659-715 | `_session_guard` | Around every single attempt: take the command lock, check safety, wait for pyvisonic to be idle, check and hold the cloud uplink. Afterwards hold while the panel is in installer mode, expire the cloud's download cache if the panel changed, release. | a, with 5 lines b and 4 lines c | DROP | Need met by the scheduler's grant, once per attempt. The three lines that are not about sharing are kept: the safety check (MG-36), the post-session hold (MG-35) and the cache expiry (MG-18). | mgr-23 (LS-33), mgr-25 (dropped), mgr-27 (dropped), mgr-37 (LS-11), mgr-43 (LS-14), mgr-44 (dropped), mgr-46 (CL-04), mgr-47 (CL-04), mgr-48 (LS-11), mgr-49 (dropped) |
| MG-34 | mgr:716-730 | `_await_pyvisonic_idle` | Waits up to 1 s for pyvisonic to finish, else the attempt counts as busy. | a | DROP |   | mgr-25 (dropped), mgr-26 (dropped) |
| MG-35 | mgr:731-756 | `_hold_after_session` | After the firmware's own session keep the line from commands until the panel is out of installer mode. Capped at 10 s. Skipped when shutting down. | b | KEEP | Line-global post-session hold (S5). | mgr-37 (LS-11), mgr-38 (LS-11), mgr-48 (LS-11) |
| MG-36 | mgr:757-786 | `_check_safe_after_own_session`, `_settling_after_own_session` | Within 30 s of the firmware's own session a refusal for installer or download mode is a retryable busy. Armed or alarm never is. | b | KEEP | S5. | mgr-12 (LS-12), mgr-13 (LS-12) |
| MG-37 | mgr:787-811 | `_await_settled` | Before each attempt wait for the panel to read safe again, with no line resource held. Ends at once on shutdown. | b | KEEP | Part of the grant wait. | mgr-11 (LS-12), mgr-14 (LS-12), mgr-31 (LS-13), mgr-32 (LS-13) |
| MG-38 | mgr:812-827 | `_new_engine` | Builds the engine with the live options, the guard and the settle hook. | d | SUCCESSOR | Static wiring. | mgr-01 (unit), mgr-27 (dropped) |
| MG-39 | mgr:828-845 | `_pyvisonic_download_code` | Takes the download code from pyvisonic when pyvisonic trusts it. | a | DROP | The download code is a build secret (S6). | mgr-28 (dropped), mgr-29 (dropped), mgr-30 (dropped) |
| MG-40 | mgr:846-909 | `_run` | The only way to the engine: safety check up front with the settle wait, a time limit, one call at a time, then error text. | d, with 17 lines b and 7 lines a | SUCCESSOR | Config job runner. The safety check and the one-call rule are kept. | mgr-13 (LS-12), mgr-15 (G-K01g), mgr-33 (CE) |
| MG-41 | mgr:910-927 | `_async_map` | Identifies the panel once and loads its map in a worker thread. | d | SUCCESSOR | Panel type from the build, checked against index 0x24. | mgr-03 (CE) |
| MG-42 | mgr:928-954 | `_logged` | Diagnostics history of operations. | d | DROP |   | mgr-20 (G-K18) |
| MG-43 | mgr:955-964 | `_store` | Puts read values into the cache. | d | SUCCESSOR |   | none |
| MG-44 | mgr:965-1012 | `_fetch` | Reads settings into the cache in batches. Leaves secrets out before the engine is called. Always reads chime for all zones, because pyvisonic overhears the reply. | d, with 12 lines a and 4 lines b | SUCCESSOR | Config job. The chime rule is dropped: the master does not decode settings replies (D2 section 1.3, subtypes 35 and 42). | mgr-03 (CE), mgr-07 (CE) |
| MG-45 | mgr:1013-1021 | `_sessionless` | True when a setting can be read without a download session. | b | KEEP | Decides what an operation costs in logins. | mgr-09 (CE), mgr-33 (CE) |
| MG-46 | mgr:1022-1097 | `_session_pass` | Reads the settings that need a session in as few sessions as possible, inside the budget, unread ones first. Puts off what does not fit. | b | KEEP | Gate G-K11. | mgr-04 (CE), mgr-05 (CE), mgr-08 (G-K11), mgr-09 (CE), mgr-34 (G-K11), mgr-35 (CE) |
| MG-47 | mgr:1098-1147 | `_core`, `_describe`, `_find`, `_check_zone` | Helpers of the service surface. A key that belongs to another zone is refused. | d | SUCCESSOR | Action argument checks. | mgr-10 (CE) |
| MG-48 | mgr:1148-1221 | `async_refresh` | Reads the core and the registered settings. Session-less reads first, sessions last and only when allowed. | d, with 13 lines b | SUCCESSOR | Config job. The order rule is kept. | mgr-03 (CE), mgr-04 (CE), mgr-05 (CE), mgr-07 (CE) |
| MG-49 | mgr:1222-1258 | `async_get` | Reads one setting or one zone. Sensitive settings are refused. Runs with the looser check, so it may open a session while the panel is armed. | d, with 2 lines b | SUCCESSOR | Action. The plan forbids the session while armed: see `safety-gates.md` section 6, point 2. | mgr-20 (G-K18) |
| MG-50 | mgr:1259-1286 | `async_dump` | Every non-sensitive setting in one call. | d, with 2 lines b | DROP | Plan, "Not doing": a single-call settings dump. | none |
| MG-51 | mgr:1287-1306 | `_check_writable`, `_normalise` | Refuses a sensitive, read-only or multi-byte setting, and any value the map does not allow, before anything is sent. | b | KEEP | Gates G-K02, G-K04, G-K15, G-K17. | mgr-10 (CE), mgr-42 (G-K04) |
| MG-52 | mgr:1307-1317 | `_reread` | After a write with an unknown outcome forget the value and read it again without a session. | d | SUCCESSOR | Config job. | mgr-33 (CE) |
| MG-53 | mgr:1318-1370 | `async_set` | Changes one setting and verifies it. The cache changes only from what the panel returned. | d, with 4 lines a | SUCCESSOR | Action. The chime re-read for pyvisonic is dropped. | mgr-10 (CE), mgr-11 (LS-12), mgr-33 (CE) |
| MG-54 | mgr:1371-1440 | `async_enrol` | Checks the arguments, pre-enrols a device, reports a half-finished enrol. | d | SUCCESSOR | Start plus status action (over 30 s). | mgr-17 (CE) |
| MG-55 | mgr:1441-1482 | `async_remove` | Removes a device and takes its sensor out of Home Assistant. | d, with 7 lines a | SUCCESSOR | Start plus status action. The zone slot is hidden through the master's zone table. | mgr-18 (HA) |
| MG-56 | mgr:1483-1504 | `_reread_zone` | Reads a zone's record and basics again after a device change. | d | SUCCESSOR | Config job. | mgr-17 (CE), mgr-41 (dropped) |
| MG-57 | mgr:1505-1520 | `_whole_partition_table` | Reads the whole partition table so that pyvisonic, which overhears, has a full list again. | a | DROP | The master does not decode settings replies. | none |
| MG-58 | mgr:1521-1545 | `_nudge` | Pokes pyvisonic's private wanted-set so it re-reads zone data now. | a | DROP | Need met by a "panel changed" event: the master adds the four zone tags to its own wanted set. | none |
| MG-59 | mgr:1546-1604 | `_plan_refresh`, `_on_timer`, `_background_refresh` | Schedules the background refresh from coordinator updates, only when the panel is safe. | d, with 7 lines b | SUCCESSOR | Config role timer, driven by the master's state events. | mgr-16 (G-K01j), mgr-23 (LS-33) |
| MG-60 | mgr:1605-1628 | `close` | Stops timer, task, listener and engine. | d | SUCCESSOR | Park hook (`boot-recovery.md` section 7). | none |

### 2b. Fields of `PanelConfigManager` (mgr:357-389)

| Field | Line | Kind | Class | Ruling | Note |
|---|---|---|---|---|---|
| `hass`, `entry`, `coordinator` | mgr:357-359 | wiring | d | DROP |   |
| `supported` | mgr:360 | flag | d | DROP | Ethernet only. |
| `ready` | mgr:363 | flag | d | SUCCESSOR | "Core read once". |
| `map`, `panel` | mgr:364-365 | cache | d | SUCCESSOR | Compiled map, panel type from the build. |
| `history` | mgr:366 | cache | d | DROP | T-M14. |
| `_values`, `_unreadable` | mgr:368, 371 | cache | d | SUCCESSOR | Value cache for the named entities. Never holds a secret. |
| `_listeners`, `_interest` | mgr:369-370 | registries | d | SUCCESSOR | Entity wiring. |
| `_seeded` | mgr:372 | cache | a | DROP | MG-28. |
| `_session_failures` | mgr:373 | counter | b | KEEP | T-M07. |
| `_engine` | mgr:374 | object | d | SUCCESSOR | Static. |
| `_given_code` | mgr:375 | secret | a | DROP | MG-39. |
| `_lock` | mgr:376 | lock | b | SUCCESSOR | One config job at a time. |
| `_strict` | mgr:377 | flag | b | KEEP | Read or write strength of the safety check. |
| `_closed` | mgr:378 | flag | d | SUCCESSOR | Parked. |
| `_core_at`, `_core_stale`, `_auto_failures` | mgr:379-381 | cache age, counter | d | SUCCESSOR | T-M09, T-M10. |
| `_session_read_at`, `_deferred` | mgr:382-383 | budget stamp, set | b | KEEP | T-M12. |
| `_engine_overrides`, `_sleep`, `_monotonic` | mgr:384-386 | test hooks | d | SUCCESSOR | The core `Clock`. |
| `_timer`, `_task`, `_unsub_coordinator` | mgr:387-389 | timer, task, listener | d | SUCCESSOR | MG-59. |

## 3. Line counts per class

Counted per line by the script, with the mixed rows split as their class cells say.

| Class | `arbiter.py` | `manager.py` | Both | Share of all 2,528 lines | Share of the 2,438 lines that are not neutral |
|---|---|---|---|---|---|
| a, dual-master workaround, dropped | 120 | 306 | 426 | 16.9% | 17.5% |
| b, panel-inherent, stays | 147 | 357 | 504 | 19.9% | 20.7% |
| c, cloud-inherent, stays | 581 | 15 | 596 | 23.6% | 24.4% |
| d, host glue, replaced | 14 | 898 | 912 | 36.1% | 37.4% |
| n, neutral (module docstring and imports) | 38 | 52 | 90 | 3.6% |   |
| Total | 900 | 1628 | 2528 | 100% | 100% |

Rows by ruling: `arbiter.py` has 27 KEEP, 16 SUCCESSOR and 7 DROP. `manager.py` has 15 KEEP, 29 SUCCESSOR and 16 DROP.

What the numbers say:

- **The droppable share is class a: 426 of 2528 lines, 16.9%.** That is
  120 lines of `arbiter.py` (13.3%) and 306 lines of `manager.py`
  (18.8%). The plan's estimate was "about one seventh" (14%).
- Class d is replaced, not dropped: 912 lines (36.1%), nearly all of it in
  `manager.py`. It is the Home Assistant cache, entity and service layer. Its size says how much
  of `manager.py` is rewritten against ESPHome. It says nothing about the line scheduler.
- Classes b and c together are 1100 lines (43.5%). This is the
  behaviour that must be carried into the firmware with a test for each rule.
- Classes a and d together are 1338 lines (52.9%). Reading that
  sum as "droppable" is the mistake the first plan made.
- Of the class a lines, most leave a need behind that the scheduler must still meet: mutual
  exclusion (`hold`, `busy`, the command lock), order ("Home Assistant's command goes first"),
  and the pause of the cloud link during the master's download. The code goes. The rule does not.
  Each such rule is a cell of the contention matrix in `line-scheduler.md` section 11.

## 4. `session.py` (ses, 714 lines)

The cloud link. Almost all of it is class c and is ported as a state machine (spike E rule: a role
that lives as long as the firmware). The control flow is rewritten: no tasks, no events, timers
from `tick(now_ms)`.

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| SE-01 | ses:41-52 | `CLOUD_DISCONNECT`, `PAUSED`, `CLOUD_DISCONNECT_RECONNECT`, `KEEP_BACKOFF_REASONS`, `REPLAY_WINDOW`, `MAX_CLOCK_OFFSET`, `MUST_BE_ENCRYPTED` | Close reasons and link constants. | c | KEEP | T-S01 to T-S03. | ses-12 (CL-06) |
| SE-02 | ses:55-57 | `synth_ack` | The ACK payload for a panel-style frame: `02 43` form for class 0x40 and above, else plain. | c | KEEP | Vector family `sess_payload`. | arb-07 (LS-01) |
| SE-03 | ses:60-62 | `is_disconnect` | Recognises the cloud's `AD 0A` disconnect. `AD 0B` is an image request. | c | KEEP | Gate G-C17. | upl-09 (CL-06) |
| SE-04 | ses:65-78 | `_mask_raw`, `_raw_for_log` | Masks the panel id in logged frames and hides payloads that are not known to be free of codes. | c | SUCCESSOR | The core `Log` takes a redacted-frame type only (plan, contract 2). | ses-17 (G-C19), upl-19 (G-C19) |
| SE-05 | ses:81-90 | `parse_update_reply` | Parses the reply of the old GET poll. | c | DROP | Path not used live (T-S14). | upl-14 (dropped) |
| SE-06 | ses:93-101 | `_call` | Calls a callback that may be a coroutine, and logs its errors. | d | DROP | | none |
| SE-07 | ses:104-199 | `CloudSession.__init__` | Options and state: ids, queue, pending frames, acknowledged ids, backoff, cipher, replay cache. | c | KEEP | Fixed-size state of the cloud link machine. | none |
| SE-08 | ses:201-241 | `encrypted`, `last_msg_id`, `state`, `_state_changed`, `_id_used`, `connected`, `paused` | State for the entities and the id store. | d | SUCCESSOR | Sensors (Phase 6) and the id store (T-U01). | none |
| SE-09 | ses:243-262 | `start`, `stop` | Task start and stop with a grace time. | d | SUCCESSOR | Park hook. | upl-13 (BR-20), ses-06 (dropped) |
| SE-10 | ses:264-280 | `set_paused`, `_request_close` | Drops the link and stays offline while paused. | c | KEEP | The pause input comes from the master's mode (AR-49). | upl-12 (LS-20), upl-18 (CL-07) |
| SE-11 | ses:282-286, ses:362-369 | `_sleep`, `_wait_until` | Sleeps that wake on stop, pause or resume. | d | DROP | Timers. | none |
| SE-12 | ses:288-360, ses:371-386 | `_update_query`, `_fetch_update`, `_fetch_update_async`, `poll_update`, `_poll_delay`, `_wait_for_summons` | The old GET poll of update.php, run in a thread, before dialling. | c | DROP | Not used live: the URL option is empty (cu:86). The JSON keep-alive replaced it. | upl-14, ses-03, ses-04, ses-05, ses-11 (all dropped) |
| SE-13 | ses:388-400 | `_backoff_base`, `_next_backoff`, `_hold_off` | Backoff: doubles to 300 s, resets after a stable link that ended normally, never resets after "no ACK" or "NAK". | c | KEEP | Vector family `sess_delays`. | ses-15 (vector), ses-13, ses-14 (CL-06) |
| SE-14 | ses:402-447 | `run` | The connect loop: resume delay after a pause, connect timeout, 10 s redial after a served hang-up, backoff otherwise. | c | KEEP | States of the cloud link machine. | ses-07 to ses-10 (CL-07), ses-12 to ses-14 (CL-06), upl-09 (CL-06) |
| SE-15 | ses:449-503 | `_close`, `_serve` | Per connection: reset ids unless persisted, clear queue and pending, send HELLO first, run until a close reason. | c | KEEP | | upl-01 (LS-01), upl-09 (CL-06) |
| SE-16 | ses:505-543 | `_read_loop`, `_timer_loop` | Receive, 120 s receive watchdog, resend an unacknowledged frame after 5 s, close after the third try, optional idle HELLO. | c | KEEP | Events and timers (T-S05 to T-S09). | upl-10 (CL-05), upl-16, upl-17 (CL-08), ses-01 (CL-05) |
| SE-17 | ses:545-579 | `_open` | Encryption gate: decrypt, timestamp window, replay cache, and no clear frame of a class that must be encrypted. | c | KEEP | Gate G-C12. Built only if encryption is built. | tests/pl31/test_dc09.py (not in the eight files) |
| SE-18 | ses:581-637 | `_handle` | Frame dispatch: ACK matching with the loose "clears the oldest" rule, request hand-over, disconnect, DUH, NAK. Cloud ACKs are consumed here. | c | KEEP | Gate G-C16. | ses-01, ses-02 (CL-05), upl-02 (G-C16), upl-09 (CL-06) |
| SE-19 | ses:639-663 | `_on_nak` | Takes the receiver's clock from a NAK and resends. | c | KEEP | With SE-17. | tests/pl31/test_dc09.py |
| SE-20 | ses:665-714 | `_note_acked`, `_write`, `_build`, `_resend`, `send_ack`, `send_bba`, `_pump` | The client's frames: ids assigned at the wire, one unacknowledged at a time, an ACK never queued behind them. | c | KEEP | | upl-01 (LS-01), upl-10 (CL-05) |

## 5. `keepalive.py` (ka, 245 lines)

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| KA-01 | ka:30-34 | `KA_MIN`, `KA_MAX`, `KA_DEFAULT`, `WARN_AFTER`, `MAX_REPLY` | Interval clamp, log threshold, reply limit. | c | KEEP | T-K01 to T-K05. | ka-02 (vector) |
| KA-02 | ka:37-54 | `build_body` | The JSON body in its fixed key order with a fresh random token. | c | KEEP | Vector family `ka_body`, with the core `Random`. | ka-01 (vector) |
| KA-03 | ka:57-76 | `next_interval`, `wants_connect` | The next interval from the reply. Recognises a connect command. Nothing acts on it. | c | KEEP | Vector family `ka_interval`. The whole poll is `ka_poll`. | ka-02, ka-03 (vector) |
| KA-04 | ka:79-84 | `_unverified_context` | TLS with no certificate check: the server's certificate does not match its address. | c | KEEP | Build option of the TLS adapter. | ka-04 (unit) |
| KA-05 | ka:87-117 | `_read_reply` | Reads an HTTP reply: status, content length or chunked, size limit. | d | SUCCESSOR | The core's HTTP reply parser, shared with the film role. | ka-06 (unit) |
| KA-06 | ka:120-168 | `UpdateKeepAlive.__init__`, `_mask`, `_ssl_context` | URL parts, Host header, counters. | d | SUCCESSOR | Job configuration from YAML. | ka-11 (HA) |
| KA-07 | ka:170-189 | `_post` | The exact request: no User-Agent, form content type, `Connection: close`. | c | KEEP | The core builds the same bytes (plan, contract 2). Golden test against this function. | ka-05 (CL-09) |
| KA-08 | ka:191-226 | `poll_once` | One poll. Counts failures in a row, warns once at the third, never raises. | c | KEEP | | ka-05, ka-08, ka-09 (CL-09) |
| KA-09 | ka:228-245 | `run`, `start`, `stop` | Poll, wait the interval, repeat. Runs whatever the 5001 link does, so the panel stays online through a pause (ka:5-6). | c | SUCCESSOR | A timer in the HTTPS worker policy, with priority over film files (T-N06). Whether it should run when the panel is unreachable is R-15. | ka-07, ka-13 (CL-09), ka-10, ka-14 (dropped) |

## 6. `film.py` (film, 333 lines)

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| FI-01 | film:44-57 | `AUDIO_IMAGE_ID`, `TOTAL_UNKNOWN`, `FATAL_REPLIES`, `f4_crc16` | Constants and the CRC-16 of an image. | b | KEEP | Codec. | arb-24 (LS-17) |
| FI-02 | film:60-73 | `FilmFile` | One rebuilt file. It is audio if its id is 0 or it starts with RIFF. | b | KEEP | An arena slot header. | flm-02 (vector) |
| FI-03 | film:76-123 | `F4Assembler` | Rebuilds a file from header and data frames. A chunk out of order, an overrun or a failed CRC drops the file. | b | SUCCESSOR | The one reassembler of the master, writing into the capture arena. It differs from pyvisonic's on a failed CRC: see `film-streaming.md` section 6. | flm-01 to flm-05 (vector) |
| FI-04 | film:126-143 | `camera_number`, `film_body` | The camera field (the BCD zone byte printed in decimal) and the request body. | c | KEEP | Vector families `film_camera`, `film_body`. | flm-06, flm-07 (vector) |
| FI-05 | film:146-193 | `FilmCollector` | Gathers the files of one capture and hands them over at its end: last file, a new capture, or the window closing. Ignores resends of a capture already handed over. | c | SUCCESSOR | Redesigned as the per-file stream (`film-streaming.md` section 4). The end rules and the resend rule are kept. | flm-14 (FS-02), flm-15 (FS-03), flm-16, flm-19 (FS-13), flm-18 (FS-05), flm-20 (FS-12) |
| FI-06 | film:196-243 | `FilmUploader.__init__`, `_mask`, `_ssl_context` | URL parts and counters. | d | SUCCESSOR | Job configuration. | flm-24, flm-25 (HA) |
| FI-07 | film:245-267 | `_post` | The exact request: `User-Agent: GPRS modem`, `binary/octet-stream`, `Connection: close`. | c | KEEP | Golden test against this function. | flm-08 (FS-20) |
| FI-08 | film:269-282 | `_post_with_retry` | One retry after 2 s. | c | KEEP | T-F03. | flm-09, flm-10 (FS-07) |
| FI-09 | film:284-300 | `upload` | Posts every file in order with index 0 to N-1 and the count N of files held. Stops at a fatal reply. | c | SUCCESSOR | Redesigned: one file at a time, count from the second header (`film-streaming.md` section 5). | flm-08 (FS-20), flm-11 (FS-08) |
| FI-10 | film:302-333 | `_run`, `submit`, `stop` | One film at a time in a background task. | d | SUCCESSOR | The HTTPS job queue. Stop clears the arena. | flm-12 (dropped), flm-13 (unit), flm-17 (FS-14) |

## 7. `transport.py` (tr, 286 lines)

Replaced by the line scheduler (plan triage). Its tests are in
`tests/panel_config/test_transport.py`, which is not one of the eight files. They are named here
by function.

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| TR-01 | tr:25-29 | `_READ_SIZE`, `_INBOX_MAX`, `_CLOSE_WAIT`, `NO_ACK` | Buffer sizes, and the classes a master does not acknowledge. | d | DROP | The ACK flag of the receive table (D1-3.2.2). | `test_frames_ha_does_not_ack_are_never_acked` (LS-24) |
| TR-02 | tr:89-173 | `is_open`, `last_rx_time`, `_require_open`, `_fail`, `open`, `close`, `__aenter__`, `__aexit__` | One TCP connection per attempt, so a late frame of the last attempt cannot be seen by the next. | d | DROP | The need is met by the grant rule: session mode is granted only on a quiet line, and frames reach the engine only while it holds the slot or the mode (spike E, contract 3). | the open, close and reconnect tests (dropped) |
| TR-03 | tr:177-200 | `_receive` | Reads bytes, drops a stale partial frame after 1.0 s, feeds the frame reader. | d | SUCCESSOR | The one frame reader. Partial frame age: conflict X-4. | `test_a_stale_partial_frame_cannot_swallow_what_follows` (LS-24 group: frame reader and ACK policy. The stale rule of a reader as a pure function is in the `codec_panel_reader` vectors. Which reader the port has is R-33) |
| TR-04 | tr:202-222 | `_deliver` | Acknowledges every frame once with the plain ACK, but only after this link has sent something, and never the no-ACK classes. | a | DROP | The "after its first send" rule exists so that a listener does not acknowledge another master's frames. The one ACK policy replaces it (conflict X-7). | `test_nothing_is_acked_before_our_first_send` (dropped), `test_every_non_ack_frame_is_acked_exactly_once` (LS-24) |
| TR-05 | tr:226-241 | `send` | Writes one frame and forgets every frame received before it. | b | SUCCESSOR | A slot's matcher sees only frames that arrive after its request was written. | `test_send_forgets_frames_that_arrived_before_it` (LS-01) |
| TR-06 | tr:245-267 | `expect` | Returns the first later frame that satisfies a predicate, or nothing at the timeout. Skipped frames are gone. | b | SUCCESSOR | The frame-level `expect` on the slot. Its result stays valid until the next `expect`. | the `expect` tests (LS-01) |
| TR-07 | tr:271-286 | `wait_idle` | Waits until no byte has arrived for a given time. | b | SUCCESSOR | The quiet-line condition of admit and grant (`kQuietRxMs`, `kSessionQuietMs`). | `test_wait_idle_*` (LS-08, LS-36) |
| TR-08 | tr:49-52, tr:214-215, tr:234-235 | redacted frame logging | Frames are logged only through `frames.redact`, with the map's sensitive ranges. | b | KEEP | The core `Log`. Gate G-K18. | `test_log_lines_never_carry_a_code` (G-K18) |

## 8. `esp.py` (esp, 187 lines)

The second TCP client of the bridge. Replaced by the `SerialPort` interface. All of it is class d
except what follows.

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| ES-01 | esp:44, esp:136-138 | `rx_idle` | 120 s with no UART byte counts as a dead link. | b | SUCCESSOR | The master's own verdict that the panel is silent: PowerLink lost and its failed probe in PowerLink, the silence rule (D1-3.6.3) in the other modes. Conflict X-6. | `test_silent_link_is_redialled` in `tests/pl31/test_esp.py` (BR-08) |
| ES-02 | esp:45, esp:76-79 | `read_only` | Refuses every write. | b | SUCCESSOR | The observer build: the transmit function is compiled out (plan, contract 2). Gate G-N20. | `test_read_only_refuses_writes` (G-N20) |
| ES-03 | esp:71-74 | `rx_partial` | True while a frame is part way through arriving. | b | KEEP | Read by the admit rule (AR-29). | arb-18 (LS-36) |
| ES-04 | esp:46-47, esp:110-117, esp:143-148 | `may_connect`, `_allowed` | Leaves the bridge's few client slots to Home Assistant's own link. | a | DROP | | `test_may_connect_*` (dropped) |
| ES-05 | the rest | `_set_keepalive`, `EspStreamTransport`, `write`, `start`, `stop`, `_notify`, `_read`, `run` | TCP connect, reconnect, keep-alive, read loop. | d | DROP | | the other tests of `test_esp.py` (dropped) |

## 9. Session handling in `engine.py` (eng)

Only the parts that deal with the line. The setting, map and device logic is ported in Phase 5 as
coroutines that keep the Python's statement order (spike E).

| Id | Lines | Mechanism | What it does | Class | Ruling | Successor | Pinned by (fate) |
|---|---|---|---|---|---|---|---|
| EN-01 | eng:148-156, eng:292 | `_serial`, `_lock` | One operation at a time, start to end. | b | KEEP | One root coroutine per engine slot. | eng-60 (LS-09) |
| EN-02 | eng:163-193 | `_login_answer`, `_session_over`, `_session_over_shared`, `_why` | The frames that answer a login and the frames that end an attempt. The shared variant ignores normal ACKs and busy frames, because on a shared line they belong to others. | b | KEEP | The strict variant only. The shared variant is class a and is dropped: with one master a normal ACK inside its own session is the firmware's. | prod-20 (dropped), eng-13 (CE) |
| EN-03 | eng:241-260 | timing options | Attempts, quiet times, timeouts, backoff ranges. | b | KEEP | T-E01 to T-E13. | mgr-01 (unit) |
| EN-04 | eng:272, eng:319-331 | `_last_session_end`, `session_count`, `seconds_since_session` | When the last own session ended and how many were opened. | b | SUCCESSOR | The scheduler's line-global "last session end" and the login budget count. | prod-14 (LS-08) |
| EN-05 | eng:355-360 | `_link` | A fresh TCP link per attempt, with the sensitive ranges for the log. | d | DROP | The link goes. The ranges go to the core `Log`. | eng-67 (dropped) |
| EN-06 | eng:362-372 | `_guard`, `_enter_guard` | Runs every attempt inside the caller's guard. "Busy" from the guard is one failed attempt. Any other refusal ends the operation. | b | SUCCESSOR | The scheduler's grant: `kBusy` is a failed attempt, `kRefused` ends the operation. | eng-61 (LS-32), eng-62, eng-68 (LS-12) |
| EN-07 | eng:374-378, eng:484-493 | `_before_attempt`, `_after_session` | Before each attempt, with nothing held: wait out the session gap, then the caller's settle wait. | b | SUCCESSOR | Grant conditions (gap, settle). The waiting is done by the scheduler, not by the engine. | eng-70 (LS-13), prod-14 (LS-08) |
| EN-08 | eng:394-424 | `_retrying` | Up to four attempts with a wait between them, outside the guard. A lost TCP link counts as a failed attempt. | b | KEEP | Coroutine. The TCP branch is dropped. | eng-14, eng-15 (LS-10), eng-20 (dropped) |
| EN-09 | eng:426-482 | `_session` | One attempt at one session: quiet line, guard, quiet again, login, 3C or denial or retry, status byte 07 means not ready, 0.2 s, one command, its reply, and always the logout. | b | KEEP | Coroutine with a `SessionScope` guard whose destructor releases session mode (spike E rule 8). | eng-06 (CE), eng-14, eng-15, eng-63 (LS-10), eng-19 (G-K13), prod-05 (LS-08), prod-07 (mock) |
| EN-10 | eng:495-547 | `_command`, `_device_command` | A command whose reply proves it, and a command judged by reading back. An enrol is never sent twice blind. | b | KEEP | Gate G-K07. | eng-48, eng-71 (G-K07) |
| EN-11 | eng:549-605 | `_b0`, `_b0_write` | One session-less request and its reply. A write is read back and sent again on a mismatch. | b | KEEP | Coroutines on a config-owned slot. | eng-69 (LS-08), eng-24 to eng-28 (CE) |
| EN-12 | eng:685-704 | `_download_code` | The download code, given or read once through index 0x0F. Never read from EEPROM in a session. | b | DROP | The code is a build secret. Nothing reads it from the panel. Gate G-K05. | eng-21, eng-22 (dropped), eng-73 (G-K05) |


## 10. Test fates

Every test function of the eight test files, in file order. The eight files are under
the oracle tree's `tests/`: `pl31/test_arbiter.py` (arb), `pl31/test_uplink.py` (upl),
`pl31/test_session.py` (ses), `pl31/test_film.py` (flm), `pl31/test_keepalive.py` (ka),
`panel_config/test_manager.py` (mgr), `panel_config/test_engine.py` (eng) and
`panel_config/test_engine_production.py` (prod).

| Fate | Meaning | Count |
|---|---|---|
| SCN | Becomes a scenario on virtual time. The target names it. `CE` is the config engine's scenario set, recorded from the Python on a virtual clock in Phase 5. A note "Specification only" marks a test of a mechanism that is not ported: nothing can be recorded from it, and what it asserts about the line is restated by the scenario named. | 158 |
| GATE | Becomes the gate's own test, written first and failing first (`safety-gates.md`). | 42 |
| VEC | Becomes exported vectors of a pure function. The target is the vector family, named as in `vector-format.md` section 4. | 22 |
| UNIT | Becomes a plain C++ unit test or a build check. | 12 |
| MOCK | Becomes a self-test of the strict mock panel. | 8 |
| HA | Moves to the Home Assistant surface (Phase 6) or to the YAML schema. | 7 |
| DROP | Dropped with the mechanism named in the target. The note says what shows the surviving need, if any. | 43 |
| Total | | 292 |

A parametrised test is one row. Every case of it shares the fate.

`test-triage.md` is the per-test triage of the whole reference tree, generated for the vector
exporter. Its four buckets are coarser. GATE, SCN and MOCK here are SCENARIO there. VEC is VECTOR.
DROP is DROPPED. HA is REPLACED. UNIT has no bucket there and is placed by what the test does.
After the consolidation pass the two tables agree on all 292 rows under that mapping. The
generated text at the top of `test-triage.md` still says that 12 rows differ: it was true when
that file was generated, and it is corrected when `tools/exporter/triage.py` is next run.

Where a test is DROP here and its note says "need shown by LS-nn", the mechanism is gone and so
is its test in both tables. The scenario named shows that the line still behaves.

| Test id | Function | Line | Fate | Target | Note |
|---|---|---|---|---|---|
| arb-01 | `test_cloud_commands_outside_the_read_allowlist_are_refused` | 82 | GATE | G-C01 |   |
| arb-02 | `test_cloud_reads_are_written` | 91 | SCN | LS-01 |   |
| arb-03 | `test_arm_and_write_need_their_own_flags` | 99 | GATE | G-C05, G-C06 |   |
| arb-04 | `test_b0_delete_is_a_write` | 112 | GATE | G-C06 | Also a vector in family `arb_classify`. |
| arb-05 | `test_second_frame_smuggled_in_one_payload_is_refused` | 124 | GATE | G-C04 |   |
| arb-06 | `test_tolerated_checksum_is_written_and_bad_checksum_is_not_acked` | 133 | GATE | G-C03 |   |
| arb-07 | `test_ack_goes_before_reply_when_panel_sends_no_ack` | 146 | SCN | LS-01 | Synthetic ACK before the reply. |
| arb-08 | `test_panel_ack_is_relayed_before_reply` | 156 | SCN | LS-01 |   |
| arb-09 | `test_failed_panel_write_is_not_acked` | 166 | GATE | G-C08 | An in-process write cannot fail. The equal case is a request the scheduler will not write. |
| arb-10 | `test_no_unsolicited_events_forwarded_by_default` | 173 | SCN | CL-11 |   |
| arb-11 | `test_unsolicited_a7_forwarded_when_enabled` | 181 | SCN | CL-11 |   |
| arb-12 | `test_only_expected_reply_classes_join_a_window` | 188 | SCN | LS-02 |   |
| arb-13 | `test_b0_read_reply_must_match_subtype` | 199 | VEC | `arb_is_reply` | Also in LS-02. |
| arb-14 | `test_b0_invalid_command_reply_counts_as_answer` | 210 | VEC | `arb_is_reply` |   |
| arb-15 | `test_dry_run_forwards_acks_and_writes_nothing` | 220 | SCN | CL-10 |   |
| arb-16 | `test_queue_is_bounded_and_acks_follow_writes` | 229 | GATE | G-C09 | Also LS-03. |
| arb-17 | `test_resent_arm_is_reacked_not_rewritten` | 241 | GATE | G-C11 |   |
| arb-18 | `test_write_waits_for_panel_line_to_go_quiet` | 254 | SCN | LS-36 | The 1.0 s part of the gate is dropped (T-A19). The partial-frame part stays. |
| arb-19 | `test_busy_panel_line_drops_request_unacked` | 274 | SCN | LS-04 |   |
| arb-20 | `test_cloud_user_code_never_logged` | 290 | GATE | G-C19 |   |
| arb-21 | `test_b0_ask_list_replies_reach_cloud` | 303 | SCN | LS-02 |   |
| arb-22 | `test_access_denied_in_window_goes_to_cloud` | 317 | SCN | LS-01 | Access denied goes to the request's owner. |
| arb-23 | `test_b0_chunked_02_reply_counts_as_answer` | 328 | VEC | `arb_is_reply` |   |
| arb-24 | `test_cloud_requested_image_is_acked_to_panel_not_forwarded` | 358 | SCN | LS-17 |   |
| arb-25 | `test_f4_10_is_not_glued_to_the_f4_07` | 367 | SCN | LS-17 |   |
| arb-26 | `test_image_not_acked_until_complete` | 376 | SCN | LS-17 |   |
| arb-27 | `test_images_ha_asked_for_are_left_to_ha` | 386 | DROP | AR-11 | The firmware acknowledges every capture (G0). Replaced by LS-19. |
| arb-28 | `test_image_acks_off_when_disabled` | 394 | DROP | AR-26 | The option no longer switches the acknowledgement. Replaced by FS-19 and gate G-C23. |
| arb-29 | `test_off_by_one_panel_ack_is_relayed_canonical` | 399 | VEC | `arb_canonical_ack` | Also in LS-01. |
| arb-30 | `test_download_cycle_served_from_cache_after_first_real_one` | 423 | SCN | CL-04 |   |
| arb-31 | `test_download_cache_miss_on_3e_falls_back_next_cycle` | 437 | SCN | CL-04 |   |
| arb-32 | `test_foreign_download_silences_the_cloud_link_until_the_panel_exits` | 457 | DROP | AR-48 | Replaced by LS-20. |
| arb-33 | `test_the_clouds_own_download_is_not_taken_for_a_foreign_one` | 469 | SCN | LS-15 |   |
| arb-34 | `test_download_frames_long_after_the_clouds_request_count_as_foreign` | 476 | DROP | AR-48 |   |
| arb-35 | `test_download_payload_carrying_disarm_writes_and_eeprom_writes_is_refused` | 503 | GATE | G-C04 |   |
| arb-36 | `test_download_payload_carrying_a_disarm_is_refused` | 513 | VEC | `arb_classify` | Its cases drive the test of gate G-C04. Also in `arb_single`. |
| arb-37 | `test_download_requests_have_fixed_lengths` | 528 | VEC | `arb_classify` | Its cases drive the test of gate G-C02. |
| arb-38 | `test_same_length_payload_hiding_a_second_frame_is_refused` | 534 | VEC | `arb_classify` | Its cases drive the test of gate G-C04. Also in `arb_single`. |
| arb-39 | `test_is_reply_3f_must_match_the_requested_address_and_length` | 547 | VEC | `arb_is_reply` |   |
| arb-40 | `test_ha_download_overlapping_a_cloud_3e_triggers_stealth_and_is_not_forwarded` | 557 | DROP | AR-48 |   |
| arb-41 | `test_second_3c_after_a_cloud_09_is_foreign` | 568 | DROP | AR-48 | The "first 3C only" rule stays as a vector in `arb_is_reply`. |
| arb-42 | `test_download_frame_just_after_the_clouds_transaction_is_foreign` | 579 | DROP | AR-48 |   |
| arb-43 | `test_3c_answering_a_cloud_24_is_own` | 592 | SCN | LS-15 |   |
| arb-44 | `test_no_image_ack_after_stealth_or_panel_link_loss` | 605 | GATE | G-C21 |   |
| arb-45 | `test_image_ack_skipped_if_stealth_is_on_when_it_fires` | 619 | GATE | G-C21 |   |
| arb-46 | `test_cloud_write_expires_the_download_cache` | 626 | SCN | CL-04 |   |
| arb-47 | `test_download_busy_answer_to_the_clouds_request_is_not_foreign` | 638 | DROP | AR-48 | A 25 goes to the session holder and is not forwarded (LS-15). |
| arb-48 | `test_b0_35_many_indexes_all_go_up` | 685 | VEC | `arb_is_reply` |   |
| arb-49 | `test_b0_35_reply_for_an_index_not_asked_for_stays_local` | 691 | SCN | LS-28 |   |
| arb-50 | `test_b0_35_code_indexes_go_up_only_when_the_cloud_listed_them` | 696 | GATE | G-C13 | The expected result is the Python's. R-06 was answered B on 17 Dec 2026, so it does not change. |
| arb-51 | `test_b0_42_table_range_and_list` | 703 | VEC | `arb_is_reply` |   |
| arb-52 | `test_b0_ask_list_only_the_sub_commands_it_asks_for` | 709 | VEC | `arb_is_reply` |   |
| arb-53 | `test_busy_while_a_cloud_request_is_open_or_queued` | 717 | SCN | LS-14 | Specification only. The `busy` call is dropped (AR-39), so nothing can be recorded from it. What it asserts holds: no session while a cloud request is in flight or queued. |
| arb-54 | `test_busy_while_the_gate_timer_is_pending` | 730 | SCN | LS-08 | Specification only, as arb-53. |
| arb-55 | `test_busy_while_a_cloud_image_window_is_open` | 737 | SCN | LS-18 | Specification only, as arb-53. |
| arb-56 | `test_busy_during_a_real_cloud_download_cycle_until_its_0f` | 744 | SCN | LS-15 | Specification only, as arb-53. |
| arb-57 | `test_busy_during_a_download_cycle_served_from_cache` | 755 | DROP | AR-39 | A cycle from cache takes no mode. G-C20 covers the risk. |
| arb-58 | `test_download_cycle_busy_lapses_without_a_0f` | 772 | SCN | LS-15 | Specification only, as arb-53. |
| arb-59 | `test_cached_cycle_busy_lapses_when_the_cloud_abandons_it` | 782 | DROP | AR-39 | A cycle from cache takes no mode, so there is nothing to lapse. |
| arb-60 | `test_hold_keeps_cloud_requests_queued_until_release` | 795 | SCN | LS-14 |   |
| arb-61 | `test_hold_release_drops_requests_older_than_max_defer` | 805 | SCN | LS-14 |   |
| arb-62 | `test_held_uplink_ignores_the_other_masters_download_and_forwards_nothing` | 815 | SCN | LS-28 |   |
| arb-63 | `test_foreign_download_keeps_the_download_cache` | 827 | SCN | CL-04 | The master's own download keeps the cache. |
| arb-64 | `test_expire_download_cache_is_public` | 840 | SCN | CL-04 |   |
| arb-65 | `test_cloud_arm_waits_while_ha_sends_a_command` | 852 | SCN | LS-05 |   |
| arb-66 | `test_cloud_read_does_not_wait_for_ha_commands` | 863 | SCN | LS-05 |   |
| arb-67 | `test_cloud_arm_behind_a_long_ha_command_is_dropped_after_max_defer` | 869 | SCN | LS-04 |   |
| arb-68 | `test_cache_expiry_inside_a_cached_cycle_keeps_the_rest_of_it_off_the_panel` | 877 | GATE | G-C20 |   |
| arb-69 | `test_a_late_reply_just_after_a_hold_is_not_taken_for_a_foreign_download` | 903 | SCN | LS-07 |   |
| arb-70 | `test_a_foreign_download_after_the_hold_grace_still_triggers_stealth` | 914 | DROP | AR-48 |   |
| upl-01 | `test_a2_poll_reaches_panel_and_a5_reaches_cloud` | 59 | SCN | LS-01 | End to end with the mock cloud and the mock panel. |
| upl-02 | `test_cloud_acks_never_written_to_serial` | 84 | GATE | G-C16 |   |
| upl-03 | `test_dry_run_writes_acks_and_forwards_nothing` | 95 | SCN | CL-10 |   |
| upl-04 | `test_cloud_resend_is_reacked_but_written_once` | 107 | SCN | CL-02 |   |
| upl-05 | `test_resend_after_unanswered_request_is_written_again` | 116 | SCN | CL-02 |   |
| upl-06 | `test_queued_request_not_acked_and_dropped_when_cloud_link_goes` | 124 | SCN | CL-03 |   |
| upl-07 | `test_window_closes_and_unsolicited_not_forwarded` | 143 | SCN | LS-07 | A frame after the window is not forwarded. |
| upl-08 | `test_unsolicited_class_forwarded_when_configured` | 154 | SCN | CL-11 |   |
| upl-09 | `test_cloud_disconnect_is_acked_then_closed_and_reconnects` | 164 | SCN | CL-06 | Also gate G-C17. |
| upl-10 | `test_no_ack_from_cloud_resends_then_drops` | 186 | SCN | CL-05 |   |
| upl-11 | `test_stealth_on_download_traffic_and_resume` | 196 | DROP | AR-48 | Replaced by LS-20. |
| upl-12 | `test_manual_stealth_blocks_reconnect` | 209 | SCN | LS-20 |   |
| upl-13 | `test_stop_is_clean_while_connected` | 220 | SCN | BR-20 | Park. |
| upl-14 | `test_update_php_poll_then_connect` | 241 | DROP | SE-12 | The GET poll path is not ported. |
| upl-15 | `test_stealth_ends_after_idle_without_exit_frame` | 258 | DROP | AR-50 |   |
| upl-16 | `test_rx_watchdog_closes_silent_link` | 268 | SCN | CL-08 |   |
| upl-17 | `test_keepalive_when_idle` | 276 | SCN | CL-08 |   |
| upl-18 | `test_cloud_link_held_down_while_panel_link_down` | 283 | SCN | CL-07 |   |
| upl-19 | `test_info_logs_mask_the_panel_id_and_update_replies_are_debug` | 293 | GATE | G-C19 |   |
| ses-01 | `test_duplicate_ack_of_retransmitted_id_does_not_clear_another_bba` | 43 | SCN | CL-05 |   |
| ses-02 | `test_ack_with_unknown_later_id_still_clears_oldest` | 71 | SCN | CL-05 |   |
| ses-03 | `test_poll_delay_is_clamped` | 90 | DROP | SE-12 |   |
| ses-04 | `test_bad_ka_time_does_not_hot_loop_or_stall` | 115 | DROP | SE-12 |   |
| ses-05 | `test_stop_does_not_wait_for_a_hung_update_fetch` | 128 | DROP | SE-12 |   |
| ses-06 | `test_stop_survives_a_failed_task` | 142 | DROP | SE-09 | asyncio task handling. |
| ses-07 | `test_esp_flapping_does_not_bypass_cloud_backoff` | 154 | SCN | CL-07 |   |
| ses-08 | `test_esp_up_longer_than_resume_delay_still_keeps_the_cloud_backoff` | 178 | SCN | CL-07 |   |
| ses-09 | `test_esp_blip_does_not_cut_cloud_disconnect_backoff_short` | 204 | SCN | CL-07 |   |
| ses-10 | `test_resume_waits_for_the_panel_link_to_settle` | 234 | SCN | CL-07 |   |
| ses-11 | `test_pause_during_update_poll_does_not_dial` | 258 | DROP | SE-12 |   |
| ses-12 | `test_cloud_requested_disconnect_reconnects_after_ten_seconds` | 294 | SCN | CL-06 |   |
| ses-13 | `test_a_served_poll_resets_a_grown_backoff` | 368 | SCN | CL-06 |   |
| ses-14 | `test_a_cloud_that_hangs_up_without_a_request_backs_off` | 379 | SCN | CL-06 |   |
| ses-15 | `test_no_ack_and_nak_do_not_reset_the_backoff` | 388 | VEC | `sess_delays` |   |
| ses-16 | `test_default_backoff_max_is_five_minutes` | 394 | UNIT |   | Constant check. |
| ses-17 | `test_debug_raw_frames_mask_the_panel_id` | 398 | GATE | G-C19 |   |
| flm-01 | `test_assembler_rebuilds_an_image_from_header_and_data_chunks` | 52 | VEC | `film_assembler` |   |
| flm-02 | `test_assembler_marks_the_audio_clip` | 61 | VEC | `film_assembler` |   |
| flm-03 | `test_out_of_sequence_chunk_drops_the_image_and_a_resend_assembles` | 67 | VEC | `film_assembler` |   |
| flm-04 | `test_an_image_failing_its_header_crc_is_not_returned` | 76 | VEC | `film_assembler` | The firmware adds the resend request (FS-04). |
| flm-05 | `test_oversized_chunk_drops_the_image` | 83 | VEC | `film_assembler` |   |
| flm-06 | `test_camera_is_the_bcd_zone_byte_in_decimal` | 94 | VEC | `film_camera` |   |
| flm-07 | `test_film_body_matches_the_proven_format` | 101 | VEC | `film_body` |   |
| flm-08 | `test_uploader_posts_each_file_with_index_and_files_count` | 161 | SCN | FS-20 | The count now comes from the header, not from the number of files held. |
| flm-09 | `test_uploader_retries_a_failed_post_once` | 188 | SCN | FS-07 |   |
| flm-10 | `test_uploader_retry_succeeds` | 202 | SCN | FS-07 |   |
| flm-11 | `test_uploader_stops_the_film_on_no_open_task` | 214 | SCN | FS-08 |   |
| flm-12 | `test_submit_runs_in_the_background_and_stop_cancels` | 228 | DROP | FI-10 | asyncio task handling. Park is BR-20. |
| flm-13 | `test_submit_never_raises` | 249 | UNIT |   | A zone byte that is not BCD is refused. |
| flm-14 | `test_cloud_capture_is_uploaded_when_the_last_file_arrives` | 292 | SCN | FS-02 | Changed on purpose: posted per file, not at the end. |
| flm-15 | `test_a_resent_last_file_does_not_start_a_second_film` | 300 | SCN | FS-03 |   |
| flm-16 | `test_same_uid_after_the_window_closed_is_a_new_film` | 307 | SCN | FS-13 |   |
| flm-17 | `test_two_films_are_uploaded_one_after_the_other` | 321 | SCN | FS-14 |   |
| flm-18 | `test_partial_capture_is_uploaded_when_the_image_window_closes` | 335 | SCN | FS-05 | Changed on purpose: the files that arrived were already posted. |
| flm-19 | `test_a_new_capture_uid_closes_the_previous_one` | 346 | SCN | FS-13 |   |
| flm-20 | `test_images_ha_asked_for_are_not_uploaded` | 353 | SCN | FS-12 | Still not posted to the cloud. Now acknowledged and offered to Home Assistant. |
| flm-21 | `test_no_upload_when_images_are_off` | 363 | SCN | FS-19 | Also gate G-C23. |
| flm-22 | `test_a_failing_uploader_never_reaches_the_arbiter` | 370 | UNIT |   | An uploader fault cannot reach the scheduler: there are no exceptions. |
| flm-23 | `test_end_to_end_arbiter_to_fake_pir_film` | 378 | SCN | FS-20 |   |
| flm-24 | `test_film_url_comes_from_the_cloud_host` | 403 | HA |   | The URL is built from the YAML cloud host. |
| flm-25 | `test_uplink_uploads_only_with_the_images_option` | 409 | HA |   | Option wiring. |
| ka-01 | `test_body_has_every_field_in_the_live_order_and_a_fresh_token` | 81 | VEC | `ka_body` |   |
| ka-02 | `test_interval_from_ka_time_is_clamped` | 100 | VEC | `ka_interval` |   |
| ka-03 | `test_connect_command_is_recognised` | 104 | VEC | `ka_interval` |   |
| ka-04 | `test_certificate_is_not_verified_by_default` | 109 | UNIT |   | Build option: no certificate check. |
| ka-05 | `test_poll_posts_the_body_and_records_the_reply` | 118 | SCN | CL-09 |   |
| ka-06 | `test_chunked_reply_is_read` | 138 | UNIT |   | Chunked reply parser. |
| ka-07 | `test_run_polls_again_after_ka_time_with_a_new_token` | 147 | SCN | CL-09 |   |
| ka-08 | `test_failures_never_raise_and_warn_only_after_n_in_a_row` | 165 | SCN | CL-09 |   |
| ka-09 | `test_success_resets_the_failure_count` | 196 | SCN | CL-09 |   |
| ka-10 | `test_stop_during_a_slow_poll_leaves_no_task` | 209 | DROP | KA-09 | asyncio task handling. Park is BR-20. |
| ka-11 | `test_uplink_url_comes_from_the_cloud_host` | 232 | HA |   |   |
| ka-12 | `test_uplink_polls_update_php_and_shows_the_last_keepalive` | 237 | HA |   | Sensor in Phase 6. |
| ka-13 | `test_keepalive_runs_while_the_cloud_link_is_paused` | 266 | SCN | CL-09 | The keep-alive runs while the 5001 link is paused. See R-15. |
| ka-14 | `test_cancelled_supervisor_takes_the_keepalive_with_it` | 285 | DROP | KA-09 |   |
| ka-15 | `test_docs_mention_the_keepalive` | 305 | DROP | KA-09 | A test of the Python tree's documentation. |
| mgr-01 | `test_production_engine_options_are_the_live_ones` | 187 | UNIT |   | Constant check against T-E03 and T-E04. |
| mgr-02 | `test_manager_uses_no_private_engine_attributes` | 196 | DROP | MG-38 | A test of Python encapsulation. |
| mgr-03 | `test_routine_refresh_sends_no_download_session` | 206 | SCN | CE | Also gate G-K11. |
| mgr-04 | `test_first_automatic_refresh_reads_reed_switches_in_one_session` | 228 | SCN | CE | Also gate G-K11. |
| mgr-05 | `test_requested_refresh_may_open_sessions` | 263 | SCN | CE |   |
| mgr-06 | `test_refresh_button_and_service_are_requests` | 277 | HA |   |   |
| mgr-07 | `test_busy_b0_reads_fail_the_routine_refresh` | 284 | SCN | CE |   |
| mgr-08 | `test_a_failed_session_pass_uses_up_the_budget` | 307 | GATE | G-K11 |   |
| mgr-09 | `test_session_pass_is_capped_and_reads_what_was_put_off_first` | 320 | SCN | CE |   |
| mgr-10 | `test_set_by_option_label` | 351 | SCN | CE | Also gate G-K17. |
| mgr-11 | `test_settle_wait_after_an_own_session` | 364 | SCN | LS-12 |   |
| mgr-12 | `test_installer_mode_reported_late_after_our_session_is_retried` | 374 | SCN | LS-12 |   |
| mgr-13 | `test_a_second_operation_waits_out_installer_mode_from_our_session` | 387 | SCN | LS-12 |   |
| mgr-14 | `test_settle_wait_gives_up_and_the_guard_refuses` | 401 | SCN | LS-12 |   |
| mgr-15 | `test_guard_refuses_when_armed` | 413 | GATE | G-K01g |   |
| mgr-16 | `test_guard_fails_closed_on_unexpected_coordinator_shapes` | 426 | GATE | G-K01j |   |
| mgr-17 | `test_enrol_reports_incomplete_when_a_later_step_is_refused` | 452 | SCN | CE | The panel is armed between two steps. |
| mgr-18 | `test_remove_deletes_the_ha_sensor_only_when_something_was_removed` | 472 | HA |   |   |
| mgr-19 | `test_leak_check_finds_the_encodings` | 486 | UNIT |   | Becomes a self-test of the leak check. |
| mgr-20 | `test_nothing_logged_or_returned_holds_the_download_code` | 504 | GATE | G-K18 |   |
| mgr-21 | `test_guard_refuses_modes_other_than_powerlink_and_standard_plus` | 539 | GATE | G-K01e |   |
| mgr-22 | `test_guard_allows_standard_plus` | 547 | GATE | G-K01e | The allowed case. |
| mgr-23 | `test_guard_fails_closed_when_a_private_attribute_is_missing` | 570 | SCN | LS-33 | Specification only. The private-attribute reads go (MG-17). "Unknown means refuse" stays, as G-K01j and G-N05. |
| mgr-24 | `test_guard_refuses_without_a_running_protocol` | 585 | GATE | G-K01c |   |
| mgr-25 | `test_guard_refuses_while_pyvisonic_has_work_in_flight` | 594 | DROP | MG-21 | Need shown by LS-09. |
| mgr-26 | `test_guard_waits_out_a_short_burst_of_pyvisonic_traffic` | 619 | DROP | MG-21 |   |
| mgr-27 | `test_no_engine_without_the_session_guard` | 634 | DROP | MG-38 | In C++ the engine cannot be built without the scheduler. |
| mgr-28 | `test_the_download_code_pyvisonic_holds_is_used` | 654 | DROP | MG-39 |   |
| mgr-29 | `test_an_untrusted_pyvisonic_code_is_not_used` | 668 | DROP | MG-39 |   |
| mgr-30 | `test_a_malformed_pyvisonic_code_refuses` | 675 | DROP | MG-39 |   |
| mgr-31 | `test_settle_wait_holds_no_link` | 685 | SCN | LS-13 |   |
| mgr-32 | `test_settle_wait_ends_at_once_when_stopping` | 720 | SCN | LS-13 |   |
| mgr-33 | `test_set_of_a_session_setting_gets_the_long_timeout_and_no_session_reread` | 736 | SCN | CE |   |
| mgr-34 | `test_session_only_setting_is_given_up_after_three_failed_passes` | 762 | GATE | G-K11 |   |
| mgr-35 | `test_failed_pass_count_resets_on_success` | 780 | SCN | CE |   |
| mgr-36 | `test_reed_switch_stays_enabled_by_default` | 795 | HA |   |   |
| mgr-37 | `test_lock_is_held_after_an_own_session_until_installer_mode_ends` | 800 | SCN | LS-11 |   |
| mgr-38 | `test_lock_hold_after_a_session_is_capped` | 830 | SCN | LS-11 |   |
| mgr-39 | `test_seeded_device_class_follows_the_coordinator` | 838 | DROP | MG-28 |   |
| mgr-40 | `test_a_class_change_from_the_coordinator_notifies_the_entities` | 852 | DROP | MG-28 |   |
| mgr-41 | `test_a_record_read_from_the_panel_beats_the_seed` | 868 | DROP | MG-28 |   |
| mgr-42 | `test_bytes_settings_are_read_only` | 879 | GATE | G-K04 |   |
| mgr-43 | `test_a_busy_cloud_uplink_refuses_the_attempt` | 918 | SCN | LS-14 | Specification only. The uplink `busy` check goes (MG-19). The attempt now waits for the cloud's request and does not fail at once. |
| mgr-44 | `test_the_cloud_uplink_is_held_for_each_attempt` | 927 | DROP | MG-19 | Need shown by LS-09. |
| mgr-45 | `test_b0_reads_leave_the_uplink_download_cache_alone` | 938 | SCN | CL-04 |   |
| mgr-46 | `test_a_b0_write_expires_the_uplink_download_cache_once` | 947 | SCN | CL-04 |   |
| mgr-47 | `test_a_download_session_expires_the_uplink_download_cache` | 958 | SCN | CL-04 |   |
| mgr-48 | `test_the_cloud_uplink_stays_held_until_installer_mode_ends` | 965 | SCN | LS-11 |   |
| mgr-49 | `test_an_uplink_whose_busy_check_fails_counts_as_busy` | 975 | DROP | MG-19 |   |
| mgr-50 | `test_no_manager_while_panel_configuration_is_off` | 992 | GATE | G-K12 |   |
| mgr-51 | `test_the_busy_condition_is_logged_at_debug` | 1012 | DROP | MG-21 |   |
| eng-01 | `test_identify_logs_in_once_and_caches` | 167 | SCN | CE |   |
| eng-02 | `test_identify_unknown_panel` | 179 | SCN | CE |   |
| eng-03 | `test_a_known_panel_needs_no_login` | 190 | SCN | CE |   |
| eng-04 | `test_a_broken_chain_of_maps_is_an_unknown_panel` | 205 | UNIT |   | Build check in the map generator. |
| eng-05 | `test_key_methods_identify_lazily` | 211 | SCN | CE |   |
| eng-06 | `test_read_is_one_session_with_one_command` | 221 | SCN | CE | Also LS-09. |
| eng-07 | `test_read_splits_above_0xb0_into_one_session_per_chunk` | 231 | SCN | CE |   |
| eng-08 | `test_read_ignores_3f_frames_for_other_addresses` | 244 | SCN | CE | The reference has no pure function for this match, so there is no vector family. It was `cfg_match`. |
| eng-09 | `test_read_refuses_sensitive_ranges` | 254 | GATE | G-K02 |   |
| eng-10 | `test_write_is_acked_in_session_and_read_back` | 268 | SCN | CE |   |
| eng-11 | `test_write_refuses_sensitive_and_unmapped` | 281 | GATE | G-K02 |   |
| eng-12 | `test_write_verify_failure` | 298 | SCN | CE | Gate G-K06. |
| eng-13 | `test_write_outside_a_session_is_a_failed_attempt` | 307 | SCN | CE | The mock panel ends the session after the login. |
| eng-14 | `test_dropped_login_replies_are_retried_with_backoff` | 323 | SCN | LS-10 |   |
| eng-15 | `test_four_failed_attempts_raise_panel_busy` | 337 | SCN | LS-10 |   |
| eng-16 | `test_a_stolen_session_is_retried` | 348 | SCN | CE |   |
| eng-17 | `test_busy_replies_are_retried` | 359 | SCN | CE |   |
| eng-18 | `test_noise_around_every_reply_changes_nothing` | 370 | SCN | CE | "Noise" becomes unsolicited panel frames. |
| eng-19 | `test_armed_panel_denies_at_once` | 385 | GATE | G-K13 |   |
| eng-20 | `test_a_refused_connection_is_reported_as_such` | 395 | DROP | EN-08 | A refused TCP connection cannot occur. |
| eng-21 | `test_download_code_is_read_once_from_0x20e` | 409 | DROP | EN-12 | The code is a build secret. |
| eng-22 | `test_download_code_from_the_caller` | 421 | DROP | EN-12 |   |
| eng-23 | `test_wrong_download_code_is_denied_without_retry` | 434 | GATE | G-K13 |   |
| eng-24 | `test_index_read_and_write_need_no_session` | 451 | SCN | CE |   |
| eng-25 | `test_table_read_and_write_need_no_session` | 465 | SCN | CE |   |
| eng-26 | `test_b0_busy_and_lost_replies_are_retried` | 481 | SCN | CE |   |
| eng-27 | `test_b0_write_is_sent_again_when_the_ack_is_lost` | 497 | SCN | CE |   |
| eng-28 | `test_b0_write_verify_failure` | 506 | SCN | CE | Gate G-K06. |
| eng-29 | `test_b0_reply_must_match_table_and_range` | 518 | SCN | CE | As eng-08. |
| eng-30 | `test_code_indexes_are_refused_outright` | 528 | GATE | G-K02 |   |
| eng-31 | `test_get_refuses_codes` | 546 | GATE | G-K02 |   |
| eng-32 | `test_get_many_batches_and_never_reads_a_sensitive_byte` | 560 | GATE | G-K03 |   |
| eng-33 | `test_get_many_groups_table_settings_into_one_range_read` | 586 | SCN | CE |   |
| eng-34 | `test_b0_read_falls_back_to_a_session` | 607 | SCN | CE |   |
| eng-35 | `test_set_zone_chime_performs_no_login` | 617 | SCN | CE |   |
| eng-36 | `test_set_bits_is_read_modify_write_in_sessions` | 644 | SCN | CE |   |
| eng-37 | `test_set_refuses_codes_and_bad_values` | 661 | GATE | G-K17, G-K15 |   |
| eng-38 | `test_set_verify_failure` | 686 | SCN | CE | Gate G-K06. |
| eng-39 | `test_without_an_index_map_everything_goes_by_session` | 702 | SCN | CE |   |
| eng-40 | `test_unverified_indexes_are_not_trusted_by_default` | 712 | SCN | CE |   |
| eng-41 | `test_zone_snapshot` | 725 | SCN | CE |   |
| eng-42 | `test_zone_snapshot_of_an_empty_zone` | 754 | SCN | CE |   |
| eng-43 | `test_enrol_then_restore_the_zone` | 763 | SCN | CE |   |
| eng-44 | `test_enrol_accepts_seven_digits_and_checks_its_arguments` | 789 | SCN | CE |   |
| eng-45 | `test_enrol_refuses_an_occupied_zone` | 809 | GATE | G-K16 |   |
| eng-46 | `test_an_ignored_enrol_is_sent_again` | 818 | SCN | CE |   |
| eng-47 | `test_enrol_is_judged_by_the_record_not_by_the_ack_form` | 829 | SCN | CE |   |
| eng-48 | `test_enrol_is_not_sent_twice_when_the_link_drops_after_it` | 840 | GATE | G-K07 |   |
| eng-49 | `test_enrol_without_effect` | 854 | SCN | CE |   |
| eng-50 | `test_enrol_reports_what_was_done_when_a_later_step_fails` | 865 | SCN | CE |   |
| eng-51 | `test_remove_returns_what_was_removed` | 876 | SCN | CE |   |
| eng-52 | `test_remove_other_device_kinds` | 910 | SCN | CE |   |
| eng-53 | `test_remove_of_an_empty_slot_sends_nothing` | 922 | SCN | CE |   |
| eng-54 | `test_a_delete_without_effect` | 934 | SCN | CE |   |
| eng-55 | `test_set_partitions_primitive` | 944 | SCN | CE |   |
| eng-56 | `test_dump_leaves_the_codes_out` | 958 | DROP | MG-50 | Plan, "Not doing": a settings dump. |
| eng-57 | `test_dump_with_codes_only_when_asked` | 982 | DROP | MG-50 | The firmware has no "allow sensitive" argument at all. |
| eng-58 | `test_the_download_code_never_reaches_the_log` | 992 | GATE | G-K18 |   |
| eng-59 | `test_eeprom_data_is_masked_until_the_map_is_known` | 1018 | GATE | G-K18 |   |
| eng-60 | `test_queued_operations_run_one_after_the_other` | 1030 | SCN | LS-09 | One operation at a time. |
| eng-61 | `test_guard_is_entered_once_per_attempt_and_not_held_while_waiting` | 1060 | SCN | LS-32 |   |
| eng-62 | `test_what_the_guard_raises_ends_the_operation` | 1081 | SCN | LS-12 | A refusal ends the operation and nothing is sent. |
| eng-63 | `test_a_cancelled_operation_logs_out` | 1111 | SCN | LS-10 |   |
| eng-64 | `test_stats_and_close` | 1132 | UNIT |   |   |
| eng-65 | `test_fake_panel_builds_the_replies_the_real_panel_sent` | 1150 | MOCK |   |   |
| eng-66 | `test_index_map_matches_the_settings_map` | 1165 | UNIT |   | Build check in the map generator. |
| eng-67 | `test_engine_imports_only_the_standard_library` | 1179 | DROP | EN-05 | The matching rule is the build layout: the core includes no ESPHome header. |
| eng-68 | `test_guard_busy_is_a_failed_attempt_then_panel_busy` | 1210 | SCN | LS-12 |   |
| eng-69 | `test_b0_checks_the_line_again_inside_the_guard` | 1238 | SCN | LS-08 |   |
| eng-70 | `test_settle_runs_before_the_link_opens_after_the_gap` | 1263 | SCN | LS-13 |   |
| eng-71 | `test_device_read_back_is_one_attempt_inside_the_outer_loop` | 1300 | GATE | G-K07 |   |
| eng-72 | `test_raw_write_read_back_is_one_attempt_and_the_write_is_not_sent_again` | 1320 | SCN | CE |   |
| eng-73 | `test_no_raw_read_of_the_download_code` | 1342 | GATE | G-K05 |   |
| eng-74 | `test_sensitive_indexes_match_the_cloud_uplink_when_present` | 1359 | UNIT |   | One table in the firmware, so the two cannot differ. |
| prod-01 | `test_fake_drops_a_command_glued_to_the_login_reply` | 135 | MOCK |   | Also an engine scenario. |
| prod-02 | `test_command_delay_is_waited_on_the_injected_sleep` | 147 | SCN | CE | Pins T-E04. |
| prod-03 | `test_glued_check_does_not_depend_on_real_time` | 156 | MOCK |   |   |
| prod-04 | `test_fake_glue_window_is_a_knob` | 178 | MOCK |   |   |
| prod-05 | `test_fake_refuses_a_login_too_soon_after_a_session` | 186 | SCN | LS-08 |   |
| prod-06 | `test_not_ready_info_has_status_seven` | 199 | MOCK |   |   |
| prod-07 | `test_fake_ignores_a_command_after_a_not_ready_login` | 203 | MOCK |   | Gate G-K14. |
| prod-08 | `test_fake_answers_b0_busy_after_a_session` | 227 | MOCK |   |   |
| prod-09 | `test_fake_answers_the_identity_and_code_indexes` | 239 | MOCK |   |   |
| prod-10 | `test_fake_identity_index_is_a_knob` | 248 | GATE | G-K05 |   |
| prod-11 | `test_download_code_given_by_the_caller_needs_no_read` | 259 | SCN | CE |   |
| prod-12 | `test_production_identify_and_b0_get_need_no_session` | 270 | SCN | CE |   |
| prod-13 | `test_production_b0_set` | 281 | SCN | CE |   |
| prod-14 | `test_production_raw_read_and_write_keep_the_gap` | 291 | SCN | LS-08 |   |
| prod-15 | `test_production_enrol_and_remove` | 312 | SCN | CE |   |
| prod-16 | `test_production_read_settings_without_a_session` | 329 | SCN | CE |   |
| prod-17 | `test_busy_b0_does_not_fall_back_to_a_session_when_sessions_are_off` | 339 | SCN | CE |   |
| prod-18 | `test_merge_gap_reads_sparse_zones_in_one_session` | 349 | SCN | CE |   |
| prod-19 | `test_plan_reads_needs_the_map` | 362 | UNIT |   |   |
| prod-20 | `test_production_flows_with_other_masters_on_the_line` | 369 | DROP | EN-02 | No other master. Replaced by an engine scenario with unsolicited panel frames. |
| prod-21 | `test_production_session_stolen_by_another_master` | 380 | SCN | CE | The panel ends the session early. |

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No class, line range or line count of sections 1 to 3 was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Vector family names | `classify`, `is_reply`, `b0_match`, `synth_ack`, `canonical_ack`, `f4_acks`, `f4_assemble`, `backoff`, `ka_reply`, `camera_number` | `arb_classify`, `arb_is_reply` (it carries both `is_reply` and the B0 match), `sess_payload`, `arb_canonical_ack`, `arb_image_acks`, `film_assembler`, `sess_delays`, `ka_interval`, `film_camera` | the exporter is built and its 76 families are committed under these names (`tests/vectors/MANIFEST.jsonl`) |
| `cfg_match` (eng-08, eng-29) | VEC | SCN, in the config engine's set | the reference has no pure function for that match, so no vector can be exported |
| arb-36, arb-37, arb-38 | GATE (G-C04, G-C02, G-C04) | VEC, `arb_classify`. The vectors drive the gate's test | these three tests call the pure classifier only. The gates still list them as their Python tests |
| arb-53, arb-54, arb-55, arb-56, arb-58, mgr-23, mgr-43 | DROP, with the note "the need is shown by LS-nn" | SCN with that scenario as target, marked "Specification only" | `line-scheduler.md` section 12 already listed each as the specification of that scenario, and `test-triage.md` had them as SCENARIO |
| Fate counts | SCN 149, GATE 45, VEC 21, DROP 50 | SCN 158, GATE 42, VEC 22, DROP 43. The total stays 292 | the twelve rows above |
| AR-42 and its fields | KEEP | SUCCESSOR: redesigned in Phase 4 | ruling R-34 |
| Rows by ruling | `arbiter.py` 28 KEEP, 15 SUCCESSOR | 27 KEEP, 16 SUCCESSOR | AR-42 |
| MG-60 | park hook in "`boot-recovery.md` section 6" | section 7 | section 6 there is access denied. Park is section 7 |

### After the design answers, 17 Dec 2026

No fate and no count changed.

| Where | Before | Now | Why |
|---|---|---|---|
| AR-23 | "Changed by S6: see gate G-C13 and `open-rulings.md` R-06" | kept as it is | R-06 answered B: the cloud is sent what it asks for |
| arb-50 | "The expected result changes under S6. See R-06" | the Python's expectation stands | the same |
| MG-39 and EN-12, read with this note | the download code is a build secret | so is the user code now (`panel.user_code`). Neither row changes | R-03 answered |

### After the closure packages, 17 Dec 2026

No fate and no count changed.

| Where | Before | Now | Why |
|---|---|---|---|
| ES-01, successor | "The master's silence rule (D1-3.6.3)" | the master's verdict, which is the PowerLink-lost rule in PowerLink and the silence rule elsewhere | erratum E-14 in `reachability-crosscheck.md` |

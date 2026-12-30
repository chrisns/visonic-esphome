# Index: the frozen names of the design

Written in the consolidation pass at the end of Phase 1, 17 Dec 2026, and kept up to date since.
Seven packages wrote the design documents in parallel. This file is the one registry of the
names they share: which document defines each name, and what it stands for in one line. The
defining document has the detail and wins if the two ever differ.

Sections 13 onwards are logs: what each later pass added, changed or retired. Section 16 lists
every retired name. The tables of sections 1 to 11 carry the current values.

## 0. The rule: names are frozen

From this pass on, every name in sections 2 to 12 and in section 17 is frozen. So is every
name that section 19 adds.

1. **A name means one thing.** An id is never given to a second thing, and a retired id is
   never used again. A new thing takes the next free number in its family.
2. **A name is spelt one way.** Use it exactly as the table here has it, in documents, code,
   tests, fixtures and YAML.
3. **A change is made in four steps, in one commit.**
   1. Change the defining document, the one named at the top of the table.
   2. Add a row to the "Changed in consolidation" table at the end of that document (or to a
      "Changed since the freeze" table below it) with the old name or value, the new one and
      the reason. The old value stays visible.
   3. Change the row of this index by hand to match. Sections 2 to 11 were copied from the
      defining documents in the consolidation pass. No generator for them is kept in the repo.
   4. Search `docs/`, `components/`, `tests/`, `tools/` and `bench/` for the old name and
      change every use.
4. **Some names can never change once firmware with them has been flashed.** An entity's
   compiled name is its unique id in Home Assistant (`ha-surface.md` section 1). A store
   record's key and size are fixed for life (`core-contracts.md` section 9). An action name is
   in the user's automations. After cutover these change only with a migration.
5. **Two documents are generated and are never edited by hand**: `test-triage.md` and
   `vector-format.md`. Change `tools/exporter` and run it. `tools/exporter/check.py` fails when
   either is stale. The behaviour tables inside `mock-panel.md` (between its table markers) and
   `mock-cloud.md` (section 4) are printed from code and checked by self-tests.
6. **A provisional value is marked so where it is stated**, and the ruling or question that
   decides it is named. When it is settled, the change follows rule 3.
7. **Order of authority** when two sources differ: the safety invariants of `safety-gates.md`
   section 0, then the defining document, then this index.

## 1. Namespaces: which ids are global and which are local

Several documents number their own rows with the same letters. This table says how each id is
written so that it cannot be taken for another.

**Global.** A bare id is enough anywhere in the repo.

| Written | What | Defined in |
|---|---|---|
| S1 to S12 | safety invariants | `safety-gates.md` section 0 |
| G-C01, G-K01a, G-H01, G-N01 and so on | gates | `safety-gates.md` sections 1 to 4 |
| T-A01, T-S01, T-K01, T-U01, T-F01, T-E01, T-M01, T-P01, T-B01, T-N01, T-H01 and so on | timing rows | `timing-contract.md` |
| `kLoginBudgetCap` and the like | timing constants, and the YAML keys made from them | `timing-contract.md` |
| X-1 to X-9 (with a hyphen) | conflicts between this port's constants and pyvisonic's | `timing-contract.md` section 7 |
| D1-3.1.1 and the like | a row of section 3 of the D1 report | `timing-contract.md` section 0 |
| R-01 to R-48 (with a hyphen, two digits) | open rulings | `open-rulings.md` |
| Q1 to Q20 | design questions on the Home Assistant surface | `ha-open-questions.md` |
| LS-, CL-, FS-, BR-, MO- and two digits, and CE | scenarios | section 6 |
| U1 to U15 | what only the real cloud and panel can prove about captures | `film-streaming.md` section 12 |
| AR-, MG-, SE-, KA-, FI-, TR-, ES-, EN- and two digits | mechanisms of the Python that were triaged | `arbiter-manager-triage.md` sections 1 to 9 |
| arb-, upl-, ses-, flm-, ka-, mgr-, eng-, prod- and two digits | Python test functions | `arbiter-manager-triage.md` section 10 |
| a vector family name such as `arb_classify` | section 7 | `vector-format.md` |
| a behaviour key with a dot such as `film.repost` | behaviours of the mock cloud | `mock-cloud.md` section 4 |

**Local.** The id is only unique inside its own document. In any other document it is written
with the document, or with the word in the last column.

Some sources below are not published: the Phase 0 spike and research reports (`docs/phase0/`,
spikes A to E, reports D1 and D2, capture inventory G, the G0 go/no-go), the reviews
(`docs/reviews/`), the project plan, `open-rulings.md`, the Home Assistant migration notes
(`ha-migration-map.md`, `ha-open-questions.md`, `ha-platform-triage.md`) and the dated phase,
probe and measurement reports, and the working notes of the reference tree (`SPEC.md`,
`LIVE-TEST-2026-12-17.md`, `IMAGES-EVENTS-PLAN.md`). Their ids are still used in this tree, so
the rows stay.

| Document | Its local ids | Written elsewhere as |
|---|---|---|
| `yaml-schema.md` | build rules R1 to R22 (no hyphen) | "rule R3 of `yaml-schema.md`" |
| `safety-gates.md` | build checks a to m | "check m" |
| `boot-recovery.md` | boot steps B1 to B13, recovery rows R1 to R25, park steps P1 to P7 | "`boot-recovery.md` step B4", "`boot-recovery.md` row R9" |
| `mock-panel.md` | behaviours S01 to S20, L01 to L11, R01 to R07, P01 to P03, D01 to D15, I01 to I14, F01 to F16 (two digits, no hyphen): 86 in all. Evidence keys N1 to N14 | "`mock-panel.md` I05", "the mock's rule R02". The same ids are in `tools/mock_panel/registry.py` and in the `leans_on` header of every trace |
| `parity.md` | windows T1 to T19, differences D1 to D18, knife-edges K1 to K10, strict-rule breaks F1 to F7 | "`parity.md` D7", "`parity.md` F4" |
| `reachability-crosscheck.md` | exercised-but-dropped items X1 to X11 (no hyphen), errata E-01 to E-14 | "X5 of the cross-check", "erratum E-02" |
| `ha-migration-map.md`, from the census | E1 to E9, A1 to A14, S1 to S7, V1 to V3, C1 to C13, losses L1 to L13, package pieces P1 to P17 | "loss L4", "piece P4", "census row A9" |
| `film-streaming.md` | lost-file options A, B, C | "option B of R-09" |
| `docs/phase0/` | the reports A, B1, B2, C, D1, D2, E, G, MAP and their own finding numbers | "D1 section 4.7", "D2 F12", "B2 D11" |
| `docs/reviews/phase1/` | each review numbers its own findings, and `design.md` its sequences S-1 to S-14 | "design review, finding 7", "security review, finding B1", "sequence S-9 of the design review". A finding is cited by the label its own review gives it: a number in `design.md`, `core.md` and `cloud-ha.md`, and B1, B2, M1 and so on, m1 and so on in `security.md` and `harness.md` |
| `docs/phase0/G-capture-inventory.md` | capture sources J1, J2, D1 to D7, H1 to H5, S1 to S7 | always with the word: "capture J1", "captures D2 to D7" |
| `bench/` | sessions S1 to S4, questions A1 to E6 | "bench session S1", "`bench/QUESTIONS.md` B3" |

Three pairs are close enough to be mistaken and are told apart by their spelling alone: `R-03`
is a ruling and `R3` a build rule. `X-1` is a timing conflict and `X1` a cross-check item. `S1`
is an invariant and `S01` a behaviour of the mock panel.

`core-contracts.md` numbers its rules inside each section. "Section 10.5" of that file means
item 5 of section 10, and "Deviations item 11" means item 11 of its last list.

## 2. Invariants

Defined in `safety-gates.md` section 0, "Invariants". S1 to S8 are the plan's. S9 to S12 were added in Phase 1.

| Id | Invariant | Source |
|---|---|---|
| S1 | No cloud arm, mute, write, download or code read unless its own flag is on. A refusal is never acknowledged. A code read with its flag off is not a refusal: it is acknowledged and gets no data. | plan. Changed after the Phase 1 review |
| S2 | One cloud payload is exactly one allowlisted frame class of the expected length and checksum. | plan |
| S3 | No config write or session unless the decoded state is positively disarmed and idle. Unknown, stale, booting or mid-download means refuse. G0 extends it to the master's own start-up download. The test is made for every login at its own grant. | plan, G0 section 2. Changed after the Phase 1 review |
| S4 | One conversation on the UART: no keep-alive, poll or cloud frame inside a download session. | plan |
| S5 | After a session: 10 s gap, installer mode reported late is a retryable busy, an arm waits at most 10 s after the session end (18 s from the call at the worst) and is never queued behind more than one config attempt. | plan. Changed after the Phase 1 review |
| S6 | The user code and the download code are build secrets, compiled in from YAML. Neither reaches the store, a log, API state, an event or an action result. Codes that the panel sends (its user table in the start-up download, code-bearing settings) stay in RAM and are bound by the same rule. A code-bearing reply reaches the cloud only as the answer to the cloud's own request, and only when `cloud.allow_code_reads` is on. Login, ENROL, bypass, baud, arm, mute, siren and panic frames are redacted in logs. | plan, G0 section 2, and the design answers of 17 Dec 2026 to R-03 and R-06. Changed after the Phase 1 review |
| S7 | Every arm, disarm and bypass enters one function tagged with its origin. Neither origin can pass as the other. G0 adds siren, panic and mute. A command is judged by what it does: a change of arm mode while armed needs the arm flag and the disarm flag of its origin. | plan, G0 section 2. Changed after the Phase 1 review |
| S8 | The build fails on an unsafe configuration. | plan |
| S9 | No login without a token of the firmware-wide login budget. A refused login is never retried with another code. No code is guessed, walked or learnt from the panel. | new (plan decisions, G0 section 2, D1 section 11 points 2 and 7) |
| S10 | Pictures and audio of a capture live in RAM only, are served only with the token, and are cleared after use. | new (plan, "PIR captures") |
| S11 | In a line silence state (flood recovery, post-send delay, baud switch) nothing is written by any owner, acknowledgements included. | new (G0 section 2, D1 4.11) |
| S12 | Before the master stops for any reason it can foresee (shutdown, OTA), it logs out, parks and starts nothing new. After any restart the panel is left with no open session. | new (plan Phase 7, kill tests of Phase 3) |

## 3. Gates

Defined in `safety-gates.md`: G-C in section 1 (cloud side), G-K in section 2 (config side), G-H in section 3 (Home Assistant side), G-N in section 4 (new). 82 ids: 80 gates to be built and 2 retired on 17 Dec 2026 (G-N08, G-N09), which keep their rows and are never reused. Three were added after the Phase 1 review: G-C24, G-C25 and G-N24. "G-K01" without a letter means the ten rows G-K01a to G-K01j together: they are `check_safe_to_configure`. The name of the C++ test that is written first is in that file.

| Gate | What it enforces | Default | Invariant |
|---|---|---|---|
| G-C01 | Class allowlist | Fixed | S2 |
| G-C02 | Fixed length per class: B0 is 8 plus its length byte, A2, AD and A1 are 15, short download requests are 4, long ones 14 | Fixed | S2 |
| G-C03 | The checksum must be one of the forms the frame reader accepts | Fixed | S2 |
| G-C04 | The payload reads back as exactly one frame through the same reader the UART uses | Fixed | S2 |
| G-C05 | A1 with an arm or disarm mode byte needs `cloud.allow_arm`. The mode bytes are an allowlist. Mute is G-C25 | off | S1 |
| G-C06 | B0 00 (write) and B0 04 (delete) need `cloud.allow_write` | off | S1 |
| G-C07 | Download requests need `cloud.allow_download` | off | S1 |
| G-C08 | A request that is refused, invalid, dropped or not written is never acknowledged to the cloud. One exception on purpose: the code read of G-C24 | Fixed | S1 |
| G-C09 | The cloud queue holds 2 | 2 | S1 |
| G-C10 | A request that has waited 10 s is dropped unacknowledged | 10 s | S1 |
| G-C11 | A resent arm, write or download request that is remembered is acknowledged again and not written again | Fixed | S1 |
| G-C12 | With a key set: a frame that does not decrypt, has a timestamp outside the window, was seen on an earlier connection, or is clear when it must be ... | off (no key) | S1 |
| G-C13 | Sensitive reply filter: a code-bearing reply is forwarded only when the cloud's own request listed it, and only with `cloud.allow_code_reads` on | Fixed | S6 |
| G-C14 | Dry run: nothing is written, nothing is forwarded, nothing is acknowledged | off | S1 |
| G-C15 | Raw F4, AB, C0, E0, E1, F1 and a panel ACK outside a request never go to the cloud | Fixed | S6 |
| G-C16 | A VIS-ACK from the cloud is consumed by the link and never reaches the UART | Fixed | S2 |
| G-C17 | The cloud's disconnect frame (AD 0A) is acknowledged, closes the link, and never reaches the UART | Fixed | S2 |
| G-C18 | No panel frame is forwarded without a request, unless its class is in the unsolicited table | empty | S6 |
| G-C19 | Cloud-side logs: a payload is logged in clear only for the classes known to carry no code (02, 06, A2, B0 01, AD 0A, AD 0B) | Fixed | S6 |
| G-C20 | A download cycle that is being answered from the cache never reaches the panel, even when the cache is expired in the middle of it | Fixed | S4 |
| G-C21 | No image acknowledgement is written when the line is not the firmware's: master download, flood silence, panel unreachable, parked | Fixed | S11 |
| G-C22 | While the cloud is paused or the panel is unreachable a cloud request is dropped unacknowledged | Fixed | S1 |
| G-C23 | Capture files are posted to the cloud only with `cloud.allow_images` | off (on live, cu:90) | S1 |
| G-C24 | Code reads need `cloud.allow_code_reads`. With it off, a cloud read of settings or memory that hold codes is acknowledged with no data | off (on in the example YAML) | S1, S6 |
| G-C25 | A cloud mute (A1 with mode 0B, or B0 00 3E with a body on the mute list, empty until captured) needs `cloud.allow_mute`. Any other 3E body is a write | off | S1, S7 |
| G-K01a | Refuse while shutting down or parked | Fixed | S12 |
| G-K01b | Refuse when panel commands are disabled | Fixed | S3 |
| G-K01c | Refuse when the panel is not connected: the master is not in a running mode | Fixed | S3 |
| G-K01d | Refuse while the master is in download mode | Fixed | S3, S4 |
| G-K01e | Refuse unless the master is in Powerlink or Standard Plus mode | Fixed | S3 |
| G-K01f | Refuse in alarm, for reads too | Fixed | S3 |
| G-K01g | A write, a session, a refresh: refuse unless the panel state is disarmed and the alarm state is disarmed | Fixed | S3 |
| G-K01h | A session-less read: refuse in exit delay, entry delay, test, installer or download state | Fixed | S3 |
| G-K01i | Refuse while an image is on its way | Fixed | S3, S4 |
| G-K01j | Refuse when the state is unknown or does not have the expected shape | Fixed | S3 |
| G-K02 | A sensitive setting is never read, written or returned: by key, by address range, by index, by table, or as part of a list | Fixed | S6 |
| G-K03 | A merged raw read never bridges a gap that holds a sensitive byte | Fixed | S6 |
| G-K04 | A multi-byte setting is never written: its byte order is not verified on this panel | Fixed | S3 |
| G-K05 | The download code is never read from the panel: not in a session (the reply would cross the line in clear), and in the firmware not through index ... | Fixed | S6 |
| G-K06 | Every write is read back | Fixed | S3 |
| G-K07 | An enrol or delete whose outcome is unknown is never sent again blind | Fixed | S3 |
| G-K08 | Every login is followed by its logout on every path: success, error, timeout, cancel, destruction | Fixed | S4, S12 |
| G-K09 | One operation at a time, one attempt per grant | Fixed | S5 |
| G-K10 | After a session: no login for 10 s, installer or download state within 30 s is a retryable busy but armed or alarm is final, commands are held until ... | 10 s, 30 s, 10 s | S5 |
| G-K11 | Automatic refreshes open at most 6 sessions, at most once an hour | 6, 3600 s, 3 | S9 |
| G-K12 | Panel configuration is off unless `config.enabled` is set | off | S3 |
| G-K13 | Access denied (08) ends the operation at once | Fixed | S9 |
| G-K14 | A login answered with 3C status 07 (not ready) is followed by no command | Fixed | S5 |
| G-K15 | Device record fields change only by enrol and remove | Fixed | S3 |
| G-K16 | An enrol on a zone that holds a device is refused | Fixed | S3 |
| G-K17 | A value is checked against the map before anything is sent | Fixed | S3 |
| G-K18 | Config-side logs and results never hold a code | Fixed | S6 |
| G-H01 | Arm from Home Assistant needs `home_assistant.allow_arm` | off | S7 |
| G-H02 | Disarm from Home Assistant needs `home_assistant.allow_disarm` | off | S7 |
| G-H03 | Bypass needs `home_assistant.allow_bypass`, a disarmed panel, and the panel setting that allows bypass | off | S7 |
| G-H04 | Code rule | Fixed | S6, S7 |
| G-H05 | The command readiness rule: a command is accepted whenever the line is up, refused with `not_ready` when it is down, and with `busy` in the master's own download and in flood silence | Fixed | S11 |
| G-H06 | A command is refused while stopping | Fixed | S12 |
| G-N01 | Every arm, disarm and bypass goes through one function that takes the origin (Home Assistant or cloud) as an argument | Fixed | S7 |
| G-N02 | The two origins have separate flags | Fixed | S7 |
| G-N03 | Siren (trigger), panic (fire, emergency, panic) and mute each need their own flag: `home_assistant.allow_siren`, `.allow_panic`, `.allow_mute` | off, off, off | S7 |
| G-N04 | Every login of the master obeys S3, the first of a start and every repeat: no login unless the state, read without a login, is positively disarmed and idle. One login per stay in the mode | Fixed | S3 |
| G-N05 | A decoded state that is unknown, or older than the limit for the request (T-N03, T-N04), refuses | 5 s, 120 s | S3 |
| G-N06 | Login budget | 30 an hour | S9 |
| G-N07 | No download code is guessed, walked or learnt | Fixed | S9 |
| G-N08 | RETIRED on 17 Dec 2026 and not built | retired | S6 |
| G-N09 | RETIRED on 17 Dec 2026 and not built | retired | S6 |
| G-N10 | A real cloud download cycle (cache miss) is a login. A second login inside the cloud's own session is dropped | Fixed (see R-05) | S3, S9 |
| G-N11 | In flood silence, in a post-send delay and during the baud switch nothing is written by any owner | Fixed | S11 |
| G-N12 | Nothing the firmware's own config engine or its master causes reaches the cloud: not their replies, not late replies, and no unsolicited class while ... | Fixed | S6 |
| G-N13 | The core `Log` accepts only a redacted-frame type | Fixed | S6 |
| G-N14 | The user code of the build, and the user codes that the start-up download reads from the panel, are never written to the store, a log, an entity ... | Fixed | S6 |
| G-N15 | The capture endpoint is read-only, serves capture files only, and needs the token | token required | S10 |
| G-N16 | Park | Fixed | S12 |
| G-N17 | A store record that cannot be read fails closed: the login budget reads as empty when it is damaged, lost or the store holds nothing (only the first-flash marker `first_boot` makes a device new), the baud falls back to 9600 first, no zone slot is hidden | Fixed | S9 |
| G-N18 | Build-time checks | Fixed | S8 |
| G-N19 | On host the adapters refuse any address that is not loopback and any UART path outside the test directory, before any socket call | Fixed | S8 |
| G-N20 | The observer build has no transmit function | off (normal build) | S4 |
| G-N21 | A config write (`set_setting`) needs `config.allow_write` | off | S3 |
| G-N22 | Enrol and remove need `config.allow_enrol` | off | S3 |
| G-N23 | An image request from Home Assistant needs `home_assistant.allow_capture_request` | off | S7, S10 |
| G-N24 | A change of arm mode while armed needs both the arm flag and the disarm flag of the origin that asks. An unknown state counts as armed | Fixed | S7 |

Build checks, all one gate (G-N18). Defined in `safety-gates.md` section 5. The rules they point to are among R1 to R22 of `yaml-schema.md` section 2. R22 (curve P-256 on when the cloud role is on) is not a safety check.

| Check | The build fails when | Rule in `yaml-schema.md` |
|---|---|---|
| a | the logger level is more verbose than DEBUG. A per-tag level needs no check of its own: ESPHome refuses a per-tag level that is more verbose than the ... | R3 |
| b | UART debug is on for the panel UART | R4 |
| c | `stream_server`, or any other component, uses the panel UART | R5, R14 |
| d | `api: reboot_timeout` is not `0s` | R1 |
| e | the Wi-Fi `reboot_timeout` is not written out | R2 |
| f | on a device build an allow flag of a block that is in use is not written in the YAML. The flags default to off, and each one must still be a visible ... | R20 |
| g | the capture endpoint is on and the token is missing or shorter than 16 characters. 32 or more is the advice | section 3.7 |
| h | the cloud role is on and no host or panel id is given, or the core is given a default for either | section 3.5 |
| i | the node name is `alarm`, or a host YAML holds `!secret` or a host that is not loopback | R11, R18 |
| j | the API key and the capture token are the same value. With the encrypted OTA of rule R7 there is no OTA secret of its own | R8 |
| k | the observer build has any allow flag on or the cloud role on | R19 |
| l | a device build sets a key under `advanced:` without `bench: true` | section 5 |
| m | core dumps to flash are enabled | R21 |

## 4. Timing rows and constants

Defined in `timing-contract.md`. T-A: section 1 (cloud role). T-S, T-K, T-U, T-F: section 2 (cloud link, keep-alive, uplink glue, film). T-E, T-M, T-P: section 3 (config engine, manager, transport). T-B: section 4 (bridge client). T-N: section 5 (new). T-H: section 5b (Home Assistant surface). The C++ names are for `vc_timing.h`. A YAML key is the C++ name in snake case without the `k` and the unit (`yaml-schema.md` section 5). "yes" is a documented option, "adv" a key under `advanced:`, "no" a compile-time constant.

| Row | Name | Ruling | C++ constant and default | YAML |
|---|---|---|---|---|
| T-A01 | `HOLD_GRACE` | TRANSFORM | `kLateReplyGraceMs` = 3000 | adv |
| T-A02 | `IMAGE_FIRST` | TRANSFORM | `kCaptureExpectMs` = 60000 | adv |
| T-A03 | `IMAGE_GAP` | KEEP | `kCaptureIdleMs` = 45000 | adv |
| T-A04 | `IMAGE_CAP` | TRANSFORM | `kCaptureCapMs` = 1500000 | adv |
| T-A05 | `F4_10_FALLBACK` | KEEP | `kImageAckStep2FallbackMs` = 1500 | yes |
| T-A06 | `IMAGE_ACK_DELAY` | KEEP | `kImageAckDelayMs` = 100 | yes |
| T-A07 | `B0_REPLY_TAIL` | KEEP | `kB0ReplyTailMs` = 1500 | adv |
| T-A08 | `DOWNLOAD_CYCLE_IDLE` | TRANSFORM | `kCloudSessionIdleMs` = 3000 | adv |
| T-A09 | `LOCAL_BUSY_RETRY` | DROP | none | no |
| T-A10 | `REPLY_TAIL` | KEEP | `kReplyTailMs` = 500 | adv |
| T-A11 | `window` | TRANSFORM | `kCloudReplyTimeoutMs` = 2000 | yes |
| T-A12 | `max_window` | KEEP | `kCloudSlotHardMs` = 10000 | yes |
| T-A13 | `ack_wait` | KEEP | `kCloudSynthAckMs` = 500 | adv |
| T-A14 | `stealth_idle` | DROP | none | no |
| T-A15 | `dedupe_for` | KEEP | `kCloudDedupeMs` = 30000 | adv |
| T-A16 | `max_queue` | KEEP | `kCloudQueueCap` = 2 | no |
| T-A17 | `quiet_rx` | TRANSFORM | `kQuietRxMs` = 300 | adv |
| T-A18 | partial frame age | KEEP, | `kPartialFrameMs` = 2000 | no |
| T-A19 | `quiet_after_frame` | DROP | none | no |
| T-A20 | `max_defer` | KEEP | `kCloudMaxDeferMs` = 10000 | adv |
| T-A21 | gate jitter | DROP | none | no |
| T-A22 | `download_cache_ttl` | KEEP | `kDownloadCacheTtlMs` = 3600000 | yes |
| T-A23 | cached reply delay | KEEP | `kCachedReplyDelayMs` = 100 | no |
| T-A24 | recent-request table | KEEP | `kCloudRecentCap` = 32 | no |
| T-S01 | `CLOUD_DISCONNECT_RECONNECT` | KEEP | `kCloudRedialAfterHangupMs` = 10000 | adv |
| T-S02 | `REPLAY_WINDOW` | KEEP | `kReplayWindowMs` = 60000 | no |
| T-S03 | `MAX_CLOCK_OFFSET` | KEEP | `kMaxClockOffsetS` = 3600 | no |
| T-S04 | `connect_timeout` | KEEP | `kCloudConnectTimeoutMs` = 10000 | adv |
| T-S05 | `ack_timeout` | KEEP | `kCloudAckTimeoutMs` = 5000 | adv |
| T-S06 | `max_retries` | KEEP | `kCloudMaxResends` = 2 | no |
| T-S07 | `max_in_flight` | KEEP | `kCloudMaxInFlight` = 1 | no |
| T-S08 | `rx_watchdog` | KEEP | `kCloudRxWatchdogMs` = 120000 | adv |
| T-S09 | `keepalive_interval` | KEEP, | `kCloudIdleHelloMs` = 0 | yes |
| T-S10 | `backoff_initial` | KEEP | `kCloudBackoffInitialMs` = 5000 | yes |
| T-S11 | `backoff_max`, doubling | KEEP | `kCloudBackoffMaxMs` = 300000 | yes |
| T-S12 | `stable_after` | KEEP | `kCloudStableAfterMs` = 60000 | no |
| T-S13 | `resume_delay` | TRANSFORM | `kCloudResumeDelayMs` = 2000 | adv |
| T-S14 | `update_timeout`, `ka_min` | DROP | none | no |
| T-S15 | `tick` | DROP | none | no |
| T-S16 | `stop` grace | DROP | none | no |
| T-S17 | acknowledged-id memory | KEEP | `kCloudAckedRing` = 32 | no |
| T-S18 | DC-09 timestamp window | KEEP | in the DC-09 module | no |
| T-K01 | `KA_MIN` | KEEP | `kKeepAliveMinMs` = 5000 | no |
| T-K02 | `KA_MAX` | KEEP | `kKeepAliveMaxMs` = 60000 | no |
| T-K03 | `KA_DEFAULT` | KEEP | `kKeepAliveDefaultMs` = 10000 | no |
| T-K04 | `WARN_AFTER` | KEEP | `kKeepAliveWarnAfter` = 3 | no |
| T-K05 | `MAX_REPLY` | TRANSFORM | `kHttpReplyMax` = 1024 | no |
| T-K06 | keep-alive `timeout` | KEEP | `kKeepAliveJobTimeoutMs` = 10000 | adv |
| T-K07 | socket close wait | DROP | none | no |
| T-U01 | `STORE_SAVE_DELAY` | TRANSFORM | `kMsgIdReserve` = 100 | no |
| T-U02 | `ATTRIBUTE_REFRESH` | DROP | none | no |
| T-U03 | `RESTART_DELAY` | DROP | none | no |
| T-U04 | `start_id` | KEEP | `kCloudStartId` = 6000 | yes |
| T-F01 | `FATAL_REPLIES` | KEEP | table in the film role | no |
| T-F02 | film `timeout` | KEEP | `kFilmJobTimeoutMs` = 20000 | adv |
| T-F03 | film retry | KEEP | `kFilmRetryDelayMs` = 2000, `kFilmAttempts` = 2 | adv |
| T-F04 | one film at a time | KEEP | none | no |
| T-E01 | `max_attempts` | KEEP | `kEngineMaxAttempts` = 4 | adv |
| T-E02 | `idle_quiet` | KEEP | `kSessionQuietMs` = 1000 | adv |
| T-E03 | `session_gap` | KEEP, | `kSessionGapMs` = 10000 | yes |
| T-E04 | `command_delay` | KEEP | `kSessionCommandDelayMs` = 200 | yes |
| T-E05 | `idle_timeout` | TRANSFORM | `kSessionGrantWaitMs` = 15000 | adv |
| T-E06 | `login_timeout` | KEEP | `kSessionLoginTimeoutMs` = 2000 | adv |
| T-E07 | `reply_timeout` | KEEP | `kSessionReplyTimeoutMs` = 2000 | adv |
| T-E08 | `backoff` | TRANSFORM | `kSessionBackoffMs` = 3000 | adv |
| T-E09 | `b0_quiet` | TRANSFORM | `kQuietRxMs` = 300 | adv |
| T-E10 | `b0_idle_timeout` | TRANSFORM | `kConfigAdmitWaitMs` = 5000 | adv |
| T-E11 | `b0_timeout` | KEEP | `kConfigB0ReplyTimeoutMs` = 3000 | adv |
| T-E12 | `b0_backoff` | TRANSFORM | `kConfigB0BackoffMs` = 2000 | adv |
| T-E13 | `connect_timeout` | DROP | none | no |
| T-E14 | `MAX_GAP`, `SESSION_MERGE_GAP`, block size | KEEP | `kReadMergeGap` = 16, `kSessionMergeGap` = 176, `kMaxBlock` = 176 | no |
| T-E15 | attempt length | TRANSFORM | `kSessionMaxHoldMs` = 8000 | adv |
| T-M01 | `OP_TIMEOUT` | TRANSFORM | `kConfigOpDeadlineMs` = 60000 | adv |
| T-M02 | `LONG_TIMEOUT` | TRANSFORM | `kConfigLongDeadlineMs` = 300000 | adv |
| T-M03 | `OWN_SESSION_SETTLE` | KEEP, | `kInstallerSettleMaxMs` = 30000 | yes |
| T-M04 | `LOCK_TIMEOUT` | DROP | none | no |
| T-M05 | `RELEASE_HOLD`, `RELEASE_STEP` | KEEP | `kPostSessionHoldMs` = 10000 | yes |
| T-M06 | `PYVISONIC_IDLE_WAIT`, `PYVISONIC_IDLE_STEP` | DROP | none | no |
| T-M07 | `SESSION_FAILURE_LIMIT` | KEEP | `kSessionFailureLimit` = 3 | no |
| T-M08 | `FIRST_REFRESH_DELAY` | TRANSFORM | `kConfigFirstRefreshMs` = 90000 | adv |
| T-M09 | `RETRY_DELAY`, `MAX_AUTO_FAILURES` | KEEP | `kConfigRetryMs` = 300000, `kConfigMaxAutoFailures` = 5 | no |
| T-M10 | `CORE_FRESH` | KEEP | `kConfigCoreFreshMs` = 120000 | no |
| T-M11 | `BATCH` | KEEP | `kConfigBatch` = 64 | no |
| T-M12 | `SESSION_READS`, `SESSION_BUDGET` | KEEP | `kConfigAutoSessionReads` = 6, `kConfigAutoSessionPeriodMs` = 3600000 | yes |
| T-M13 | settle poll | TRANSFORM | none | no |
| T-M14 | `HISTORY` | DROP | none | no |
| T-M15 | person's share of logins | NEW (fixh) | `kConfigUserLoginsPerHour` = 16 | no |
| T-P01 | `partial_timeout` | TRANSFORM | `kPartialFrameMs` = 2000 | no |
| T-P02 | `_INBOX_MAX` | DROP | none | no |
| T-P03 | `_READ_SIZE`, `_CLOSE_WAIT`, idle poll | DROP | none | no |
| T-P04 | command within 100 ms of the ACK | DROP | none | no |
| T-B01 | `rx_idle` | TRANSFORM | none of its own | no |
| T-B02 | `reconnect_delay`, `connect_timeout`, `may_connect_poll`, TCP keep-alive | DROP | none | no |
| T-B03 | reassembler `max_gap` | KEEP | `kPartialFrameMs` = 2000 | no |
| T-N01 | Login budget | new | `kLoginBudgetCap` = 30, `kLoginRefillMs` = 120000 | yes |
| T-N02 | Login reserves | new | `kLoginReserveAuto` = 4, `kLoginReserveUser` = 2 | adv |
| T-N03 | State age for a login or a write | new | `kStateFreshMs` = 5000 | adv |
| T-N04 | State age for a session-less read | new | `kStateStaleMs` = 120000 | adv |
| T-N05 | State poll after a session | new | `kSettlePollFirstMs` = 500, `kSettlePollMs` = 3000 | adv |
| T-N06 | Keep-alive gap bound | new | `kKeepAliveMaxGapMs` = 90000 | adv |
| T-N07 | Image pacing limit | new | `kFilmPaceMaxMs` = 20000 | yes |
| T-N08 | Capture fetch lifetime | new | `kCaptureFetchHoldMs` = 30000 | yes |
| T-N09 | Boot state read | new | `kBootStatePolls` = 3 | adv |
| T-N10 | Limited-mode retry | new | `kStartupRetryMs` = 60000 | yes |
| T-N11 | Failed login limit per start | new | `kStartLoginFailLimit` = 3 | adv |
| T-N12 | Enrol attempt limit | new | `kEnrolMaxAttempts` = 10 | adv |
| T-N13 | Exit-download repeat limit | new | `kExitDownloadMaxRepeats` = 5 | adv |
| T-N14 | Late-grace table | new | `kLateGraceCap` = 2 | no |
| T-N15 | Cloud session hard limit | new | `kCloudSessionMaxHoldMs` = 30000 | adv |
| T-N16 | Park wait | new | `kParkWaitMs` = 2000 | no |
| T-N17 | Keep-alive interval during a capture | new | `kKeepAliveCaptureMs` = 30000 | adv |
| T-N18 | Master restart delay | new | `kMasterRestartDelayMs` = 90000 | yes |
| T-N19 | Pre-emption wait | new | `kPreemptAckWaitMs` = 500 | adv |
| T-N20 | Enrol retry period | new | `kEnrolRetryTicks` = 60 | adv |
| T-N21 | Logins per start | new | `kStartLoginMax` = 4 | adv |
| T-N22 | First retry after a failed start | new | `kStartFailedRetryMs` = 3600000 | adv |
| T-N23 | Retry after a fault | new | `kStartFaultRetryMs` = 86400000 | adv |
| T-N24 | Master download hard limit | new | `kMasterDownloadMaxHoldMs` = 90000 | no |
| T-N25 | Acknowledgement ring | new | `kAckRingCap` = 32 | no |
| T-H01 | Boot hold | surface | `kBootHoldMs` = 20000 | yes, as `boot.hold` |
| T-H02 | Boot hold for the zone list | surface | `kBootHoldZoneListMs` = 90000 | yes, as `boot.hold_zone_list` |
| T-H03 | The master's verdict that the panel is silent (was "Panel link timeout") | surface | none of its own | no |
| T-H04 | Trigger hold | surface | `kZoneTriggerHoldMs` = 120000 | yes, as `zones.trigger_hold` |
| T-H05 | Inline wait of an action | surface | `kActionInlineWaitMs` = 20000 | yes, as `actions.inline_wait` |
| T-H06 | Serve pin | surface | `kCaptureServePinMs` = 5000 | adv |
| T-H07 | Job result keep time | surface | `kJobResultKeepMs` = 60000, `kJobTableCap` = 4 | no |
| T-H08 | Quiet panel: when `Panel link` goes off | surface | `kPanelQuietMs` = 60000 | yes, as `timing.panel_quiet` |
| T-H09 | Time to send a capture request | surface | `kCaptureRequestReadMs` = 2000 | no |
| T-H10 | Capture end slack | surface (fixh) | `kCaptureEndSlackMs` = 3000 | no |

Rows of `docs/phase0/D1-reachability-control.md` section 3 are written `D1-3.s.n`: section 3.s, row n (`timing-contract.md` section 0). Section 6 of the timing contract lists the ones that interact with these rows.

Conflicts between this port's constants and pyvisonic's. Defined in `timing-contract.md` section 7.

| Id | Conflict |
|---|---|
| X-1 | Quiet-line gate against the minimum gap |
| X-2 | Image acknowledgement |
| X-3 | Reply timeout |
| X-4 | Partial frame age |
| X-5 | Command after a login reply |
| X-6 | Dead-link detection |
| X-7 | ACK form and count |
| X-8 | Image stall against capture idle |
| X-9 | Session gap against the master's own sequence |

## 5. Rulings and questions

Rulings are defined in `open-rulings.md`, one section per id. The ones that needed a decision were answered on 17 Dec 2026; that log is not published. "Settled by default" means he gave no answer and the recommended answer stands. "Open" means the default is still provisional. "Project default" means the ruling never needed the user.

| Ruling | What | Default for the local build | Needs a decision | State, 17 Dec 2026 |
|---|---|---|---|---|
| R-01 | When panel frames are acknowledged | spaced, as pyvisonic | no | project default |
| R-02 | The form of the image acknowledgement | two-step (G0) | no | project default |
| R-03 | Restart while armed: Home Assistant cannot disarm | the user code is a build secret from YAML, so Home Assistant can always arm and disarm | yes | answered 17 Dec 2026: the user code is a build secret in YAML |
| R-04 | Login budget: size, reserves, what a bad record means | 30 an hour, reserves 4 and 2, corrupt means empty | yes | settled by default, 17 Dec 2026 |
| R-05 | Cloud download: flag default, and logins while not safe | flag off, login refused while not safe | yes | settled by default, 17 Dec 2026 (with Q7) |
| R-06 | Code-bearing replies to the cloud | forwarded when the cloud asked for it, as the Python does | yes | answered 17 Dec 2026: B, send the cloud what it asked for |
| R-07 | Silence after the 0F that closes a session | none, as the Python | no | project default |
| R-08 | The cloud link during the master's download and flood silence | paused | no | project default |
| R-09 | Film: a lost file after the count was declared | fill the gap with the next picture | yes | settled by default, 17 Dec 2026 |
| R-10 | Film: uplink slower than the panel | pace up to 20 s, then drop | no | project default |
| R-11 | Film: one TLS connection for several files | one per file | no | project default |
| R-12 | Film: which captures go to the cloud | only those the cloud asked for | yes | settled by default, 17 Dec 2026 |
| R-13 | Film: arena size and how long a file can be fetched | 2 slots of 16 KB, 30 s | yes | settled by default, 17 Dec 2026 |
| R-14 | Standard mode and the cloud's download login | login dropped | no | project default |
| R-15 | Keep-alive to the cloud while the panel is unreachable | stop it | yes | settled by default, 17 Dec 2026 |
| R-16 | Do other owners' replies feed the master's link counters | yes | no | project default |
| R-17 | The 0.3 s quiet receive time for cloud and config requests | kept | no | project default |
| R-18 | Cloud reply timeout: 2 s or the live 10 s | 2 s | yes (it differs from what runs live) | settled by default, 17 Dec 2026 |
| R-19 | Cloud arm and cloud disarm: one flag or two | one (plan) | yes | settled by default, 17 Dec 2026 |
| R-20 | Siren, panic, mute | built, each flag off | yes | settled by default, 17 Dec 2026 (with Q6) |
| R-21 | Which cloud requests wait during an image stream | B0 reads and writes only | no | project default |
| R-22 | A Home Assistant command during the master's download | refused with `busy`, as upstream, for about 10 s | yes, since the Phase 1 review | open, for a decision on 18 Dec 2026. Provisional: refuse |
| R-23 | How old the panel state may be | 5 s for a login or write, 120 s for a read | no | project default |
| R-24 | Limits where upstream has none | 3 denied logins, 10 enrol cycles, 5 exit repeats | no | project default |
| R-25 | Baud: retry policy and wrong-baud detection | no retry in the same run, upstream's detector | no | project default |
| R-26 | One login per start or two | one | no | project default |
| R-27 | OTA while armed | park only, no refusal, and a `Safe to update` sensor | yes | settled by default, 17 Dec 2026: A with C |
| R-28 | Master restart while armed: keep the decoded data | warm restart | yes | settled by default, 17 Dec 2026 |
| R-29 | The 10 s gap before the first login of a boot | kept | yes (upstream breaks it) | settled by default, 17 Dec 2026 |
| R-30 | How the cloud message id is persisted | a reserved mark, one write per 100 ids | no | project default |
| R-31 | A file that fails its CRC: ask again or accept | ask again, as pyvisonic | no | project default |
| R-32 | The cloud's own download cycle: what may interleave, and the 3 s idle limit | only cycle requests pass, forced exit after 3 s idle | no | project default |
| R-33 | One UART frame reader: which input it accepts | the master's reader (pyvisonic's accept set), F4 07 and F4 10 as fixed 13-byte frames, option D at the cloud gate, a damaged whole frame acknowledged | no | settled 18 Dec 2026; the damaged-frame half unverified until the bench capture |
| R-34 | Download cache: port it or redesign it | redesign in Phase 4 | no | project default |
| R-35 | The reply to the boot probe is never acknowledged upstream | acknowledge it | yes (upstream breaks it) | settled by default, 17 Dec 2026 |
| R-36 | Flood silence (120 s) is longer than the panel's alive rule (100 s), and locks Home Assistant out for 2 to 3 minutes | copy upstream | yes (upstream breaks it) | open: waits for the bench, and for the user on whether a command may end the silence. Provisional: copy |
| R-37 | PowerLink lost: the panel hears nothing for 97 s | copy upstream's 90 s | yes (upstream breaks it) | open: waits for the bench. Provisional: copy |
| R-38 | The eight polled sub types that decode to nothing | ask, acknowledge, do not decode | no | project ruling, made in consolidation |
| R-39 | The event log: one report drops it, the other ports it | not ported | yes, as Q19 | settled by default, 17 Dec 2026 (with Q19) |
| R-40 | Enrol retry period: 3 ticks or 60 | 60 ticks | no | project default |
| R-41 | Bench capture: the module's network cable in or out | out first, then in | yes | settled by default, 17 Dec 2026 |
| R-42 | A handshake-only probe of the real cloud's TLS | run: the service accepts what the build offers | yes | answered 17 Dec 2026: approved, and run the same day |
| R-43 | Frames from the reference tests in the committed vectors | they stay | yes | settled by default, 17 Dec 2026 |
| R-44 | When the login budget record is written | before each login, at its grant | no | settled by the project, 18 Dec 2026 |
| R-45 | The static RAM gate, now that the worker stack is static | 152,500 with the worker stack static | yes | settled by default, 17 Dec 2026: 152,500 |
| R-46 | The cloud's certificate: pin one root, or keep verification off | verification off, as today | yes | open: needs a decision. Provisional: off |
| R-47 | A Home Assistant command in the restart wait | written at once | yes | open, for a decision on 18 Dec 2026. Provisional: write it |
| R-48 | A quiet-panel detector for the `Panel link` sensor | on, 60 s | yes | open, for a decision on 18 Dec 2026. Provisional: on |

Design questions about the Home Assistant surface. Defined in `ha-open-questions.md`. Q6 is the same question as R-20, Q7 as R-05, and Q19 includes R-39.

| Question | What | Needed for | State, 17 Dec 2026 |
|---|---|---|---|
| Q1 | May a fresh, read-only export of the live Home Assistant be taken: automations, scripts, dashboards, both registries, the two cards under `www`, and the Home Assistant ... | Phase 6 | settled by default |
| Q2 | How does a zone that only reports triggers (PIR, glass-break) show: an event entity, a pulse binary sensor, or both? | Phase 6 | settled by default |
| Q3 | Keep today's entity ids through the migration tool? | Phase 6 | settled by default |
| Q4 | What should Home Assistant do when the panel link drops? Today it reconnects, reloads, and restarts Home Assistant after 30 minutes | Cutover | answered: a phone alert after 2 minutes |
| Q5 | Should Home Assistant be able to bypass zones (`home_assistant.allow_bypass`)? | Phase 6 | settled by default |
| Q6 | Should Home Assistant be able to mute the siren, raise a panic alarm, and sound the siren (`allow_mute`, `allow_panic`, `allow_siren`)? Any Home Assistant user can call ... | Phase 6 | settled by default |
| Q7 | Should the cloud be allowed to read panel settings (`cloud.allow_download`) and receive capture files (`cloud.allow_images`)? Both are on by default today and off by ... | Phase 4 | settled by default |
| Q8 | How much of panel configuration should the firmware offer: read (`config.enabled`), write (`allow_write`), enrol and remove (`allow_enrol`)? Today one switch turns on ... | Phase 6 | answered: all three on in the example YAML |
| Q9 | A new gate: may Home Assistant ask a camera for a capture (`allow_capture_request`)? It does not exist today | Phase 6 | settled by default |
| Q10 | Which panel settings should be entities? | Phase 6 | settled by default |
| Q11 | Should the left display's list of things that are on hide the alarm's bypass switches? | Cutover | settled by default |
| Q12 | Third-party clients and custom cards | Phase 6b | settled by default |
| Q13 | The capture endpoint is plain HTTP. The token and the pictures cross the LAN unencrypted between the ESP32 and Home Assistant | Phase 6 | settled by default |
| Q14 | What are the node name and the friendly name? The node name is part of every action name | Phase 6 | settled by default |
| Q15 | Stills: today four `image.*` entities | Phase 6 | settled by default |
| Q16 | Is a "Play the clip" link still wanted in the notification? A stock template cannot sign a media URL | Cutover | settled by default |
| Q17 | Device class per zone | Phase 6b | settled by default |
| Q18 | At cutover the firmware goes onto today's bridge board, so Home Assistant sees the same device | Cutover | settled by default |
| Q19 | These exist today, have no consumer in any copy, and are not built | Phase 6 | settled by default |
| Q20 | Where do clips live in Home Assistant, and for how long? Nothing prunes them today | Cutover | settled by default |

## 6. Scenario ids

A scenario id is frozen even where no file exists yet. Files are `tests/scenarios/<prefix>_NN_<name>.jsonl`.

| Family | Ids | File prefix | Defined in | Files that exist |
|---|---|---|---|---|
| Master oracle: pinned pyvisonic against the mock panel | MO-01 to MO-45 | `mo_` | `tools/oracle/scenarios.py`. MO-01 to MO-36 are listed in `parity.md` section 1, MO-37 to MO-45 in `trace-format.md` section 9 and `reachability-crosscheck.md` section 12 | 45 |
| Line scheduler | LS-01 to LS-44 | `ls_` | `line-scheduler.md` section 12 | 0 |
| Cloud role | CL-01 to CL-11 | `cl_` | `line-scheduler.md` section 12, second table | 0 |
| Film streaming | FS-01 to FS-26 | `fs_` | `film-streaming.md` section 14 | 0 |
| Boot and recovery | BR-01 to BR-33. BR-23 is retired | `br_` | `boot-recovery.md` section 8 | 0 |
| Config engine | CE (a set, not yet numbered) | `ce_` | `arbiter-manager-triage.md` section 10: every test whose target is CE. Numbered in Phase 5 | 0 |

**Master oracle.**

| Id | Scenario |
|---|---|
| MO-01 | cold_start_9600_to_38400 |
| MO-02 | steady_state_10min |
| MO-03 | zone_open_close |
| MO-04 | arm_away_exit_delay_disarm |
| MO-05 | arm_home |
| MO-06 | entry_delay_disarm |
| MO-07 | entry_delay_expiry_alarm |
| MO-08 | entry_delay_expiry_event_first |
| MO-09 | instant_zone_alarm |
| MO-10 | exit_delay_end_alarm_delay_event |
| MO-11 | fire_alarm |
| MO-12 | master_restart_while_armed |
| MO-13 | master_restart_while_armed_login_allowed |
| MO-14 | panel_in_download_at_start |
| MO-15 | panel_silent_at_start |
| MO-16 | wrong_baud_at_start |
| MO-17 | access_denied |
| MO-18 | enrol_never_answered |
| MO-19 | powerlink_lost_and_recovered |
| MO-20 | status_flood |
| MO-21 | bypass |
| MO-22 | image_requested |
| MO-23 | image_panel_started |
| MO-24 | download_blocks_never_answered |
| MO-25 | line_faults |
| MO-26 | busy_and_late_replies |
| MO-27 | download_block_late |
| MO-28 | oracle_only_code_walk |
| MO-29 | oracle_only_clock_write |
| MO-30 | restart_with_stale_saved_baud |
| MO-31 | download_retry_answer |
| MO-32 | login_not_answered |
| MO-33 | enrol_no_keepalive |
| MO-34 | event_log |
| MO-35 | alarm_reported_by_b0 |
| MO-36 | tamper_and_trouble |
| MO-37 | mute_siren |
| MO-38 | panic_command |
| MO-39 | siren_trigger |
| MO-40 | watchdog_in_standard |
| MO-41 | silent_for_240s |
| MO-42 | panel_asks_to_enrol |
| MO-43 | zone_appears_and_vanishes |
| MO-44 | standard_mode_arm_and_disarm |
| MO-45 | standard_mode_command_refused |

**Line scheduler.**

| Id | Scenario |
|---|---|
| LS-01 | One request in flight |
| LS-02 | Matching by owner |
| LS-03 | Queue bound |
| LS-04 | Stale request |
| LS-05 | Home Assistant first |
| LS-06 | Pre-emption |
| LS-07 | Late reply |
| LS-08 | Session grant |
| LS-09 | Session exclusivity |
| LS-10 | Session release on every path: success, no 3C, denied, retry, no reply, cancel at every step, destruction |
| LS-11 | Hold after a session |
| LS-12 | Settle |
| LS-13 | The settle wait holds nothing |
| LS-14 | Cloud during a config session |
| LS-15 | Session held by the cloud |
| LS-16 | A cycle from the cache takes no mode and no token |
| LS-17 | Image acknowledgement |
| LS-18 | Image stream blocks B0 |
| LS-19 | A capture nobody asked for is reassembled and acknowledged |
| LS-20 | Master download |
| LS-21 | Flood silence |
| LS-22 | Post-send delay |
| LS-23 | Spaced ACK policy |
| LS-24 | Prompt ACK policy |
| LS-25 | Login budget |
| LS-26 | A session nobody owns |
| LS-27 | Mode watchdog |
| LS-28 | Privacy |
| LS-29 | The ACK between F4-07 and F4-10 |
| LS-30 | The stall test, gate of Phase 1 |
| LS-31 | Overflow |
| LS-32 | An arm is never behind more than one config attempt |
| LS-33 | State freshness |
| LS-34 | Baud switch |
| LS-35 | Reply timeout by owner |
| LS-36 | Admit rule |
| LS-37 | ACK burst: 20 replies in 0.3 s, none dropped from the ring |
| LS-38 | Two columns at once: a session, a capture and an arm |
| LS-39 | ENROL against a session |
| LS-40 | "Ask me" during a capture |
| LS-41 | The kick starts the gap |
| LS-42 | A command in the restart wait |
| LS-43 | A late access denied after a pre-emption |
| LS-44 | A second cloud login inside the cloud's own session is dropped |

**Cloud role.**

| Id | Scenario |
|---|---|
| CL-01 | Connect, HELLO first, message ids from the stored mark |
| CL-02 | Resends: in flight, queued, remembered, and an unanswered read |
| CL-03 | Cloud link lost: the queued request is never acknowledged |
| CL-04 | Download cache: served after one real cycle, a miss falls back on the next cycle, any panel change expires it, the master's own ... |
| CL-05 | ACK matching, resend after 5 s, close after the third try |
| CL-06 | The cloud's disconnect: acknowledged, closed, redial after 10 s |
| CL-07 | Pause and resume with the master's state |
| CL-08 | Receive watchdog and idle HELLO |
| CL-09 | Keep-alive: the request bytes, the interval, failure counting, and the two pauses: it runs while the link is paused for the master's start, and stops when the panel is unreachable |
| CL-10 | Dry run |
| CL-11 | The unsolicited table |

**Film streaming.**

| Id | Scenario |
|---|---|
| FS-01 | The first file waits |
| FS-02 | A clean capture of 11 files: 11 POSTs in index order, each with count 11, pictures then audio |
| FS-03 | A resent file that was already posted is acknowledged and not posted |
| FS-04 | A bad CRC: status 1 twice, then status 0 and the file is lost |
| FS-05 | The capture goes quiet after the count was declared |
| FS-06 | Slow uplink |
| FS-07 | A failed POST is retried once after 2 s, before the next file |
| FS-08 | A fatal reply ends the cloud posting for this capture |
| FS-09 | Keep-alive priority |
| FS-10 | The stall test with a full capture: TLS stalls of 5 s and 15 s, zero UART bytes lost, every image acknowledgement inside its limit |
| FS-11 | Home Assistant |
| FS-12 | Origin |
| FS-13 | A new capture id closes the capture before it |
| FS-14 | Two captures: their files never interleave in the POSTs |
| FS-15 | A header that declares more than a slot: status 0, lost, nothing stored |
| FS-16 | Park, a master restart or flood silence in the middle of a capture: every slot is cleared, no acknowledgement is written |
| FS-17 | Privacy |
| FS-18 | Connection reuse on and off, against each value of the mock's `film_conn` |
| FS-19 | Cloud posting off: every capture is acknowledged and offered, nothing is posted |
| FS-20 | Golden request |
| FS-21 | Resend of a file that waits for the count |
| FS-22 | Resend of a file that is POSTING |
| FS-23 | Resend of a file that is HELD |
| FS-24 | A file that is always damaged: the attempt count survives the slot |
| FS-25 | Second chance for Home Assistant on a resend |
| FS-26 | A zone byte that is not BCD, and a cloud hang-up before the first header |

**Boot and recovery.**

| Id | Scenario |
|---|---|
| BR-01 | Clean boot, disarmed, stored baud right |
| BR-02 | Stored baud 38400, panel at 38400 |
| BR-03 | Stored baud wrong |
| BR-04 | The panel is in a download session at boot |
| BR-05 | The panel is in installer programming at boot (the mock's installer period) |
| BR-06 | Armed at boot (home, away, exit delay) |
| BR-07 | In alarm at boot |
| BR-08 | Panel silent at boot, and silent after 10 minutes of running, in PowerLink and in Standard mode |
| BR-09 | The mock denies every login |
| BR-10 | The mock never sends its keep-alive after ENROL |
| BR-11 | Kill during a session: after the 09, after the 3C, after the command, after the reply |
| BR-12 | Kill during an image: after the header, in the data, between F4-07 and F4-10 |
| BR-13 | Kill between ENROL and the panel's keep-alive |
| BR-14 | Kill during the start-up download: after the login, after block 10, at the EXIT |
| BR-15 | Kill at the login: the 0x24 is written, the 3C not yet read |
| BR-16 | Kill after an arm was written |
| BR-17 | PowerLink lost while disarmed, and while armed |
| BR-18 | Boot loop: the binary is killed 40 times just after its login |
| BR-19 | The mock refuses the baud change |
| BR-20 | Park at every step of a session, of a download, of a capture and of a cloud request |
| BR-21 | Each store record blank, and each corrupt |
| BR-22 | Status flood |
| BR-23 | RETIRED on 17 Dec 2026 |
| BR-24 | The mock keeps reading "downloading" after the EXIT |
| BR-25 | No network and no Home Assistant from boot |
| BR-26 | The code check |
| BR-27 | One watchdog expiry outside PowerLink |
| BR-28 | The panel is armed between two login tries |
| BR-29 | The mock stalls every download: `download_failed` and its retries |
| BR-30 | A disarm right after a reset in an entry delay |
| BR-31 | Kill during a `set_setting` job |
| BR-32 | Kill during an enrol or a remove |
| BR-33 | The quiet-panel detector |

## 7. Vector families

Defined by `tools/exporter/families.py` and listed in `vector-format.md` section 4, which is generated. The committed files are `tests/vectors/<family>.jsonl`. 76 families, 9,940 vectors. A family name is the `fn` value of every line of its file. The short names that `arbiter-manager-triage.md` used before consolidation (`classify`, `is_reply`, `b0_match`, `synth_ack`, `canonical_ack`, `f4_acks`, `f4_assemble`, `backoff`, `ka_reply`, `camera_number`, `cfg_match`) are retired and must not be used.

| Family | Id prefix | Vectors | Reflects (Python) |
|---|---|---|---|
| `codec_crc16` | `codec-01` | 7 | `pl31.codec.crc16_arc` |
| `codec_checksum` | `codec-02` | 75 | `pl31.codec.panel_checksum, panel_checksum_alt, build_panel_frame` |
| `codec_frame_valid` | `codec-03` | 336 | `pl31.codec.panel_frame_valid` |
| `codec_redact` | `codec-04` | 187 | `pl31.codec.redact_panel` |
| `codec_mask_id` | `codec-05` | 6 | `pl31.codec.mask_panel_id` |
| `codec_next_id` | `codec-06` | 8 | `pl31.codec.next_msg_id` |
| `codec_id_ahead` | `codec-07` | 12 | `pl31.codec.msg_id_ahead` |
| `codec_cloud_build` | `codec-08` | 39 | `pl31.codec.build_frame` |
| `codec_cloud_parse` | `codec-09` | 41 | `pl31.codec.parse_frame` |
| `codec_cloud_reader` | `codec-10` | 76 | `pl31.codec.Pl31Reassembler.feed, reset` |
| `codec_panel_reader` | `codec-11` | 773 | `pl31.codec.PanelFrameReassembler.feed, reset` |
| `codec_length_table` | `codec-12` | 288 | `pl31.codec.PANEL_LENGTHS, PANEL_F4_LENGTHS` |
| `codec_cloud_seal` | `codec-13` | 14 | `pl31.codec.build_encrypted_frame` |
| `codec_cloud_unseal` | `codec-14` | 27 | `pl31.codec.parse_frame, decrypt_frame` |
| `dc09_key` | `dc09-01` | 12 | `pl31.dc09.key_error, parse_key` |
| `dc09_timestamp_format` | `dc09-02` | 8 | `pl31.dc09.format_timestamp` |
| `dc09_timestamp_parse` | `dc09-03` | 19 | `pl31.dc09.parse_timestamp` |
| `dc09_skew` | `dc09-04` | 11 | `pl31.dc09.skew_ok` |
| `dc09_pad` | `dc09-05` | 59 | `pl31.dc09.pad_length, make_pad` |
| `dc09_aes` | `dc09-06` | 19 | `pl31.dc09.AesCbc.encrypt, decrypt` |
| `dc09_seal` | `dc09-07` | 54 | `pl31.dc09.seal` |
| `dc09_unseal` | `dc09-08` | 119 | `pl31.dc09.unseal` |
| `arb_classify` | `arb-01` | 129 | `pl31.arbiter.classify_cloud_payload` |
| `arb_single` | `arb-02` | 122 | `pl31.arbiter.is_single_frame` |
| `arb_request_items` | `arb-03` | 25 | `pl31.arbiter.b0_request_items` |
| `arb_reply_records` | `arb-04` | 34 | `pl31.arbiter.b0_reply_records` |
| `arb_is_reply` | `arb-05` | 422 | `pl31.arbiter.is_reply` |
| `arb_image_acks` | `arb-06` | 5 | `pl31.arbiter.f4_image_acks` |
| `arb_canonical_ack` | `arb-07` | 7 | `pl31.arbiter.Uplink.on_panel_frame` |
| `arb_class_sets` | `arb-08` | 256 | `pl31.arbiter.DEFAULT_NEVER_FORWARD, DOWNLOAD_TYPES, NO_HOST_ACK, DOWNLOAD_REQUESTS, NO_REPLY_REQUESTS` |
| `arb_sensitive_index` | `arb-09` | 320 | `pl31.arbiter.SENSITIVE_B0_INDEXES, panel_config.engine.PanelConfigEngine._check_index` |
| `sess_payload` | `sess-01` | 179 | `pl31.session.synth_ack, is_disconnect` |
| `sess_update_reply` | `sess-02` | 11 | `pl31.session.parse_update_reply` |
| `sess_log_raw` | `sess-03` | 24 | `pl31.session._mask_raw, _raw_for_log` |
| `sess_delays` | `sess-04` | 36 | `pl31.session.CloudSession._backoff_base, _next_backoff` |
| `frm_checksum` | `frm-01` | 66 | `panel_config.frames.checksum` |
| `frm_build` | `frm-02` | 129 | `panel_config.frames.build` |
| `frm_build_b0` | `frm-03` | 13 | `panel_config.frames.build_b0` |
| `frm_read_req` | `frm-04` | 11 | `panel_config.frames.read_req` |
| `frm_write_req` | `frm-05` | 10 | `panel_config.frames.write_req` |
| `frm_index_read` | `frm-06` | 8 | `panel_config.frames.b0_read_index, index_read_req` |
| `frm_table_read` | `frm-07` | 12 | `panel_config.frames.table_read_req` |
| `frm_enrol` | `frm-08` | 15 | `panel_config.frames.enrol_req` |
| `frm_delete` | `frm-09` | 11 | `panel_config.frames.delete_req` |
| `frm_partition` | `frm-10` | 10 | `panel_config.frames.partition_req` |
| `frm_index_write` | `frm-11` | 10 | `panel_config.frames.index_write_req` |
| `frm_table_write` | `frm-12` | 10 | `panel_config.frames.table_write_req` |
| `frm_is_valid` | `frm-13` | 186 | `panel_config.frames.is_valid` |
| `frm_reader` | `frm-14` | 1394 | `panel_config.frames.FrameReader.feed, reset` |
| `frm_predicates` | `frm-15` | 170 | `panel_config.frames.frame_type, is_ack, is_session_ack, is_normal_ack, is_busy` |
| `frm_parse_3f` | `frm-16` | 78 | `panel_config.frames.parse_3f` |
| `frm_parse_3c` | `frm-17` | 78 | `panel_config.frames.parse_3c` |
| `frm_parse_b0` | `frm-18` | 81 | `panel_config.frames.parse_b0, b0_records` |
| `frm_index_reply` | `frm-19` | 84 | `panel_config.frames.parse_b0_index, parse_index_reply` |
| `frm_table_reply` | `frm-20` | 84 | `panel_config.frames.parse_table_reply` |
| `frm_redact` | `frm-21` | 1342 | `panel_config.frames.redact` |
| `xport_auto_ack` | `frm-22` | 256 | `panel_config.transport.NO_ACK` |
| `film_crc` | `film-01` | 10 | `pl31.film.f4_crc16` |
| `film_camera` | `film-02` | 256 | `pl31.film.camera_number` |
| `film_body` | `film-03` | 5 | `pl31.film.film_body` |
| `film_assembler` | `film-04` | 12 | `pl31.film.F4Assembler.feed, FilmFile.file_type` |
| `film_post` | `film-05` | 15 | `pl31.film.FilmUploader._post, film_body` |
| `film_upload` | `film-06` | 11 | `pl31.film.FilmUploader.upload` |
| `ka_body` | `ka-01` | 3 | `pl31.keepalive.build_body` |
| `ka_poll` | `ka-02` | 17 | `pl31.keepalive.UpdateKeepAlive.poll_once, _post, next_interval, wants_connect` |
| `ka_interval` | `ka-03` | 25 | `pl31.keepalive.next_interval, wants_connect` |
| `http_reply` | `ka-04` | 20 | `pl31.keepalive._read_reply` |
| `smap_filename` | `smap-01` | 4 | `panel_config.settings_map.map_filename` |
| `smap_setting` | `smap-02` | 120 | `panel_config.settings_map.SettingsMap.get, Setting.nbytes, end, mask, partial, writable` |
| `smap_sensitive` | `smap-03` | 83 | `panel_config.settings_map.SettingsMap.is_sensitive` |
| `smap_decode` | `smap-04` | 388 | `panel_config.settings_map.SettingsMap.decode` |
| `smap_encode` | `smap-05` | 789 | `panel_config.settings_map.SettingsMap.encode` |
| `eng_route` | `eng-01` | 119 | `panel_config.engine.PanelConfigEngine._route, needs_session` |
| `eng_plan` | `eng-02` | 17 | `panel_config.engine.PanelConfigEngine._plan` |
| `eng_describe` | `eng-03` | 62 | `panel_config.engine.PanelConfigEngine._describe` |
| `eng_frames` | `eng-04` | 166 | `panel_config.engine._login_answer, _session_over, _session_over_shared, _why` |

## 8. YAML options

Defined in `yaml-schema.md` section 3. One `visonic:` block. Every option is a build option. Every allow flag defaults to off.

| Option | Type | Default | Section |
|---|---|---|---|
| `id` | id | generated | 3.1 |
| `uart_id` | id of a `uart:` | the only UART if there is one | 3.1 |
| `mode` | `master`, `observer` | `master` | 3.1 |
| `panel.type` | `powermaster_30` | `powermaster_30` | 3.2 |
| `panel.maps` | list of map names | `[pmax_8_63]` | 3.2 |
| `panel.map_variant` | `full`, `lean` | `full` | 3.2 |
| `panel.download_code` | string, secret | required | 3.2 |
| `panel.user_code` | string, secret | required | 3.2 |
| `panel.exit_delay` | time, 0 to 255 s | unset | 3.2 (added 19 Dec 2026: only told in `esphome.visonic_alarm_event`) |
| `panel.entry_delay` | time, 0 to 255 s | unset | 3.2 (added 19 Dec 2026: the same) |
| `panel.panel_id` | string, secret | required when `cloud.enabled` | 3.2 |
| `panel.baud` | `auto`, `9600` | `auto` | 3.2 |
| `boot.hold` | duration | 20 s | 3.2 |
| `boot.hold_zone_list` | duration | 90 s | 3.2 |
| `zones.slots` | int | 36 | 3.3 |
| `zones.entities` | list of `state`, `trigger`, `battery_low`, `trouble`, `tamper` | `[state, trigger, battery_low, trouble]` | 3.3 |
| `zones.trigger_pulse` | bool | false | 3.3 |
| `zones.trigger_hold` | duration | 120 s | 3.3 |
| `zones.device_class` | a binary sensor device class, or `auto` | `window` | 3.3 |
| `zones.overrides` | map of slot number to `{device_class, disabled_by_default}` | empty | 3.3 |
| `home_assistant.allow_arm` | bool | false | 3.4 |
| `home_assistant.allow_disarm` | bool | false | 3.4 |
| `home_assistant.allow_bypass` | bool | false | 3.4 |
| `home_assistant.allow_mute` | bool | false | 3.4 |
| `home_assistant.allow_panic` | bool | false | 3.4 |
| `home_assistant.allow_siren` | bool | false | 3.4 |
| `home_assistant.allow_capture_request` | bool | false | 3.4 |
| `home_assistant.arm_home_instant` | bool | false | 3.4 |
| `home_assistant.arm_away_instant` | bool | false | 3.4 |
| `cloud.enabled` | bool | false | 3.5 |
| `cloud.dry_run` | bool | false | 3.5 |
| `cloud.host` | string | required when enabled | 3.5 |
| `cloud.port` | port | required when enabled | 3.5 |
| `cloud.https_port` | port | required when enabled | 3.5 |
| `cloud.keepalive_path` | string | `/scripts/update.php` | 3.5 |
| `cloud.film_path` | string | as `SRC/cloud_uplink.py:75` | 3.5 |
| `cloud.tls_verify` | `none`, `ca` | required when enabled | 3.5 |
| `cloud.ca_certificate` | PEM text | none | 3.5 |
| `cloud.module` | map: `hw_version`, `sw_version`, `variant`, `interface`, `account`, `protocol_version`, `upgrade_status` | the values the Python sends today ... | 3.5 |
| `cloud.encryption_key` | string, secret | none | 3.5 |
| `cloud.start_id` | int | 6000 | 3.5 |
| `cloud.session_keepalive` | duration | 0 s (off) | 3.5 |
| `cloud.allow_arm` | bool | false | 3.5 |
| `cloud.allow_mute` | bool | false | 3.5 |
| `cloud.allow_write` | bool | false | 3.5 |
| `cloud.allow_download` | bool | false | 3.5 |
| `cloud.allow_code_reads` | bool | false | 3.5 |
| `cloud.allow_images` | bool | false | 3.5 |
| `cloud.film_connection` | `per_file`, `per_capture` | `per_file` | 3.5 |
| `config.enabled` | bool | false | 3.6 |
| `config.allow_write` | bool | false | 3.6 |
| `config.allow_enrol` | bool | false | 3.6 |
| `config.entities` | list of settings map keys | the 8 of `ha-surface.md` section 2.3 | 3.6 |
| `captures.slots` | int | 2 | 3.7 |
| `captures.slot_size` | bytes | 16384 | 3.7 |
| `captures.backpressure` | `pace_then_drop`, `drop`, `pace` | `pace_then_drop` | 3.7 |
| `captures.request_queue` | int | 5 | 3.7 |
| `captures.fetch_hold` | duration | 30 s | 3.7 |
| `captures.endpoint.enabled` | bool | false | 3.7 |
| `captures.endpoint.port` | port | 8080 | 3.7 |
| `captures.endpoint.token` | string, secret | required when the endpoint is enabled | 3.7 |
| `actions.response_size` | bytes | 4096 | 3.8 |
| `actions.inline_wait` | duration | 20 s | 3.8 |
| `diagnostics.frame_log` | `none`, `redacted` | `none` | 3.9 |
| `diagnostics.extra_entities` | list of `trouble_detail`, `panel_event` | empty | 3.9 |
| `entities` | map of entity key to `{icon, disabled_by_default, internal}` | empty | 4 |
| `timing.<key>` | a timing row marked "yes" | the row's default | 5 |
| `advanced.<key>`, with `advanced.bench: true` on a device build | a timing row marked "adv" | the row's default | 5 |
| `advanced.ack_policy` | `spaced`, `prompt` | `spaced` | 5 |
| `advanced.image_ack` | `two_step`, `paired` | `two_step` | 5 |

Build rules R1 to R22 are defined in `yaml-schema.md` section 2. Host-only options of the built skeleton (`host_serial`, `https_stub_port`, `self_test`) are in `components/README.md` and are not part of the device schema.

## 9. Entities

Defined in `ha-surface.md`: panel level in section 2, config entities in section 2.3, per slot in section 3. The compiled name is identity: Home Assistant builds the unique id from it, so it never changes after cutover. `NN` is the slot, `01` to `64`.

| Key | Name as compiled | Type | Built when |
|---|---|---|---|
| `alarm` | `Alarm` | alarm_control_panel | always |
| `panel_state` | `Panel state` | text_sensor | always |
| `ready` | `Ready` | binary_sensor | always |
| `alarm_type` | `Alarm type` | text_sensor | always |
| `last_event` | `Last event` | text_sensor | always |
| `panel_link` | `Panel link` | binary_sensor | always |
| `panel_mode` | `Panel mode` | text_sensor | always |
| `limited_reason` | `Limited mode reason` | text_sensor | always |
| `code_mismatch` | `Code mismatch` | binary_sensor | always |
| `panel_trouble` | `Panel trouble` | binary_sensor | always |
| `last_command` | `Last command` | text_sensor | always |
| `store_reset` | `Store reset` | binary_sensor | always |
| `restart_needed` | `Restart needed` | binary_sensor | always |
| `safe_to_update` | `Safe to update` | binary_sensor | always |
| `capture_active` | `Capture active` | binary_sensor | always |
| `captures_queued` | `Captures queued` | sensor | always |
| `capture_zone` | `Capture zone` | sensor | always |
| `last_capture` | `Last capture` | text_sensor | always |
| `cloud_link` | `Cloud link` | binary_sensor | `cloud.enabled` |
| `cloud_state` | `Cloud state` | text_sensor | `cloud.enabled` |
| `alarm_cause` | `Alarm cause` | text_sensor | always (added 19 Dec 2026) |
| `alarm_source` | `Alarm source` | text_sensor | always (added 19 Dec 2026) |
| `alarm_zone` | `Alarm zone` | sensor | always (added 19 Dec 2026) |
| `refresh_config` | `Refresh panel config` | button | `config.enabled` |
| `EE_KP_BEEPS_VOL_LEVEL` | `Keypad beeps volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_CHIME_SIGNAL_VOL_LEVEL` | `Chime volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_EXIT_ENTRY_BEEPS_VOL_LEVEL` | `Exit/entry beeps volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_CONFIRM_BEEPS_VOL_LEVEL` | `Confirmation beeps volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_TROUBLE_BEEPS_VOL_LEVEL` | `Trouble beeps volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_VOICE_VOLUME_VOL_LEVEL` | `Voice volume` | select | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_VOICE_OPTIONS` | `Voice prompts` | switch | `config.enabled` and the key is in `config.entities` (the default list) |
| `EE_SQUAWK_OPTION` | `Squawk` | switch | `config.enabled` and the key is in `config.entities` (the default list) |
| `state` (per slot) | `Zone NN` | binary_sensor | always |
| `trigger` (per slot) | `Zone NN trigger` | event, type `triggered` | in the default set of `zones.entities` |
| `bypass` (per slot) | `Zone NN bypass` | switch | only when `home_assistant.allow_bypass` is true |
| `battery_low` (per slot) | `Zone NN battery low` | binary_sensor | in the default set of `zones.entities` |
| `trouble` (per slot) | `Zone NN trouble` | binary_sensor | in the default set of `zones.entities` |
| `tamper` (per slot) | `Zone NN tamper` | binary_sensor | only when listed in `zones.entities` |

Optional entities that `diagnostics.extra_entities` can turn on: `trouble_detail`, `panel_event`. Their compiled names are fixed when they are first built. Slot shapes (`ha-surface.md` section 3.2): `contact`, `trigger`, `contact_trigger`, `none`, `unknown`.

## 10. Actions, error codes and events

Actions are defined in `ha-surface.md` section 7.1. Home Assistant shows each as `esphome.<node>_<name>`.

| Action | Mode | Gate |
|---|---|---|
| `arm` | status | `home_assistant.allow_arm`, and `allow_disarm` as well for a change of mode while armed (G-N24) |
| `disarm` | status | `home_assistant.allow_disarm` |
| `panel_command` | status | `allow_mute`, `allow_panic`, `allow_siren` |
| `set_bypass` | status | `home_assistant.allow_bypass` |
| `request_capture` | optional | `home_assistant.allow_capture_request` |
| `capture_index` | only | `captures.endpoint.enabled` |
| `status` | only | none |
| `zone_info` | only | none |
| `get_settings` | only | `config.enabled` |
| `get_setting` | only | `config.enabled` |
| `set_setting` | optional | `config.allow_write` |
| `refresh_start` | optional | `config.enabled` |
| `enrol_start` | optional | `config.allow_enrol` |
| `remove_start` | optional | `config.allow_enrol` |
| `job_status` | only | none |

Error codes of a failed action, of `Last command` and of `command_failed`. Defined in `ha-surface.md` section 7.3: `gate_off`, `not_ready`, `not_disarmed`, `busy`, `denied`, `budget`, `invalid`, `unknown_key`, `no_map`, `sensitive`, `read_only`, `verify_failed`, `zone_occupied`, `queue_full`, `timeout`, `unknown_job`, `interrupted`, `internal`. 18 codes: `interrupted` was added after the Phase 1 review.

Events on the Home Assistant bus. Defined in `ha-surface.md` section 8. The fields of the two capture events are owned by `film-streaming.md` section 9.

| Event | Section | Fired |
|---|---|---|
| `esphome.visonic_panel_event` | 8.1 | once per coalesced panel event |
| `esphome.visonic_zone_trigger` | 8.2 | once per trigger report |
| `esphome.visonic_capture_file` | 8.3 | once per capture file, when it is readable |
| `esphome.visonic_capture` | 8.4 | once per capture, when it ends |
| `esphome.visonic_job_done` | 8.5 | when a config job ends |
| `esphome.visonic_command_failed` | 8.6 | when a command that entered the command function was refused or failed |
| `esphome.visonic_alarm_event` | 8.8 | on an exit or entry delay, an arm, a disarm, an alarm and its end, the siren (added 19 Dec 2026). Types: `exit_delay`, `entry_delay`, `armed`, `disarmed`, `triggered`, `alarm_cancelled`, `siren_on`, `siren_off` |

`esphome.visonic_panel_event` gained two fields on 19 Dec 2026, after `time`: `category`
(`system`, `alarm`, `tamper`, `panic`, `fire`, `emergency`, `gas`, `flood`, `temperature`,
`cancel`, `arm`, `disarm`, `battery`, `power`, `jamming`, `comms`, `trouble`) and `restore`
(`0` or `1`). `time` is now ISO 8601 UTC from the wall clock.

The Home Assistant package `ha-package/visonic_notify.yaml` (added 19 Dec 2026,
`ha-surface.md` section 8.8) uses these names: automations `visonic_notify_alarm`,
`visonic_notify_alarm_cause`, `visonic_notify_countdown`, `visonic_notify_trouble`; the
switch `input_boolean.visonic_pushes`; the zone-name map `sensor.visonic_zone_names`
(attribute `names`).

The event entity `Zone NN trigger` has one event type: `triggered`. The capture endpoint has one request: `GET /capture/<capture_id>/<index>` with the header `X-Capture-Token` (`ha-surface.md` section 9.2).

## 11. Store records and status values

Store records are defined in `options-and-state.md` section 6. Each is one `RecordId` of `core-contracts.md` section 9. They are built since 17 Dec 2026: the numbers, sizes and versions below are those of `components/visonic_core/vc_records.h` and `vc_store.h`, and they are fixed for life. `RecordId` 1 is the self-test record of the skeleton.

| Record | `RecordId` | Payload bytes | Version | Payload | Blank or corrupt |
|---|---|---|---|---|---|
| `zone_table` | 2 | 64 | 1 | per slot: enrolled or not, and the shape. 64 bytes | setup is held for the zone list. If that fails every slot is shown. `Store reset` on |
| `msgid` | 3 | 2 | 1 | the mark, 2 bytes | `cloud.start_id` |
| `baud` | 4 | 1 | 1 | 1 byte | probe 9600, then 38400 |
| `login_budget` | 5 | 1 | 1 | the token count | damaged or of another version: empty. Missing while `store_mark` is there: lost, empty. Missing with no `store_mark`: full only when `first_boot` is sound and fresh, else empty (G-N17). Until the Phase 1 review: "blank: full". Until the re-review: "missing with no `store_mark`: full" |
| `store_mark` | 6 | 1 | 1 | one byte, always the same value. Written once, after the first budget | missing: the store never held a budget |
| `first_boot` | 8 | 1 | 1 | the first-boot marker: `kFresh` written by the first-flash step, `kSpent` written by the firmware after the first budget and mark | missing, damaged or spent: not a new device |
| `job_marker` | 7, designed and not built | 4 | 1 | the operation, the kind of device, its number, a state byte | no job was interrupted |

The record types are `ZoneTableRecord`, `MsgIdRecord`, `BaudRecord` and `LoginBudgetRecord`. Each gives a safe value for every state a read can end in, and `record_was_reset(state)` is what turns `Store reset` on. A damaged `login_budget`, or one of another version, is an empty bucket. Only a record that was never written is a full one. The core review (finding 8) showed that the ESP32 store reports a damaged entry as never written, so since 18 Dec 2026 the budget is read through `load_login_budget`, which asks a second record, `StoreMarkRecord`: a budget that is missing while the mark is there was lost and is empty (`core-contracts.md` section 9, item 10). A store that has lost both records reads as a new device: that limit is stated in the code and in the contract. The header holds the records only: who writes each one, and when, comes with the role that owns it (`tests/native/test_records.cpp`).

Status values are one list for the whole core, defined in code: `components/visonic_core/vc_result.h`. `core-contracts.md` section 5 lists all twenty: `kOk`, `kTimeout`, `kCancelled`, `kNoMemory`, `kQueueFull`, `kOverflow`, `kBadArgument`, `kBusy`, `kLinkDown`, `kRefused`, `kBlank`, `kCorrupt`, `kOldVersion`, `kFailed`, and the six that came with the settings table module `vc_map`: `kNoMap`, `kNotFound`, `kSecret`, `kDeviceRecord`, `kBadValue`, `kNotSupported`. The list is append only. In the design, `kRefused` ends an operation and `kBusy` is one failed attempt that is retried (`line-scheduler.md` section 6.1). Work caps of the core: `kMaxTimersPerEntry`, `kMaxStepsPerEntry` (`vc_config.h`).

## 12. Fixture values

One set of made-up values for every fixture: vectors, traces, mock defaults and tests.

| Value | Frozen as | Defined in | State of the code on 17 Dec 2026 |
|---|---|---|---|
| Panel id | `1A2B3C` | `docs/design/README.md`, `vector-format.md` section 3 | used by the exporter, both mocks and the traces |
| Account | `000000` | `vector-format.md` section 3 | used by the exporter and the mock cloud |
| User code | 1234, on the wire `12 34` | `vector-format.md` section 3 | exporter: yes. Mock panel: yes, as its first user code. Mock cloud: yes, its arm and disarm requests carry it (`req.codes`). Since 17 Dec 2026 the firmware's user code is a build secret, so 1234 is also the `panel.user_code` of every host test YAML and of every replay |
| Download code | 5678, on the wire `56 78` | `vector-format.md` section 3, `tools/exporter/fixture.py` | exporter: yes. Mock panel: yes since 17 Dec 2026 (it held 8642 before). All 45 traces were recorded against it. Two also carry another code on purpose: MO-17 gives the master the wrong code 1111, and every login of MO-28 is a code pyvisonic guessed. Mock cloud: yes, its settings write carries it |
| A second user of the panel | 2468 | `mock-panel.md` section 4 | mock panel only. Use it where a test needs a code that is valid on the panel but is not the build's. The code check (BR-26) needs a build code that is neither |
| AES keys, timestamp, random source, filler | as `vector-format.md` section 3 | `vector-format.md` section 3 | exporter |
| Mock panel zones | six, as `mock-panel.md` section 4 | `mock-panel.md` | mock panel |

Every fixture uses the same two codes since 17 Dec 2026, when the mock panel was changed and
all traces were recorded again (`trace-format.md` section 9).
`tools/oracle/tests/test_traces.py` (`test_codes_are_the_fixture_codes`) checks the traces. No
real code, key or panel id is in any fixture: `tools/leak_check.sh --all` checks the ids, and
the scrubber's structural rules protect the codes.

## 13. Consolidation log

This section is the log of the consolidation pass, as it stood before the design questions were answered and
before the closure packages ran. Where a row ends in "section 14", that section now says
whether the item is done. Where
a row says "Decision" and "provisional", section 15 says how that decision was settled on 17 Dec
2026. Two rows were overtaken outright: row 15 (R-03 was answered with the user code in YAML)
and row 18 (R-06 was answered B, and gates G-N08 and G-N09 were retired).

What the consolidation pass found and what it did. "Evidence" means the sources settled it and
the documents were changed to agree. "Decision" means it is a judgement that needed a decision: the
documents use a provisional default and the ruling or question is named. "Project ruling" means
it is open, it needs no outside decision, and it has a default.

### 13.1 Conflicts reported by the packages

| # | From | Conflict | Outcome | How |
|---|---|---|---|---|
| 1 | HA surface | D1 marks mute, panic and siren DROP. The surface offers them behind flags | Evidence | PORT, gated: erratum E-10 in `reachability-crosscheck.md` section 11, gate G-N03. Whether the user wants them stays R-20 and Q6 |
| 2 | HA surface | G-H04 used a code supplied by Home Assistant | Evidence | G-H04 already said "ignored" when this pass began. The stale text in `ha-surface.md` sections 4.4 and 13 was removed |
| 3 | HA surface | four allow flags had no gate row | Evidence | G-C23, G-N21, G-N22 and G-N23 exist. The flag-to-gate map in `yaml-schema.md` section 2 was rewritten with gate ids |
| 4 | HA surface | the config engine needed three gates | Evidence | G-K12, G-N21, G-N22 |
| 5 | HA surface | T-A11 and T-A12 are 2 s and 10 s, the live values are 10 s and 30 s | Decision R-18 | a notice at the top of `timing-contract.md`. R-18 now needs a decision. Provisional: 2 s and 10 s |
| 6 | HA surface | timing rows wanted for the boot holds, the trigger hold, the inline wait and the job limits | Evidence | T-H01, T-H02, T-H04, T-H05 existed. T-H04 and T-H05 got C++ names. T-H07 was added. The job limits are T-M01 and T-M02 |
| 7 | HA surface | the 4 KB response buffer and the job table were not counted. Static RAM about 129,400 of 144,000 | Evidence, and a finding | `ha-surface.md` section 11.3 is the one sum. It was also missing the static worker stack and the frame pool: see 13.2, N1 |
| 8 | HA surface | the stock downloader can send headers | Evidence | `film-streaming.md` section 9 and U12 |
| 9 | HA surface | per-camera stills are camera entities on the Home Assistant side | Evidence | `film-streaming.md` section 9. The plan's wording changes: `plan-amendments-phase1.md` |
| 10 | HA surface | the alarm entity keeps its last value during the firmware's own sessions | Evidence | `ha-surface.md` section 4.2 stands. Recorded as an amendment |
| 11 | HA surface | a blank store with an unreadable zone list shows every slot | Evidence | `ha-surface.md` section 6, `boot-recovery.md` section 3 and gate G-N17 agree. Recorded as an amendment |
| 12 | HA surface | Q6 and Q7 overlap R-20 and R-05 | Evidence | each names its twin. One entry each in the design decisions (not published) |
| 13 | HA surface | a native event entity gives 5 entities per slot. G0 said 4 | Decision Q2 | provisional: 5. An amendment that waits for approval |
| 14 | HA surface | `yaml-schema.md` rule R3 cited a per-tag logger rule that does not exist | Evidence | R3 and check a now speak of the global level only |
| 15 | Scheduler | user codes in RAM only, and no download unless disarmed: after a restart while armed Home Assistant cannot disarm | Decision R-03 | provisional: fail closed, limited mode. First item for the user |
| 16 | Scheduler | the same rule contradicts G0's "copy upstream's restart" while armed | Decision R-28 | provisional: warm restart. An amendment that waits for approval |
| 17 | Scheduler | `cloud.allow_download` and `cloud.allow_images` are on live and off in the schema. A refused login makes the cloud hang up every 60 s | Decision Q7 and R-05 | schema default off. The example YAML has both on. `ha-open-questions.md` now tells the two apart |
| 18 | Scheduler | S6 as written is stricter than the Python. Two new filters | Decision R-06 | provisional: never forward. Gates G-C13, G-N08, G-N09 |
| 19 | Scheduler | asks for a build check against core dumps to flash | Evidence | rule R21 of `yaml-schema.md` is check m of `safety-gates.md`. Not built: section 14 |
| 20 | Scheduler | asks for a "limited mode reason" sensor | Evidence | entity `Limited mode reason` added to `ha-surface.md` section 2. Counts in section 11 redone |
| 21 | Scheduler | asks for a `film_connection` option | Evidence | `cloud.film_connection` in `yaml-schema.md` section 3.5 |
| 22 | Scheduler | asks for a `film_same_bytes` switch in the mock cloud | Evidence | recorded in `mock-cloud.md` section 15 as not built: section 14 |
| 23 | Scheduler | sibling documents adopted its names while it was still writing | Evidence | this index |
| 24 | Core | 256 byte coroutine frame blocks are tight | Evidence | Phase 5 entry condition in `plan-amendments-phase1.md` |
| 25 | Core | `film-streaming.md` assumed a whole-job time limit. `HttpsJobs` has a per-call I/O timeout, and a given-up job holds its slot. (Overtaken the same day: the worker has a whole-job limit, `HttpsRequest::job_timeout_ms`, section 17.5) | Evidence | `film-streaming.md` sections 4 and 8, `timing-contract.md` T-K06, T-F02, T-N06, `core-contracts.md` section 2 item 9. Phase 4 entry condition |
| 26 | Core | a store sync writes flash on the loop thread | Project ruling R-44, open | `line-scheduler.md` section 8 and `options-and-state.md` section 6 say when a record may be written. One case is not settled: the master's download mode holds several logins, and a write before each would fall inside a session. On the unverified list |
| 27 | Core | a UART receive overflow cannot be observed on the ESP32 | Evidence | on the unverified list |
| 28 | Oracle | pyvisonic never acknowledges the probe's reply (`parity.md` F1) | Decision R-35 | provisional: acknowledge it |
| 29 | Oracle | pyvisonic's flood silence (120 s) is longer than the panel's 100 s alive rule (F4) | Decision R-36 | provisional: copy |
| 30 | Oracle | pyvisonic logs in inside the session gap (F3) | Decision R-29 | provisional: wait out the gap |
| 31 | Oracle | pyvisonic leaves a 97 s gap on PowerLink loss (F6) | Decision R-37 | provisional: copy the 90 s |
| 32 | Oracle | a BAUD record means the master's UART only. `core-contracts.md` section 11 read otherwise | Evidence | section 11 reworded. The mock is built and tested that way |
| 33 | Oracle | traces add `t_us` and the channel `host` | Evidence | `docs/design/README.md` |
| 34 | Oracle | the mock's `image_07_without_10` defaults to resend. `film-streaming.md` said wait | Evidence | `film-streaming.md` section 13 already lists `resend` as the mock's default. The firmware's own default does not depend on it. `mock-panel.md` section 5.5 corrected |
| 35 | Oracle | siren, panic and mute have no oracle and no mock | Evidence | recorded as missing: `mock-panel.md` section 9, Phase 3 entry condition |
| 36 | Oracle | no runner drives the recorded scenarios live against the firmware | Evidence | recorded as missing: `trace-format.md` section 5.4, Phase 3 entry condition |
| 37 | Oracle | errors in the Phase 0 reachability reports | Evidence | errata E-01 to E-09 in `reachability-crosscheck.md` section 11, and the three design rows that had inherited them were corrected |
| 38 | Oracle | eight poll tags exercised but marked DROP | Project ruling R-38 | request PORT, reply STUB. The firmware keeps asking |
| 39 | Vectors | 12 tests classified differently in the two triage tables | Evidence | `arbiter-manager-triage.md` section 10 changed. The two now agree on all 292 rows |
| 40 | Vectors | different family names | Evidence | the exporter's names. Old short names retired |
| 41 | Vectors | `cfg_match` has no pure function | Evidence | eng-08 and eng-29 are scenarios of the config engine |
| 42 | Vectors | fixture codes must be the same everywhere | Evidence, and code to change | frozen in section 12. The mock panel, its traces and the mock cloud differ: section 14 |
| 43 | Vectors | the UART frame readers of the reference accept different input | Project ruling R-33 | settled 18 Dec 2026 from the three-way differential (`tests/scenarios/parity/reader_diff.jsonl`): the master's reader |
| 44 | Mock cloud | with the cache on, a read after a probe never reaches the panel | Project ruling R-34 | redesign in Phase 4. AR-42 is SUCCESSOR, not KEEP |
| 45 | Mock cloud | streaming cannot be told from today's upload by the declared count | Evidence | `film-streaming.md` section 14 names the switches to use |
| 46 | Mock cloud | a retry reposts a file. Three timers meet at 10 s. Every poll and file is a new handshake | Evidence | U13 in `film-streaming.md`. `timing-contract.md` X-3. `film-streaming.md` section 8 |
| 47 | Mock cloud | the build offers ECDHE only. A handshake-only probe is the cheapest real check | Decision R-42 | not run until approved. On the unverified list |
| 48 | Bench | the bench trace has `kind: bench_trace` and `oracle_tag: none` | Evidence | `docs/design/README.md` |
| 49 | Bench | the module's network cable in or out | Decision R-41 | provisional: out, and in only for the steps that need it |
| 50 | Bench | `bench/QUESTIONS.md` section F lists what the rig cannot answer | Evidence | carried into the unverified register of `plan-amendments-phase1.md` |

Of these 50 rows: 34 were settled by evidence. 12 became decisions (rows 5, 13,
15, 16, 17, 18, 28, 29, 30, 31, 47 and 49: R-18, Q2, R-03, R-28, R-05 with Q7, R-06, R-35,
R-36, R-29, R-37, R-42 and R-41). 4 became project rulings that need no outside decision: R-38 was
made in this pass, R-33 and R-34 are open with a default, and R-44 is open with none.

Five of the rows settled by evidence are settled on paper only and still need code or test
work: 19 (the core-dump build rule), 22 (`film_same_bytes`), 35 (a mock and an oracle for mute,
panic and siren), 36 (the scenario runner) and 42 (one fixture download code). Section 14 has
the list.

### 13.2 Found in this pass, not on the list

| # | Finding | Outcome |
|---|---|---|
| N1 | The static RAM sum left out two items that the built skeleton made static: the HTTPS worker stack and its task block (8,536 bytes) and the frame pool (2,072). With them the estimate is about 140,100 of 144,000 on the size gate's reading. Spike A set that gate with the stack on the heap | `ha-surface.md` section 11.3, `core-contracts.md` section 4. Decision R-45 for the user, because G0 set the gate. Provisional: 144,000 |
| N2 | `vector-format.md` (generated) says "Nothing here was captured from a panel". `scrubber.md` says 73 frames come from reference tests whose own header says they were captured. `README.md` allows them | Decision R-43. Provisional: they stay. The generator's sentence is wrong: section 14 |
| N3 | `boot-recovery.md` section 6 used a `reconnect` action. The surface has none | It is a restart of the node |
| N4 | `safety-gates.md` section 6 had its points in the order 5, 7, 6. A rendered list renumbers them, so "point 7" pointed at the wrong paragraph | Reordered. No number changed |
| N5 | R-27's default named a "safe to update" sensor that the surface does not have | The default is "park only". The sensor is an option |
| N6 | `advanced: ack_policy` and `image_ack: paired` were named by two documents and had no schema row | `yaml-schema.md` section 5 |
| N7 | The built rule for the transmit ring (512 bytes) was not in `yaml-schema.md` | R13 |
| N8 | T-H04 and T-H05 had no C++ name, so no YAML key could be derived | `kZoneTriggerHoldMs`, `kActionInlineWaitMs` |
| N9 | `arbiter-manager-triage.md` MG-60 pointed at `boot-recovery.md` section 6 for park. Park is section 7 | Corrected |
| N10 | The `lost` field of the capture event had three causes in `ha-surface.md` and four in `film-streaming.md` | Four |
| N11 | In `open-rulings.md` the capture keys D2 and S2 read like the D2 report and invariant S2 | The word "capture" in front |
| N12 | With the siren trigger ported, its 1.0 s post-send delay comes back | `line-scheduler.md` section 7.3 |
| N13 | In limited mode mute, panic and siren are refused too: their frames carry the user code | `boot-recovery.md` section 3, `ha-surface.md` section 4.4 |
| N14 | The enrol retry period was "3 ticks, then 60" by reference to a report that was wrong on it | One number, T-N20, project ruling R-40 |
| N15 | The event log: one report dropped it, the other ported it | Ruling R-39: not ported. Asked as part of Q19 |
| N16 | The letters R, S, D, T, X, F, P, E, A, B, C and L are each used as an id prefix by more than one document | Section 1 says which ids are global and how a local one is written |
| N17 | The mock cloud's script cannot put a code into its arm and write frames, so the "mock must" of gates G-C05 and G-C06 cannot be met end to end yet | `mock-cloud.md` section 15: section 14 |
| N18 | The four store records have names and no `RecordId` numbers | Section 11. Numbers are given when each is built |
| N19 | `ha-surface.md` section 6 wrote `boot_hold`. The option is `boot.hold` | Corrected |
| N20 | `ha-platform-triage.md` section 8 put four questions to other packages | Three are settled and one is a task: the table at its end |
| N21 | `yaml-schema.md` section 3.7 still had an older set of option names in brackets | Removed |
| N22 | The two generated documents disagree on one family: `vector-format.md` says `ka_reply` is `ka_poll`, `test-triage.md` puts that test in `ka_interval` | `arbiter-manager-triage.md` follows `test-triage.md`. For the exporter: section 14 |

## 14. What the documents now say is wrong or missing in code

The consolidation pass may not touch code. It listed 24 items for the packages that own each
tool. Two packages closed Phase 1 on 17 Dec 2026 and did most of them. Item numbers are kept,
because code and other documents cite them (`tests/e2e/README.md`, `Makefile`,
`mock-panel.md`, `mock-cloud.md`, `trace-format.md`). New items take the next number.

### 14.1 Still open

| # | Where | What | Why, and when |
|---|---|---|---|
| 12 | `tests/native/vt_trace.*`, `tests/e2e/runner.py` | the rest of item 12. The trace walker has no master to walk: it is proven on a stand-in. The live runner does not compare a run with its oracle trace by the levels of `parity.md`. No `ls_`, `cl_`, `fs_`, `br_` or `ce_` scenario file exists | `trace-format.md` section 5.4. Phase 3 |
| 13 | `components/visonic/va_selftest.*`, `tests/e2e` | the rest of item 13. The stall gate runs against both real mocks, but its stream goes to a stand-in that counts bytes and sends prepared acknowledgements. There is no frame reader and no image path yet, the panel link is TCP and not a UART, and the acknowledgement frames and the keep-alive request are made by the runner | `tests/e2e/README.md`, "What it exercises, and what it does not". Phase 3 points it at the real image path, Phase 4 at the real request |
| 14 | `tools/leak_check.py` | it lacks five encodings that the scrubber's proof has | `scrubber.md` section 11, point 4. Not touched by either closure package |
| 18 | `tools/mock_cloud` | the rest of item 18: no expired chain. The tag SEEN LIVE on `tls.unverifiable` still rests on a note about dialling by address | `mock-cloud.md` section 15, item 4. Phase 4, with ruling R-46 |
| 25 | `components/visonic_core/vc_ports.h`, the callers of `HttpsSlot::start` | no job sets `job_timeout_ms` for its kind: every request has the 30 s default. `io_timeout_ms` is not sized with it, so one wait that stalls longer than the 10 s I/O timeout ends the job there, before its limit | `core-contracts.md` section 2.9, timing rows T-K06 and T-F02. Phase 4 |
| 26 | `components/visonic/va_https.cpp`, `va_tcp.cpp`, the esp32 halves | the whole-job limit on esp32 is written with the socket timeouts of esp-tls and has never run. `TcpLink` on esp32 is compiled and linked and has never run. On host `TcpLink` has met real sockets only in the harness of `make tcp-link`: no role dials with it | `components/README.md`. Phase 4, and hardware |
| 27 | `tests/` | TLS in the firmware is exercised by no test. A host build has none: the worker's stand-in speaks plain TCP and `tests/e2e/tls_shim.py` does the handshake | `tests/e2e/README.md`. The handshake time and heap on the ESP32 stay on the unverified list |
| 28 | `tests/e2e/runner.py`, the stall gate | the 50 ms limit on the gap between loop passes has about 10 ms of room on a loaded machine (largest gaps 28 to 41 ms). The runner sets an attempt aside when a thread that only sleeps was held up as well. One failure with a gap of 108 ms, before that thread existed, has no known cause | `tests/e2e/README.md`. `plan-amendments-phase1.md` section G.5 says what that means for trusting the gate |
| 29 | the image path, when it is built | the mock panel drops a second image acknowledgement that starts 21 ms after the first, under its 100 ms gap rule (`mock-panel.md` R01). The gate's stand-in leaves 150 ms. The real sequence of F4-07 and F4-10 must keep that quiet | found by the firmware closure package. Phase 3 |
| 30 | `tools/mock_panel` | the code check needs a mock whose user table does not hold the build's code. The user table cannot be set over the control port | `boot-recovery.md` BR-26, `mock-panel.md` section 9, item 6. Phase 3 |
| 31 | `components/visonic/__init__.py`, the schema | options of `yaml-schema.md` section 3 that the built schema does not have yet: `zones.entities` and the other zone options, `cloud.keepalive_path`, `film_path`, `module`, `start_id`, `session_keepalive` and `film_connection`, `config.entities`, the other `captures` options, `actions`, `diagnostics`, `entities`, `timing` | `components/README.md`. Each comes with its phase |
| 32 | `components/visonic/__init__.py`, rule R14 | it knows the default UART pins of the classic ESP32 only. A logger moved to other pins by hand is not seen | `components/README.md` |
| 33 | `tools/oracle` | the windows, knife-edges and sensitivity runs of `parity.md` were made on MO-01 to MO-36 and not on MO-37 to MO-45. No trace for the instant arm modes, `fire` and `emergency`, the bypass query, a refused bypass or set-baud, or the download's failure exits other than the stall | `trace-format.md` section 9, `reachability-crosscheck.md` section 12, point 4 |

### 14.2 Done

The proof is a make target or a test name, so that it can be run again at any commit.

| # | What was asked | What exists now | Proof |
|---|---|---|---|
| 1 | one fixture download code: the mock panel held 8642 | the mock panel holds 5678 and all traces were recorded again | `tools/oracle/tests/test_traces.py`, `test_codes_are_the_fixture_codes`. `tools/oracle/run.sh check` |
| 2 | the mock cloud's arm, disarm and write frames carried zero for a code | the script carries the fixture codes, and `user_code` and `download_code` set others (`req.codes`) | `tools/mock_cloud/tests/test_wire.py`, `test_the_mock_panel_takes_the_scripted_requests_as_they_are` |
| 3 | no `film_same_bytes` switch | the switch, the behaviour `film.same_bytes` and the profile `film_same_bytes_reject` | `tools/mock_cloud/tests/test_modes.py`, `test_same_bytes_under_two_indexes_are_refused_when_the_switch_says_so` |
| 4 | no model for mute or the siren trigger, and no scenario for mute, panic or siren | behaviours S18 and S19, traces MO-37, MO-38, MO-39 | `tools/mock_panel/tests/test_panel.py`, `test_mute_stops_the_siren_and_keeps_the_alarm_in_memory`, `test_siren_trigger_sounds_the_siren`, `test_siren_mode_command_raises_panic_fire_and_emergency`. `test_traces.py`, `test_the_commands_the_port_gates_each_have_a_trace` |
| 5 | no scenario for the watchdog, the 240 s silence, the panel's enrol request, a zone that appears and vanishes | MO-40 to MO-43. They produced errata E-13 and E-14 | `test_traces.py`, `test_every_scenario_has_a_trace_and_every_trace_a_scenario`. `tools/oracle/run.sh check` |
| 6 | the `a0` frames of MO-34 were not tagged `oracle_only` | tagged, with the host command and the entries handed to the host | `test_traces.py`, `test_event_log_lines_are_oracle_only` |
| 7 | `test-triage.md` said 12 rows of `arbiter-manager-triage.md` differ | the sentence is gone, and the generator refuses to write when a row differs | `python3 -B tools/exporter/triage.py --check` |
| 8 | `vector-format.md` named retired short family names and said nothing was captured from a panel | both sentences are corrected. No alias list is left | `python3 -B tools/exporter/formatdoc.py --check` |
| 9 | build rules R6 to R12 and R14 to R22 not built | all of R1 to R22 are built, each with a refused and an accepted YAML: 62 refused, 25 accepted | `make validate` |
| 10 | no time limit for a whole HTTPS job | `HttpsRequest::job_timeout_ms`, default 30 s, kept by the worker. What is left is item 25 | `tests/native/test_https.cpp`, `a_job_past_its_own_limit_ends_with_timeout_and_frees_the_worker`. `make tsan`. `make stall-gate`, scenario `gate_job_limit` |
| 11 | `RecordId` had only the self-test record | `RecordId` 2 to 5 in `vc_records.h` (section 11) | `tests/native/test_records.cpp`, `the_four_records_have_their_ids_sizes_and_versions_for_life` |
| 12 | nothing walks a trace, nothing drives a scenario live | the trace walker and the live host runner. What is left is in 14.1 | `tests/native/test_trace.cpp`, `trace_replay_passes_on_every_committed_scenario`. `make e2e` |
| 13 | the stall test did not run against the mock cloud and the mock panel | the stall gate against both: six scenarios, one of them the negative control. What is left is in 14.1 | `make stall-gate` |
| 15 | `tools/size_gate.py` held 144,000 | it holds 152,500 (ruling R-45) | `make size` |
| 16 | no check that curve P-256 is on with the cloud role | rule R22, in validation and on the built sdkconfig and ELF | `make validate`, `make layout-proof` |
| 17 | no `panel.user_code`, and secrets must not be `-D` flags | the secret is in the schema. Every build secret reaches C++ through `src/visonic_secrets.cpp` | `make secrets-proof`. `make host` searches every log of the host runs for the fixture codes |
| 18 | no mock cloud profile with a chain under its own root, and no step that reads a code-bearing setting | profiles `tls_probed` and `tls_probed_wrong_root`, step `code_read`, profiles `code_read` and `code_read_nodata`. What is left is in 14.1 | `tools/mock_cloud/tests/test_modes.py`, `test_a_client_that_pins_the_root_refuses_a_chain_under_another_root`. `tools/mock_cloud/tests/test_rejection.py`, class `CodeBearingRead` |
| 19 | no mock panel switch for a master that is not enrolled | `command_when_not_enrolled`, rule R07 | `tools/mock_panel/tests/test_panel.py`, `StrictRules.test_command_from_a_master_that_is_not_enrolled` |
| 20 | no scenario with a command in Standard mode | MO-44 and MO-45 | `test_traces.py`, `test_every_scenario_has_a_trace_and_every_trace_a_scenario` |
| 21 | `vector-format.md` said integers fit in 64 bits | it names the three wide masks and how they are written | `python3 -B tools/exporter/formatdoc.py --check` |
| 22 | `make test` needed the reference tree | `make test` runs without it, skips the one test that needs it and ends with a line that says so. `make check` refuses to run without it | `make make-selftest` |
| 23 | the host HTTPS stand-in had no connect timeout | every wait of the transport, the connect included, is cut to the I/O timeout and to what is left of the job | `make tsan`: a connect that is never answered must end with a timeout from the worker |
| 24 | writing an option by its name was not ported | `map_option_by_label`, and text in `map_encode` | `tests/native/test_map.cpp`, `an_option_is_written_by_its_name_and_a_name_that_fits_two_is_refused` |

Measured figures, each from the package that measured it, on 17 Dec 2026, esp32dev, compile
only. Settings table package (`make maps-proof`): the table for `pmax_8_63`, full variant, is
28,169 bytes of flash and no RAM. Firmware closure package (`make size`): the image is 853,936
bytes, 46.5% of the slot, and static RAM is 57,244 bytes against the gate of 152,500.

## 15. Decisions log

The log of the design questions and how each was answered is not published. The answers are
in the defining documents: each one names the ruling (R-NN) or question (QNN) it follows. The
names those answers added or retired are in sections 16 and 17.

## 16. Retired names

A retired name is never used again for anything.

| Name | Kind | Retired | Why, and what stands in its place |
|---|---|---|---|
| G-N08 | gate | 17 Dec 2026 | R-06 answered B. Nothing: a cloud read of panel memory is answered as the panel answers |
| G-N09 | gate | 17 Dec 2026 | R-06 answered B. Nothing: the firmware filters what the Python filters (G-C13) |
| BR-23 | scenario | 17 Dec 2026 | It was "eleven watchdog expiries in 24 h". No mode reaches that escalation (erratum E-13). BR-27: one watchdog expiry outside PowerLink |
| the watchdog's budget of ten expiries in 24 h (D1-3.5.5) | a rule of upstream, never given a constant here | 17 Dec 2026 | erratum E-13. Nothing: one expiry outside PowerLink asks for the state again and restarts nothing (`boot-recovery.md` row R18) |
| `gate_n08_cloud_read_of_code_bytes_refused`, `gate_n09_sensitive_table_reply_never_forwarded` | C++ test names | 17 Dec 2026 | their gates are retired |
| `gate_c13_code_bearing_reply_never_forwarded` | C++ test name | 17 Dec 2026 | `gate_c13_code_bearing_reply_only_when_asked` |
| `gate_h04_no_held_code_means_refuse` | C++ test name | 17 Dec 2026 | `gate_h04_code_from_home_assistant_is_ignored` |
| `gate_n12_config_traffic_never_reaches_cloud` | C++ test name | 17 Dec 2026 | `gate_n12_config_and_master_traffic_never_reaches_cloud` |
| `gate_n14_user_code_only_in_ram` | C++ test name | 17 Dec 2026 | `gate_n14_no_user_code_in_store_log_or_state` |
| `panel.user_code_slot` | YAML option | 17 Dec 2026 | R-03 answered. `panel.user_code`: the code itself |
| `no_code` | action error code | 17 Dec 2026 | R-03 answered. Nothing: a code is always held |
| `classify`, `is_reply`, `b0_match`, `synth_ack`, `canonical_ack`, `f4_acks`, `f4_assemble`, `backoff`, `ka_reply`, `camera_number`, `cfg_match` | short vector family names | consolidation | the exporter's names (section 7). `cfg_match` had no function behind it |
| `allow_ha_arm`, `allow_ha_disarm`, `allow_cloud_arm`, `allow_cloud_write`, `allow_cloud_download` | flat flag names | consolidation | the YAML paths (section 8) |
| `capture_slots`, `capture_slot_bytes`, `film_backpressure`, `boot_hold`, `boot_hold_zone_list` | older option names | consolidation | `captures.slots`, `captures.slot_size`, `captures.backpressure`, `boot.hold`, `boot.hold_zone_list` |
| a `reconnect` action | action, never built | consolidation | a restart of the node |
| `gate_h05_command_refused_in_download_and_recovery` | C++ test name | 18 Dec 2026 | `gate_h05_command_accepted_whenever_the_line_is_up` |
| DOWN | column of matrix B and of matrix C in `line-scheduler.md` | 18 Dec 2026 | WAIT and NOLINK. It merged states in which a command must be sent with states in which it cannot be |
| "Panel link timeout" | the name of timing row T-H03 | 18 Dec 2026 | "The master's verdict that the panel is silent". The sensor follows T-H08 |
| the OTA password, and "three different values" in rule R8 | build secret and rule | 18 Dec 2026 | the encrypted OTA of rule R7 uses the API key. R8 compares two values |

## 17. Names added by the packages that closed Phase 1

Two packages finished on 17 Dec 2026 after the registry above was written: the mocks and oracle
package, and the firmware package. These are the names they added. The defining document or
file is named with each group and wins if the two ever differ. The new scenarios MO-37 to MO-45
are in section 6 and the `RecordId` numbers in section 11.

### 17.1 Mock panel

Defined in `mock-panel.md` section 3 (the behaviour table, printed from
`tools/mock_panel/registry.py`) and section 4. The ids are local: "`mock-panel.md` R07".

| Name | Kind | What | Provenance |
|---|---|---|---|
| S18 | behaviour | a mute command (`a1`, mode 0b) stops the siren, as the end of the bell time does. The alarm stays in the alert memory | GUESS |
| S19 | behaviour | a siren trigger (`b0 00 3e`) sounds the siren for the bell time in any arm state, and is reported as event 05 | GUESS |
| S20 | behaviour | a device is enrolled or deleted at the panel itself. The panel says nothing: the master learns of it at its next poll of the zone tables | GUESS |
| R07 | strict rule | a command from a master that has not enrolled is obeyed if its code is right. The switch below makes the panel refuse it | GUESS |
| P03 | behaviour | the panel asks its master to enrol (`ab 0a` with 01) | FROM PYVISONIC'S PARSER. When a real panel sends it is a guess |
| `command_when_not_enrolled` | switch of R07 | `accept` (the default), `deny` (access denied), `ignore` (acknowledged, no effect). It covers arm, disarm, mute, the siren trigger, siren mode and bypass | |
| `add_zone()`, `remove_zone()`, `ask_to_enrol()`, `mute_siren()` | scripted events of the panel | on the control port: `zone N add`, `zone N remove`, `enrol_request`, `keypad mute`. `alarm siren` raises the siren alone | |

R06 was widened in the same package: mute and the two siren commands need a valid user code,
as arm and disarm do.

### 17.2 Mock cloud

Defined in `mock-cloud.md`: behaviour keys in section 4, the script in section 5, film switches
in section 6, profiles in section 8, TLS in section 9. Behaviour keys are global names.

| Name | Kind | What |
|---|---|---|
| `code_read` | script step, gate `code`, and a profile | a B0 setting read (sub 35) of one code-bearing index: 000f, the download code, unless `code_index` names another. Under the strict defaults the reply must carry the setting's data (ruling R-06, gate G-C13) |
| `code_index` | script setting | the index the `code_read` step asks for |
| `nodata` | expectation of a step (`--expect code=nodata`) | acknowledged, and no reply that counts as an answer. With `answer`, `ack`, `refuse` and `any` |
| `code_read_nodata` | profile | the same read, for a client that keeps codes from the service |
| `user_code`, `download_code` | script settings | the codes the arm, disarm and write requests carry. Four hex digits each. Default: the fixture codes |
| `film_same_bytes` | film switch, `accept` (default) or `reject` | a post whose bytes are already held under another index of the same capture (option B of ruling R-09) |
| `film_same_bytes_reject` | capture profile | that switch on `reject` |
| `tls_probed` | profile | the TLS that the real service showed in the probe: an RSA 4096 key, a chain of two certificates under one root of the mock's own, the name `localhost`, curve P-256 only |
| `tls_probed_wrong_root` | profile | as `tls_probed`, but every connection is offered a chain under a second root. A client that pins the first must refuse (ruling R-46) |
| `tls_cert=chain`, `tls_curves` (`any`, `p256`), `cert_names` | TLS settings | what `tls_probed` sets |
| `root_pem`, `root_sha256`, `cert_names`, `tls_cert`, `tls_curves` | keys of the ready line | what a pinning client needs |
| `req.codes`, `req.code_setting`, `tls.chain`, `tls.curve`, `film.same_bytes` | behaviour keys | 78 behaviours in all: 28 SEEN LIVE, 18 FROM THE REFERENCE CLIENT, 32 ASSUMED |
| `same_bytes` | transcript line kind | the note that a file's bytes were already held under another index |

### 17.3 Trace format

Defined in `trace-format.md`. No key and no rule of the format was removed.

| Name | Where | What |
|---|---|---|
| `oracle_only` on a `host` line | sections 4.3 and 5.3 | a command the firmware does not have, or an event of a behaviour that is not ported. Before, the key was on `panel` lines only. Today: the `event_log` command and its entries in MO-34 (ruling R-39) |
| `code=NNNN` in `args` | section 4.3 | the user code the caller supplied with a command of the arm family. A replay ignores it: the firmware has its code from the build. In MO-44 and MO-45 |
| `mute`, `panic`, `trigger`, `fire`, `emergency` | section 4.3, values of `cmd` | `trigger` is the siren. No trace holds `fire` or `emergency` |
| `WATCHDOG_TIMEOUT_RETRYING`, `PIN_REJECTED` | section 4.3, values of `cond` | now in a trace: MO-40 and MO-45 |

### 17.4 Errata and differences

| Name | Defined in | What |
|---|---|---|
| erratum E-13 | `reachability-crosscheck.md` section 11.1 | in PowerLink the watchdog cannot expire: PowerLink is declared lost at 100 ticks, 20 before the watchdog's 120. The escalation at the eleventh expiry has no path |
| erratum E-14 | `reachability-crosscheck.md` section 11.1 | in PowerLink the 240 s silence rule never fires: PowerLink lost comes first. It fires in Standard mode and while the master waits for its enrol |
| `parity.md` D18 | `parity.md` section 4 | a command in Standard mode always carries the build's user code. pyvisonic sends a zero code when its caller gives none |
| BR-27 | `boot-recovery.md` section 8 | one watchdog expiry outside PowerLink. It replaces the retired BR-23 |

### 17.5 Firmware

Defined in code. `components/README.md`, `tests/native/README.md` and `tests/e2e/README.md`
describe them, and `core-contracts.md` sections 2, 7, 9 and 10 carry the contract.

| Name | Kind | What |
|---|---|---|
| `HttpsRequest::job_timeout_ms` | field, `vc_ports.h` | the limit for a whole HTTPS job, kept by the worker. Default `kDefaultJobTimeoutMs`, 30000. 0 is refused with `kBadArgument` |
| `Ports::tcp` | member, `vc_core.h` | the core's `TcpClient`. `Ports` is now `clock`, `random`, `store`, `log`, `serial`, `https`, `tcp` |
| `TcpLink` | adapter class, `va_tcp.*` | the `TcpClient` adapter. `CONNECT_TIMEOUT_MS` is 10000. POSIX sockets on host, loopback only. lwIP sockets on esp32 |
| `TcpEvent` values `kConnected`, `kData`, `kClosed` | `vc_ports.h` | what `Core::on_tcp` is given |
| `RecordId` `kZoneTable` 2, `kMsgId` 3, `kBaud` 4, `kLoginBudget` 5 | `vc_store.h`, `vc_records.h` | section 11. `kSelfTest` is 1 |
| `ZoneTableRecord`, `MsgIdRecord`, `BaudRecord`, `LoginBudgetRecord`, `record_was_reset`, `ZoneShape` | `vc_records.h` | the record types, the test for `Store reset`, and the stored numbers of the slot shapes (0 not enrolled, 1 contact, 2 trigger, 3 contact and trigger, 4 none, 5 unknown) |
| `map_option_by_label` | function, `vc_map.h` | finds an option of a setting by its name, by the reference's rule. `map_encode` takes text through it |
| `visonic_secrets.cpp` | generated file, at the top of the build's `src/` | the one place the build secrets reach C++. Never a compiler flag |
| `gate`, `gate-inline` | values of `VCORE_SELFTEST` on a host build | the stall gate against the two mocks and its negative control. The other modes: unset, `stall`, `stall-inline`, `link`, `panel` |
| `VCORE_PANEL_PORT`, `VCORE_HTTPS_PORT` | environment of a host build | the ports a test picked. The address stays 127.0.0.1 |
| `gate_tls_slow_5`, `gate_tls_slow_15`, `gate_https_stall_5`, `gate_https_stall_15`, `gate_job_limit`, `gate_inline_control`, `boot` | scenarios of the live runner, `tests/e2e/scenarios/` | the six of the stall gate, and the boot of the skeleton. They are not oracle scenarios and have no id of section 6 |
| `ScriptedTcp` | test double, `tests/native/vt_stubs.*` | one outbound TCP connection whose far end is an echo |

Make targets. `make check` runs all of them.

| Target | What it proves |
|---|---|
| `make validate` | every `bad-*.yaml` in `tests/esphome/validate/` is refused for its stated reason, and every rule R1 to R22 has a refused and an accepted case |
| `make layout-proof` | where generated sources survive, that one core source serves all three builds, and the built sdkconfig for rules R21 and R22 |
| `make secrets-proof` | code generation with two sets of made-up secrets differs in `visonic_secrets.cpp` only, and a planted leak is found. It does not look at compiled output, `.esphome/storage/` or the compiler cache (security review, M7) |
| `make tcp-link` | `TcpLink` against a local echo server under the sanitizers, and a control build without its connect timeout that must fail |
| `make e2e` | the live host runner: `make e2e-tests` (the runner's own tests), then `make stall-gate` |
| `make stall-gate` | the six gate scenarios against the mock panel and the mock cloud, then one line about all of them |
| `make make-selftest` | a failing step fails its target, and `make test` without the reference tree skips one check and says so |

## 18. Phase 1 review log

Five adversarial reviews of 17 Dec 2026 checked the Phase 1 design. Their reports and the log
of where each finding was fixed are not published. Each defining document records what the
review changed in its own "Changed after the Phase 1 review" table, and section 19 lists every
name that was added or changed.

## 19. Names added and changed after the Phase 1 review

Every name that the repair pass of 18 Dec 2026 added or changed. The old value stays visible
here and in the "Changed after the Phase 1 review" table of the defining document.

**Added.**

| Name | Kind | Defined in |
|---|---|---|
| `cloud.allow_code_reads`, `cloud.allow_mute` | YAML options, allow flags, off in the schema | `yaml-schema.md` section 3.5 |
| G-C24, G-C25, G-N24 | gates | `safety-gates.md` sections 1 and 4 |
| `gate_c24_code_read_without_flag_is_acked_with_no_data`, `gate_c25_cloud_mute_refused_without_flag`, `gate_n24_mode_change_while_armed_needs_both_flags`, `gate_n04_no_repeat_login_after_the_panel_is_armed`, `gate_h05_command_accepted_whenever_the_line_is_up` | C++ test names | `safety-gates.md` |
| T-N21 `kStartLoginMax`, T-N22 `kStartFailedRetryMs`, T-N23 `kStartFaultRetryMs`, T-N24 `kMasterDownloadMaxHoldMs`, T-N25 `kAckRingCap`, T-H08 `kPanelQuietMs` (`timing.panel_quiet`), T-H09 `kCaptureRequestReadMs` | timing rows and constants | `timing-contract.md` sections 5 and 5b |
| `kCaptureTableCap` (2) | capacity of the capture table | `film-streaming.md` section 2 |
| R-47, R-48 | rulings | `open-rulings.md` |
| LS-37 to LS-44, BR-28 to BR-33, FS-21 to FS-26 | scenarios | section 6 |
| U14, U15 | unknowns of the capture path | `film-streaming.md` section 12 |
| M-ENR, M-PROBE, M-REST | request rows of the contention matrix | `line-scheduler.md` section 11 |
| WAIT, NOLINK | columns of the contention matrix, and "line up", "line down", "restart wait" | `line-scheduler.md` section 7.4 |
| `job_marker` | store record, `RecordId` 7, designed and not built | `options-and-state.md` section 6 |
| `store_mark`, `StoreMarkRecord`, `RecordId` `kStoreMark` 6, `load_login_budget`, `save_login_budget` | store record and its functions, built by the code package | `vc_records.h`, `core-contracts.md` section 9, item 10 |
| `SerialPort::tx_idle()` | interface function, built by the code package | `vc_ports.h`, `core-contracts.md` section 7 |
| `SecretPass`, `SecretGate::grant(Reason)`, `kMapAddressSpace`, `map_gate_index` | the capability for a secret and the total gate, built by the code package | `vc_map.h`, `core-contracts.md` section 13 |
| `interrupted` | action error code | `ha-surface.md` section 7.3 |
| P15, P16, P17, and loss L13 | package pieces, and a loss | `ha-migration-map.md` |
| R24, R25, and sections 2a and 2b | recovery rows and sections of `boot-recovery.md` | `boot-recovery.md` |
| sections 13 and 14 of `core-contracts.md`, and section 9 item 10 | the sensitive-setting gate, the open points, the budget on the real store | `core-contracts.md` |
| S-1 to S-14 | the sequences of the design review, walked in `line-scheduler.md` section 15 | `docs/reviews/phase1/design.md` |

**Changed.** Old value, then new.

| Name | Was | Is | Why |
|---|---|---|---|
| ACK ring | 8, with no constant | `kAckRingCap`, 32 | design review, finding 5 |
| Logins per start | upstream's 10 (D1-3.4.6), repeated inside the mode | `kStartLoginMax`, 4, one per stay in the mode | design review, blocker 1 and finding 4 |
| Who may spend a login token, the master | "whenever a token is left" | a start begins with `kLoginReserveUser` (2) tokens, makes at most `kStartLoginMax` logins and counts failed logins across a wait for tokens | design review, finding 4 |
| `login_budget`, missing | a full bucket, also when the store had dropped a damaged record | full only with no `store_mark`. Otherwise lost, and empty | core review, finding 8 |
| R-44 | open, for the project | settled | design review, blocker 1 |
| R-22 | project default | open, for a decision | design review, blocker 2 |
| R-36, "User-visible" | no | yes | design review, finding 6 |
| G-H05 | "A command is refused while the master downloads, in flood recovery, or outside the working modes" | the command readiness rule | design review, blocker 2 |
| G-N04 | the first login of a start | every login | design review, blocker 1 |
| G-C05 | the whole A1 class on `cloud.allow_arm` | an allowlist of mode bytes | security review, M5 |
| G-C13 | forwarded when the cloud asked | and only with `cloud.allow_code_reads` on | security review, B1 |
| S1, S3, S5, S6, S7 | as in section 2 before 18 Dec 2026 | as in section 2 now | sections 18.1 and 18.4 |
| T-A04 | KEEP | TRANSFORM | design review, finding 18 |
| T-H03 | "Panel link timeout", when the sensor goes off | the master's own verdict | design review, finding 11 |
| `Panel link` | on when the master is in a running mode | on while the line is up and a frame came in the last 60 s | the same |
| Matrix column DOWN | one column | WAIT and NOLINK | design review, blocker 2 |
| Matrix row M-KA | keep-alive, RESTORE, STATUS | keep-alive. RESTORE and STATUS are M-REST | design review, finding 9 |
| B0 hold during an image | every owner's B0 requests | the periodic poll, the deferred state read, cloud B0 and config | design review, finding 7 |
| Rule R7 | the OTA entry has a `password` | it has an `encryption:` block and no password | security review, M1 |
| Rule R8, check j | three different values | two | the same |
| Rules R5, R19 | a component with `uart_id`. Observer: flags and cloud off | any writer or reader. Observer: also no `tx_pin` | core review, finding 4 |
| Piece P4 | `downloader.download_file` with a token header | a `shell_command` with curl and a token file | cloud-ha review, finding 9 |
| Piece P9, the link alert | `Panel link` off for a set time | not `on` for 60 s | cloud-ha review, finding 2 |
| Cutover order | steps 1 to 4 | step 0 first | cloud-ha review, finding 3 |
| CL-09, FS-03, LS-18, LS-20, LS-21, LS-24, LS-34 | as in section 6 before | reworded | sections 18.1 and 18.5 |
| Capture table | "posted" and "lost" bits per image id | the key of every capture decision, with the attempt count | design review, blocker 3 |
| Error codes | 17 | 18 | design review, finding 17 |
| Gate ids | 79, 77 to build | 82, 80 to build | three new gates |

**Added after the re-review, 18 Dec 2026.**

| Name | Kind | Defined in |
|---|---|---|
| `first_boot`, `FirstBootRecord` (`kFresh`, `kSpent`), `RecordId` `kFirstBoot` 8, `mark_first_boot` | store record, the first-boot marker, and the first-flash step's function | `vc_records.h`, `core-contracts.md` section 9, item 10 |
| `tools/first_boot.py` | the first-flash step on host | `core-contracts.md` section 9, item 10 |
| `start_login_max` (violation and switch), `ack_form` (violation), `judge_ack_form` (switch) | mock panel rules R11 and R12 | `mock-panel.md` sections 3 and 3c |
| `most` (region key, `TT=N`), `login:N` (region selector), `may_ack` (trace key) | trace format and the walker | `tools/oracle/not_copied.py`, `parity.md` section 10 |
| `mute`, `siren` (script steps), `mute` (gate and profile), `mute_body` (setting) | mock cloud | `mock-cloud.md` |
| `kCloudMuteBodies` | the list of 3E bodies that are a cloud mute, empty until captured | `safety-gates.md` G-C25 |
| `gate_c25_unlisted_3e_body_is_a_write` | C++ test name, Phase 4 | `safety-gates.md` G-C25 |
| `trace_walker_wants_a_damaged_whole_frame_acknowledged_as_upstream_does`, `trace_walker_passes_a_master_that_keeps_the_start_login_cap`, `no_trace_owes_more_acknowledgements_at_once_than_the_ring_holds`, `a_store_that_lost_everything_reads_as_an_empty_bucket_not_a_new_device` | native test names | `tests/native/` |
| `kNoDamagedAck`, `kLoginCap`, `kRegionLogins` | stand-in faults of the trace tests | `tests/native/test_trace.cpp` |
| `tapped_crc32` (gate result field), `panel_crc32` (runner fact), `bytes_judge`, `panel_stream` | the stall gate, judged on the mock's side | `tests/e2e/runner.py`, `va_selftest.*` |
| `baud record while the transmit was busy` (counter), `baud_while_busy` (recording note) | mock panel TCP server | `mock-panel.md` section 5 |
| `tools/oracle/reader_diff.py`, `tests/scenarios/parity/reader_diff.jsonl` | the three-way differential of R-33 | `open-rulings.md` R-33 |
| "Second look" | heading of the design decisions (not published) | the design decisions (not published) |

**Changed after the re-review.** Old value, then new.

| Name | Was | Is | Why |
|---|---|---|---|
| `acked_damaged_frame` | a mock violation | retired: a damaged whole frame is acknowledged, an answer to one that lost bytes is counted | R-33 |
| `parity.md` D19 | "a damaged frame is not acknowledged", no ruling | "a damaged whole frame is acknowledged, as upstream does", ruling R-33 | re-review, design 13 |
| R-33 | open, for the project | settled | the Phase 2 entry condition |
| G-C25 | A1 with mode 0B | A1 with mode 0B, or B0 00 3E with a body on `kCloudMuteBodies` | the live cloud mute of 18 Dec 2026 |
| `login_budget`, missing with no `store_mark` | a new device, full | full only with a fresh `first_boot`; otherwise empty | re-review, core 8 |
| Mock R12 wording | "good frames" | "frames that wanted one", a damaged whole frame included | R-33 |
| T13 | the login after a download stall | the second login of the pair only; repeat logins are in regions | re-review, harness B2 |
| `a_store_that_lost_everything...` | was `the_limit_of_the_mark_a_store_that_lost_everything_reads_as_a_new_device` | `a_store_that_lost_everything_reads_as_an_empty_bucket_not_a_new_device` | re-review, core 8 |

## 20. Names added by the robustness package (19 Dec 2026)

Defined in `robustness.md` section 5.

| Name | What | Where |
|---|---|---|
| `lwip-model`, `uart-model` | the esp32 code of `va_tcp.cpp` and `va_serial_esp32.cpp` against models of lwIP and the IDF UART driver | `robustness.md` section 1 |
| `emu-net`, `emu-net-build`, `robust` | the esp32 image under QEMU with a reachable mock cloud | `robustness.md` section 2 |
| `TcpLink::End`, "link ended: <reason>" | why a TCP link ended | `robustness.md` section 1.1 |
| T1 to T14, H1 to H4, U1 to U3, S1, S2, C1, C2, E1 to E3 | audit rows (local to `robustness.md`, cited with the file name) | `robustness.md` section 1 |
| `wifi_drop_rejoin`, `dns_failure`, `cloud_ip_change`, `socket_exhaustion`, `lwip_connect_semantics`, `reset_mid_arm`, `panel_power_cycle`, `uart_ring_overflow` | failure-mode rows | `tests/failure_modes/table.json` |

## 21. Names added by the camera pass (19 Dec 2026)

No name above was changed. `camera-e2e.md` has the detail.

| Name | What | Defined in |
|---|---|---|
| `camera-host`, `camera-e2e`, `camera-emu` | make targets: the camera host program; the package and whole-path tests; the ESP32 endpoint in QEMU (`tests/camera/emu_endpoint.py`) | `mk/camera.mk` |
| `tests/camera/vcore-camera-host.yaml`, `vcore_camera_host` | the host node of the camera tests (real core, mock panel, API, cloud, capture endpoint) | `camera-e2e.md` section 1 |
| `visonic_capture_keep`, `visonic_capture_seed` | package shell commands: rename a whole `.part` file; make a zone's placeholder still | `ha-package/visonic_capture.yaml` P3b, P5 |
| `CaptureName::last` | the file event's `last` flag, now carried from the namer | `vc_decoded_model.h` |
| `kShelfPinSlackMs` | 3 s: how long past its time a fetch pin holds when nothing unpins it | `vc_capture_shelf.h` |
| `PanelMaster::note_ha_capture`, `take_ha_capture`, `kHaCaptureExpectMs` | the zones Home Assistant asked a capture of; the next capture of one within 60 s (T-A02) says origin `ha` | `vc_master.h` |
| `camera_*` | native test names of this pass | `tests/native/test_capture_shelf.cpp`, `test_cloud_side.cpp`, `test_review2_master.cpp` |

## 22. Names added or changed by the entity truth pass (haent, 20 Dec 2026)

`ha-entity-semantics.md` has the detail. `ha-surface.md` has a "Changed since the freeze
(haent)" table with the old values.

| Name | What | Defined in |
|---|---|---|
| `ha-entity-semantics.md` | the audit of every entity against the reference | `docs/design/` |
| `kCloudHealthyMs`, `cloud_health()`, `CloudHealthIn`, `CloudHealth` | 240 s, the cloud's offline timer; the verdict that feeds `Cloud link` and `Cloud state` | `vc_cloud_side.h` |
| `CloudLink::last_good`, `CloudLink::dial_failed`, `UplinkJobs::Stats::have_poll_ok`, `last_poll_ok_ms` | the stamps the verdict reads | `vc_cloud_link.h`, `vc_uplink_https.h` |
| `DecodedPanelModel::set_cloud` | the cloud side writes its verdict into the view | `vc_decoded_model.h` |
| `cloud_state` words | `off`, `waiting_for_panel`, `paused`, `dry_run`, `connecting`, `in_session`, `keepalive_ok`, `idle`, `error_keepalive_failed`, `error_connect_failed`, `error_no_ack`, `error_nak`, `error_rx_watchdog`, `error_closed_by_cloud`. Retired: `connected`, `backing_off` | `ha-surface.md` section 2.1 |
| `TroubleKind`, `kTroubleFromEvent`, `kTroubleFromStatusFlag`, `kTroubleFromPanelBattery`, `kTroubleFromPanelComm`, `PanelView::trouble_kind`, `trouble_sources` | the panel trouble's kind and the inputs that set it | `vc_panel_model.h` |
| `trouble_detail` words | `none`, `general`, `communication`, `battery`, `power`, `jamming`, `telephone`, then the zones behind it in brackets. Retired: `panel` | `ha-surface.md` section 2 |
| `status` action fields `trouble` and `cloud` | `{"known","kind","sources"}` and `{"link","state"}` | `vh_surface.cpp` `act_status` |
| `haent_*` | native test names of this pass | `tests/native/test_fixt.cpp`, `test_cloud_side.cpp`, `tests/ha6/test_actions.cpp` |

## 23. Names added by the start-up download work (eprom, 20 Dec 2026)

No name above was changed. `eprom-parity.md` has the detail.

| Name | What | Defined in |
|---|---|---|
| `eprom-vectors` | make target: the decode vectors made afresh by pyvisonic 4.1.6 and compared | `mk/eprom.mk` |
| `tests/eprom/eprom_decode.jsonl`, `eprom_decode` | the vectors and their family | `tools/oracle/eprom_vectors.py` |
| `PanelDecoder::zone_label`, `zone_string`, `exit_delay_s`, `entry_delay_s`, `zone_entry_delay_s`, `bell_minutes`, `user_slots` | what the download says (section 1 of `eprom-parity.md`) | `vc_decode.h` |
| `PanelModel::zone_label`, `exit_delay_s`, `zone_entry_delay_s` | the same through the model; the defaults know nothing | `vc_panel_model.h` |
| `AlarmNarrator::attach_model` | the model whose download gives the narrator its delays and zone names | `vh_narrator.h` |
| `FakePanel::set_zone_label`, `set_download_delays`, `set_zone_delay2` | the fake panel's download, for tests | `vh_fake_panel.h` |
| `eprom_*`, `narrator_eprom_*`, `trace_events_eprom_*` | test names of this pass | `tests/native/test_eprom.cpp`, `tests/ha6/` |

## 24. Names added by the second camera work (camera2, 20 Dec 2026)

No name above was changed. `camera-e2e.md` section 5 has the detail.

| Name | What | Defined in |
|---|---|---|
| `camera-ha-proxy` | make target (CHECK_QUIET): Home Assistant's own `camera_proxy` API serves the capture's last picture, the URL the phone notification carries | `mk/camera.mk`, `tests/camera/test_camera_proxy.py` |
| `PanelEventKind::kCloudCommand`, `DecodedPanelModel::note_cloud_command` | S7 origin tagging: a cloud arm, disarm or capture request that reached the wire, told to the surface | `vc_panel_model.h`, `vc_decoded_model.h` |
| `CloudRole::take_written_command`, `CloudUplink::take_written_command` | the cloud's written commands, oldest first, each once | `vc_cloud_role.h`, `vc_cloud_uplink.h` |
| `FakePanel::cloud_command` | the fake panel's stand-in for the cloud side's note | `vh_fake_panel.h` |
| `gate_s7_*`, `narrator_a_cloud_arm_and_disarm_say_who_cloud` | native test names of this pass | `tests/native/test_cloud_gates.cpp`, `tests/ha6/test_narrator.cpp` |

## 25. Names added by the emu-full pass (20 Dec 2026)

No name above was changed. `emu-full.md` has the detail.

| Name | What | Defined in |
|---|---|---|
| `emu-full` | make target: the whole esp32 image under QEMU with the mock panel, the mock cloud, the API and the capture endpoint; two passes (wall and jump clocks) | `mk/robust.mk`, `emu-full.md` |
| `tests/emu/run_emu_full.py`, `tests/emu/test_run_emu_full.py` | its runner (options `--clock wall\|jump\|host`, `--steps`, `--emulated-s`, `--smoke`, `--capture-after`, `--rejudge`, `--min-free-heap`) and the judge's planted-log tests | `emu-full.md` |
| D1, D2, D3, D4 | its findings (local to `emu-full.md`, cited with the file name) | `emu-full.md` section 3 |
| `CAPTURE_AFTER_S` | 15 s: how long after the disarm the run starts its capture (D4) | `tests/emu/run_emu_full.py` |
| `PIN_CEILING_US` | 40 ms: the most the pinned store-write pass (D1) may take | `tests/emu/run_emu_full.py` |

## 26. Names added by the LTE work (29 Dec 2026)

No name above was changed. `docs/lte.md` has the detail.

| Name | What | Defined in |
|---|---|---|
| `Bearer`, `BearerConfig`, `BearerInputs`, `BearerPort`, `BearerPolicy` | which network carries the control centre's traffic, and the adapter's side of it | `vc_bearer.h` |
| `LteRules`, `lte_may_send`, `lte_may_receive`, `kLteGuardBytes` | what may cross LTE | `vc_lte_guard.h` |
| `dns_build_query`, `dns_parse_answer`, `parse_ipv4`, `kDnsMessageMax` | the resolver's messages | `vc_lte_guard.h` |
| `LteLink`, `LteLink::Stats` | the adapter: guard, lookup, probe, counters | `va_lte.h` |
| `cloud.lte`, `link_grace`, `fail_after`, `return_after`, `update_needs_panel` | options | `yaml-schema.md` sections 3.1 and 3.5 |
| R24, R25 | build rules | `yaml-schema.md` section 2 |
| G-N25 | the LTE guard | `safety-gates.md`, last section |
| `lte_modem_device`, the `LTE ...` entities, `Control centre path` | the modem in Home Assistant. Made in YAML, not by the component | `examples/common/lte-modem.yaml` |
| `bearer_*`, `lte_*` | native test names | `tests/native/test_bearer.cpp`, `test_lte_guard.cpp`, `test_fixt.cpp` |

## 27. Names added by the Apple Home work (30 Dec 2026)

No name above was changed. `docs/apple-home.md` has the detail.

| Name | What | Defined in |
|---|---|---|
| `Origin::kHome`, `Origin::kWeb`, `CommandFlags::Direct` | who asks, and what each may | `vc_ops.h`, `vc_command_desk.h` |
| `CaptureFiles::peek` | a picture of the shelf, without taking it | `vc_panel_model.h` |
| `HapServer`, `WebServer`, `NetLoop`, `PairingManager`, `Camera`, `Canvas` | the servers. They know nothing of ESPHome | `components/visonic_home/hm_*.h` |
| `HomeLink`, `draw_jpeg` | joins them to the alarm | `va_home.h`, `va_picture.h` |
| R26, G-N26 | the build rule and the gate | `yaml-schema.md` section 2, `safety-gates.md` last section |
| `home-san`, `home-component`, `emu-home` | the tests | `mk/home.mk` |

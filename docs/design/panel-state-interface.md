# Panel state interface (the master's side)

Status: Phase 3a, written with the code it describes (`components/visonic_core/vc_panel_state.h`).
Phase 3 wrote this half. Phase 6 defined the Home Assistant side separately; this file is
the master's half, and the two were reconciled afterwards.

`PanelState` is the one keeper of what the firmware knows about the panel
(`line-scheduler.md` section 2, step 5). The decoder (`vc_decode.h`) and, from Phase 3b, the
master write it. Everything else reads it: the HA surface, the line scheduler (S3, the hold, the
settle time), the cloud gate. It is fixed capacity, holds no pointer to anything outside itself,
and allocates nothing.

## 1. Read accessors

| Accessor | Type | Meaning | Trace key (`trace-format.md` 4.2) |
|---|---|---|---|
| `up()` | bool | The master is running and its state means something. False while stopped, and from a link problem to the next start | `master` |
| `mode()` | `MasterMode` | pyvisonic's mode: `kPaused`, `kStarting`, `kDownload`, `kStandard`, `kStandardPlus`, `kPowerlink`, `kStopped`. `master_mode_name()` gives the trace's word | `mode` |
| `ha_state()` | `HaState` | What Home Assistant shows: `kDisarmed`, `kArming`, `kPending`, `kArmedHome`, `kArmedAway`, `kTriggered`, `kUnknown`, `kUnavailable`. While the panel reads downloading it keeps what it showed before (D2 H16) | `ha_state` |
| `status()` | `PartitionStatus` | The raw partition state: `DISARMED`, `ARMING_AWAY`, `ENTRY_DELAY`, `ARMED_HOME_INSTANT`, `INSTALLER` ... (`partition_status_name()`) | `p0_state` |
| `partition()` | `const PartitionState &` | `ready`, `memory`, `bypass`, `siren` (what `triggered` comes from), `siren_zone`, `alarm` (`AlarmType`), `intruder`, `tamper`, `battery_trouble`, `communication_trouble`, `general_trouble`, `trouble` | `p0_*` |
| `trouble()` | `TroubleType` | Trouble by pyvisonic's precedence (D2 H15): event trouble, then communication, battery, general | `p0_trouble` |
| `zone(n)` | `const ZoneState *` | Zone 1 to 64, null when the panel has no such zone. `enrolled`, `open` (`Tri`: none until first reported), `bypass`, `tamper`, `low_battery`, `triggered` (counter 0 to 99), `zone_type`, `device_type`, `missing`, `inactive`, `one_way` | `zone` lines |
| `zone(n)->has_image` and the four after it | bool, bool, uint16, 8 bytes, slot | The last file of the zone's last capture: whether it is the audio clip, its length, the first 8 bytes of its SHA-256, and the capture arena slot that still holds the bytes (0xFF once it has left) | `img_audio`, `img_len`, `img_sha` |
| `zone_count()` | size_t | How many zones exist | `zones` |
| `bell_time_ms()` | ms | The panel's bell time, from its memory, 20 minutes until read | |
| `state_known()`, `state_at()` | bool, ms | Whether, and when, a panel state was last decoded. S3 reads this (`kStateFreshMs`, `kStateStaleMs`) | |
| `revision()` | uint32 | Bumped on every change. A reader that polls compares it with the last value it saw | |

Names for text sensors: `master_mode_name`, `partition_status_name`, `ha_state_name`,
`alarm_type_name`, `trouble_type_name`, `zone_cond_name`, `image_state_name`, `link_problem_name`.

## 2. Change events

Every change a reader may act on is queued as a `DecodeEvent` in a fixed ring
(`kPanelEventCap`, 160), in the order it happened. A reader drains it with
`next_event(&ev)`. When it is not drained the oldest event is dropped and counted in
`events_dropped()`. The kinds are pyvisonic's callbacks, so that the parity walker can compare
them one for one:

| `DecodeEventKind` | Fields | pyvisonic | Raised by |
|---|---|---|---|
| `kPanelUpdate` | `name` (device), `code` (event code) | `PANEL_UPDATE` | the decoder: a status that maps to an event, and every A7 event. An event equal to the last one queued is not queued again (H13) |
| `kZoneCreated`, `kZoneRemoved` | `zone` | `sensor` with `create` | the decoder: the start-up download, A5 06, B0 1D |
| `kZoneChange` | `zone`, `cond` (`STATE`, `BYPASS`, `ARMED`, `TRIGGER`, `CAMERA`, `ENROLLED`, `TAMPER`, `RESTORE`, `BATTERY`) | `sensor_change` | the decoder |
| `kImageUpdate` | `zone`, `image` (`success`, `failed`, `degraded`, `delayed`, `aborted`), `finished` | `IMAGE_UPDATE` | the decoder |
| `kDownloadSuccess` | | `DOWNLOAD_SUCCESS` | the decoder, when the start-up download is built |
| `kStartupSuccess`, `kDownloadTimeout`, `kWatchdogTimeout`, `kPinRejected`, `kProblem` (`problem`), `kBaudSaved` (`baud`) | | the same names | the master. In observer mode, the observer's shadow of the tapped master (section 4) |

The HA surface maps them as `ha-surface.md` says: `kZoneChange` with `kCamera` and
`kImageUpdate` drive the capture event; `kPanelUpdate` drives `lasteventname` and the raw state
text; `kProblem` turns `Panel link` off.

## 3. Who may write

`reset_all`, `set_up`, `set_mode`, `partition_rw`, `zone_rw`, `push`, `update_partition`,
`update_panel_state` and `tick` are for the decoder and the master only. Nothing on the HA side
or the cloud side writes the state. A command from Home Assistant goes to the master's command
function with its origin (S7), never into this object.

## 4. Observer mode (Phase 3a)

In an observer build (`VCORE_OBSERVER=1`) the same `PanelState` is written by `TapObserver`
(`vc_tap.h`), which hears both directions of a tapped line and writes nothing. pyvisonic's decode
depends on the master's mode, so the observer keeps a shadow of the tapped master from the
frames it writes: a login after the panel described itself opens the download, the EXIT after
the last block builds the zones, the panel's keep-alive in Standard Plus is PowerLink, a set-baud
write re-rates the tap 650 ms later, a probe request after 30 s of master silence is a restart.
The events that are the master's own (start-up success, download timeout, watchdog, pin
rejected, link problems, the saved rate) are raised where the tapped master's frames show they
happened. Those rules are fitted to pyvisonic against the mock panel; a genuine module has no
such events, and on a real tap they are informational.

## 5. Not yet in this interface

- The device table (sirens, keypads, keyfobs) and the X10 switches: D2 2.6 and 2.7. The trace
  does not compare them (`rules.jsonl`: `device` and `switch` are not compared).
- Zone names and temperatures: decoded by pyvisonic, not shown in the traces, not ported in 3a.
- The panel's clock: B0 24 carries it; nothing in 3a keeps it (no wall clock in the decoder).

## 6. Names this package adds

For `INDEX.md`, which this package does not edit. Timing constants that already have a row in
`timing-contract.md` keep its name. New ones, with the row or source they come from:

| Name | Where | Value | From |
|---|---|---|---|
| `kMinGapMs` | `vc_line.h` | 150 | D1-3.1.1 |
| `kMinGapUnknownMs` | `vc_line.h` | 190 | D1-3.1.2 |
| `kAckSpacingMs` | `vc_line.h` | 150 | D1-3.1.4 |
| `kMasterReplyTimeoutMs` | `vc_line.h` | 5000 | D1-3.1.8 |
| `kImageStreamHoldMs` | `vc_line.h` | 15000 | D1-3.5.15: B0 polls wait this long after an F4 |
| `kPostSendExitMs` | `vc_line.h` | 1500 | D1-3.1.11 |
| `kPostSendInitMs` | `vc_line.h` | 3000 | D1-3.1.12 |
| `kPostSendEnrolMs` | `vc_line.h` | 2500 | D1-3.1.13 |
| `kPostSendDetailsMs` | `vc_line.h` | 500 | D1-3.1.14 |
| `kPostSendTimeLoginMs` | `vc_master.h` | 500 | py_types_sending.py:53 (DOWNLOAD_TIME) |
| `kPostSendSetTimeMs` | `vc_master.h` | 1000 | py_types_sending.py:57 (SETTIME) |
| `kPostSendBaudMs` | `vc_line.h` | 2500 | D1-3.1.15 |
| `kBaudRerateMs` | `vc_line.h` | 650 | parity.md T17 |
| `kFloodWindowMs` | `vc_line.h` | 30000 | py_recovery.py:12, D1 4.11 |
| `kFloodCount` | `vc_line.h` | 90 | py_recovery.py:13 |
| `kFloodSilenceMinMs` | `vc_line.h` | 120000 | py_recovery.py:14 |
| `kFloodSilenceMaxMs` | `vc_line.h` | 180000 | py_recovery.py:15 |
| `kFloodSettledWindowMs` | `vc_line.h` | 15000 | py_recovery.py:16 |
| `kFloodSettledCount` | `vc_line.h` | 15 | py_recovery.py:17 |
| `kLineCommandCap` | `vc_line.h` | 2 | line-scheduler.md 4.3 |
| `kLineMasterCap` | `vc_line.h` | 16 | line-scheduler.md 4.3 |
| `kLineConfigCap` | `vc_line.h` | 1 | line-scheduler.md 4.3 |
| `kLineQueueCap` | `vc_line.h` | kLineCommandCap + kLineMasterCap + kCloudQueueCap + kLineConfigCap + 2 | the sum of the caps of 4.3, plus 2 |
| `kLineFrameMax` | `vc_line.h` | 64 | the longest frame an owner submits |
| `kCaptureSlots` | `vc_decode.h` | VCORE_CAPTURE_SLOTS | film-streaming.md 2, `captures.slots` |
| `kCaptureSlotBytes` | `vc_decode.h` | VCORE_CAPTURE_SLOT_BYTES | film-streaming.md 2, `captures.slot_size` |
| `kImageMaxAttempts` | `vc_decode.h` | 3 | py_sensor_image.py:9 |
| `kImageTransferTimeoutMs` | `vc_decode.h` | 40000 | py_const.py:132 |
| `kCrcFaultLimit` | `vc_decode.h` | 5 | py_const.py:65 |
| `kCrcFaultPeriodMs` | `vc_decode.h` | 600000 | py_const.py:66 |
| `kEpromBlocks` | `vc_decode.h` | 29 | py_eprom.py collate (D2 4.1) |
| `kBaudProbeMs` | `vc_tap.h` | 5000 | D1-3.6.5 |
| `kBaudProbeTries` | `vc_tap.h` | 4 | MO-15: four rates a probe |
| `kTapTickMs` | `vc_tap.h` | 1000 | pyvisonic sequencer tick |
| `kTapPowerlinkLostMs` | `vc_tap.h` | 100500 | py_const.py:109, plus half a tick |
| `kTapSilentMs` | `vc_tap.h` | 240500 | py_const.py:127, plus half a tick |
| `kTapWatchdogMs` | `vc_tap.h` | 119000 | py_const.py:77, less a tick |
| `kTapFinishMs` | `vc_tap.h` | 3000 | MO-27 |
| `kTapRestartQuietMs` | `vc_tap.h` | 30000 | MO-20 against MO-24 |
| `kPanelZones` | `vc_panel_state.h` | 64 | py_panel_type_data.py:90-91 |
| `kPanelEventCap` | `vc_panel_state.h` | 160 | two events per zone at start-up, and room |
| `kDefaultBellTimeMs` | `vc_panel_state.h` | 20u * 60u * 1000u | py_partition_state.py:166 |

Types and functions: `PanelState`, `PartitionState`, `ZoneState`, `DecodeEvent`, `DecodeEventKind`, `MasterMode`, `PartitionStatus`, `HaState`, `AlarmType`, `TroubleType`, `Tri`, `ZoneCond`, `ImageState`, `LinkProblem` (`vc_panel_state.h`); `PanelDecoder`, `EpromBlock`, `kPm30EpromBlocks` (`vc_decode.h`); `TapObserver` (`vc_tap.h`); `Sha256` (`vc_sha256.h`); `LineScheduler`, `LineRequest`, `LineNote`, `LineNoteKind`, `LineUser`, `LineMatcher`, `LineOwner`, `LineOrigin`, `LoginSpender`, `AckPolicy`, `TxClass` (`vc_line.h`); `LineKind`, `LineColumn`, `SlotColumn`, `ModeKind`, `ModeColumn`, `Verdict`, `ModeVerdict`, `matrix_a`, `matrix_b`, `matrix_c` (`vc_line_matrix.h`). Build options `VCORE_CAPTURE_SLOTS` and `VCORE_CAPTURE_SLOT_BYTES` (`captures.slots`, `captures.slot_size`).

Test names: `line_matrix_a_*`, `line_matrix_b_*`, `line_matrix_c_*`; `ls01` to `ls43` as the scenario ids of `line-scheduler.md` section 12 (a subset: those that need no master and no cloud role); `seq_s1` to `seq_s14` as the sequences of section 15; `s3_*`, `s4_*`, `s7_*`; `phase3a_*`, `decode_*`, `sha256_known_answers`. Make targets: `phase3`, `phase3-size` (`mk/phase3.mk`).

## 7. Serving the Phase 6 `PanelModel`

Phase 6 defined the surface's interface (`vc_panel_model.h`, merged on main as 8b11e83). The
3a decode serves it through `DecodedPanelModel` (`vc_decoded_model.h`), which reads
`PanelState` and the decoder and writes neither. `vc_panel_model.h` is copied into this branch
byte for byte from main, so the merge sees one file added twice with the same content.

Three names of `vc_panel_state.h` collided with `vc_panel_model.h` and were renamed here:
`PanelMode` is `MasterMode`, `PanelEvent` is `DecodeEvent`, `PanelEventKind` is
`DecodeEventKind` (with `master_mode_name`, `master_mode_running`).

| `PanelView` / `ZoneView` / event | From |
|---|---|
| `line_up`, `have_frame`, `last_frame_ms` | `up()` and `state_known()`, `state_at()` |
| `word` | `status()`, `kTriggered` when `partition().siren` |
| `siren`, `ready_known`, `ready`, `trouble_known`, `trouble` | the partition, `trouble()` |
| `alarm` | `kIntruder` when the intruder flag is set, else the alarm type |
| `mode` | `kObserver` in an observer build; otherwise the master mode, `kProblem` while down |
| `startup_download_done`, `zone_list_read`, `zone_list()` | the decoder's EPROM decode. Every enrolled slot reads `kUnknown` (section 8, item 3) |
| `disarmed_idle_fresh` | S3 as the scheduler reads it, with `kStateFreshMs` |
| `ZoneView` | the zone record; `trouble` is missing or inactive |
| `kPanelEvent` | `kPanelUpdate`: code, device; `Z` and the zone when the device is a zone number, else `S` |
| `kZoneTrigger` | `kZoneChange` with `TRIGGER` |
| `kCaptureFile`, `kCaptureEnd` | `kZoneChange` with `CAMERA`; `kImageUpdate` with `finished` |
| `kZoneList` | `kDownloadSuccess` |
| `submit` | refused `not_ready` in 3a: no transmit side. Phase 3b routes it to the scheduler as M-CMD with the origin |

Left at the stand-in's value until 3b or Phase 4: `hold`, `quiet_frozen`, `own_session`,
`limited_*`, `code_*`, `panel_allows_bypass`, `exclusive_held`, `boot_no_login`,
`start_failed`, `store_reset`, `capture_*`, `cloud*`.

## 8. What the interface should change, for the decode

1. `PanelView` has no time: `disarmed_idle_fresh` depends on the clock, so the model needs a
   `refresh(now)` each pass. Say so in the rules at the top of `vc_panel_model.h`.
2. `AlarmKind::kTamper` is never produced: pyvisonic keeps panel tamper as its own flag
   (`p0_tamper`), not as an alarm type. Either drop it or add `bool tamper` to `PanelView`.
3. `SensorKind` and the zone shapes need the sensor metadata table (D2 SMD:144-236, the
   device type byte to a model). Ported 30 Dec 2026 (`sensor_kind_of`): a type that is not in
   the table reads `kUnknown`. Every enrolled slot is still `ZoneShape::kUnknown` (shown, never
   hidden), so that no entity goes away in a Home Assistant that has it.
4. `name_kind` beyond `S` and `Z` (user, keyfob, pendant) needs the panel's device ranges
   (py_visonic_message_handling.py:583-599); 3b.
5. A capture id is the panel's 8-bit unique id plus a counter here; the 32-bit field is fine.
6. A per-zone trigger counter, and the last image's hash and length, are not in `ZoneView`;
   the surface gets them as events. Nothing to change unless Phase 6 wants them as state.

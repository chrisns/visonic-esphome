# The scrubber: specification as implemented

Scope: the fail-closed filter between anything that may hold private data and any fixture. It
implements section 6 of `docs/phase0/G-capture-inventory.md`. Code: `tools/exporter/scrub.py` (rules
and proof), `tools/exporter/sources.py` (capture parsers), `tools/exporter/families.py` (gates for
recorded test inputs), `tools/exporter/test_scrub.py` (unit tests and the canary test).

All numbers in this document are counts of class labels and rules. No payload was read, printed or
copied to get them.

## 1. Principle

A record is written only when a rule says it may be. Anything the scrubber does not recognise is
dropped and counted. Nothing is patched in place: what is kept is rebuilt by the reference codec, so
lengths, checksums and CRCs are new. Every decision lands in a report of counts per rule.

Order of work, for a capture:

1. **Parse** a file into typed records: link, direction, time, frame bytes. No text line and no field
   the parser did not name is carried over.
2. **Reassemble** chunked sources into frames before judging them. A chunk that the log path cut
   short ends the partial frame: it is thrown away, never repaired.
3. **Validate.** A UART frame must start with `0d`, end with `0a`, have the length its class demands,
   carry the standard checksum or the standard plus one (the form is recorded), and read as exactly
   one frame in the reference reader. Image control frames are checked with the F4 CRC. A cloud
   frame must pass the reference parser: length and CRC.
4. **Classify** against the class allowlist. No match means drop.
5. **Rewrite** code fields, then rebuild with the codec.
6. **Prove**: parse the output again and scan it (section 6).

## 2. UART rules

| Class | Decision | Rule name in the report |
|---|---|---|
| `02` (4 or 5 bytes), `06`, `07`, `08`, `0b`, `0f`, `25`, `3c`, `a2`, `a5`, `a7` | keep | `allowed` |
| `09`, 4 bytes | keep | `allowed` |
| `09`, longer | drop: it would carry a code and its layout is not known | `09-with-payload` |
| `ab 03`, `ab 0e` | keep | `allowed` |
| `ab 0a`, enrol form | the 2-byte code field becomes the fixture download code, checksum recomputed in the same form | `code-field` |
| `ab 0a`, init form | keep only when its code field is zero | `allowed`, else `code-layout` |
| `ab`, any other sub-type | drop | `ab-subtype-not-decoded` |
| `ad 0a`, `ad 0b`, `ad 0d` | keep | `allowed` |
| `ad`, any other sub-type | drop | `ad-subtype-not-decoded` |
| `a1` | the code field becomes the fixture user code. Drop when the fixed bytes around it are not as expected | `code-field`, `code-layout` |
| `24` | the code field becomes the fixture download code. Same layout check | `code-field`, `code-layout` |
| `3e` | keep only when every byte it asks for belongs to a mapped setting, none is in a sensitive range, and the area does not touch the download code | `allowed`, else `read-area-not-reviewed` |
| `3f`, `3d`, `3b`, `33` | drop, no override | `panel-memory` |
| `f4 01`, `f4 07`, `f4 10` | keep when the fixed length and the F4 CRC hold | `allowed`, else `length`, `f4-crc` |
| `f4 03`, `f4 05` | drop, no override | `image-data` |
| `f4`, any other sub-type | drop | `f4-subtype-not-allowed` |
| `b0` type 01 | keep | `allowed` |
| `b0` type 00 and 04 | drop, no override | `b0-write` |
| `b0` type 02 | drop: one part of a reply that runs over several frames. Only the first part has the record header, so its content cannot be judged | `b0-reply-in-parts` |
| `b0` type 03, a sub-command not named in the rows below | drop | `b0-reply-sub-not-allowed` |
| `b0` type 03 sub-command 06 (busy) | keep when it is two bytes | `allowed`, else `b0-reply-shape-not-reviewed` |
| `b0` type 03 sub-command 39 or 51 ("ask me") | keep when it is one chunk of at most 16 distinct sub-command numbers that pyvisonic names | `allowed`, else `b0-reply-shape-not-reviewed` |
| `b0` type 03 sub-command 02, 08, 09, 0a, 0b, 0e, 13, 18, 19, 1d, 27, 28 or 53 (one bit per zone or device) | keep when every chunk holds bits, at most 8 bytes, and there are at most 8 chunks | `allowed`, else `b0-reply-shape-not-reviewed` |
| `b0` type 03 sub-command 24 (panel state) | keep the shape (one chunk of bytes, mixed index, 20, 21, 28 or 29 bytes). The six clock bytes become the fixed moment of `fixture.py` | `clock-field`, else `b0-reply-shape-not-reviewed` |
| `b0` type 03 sub-command 35 or 42 (settings) | judged record by record: see the settings allowlist below | `allowed`, `setting-value`, `b0-reply-code-index`, `b0-35-index-not-reviewed`, `b0-35-shape-not-reviewed`, `b0-42-table-not-reviewed` |
| `b0` type 03 whose data does not split into chunks and a counter | drop | `b0-reply-records-unparsed` |
| `b0`, other type | drop | `b0-type-unknown` |
| `c0`, `e0`, `e1`, `f1` | drop | `proxy-class` |
| anything else | drop | `class-not-allowed` |
| not a whole valid frame | drop | `not-a-frame`, `checksum`, `length`, `not-one-frame` |

**B0 replies are an allowlist by sub-command.** Until 18 Dec 2026 every reply that was not a
settings reply passed unread (security review, finding M4). The sub-commands named above are the
ones the port needs: the status flags, the panel state, "ask me", busy and the settings replies.
The names are those of `third_party/pyvisonic-4.1.6/src/pyvisonic/py_types_sending.py:129-176`.
Zone names, the event logs, device information, keypads, sirens, the last event of a zone and GSM
status are all dropped. The one place where bytes pass unread is a flags reply: up to eight bytes
of one bit per zone. Nothing can tell planted bytes from flags there, and the canary test pins
that this is the only such place.

**The settings allowlist.** Each record of a settings reply has one of three outcomes:

| Outcome | Which settings | What is written |
|---|---|---|
| verbatim | the 21 setting indexes that the reference's own index map for the PowerMaster-30 (`b0_index_pmax_8_63.json` at the tag) marks verified: delays, volumes, switches | the value as it is, but only when its data type is a number (types 2 to 5) and it is at most 4 bytes. Otherwise `b0-35-shape-not-reviewed` |
| rewritten, `text` | zone names and custom zone names (0d, 42, 45, 46), mail addresses (15 to 18), version strings (2c, 2d, 3c, 3d, 3e); tables 0d, 3c, 42 | the same number of bytes of the fixed phrase `FIXTURE TEXT`, as UTF-16 for data type 10 |
| rewritten, `digits` | central station account numbers (00, 01), the panel serial number (02), central station addresses and ports (03 to 06), telephone numbers (11 to 14, 4d, 51); tables 00 and 02 | zeros of the same length |
| rewritten, `zones` | the four tables of the reviewed map, which hold one entry per zone (31, 32, 33 and 100 in hex; 31 and 32 are `EE_ZONE_TYPE` and `EE_ZONE_DESCRIPT`). They are the layout of the house | a count 0, 1, 2, 3, 0, ... of the same length |
| dropped | every other index or table, and any record of the 16 code-bearing indexes | the whole frame. A code-bearing record condemns the frame before anything else is looked at |

The settings that are rewritten are the ones pyvisonic names that hold text someone typed, digits
that name the installation, or an address. A date or a time in a settings reply is not on any list,
so it is dropped. The 16 code-bearing indexes of `arbiter.SENSITIVE_B0_INDEXES` and
`engine.SENSITIVE_INDEXES` are taken out of every list whatever the caller passes, and a test
proves that no allowlist can let them through. Widening a list is a review decision.

**Dates and times** are rewritten to one fixed moment, 2001-02-03 04:05:06: the clock of a panel
state reply (bytes 8 to 13 of the chunk, `py_visonic_message_b0_chunk.py:329-349`) and the time
stamp behind a cloud acknowledgement. Every other frame that carries a date (the panel time reply
`ab 01`, the set time request `46`, the event logs, an image header) is in a dropped class.

**The generator lane.** `Scrubber.uart(frame, synthetic=True)` is for frames a generator built. It lets
the restricted classes through, but a settings write, an arm, a login or an enrol frame must carry
the fixture code, and no frame may hold a JPEG or RIFF signature. The three B0 writes that take the
user code (siren 3e, set baud 41 and siren mode 47, `py_types_sending.py:94-98`) must carry 1234.
Every other B0 write must carry 5678. Capture records never use this lane.

**Count labels.** A B0 frame is counted as `b0 type TT cmd CC` for every sub-command. Before
18 Dec 2026 the sub-command was shown only for 35 and 42.

**The fixture codes** are the frozen ones of `docs/design/INDEX.md` section 12: user code 1234 (bytes
`12 34`) and download code 5678 (bytes `56 78`), from `tools/exporter/fixture.py`.

## 3. Cloud rules

- Parse with `parse_frame`. A frame that fails length or CRC is dropped (`cloud-length-or-crc`).
- An encrypted frame is dropped (`cloud-encrypted`).
- A frame whose panel id is not the capture's own id is refused (`cloud-foreign-id`). The own id is
  the id most frames of the capture carry, and it counts only when it is a line of the denylist. A
  capture from somebody else's installation therefore gets no cloud frame through at all. The id is
  compared, never printed.
- `VIS-BBA` and `VIS-ACK`: the inner payload goes through the UART rules. If it is dropped, the whole
  frame is dropped (`inner:<rule>`). If it is kept, the frame is rebuilt with `build_frame` under
  panel id `1A2B3C`, account `000000` and no receiver field.
- `DUH`, `NAK`, `ACK`: kept only with an empty payload. A timestamp behind the bracket is replaced by
  one fixed moment. Anything else behind the bracket drops the frame.
- Any other type is dropped (`cloud-type-not-allowed`).
- The message ids of dropped cloud frames are listed per direction in the header of the trace
  (`dropped_ids_rx`, `dropped_ids_tx`), so a reader knows where the id sequence has holes.
- A frame the source logged as class and length only cannot be exported. The one-byte download
  requests `09` and `0f` are regenerated and marked synthetic. Everything else is dropped
  (`hidden-in-source`).

## 4. HTTP rules

No body, header block or URL is ever copied.

- **update.php request.** Rebuilt from parsed fields against a key allowlist. The id becomes `1A2B3C`,
  the account `000000`, the token a fixed test value. An unknown key fails the whole export.
- **update.php reply.** Only the keys `status`, `ka_time`, `request_for_connection` and `allow`, with a
  value of up to six digits or a known word. Another value drops the reply.
- **pir_film.php request.** Headers rebuilt by `film_body` under serial `1A2B3C`. The data block is
  replaced by filler of the same length. An unknown header or a wrong length drops the request.
- **pir_film.php reply.** Kept only when it is a short status token.

## 5. Two lanes into `tests/vectors`

The vector exporter obeys the same rules. There are two lanes and one gate.

1. **Recorded lane.** The reference tests run with recording wrappers. Only inputs are recorded. Every
   byte field has a type (UART frame, frame body, chunk stream, cloud frame, setting value), and
   every type has a gate that calls the rules above. An input in a dropped class is dropped and
   counted. An input whose bytes cannot be vouched for (a frame with a bad checksum could hold
   anything) is dropped too. Expected outputs are then computed again by the reference from the
   scrubbed inputs, and the finished vector goes through the proof once more.
2. **Designed lane.** `tools/exporter/designed.py` builds inputs from invented field values. This is the
   only source of restricted classes, malformed frames and negative cases. A designed vector that
   holds a frame outside the allowlist is marked `synthetic` mechanically.

## 6. Proof before anything is written

`scrub.proof`, `sources.prove_trace` and `export.proof_rule` refuse to write on any of these:

1. **Structure.** Every UART frame in the output is passed again by the rules as it stands. Every cloud
   frame carries `1A2B3C`. In a vector, every byte string is carved at each `0d` by the class length
   rules, and each carved frame must pass (in a `synthetic` vector: must hold the fixture code and
   no media signature).
2. **No JPEG or RIFF signature** in any payload.
3. **Denylist scan** of every output byte and file name, in every form and view of
   `tools/leak_check.py` (section 12). The proof loads that file and calls it: there is one list of
   forms, not two. It uses the strict mode, which drops the limits that keep false alarms down in a
   whole tree. A missing, unreadable or empty denylist stops the export: nothing is called clean.
4. **Conservation.** Records in equals kept plus rewritten plus dropped. The dry run fails otherwise.
5. **Where output may go.** Capture-derived output can only be written under `private/scrubbed/`.
   `sources.write_private` refuses any other path, `tests/vectors` included.
6. **All or nothing.** Output is written only after every source has been scrubbed and proved, and
   then in one step (`tools/exporter/publish.py`): every new file goes into a staging directory, the
   old files move aside, the new ones move in. Any exception puts the directory back as it was. The
   vector export works the same way. A run that fails leaves no partial output.

Codes are too short for a denylist scan (two bytes match by chance). Only the structural rules
protect them: code fields are rewritten, and every class that could carry a code elsewhere is dropped.

## 7. Unit tests

`tools/exporter/test_scrub.py` (121 tests, synthetic inputs only) covers every rule above, each
source format of the inventory, and four adversarial tests. `tools/exporter/test_export.py` (15 tests)
covers stable vector ids, the refusal of an empty or missing family, and output that is all or nothing.

- **A canary id and a canary hardware address** are planted in every encoding of the leak guard, in
  every field position (panel id, account, receiver and trailer of a cloud frame, the data of every
  UART class, code fields, garbage between frames, a cut frame, a bad checksum, HTTP reply keys and
  values, log text). 1,620 plantings in all. 822 are removed by a rule, 649 are rewritten or rebuilt
  so the value is gone, and 149 survive the rules inside an allowed class (status and event data
  pass as they are) and are then caught by the proof, which refuses to write. None reaches output.
  A second test proves the detector sees every encoding, so the first cannot pass because the scan
  is blind.
- **A canary code** is planted in every code field and every code-bearing class. It never survives:
  the field is rewritten or the frame is dropped.
- **Canary text and canary digits** (a made-up name and telephone number, also as UTF-16) are
  planted in every settings index on the rewrite list and five others, in every data type, in every
  table, and in a reply of each of the 126 other sub-commands, from the panel and inside a cloud
  frame. None survives except in the flags replies described in section 2, and only as one byte.
- **A canary date** (23:58:57 on 31 December 2026, as panel clock bytes, as seconds since 1970 and as
  a cloud time stamp) is planted in every frame that has a place for one: the panel state in each
  of its shapes, the panel time reply, the set time request, the event logs, the last event of a
  zone, an image header. Each is rewritten to the fixed moment or the frame is dropped.

## 8. What the scrubber did to the test-derived inputs

One export run records 151,155 calls from the 1,310 passing reference tests. The unit below is a
distinct input (after de-duplication) of a recorded call.

| Outcome | Rule | Distinct inputs |
|---|---|---|
| kept | `allowed` | 1,755 |
| kept | `rewritten` | 141 |
| dropped | `b0-write` | 57,532 |
| dropped | `not-representable` | 15,875 |
| dropped | `not-a-frame` | 8,247 |
| dropped | `checksum` | 7,426 |
| dropped | `class-not-allowed` | 1,363 |
| dropped | `bytes-outside-a-valid-frame` | 1,096 |
| dropped | `panel-memory` | 867 |
| dropped | `not-one-frame` | 606 |
| dropped | `b0-reply-records-unparsed` | 107 |
| dropped | `b0-reply-sub-not-allowed` | 96 |
| dropped | `read-area-not-reviewed` | 71 |
| dropped | `length` | 59 |
| dropped | `sensitive-setting-value` | 56 |
| dropped | `bytes-not-verifiable` | 38 |
| dropped | `b0-35-index-not-reviewed` | 35 |
| dropped | `b0-reply-code-index` | 18 |
| dropped | `b0-42-table-not-reviewed` | 16 |
| dropped | `http-body-never-copied` | 15 |
| dropped | `f4-subtype-not-allowed` | 13 |
| dropped | `09-with-payload` | 11 |
| dropped | `free-text-value` | 9 |
| dropped | `image-data` | 9 |
| dropped | `cloud-length-or-crc` | 8 |
| dropped | `cloud-encrypted` | 5 |
| dropped | `device-id-value` | 4 |
| dropped | `network-setting-value` | 3 |
| dropped | `output:read-area-not-reviewed` | 3 |
| total | | 95,484 |

Counted as distinct frames that reached a UART gate (43,158 in all):

| Outcome | Rule | Distinct frames |
|---|---|---|
| keep | `allowed` | 58 |
| rewrite | `setting-value` | 11 |
| rewrite | `code-field` | 3 |
| rewrite | `clock-field` | 1 |
| drop | `b0-write` | 28,624 |
| drop | `not-a-frame` | 8,221 |
| drop | `checksum` | 4,109 |
| drop | `class-not-allowed` | 1,361 |
| drop | `not-one-frame` | 570 |
| drop | `panel-memory` | 87 |
| drop | `length` | 56 |
| drop | `f4-subtype-not-allowed` | 12 |
| drop | `09-with-payload` | 9 |
| drop | `b0-35-index-not-reviewed` | 9 |
| drop | `b0-reply-records-unparsed` | 6 |
| drop | `read-area-not-reviewed` | 5 |
| drop | `b0-42-table-not-reviewed` | 4 |
| drop | `b0-reply-code-index` | 4 |
| drop | `b0-reply-sub-not-allowed` | 4 |
| drop | `image-data` | 4 |
| total | | 43,158 |

The large numbers come from loops in the tests (one test walks thousands of download codes, others
cut and corrupt frames byte by byte). The restricted classes are replaced by designed vectors with
the fixture codes.

**Frames from the reference tests that are in `tests/vectors`.** The file header of the reference's
`test_frames.py` says its panel frames were captured from the panel. Those that survive are all in
allowed classes, as section 6.4 of the inventory permits. `docs/design/README.md` says that
`tests/vectors` holds designed inputs plus frames taken from the reference test suite, which is
already public, and the generated `vector-format.md` now says the same. Whether they may stay is
not the exporter's decision: it is ruling R-43 in `open-rulings.md`, settled by default on
17 Dec 2026: they stay.

What they are, plainly (security review, minor m1). They are not only status, event and
acknowledgement frames. The 73 distinct frames below include 2 arm frames, 2 logins of class 24
and 1 enrol frame (their code fields hold the fixture codes), settings requests, and 18 B0 replies of which
15 are settings replies. Their decoded content is delays, a volume, partitioning, chime and a
zone-type table. One of them was a panel state reply whose clock bytes read as the evening of
16 Dec 2026, a real moment from a live panel. It came through because every B0 reply that was not
a settings reply passed unread. Since 18 Dec 2026 its clock holds the fixed moment, the settings
replies hold synthetic values where the allowlist says so, and B0 replies of sub-commands 0d, 0f
and 25, which are not on the list, and every B0 type 02 part, are dropped.
Distinct frames kept from recorded inputs, by class (kept and rewritten together):

| Class | Distinct frames |
|---|---|
| `02 (4 bytes)` | 2 |
| `02 (5 bytes)` | 2 |
| `06` | 2 |
| `07` | 5 |
| `08` | 1 |
| `09` | 1 |
| `0b` | 1 |
| `0f` | 2 |
| `24` | 2 |
| `3c` | 4 |
| `3e` | 1 |
| `a1` | 2 |
| `a2` | 2 |
| `a5 04` | 5 |
| `a5 0d` | 1 |
| `a7` | 3 |
| `ab 03` | 1 |
| `ab 0a` | 1 |
| `ad 0a` | 1 |
| `ad 0b` | 1 |
| `ad 0d` | 1 |
| `b0 type 01 cmd 0c` | 1 |
| `b0 type 01 cmd 17` | 1 |
| `b0 type 01 cmd 24` | 1 |
| `b0 type 01 cmd 25` | 1 |
| `b0 type 01 cmd 35` | 5 |
| `b0 type 01 cmd 42` | 4 |
| `b0 type 01 cmd 6a` | 1 |
| `b0 type 03 cmd 06` | 1 |
| `b0 type 03 cmd 24` | 1 |
| `b0 type 03 cmd 35` | 10 |
| `b0 type 03 cmd 42` | 5 |
| `b0 type 03 cmd 51` | 1 |
| total | 73 |

**The 52 literals of inventory section 1f.** The same count, made by a rule so it can be repeated: a
hex literal of at least 3 bytes in the test sources counts as a frame when its first byte (after an
optional `0d`) is a class the scrubber names. Only the class bytes are looked at.

| Rule | Inventory 1f | Counted here |
|---|---|---|
| drop 3f | 14 | 15 |
| drop b0 write | 10 | 10 |
| drop 3d, 3b, 33 | 4 | 4 |
| drop f4 03, f4 05 | 4 | 4 |
| review b0 cmd 35 reply | 6 | 6 |
| review b0 cmd 42 reply | 5 | 5 |
| review 3e | 4 | 4 |
| rewrite a1, 24, ab 0a | 5 | 6 |
| drop ab or ad sub-type | 0 | 2 |
| allowed | 118 | 110 |
| not a panel frame | 150 | 142 |
| restricted, total | 52 | 56 |
| all literals | 320 | 308 |

Six of the eight restricted rows agree exactly and two differ by one. The inventory counted by hand.
None of these literals reaches `tests/vectors` unless a generator made the frame.

## 9. Dry run over the December logs and the preserved log

`python3 -B tools/exporter/dryrun.py`, run again on 18 Dec 2026 after the B0 allowlist. Sources by
their inventory ids: D2 to D7 are `live-*.log` (run2, run6, run7, run8, run10, run11), S1 is the
preserved `all.log`. D7 is believed to be a subset of S1, so the two are not to be added up. Output
went only to `private/scrubbed/` (one trace per source, `COUNTS.md`, `REPORT.jsonl`), written in one
step after every source passed. Nothing was promoted. Only counts and class labels were looked at.

The parser agrees with inventory section 2 on every total it can be compared with: 2,539 panel
frames in D2 to D7, 439 settings replies of cmd 35 of which 77 carry a code-bearing index, 1,457
cloud frames in and 1,446 out, 231 image data frames in D7.

Summary for D2 to D7 together, with the run of 17 Dec 2026 for comparison:

| Link and direction | In | Survive | Survive on 17 Dec | Dropped | Main drop rules |
|---|---|---|---|---|---|
| UART, panel to bridge | 2,539 | 1,416 (109 with the clock rewritten, 165 with settings rewritten) | 1,617 | 1,123 | 375 sub-command not allowed, 239 image data, 182 index not reviewed, 145 table not reviewed, 92 reply in parts, 77 code index, 13 panel memory |
| UART, bridge to panel | 552 | 538 (27 regenerated) | 538 | 14 | 14 hidden in source (`3e`) |
| Cloud to bridge | 1,457 | 1,443 (38 regenerated) | 1,443 | 14 | 14 hidden in source (`3e`) |
| Bridge to cloud | 1,446 | 858 | 929 | 588 | 194 sub-command not allowed, 135 index not reviewed, 135 table not reviewed, 72 code index, 39 reply in parts, 13 panel memory |

S1: 2,636 panel frames in, 919 survive (1,044 on 17 Dec). 4,317 records in all, 2,271 trace lines
written (2,433 on 17 Dec).

What changed. On 17 Dec 400 `b0 type 03` replies of S1 survived unread, under one label. Now the
label shows the sub-command, and only the allowlisted ones survive: the flags (`02`, `08`, `09`,
`0a`, `0b`, `0e`, `18`, `19`, `1d`, `27`, `28`, `53`), busy (`06`), "ask me" (`39`) and the panel state
(`24`, clock rewritten). Every other sub-command, zone names (`21`) among them, is dropped. Settings replies that were dropped as "not reviewed" before are now kept
when every record is on the rewrite list, with their values replaced.


**UART, panel to bridge: frames that survive**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `02 (4 bytes)` | 0 | 6 | 8 | 9 | 9 | 9 | 32 |
| `02 (5 bytes)` | 18 | 192 | 129 | 103 | 108 | 135 | 372 |
| `07` | 0 | 0 | 0 | 0 | 0 | 4 | 14 |
| `3c` | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| `a5 01` | 0 | 0 | 0 | 0 | 0 | 8 | 24 |
| `a5 02` | 0 | 0 | 0 | 0 | 1 | 0 | 7 |
| `a5 03` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 04` | 4 | 7 | 7 | 7 | 7 | 6 | 21 |
| `a5 05` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 06` | 0 | 0 | 2 | 3 | 0 | 0 | 2 |
| `a5 07` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 08` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 09` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0a` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0b` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0c` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0d` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0e` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 0f` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `a5 10` | 0 | 1 | 0 | 0 | 1 | 1 | 4 |
| `a7` | 0 | 6 | 2 | 0 | 7 | 9 | 28 |
| `ab 03` | 5 | 22 | 1 | 0 | 7 | 20 | 50 |
| `ad 0d` | 0 | 0 | 0 | 0 | 0 | 1 | 2 |
| `b0 type 03 cmd 02` | 0 | 1 | 0 | 0 | 1 | 1 | 2 |
| `b0 type 03 cmd 06` | 0 | 2 | 2 | 1 | 2 | 4 | 12 |
| `b0 type 03 cmd 08` | 1 | 4 | 1 | 2 | 2 | 3 | 9 |
| `b0 type 03 cmd 09` | 1 | 4 | 1 | 2 | 2 | 3 | 9 |
| `b0 type 03 cmd 0a` | 1 | 3 | 2 | 1 | 1 | 3 | 9 |
| `b0 type 03 cmd 0b` | 1 | 4 | 1 | 2 | 2 | 3 | 9 |
| `b0 type 03 cmd 0e` | 1 | 8 | 5 | 5 | 5 | 6 | 16 |
| `b0 type 03 cmd 18` | 1 | 3 | 2 | 1 | 2 | 3 | 14 |
| `b0 type 03 cmd 19` | 0 | 6 | 5 | 3 | 6 | 5 | 15 |
| `b0 type 03 cmd 1d` | 1 | 4 | 2 | 2 | 1 | 3 | 9 |
| `b0 type 03 cmd 24` | 4 | 26 | 17 | 14 | 22 | 26 | 85 |
| `b0 type 03 cmd 27` | 1 | 4 | 2 | 1 | 1 | 4 | 9 |
| `b0 type 03 cmd 28` | 1 | 4 | 2 | 1 | 1 | 4 | 9 |
| `b0 type 03 cmd 35` | 0 | 44 | 44 | 35 | 31 | 26 | 76 |
| `b0 type 03 cmd 39` | 0 | 5 | 6 | 6 | 8 | 7 | 27 |
| `b0 type 03 cmd 42` | 0 | 10 | 7 | 5 | 6 | 5 | 12 |
| `b0 type 03 cmd 53` | 1 | 4 | 2 | 1 | 1 | 4 | 9 |
| total | 41 | 372 | 253 | 207 | 237 | 306 | 919 |

**UART, panel to bridge: frames dropped**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `3f` | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| `b0 type 02 cmd 20` | 1 | 3 | 2 | 1 | 1 | 3 | 9 |
| `b0 type 02 cmd 42` | 0 | 25 | 22 | 17 | 14 | 14 | 33 |
| `b0 type 02 cmd 4b` | 0 | 4 | 4 | 3 | 4 | 2 | 9 |
| `b0 type 02 cmd 58` | 0 | 15 | 15 | 9 | 9 | 6 | 21 |
| `b0 type 03 cmd 00` | 0 | 1 | 1 | 0 | 0 | 1 | 3 |
| `b0 type 03 cmd 01` | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| `b0 type 03 cmd 05` | 0 | 0 | 0 | 0 | 2 | 0 | 1 |
| `b0 type 03 cmd 0c` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `b0 type 03 cmd 1f` | 1 | 4 | 2 | 2 | 1 | 3 | 9 |
| `b0 type 03 cmd 20` | 1 | 3 | 2 | 1 | 1 | 3 | 9 |
| `b0 type 03 cmd 21` | 1 | 4 | 2 | 2 | 1 | 3 | 9 |
| `b0 type 03 cmd 22` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `b0 type 03 cmd 23` | 0 | 2 | 1 | 2 | 1 | 1 | 3 |
| `b0 type 03 cmd 2b` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `b0 type 03 cmd 2d` | 1 | 10 | 5 | 5 | 4 | 6 | 16 |
| `b0 type 03 cmd 35` | 0 | 67 | 62 | 51 | 44 | 35 | 106 |
| `b0 type 03 cmd 37` | 2 | 8 | 4 | 3 | 2 | 7 | 19 |
| `b0 type 03 cmd 38` | 2 | 8 | 3 | 3 | 3 | 7 | 18 |
| `b0 type 03 cmd 3d` | 1 | 4 | 2 | 1 | 1 | 3 | 9 |
| `b0 type 03 cmd 42` | 0 | 44 | 32 | 24 | 20 | 25 | 60 |
| `b0 type 03 cmd 4b` | 0 | 4 | 4 | 3 | 4 | 2 | 9 |
| `b0 type 03 cmd 4e` | 0 | 4 | 4 | 3 | 3 | 1 | 3 |
| `b0 type 03 cmd 4f` | 0 | 4 | 4 | 3 | 3 | 1 | 3 |
| `b0 type 03 cmd 54` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `b0 type 03 cmd 56` | 0 | 2 | 2 | 2 | 1 | 1 | 3 |
| `b0 type 03 cmd 58` | 0 | 5 | 5 | 3 | 3 | 2 | 7 |
| `f4 03` | 0 | 0 | 0 | 0 | 0 | 8 | 35 |
| `f4 05` | 0 | 0 | 0 | 0 | 0 | 231 | 1277 |
| total | 10 | 241 | 198 | 155 | 139 | 380 | 1717 |

**UART, bridge to panel: frames that survive**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `09` | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| `0f` | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| `a2` | 4 | 6 | 5 | 4 | 4 | 11 | 30 |
| `ad 0b` | 0 | 0 | 0 | 0 | 0 | 1 | 2 |
| `b0 type 01 cmd 0c` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `b0 type 01 cmd 0e` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `b0 type 01 cmd 19` | 0 | 4 | 4 | 3 | 4 | 4 | 8 |
| `b0 type 01 cmd 22` | 0 | 5 | 5 | 4 | 4 | 3 | 10 |
| `b0 type 01 cmd 23` | 0 | 2 | 1 | 2 | 1 | 1 | 3 |
| `b0 type 01 cmd 24` | 0 | 4 | 4 | 3 | 3 | 2 | 5 |
| `b0 type 01 cmd 2b` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `b0 type 01 cmd 2d` | 0 | 5 | 4 | 3 | 3 | 3 | 8 |
| `b0 type 01 cmd 35` | 0 | 32 | 26 | 22 | 18 | 19 | 49 |
| `b0 type 01 cmd 42` | 0 | 39 | 28 | 20 | 21 | 21 | 58 |
| `b0 type 01 cmd 4b` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `b0 type 01 cmd 4e` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `b0 type 01 cmd 4f` | 0 | 4 | 4 | 3 | 4 | 1 | 3 |
| `b0 type 01 cmd 54` | 0 | 5 | 4 | 3 | 3 | 3 | 9 |
| `b0 type 01 cmd 56` | 0 | 2 | 2 | 2 | 1 | 1 | 3 |
| `b0 type 01 cmd 58` | 0 | 5 | 6 | 3 | 3 | 3 | 8 |
| total | 4 | 138 | 119 | 94 | 91 | 92 | 249 |

**UART, bridge to panel: frames dropped**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `3e` | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| total | 0 | 2 | 3 | 3 | 3 | 3 | 10 |

**Cloud to bridge: frames that survive (rebuilt under the fake id)**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `DUH none` | 0 | 0 | 0 | 0 | 0 | 2 | 37 |
| `VIS-ACK 02 (4 bytes)` | 4 | 10 | 10 | 10 | 10 | 7 | 24 |
| `VIS-ACK 02 (5 bytes)` | 4 | 203 | 173 | 155 | 148 | 138 | 391 |
| `VIS-BBA 09` | 11 | 2 | 3 | 3 | 3 | 3 | 10 |
| `VIS-BBA 0f` | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| `VIS-BBA a2` | 4 | 6 | 5 | 4 | 4 | 11 | 30 |
| `VIS-BBA ad 0a` | 3 | 6 | 4 | 3 | 3 | 0 | 0 |
| `VIS-BBA ad 0b` | 0 | 0 | 0 | 0 | 0 | 1 | 2 |
| `VIS-BBA b0 type 01 cmd 0c` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 01 cmd 0e` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 01 cmd 19` | 0 | 4 | 4 | 3 | 4 | 4 | 8 |
| `VIS-BBA b0 type 01 cmd 22` | 0 | 5 | 5 | 4 | 4 | 3 | 10 |
| `VIS-BBA b0 type 01 cmd 23` | 0 | 2 | 1 | 2 | 1 | 1 | 3 |
| `VIS-BBA b0 type 01 cmd 24` | 0 | 4 | 4 | 3 | 3 | 2 | 5 |
| `VIS-BBA b0 type 01 cmd 2b` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `VIS-BBA b0 type 01 cmd 2d` | 0 | 5 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 01 cmd 35` | 0 | 32 | 26 | 22 | 18 | 20 | 50 |
| `VIS-BBA b0 type 01 cmd 42` | 0 | 39 | 28 | 20 | 21 | 21 | 58 |
| `VIS-BBA b0 type 01 cmd 4b` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `VIS-BBA b0 type 01 cmd 4e` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `VIS-BBA b0 type 01 cmd 4f` | 0 | 4 | 4 | 3 | 4 | 1 | 3 |
| `VIS-BBA b0 type 01 cmd 54` | 0 | 5 | 4 | 3 | 3 | 3 | 10 |
| `VIS-BBA b0 type 01 cmd 56` | 0 | 2 | 2 | 2 | 1 | 1 | 3 |
| `VIS-BBA b0 type 01 cmd 58` | 0 | 5 | 6 | 3 | 3 | 3 | 8 |
| total | 26 | 357 | 306 | 262 | 252 | 240 | 703 |

**Cloud to bridge: frames dropped**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `VIS-BBA 3e` | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| total | 0 | 2 | 3 | 3 | 3 | 3 | 10 |

**Bridge to cloud: frames that survive (rebuilt under the fake id)**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `VIS-ACK 02 (4 bytes)` | 3 | 12 | 12 | 12 | 12 | 9 | 30 |
| `VIS-ACK 02 (5 bytes)` | 4 | 134 | 114 | 88 | 85 | 87 | 231 |
| `VIS-BBA 06` | 4 | 8 | 5 | 4 | 4 | 1 | 4 |
| `VIS-BBA 3c` | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| `VIS-BBA a5 01` | 0 | 0 | 0 | 0 | 0 | 8 | 21 |
| `VIS-BBA a5 04` | 4 | 5 | 5 | 4 | 4 | 3 | 9 |
| `VIS-BBA ad 0d` | 0 | 0 | 0 | 0 | 0 | 1 | 2 |
| `VIS-BBA b0 type 03 cmd 06` | 0 | 2 | 2 | 1 | 2 | 2 | 10 |
| `VIS-BBA b0 type 03 cmd 0e` | 0 | 4 | 4 | 3 | 3 | 3 | 7 |
| `VIS-BBA b0 type 03 cmd 19` | 0 | 4 | 4 | 3 | 3 | 2 | 5 |
| `VIS-BBA b0 type 03 cmd 24` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `VIS-BBA b0 type 03 cmd 35` | 0 | 35 | 32 | 23 | 19 | 20 | 58 |
| `VIS-BBA b0 type 03 cmd 42` | 0 | 10 | 4 | 2 | 5 | 4 | 9 |
| total | 15 | 220 | 189 | 146 | 143 | 145 | 400 |

**Bridge to cloud: frames dropped**

| Class | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| `VIS-BBA 3f` | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| `VIS-BBA b0 type 02 cmd 42` | 0 | 0 | 0 | 13 | 13 | 13 | 32 |
| `VIS-BBA b0 type 02 cmd 4b` | 0 | 0 | 0 | 3 | 3 | 2 | 4 |
| `VIS-BBA b0 type 02 cmd 58` | 0 | 0 | 0 | 5 | 7 | 6 | 21 |
| `VIS-BBA b0 type 03 cmd 0c` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 03 cmd 22` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `VIS-BBA b0 type 03 cmd 23` | 0 | 2 | 1 | 2 | 1 | 1 | 3 |
| `VIS-BBA b0 type 03 cmd 2b` | 0 | 5 | 5 | 4 | 4 | 3 | 9 |
| `VIS-BBA b0 type 03 cmd 2d` | 0 | 5 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 03 cmd 35` | 0 | 52 | 52 | 40 | 36 | 27 | 88 |
| `VIS-BBA b0 type 03 cmd 42` | 0 | 43 | 26 | 24 | 20 | 22 | 55 |
| `VIS-BBA b0 type 03 cmd 4b` | 0 | 4 | 4 | 3 | 3 | 2 | 4 |
| `VIS-BBA b0 type 03 cmd 4e` | 0 | 4 | 4 | 3 | 3 | 1 | 3 |
| `VIS-BBA b0 type 03 cmd 4f` | 0 | 4 | 4 | 3 | 3 | 1 | 3 |
| `VIS-BBA b0 type 03 cmd 54` | 0 | 4 | 4 | 3 | 3 | 3 | 8 |
| `VIS-BBA b0 type 03 cmd 56` | 0 | 2 | 2 | 2 | 1 | 1 | 3 |
| `VIS-BBA b0 type 03 cmd 58` | 0 | 5 | 3 | 1 | 2 | 2 | 7 |
| `VIS-BBA f4 03` | 0 | 0 | 0 | 0 | 0 | 0 | 1 |
| `VIS-BBA f4 05` | 0 | 0 | 0 | 0 | 0 | 0 | 33 |
| total | 0 | 141 | 120 | 119 | 112 | 96 | 309 |

**Decisions by rule**

| Record | Direction | Outcome | Rule | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|---|---|---|
| cloud | rx | drop | hidden-in-source | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| cloud | rx | rewrite | rebuilt-under-fake-id | 15 | 353 | 301 | 256 | 246 | 234 | 683 |
| cloud | rx | rewrite | regenerated-synthetic | 11 | 4 | 5 | 6 | 6 | 6 | 20 |
| cloud | tx | drop | inner:b0-35-index-not-reviewed | 0 | 35 | 33 | 25 | 24 | 18 | 60 |
| cloud | tx | drop | inner:b0-42-table-not-reviewed | 0 | 43 | 26 | 24 | 20 | 22 | 55 |
| cloud | tx | drop | inner:b0-reply-code-index | 0 | 17 | 19 | 15 | 12 | 9 | 28 |
| cloud | tx | drop | inner:b0-reply-in-parts | 0 | 0 | 0 | 13 | 13 | 13 | 32 |
| cloud | tx | drop | inner:b0-reply-sub-not-allowed | 0 | 44 | 40 | 39 | 40 | 31 | 90 |
| cloud | tx | drop | inner:image-data | 0 | 0 | 0 | 0 | 0 | 0 | 34 |
| cloud | tx | drop | inner:panel-memory | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| cloud | tx | rewrite | rebuilt-under-fake-id | 15 | 220 | 189 | 146 | 143 | 145 | 400 |
| uart | rx | drop | b0-35-index-not-reviewed | 0 | 47 | 42 | 35 | 32 | 26 | 77 |
| uart | rx | drop | b0-42-table-not-reviewed | 0 | 44 | 32 | 24 | 20 | 25 | 60 |
| uart | rx | drop | b0-reply-code-index | 0 | 20 | 20 | 16 | 12 | 9 | 29 |
| uart | rx | drop | b0-reply-in-parts | 0 | 25 | 22 | 17 | 14 | 14 | 33 |
| uart | rx | drop | b0-reply-sub-not-allowed | 10 | 103 | 80 | 60 | 58 | 64 | 196 |
| uart | rx | drop | image-data | 0 | 0 | 0 | 0 | 0 | 239 | 1312 |
| uart | rx | drop | panel-memory | 0 | 2 | 2 | 3 | 3 | 3 | 10 |
| uart | rx | keep | allowed | 37 | 304 | 197 | 162 | 186 | 256 | 766 |
| uart | rx | rewrite | clock-field | 4 | 26 | 17 | 14 | 22 | 26 | 85 |
| uart | rx | rewrite | setting-value | 0 | 42 | 39 | 31 | 29 | 24 | 68 |
| uart | tx | drop | hidden-in-source | 0 | 2 | 3 | 3 | 3 | 3 | 10 |
| uart | tx | keep | allowed | 4 | 134 | 114 | 88 | 85 | 86 | 229 |
| uart | tx | keep | regenerated-synthetic | 0 | 4 | 5 | 6 | 6 | 6 | 20 |

**Lines and bytes the parser did not turn into a record**

| Reason | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| line-without-a-frame | 37 | 306 | 251 | 205 | 201 | 179 | 532 |

**Totals**

| | D2 | D3 | D4 | D5 | D6 | D7 | S1 |
|---|---|---|---|---|---|---|---|
| frame records parsed | 96 | 1473 | 1191 | 989 | 980 | 1265 | 4317 |
| trace lines written | 86 | 1087 | 867 | 709 | 723 | 783 | 2271 |
| panel id is this installation's | yes | yes | yes | yes | yes | yes | yes |

## 10. Sources that stay private

- Every capture file stays where it is or under the git-ignored `private/`. Only exporter output may
  be committed, and promotion of a scrubbed capture into a committed fixture is a separate decision.
- Never an input to committed fixtures, even through the scrubber: all picture, audio and rebuilt
  media files, `replay_image.h`, the image experiments H2 and H3, the flash backup, J4, the
  whole-house logs H1 and H5, the hand-built upload bodies S6, and the third-party logs S5.
- `scratchpad/live/` is not opened by any tool here. `dryrun.py` refuses a path under it.
- A private PL3.1 research tree is never a source of vectors: it holds the real panel id in tracked files.
- May go through the scrubber into `private/scrubbed/`: D1 to D7, S1, S4, J1, J2 (short frames only),
  H4 (control frames only), S2 (login, read, replies, logout).

## 11. Limits and open points

1. **Only the December format is verified against real files**, by matching the inventory's counts. The
   parsers for the tap log, the config tool log, bare hex and other logs were written from the
   inventory's description and from the code that wrote those logs, and are tested on synthetic
   input only. Run them in dry-run mode and compare counts with inventory section 2 before use.
2. **`a5`, `a7`, `ab 03`, `3c`, settings requests and the B0 flags replies pass as they are**, as the
   specification says. If one of them ever held a denylist value the proof would refuse the whole
   output, not remove the frame. Every other B0 reply is on the allowlist of section 2 or dropped.
3. **The denylist has three lines and no code.** The plan's fuller denylist (account, hosts, Wi-Fi name,
   zone names) is not in place. Until it is, the scan cannot see those values.
4. **One list of encodings.** The proof calls `tools/leak_check.py` (section 12). The gap of five
   encodings noted here on 17 Dec 2026 is closed.
5. **The settings lists are short.** In D2 to D7 the scrubber still drops 327 settings replies on the
   panel side as not reviewed (182 by index, 145 by table). Widening a list needs a review of each
   index against the map. The 21 verbatim indexes include the entry and exit delays and the bell
   time: numbers, but part of how the house is protected. They pass only as numbers of up to 4 bytes.
6. **Timestamps inside cloud frames** are rebased for bare frames. Sealed frames are dropped whole.
7. **A code outside a code field cannot be found.** The canary test proves that a code never survives in
   a code field or in a code-bearing class. A two-byte code planted in the data of an allowed class
   (a status frame, say) would pass: nothing can tell it from data. No allowed class is known to
   carry a code, and that is the whole protection.
8. **A third-party pre-commit secret scanner sends staged content off the machine** (security
   review, finding M2). A contributor who runs one should know that. The leak guard of section 12
   runs locally and sends nothing.
9. **A code in a fixture.** The denylist holds no code, on purpose. `tools/fixture_check.py` checks every
   code field of every committed fixture against the frozen fixture values instead (section 12).

## 12. The leak guard

`tools/leak_check.py` (called by `tools/leak_check.sh`) is the guard over what is committed. Its
denylist lives outside the repo, in `~/.config/visonic-esphome/denylist`, or where
`VISONIC_DENYLIST` points. It refuses to run, exit status 2, when the denylist is missing, cannot be
read, holds no usable line, or has a line shorter than four characters. It never prints a value:
only the line number and the form.

| Mode | What it reads |
|---|---|
| no argument | what is staged, read from the index with `git cat-file`, not from the working tree |
| `--all` | every tracked file and every untracked file that is not ignored |
| `--commit-msg FILE` | the commit message. The `commit-msg` hook passes the file |
| every mode | the names of all branches and tags |

Forms of each value: as written in any letter case; its characters as hex pairs, as decimal
numbers and in base64; for a value that is an even number of hex digits, the byte pairs in either
order, bare or joined by space, comma, colon, semicolon, dash, underscore or full stop, with `0x`,
backslash-x or percent; the bytes as a decimal list in either order; the bytes as one decimal
integer in either byte order; the raw bytes in either order and base64 of them.

Views of the content: as it is; with NUL bytes removed (UTF-16 and UTF-32); behind backslash-x,
backslash-u, octal, percent and numeric character reference escapes; with line breaks removed
between hex digits (a wrapped hex string, a pair split across lines); the hex columns of a hex
dump joined across lines (`xxd`, `hexdump -C`, `od`); decoded base64 runs. Inside gzip, bzip2, xz,
zip (a wheel is a zip) and tar, to four levels, with the names of the members. A symbolic link is
read as its target. A container that cannot be opened, is deeper or unpacks to more than 512 MB
fails the check. File names that carry secrets or captures by their nature (`secrets.yaml`, `.env`,
`*.vtap`, `*.pcap`, `*.pem`, `*.key`, `*.log` and others) are refused outright, and the root
`.gitignore` ignores the same names. A test keeps the two lists in step.

**False alarms, measured** by `tools/tests_leak/measure.py` on 18 Dec 2026 over the 1,274 tracked
files (48.5 MB after unpacking): 300 random 3-byte ids and 100 random hardware addresses, none of
them in the tree on purpose. 3 of the 300 ids (1.0%) raise a false alarm somewhere: one as base64
of the bytes standing alone (in a vendored map and in the vendored wheel), one as hex pairs in a
vector, one as reversed hex pairs in `third_party/visonic-maps/SHA256SUMS`. Two of the three are
only in `third_party/`. None of the 100 addresses raises one. A false alarm costs a look and a new
fixture value, not a leak.

**Hooks.** This machine sets `core.hooksPath`, so git runs the repo's own hooks only when the global
hook passes the call on. `tools/leak_check.py --print-hook NAME` prints the four scripts. The repo
hooks are found through `git rev-parse --git-common-dir`, so they also run in a linked worktree,
where `.git` is a file and a test for `.git/hooks/pre-commit` is always false. The guard never
writes a hook itself.

**The fixture check.** `tools/fixture_check.py` knows where a code, a panel id, an account, a
hardware address, a key or a token sits in each kind of fixture and accepts only the frozen fixture
values there. It reads `tests/vectors/`, `tests/scenarios/`, every other `.jsonl` under `tests/`,
every YAML under `tests/` and `docs/` and every YAML block in a document. A frame of a code-bearing
class in a layout it does not know fails. So does a field whose name says it is sensitive and for
which it has no rule. The code-bearing classes and offsets are restated from the reference codec
and frames and from pinned pyvisonic's send table (its header names the lines).

Tests: `tools/tests_leak/` (`test_leak_check.py`, `test_gitignore.py`, `test_fixture_check.py`), all
values invented, run with `python3 -B -m unittest discover -s tools/tests_leak`.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No rule and no count was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2 | "the fixture code", not named | the two frozen fixture codes | the packages used three different download codes |
| Section 8 | "`docs/design/README.md` calls `tests/vectors` synthetic. Whether they may stay is not the exporter's decision" | the README's present wording, the conflicting sentence of `vector-format.md`, and ruling R-43 | the question had no owner |

### After the security review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2 | every B0 reply that was not a settings reply passed unread | an allowlist by sub-command. Type 02 parts dropped. The panel clock rewritten | security review M4: one committed vector carried a real panel date and time |
| Section 2 | settings: a reviewed list, kept as they are, or dropped | verbatim (numbers only), rewritten to a synthetic value of the same shape, or dropped | review M4. Tables 31 and 32 (49 and 50 in decimal) are the layout of the house |
| Section 2 | the generator lane wanted the download code in every B0 write | siren, set baud and siren mode want the user code | pyvisonic's send table |
| Section 2 | count label `b0 type 03` for most replies | `b0 type TT cmd CC` for every B0 frame | the dry run must show what survives |
| Section 6 | the proof kept its own list of encodings | it calls the leak guard. Output is written all or nothing | review M3 |
| Sections 7 to 9 | counts of 17 Dec | counts of 18 Dec | the rules changed |
| Section 8 | the kept frames were described as status, event and acknowledgement frames | what they are | review m1 |
| Section 11 | the pre-commit secret scan "was not run" | it runs and sends staged content | review M2, m7 |
| Section 12 | none | the leak guard, its false alarm rate, and the fixture check | review M3, M6 |

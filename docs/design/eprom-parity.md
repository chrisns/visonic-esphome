# The start-up download: what it says, against pyvisonic 4.1.6 (20 Dec 2026)

What the firmware takes from the panel memory that the start-up download reads, beyond the
zone list, the bypass setting and the code check it already used. Each item is decoded as
pyvisonic 4.1.6 decodes it for a PowerMaster. The vectors are made by pyvisonic itself.

## 1. Where it lives

| What | Address | pyvisonic | Firmware |
|---|---|---|---|
| zone name reference, per zone | 2400, 64 bytes | `ZONENAME_MAS`, py_eprom.py:216; `zn & 0x1F`, py_visonic_devices.py:233-237 | `ZoneState::name_ref` (existing) |
| standard zone strings, 21 x 16 | 6400 | `ZONE_STR_NAM`, py_eprom.py:206 | `PanelDecoder::zone_string`, `zone_label` |
| custom zone strings, 10 x 16 | 6736 | `ZONE_STR_EXT`, py_eprom.py:207 | the same |
| entry delay 1, entry delay 2 | 257, 258 | `"entryDelays"`, py_eprom.py:89 | `PanelDecoder::entry_delay_s`, `zone_entry_delay_s` |
| exit delay | 259 | `"exitDelay"`, py_eprom.py:90 | `PanelDecoder::exit_delay_s` |
| siren (bell) time, minutes | 260 | `BELL_TIME`, py_eprom.py:91; py_visonic_devices.py:608-614 | `PanelDecoder::bell_minutes` (the bell timer was already set) |
| user code slots, 48 x 2 | 2712 | `USERCODE_MAS`, py_eprom.py:203 | `PanelDecoder::user_slots`: presence only |

The strings and the slots were already read by the download (blocks 6400 to 6895 and 2712);
only their decode is new.

## 2. Zone names

The reference picks a string as `get_panel_string_name` does (py_visonic_devices.py:206-212):
0 to 20 a standard string, 21 to 30 custom string `ref - 21`, 31 none. Both tables lie end to
end in memory (6400 + 16 x ref). A string is made as `lookup_eprom` makes a `PDT.STRING`
(py_eprom.py:615-622): every FF byte is left out, then Python's `strip()` takes whitespace off
both ends (Python's whitespace below 256: 09 to 0D, 1C to 20, 85, A0).

Two choices of the firmware, both written into the vectors as the firmware's form of
pyvisonic's string: a byte is the Latin-1 code point Python's `chr` makes, written as UTF-8;
a control character (below 20, 7F, 80 to 9F) is written `?`, so that no event or log line
carries one. A name is known only once the download is complete, as in pyvisonic.

The name goes to the `name` field of `esphome.visonic_alarm_event` for the entry delay, the
alarm and its end (`ha-surface.md` section 8.8). With no name, the device name (`Zone 01`)
stays. The `Alarm source` entity keeps the device name. Zone entities: not done. An ESPHome
binary sensor has no attributes, and 64 text sensors would cost RAM, flash and entities on
a board that is near its limits (`make size`). Still open.

## 3. Delays

pyvisonic shows a delay only when its table names the value (entry: 0, 15, 30, 45, 60, 180,
240; exit: 30, 60, 90, 120, 180, 240); `lookup_eprom` drops any other (py_eprom.py:624-628),
and so does the firmware. Entry delay "None" (0) is a value: `seconds` is then `0`.

**pyvisonic's PowerMaster download list does not read 257 to 259.** The list is collated from
the settings keyed by an `EPROM` member only (py_eprom.py:364-378); `"entryDelays"` and
`"exitDelay"` are string keys, so the first block is 260 (checked by running
`EPROMManager().pm_block_download`). In pyvisonic the delays therefore read FF and are never
shown. The firmware's list is pyvisonic's (`kPm30EpromBlocks`), and the master is walked
against pyvisonic's recorded traces, so the list was not changed here.

What the firmware does: a 3F reply in the download that holds any of 257 to 259 and is not a
block of the list gives the delays, and nothing else (`PanelDecoder::handle_3f`). It counts as
no block. Today nothing asks for such a read, so the narrator sends the YAML's
`panel.exit_delay` and `panel.entry_delay`, as before. To have the panel's own delays, the
download list needs one more read (257, 3 bytes) or a wider first block (257, 4 bytes). That
changes the master's frames from pyvisonic's and needs a live test on a panel before it is
changed. Still open.

## 4. User code slots

A slot that reads `0000` or `FFFF` is empty (pyvisonic's text is `"0000"` or `".."`,
py_eprom.py:611-613). `user_slots()` is a 48-bit mask. No value leaves the decoder, and no
log line, event or vector carries one (the vectors hold only fixture code 1234).

## 5. Tests

| Test | What |
|---|---|
| `tests/eprom/eprom_decode.jsonl` | 6 vectors made by pyvisonic 4.1.6 (`tools/oracle/eprom_vectors.py`) |
| `make eprom-vectors` | makes the vectors afresh with the oracle's Python 3.14 and compares, byte for byte |
| `eprom_decode_matches_pyvisonic` | the decoder against every vector: strings, labels, delays, bell, slot mask (`tests/native/test_eprom.cpp`) |
| `trace_events_eprom_mo06_countdowns_carry_the_downloaded_seconds`, `trace_events_eprom_mo09_alarm_carries_the_downloaded_zone_name` | the recorded mock panel scenarios walked through the master and the surface with the delays delivered: the countdowns carry 60 and 45, the alarm `Kitchen` (`tests/ha6/test_trace_events.cpp`) |
| `trace_events_mo06_entry_delay_names_the_door`, `trace_events_mo09_instant_zone_is_a_perimeter_alarm` | changed pins: the name is now the mock's text (`Front door`, `Kitchen`), not `Zone 01` |
| `narrator_eprom_*` | the narrator against the fake panel: downloaded delays win, a missing one falls back to the YAML, the alarm's name (`tests/ha6/test_narrator.cpp`) |

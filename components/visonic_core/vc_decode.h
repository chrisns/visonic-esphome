#pragma once
// Derived from pyvisonic 4.1.6: the receive handlers (py_visonic_message_handling.py:
// 136-1198), the B0 chunk handlers (py_visonic_message_b0_chunk.py:327-987), the sensor and
// EPROM settings code (py_visonic_devices.py:146-760), the message base helpers
// (py_visonic_message_base.py:64-232) and the image manager (py_sensor_image.py).
//
// PanelDecoder: Phase 3a receive decode. It takes every validated frame the panel sends and
// writes the PanelState. It never writes to the line: where pyvisonic would queue a frame from
// a handler, the decoder sets a flag or a "wanted" bit that the master (Phase 3b) reads.
// report D2 is the table of what is ported, stubbed and dropped.
//
// What it holds, all of it fixed: the settings arrays the zones are built from, the EPROM
// ranges the start-up download reads that decode uses, the capture arena that images are
// reassembled into, and the panel-event queue of one frame.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_capture_arena.h"
#include "vc_panel_state.h"
#include "vc_time.h"

namespace vcore {

// The capture arena lives in vc_capture_arena.h since Phase 3b: the Core owns it and hands
// it to the decoder, whose image reassembler writes into it.
// A capture is asked for again at most this often for a bad file (py_sensor_image.py:9).
inline constexpr uint8_t kImageMaxAttempts = 3;
inline constexpr uint8_t kNoSlot = 0xFF;  // F6: a file read past the arena (no slot took it)
// A part-built image with no data for this long is given up (py_const.py:132).
inline constexpr ms_t kImageTransferTimeoutMs = 40000;
// Five checksum faults inside 600 s is a link problem (py_const.py:65-66).
inline constexpr unsigned kCrcFaultLimit = 5;
// How long after the last image frame a capture still counts as under way (py_sensor_image.py:197).
inline constexpr ms_t kImageSequenceMs = 15000;
inline constexpr ms_t kCrcFaultPeriodMs = 600000;

// The EPROM blocks the start-up download reads from a PowerMaster-30 (py_eprom.py, collated
// by collate_eprom_blocks_to_download): 29 requests, address and length.
inline constexpr size_t kEpromBlocks = 29;
struct EpromBlock {
  uint16_t addr;
  uint8_t len;
};
extern const EpromBlock kPm30EpromBlocks[kEpromBlocks];
// The block that holds PartitionEnabled (768) and the zones' partition masks (785 to 848).
inline constexpr uint16_t kPartitionBlock = 768;
// How many partitions the start-up download says are in use, by pyvisonic's rule
// (vc_decode.cpp). `block` is block 768 as read; `zones` the panel's zone capacity. 1 or more.
uint8_t eprom_partitions(ByteView block, size_t zones);

// Integration: the other users of the arena's slots (the cloud's film poster and Home
// Assistant's capture shelf, vc_cloud_side.h). Without a sink the reassembler takes the slots
// in turn, as pyvisonic's single buffer is reused.
class CaptureSink {
 public:
  // The slot a new file goes into, looking from `from` on: an empty one first, then one only
  // held for Home Assistant. Never a slot the poster or a fetch reads. False: none.
  virtual bool pick_slot(uint8_t from, ms_t now, uint8_t *out) = 0;
  // Every image header of a zone the panel has (taken into a slot or not): zone 1 to 64, the
  // header's own zone byte (BCD), capture id, image id, the declared count (0xFF: not yet).
  virtual void header(uint8_t zone, uint8_t zone_byte, uint8_t uid, uint8_t image_id, uint8_t total, ms_t now) = 0;
  // A file now fills `slot` (after header()).
  virtual void file_started(uint8_t slot, ms_t now) = 0;
  // The file in `slot` is complete and kept: its CRC is good, or it is the third copy of a clip.
  virtual void file_ready(uint8_t slot, uint16_t size, bool audio, bool last, ms_t now) = 0;
  // The file in `slot` was given up: a bad copy, a chunk out of sequence, a new header, too large a picture.
  virtual void file_dropped(uint8_t slot, ms_t now) = 0;
  // F6: a whole good file that found no slot at its header. It was read past, not kept, and
  // acknowledged good, so the panel is never held (film-streaming.md section 7). The image id
  // as in header(); `last` is the header's last-file flag.
  virtual void file_skipped(uint8_t image_id, bool audio, bool last, ms_t now) = 0;

 protected:
  ~CaptureSink() = default;
};

class PanelDecoder {
 public:
  PanelDecoder(PanelState &state, CaptureArena &arena) : st_(state), arena_(arena) {}

  // ---- input
  // A whole frame from the panel that passed its checksum (line-scheduler.md section 2, step 5).
  void on_panel_frame(ByteView frame, ms_t now);
  // A frame in the master's restart wait (boot-recovery.md rows R8 and R20). Only the state
  // is read: A5 and B0, decoded as in `as_mode`, the running mode the wait began from. The
  // flags that would make the master write are dropped, as upstream's closed port hears
  // nothing. Any other frame only notes the time (the quiet-panel detector).
  void on_wait_frame(ByteView frame, ms_t now, MasterMode as_mode);
  // A frame of a known class that arrived whole and failed its checksum (ruling R-33).
  void on_damaged(ByteView frame, ms_t now);
  // Timers: the partition's bell time and the image transfer timeout.
  void tick(ms_t now);

  // ---- what the master tells it
  // A new start of the master: the decoded state is forgotten (py_visonic_protocol_base.py:231).
  void reset_connection(ms_t now, bool keep_download = false);
  // Phase 3b, the warm restart (boot-recovery.md section 4): build the zones again from the
  // memory image a reset_connection(now, true) kept. False when nothing whole was kept.
  bool rebuild_from_kept(ms_t now) { return finish_download(now); }
  // pyvisonic's download flag: the panel is inside the master's start-up download.
  void set_download_mode(bool on) { download_mode_ = on; }
  bool download_mode() const { return download_mode_; }
  // A new download begins: what an earlier one read is cleared (py_visonic_sequencer.py:614).
  void begin_download();
  // Every block of the list has arrived with its expected length.
  bool download_complete() const { return blocks_have_ == (1ull << kEpromBlocks) - 1; }
  size_t download_blocks() const;
  // Decode what the download read and build the zones (py_visonic_devices.py:527-700, then
  // _update_all_sensors). Raises the zone events and DOWNLOAD_SUCCESS. False when the
  // download is not complete.
  bool finish_download(ms_t now);
  // A capture was asked for (AD 0B): pyvisonic reassembles a capture only for a zone that was
  // asked for on this connection (py_sensor_image.py:249-263, D2 finding 5).
  void capture_requested(uint8_t zone, ms_t now);
  void set_reassemble_every_capture(bool on) { every_capture_ = on; }
  void set_capture_sink(CaptureSink *sink) { sink_ = sink; }  // integration (vc_cloud_side.h)

  // ---- flags the master reads and clears (D2 "Hand-offs to the control side")
  struct Flags {
    bool ack_any = false;            // any ACK from the panel: resets the master's watchdog
    bool ack_plink = false;          // an ACK of the 02 43 form arrived in Standard Plus or PowerLink
    bool ab_seen = false;            // an AB frame was decoded: resets the watchdog
    bool timeout = false;            // 06
    bool access_denied = false;      // 08
    bool exit = false;               // 0F
    bool download_retry = false;     // 25
    bool panel_details = false;      // 3C, first one
    bool panel_keepalive = false;    // AB 03
    bool keepalive_unexpected = false;
    bool enrol_request = false;      // AB 0A 01
    bool powerlink_now = false;      // AB 03 took Standard Plus to PowerLink
    bool bypass_wanted = false;      // a change to disarmed: the bypass list is to be read again
    bool b0_seen = false;            // resets the master's watchdog and PowerLink counters
    bool status_seen = false;        // A5 02 or 04 outside PowerLink: resets the watchdog
    bool ask_me = false;             // B0 39 or 51: the panel asks for reads
    uint8_t ask_me_tags[16] = {};
    uint8_t ask_me_count = 0;
    bool image_ack_due = false;      // a file is complete: F4 07 and F4 10 are owed
    uint8_t image_ack_status = 0;    // 0 good, 1 bad
    uint8_t image_ack_zone = 0, image_ack_uid = 0, image_ack_id = 0;
    bool crc_problem = false;        // five checksum faults inside 600 s
    bool decoded_any = false;        // a valid frame was taken (first frame of the line)
    // Phase 3b: the hand-offs pyvisonic acts on inside its handlers.
    bool bypasstat_wanted = false;   // A5 04 or a force arm: the A2 bypass status request goes now (mh:486-492, 573-579)
    bool b0_bypass_wanted = false;   // a B0 partition change to disarmed, or a force arm: tag 0x19 joins the wanted list (mbase:204-207)
    uint8_t retry_tags[8] = {};      // B0 "invalid command" 0x0D: ask for these tags again (mh:907-916)
    uint8_t retry_tag_count = 0;
    uint8_t b0_invalid = 0;          // B0 "invalid command" 2 or 4 (mh:917-918)
    bool panel_state_24 = false;     // a B0 24 panel state was decoded (b0c:364)
    bool panel_time_valid = false;   // with it, the panel's clock: sec, min, hour, day, month, year - 2000
    uint8_t panel_time[6] = {};
    bool image_ack_last = false;     // the file owed its acknowledgement is the last of its capture
    bool block_good = false;         // a 3F of the download list arrived with its length (mh:319-338)
  };
  Flags &flags() { return flags_; }
  void clear_flags() { flags_ = Flags(); }

  uint8_t panel_type() const { return panel_type_; }
  // The panel's software revision as its 3C gives it (the byte before the type): with the
  // type it names the settings map, "pmax_<type>_<revision>". Valid with got_panel_details().
  uint8_t panel_revision() const { return panel_revision_; }

  // ---- Phase 3b: what the master reads of the download and the settings.
  bool has_block(size_t index) const { return index < kEpromBlocks && ((blocks_have_ >> index) & 1u) != 0; }
  // A stall drops the block saved last (py_visonic_sequencer.py:715-723, eprom remove_last_saved).
  void drop_last_block();
  // How many zones the panel type has (py_visonic_devices.py zone_count): a record past it
  // is never a zone, whatever bytes it holds (F5).
  void set_zone_capacity(size_t zones) { zone_cap_ = zones < kPanelZones ? zones : kPanelZones; }
  size_t zone_capacity() const { return zone_cap_; }
  // The code check (boot-recovery.md section 3): is `code` one of the panel's user codes.
  // The table stays in RAM and is never shown (S6).
  bool user_code_listed(const uint8_t code[2]) const;
  // The panel's own bypass setting from its memory (py_eprom.py:127): 0 is "no bypass".
  bool panel_bypass_allowed() const { return ep_bypass_have_ && ((ep_bypass_ >> 6) & 0x03) != 0; }
  // How many zone names and zone types a B0 poll has given (py_visonic_sequencer.py:452-472).
  size_t zone_names_len() const { return names_len_; }
  size_t zone_types_len() const { return types_len_; }
  // A file is being built: B0 requests wait (py_visonic_sequencer.py:1510-1516).
  bool image_active() const { return img_.active; }
  // A capture is under way, gaps between its files included: an image frame was taken less
  // than 15 s ago (py_sensor_image.py:197-210).
  bool image_sequence_active(ms_t now) const { return activity_known_ && now - activity_at_ < kImageSequenceMs; }
  bool got_panel_details() const { return got_panel_details_; }
  bool eprom_done() const { return eprom_done_; }
  // Diagnostics of the trigger sources (20 Dec 2026: every motion zone fired at once). The
  // B0 0x13 bitmap as last received and before that, and how many triggers came by each path.
  struct TriggerDiag {
    uint64_t bits = 0, prev_bits = 0;
    uint8_t len = 0;
    uint32_t bitmap_frames = 0, zone_events = 0, last_events = 0;
    // The last 4B frame that changed any zone's stamp: up to kRecs of those zones (diagnostics).
    static constexpr uint8_t kRecs = 8;
    uint8_t rec_zone[kRecs] = {}, rec_code[kRecs] = {};
    uint32_t rec_prev[kRecs] = {}, rec_stamp[kRecs] = {};
    uint8_t rec_n = 0;
    int64_t rec_local_now = 0;  // the wall clock's local time then, 0 when not valid
  };
  const TriggerDiag &trigger_diag() const { return trig_diag_; }
  // The trusted wall clock, for the freshness of 4B records (the master sets it every pass).
  void set_wall(const WallTime &wall) { wall_ = wall; }
  // The panel's clock measured against the wall clock: local wall time minus panel time, in
  // seconds (the master's check_time). Until it is known, 4B uses the newer-stamp rule only.
  // A new connection forgets it.
  void set_panel_offset(int64_t offset_s) {
    panel_offset_s_ = offset_s;
    panel_offset_known_ = true;
  }
  // A 4B record is fresh when its time stamp is within this of the panel's own clock now, the
  // wall clock less the measured offset (py_visonic_message_b0_chunk.py:386-392 uses 4 s and
  // panel_integration_time_difference; the offset is read to the second, every few seconds).
  static constexpr int64_t k4bFreshS = 10;

  // ---- Start-up download: what the download says that the narrator and Home Assistant show.
  // The panel's text for zone `zone` (1 to 64), from its name reference (zone_name & 0x1F) and
  // the two string tables, as pyvisonic's get_panel_string_name (py_visonic_devices.py:206-212,
  // 233-237): 0 to 20 a standard string (6400, py_eprom.py:206), 21 to 30 a custom one (6736,
  // py_eprom.py:207), 31 none. The string as lookup_eprom makes it (py_eprom.py:615-622):
  // FF bytes left out, then whitespace stripped. Written as UTF-8 (a byte is a Latin-1 code
  // point, as Python's chr), a control character as '?'. False: not downloaded, no zone, no
  // reference, or empty.
  bool zone_label(unsigned zone, char *out, size_t cap) const;
  // The string of name reference `ref` (0 to 30) the same way. False: not downloaded, 31 or
  // more, or empty.
  bool zone_string(unsigned ref, char *out, size_t cap) const;
  // The delays of py_eprom.py:89-90 (entry delay 1 and 2 at 257 and 258, the exit delay at 259),
  // in seconds. pyvisonic shows only a value its table names; any other is not known here
  // either. False: not delivered (pyvisonic's PowerMaster block list does not read 257-259, so
  // a start-up download alone never delivers them; docs/design/eprom-parity.md).
  bool exit_delay_s(uint16_t *out) const;
  bool entry_delay_s(unsigned which, uint16_t *out) const;  // which: 1 or 2
  // The entry delay that zone `zone` starts: entry delay 2 for a zone of type delay_2 (5),
  // else entry delay 1 (py_panel_settings.py:239-240).
  bool zone_entry_delay_s(unsigned zone, uint16_t *out) const;
  // The siren (bell) time in minutes, the byte as downloaded (py_eprom.py:91,
  // py_visonic_devices.py:608-614). The bell timer itself still skips 0 and FF (finish_download).
  bool bell_minutes(uint8_t *out) const;
  // Which of the 48 user code slots hold a code (py_eprom.py:203): bit n for slot n + 1. A
  // slot of 0000 or FFFF is empty. Presence only: no value leaves the decoder (S6).
  uint64_t user_slots() const;

  // The debug dump (vc_dump.h): the memory this decoder holds that a dump may show at all,
  // range `n` from 0. False past the last. Only the delays, the bell time, the bypass
  // setting and the zone records: never the user codes, the zone names, their references
  // or the device records (radio ids). This fixed allow list is what keeps phone numbers,
  // e-mail addresses, the APN and the receiver addresses out of the dump: the maps do not
  // mark those sensitive. The map's gate, which the dump also applies byte by byte, covers
  // the codes only. Empty (len 0) until the download is done.
  struct HeldRange {
    uint16_t addr = 0;
    const uint8_t *data = nullptr;
    uint16_t len = 0;
  };
  bool dump_range(size_t n, HeldRange *out) const;

 private:
  struct Settings {  // the four zone arrays of pyvisonic's panel_settings
    bool have = false;
    uint8_t enrolled[kPanelZones / 8] = {};
    uint8_t zone_type[kPanelZones] = {};
    uint8_t device_type[kPanelZones] = {};
    uint8_t zone_name[kPanelZones] = {};
  };
  struct Image {
    bool active = false;     // a file is being built (pyvisonic's _current_image)
    bool done = false;       // the last file built, not yet handled (last_image)
    uint8_t zone = 0, uid = 0, id = 0, next_seq = 0, total = 0xFF;
    bool last = false;
    uint16_t size = 0, have = 0;
    uint8_t crc[2] = {};
    uint8_t slot = 0;
    bool skip = false;       // F6: no slot took it: read past with a running CRC, not stored
    uint16_t run_crc = 0;    // the running F4 CRC of a skipped file
    ms_t last_at = 0;
  };

  void handle_a5(ByteView d, ms_t now);
  void handle_a7(ByteView d, ms_t now);
  void handle_ab(ByteView d, ms_t now);
  void handle_b0(ByteView d, ms_t now);
  void handle_3c(ByteView d);
  void handle_3f(ByteView d);
  void handle_f4(ByteView d, ms_t now);
  void finish_skipped(ms_t now);
  void process_chunk(uint8_t msg_type, uint8_t sub, uint8_t datasize, uint8_t index, ByteView data, ms_t now);
  void decode_24(ByteView panel, ByteView date, ByteView part, ms_t now);
  void decode_4b(size_t key, ByteView data, ms_t now);
  void update_partition_status(uint8_t status, uint8_t flags, uint8_t status2, ms_t now);
  void process_event(uint8_t zone, int event, ms_t now);
  void add_panel_event(int name, int code);
  void flush_panel_events(ms_t now);
  void zone_event(uint8_t device, uint8_t event_type, ms_t now);
  // The bit functions of a zone (py_sensor.py:194-317).
  enum class Fn : uint8_t { kStatus, kBattery, kTamper, kZtrip, kZtamper, kBypass, kTrigger, kMissing, kInactive, kOneWay };
  void apply(size_t key, Fn fn, bool value, ms_t now);
  void sensor_bits(ByteView data, Fn fn, size_t start, size_t end, ms_t now);
  void zone_notify(size_t key, ZoneCond cond, ms_t now);
  bool update_sensor(size_t key, ms_t now);
  bool update_all_sensors(ms_t now);
  void image_event(ImageState state, bool finished, uint8_t zone, bool zone_known, ms_t now);
  void image_ack(uint8_t zone, uint8_t uid, uint8_t id, uint8_t status);
  void image_stop();
  uint8_t *slot_data(uint8_t slot) { return arena_.data(slot); }
  void store_eprom(uint16_t addr, ByteView data);

  PanelState &st_;
  Flags flags_;
  bool download_mode_ = false;
  bool got_panel_details_ = false;
  uint8_t panel_type_ = 0;
  uint8_t panel_revision_ = 0;
  size_t zone_cap_ = kPanelZones;
  bool eprom_done_ = false;
  uint64_t blocks_have_ = 0;
  Settings set_;
  uint32_t enrolled_old_ = 0;
  bool force_arm_ = false;

  // EPROM ranges decode uses (py_eprom.py:91, 215, 216, 219).
  uint8_t ep_bell_ = 0;
  bool ep_bell_have_ = false;
  uint8_t ep_zone_data_[kPanelZones] = {};
  uint8_t ep_zone_name_[kPanelZones] = {};
  uint8_t ep_zone_ext_[kPanelZones * 10] = {};
  uint8_t ep_users_[96] = {};  // block 2712: 48 user codes, RAM only (S6)
  bool ep_users_have_ = false;
  uint8_t ep_bypass_ = 0;       // block 284
  bool ep_bypass_have_ = false;
  // Start-up download: 257-259 and the two zone string tables, 6400 to 6895.
  uint8_t ep_delays_[3] = {0xFF, 0xFF, 0xFF};
  uint8_t ep_partitions_ = 0;  // eprom_partitions() of block 768; 0: not read
  static constexpr size_t kZoneStrings = 31, kZoneStringBytes = 16;
  uint8_t ep_zone_str_[kZoneStrings * kZoneStringBytes] = {};
  int8_t last_block_ = -1;
  size_t names_len_ = 0;
  size_t types_len_ = 0;

  // One frame's panel events (pyvisonic's panel_event_data) and the last one queued.
  struct PendingEvent {
    int16_t name;
    int16_t code;
  };
  PendingEvent pending_[8] = {};
  size_t pending_count_ = 0;
  bool last_event_have_ = false;
  PendingEvent last_event_ = {};

  // Checksum faults (py_visonic_protocol_base.py:548-557).
  unsigned crc_count_ = 0;
  ms_t crc_first_ = 0;

  // Images.
  Image img_;
  bool image_ignore_ = false;          // ignore_f4_data_messages
  uint64_t zones_asked_ = 0;           // image_zone: zones a capture was asked for
  uint8_t attempts_[kPanelZones][12] = {};  // (zone, image id) -> times seen
  bool degraded_ = false;              // the capture of the zone in hand lost a file
  bool every_capture_ = false;
  uint8_t next_slot_ = 0;
  CaptureSink *sink_ = nullptr;
  ms_t now_stop_ = 0;  // the time image_stop() hands the sink
  bool activity_known_ = false;
  ms_t activity_at_ = 0;
  CaptureArena &arena_;
  TriggerDiag trig_diag_;
  WallTime wall_;
  TriggerDiag rec_pending_;  // the 4B records of the frame being walked
  // The last 4B (zone last event) time stamp per zone, and whether one has been seen since boot.
  uint32_t last_4b_stamp_[kPanelZones] = {};
  bool last_4b_seen_[kPanelZones] = {};
  // Records in the type 2 (SUB) 4B page just seen, 0 when none: the type 3 (MAIN) page that
  // follows starts at that zone (py_visonic_message_b0_chunk.py:863-894, beezero_024b_sensorcount).
  size_t sub_4b_count_ = 0;
  int64_t panel_offset_s_ = 0;
  bool panel_offset_known_ = false;
};

}  // namespace vcore

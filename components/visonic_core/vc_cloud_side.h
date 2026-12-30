#pragma once
// CloudSide: the integration of the cloud uplink (Phase 4) with the master and its capture
// arena (Phase 3b) and with Home Assistant's capture shelf, as one piece the adapter owns and
// attaches to the Core (Core::attach_side).
//
// It owns the uplink and the shelf, and it is the arena's bookkeeper:
//
//   * CaptureSink (vc_decode.h): the reassembler asks it which slot a new file takes and
//     tells it what each file became. A slot is free when it is empty, or when its file is
//     only held for Home Assistant and no fetch reads it (film-streaming.md section 4, rule 1).
//   * FilmSource (vc_uplink_https.h): the poster reads a file's bytes in place, with the two
//     spare bytes after it, and says when it is done with the slot.
//   * ShelfSource (vc_capture_shelf.h): the shelf serves the same bytes to Home Assistant.
//   * AckPacer (vc_master.h): while no slot could take the next file, the master holds the
//     image acknowledgement back, at most kFilmPaceMaxMs, then the files waiting on the cloud
//     are dropped for it (section 7, pace then drop).
//   * CaptureNamer (vc_decoded_model.h): the capture event Home Assistant gets names the
//     shelf's capture id and index.
//
// Every tick it feeds the uplink what the master knows (the Phase 4 report, "for 3b"): the
// cloud pause (the master starting or in its own download, flood silence, the panel
// unreachable), reachability (R-15), "the panel may have changed" after any write of the
// master's, the panel's settings map once its type is known, and the wall clock for DC-09.
//
// A file of a capture is posted to the cloud only when the cloud asked for that zone
// (take_capture_tag at the first header) and cloud.allow_images is on (G-C23, in the uplink).
// The count is the panel's declared count from the second header; the first file waits for it.

#include <cstddef>
#include <cstdint>

#include "vc_bearer.h"
#include "vc_capture_arena.h"
#include "vc_capture_shelf.h"
#include "vc_cloud_uplink.h"
#include "vc_decode.h"
#include "vc_decoded_model.h"
#include "vc_master.h"
#include "vc_ports.h"
#include "vc_uplink_https.h"

namespace vcore {

class Core;

// F6: the lost picture ids that go before a post of index `own` (R-09, option B): every id
// in `lost` (bit per picture id 1 to 15) whose index (id - 1) is below `own`, in index order.
// Writes at most `cap` ids to `out` and returns how many.
size_t film_fill_plan(uint16_t lost, uint16_t own, uint8_t *out, size_t cap);

// haent: what `Cloud link` and `Cloud state` say (docs/design/ha-entity-semantics.md section 3).
// The cloud marks the panel offline about 240 s after the last good keep-alive (mock-cloud.md,
// `online.timer`), so the link is on while the session is up, or while a keep-alive or a
// session worked within that time. Times compare by subtraction on the monotonic now.
inline constexpr ms_t kCloudHealthyMs = 240000;

struct CloudHealthIn {
  bool on = false;                  // the cloud role started
  bool paused = false;              // the cloud pause (CloudSide::feed)
  bool dry_run = false;             // cloud.dry_run
  bool panel_reachable = true;      // R-15
  CloudLinkState link = CloudLinkState::kOff;
  CloudClose last_close = CloudClose::kNone;
  bool dial_failed = false;         // the last dial failed, no good frame since
  bool have_session_ok = false;     // a frame of the cloud arrived, at session_ok_ms
  ms_t session_ok_ms = 0;
  bool have_poll_ok = false;        // a keep-alive succeeded, at poll_ok_ms
  ms_t poll_ok_ms = 0;
  uint32_t poll_failures_in_a_row = 0;
  ms_t now = 0;
};
struct CloudHealth {
  bool link = false;
  CloudStage stage = CloudStage::kOff;
};
CloudHealth cloud_health(const CloudHealthIn &in);

class CloudSide final : public CaptureSink, public FilmSource, public ShelfSource, public AckPacer, public CaptureNamer {
 public:
  explicit CloudSide(Core &core);
  CloudSide(const CloudSide &) = delete;
  CloudSide &operator=(const CloudSide &) = delete;

  // Hooks the arena, the pacer and the namer into the link, attaches to the Core and starts
  // the uplink. With `cloud` false only the arena side runs (Home Assistant's captures).
  Status start(const CloudUplinkConfig &config, bool cloud, ms_t now);
  // Before the uplink's tick, from Core::tick: the feeds of the file comment.
  void feed(ms_t now);
  // A second network for the cloud's traffic (cloud.lte). After start().
  void set_bearers(BearerPort *port, const BearerConfig &config, ms_t now);
  const BearerPolicy &bearer() const { return bearer_; }

  CloudUplink &uplink() { return uplink_; }
  const CloudUplink &uplink() const { return uplink_; }
  CaptureShelf &shelf() { return shelf_; }
  bool cloud_on() const { return cloud_; }
  bool paused() const { return paused_; }

  struct Stats {
    uint32_t files = 0;           // files kept by the reassembler
    uint32_t duplicates = 0;      // a resend of a file already in hand: not offered, not posted again
    uint32_t offered = 0;         // offered to Home Assistant
    uint32_t posted = 0;          // handed to the poster
    uint32_t post_refused = 0;    // the poster's queue was full, or images are off
    uint32_t paced = 0;           // acknowledgements held back
    uint32_t pace_dropped = 0;    // files dropped for the cloud when the pace ran out
    uint32_t taken_from_ha = 0;   // held files whose slot a new file took
    uint32_t no_slot = 0;         // headers that found no slot
    uint32_t cloud_captures = 0;  // captures the cloud asked for
    uint32_t captures_done = 0;   // captures whose last file was kept
    uint32_t skipped = 0;         // F6: good files read past for want of a slot, acknowledged good
    uint32_t filled = 0;          // F6: a lost picture's index posted with the next kept picture (R-09)
  };
  const Stats &stats() const { return stats_; }

  // ---- CaptureSink
  bool pick_slot(uint8_t from, ms_t now, uint8_t *out) override;
  void header(uint8_t zone, uint8_t zone_byte, uint8_t uid, uint8_t image_id, uint8_t total, ms_t now) override;
  void file_started(uint8_t slot, ms_t now) override;
  void file_ready(uint8_t slot, uint16_t size, bool audio, bool last, ms_t now) override;
  void file_dropped(uint8_t slot, ms_t now) override;
  void file_skipped(uint8_t image_id, bool audio, bool last, ms_t now) override;
  // ---- FilmSource
  ByteView film_bytes(uint8_t slot) override;
  uint8_t *film_tail(uint8_t slot) override;
  void film_done(uint8_t slot, FilmOutcome outcome) override;
  // ---- ShelfSource
  ByteView slot_bytes(uint8_t slot) const override;
  // ---- AckPacer
  bool may_ack(ms_t now) override;
  void pace_expired(ms_t now) override;
  // ---- CaptureNamer
  bool take_name(uint8_t zone, CaptureName *out) override;

 private:
  enum class SlotState : uint8_t { kFree, kFilling, kWaitCount, kCloud, kHeld };
  struct Slot {
    SlotState state = SlotState::kFree;
    uint8_t image_id = 0;
    uint16_t size = 0;
    bool audio = false;
    uint8_t posts = 0;  // F6: posts of this slot the poster still has (its own and fills)
    ms_t ready_at = 0;
  };
  struct Capture {
    bool used = false;
    uint8_t zone = 0, zone_byte = 0, uid = 0;
    bool cloud = false;
    bool ha = false;          // Home Assistant asked for it (camera, 19 Dec 2026)
    uint8_t count = 0;        // 0 until a header declares it
    uint32_t id = 0;          // the shelf's capture id
    uint16_t seen = 0;        // image ids kept, bit per id 0 to 15
    uint16_t lost = 0;        // F6: picture ids read past and not yet filled, bit per id
    ms_t last_at = 0;         // the capture's last header or file (FS-13 idle)
  };

  void feed_bearer(ms_t now);
  void post(uint8_t slot, ms_t now);
  bool post_one(uint8_t slot, uint16_t index, ms_t now);
  int fill_source(uint8_t not_slot) const;
  void release(uint8_t slot);

  Core &core_;
  CaptureArena &arena_;
  CloudUplink uplink_;
  CaptureShelf shelf_;
  BearerPort *bearers_ = nullptr;
  BearerPolicy bearer_;
  Slot slots_[kCaptureSlots];
  Capture cap_;
  // The file the reassembler is filling: the header that started it.
  uint8_t filling_image_ = 0;
  // The names of the files kept, for the namer, in order.
  void name(const CaptureName &n);
  static constexpr size_t kNames = 4;
  CaptureName names_[kNames];
  uint8_t name_zone_[kNames] = {};
  size_t name_head_ = 0, name_count_ = 0;
  bool cloud_ = false;
  bool started_ = false;
  bool paused_ = false;
  bool reachable_ = true;
  uint32_t changes_seen_ = 0;
  bool map_set_ = false;
  ms_t now_ = 0;
  Stats stats_;
};

}  // namespace vcore

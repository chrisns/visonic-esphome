#pragma once
// Mirrors the reference tree's pl31 arbiter module, on the line
// scheduler of Phase 3a.
//
// CloudRole: what the cloud may ask of the panel, and what goes back. Every request of the
// cloud passes the gates of safety-gates.md section 1 at this one admit path, in the order
// that section gives, before anything reaches the line scheduler:
//
//   G-C11 a resend of something remembered is acknowledged again, not written again
//   G-C01 to G-C04  one allowlisted frame of its class's length and checksum, which both the
//         uplink's reader and the line's own reader take as exactly one frame (R-33, option D)
//   G-C20 a download request the cache answers never reaches the panel
//   G-C05 arm and disarm need cloud.allow_arm, and the mode byte is an allowlist
//   G-C06 writes and deletes need cloud.allow_write
//   G-C07 download requests need cloud.allow_download
//   G-C25 a mute needs cloud.allow_mute: A1 mode 0B, or B0 00 3E with a listed body
//   G-C24 a read whose answer would hold a code needs cloud.allow_code_reads. Without it the
//         read is acknowledged and gets no data
//   G-C22 nothing is admitted while the role is paused
//   G-C14 dry run: nothing is written, forwarded or acknowledged
//   G-C09 at most kCloudQueueCap requests wait (the scheduler's bound); one more is dropped
//
// A request that is refused, dropped or never written is never acknowledged (G-C08). The
// acknowledgement follows the write: the panel's own ACK relayed in its canonical form, or a
// synthetic one kCloudSynthAckMs after the write, or before the first reply. Replies reach
// the cloud only through the matcher of the cloud's own slot or session (G-C13, G-C15, G-C18,
// G-N12), with the sensitive filter of G-C24 on top when code reads are off.
//
// A cloud download cycle is a session of the scheduler, granted under S3 and the login budget
// (G-N10). A second login inside the cloud's own session is dropped unacknowledged.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_cloud_gate.h"
#include "vc_cloud_link.h"
#include "vc_dl_cache.h"
#include "vc_line.h"
#include "vc_map.h"
#include "vc_panel_model.h"
#include "vc_ports.h"
#include "vc_timers.h"

namespace vcore {

inline constexpr ms_t kCloudDedupeMs = 30000;   // T-A15
inline constexpr size_t kCloudRecentCap = 32;   // T-A24
inline constexpr ms_t kCaptureExpectMs = 60000; // T-A02
// New in Phase 4.
inline constexpr size_t kCloudTxnCap = 4;        // requests in hand: the slot, the queue of 2, one session frame
inline constexpr size_t kCloudMatchCap = 6;      // matcher contexts, each kept through the late-reply grace
inline constexpr size_t kCaptureTagCap = 5;      // cloud capture requests remembered (captures.request_queue)
// fixc (review 2, M3 and M3b). New, no Python counterpart.
inline constexpr ms_t kCloudLoginDeniedHoldMs = 3600000;  // after a cloud login is denied, no cloud login for this long
inline constexpr uint8_t kCloudCycleBurst = 4;            // real cloud download cycles allowed back to back
inline constexpr ms_t kCloudCycleRefillMs = 900000;       // one more real cycle allowed per 15 minutes

// One body of B0 00 3E that is the cloud's mute (G-C25). `care` marks the bytes that are
// compared; the user code field is not compared. The list is empty until a capture of the
// cloud's real mute shows its body: a live mute was seen as a 16-byte body whose layout is
// not yet known, so no body is trusted as a mute by default.
struct CloudMuteBody {
  const uint8_t *bytes;
  const uint8_t *care;  // 1: compare this byte
  uint8_t len;
};
struct CloudMuteList {
  const CloudMuteBody *bodies = nullptr;
  size_t count = 0;
};
extern const CloudMuteList kCloudMuteBodies;  // empty

struct CloudFlags {
  bool allow_arm = false;
  bool allow_write = false;
  bool allow_download = false;
  bool allow_images = false;
  bool allow_code_reads = false;
  bool allow_mute = false;
  bool dry_run = false;
  CloudMuteList mute_bodies = kCloudMuteBodies;
  // fixc (review 2, M3): the build's download code, two bytes, a build secret. A cloud login
  // (24) is written only when it carries exactly this code. Null: no cloud 24 is written.
  const uint8_t *download_code = nullptr;
};

// Why a request was not admitted. For counts and tests; never sent anywhere.
enum class CloudDrop : uint8_t {
  kNone,
  kNotAllowed,   // G-C01 to G-C04
  kFlag,         // G-C05, G-C06, G-C07, G-C25
  kCacheMiss,    // G-C20
  kPaused,       // G-C22
  kDryRun,       // G-C14
  kQueueFull,    // G-C09
  kSecondLogin,  // G-N10
  kNoSession,    // a cycle request outside the cloud's session (matrix B, C-DL)
  kScheduler,    // the scheduler refused it
  kWrongCode,    // fixc (M3): a cloud login whose code is not the build's download code
  kLoginHeld,    // fixc (M3): a cloud login inside the hold after a denied one
  kCycleLimit,   // fixc (M3b): a real download cycle beyond the cloud's own allowance
  kCount,
};

class CloudRole final : public CloudLinkUser, public LineUser {
 public:
  struct Stats {
    uint32_t requests = 0;
    uint32_t admitted = 0;
    uint32_t drops[static_cast<size_t>(CloudDrop::kCount)] = {};
    uint32_t acks_relayed = 0;
    uint32_t acks_synth = 0;
    uint32_t acks_again = 0;        // G-C11 re-acknowledgements
    uint32_t acks_no_data = 0;      // G-C24 code reads with the flag off
    uint32_t replies_up = 0;
    uint32_t replies_withheld = 0;  // G-C24
    uint32_t replies_blocked = 0;   // G-C15
    uint32_t written = 0;
    uint32_t sessions = 0;
    uint32_t cache_answers = 0;
  };

  // `clock` is the core's notion of now. The scheduler's notes carry no time, and they can
  // come from any entry point of the core, so the role reads it there.
  CloudRole(LineScheduler &line, CloudLink &link, Log &log, const Timers &clock)
      : line_(line), link_(link), log_(log), clock_(clock) {}
  CloudRole(const CloudRole &) = delete;
  CloudRole &operator=(const CloudRole &) = delete;

  void configure(const CloudFlags &flags) { flags_ = flags; }
  // The map of the panel, for the code-read gate (G-C24). Without one every index, table and
  // address counts as code-bearing (the total gate, core-contracts.md section 13).
  void set_panel_map(const PanelMap *map) { map_ = map; }
  // The cloud pause (line-scheduler.md section 7.4): master starting or downloading, flood
  // silence, panel unreachable. Clears what is queued and holds the link down.
  void set_paused(bool paused, ms_t now);
  bool paused() const { return paused_; }
  // The panel may have changed (line-scheduler.md section 13, on_panel_changed).
  void on_panel_changed() { cache_.expire(); }

  // A capture whose first header arrives now for `zone`: was it asked for by the cloud within
  // kCaptureExpectMs? The tag is used up. The tag outlives the link (line-scheduler.md
  // section 10).
  bool take_capture_tag(uint8_t zone, ms_t now);
  // S7 origin tagging: an arm, a disarm or a capture request of the cloud
  // that reached the wire, oldest first, each handed out once. `zone` is the capture's zone
  // (0 for an arm or a disarm). The surface tells who=cloud from these.
  bool take_written_command(Command *command, uint8_t *zone);

  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  // CloudLinkUser
  void on_cloud_request(ByteView payload, uint16_t msg_id, ms_t now) override;
  void on_cloud_up(ms_t now) override;
  void on_cloud_down(CloudClose why, ms_t now) override;
  // LineUser
  void on_line(const LineNote &note) override;

  const Stats &stats() const { return stats_; }
  const DownloadCache &cache() const { return cache_; }
  bool session_held() const { return session_ticket_ != 0 && session_granted_; }
  CloudDrop last_drop() const { return last_drop_; }

 private:
  enum class TxnState : uint8_t { kFree, kAsking, kQueued, kSession, kDone };
  struct Match {
    uint8_t bytes[kPanelMaxFrame] = {};
    uint8_t len = 0;
    bool in_use = false;
    ms_t free_at = 0;
  };
  // Txn, Recent: the 8-byte fields first, so the rest packs with no hole.
  struct Txn {
    ms_t written_at = 0;
    ms_t deadline = 0;           // session frames: the reply window kept by the role
    Match *match = nullptr;      // the request's bytes, for the matcher and for the cloud's resend check
    uint16_t ticket = 0;
    uint16_t msg_id = 0;
    TxnState state = TxnState::kFree;
    CloudKind kind = CloudKind::kNone;
    bool written = false;
    bool acked = false;
    uint8_t ack_form = 0;        // 0 plain, 1 PowerLink
    bool withhold = false;       // G-C24: a mixed read, its sensitive records are not sent up
    bool replied = false;
    uint8_t frames_up = 0;
    ByteView payload() const { return match != nullptr ? ByteView(match->bytes, match->len) : ByteView(); }
  };
  struct Recent {
    uint64_t hash = 0;
    ms_t at = 0;
    bool used = false;
    uint16_t msg_id = 0;
    uint8_t len = 0;
    CloudKind kind = CloudKind::kNone;
    bool answered = false;
    uint8_t ack_form = 0;
  };
  struct Tag {
    bool used = false;
    uint8_t zone = 0;
    ms_t at = 0;
  };

  static bool cloud_matcher(const void *ctx, ByteView frame);
  static uint64_t hash_of(ByteView payload);

  bool resend_check(ByteView payload, uint16_t msg_id, ms_t now);
  bool flag_allows(const CloudVerdict &v, ByteView payload) const;
  bool mute_body_listed(ByteView payload) const;
  int code_read(ByteView payload) const;  // 0 no code, 1 some, 2 only code-bearing
  bool sensitive_record(ByteView frame) const;
  void drop(CloudDrop why);
  Txn *new_txn(ByteView payload, uint16_t msg_id, CloudKind kind, ms_t now);
  Txn *find(uint16_t ticket);
  Txn *session_txn();
  void submit(Txn &t, ms_t now);
  void submit_session_frame(Txn &t, ms_t now);
  void ack(Txn &t, ByteView form, bool relayed, ms_t now);
  void ack_synth(Txn &t, ms_t now);
  void forward(Txn &t, ByteView frame, ms_t now);
  void finish(Txn &t, ms_t now);
  void remember(uint16_t msg_id, ByteView payload, CloudKind kind, bool answered, uint8_t ack_form, ms_t now);
  void end_session(ms_t now, bool exit_written, LineRelease why);
  void clear_all(ms_t now, LineRelease why);

  LineScheduler &line_;
  CloudLink &link_;
  Log &log_;
  ms_t granted_at_ = 0;
  const Timers &clock_;
  CloudFlags flags_;
  const PanelMap *map_ = nullptr;
  bool paused_ = false;
  ms_t now_ = 0;
  Stats stats_;
  CloudDrop last_drop_ = CloudDrop::kNone;

  Txn txns_[kCloudTxnCap];
  Match matches_[kCloudMatchCap];
  Recent recent_[kCloudRecentCap];
  size_t recent_next_ = 0;
  Tag tags_[kCaptureTagCap];
  struct Written {
    Command command = Command::kDisarm;
    uint8_t zone = 0;
  };
  static constexpr size_t kWrittenCap = 4;
  Written written_[kWrittenCap];
  size_t written_head_ = 0;
  size_t written_count_ = 0;
  void note_written_(Command command, uint8_t zone);

  uint16_t session_ticket_ = 0;  // the scheduler's ticket of the cloud's session mode
  bool session_granted_ = false;
  // fixc (review 2, M3, M3b).
  bool login_open_ = false;      // the last frame written in the cloud's session was its login
  bool login_held_ = false;      // a cloud login was denied: no cloud login until held_until_
  ms_t held_until_ = 0;
  uint8_t cycle_tokens_ = kCloudCycleBurst;  // real download cycles the cloud may still start
  ms_t cycle_refill_at_ = 0;
  bool login_allowed(ByteView payload, ms_t now);
  DownloadCache cache_;
  // One cached reply waits kCachedReplyDelayMs behind its acknowledgement (T-A23).
  bool delayed_ = false;
  ms_t delayed_at_ = 0;
  uint8_t delayed_len_ = 0;
  uint8_t delayed_frame_[kPanelMaxFrame] = {};
};

}  // namespace vcore

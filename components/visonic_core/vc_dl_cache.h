#pragma once
// The cloud's download cache, redesigned (ruling R-34, option B). New design: the
// reference's cache (arb:727-759) is not ported.
//
// The cloud runs a download cycle (09 enter, 3E read, 0F exit) about every 5 minutes, and each
// real one is a login: installer programming for some seconds and an entry in the panel's log.
// The cache answers repeats of the last real cycle from RAM, so the panel sees one login where
// the cloud asked for many.
//
// What was wrong with the reference: a probe (09, 0F) cached the answer to 09 alone. The next
// cycle's 09 was then answered from the cache, its 3E found nothing cached and was dropped
// unacknowledged, and the read never reached the panel in any session (mock-cloud.md section
// 14, item 1). The redesign makes one decision per cycle, at its 09:
//
//   * A 09 is answered from the cache only when the cache holds a whole committed cycle: the
//     answer to its 09 and the answer to at least one 3E, from one real cycle that ended with
//     its 0F, within kDownloadCacheTtlMs. A probe never commits, so it never makes a 09
//     servable: the cycle after a probe is real, and its read reaches the panel.
//   * A cycle that began from the cache stays off the panel to its end, even if the cache is
//     expired in the middle of it (gate G-C20): the panel is not in download mode. A read that
//     the cache cannot answer is dropped unacknowledged, and the cache stops being servable,
//     so the next cycle is real and learns the new read.
//   * Any change of the panel expires the cache (a write by the cloud, or the master saying so).
//     The master's own start-up download does not.
//
// A local cycle ends at its 0F, or after kCloudSessionIdleMs with no download request, the
// same idle limit a real cloud session has.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_panel_frame.h"
#include "vc_time.h"

namespace vcore {

inline constexpr ms_t kDownloadCacheTtlMs = 3600000;  // T-A22
inline constexpr ms_t kCachedReplyDelayMs = 100;      // T-A23
inline constexpr size_t kDownloadCacheReads = 4;      // 3E answers kept per cycle. New: the reference's dict was unbounded

enum class CacheAnswer : uint8_t {
  kReal,     // not the cache's: the request goes to the panel
  kAck,      // acknowledge, nothing to send (the 0F of a local cycle)
  kReply,    // acknowledge, then send `reply` after kCachedReplyDelayMs
  kDrop,     // inside a local cycle and not answerable: dropped unacknowledged (G-C20)
};

class DownloadCache {
 public:
  struct Stats {
    uint32_t hits = 0;
    uint32_t misses = 0;      // reads dropped inside a local cycle
    uint32_t commits = 0;
    uint32_t expiries = 0;
  };

  // Decide a cloud download request (09, 0A, 0B, 0F, 24, 3E) before it goes anywhere.
  CacheAnswer decide(ByteView request, ms_t now, ByteView *reply);

  // A real cycle, as it happens on the panel.
  void real_login_written(ms_t now);                  // a cloud 09 went to the panel
  void real_answer(ByteView request, ByteView reply);  // 3C for the 09, 3F for a 3E
  void real_exit_written(ms_t now);                   // the cloud's 0F went to the panel
  void real_cycle_lost() { recording_ = false; }      // the session ended without its 0F

  // The panel may have changed: forget every answer. A local cycle in progress stays local.
  void expire();

  bool servable(ms_t now) const;
  bool local() const { return local_; }
  // Ends a local cycle that has gone quiet. Call from tick.
  void tick(ms_t now);
  const Stats &stats() const { return stats_; }

 private:
  struct Answer {
    bool used = false;
    uint8_t key[4] = {};  // 3E: address low, high, length low, high (fixc: the whole length)
    uint8_t len = 0;
    uint8_t frame[kPanelMaxFrame] = {};
  };
  struct Cycle {
    Answer login;
    Answer reads[kDownloadCacheReads];
    size_t read_count = 0;
    void clear();
  };
  static bool key_of(ByteView request, uint8_t key[4]);
  static void put(Answer &a, ByteView frame);

  Cycle cache_;
  bool committed_ = false;
  ms_t committed_at_ = 0;
  Cycle record_;
  bool recording_ = false;
  bool local_ = false;
  ms_t local_last_ = 0;
  Stats stats_;
};

}  // namespace vcore

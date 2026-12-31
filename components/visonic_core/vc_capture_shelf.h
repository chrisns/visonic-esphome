#pragma once
// CaptureShelf: the Home Assistant side of the capture arena (film-streaming.md section 9), as
// the CaptureFiles interface of vc_panel_model.h gives it to the capture endpoint and to the
// `capture_index` action. New design: no Python oracle.
//
// The arena itself (its slots, the reassembly, the release of a slot) is Phase 3b's. The arena
// owner tells the shelf when a file becomes READY (offered) and when its slot leaves the arena
// (released). The shelf keeps, per file: the capture id, Home Assistant's index (1, 2, 3 in
// arrival order), the zone, the origin, the type, the slot, when it was offered and whether a
// fetch sent its last byte (the fetched bit of the capture table, which decides a second
// chance, section 4 rule 4).
//
//   * A file is listed and fetchable from its offer until kCaptureFetchHoldMs later, or until
//     its slot is released, whichever is first. After that: not found (the endpoint's 404).
//   * A fetch pins the slot until the time the endpoint asks, at most kShelfPinMaxMs on. The
//     arena does not release a pinned slot (it asks held()).
//   * No picture byte is kept here: the shelf points into the arena (S10).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_panel_model.h"
#include "vc_time.h"

namespace vcore {

inline constexpr ms_t kCaptureFetchHoldMs = 30000;  // T-N08, `captures.fetch_hold`
inline constexpr ms_t kShelfPinMaxMs = 5000;         // T-H06: the endpoint's kCaptureServePinMs
// A pin whose end never came back holds the slot this much past its time, then no more. It
// covers a last chunk on the ESP32 (one send may block for 1 s) and the hand-over of the end to
// the loop thread (1 s): the endpoint's kCaptureEndSlackMs, T-H10.
inline constexpr ms_t kShelfPinSlackMs = 3000;
inline constexpr size_t kCaptureShelfCap = 8;         // files listed at once: more than the arena's slots

// What the shelf needs from the arena (Phase 3b). Named ShelfSource at the integration:
// vc_capture_arena.h has the arena itself under the name CaptureArena.
class ShelfSource {
 public:
  // The file's bytes in `slot`, as they stay until the slot is released.
  virtual ByteView slot_bytes(uint8_t slot) const = 0;

 protected:
  ~ShelfSource() = default;
};

class CaptureShelf final : public CaptureFiles {
 public:
  explicit CaptureShelf(const ShelfSource &arena) : arena_(arena) {}

  // ---- from the arena owner
  // A new capture id: 8 hex characters that do not repeat across restarts (a boot nonce in
  // the high half, a counter in the low half).
  void set_nonce(uint16_t nonce) { nonce_ = nonce; }
  uint32_t new_capture_id() { return static_cast<uint32_t>(nonce_) << 16 | ++counter_; }
  // A file is READY in `slot`. Returns Home Assistant's index for it (1 up), 0 when the shelf
  // is full. A second chance (the same capture and image offered again) keeps its index.
  uint8_t offered(uint32_t capture_id, uint8_t image_id, uint8_t zone, CaptureOrigin origin, CaptureFileType type, uint8_t slot,
                  ms_t now);
  // The slot left the arena (its bytes are zero now). Its file is no longer listed.
  void released(uint8_t slot);
  // Does Home Assistant still hold the slot: pinned by a fetch, or inside its hold time?
  bool held(uint8_t slot, ms_t now) const;
  // Is a fetch reading the slot now? A pinned slot is never taken; a held one may be, oldest
  // first, when a new file needs it (film-streaming.md section 4, rule 1).
  bool pinned(uint8_t slot, ms_t now) const;
  // Did a fetch of this file send its last byte?
  bool fetched(uint32_t capture_id, uint8_t image_id) const;
  void tick(ms_t now) { now_ = now; }

  // ---- CaptureFiles
  size_t list(CaptureFile *out, size_t cap) const override;
  bool pin(uint32_t capture_id, uint8_t index, ms_t until, CaptureFile *out) override;
  void unpin(uint32_t capture_id, uint8_t index, bool complete) override;
  bool peek(uint32_t capture_id, uint8_t index, CaptureFile *out) const override;

 private:
  struct Entry {
    // The 8-byte fields first, so the rest packs with no hole: 32 bytes, not 40.
    ms_t offered_at = 0;
    ms_t pinned_until = 0;
    bool used = false;
    bool in_arena = false;
    bool fetched = false;
    uint32_t capture_id = 0;
    uint8_t image_id = 0;
    uint8_t index = 0;
    uint8_t zone = 0;
    CaptureOrigin origin = CaptureOrigin::kPanel;
    CaptureFileType type = CaptureFileType::kImage;
    uint8_t slot = 0;
    bool pinned = false;
  };
  bool listable(const Entry &e, ms_t now) const { return e.used && e.in_arena && now - e.offered_at < kCaptureFetchHoldMs; }
  // A pin lasts until the fetch ends (unpin), or kShelfPinSlackMs past its time if that end
  // never comes back (camera, 19 Dec 2026).
  static bool pin_live(const Entry &e, ms_t now) { return e.pinned && now < e.pinned_until + kShelfPinSlackMs; }
  Entry *find(uint32_t capture_id, uint8_t index);

  const ShelfSource &arena_;
  Entry entries_[kCaptureShelfCap];
  uint16_t nonce_ = 0;
  uint16_t counter_ = 0;
  ms_t now_ = 0;
};

}  // namespace vcore

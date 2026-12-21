#pragma once
// The capture arena (film-streaming.md section 2): `captures.slots` slots of
// `captures.slot_size` bytes, static, so that the linker enforces the cap. Phase 3a kept it
// inside the decoder; Phase 3b moved it to the Core, which owns it beside the master, so
// that the film role of Phase 4 and the capture endpoint read the same bytes the image
// reassembler wrote. The reassembler writes a file into one slot from its header on.
//
// Size. The heap measured on the real board (the heap measurement of 18 Dec 2026) leaves about
// 230 KB free at rest with the platform's own worst case, so the heap is not what limits the
// arena: the static RAM gate is (tools/size_gate.py, 152,500 bytes). The default stays two
// slots of 16,384 bytes: a 6,000 byte picture and a 3,000 byte clip (MO-47) fit one slot each
// with room, and Phase 4 re-derives the count from the gate (film-streaming.md section 2).

#include <cstddef>
#include <cstdint>

#ifndef VCORE_CAPTURE_SLOTS
#define VCORE_CAPTURE_SLOTS 2
#endif
#ifndef VCORE_CAPTURE_SLOT_BYTES
#define VCORE_CAPTURE_SLOT_BYTES 16384
#endif

namespace vcore {

inline constexpr size_t kCaptureSlots = VCORE_CAPTURE_SLOTS;
inline constexpr size_t kCaptureSlotBytes = VCORE_CAPTURE_SLOT_BYTES;
static_assert(kCaptureSlots >= 1, "the reassembler needs one slot at least");

struct CaptureArena {
  uint8_t slot[kCaptureSlots][kCaptureSlotBytes] = {};

  uint8_t *data(size_t index) { return slot[index % kCaptureSlots]; }
  // Park step P6 (boot-recovery.md section 7): no picture byte stays behind.
  void clear() {
    for (auto &s : slot)
      for (uint8_t &b : s)
        b = 0;
  }
};

}  // namespace vcore

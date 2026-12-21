#pragma once
// Derived from pyvisonic 4.1.6; the cloud side mirrors the reference tree's pl31 codec.
//
// The panel's serial frame: 0D, a class byte, data, a checksum, 0A.
//
// Checksums. The sum of the bytes between 0D and the checksum is taken modulo 255:
//   standard   0xFF minus that, with 0xFF written as 0x00. What the firmware sends.
//   plus-one   one more than the standard. A panel and a genuine module send it on some
//              classes (ruling R-33), so a reader takes it.
//   minus-one  one less, which pyvisonic also takes on receive (py_checksum.py:23-66).
//   carry      the end-around-carry form of the settings side. It equals the standard one
//              except for a body whose sum is a multiple of 255 (the empty body, zeros).
// Camera image frames (class F4) carry a CRC-16 instead: f4_crc16.
//
// Also here: the uplink's length table and its reassembler, UplinkReassembler. That
// reassembler never reads the line. The cloud gate uses it as its second test of "one frame"
// (ruling R-33, option D); the line has one reader, PanelReader (vc_panel_reader.h).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_codec.h"
#include "vc_result.h"
#include "vc_time.h"

namespace vcore {

inline constexpr uint8_t kPanelStart = 0x0D;
inline constexpr uint8_t kPanelEnd = 0x0A;
// The longest frame the panel's own reader takes (pyvisonic PACKET_MAX_SIZE).
inline constexpr size_t kPanelMaxFrame = 0xF0;

uint8_t panel_checksum(ByteView body);
uint8_t panel_checksum_plus_one(ByteView body);
uint8_t panel_checksum_carry(ByteView body);

// The F4 CRC-16 (polynomial 0x1021, start 0), low byte first in out[0].
void f4_crc16(ByteView body, uint8_t out[2]);

// 0D, body, standard checksum, 0A.
Result<size_t> build_panel_frame(ByteView body, uint8_t *out, size_t cap);

// A whole frame with 0D and 0A at its ends and a checksum in the standard form, or, when
// tolerant, in the plus-one or minus-one form (the uplink's test; it wraps at 0 and 0xFF).
bool panel_frame_valid(ByteView frame, bool tolerant = true);

// The uplink's length table (codec PANEL_LENGTHS and PANEL_F4_LENGTHS).
struct UplinkLength {
  bool known = false;
  uint8_t length = 0;    // 0: the frame ends at the first 0A
  uint8_t varpos = 0;    // the byte that adds to the length, 0 for none
  uint8_t flexible = 0;  // how many bytes short of its length a frame may end
  bool check = true;     // the checksum is checked
};
// `sub` is the second byte of a class F4 frame, ignored for other classes.
UplinkLength uplink_length(uint8_t cls, uint8_t sub);

// The uplink's panel frame reassembler (codec PanelFrameReassembler). Known classes follow
// the length table, so 0D and 0A inside data are safe. An unknown class ends at the first 0A
// whose checksum is exact, unless a whole known frame starts inside it first. Anything that
// fails is given up one byte at a time.
//
// A feed takes a whole chunk before it looks for frames, as the reference does: where a
// chunk boundary falls can change the result for unknown classes, so the same chunks give
// the same frames. The buffer belongs to the caller and holds whatever is pending plus one
// chunk. A chunk that does not fit is refused with kOverflow and changes nothing.
class UplinkReassembler {
 public:
  // max_gap_ms < 0: no stale rule. max_size: the longest frame (0xF0 on the line).
  UplinkReassembler(uint8_t *buffer, size_t cap, int64_t max_gap_ms, size_t max_size)
      : buf_(buffer), cap_(cap), max_gap_ms_(max_gap_ms), max_(max_size) {}

  // Returns how many frames went to the sink, or kOverflow.
  Result<size_t> feed(ByteView chunk, ms_t now, FrameSink &sink);
  void reset() { size_ = 0; }

  size_t pending() const { return size_; }
  uint64_t dropped() const { return dropped_; }

  // Is `payload` exactly one frame to this reader, once its checksum is put in the standard
  // form? The cloud gate's second test (arbiter is_single_frame). Needs no state.
  static bool reads_as_one_frame(ByteView payload);

 private:
  enum class Try : uint8_t { kNeed, kBad, kFrame };
  struct Found {
    Try what;
    size_t size;
  };
  Found try_known(ByteView buf, bool known_only) const;
  Found try_unknown(ByteView buf) const;
  void drop(size_t count);

  uint8_t *buf_;
  size_t cap_;
  size_t size_ = 0;
  int64_t max_gap_ms_;
  size_t max_;
  ms_t last_ = 0;
  uint64_t dropped_ = 0;
};

}  // namespace vcore

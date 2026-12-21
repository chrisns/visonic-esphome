#pragma once
// Derived from pyvisonic 4.1.6: the receive table (py_types_receiving.py:49-88) and the
// byte reader (py_visonic_protocol_base.py:513-738).
//
// THE frame reader of the panel line (ruling R-33, and
// docs/design/line-scheduler.md section 2). It is pyvisonic's reader, byte for byte:
//
//   * a class from the receive table is read to its length, or to the length its length byte
//     gives; a 3F frame may end up to five bytes early where a valid frame ends there;
//   * a class the table does not know is read to an 0A where the checksum holds;
//   * the checksum is taken in the standard, plus-one and minus-one forms on every class;
//     F4 image frames are not checked, except F4 15, which carries a CRC-16;
//   * a partial frame is thrown away when no byte came for kPartialFrameMs (T-A18);
//   * nothing longer than 0xF0 bytes is a frame;
//   * once the length of a known class is reached, the reader does not look for a new 0D
//     inside it.
//
// Two additions, both from the ruling:
//   * F4 07 and F4 10, the master's image acknowledgements, are fixed 13 byte frames with a
//     CRC-16. The panel never sends them; a reader of the master's bytes needs them.
//   * an F4 sub-type the table does not know is read to its first 0A and dropped. pyvisonic
//     raises there and loses the rest of the chunk.
//
// What the reader reports, for the line scheduler to act on (it owns the acknowledgement
// form and the count of checksum faults):
//   kFrame         a valid frame of a known class. ack_owed is the receive table's flag.
//   kUnknownFrame  a valid frame of a class the table does not know. Acknowledged unread,
//                  always in the plain form (pyvisonic sends it with no packet to choose by).
//   kDamaged       a known class that arrived whole and failed its checksum. Never decoded.
//                  Acknowledged when the table says so, as pyvisonic does and as runs live.
//                  counts_as_fault is false for F1 and F4.
//   kOverlong      bytes past 0xF0 that ended at an 0A and fail the checksum. A fault, no ack.
// Bytes that frame as nothing are counted in dropped() and reported to nobody.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_time.h"

namespace vcore {

// T-A18, T-P01, T-B03: a partial frame older than this is thrown away.
inline constexpr ms_t kPartialFrameMs = 2000;
// The reader holds at most 0xF2 bytes: it takes a byte while it holds 0xF0 or fewer, and an
// 0A that ends a frame of a class with no known length one byte later than that.
inline constexpr size_t kPanelReaderBytes = 0xF2;

enum class PanelRead : uint8_t { kFrame, kUnknownFrame, kDamaged, kOverlong };

struct PanelReadEvent {
  PanelRead what;
  ByteView frame;        // valid only during the call
  bool ack_owed;         // an acknowledgement must be written for it
  bool ack_plain;        // only the plain form 0D 02 FD 0A may answer it
  bool counts_as_fault;  // a checksum fault for the five-in-600-s rule
};

class PanelReadSink {
 public:
  virtual void on_read(const PanelReadEvent &event) = 0;

 protected:
  ~PanelReadSink() = default;
};

class PanelReader {
 public:
  // The bytes received at `now`. Every event is delivered before this returns.
  void feed(ByteView bytes, ms_t now, PanelReadSink &sink);
  // Forget a partial frame (the line went down, the baud changed).
  void reset();

  size_t pending() const { return buf_.size(); }
  uint64_t dropped() const { return dropped_; }

  // The receive table's own answers, for the classes it knows. An unknown class is
  // acknowledged as well, unread. Two values never start a frame at all: 00 and FD.
  static bool known_class(uint8_t cls);
  static bool wants_ack(uint8_t cls);

 private:
  enum class Check : uint8_t { kNormal, kIgnore, kImage, kNever };
  struct Spec {
    uint8_t length;
    bool ack;
    bool variable;
    uint8_t varpos;
    uint8_t flexible;
    Check check;
    bool unknown;  // the dummy entry of a class the table does not know
  };
  static Spec dummy();
  static bool table(uint8_t cls, Spec *out);
  static Spec f4_entry(uint8_t sub);
  static bool valid(Check check, ByteView frame);

  void byte(uint8_t data, PanelReadSink &sink);
  void restart();
  void deliver(PanelRead what, bool ack, bool plain, bool fault, PanelReadSink &sink);

  ByteBuf<kPanelReaderBytes> buf_;
  Spec spec_ = dummy();
  bool f4_pending_ = false;  // class F4 seen, its sub-type not yet
  size_t incoming_ = 0;      // the length expected, 0 while it is not known
  size_t flexible_ = 0;
  ms_t last_ = 0;
  uint64_t dropped_ = 0;
};

}  // namespace vcore

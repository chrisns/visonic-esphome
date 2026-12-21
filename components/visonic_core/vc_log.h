#pragma once
// The Log interface. It has no function that takes bytes: the only way a frame can reach
// a log is as a RedactedFrame, and only the Redactor can make one.
// Contract: docs/design/core-contracts.md, "Logging".

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"

namespace vcore {

enum class LogLevel : uint8_t { kError, kWarn, kInfo, kDebug };

// A frame that is safe to print: its true length, and whichever of its bytes the redaction
// rules let through. It cannot be built from raw bytes by anything but the Redactor, and the
// only text that can be made of it is what render() writes.
class RedactedFrame {
 public:
  // The most bytes one RedactedFrame shows. A frame that is longer and would be shown whole
  // is shown as a summary instead: the rules fail closed.
  static constexpr size_t kMaxShown = 300;
  // The longest text render() can write: three characters a byte and a short tail.
  static constexpr size_t kMaxText = kMaxShown * 3 + 32;

  size_t frame_size() const { return frame_size_; }
  // The bytes kept, in order. A byte the rules hide is kept as 0 and marked in hidden().
  ByteView shown() const { return ByteView(shown_, shown_count_); }
  bool hidden(size_t index) const { return index < shown_count_ && (mask_[index / 8] & (1u << (index % 8))) != 0; }

  // The text a log may show, with a closing NUL. Returns its length (without the NUL), cut
  // to cap - 1. The forms, one per rule of the Redactor:
  //   length only   "<N bytes>"
  //   masked        spaced hex, ** for each hidden byte
  //   summary       spaced hex when every byte is shown, else the first bytes and
  //                 "<N bytes redacted>"
  //   hidden        "<redacted>"
  size_t render(char *out, size_t cap) const;

 private:
  friend class Redactor;
  enum class Style : uint8_t { kLengthOnly, kMasked, kSummary, kHidden };
  RedactedFrame() = default;

  uint16_t frame_size_ = 0;
  uint16_t shown_count_ = 0;
  uint16_t summary_count_ = 0;  // the count in "<N bytes redacted>"
  bool suffix_ = false;         // the summary ends with that count
  Style style_ = Style::kLengthOnly;
  uint8_t shown_[kMaxShown] = {};
  uint8_t mask_[(kMaxShown + 7) / 8] = {};
};

// A range of panel memory addresses, both ends included, in either order.
struct AddrRange {
  uint32_t first;
  uint32_t second;
};

// The one place that turns frames into something printable. Every rule is a function here
// and nowhere else (docs/design/safety-gates.md, G-C19 and G-N13).
class Redactor {
 public:
  // Only the length.
  static RedactedFrame length_only(size_t frame_size);

  // A payload between the cloud and the panel (the uplink's redact_panel). Shown in clear
  // only for the classes known to carry no code: 02, 06, A2, B0 01, AD 0A and AD 0B. Anything
  // else shows its first two bytes and a count.
  static RedactedFrame cloud_payload(ByteView payload);

  // A frame as the settings side logs it (frames.redact):
  //   * B0 writes and deletes (f1 00, 04): the download code is hidden;
  //   * 3B, 3D and 3F: the data is hidden when its address range touches one of `ranges`,
  //     or always when the ranges are not known (`ranges_known` false);
  //   * a login with a payload (24, or 09 with bytes it should not have): all of it;
  //   * B0 35 and B0 42 that are not writes: the setting values;
  //   * anything that is not a well formed frame: everything after the type.
  // Whenever a byte is hidden the checksum is hidden too: it would give away their sum.
  static RedactedFrame settings_frame(ByteView frame, const AddrRange *ranges, size_t range_count, bool ranges_known);

  // A frame of the panel line, as the firmware logs it. The settings rule with the ranges
  // unknown, and in addition every byte after the type of the classes that carry the user
  // code or the download code in a place that rule does not know: A0, A1 (arm, mute), AA
  // (bypass), AB (enrol) and E1 (gate G-N13).
  static RedactedFrame panel_frame(ByteView frame);

  // A whole cloud frame for a log (the session's _raw_for_log): the frame with the panel id
  // after '#' masked, but only when its payload is shown in clear by cloud_payload; else
  // nothing at all. `panel_id` may be null.
  static RedactedFrame cloud_frame(ByteView payload, ByteView raw, const char *panel_id);

 private:
  static RedactedFrame masked(ByteView frame, const bool *hide);
};

class Log {
 public:
  // A fixed message. Never a string built from frame bytes.
  virtual void text(LogLevel level, const char *message) = 0;
  // A labelled number: a count, a state, a duration.
  virtual void number(LogLevel level, const char *what, int64_t value) = 0;
  virtual void frame(LogLevel level, const char *what, const RedactedFrame &frame) = 0;

  // Anything else offered as a frame (a ByteView, a ByteBuf, a pointer) does not compile.
  template<typename T> void frame(LogLevel level, const char *what, const T &not_redacted) = delete;

 protected:
  ~Log() = default;
};

// The panel id as INFO and higher logs may show it: "****" and its last two characters.
// Writes a closing NUL; returns the length.
size_t mask_panel_id(const char *panel_id, char *out, size_t cap);

// `raw` with every "#<id>[" of the panel id (as given, upper and lower case) replaced by the
// masked form. Returns the length written, or 0 when it does not fit.
size_t mask_panel_id_in(ByteView raw, const char *panel_id, uint8_t *out, size_t cap);

}  // namespace vcore

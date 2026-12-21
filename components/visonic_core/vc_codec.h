#pragma once
// Small helpers that every codec of the core shares: a bounded writer into a caller's buffer,
// a sink that frame readers hand their frames to, hex and decimal text, and byte search.
//
// Codecs never own large buffers. A builder writes into the buffer its caller gives it and
// returns the length, or kOverflow when the result does not fit. Nothing here allocates.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "vc_bytes.h"
#include "vc_result.h"

namespace vcore {

// Writes into a buffer that someone else owns. Once a write did not fit, every later write
// is refused too, so a caller checks once at the end.
class ByteWriter {
 public:
  ByteWriter(uint8_t *out, size_t cap) : out_(out), cap_(cap) {}

  void put(uint8_t byte) {
    if (failed_ || size_ >= cap_) {
      failed_ = true;
      return;
    }
    out_[size_++] = byte;
  }
  void put(ByteView bytes) {
    if (failed_ || bytes.size > cap_ - size_) {
      failed_ = true;
      return;
    }
    if (bytes.size > 0)
      std::memcpy(out_ + size_, bytes.data, bytes.size);
    size_ += bytes.size;
  }
  void text(const char *chars) { put(ByteView(reinterpret_cast<const uint8_t *>(chars), std::strlen(chars))); }
  void text(const char *chars, size_t count) { put(ByteView(reinterpret_cast<const uint8_t *>(chars), count)); }
  // Decimal digits of a value, with at least `width` digits (zeros in front).
  void decimal(uint64_t value, unsigned width = 1);
  void negative_decimal(int64_t value);
  // Two hex digits per byte, upper or lower case, no separator.
  void hex(ByteView bytes, bool upper);
  void hex16(uint16_t value, bool upper);

  bool failed() const { return failed_; }
  size_t size() const { return size_; }
  const uint8_t *data() const { return out_; }
  ByteView view() const { return ByteView(out_, size_); }
  // The length written, or kOverflow.
  Result<size_t> result() const {
    if (failed_)
      return Status::kOverflow;
    return size_;
  }

 private:
  uint8_t *out_;
  size_t cap_;
  size_t size_ = 0;
  bool failed_ = false;
};

// Where a frame reader puts each frame it finds. The view is valid only during the call.
class FrameSink {
 public:
  virtual void on_frame(ByteView frame) = 0;

 protected:
  ~FrameSink() = default;
};

// The value of one hex digit (either case), or -1.
constexpr int hex_value(uint8_t c) {
  return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}
constexpr bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

// The first index at or after `from` and before `to` where `byte` is, or -1.
inline long find_byte(ByteView bytes, uint8_t byte, size_t from, size_t to) {
  if (to > bytes.size)
    to = bytes.size;
  for (size_t i = from; i < to; i++) {
    if (bytes.data[i] == byte)
      return static_cast<long>(i);
  }
  return -1;
}
inline long find_byte(ByteView bytes, uint8_t byte, size_t from = 0) { return find_byte(bytes, byte, from, bytes.size); }

// The first index at or after `from` where `needle` starts, or -1.
long find_bytes(ByteView haystack, ByteView needle, size_t from = 0);

inline ByteView text_view(const char *chars) {
  return ByteView(reinterpret_cast<const uint8_t *>(chars), std::strlen(chars));
}

}  // namespace vcore

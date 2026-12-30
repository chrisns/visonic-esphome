#pragma once
// TLV8, the format of HomeKit's pairing and camera messages. A value over 255 bytes is cut
// into items of the same type that follow each other. Portable, no heap.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vhome {

class TlvWriter {
 public:
  TlvWriter(uint8_t *out, size_t cap) : out_(out), cap_(cap) {}
  void bytes(uint8_t type, const uint8_t *data, size_t length) {
    do {
      const size_t part = length > 255 ? 255 : length;
      if (length_ + 2 + part > cap_) {
        overflow_ = true;
        return;
      }
      out_[length_++] = type;
      out_[length_++] = static_cast<uint8_t>(part);
      if (part != 0)
        std::memcpy(out_ + length_, data, part);
      length_ += part;
      data += part;
      length -= part;
    } while (length > 0);
  }
  void text(uint8_t type, const char *value) { bytes(type, reinterpret_cast<const uint8_t *>(value), std::strlen(value)); }
  void u8(uint8_t type, uint8_t value) { bytes(type, &value, 1); }
  void u16(uint8_t type, uint16_t value) {
    const uint8_t b[2] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    bytes(type, b, 2);
  }
  void u32(uint8_t type, uint32_t value) {
    const uint8_t b[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16),
                          static_cast<uint8_t>(value >> 24)};
    bytes(type, b, 4);
  }
  void tlv(uint8_t type, const TlvWriter &inner) {
    overflow_ = overflow_ || inner.overflow_;
    bytes(type, inner.out_, inner.length_);
  }
  void separator(uint8_t type = 0xFF) { bytes(type, out_, 0); }
  size_t size() const { return length_; }
  const uint8_t *data() const { return out_; }
  bool ok() const { return !overflow_; }

 private:
  uint8_t *out_;
  size_t cap_;
  size_t length_ = 0;
  bool overflow_ = false;
};

class TlvReader {
 public:
  TlvReader(const uint8_t *data, size_t length) : data_(data), length_(length) {}

  // The whole message is well formed.
  bool valid() const {
    size_t at = 0;
    while (at < length_) {
      if (at + 2 > length_ || at + 2 + data_[at + 1] > length_)
        return false;
      at += 2U + data_[at + 1];
    }
    return true;
  }
  // The first value of `type`, joined. -1: not there, or longer than `cap`.
  int get(uint8_t type, uint8_t *out, size_t cap) const {
    size_t at = 0, n = 0;
    bool in = false;
    while (at + 2 <= length_) {
      const size_t part = data_[at + 1];
      if (at + 2 + part > length_)
        return -1;
      if (data_[at] == type) {
        if (n + part > cap)
          return -1;
        if (part != 0)
          std::memcpy(out + n, data_ + at + 2, part);
        n += part;
        in = true;
        if (part < 255)
          break;
      } else if (in) {
        break;
      }
      at += 2 + part;
    }
    return in ? static_cast<int>(n) : -1;
  }
  // -1: not there, or not one byte.
  int u8(uint8_t type) const {
    uint8_t v = 0;
    return get(type, &v, 1) == 1 ? v : -1;
  }
  bool uint(uint8_t type, uint32_t *out) const {
    uint8_t b[4] = {};
    const int n = get(type, b, sizeof(b));
    if (n < 1)
      return false;
    *out = static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 |
           static_cast<uint32_t>(b[3]) << 24;
    return true;
  }
  bool exact(uint8_t type, uint8_t *out, size_t length) const {
    return get(type, out, length) == static_cast<int>(length);
  }

 private:
  const uint8_t *data_;
  size_t length_;
};

// Base64 (RFC 4648), as characteristics carry TLV values. encode: the length, or 0 when it
// does not fit; the text is zero ended. decode: the bytes, or -1.
size_t base64_encode(const uint8_t *data, size_t length, char *out, size_t cap);
int base64_decode(const char *text, uint8_t *out, size_t cap);

}  // namespace vhome

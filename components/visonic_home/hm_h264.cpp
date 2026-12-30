#include "hm_h264.h"

#include <cstring>

namespace vhome {

namespace {

// Bits into a NAL unit, with the 03 that keeps 00 00 0x out of it.
class Bits {
 public:
  explicit Bits(uint8_t *out) : out_(out) {}
  Bits(uint8_t *out, uint8_t header) : out_(out) { out_[length_++] = header; }
  void u(uint32_t value, unsigned count) {
    while (count-- > 0) {
      held_ = static_cast<uint8_t>(static_cast<uint32_t>(held_) << 1 | (value >> count & 1));
      if (++bits_ == 8) {
        this->byte(held_);
        bits_ = 0;
        held_ = 0;
      }
    }
  }
  void ue(uint32_t value) {
    unsigned length = 0;
    while ((value + 1) >> (length + 1) != 0)
      length++;
    this->u(0, length);
    this->u(value + 1, length + 1);
  }
  void align() {
    while (bits_ != 0)
      this->u(0, 1);
  }
  // Whole bytes, at a byte's edge.
  void byte(uint8_t value) {
    if (zeros_ == 2 && value <= 3) {
      out_[length_++] = 3;
      zeros_ = 0;
    }
    out_[length_++] = value;
    zeros_ = value == 0 ? zeros_ + 1 : 0;
  }
  // Samples, none of which is 0: nothing in them needs the 03.
  void samples(const uint8_t *from, size_t count) {
    std::memcpy(out_ + length_, from, count);
    length_ += count;
    zeros_ = 0;
  }
  size_t length() const { return length_; }
  size_t end() {
    this->u(1, 1);
    this->align();
    return length_;
  }

 private:
  uint8_t *out_;
  size_t length_ = 0;
  unsigned bits_ = 0, zeros_ = 0;
  uint8_t held_ = 0;
};

}  // namespace

size_t h264_sps(uint8_t *out) {
  Bits b(out, 0x67);
  b.u(66, 8);    // baseline
  b.u(0xC0, 8);  // and within main
  b.u(31, 8);    // level 3.1
  b.ue(0);       // its number
  b.ue(0);       // frame numbers of 4 bits
  b.ue(2);       // shown in the order they are sent
  b.ue(1);       // one frame to refer to
  b.u(0, 1);
  b.ue(kVideoWidth / 16 - 1);
  b.ue(kVideoRows - 1);
  b.u(1, 1);  // whole frames
  b.u(1, 1);
  b.u(0, 1);  // no cropping
  b.u(0, 1);  // no more to say
  return b.end();
}

size_t h264_pps(uint8_t *out) {
  Bits b(out, 0x68);
  b.ue(0);
  b.ue(0);
  b.u(0, 1);  // CAVLC
  b.u(0, 1);
  b.ue(0);  // one slice group
  b.ue(0);
  b.ue(0);
  b.u(0, 1);
  b.u(0, 2);
  b.ue(0);  // the three quantiser offsets
  b.ue(0);
  b.ue(0);
  b.u(1, 1);  // a slice says whether it is smoothed
  b.u(0, 1);
  b.u(0, 1);
  return b.end();
}

size_t h264_row(uint8_t *out, const uint8_t *i420, unsigned row, unsigned id) {
  constexpr unsigned W = kVideoWidth, COLUMNS = kVideoWidth / 16;
  const uint8_t *y = i420 + row * 16 * W;
  const uint8_t *u = i420 + W * kVideoHeight + row * 8 * W / 2;
  const uint8_t *v = u + W * kVideoHeight / 4;
  Bits b(out);
  // Every part ends at a byte's edge and in a sample, so the next one can start afresh.
  if (row == 0) {
    b.byte(0x65);
    b.ue(0);
    b.ue(7);    // all of it is I
    b.ue(0);
    b.u(0, 4);  // frame number
    b.ue(id & 1);
    b.u(0, 2);
    b.ue(0);
    b.ue(1);  // not smoothed
  }
  for (unsigned column = 0; column < COLUMNS; column++) {
    b.ue(25);  // I_PCM
    b.align();
    for (unsigned line = 0; line < 16; line++)
      b.samples(y + line * W + column * 16, 16);
    for (unsigned line = 0; line < 8; line++)
      b.samples(u + line * W / 2 + column * 8, 8);
    for (unsigned line = 0; line < 8; line++)
      b.samples(v + line * W / 2 + column * 8, 8);
  }
  return row + 1 == kVideoRows ? b.end() : b.length();
}

size_t h264_same(uint8_t *out, unsigned number) {
  Bits b(out, 0x41);
  b.ue(0);
  b.ue(5);  // all of it is P
  b.ue(0);
  b.u(number & 15, 4);
  b.u(0, 3);
  b.ue(0);
  b.ue(1);
  // The first row in full (none skipped, one motion of 0,0, nothing added), or the unit is
  // shorter than the 12 bytes that Apple's reader wants to see.
  constexpr unsigned COLUMNS = kVideoWidth / 16;
  for (unsigned column = 0; column < COLUMNS; column++) {
    b.ue(0);
    b.ue(0);
    b.ue(0);
    b.ue(0);
    b.ue(0);
  }
  b.ue(COLUMNS * (kVideoRows - 1));  // this many blocks are as they were
  return b.end();
}

}  // namespace vhome

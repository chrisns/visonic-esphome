#pragma once
// The picture of a video frame (hm_h264.h: Y, U and V of 320 by 240): from the RGB blocks of a
// JPEG decoder, with a line of text on it.

#include <cstddef>
#include <cstdint>

namespace vhome {

class Canvas {
 public:
  explicit Canvas(uint8_t *i420) : out_(i420) {}
  // Dark grey, and how a picture of `width` by `height` fits: made smaller by 2, 4 or 8 (that
  // is `shift()`, for the decoder), or bigger by a whole number, in the middle. False: too big.
  bool begin(unsigned width, unsigned height);
  unsigned shift() const { return shift_; }
  // A block as the decoder made it: inclusive edges, 3 bytes a pixel.
  void block(unsigned left, unsigned top, unsigned right, unsigned bottom, const uint8_t *rgb);
  // Digits, A C D E G H I M N O R S T U W Y, - : and spaces, white on black, bottom left. 26
  // letters fit.
  void caption(const char *text);

 private:
  void put_(unsigned x, unsigned y, uint8_t luma, uint8_t cb, uint8_t cr);
  uint8_t *out_;
  unsigned shift_ = 0, times_ = 1, x_ = 0, y_ = 0;
};

// "2026-12-31 11:03:50 UTC". `cap` of 24 is enough.
void stamp_text(int64_t unix_s, char *out, size_t cap);
// For a board that does not know the time: "NOW", "5 MIN AGO", "3 HOURS AGO", "2 DAYS AGO". `cap` of 16 is enough.
void age_text(uint64_t age_ms, char *out, size_t cap);

}  // namespace vhome

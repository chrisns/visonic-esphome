#pragma once
// A still picture as H.264, without compressing it: every block is sent as its samples (I_PCM),
// and the frames after it say "as before". That is a complete, exact and legal stream that
// every decoder takes, from a few lines of code and no table. A picture is 320 by 240, which
// is what a camera of this panel sends, so one costs 116 KB. Written from ITU-T H.264.

#include <cstddef>
#include <cstdint>

namespace vhome {

inline constexpr unsigned kVideoWidth = 320, kVideoHeight = 240;
inline constexpr unsigned kVideoRows = kVideoHeight / 16;
inline constexpr size_t kVideoBytes = kVideoWidth * kVideoHeight * 3 / 2;  // Y, then U, then V
inline constexpr size_t kNalBytes = 40 + kVideoWidth / 16 * 386;           // the longest: one part of a picture

// Each writes one NAL unit without a start code and returns its length. A picture is one unit
// in kVideoRows parts, to be sent one after the other: a phone takes only a few slices a picture.
size_t h264_sps(uint8_t *out);
size_t h264_pps(uint8_t *out);
// Part `row` of a picture that depends on nothing. `id` changes from one such picture to the next.
size_t h264_row(uint8_t *out, const uint8_t *i420, unsigned row, unsigned id);
// The whole frame is as the one before. `number` counts the frames since the last whole picture.
size_t h264_same(uint8_t *out, unsigned number);

}  // namespace vhome

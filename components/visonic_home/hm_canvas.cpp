#include "hm_canvas.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "hm_h264.h"

namespace vhome {

static constexpr unsigned W = kVideoWidth, H = kVideoHeight;

struct Glyph {
  char letter;
  uint8_t rows[7];
};
static constexpr Glyph GLYPHS[] = {
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}},
    {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
};

bool Canvas::begin(unsigned width, unsigned height) {
  std::memset(out_, 40, W * H);
  std::memset(out_ + W * H, 128, W * H / 2);
  if (width == 0 || height == 0)
    return false;
  shift_ = 0;
  while (shift_ < 4 && (width >> shift_ > W || height >> shift_ > H))
    shift_++;
  if (shift_ > 3)
    return false;
  width >>= shift_;
  height >>= shift_;
  if (width == 0 || height == 0)
    return false;
  times_ = W / width < H / height ? W / width : H / height;
  x_ = (W - width * times_) / 2;
  y_ = (H - height * times_) / 2;
  return true;
}

void Canvas::put_(unsigned x, unsigned y, uint8_t luma, uint8_t cb, uint8_t cr) {
  if (x >= W || y >= H)
    return;
  out_[y * W + x] = luma;
  if ((x & 1) == 0 && (y & 1) == 0) {
    const size_t at = W * H + y / 2 * (W / 2) + x / 2;
    out_[at] = cb;
    out_[at + W * H / 4] = cr;
  }
}

void Canvas::block(unsigned left, unsigned top, unsigned right, unsigned bottom, const uint8_t *rgb) {
  for (unsigned y = top; y <= bottom; y++) {
    for (unsigned x = left; x <= right; x++, rgb += 3) {
      const int r = rgb[0], g = rgb[1], b = rgb[2];
      const auto luma = static_cast<uint8_t>(16 + ((66 * r + 129 * g + 25 * b + 128) >> 8));
      const auto cb = static_cast<uint8_t>(128 + ((-38 * r - 74 * g + 112 * b + 128) >> 8));
      const auto cr = static_cast<uint8_t>(128 + ((112 * r - 94 * g - 18 * b + 128) >> 8));
      for (unsigned dy = 0; dy < times_; dy++) {
        for (unsigned dx = 0; dx < times_; dx++)
          this->put_(x_ + x * times_ + dx, y_ + y * times_ + dy, luma, cb, cr);
      }
    }
  }
}

void Canvas::caption(const char *text) {
  constexpr unsigned SCALE = 2;
  const auto width = static_cast<unsigned>(std::strlen(text)) * 6 * SCALE + 6;
  constexpr unsigned TALL = 7 * SCALE + 8;
  for (unsigned y = H - TALL; y < H; y++) {
    for (unsigned x = 0; x < width; x++)
      this->put_(x, y, 16, 128, 128);
  }
  unsigned at = 4;
  for (; *text != '\0'; text++, at += 6 * SCALE) {
    for (const Glyph &glyph : GLYPHS) {
      if (glyph.letter != *text)
        continue;
      for (unsigned y = 0; y < 7 * SCALE; y++) {
        for (unsigned x = 0; x < 5 * SCALE; x++) {
          if ((glyph.rows[y / SCALE] >> (4 - x / SCALE) & 1) != 0)
            this->put_(at + x, H - TALL + 4 + y, 235, 128, 128);
        }
      }
    }
  }
}

void stamp_text(int64_t unix_s, char *out, size_t cap) {
  const auto at = static_cast<time_t>(unix_s);
  struct tm utc {};
  if (cap == 0)
    return;
  if (::gmtime_r(&at, &utc) == nullptr || std::strftime(out, cap, "%Y-%m-%d %H:%M:%S UTC", &utc) == 0)
    out[0] = '\0';
}

void age_text(uint64_t age_ms, char *out, size_t cap) {
  const auto minutes = static_cast<unsigned>(age_ms / 60000 > 99 * 1440 ? 99 * 1440 : age_ms / 60000);
  if (minutes == 0) {
    std::snprintf(out, cap, "NOW");
  } else if (minutes < 60) {
    std::snprintf(out, cap, "%u MIN AGO", minutes);
  } else if (minutes < 2880) {
    std::snprintf(out, cap, minutes < 120 ? "%u HOUR AGO" : "%u HOURS AGO", minutes / 60);
  } else {
    std::snprintf(out, cap, "%u DAYS AGO", minutes / 1440);
  }
}

}  // namespace vhome

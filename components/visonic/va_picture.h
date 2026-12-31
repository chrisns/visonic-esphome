#pragma once
// A JPEG of the panel onto a video frame, with the decoder that is in the chip's ROM: no flash,
// and nothing to keep up to date. The host platform has none, and shows the empty frame.

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_HOME

#include <cstddef>
#include <cstdint>

namespace esphome::visonic {

// `i420` holds vhome::kVideoBytes. False: it is not a picture this decoder reads.
bool draw_jpeg(const uint8_t *jpeg, size_t length, const char *caption, uint8_t *i420);

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HOME

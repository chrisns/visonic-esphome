#pragma once
// How a fuzz input becomes a stream of chunks for the frame readers. The same rule is
// written in tests/fuzz/differential.py, so a corpus file means the same thing to both.
//
//   control byte FF           a reset of the reader
//   any other control byte c  wait (c >> 6) seconds, then feed the next (c & 0x3F) + 1 bytes
//                             (fewer at the end of the input)

#include <cstddef>
#include <cstdint>

namespace vfuzz {

struct Chunk {
  bool reset;
  uint64_t wait_ms;
  const uint8_t *data;
  size_t size;
};

class ChunkWalk {
 public:
  ChunkWalk(const uint8_t *data, size_t size) : data_(data), size_(size) {}
  bool next(Chunk *out) {
    if (pos_ >= size_)
      return false;
    const uint8_t c = data_[pos_++];
    if (c == 0xFF) {
      *out = Chunk{true, 0, nullptr, 0};
      return true;
    }
    size_t n = (c & 0x3Fu) + 1u;
    if (n > size_ - pos_)
      n = size_ - pos_;
    *out = Chunk{false, static_cast<uint64_t>(c >> 6) * 1000u, data_ + pos_, n};
    pos_ += n;
    return true;
  }

 private:
  const uint8_t *data_;
  size_t size_;
  size_t pos_ = 0;
};

// The cloud reader's limit in the fuzz runs and the differential (the reference's default is
// 64 KiB; the firmware's buffer is far smaller, and the rule must hold at any limit).
inline constexpr size_t kCloudMax = 4096;
// The fixed AES key of the unseal target: the fixture key of the vectors.
inline constexpr uint8_t kFixtureKey[16] = {0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8};

}  // namespace vfuzz

#pragma once
// SHA-256 (FIPS 180-4), streaming, no heap. Used to name a captured file by its content: a
// zone's `img_sha` is the first 8 bytes of the hash (docs/design/panel-state-interface.md).
// It is not used for anything secret.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"

namespace vcore {

class Sha256 {
 public:
  Sha256() { reset(); }
  void reset();
  void update(ByteView bytes);
  void finish(uint8_t out[32]);

 private:
  void block(const uint8_t *p);
  uint32_t h_[8];
  uint8_t buf_[64];
  size_t used_ = 0;
  uint64_t total_ = 0;
};

}  // namespace vcore

#pragma once
// Mirrors the reference tree's pl31 film module.
//
// Rebuilds one camera file from the panel's F4 frames:
//   F4 03 header  [4] sequence, [7] zone (BCD), [8] capture uid, [9] image id (0 is the
//                 sound clip), [13] last file of the capture, [14..15] size (low byte first),
//                 [16] files in the capture (FF while not known), [17..18] CRC-16 of the file
//   F4 05 data    [4] sequence (the header's plus 0x10 per chunk), [5] length, data from [6]
// A chunk out of sequence, or one that would run past the size, drops the file: the panel
// sends a file again from a new header, never single chunks. A finished file whose CRC is
// not the header's is dropped too. The frames' own checksums are not used.
//
// The file is written straight into the caller's buffer, which the firmware takes from the
// capture arena (film-streaming.md). Triage FI-03: the master's one reassembler.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"

namespace vcore {

struct FilmFile {
  uint8_t zone_bcd;
  uint8_t uid;
  uint8_t image_id;
  bool last;
  uint8_t total;
  bool audio;      // image id 0, or data that starts "RIFF"
  ByteView data;   // in the assembler's buffer, valid until the next feed
};

enum class FilmStep : uint8_t {
  kNothing,   // not an F4 frame the assembler uses, or a chunk of a file in progress
  kStarted,   // a header began a file
  kDone,      // a file is complete and its CRC holds
  kDropped,   // a chunk out of order or too long ended the file in progress
  kBadCrc,    // a complete file failed its CRC (the firmware asks for it again: R-31)
  kTooLarge,  // the header names a size larger than the buffer
};

class F4Assembler {
 public:
  F4Assembler(uint8_t *buffer, size_t cap) : buf_(buffer), cap_(cap) {}

  FilmStep feed(ByteView frame, FilmFile *done);
  void reset() { active_ = false; }
  bool active() const { return active_; }

 private:
  uint8_t *buf_;
  size_t cap_;
  bool active_ = false;
  uint8_t zone_ = 0, uid_ = 0, id_ = 0, total_ = 0, next_ = 0;
  bool last_ = false;
  uint16_t size_ = 0;
  uint8_t crc_[2] = {0, 0};
  size_t have_ = 0;
};

}  // namespace vcore

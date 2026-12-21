// Mirrors the reference tree's pl31 film module.
#include "vc_film.h"

#include <cstring>

#include "vc_panel_frame.h"

namespace vcore {

FilmStep F4Assembler::feed(ByteView frame, FilmFile *done) {
  if (frame.size < 6 || frame[1] != 0xF4)
    return FilmStep::kNothing;
  const uint8_t sub = frame[2];
  if (sub == 0x03) {
    if (frame.size < 19)
      return FilmStep::kNothing;
    zone_ = frame[7];
    uid_ = frame[8];
    id_ = frame[9];
    last_ = frame[13] == 1;
    size_ = static_cast<uint16_t>(frame[14] | frame[15] << 8);
    total_ = frame[16];
    crc_[0] = frame[17];
    crc_[1] = frame[18];
    next_ = static_cast<uint8_t>(frame[4] + 0x10);
    have_ = 0;
    if (size_ > cap_) {
      active_ = false;
      return FilmStep::kTooLarge;
    }
    active_ = true;
    return FilmStep::kStarted;
  }
  if (sub != 0x05 || !active_)
    return FilmStep::kNothing;
  const uint8_t seq = frame[4], length = frame[5];
  const size_t part = frame.size - 6 < length ? frame.size - 6 : length;
  if (seq != next_ || part != length || have_ + length > size_) {
    active_ = false;
    return FilmStep::kDropped;
  }
  std::memcpy(buf_ + have_, frame.data + 6, length);
  have_ += length;
  next_ = static_cast<uint8_t>(seq + 0x10);
  if (have_ < size_)
    return FilmStep::kNothing;
  active_ = false;
  uint8_t crc[2];
  f4_crc16(ByteView(buf_, have_), crc);
  if (crc[0] != crc_[0] || crc[1] != crc_[1])
    return FilmStep::kBadCrc;
  done->zone_bcd = zone_;
  done->uid = uid_;
  done->image_id = id_;
  done->last = last_;
  done->total = total_;
  done->data = ByteView(buf_, have_);
  done->audio = id_ == 0 || (have_ >= 4 && std::memcmp(buf_, "RIFF", 4) == 0);
  return FilmStep::kDone;
}

}  // namespace vcore

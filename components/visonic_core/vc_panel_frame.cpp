// Derived from pyvisonic 4.1.6; the cloud side mirrors the reference tree's pl31 codec.
#include "vc_panel_frame.h"

namespace vcore {

namespace {

uint32_t sum_mod_255(ByteView body) {
  uint32_t sum = 0;
  for (size_t i = 0; i < body.size; i++)
    sum = (sum + body.data[i]) % 255u;
  return sum;
}

// The uplink's table: which classes have a known length, and how it is found.
struct LengthRow {
  uint8_t cls;
  uint8_t length;
  uint8_t varpos;
  uint8_t flexible;
  bool check;
};
constexpr LengthRow kLengths[] = {
    {0x02, 0, 0, 0, true},  {0x06, 0, 0, 0, true},  {0x07, 0, 0, 0, true},  {0x08, 0, 0, 0, true},
    {0x0B, 0, 0, 0, true},  {0x0F, 0, 0, 0, true},  {0x1F, 0, 0, 0, true},  {0x22, 14, 0, 0, true},
    {0x25, 14, 0, 0, true}, {0x33, 14, 0, 0, true}, {0x3C, 14, 0, 0, true}, {0x3F, 7, 4, 5, true},
    {0xA0, 15, 0, 0, true}, {0xA3, 15, 0, 0, true}, {0xA5, 15, 0, 0, true}, {0xA6, 15, 0, 0, true},
    {0xA7, 15, 0, 0, true}, {0xAB, 15, 0, 0, true}, {0xAC, 15, 0, 0, true}, {0xAD, 15, 0, 0, true},
    {0xB0, 8, 4, 2, true},  {0xC0, 5, 2, 0, true},  {0xE0, 11, 0, 0, true}, {0xE1, 7, 0, 0, true},
    {0xF1, 9, 0, 0, false},
};
constexpr LengthRow kF4Lengths[] = {
    {0x01, 9, 0, 0, false},
    {0x03, 9, 5, 0, false},
    {0x05, 9, 5, 0, false},
    {0x15, 12, 0, 0, false},
};

UplinkLength from_row(const LengthRow &row) {
  UplinkLength out;
  out.known = true;
  out.length = row.length;
  out.varpos = row.varpos;
  out.flexible = row.flexible;
  out.check = row.check;
  return out;
}

bool in_main_table(uint8_t cls) {
  for (const LengthRow &row : kLengths) {
    if (row.cls == cls)
      return true;
  }
  return false;
}

}  // namespace

uint8_t panel_checksum(ByteView body) {
  const uint32_t cs = 0xFFu - sum_mod_255(body);
  return cs == 0xFFu ? 0 : static_cast<uint8_t>(cs);
}

uint8_t panel_checksum_plus_one(ByteView body) {
  const uint32_t cs = 256u - sum_mod_255(body);
  return cs == 256u ? 1 : static_cast<uint8_t>(cs & 0xFFu);
}

uint8_t panel_checksum_carry(ByteView body) {
  uint32_t total = 0;
  for (size_t i = 0; i < body.size; i++) {
    total += body.data[i];
    if (total >= 0x100u)
      total = (total & 0xFFu) + 1u;
  }
  return static_cast<uint8_t>(~total & 0xFFu);
}

void f4_crc16(ByteView body, uint8_t out[2]) {
  uint32_t crc = 0;
  for (size_t i = 0; i < body.size; i++) {
    crc ^= static_cast<uint32_t>(body.data[i]) << 8;
    for (int bit = 0; bit < 8; bit++)
      crc = (crc & 0x8000u) != 0 ? ((crc << 1) ^ 0x1021u) & 0xFFFFu : (crc << 1) & 0xFFFFu;
  }
  out[0] = static_cast<uint8_t>(crc & 0xFFu);
  out[1] = static_cast<uint8_t>(crc >> 8);
}

Result<size_t> build_panel_frame(ByteView body, uint8_t *out, size_t cap) {
  ByteWriter w(out, cap);
  w.put(kPanelStart);
  w.put(body);
  w.put(panel_checksum(body));
  w.put(kPanelEnd);
  return w.result();
}

bool panel_frame_valid(ByteView frame, bool tolerant) {
  if (frame.size < 4 || frame[0] != kPanelStart || frame[frame.size - 1] != kPanelEnd)
    return false;
  const ByteView body(frame.data + 1, frame.size - 3);
  const uint8_t found = frame[frame.size - 2];
  const uint8_t want = panel_checksum(body);
  if (found == want)
    return true;
  if (!tolerant)
    return false;
  return found == panel_checksum_plus_one(body) || found == static_cast<uint8_t>(want + 1u) ||
         found == static_cast<uint8_t>(want - 1u);
}

UplinkLength uplink_length(uint8_t cls, uint8_t sub) {
  if (cls == 0xF4) {
    for (const LengthRow &row : kF4Lengths) {
      if (row.cls == sub)
        return from_row(row);
    }
    return UplinkLength();
  }
  for (const LengthRow &row : kLengths) {
    if (row.cls == cls)
      return from_row(row);
  }
  return UplinkLength();
}

// ---------------------------------------------------------------------------- the reassembler

void UplinkReassembler::drop(size_t count) {
  if (count > size_)
    count = size_;
  dropped_ += count;
  if (count < size_)
    std::memmove(buf_, buf_ + count, size_ - count);
  size_ -= count;
}

UplinkReassembler::Found UplinkReassembler::try_known(ByteView buf, bool known_only) const {
  if (buf.size < 2)
    return {Try::kNeed, 0};
  const uint8_t cls = buf[1];
  if (cls == 0x00 || cls == 0xFD)
    return {Try::kBad, 0};
  UplinkLength spec;
  if (cls == 0xF4) {
    if (buf.size < 3)
      return {Try::kNeed, 0};
    spec = uplink_length(cls, buf[2]);
    if (!spec.known) {
      // An F4 sub-type the table does not list: it ends at its first 0A, unchecked.
      spec.known = true;
      spec.check = false;
    }
  } else {
    if (!in_main_table(cls))
      return known_only ? Found{Try::kBad, 0} : try_unknown(buf);
    spec = uplink_length(cls, 0);
  }
  if (spec.length == 0) {
    const long end = find_byte(buf, kPanelEnd, 3, max_);
    if (end < 0)
      return {buf.size >= max_ ? Try::kBad : Try::kNeed, 0};
    const size_t size = static_cast<size_t>(end) + 1;
    if (!spec.check || panel_frame_valid(buf.first(size)))
      return {Try::kFrame, size};
    return {Try::kBad, 0};
  }
  size_t expected = spec.length;
  if (spec.varpos != 0) {
    if (buf.size <= spec.varpos)
      return {Try::kNeed, 0};
    expected += buf[spec.varpos];
  }
  if (expected > max_)
    return {Try::kBad, 0};
  if (spec.flexible != 0) {
    // A frame of this class may end a few bytes short of its stated length.
    size_t from = expected - spec.flexible + 1;
    if (from < 3)
      from = 3;
    const size_t to = buf.size < expected - 1 ? buf.size : expected - 1;
    for (size_t k = from; k < to; k++) {
      if (buf[k] == kPanelEnd && panel_frame_valid(buf.first(k + 1)))
        return {Try::kFrame, k + 1};
    }
  }
  if (buf.size < expected)
    return {Try::kNeed, 0};
  if (buf[expected - 1] != kPanelEnd)
    return {Try::kBad, 0};
  if (spec.check && !panel_frame_valid(buf.first(expected)))
    return {Try::kBad, 0};
  return {Try::kFrame, expected};
}

UplinkReassembler::Found UplinkReassembler::try_unknown(ByteView buf) const {
  // An unknown class stops where a whole known frame starts.
  size_t limit = buf.size;
  for (long j = find_byte(buf, kPanelStart, 2); j >= 0; j = find_byte(buf, kPanelStart, static_cast<size_t>(j) + 1)) {
    if (try_known(buf.skip(static_cast<size_t>(j)), true).what == Try::kFrame) {
      limit = static_cast<size_t>(j);
      break;
    }
  }
  const size_t stop = limit < max_ ? limit : max_;
  for (long k = find_byte(buf, kPanelEnd, 3, stop); k >= 0; k = find_byte(buf, kPanelEnd, static_cast<size_t>(k) + 1, stop)) {
    if (panel_frame_valid(buf.first(static_cast<size_t>(k) + 1), false))
      return {Try::kFrame, static_cast<size_t>(k) + 1};
  }
  if (limit < buf.size || buf.size >= max_)
    return {Try::kBad, 0};
  return {Try::kNeed, 0};
}

Result<size_t> UplinkReassembler::feed(ByteView chunk, ms_t now, FrameSink &sink) {
  if (chunk.size > cap_ - size_)
    return Status::kOverflow;
  if (max_gap_ms_ >= 0 && size_ > 0 && now >= last_ && now - last_ >= static_cast<ms_t>(max_gap_ms_)) {
    dropped_ += size_;
    size_ = 0;
  }
  last_ = now;
  if (chunk.size > 0)
    std::memcpy(buf_ + size_, chunk.data, chunk.size);
  size_ += chunk.size;
  size_t frames = 0;
  while (size_ > 0) {
    const ByteView all(buf_, size_);
    const long start = find_byte(all, kPanelStart);
    if (start < 0) {
      drop(size_);
      break;
    }
    drop(static_cast<size_t>(start));
    const Found found = try_known(ByteView(buf_, size_), false);
    if (found.what == Try::kNeed)
      break;
    if (found.what == Try::kBad) {
      drop(1);
      continue;
    }
    sink.on_frame(ByteView(buf_, found.size));
    frames++;
    std::memmove(buf_, buf_ + found.size, size_ - found.size);
    size_ -= found.size;
  }
  return frames;
}

namespace {
class OneFrame : public FrameSink {
 public:
  explicit OneFrame(ByteView want) : want_(want) {}
  void on_frame(ByteView frame) override {
    count_++;
    same_ = frame.equals(want_);
  }
  bool single() const { return count_ == 1 && same_; }

 private:
  ByteView want_;
  int count_ = 0;
  bool same_ = false;
};
}  // namespace

bool UplinkReassembler::reads_as_one_frame(ByteView payload) {
  // The checksum is put in the standard form first: unknown classes are checked strictly here,
  // and the gate has already taken the tolerant forms.
  uint8_t exact[kPanelMaxFrame + 2];
  uint8_t work[kPanelMaxFrame + 2];
  if (payload.size < 3 || payload.size > sizeof(exact))
    return false;
  std::memcpy(exact, payload.data, payload.size);
  exact[payload.size - 2] = panel_checksum(ByteView(payload.data + 1, payload.size - 3));
  const ByteView want(exact, payload.size);
  UplinkReassembler reader(work, sizeof(work), -1, kPanelMaxFrame);
  OneFrame sink(want);
  const Result<size_t> fed = reader.feed(want, 0, sink);
  return fed.ok() && sink.single();
}

}  // namespace vcore

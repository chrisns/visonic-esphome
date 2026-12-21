// Derived from pyvisonic 4.1.6: py_types_receiving.py:49-88, py_checksum.py:23-66 and
// py_visonic_protocol_base.py:513-738. Ruling R-33 adds the two F4 rows marked below.
#include "vc_panel_reader.h"

#include "vc_panel_frame.h"

namespace vcore {

namespace {

struct Row {
  uint8_t cls;
  uint8_t length;
  bool ack;
  bool variable;
  uint8_t varpos;
  uint8_t flexible;
  uint8_t check;  // 0 normal, 1 not checked
};

// The receive table (py_types_receiving.py:49-76). F4 has its own rows below.
constexpr Row kRows[] = {
    {0x02, 0, false, false, 0, 0, 0}, {0x06, 0, true, false, 0, 0, 0},  {0x07, 0, true, false, 0, 0, 0},
    {0x08, 0, true, false, 0, 0, 0},  {0x0B, 0, false, false, 0, 0, 0}, {0x0F, 0, true, false, 0, 0, 0},
    {0x1F, 0, true, false, 0, 0, 0},  {0x22, 14, true, false, 0, 0, 0}, {0x25, 14, true, false, 0, 0, 0},
    {0x33, 14, true, false, 0, 0, 0}, {0x3C, 14, true, false, 0, 0, 0}, {0x3F, 7, true, true, 4, 5, 0},
    {0xA0, 15, true, false, 0, 0, 0}, {0xA3, 15, true, false, 0, 0, 0}, {0xA5, 15, true, false, 0, 0, 0},
    {0xA6, 15, true, false, 0, 0, 0}, {0xA7, 15, true, false, 0, 0, 0}, {0xAB, 15, true, false, 0, 0, 0},
    {0xAC, 15, true, false, 0, 0, 0}, {0xAD, 15, true, false, 0, 0, 0}, {0xB0, 8, true, true, 4, 2, 0},
    {0xC0, 5, false, true, 2, 0, 0},  {0xE0, 11, true, false, 0, 0, 0}, {0xE1, 7, false, false, 0, 0, 0},
    {0xF1, 9, true, true, 0, 0, 1},
};

constexpr uint8_t kImageClass = 0xF4;
constexpr uint8_t kUnknownF1 = 0xF1;

}  // namespace

PanelReader::Spec PanelReader::dummy() { return Spec{0, true, false, 0, 0, Check::kNormal, true}; }

bool PanelReader::table(uint8_t cls, Spec *out) {
  if (cls == kImageClass) {
    *out = Spec{0, false, false, 0, 0, Check::kIgnore, false};
    return true;
  }
  for (const Row &row : kRows) {
    if (row.cls == cls) {
      *out = Spec{row.length, row.ack, row.variable, row.varpos, row.flexible, row.check == 0 ? Check::kNormal : Check::kIgnore, false};
      return true;
    }
  }
  return false;
}

PanelReader::Spec PanelReader::f4_entry(uint8_t sub) {
  switch (sub) {
    case 0x01:
      return Spec{9, false, false, 0, 0, Check::kIgnore, false};
    case 0x03:
    case 0x05:
      return Spec{9, false, true, 5, 0, Check::kIgnore, false};
    case 0x15:
      return Spec{12, false, false, 0, 0, Check::kImage, false};
    case 0x07:  // R-33: the master's "image received" acknowledgement
    case 0x10:  // R-33: the master's "send the next one"
      return Spec{13, false, false, 0, 0, Check::kImage, false};
    default:
      break;
  }
  // R-33: read to the first 0A and drop it. A check that never passes makes the reader end it
  // there as a damaged frame of a class that wants no acknowledgement and counts no fault.
  return Spec{0, false, false, 0, 0, Check::kNever, false};
}

bool PanelReader::known_class(uint8_t cls) {
  Spec ignored{};
  return cls != 0x00 && table(cls, &ignored);
}

bool PanelReader::wants_ack(uint8_t cls) {
  Spec spec{};
  if (cls == 0x00 || cls == 0xFD)
    return false;
  if (!table(cls, &spec))
    return true;  // unknown: acknowledged unread
  return spec.ack;
}

bool PanelReader::valid(Check check, ByteView frame) {
  if (frame.size < 4 || frame[0] != kPanelStart || frame[frame.size - 1] != kPanelEnd)
    return false;
  switch (check) {
    case Check::kIgnore:
      return true;
    case Check::kNever:
      return false;
    case Check::kImage: {
      uint8_t crc[2];
      f4_crc16(ByteView(frame.data + 1, frame.size - 4), crc);
      return crc[0] == frame[frame.size - 3] && crc[1] == frame[frame.size - 2];
    }
    case Check::kNormal:
      break;
  }
  const ByteView body(frame.data + 1, frame.size - 3);
  const uint8_t found = frame[frame.size - 2];
  const uint8_t standard = panel_checksum(body);
  // The plus-one form never wraps (the standard form is at most 0xFE); the minus-one form of 0
  // is no byte value, so it never matches.
  return found == standard || found == panel_checksum_plus_one(body) || found == standard + 1u ||
         (standard > 0 && found == standard - 1u);
}

void PanelReader::restart() {
  buf_.clear();
  spec_ = dummy();
  f4_pending_ = false;
  incoming_ = 0;
  flexible_ = 0;
}

void PanelReader::reset() {
  dropped_ += buf_.size();
  restart();
}

void PanelReader::deliver(PanelRead what, bool ack, bool plain, bool fault, PanelReadSink &sink) {
  PanelReadEvent event{what, buf_.view(), ack, plain, fault};
  sink.on_read(event);
  restart();
}

void PanelReader::feed(ByteView bytes, ms_t now, PanelReadSink &sink) {
  if (!buf_.empty() && now >= last_ && now - last_ >= kPartialFrameMs)
    reset();
  last_ = now;
  for (size_t i = 0; i < bytes.size; i++)
    byte(bytes[i], sink);
}

void PanelReader::byte(uint8_t data, PanelReadSink &sink) {
  size_t have = buf_.size();
  // A variable length: the length byte has just arrived.
  if (!f4_pending_ && spec_.variable && have == spec_.varpos) {
    incoming_ = static_cast<size_t>(spec_.length) + data;
    flexible_ = spec_.flexible;
  }
  // Longer than the length it should have and still not valid: start again with this byte.
  if (incoming_ > 0 && incoming_ <= have) {
    dropped_ += have;
    restart();
    have = 0;
  }
  if (have == 0) {
    restart();
    if (data == kPanelStart)
      (void) buf_.push(data);
    else
      dropped_++;
    return;
  }
  if (have == 1) {
    Spec found{};
    if (data != 0x00 && table(data, &found)) {
      spec_ = found;
      (void) buf_.push(data);
      if (data == kImageClass)
        f4_pending_ = true;
      else
        incoming_ = spec_.length;
    } else if (data == 0x00 || data == 0xFD) {
      dropped_ += 2;
      restart();
    } else {
      spec_ = dummy();
      incoming_ = 0;
      (void) buf_.push(data);
    }
    return;
  }
  if (have == 2 && f4_pending_) {
    spec_ = f4_entry(data);
    f4_pending_ = false;
    incoming_ = spec_.length;
    (void) buf_.push(data);
    return;
  }
  if (flexible_ > 0 && data == kPanelEnd && have + 1 < incoming_ && incoming_ - have < flexible_) {
    // A 3F (or B0) that ends a few bytes early. Taken only where it is valid there.
    (void) buf_.push(data);
    if (valid(spec_.check, buf_.view()))
      deliver(PanelRead::kFrame, spec_.ack, false, false, sink);
    return;
  }
  if ((incoming_ == 0 && data == kPanelEnd) || have + 1 == incoming_) {
    (void) buf_.push(data);
    const uint8_t cls = buf_[1];
    const bool fault = cls != kUnknownF1 && cls != kImageClass;
    if (valid(spec_.check, buf_.view())) {
      if (spec_.unknown)
        deliver(PanelRead::kUnknownFrame, true, true, false, sink);
      else
        deliver(PanelRead::kFrame, spec_.ack, false, false, sink);
      return;
    }
    if (buf_.size() > kPanelMaxFrame) {
      deliver(PanelRead::kOverlong, false, false, fault, sink);
      return;
    }
    if (incoming_ == 0) {
      // A class the table does not know waits for an 0A where the checksum holds.
      if (known_class(cls))
        deliver(PanelRead::kDamaged, spec_.ack, false, fault, sink);
      return;
    }
    deliver(PanelRead::kDamaged, spec_.ack, false, fault, sink);
    return;
  }
  if (have <= kPanelMaxFrame) {
    (void) buf_.push(data);
    return;
  }
  dropped_ += have + 1;
  restart();
}

}  // namespace vcore

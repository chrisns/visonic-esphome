// Mirrors the reference tree's panel_config/frames.py.
#include "vc_panel_msg.h"

#include "vc_panel_frame.h"

namespace vcore {

namespace {

constexpr uint8_t kShortMax = 0x1F;    // types up to here have no body
constexpr uint8_t kTrailerMin = 0xA0;  // types from here carry 43 before the checksum
constexpr size_t kFixedBody = 10;
constexpr uint8_t kTypeRead = 0x3E;
constexpr uint8_t kTypeWrite = 0x3D;
constexpr uint8_t kTypeData = 0x3F;
constexpr uint8_t kTypeInfo = 0x3C;
constexpr size_t kTableHead = 14;  // record bytes in front of a table reply's values

bool variable_type(uint8_t type) { return type == 0x3B || type == 0x3D || type == 0x3F || type == 0xB0; }

bool fits_u8(int64_t value) { return value >= 0 && value <= 0xFF; }
bool fits_u16(int64_t value) { return value >= 0 && value <= 0xFFFF; }

void put_u16(ByteWriter &w, int64_t value) {
  w.put(static_cast<uint8_t>(value & 0xFF));
  w.put(static_cast<uint8_t>((value >> 8) & 0xFF));
}

bool checksum_ok(uint8_t found, ByteView body, bool trailer) {
  const uint8_t expected = panel_checksum_carry(body);
  return found == expected || (trailer && found == static_cast<uint8_t>(expected + 1u));
}

bool body_fits_type(uint8_t type, ByteView body) {
  if (type <= kShortMax)
    return body.size == 0;
  if (variable_type(type))
    return body.size >= 3 && body[2] == body.size - 3;
  return body.size == kFixedBody;
}

bool digits(const char *text, size_t count) {
  if (text == nullptr || std::strlen(text) != count)
    return false;
  for (size_t i = 0; i < count; i++) {
    if (!is_digit(static_cast<uint8_t>(text[i])))
      return false;
  }
  return true;
}

// 1-based number to the 0-based index on the wire.
bool fits_index0(int64_t number) { return number >= 1 && number <= 0x10000; }

bool code_ok(ByteView dc) { return dc.size == 2; }

bool value_ok(ByteView value) { return value.size >= 1 && value.size <= kMsgMaxBlock; }

}  // namespace

Result<size_t> msg_build(int64_t type, ByteView body, uint8_t *out, size_t cap) {
  if (!fits_u8(type))
    return Status::kBadArgument;
  const uint8_t t = static_cast<uint8_t>(type);
  if (!body_fits_type(t, body))
    return Status::kBadArgument;
  // The checksum covers type, body and the 43: build them first, then sum what was written.
  ByteWriter w(out, cap);
  w.put(kPanelStart);
  w.put(t);
  w.put(body);
  if (t >= kTrailerMin)
    w.put(kMsgTrailer);
  if (w.failed())
    return Status::kOverflow;
  const uint8_t cs = panel_checksum_carry(ByteView(out + 1, w.size() - 1));
  w.put(cs);
  w.put(kPanelEnd);
  return w.result();
}

Result<size_t> msg_build_b0(int64_t f1, int64_t cmd, ByteView data, uint8_t *out, size_t cap) {
  if (!fits_u8(f1) || !fits_u8(cmd) || data.size > 0xFF)
    return Status::kBadArgument;
  uint8_t body[3 + 0xFF];
  body[0] = static_cast<uint8_t>(f1);
  body[1] = static_cast<uint8_t>(cmd);
  body[2] = static_cast<uint8_t>(data.size);
  if (data.size > 0)
    std::memcpy(body + 3, data.data, data.size);
  return msg_build(kMsgB0, ByteView(body, 3 + data.size), out, cap);
}

Result<size_t> msg_read_req(int64_t addr, int64_t count, uint8_t *out, size_t cap) {
  if (count < 1 || count > static_cast<int64_t>(kMsgMaxBlock) || !fits_u16(addr) || addr + count > 0x10000)
    return Status::kBadArgument;
  uint8_t body[kFixedBody];
  ByteWriter w(body, sizeof(body));
  put_u16(w, addr);
  put_u16(w, count);
  w.put(0xB0);
  for (int i = 0; i < 5; i++)
    w.put(0);
  return msg_build(kTypeRead, w.view(), out, cap);
}

Result<size_t> msg_write_req(int64_t addr, ByteView data, uint8_t *out, size_t cap) {
  if (data.size < 1 || data.size > kMsgMaxBlock || !fits_u16(addr) || addr + static_cast<int64_t>(data.size) > 0x10000)
    return Status::kBadArgument;
  uint8_t body[3 + kMsgMaxBlock];
  ByteWriter w(body, sizeof(body));
  put_u16(w, addr);
  w.put(static_cast<uint8_t>(data.size));
  w.put(data);
  return msg_build(kTypeWrite, w.view(), out, cap);
}

Result<size_t> msg_index_read_req(int64_t index, uint8_t *out, size_t cap) {
  if (!fits_u16(index))
    return Status::kBadArgument;
  uint8_t data[7];
  ByteWriter w(data, sizeof(data));
  const uint8_t head[] = {0x02, 0xFF, 0x08, 0xFF, 0x02};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, index);
  return msg_build_b0(kB0Request, kB0Settings, w.view(), out, cap);
}

Result<size_t> msg_table_read_req(int64_t table, int64_t first, int64_t last, uint8_t *out, size_t cap) {
  if (!fits_u16(table) || !fits_u16(first) || !fits_u16(last) || last < first)
    return Status::kBadArgument;
  uint8_t data[11];
  ByteWriter w(data, sizeof(data));
  const uint8_t head[] = {0x02, 0xFF, 0x08, 0x0C, 0x06};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, table);
  put_u16(w, first);
  put_u16(w, last);
  return msg_build_b0(kB0Request, kB0Table, w.view(), out, cap);
}

Result<size_t> msg_index_write_req(ByteView dc, int64_t index, ByteView value, uint8_t *out, size_t cap) {
  if (!value_ok(value) || !code_ok(dc) || !fits_u16(index))
    return Status::kBadArgument;
  uint8_t data[2 + 5 + 2 + kMsgMaxBlock];
  ByteWriter w(data, sizeof(data));
  w.put(dc);
  const uint8_t head[] = {0x01, 0xFF, 0x08, 0xFF, static_cast<uint8_t>(2 + value.size)};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, index);
  w.put(value);
  return msg_build_b0(kB0Write, kB0Settings, w.view(), out, cap);
}

Result<size_t> msg_table_write_req(ByteView dc, int64_t table, int64_t element, ByteView value, uint8_t *out, size_t cap) {
  if (!value_ok(value) || !code_ok(dc) || !fits_u16(table) || !fits_u16(element))
    return Status::kBadArgument;
  uint8_t data[2 + 5 + 4 + kMsgMaxBlock];
  ByteWriter w(data, sizeof(data));
  w.put(dc);
  const uint8_t head[] = {0x01, 0xFF, 0x08, 0x0C, static_cast<uint8_t>(4 + value.size)};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, table);
  put_u16(w, element);
  w.put(value);
  return msg_build_b0(kB0Write, kB0Table, w.view(), out, cap);
}

Result<size_t> msg_enrol_req(ByteView dc, const char *prefix3, const char *id4, int64_t zone, uint8_t *out, size_t cap) {
  if (!code_ok(dc) || !digits(prefix3, 3) || !digits(id4, 4) || !fits_index0(zone))
    return Status::kBadArgument;
  uint8_t data[2 + 5 + 3 + 4 + 2];
  ByteWriter w(data, sizeof(data));
  w.put(dc);
  const uint8_t head[] = {0x01, 0xFF, 0x08, 0xFF, 0x09};
  w.put(ByteView(head, sizeof(head)));
  w.text(prefix3, 3);
  w.text(id4, 4);
  put_u16(w, zone - 1);
  return msg_build_b0(kB0Write, kB0Device, w.view(), out, cap);
}

Result<size_t> msg_delete_req(ByteView dc, int64_t devtype, int64_t number, uint8_t *out, size_t cap) {
  if (!code_ok(dc) || !fits_u8(devtype) || !fits_index0(number))
    return Status::kBadArgument;
  uint8_t data[2 + 5 + 2];
  ByteWriter w(data, sizeof(data));
  w.put(dc);
  const uint8_t head[] = {0x01, 0xFF, 0x08, static_cast<uint8_t>(devtype), 0x02};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, number - 1);
  return msg_build_b0(kB0Delete, kB0Device, w.view(), out, cap);
}

Result<size_t> msg_partition_req(ByteView dc, int64_t table, int64_t number, int64_t mask, uint8_t *out, size_t cap) {
  if (!code_ok(dc) || !fits_u16(table) || !fits_index0(number) || !fits_u8(mask))
    return Status::kBadArgument;
  uint8_t data[2 + 5 + 2 + 2 + 1];
  ByteWriter w(data, sizeof(data));
  w.put(dc);
  const uint8_t head[] = {0x01, 0xFF, 0x08, 0x0C, 0x05};
  w.put(ByteView(head, sizeof(head)));
  put_u16(w, table);
  put_u16(w, number - 1);
  w.put(static_cast<uint8_t>(mask));
  return msg_build_b0(kB0Write, kB0Table, w.view(), out, cap);
}

// ---------------------------------------------------------------------------- reading

long msg_scan(ByteView buf) {
  const size_t avail = buf.size;
  if (avail < 2)
    return 0;
  const uint8_t type = buf[1];
  if (type <= kShortMax) {
    if (avail < 4)
      return 0;
    if (buf[3] == kPanelEnd && buf[2] == panel_checksum_carry(ByteView(&type, 1)))
      return 4;
    if (buf[2] != kMsgTrailer)
      return -1;
    if (avail < 5)
      return 0;
    const uint8_t with_trailer[] = {type, kMsgTrailer};
    if (buf[4] == kPanelEnd && checksum_ok(buf[3], ByteView(with_trailer, 2), true))
      return 5;
    return -1;
  }
  size_t body = kFixedBody;
  if (variable_type(type)) {
    if (avail < 5)
      return 0;
    body = 3u + buf[4];
  }
  const size_t trailer = type >= kTrailerMin ? 1 : 0;
  const size_t total = 2 + body + trailer + 2;
  if (avail < total)
    return 0;
  const size_t last = total - 1;
  if (buf[last] != kPanelEnd)
    return -1;
  if (trailer != 0 && buf[last - 2] != kMsgTrailer)
    return -1;
  if (!checksum_ok(buf[last - 1], ByteView(buf.data + 1, last - 2), trailer != 0))
    return -1;
  return static_cast<long>(total);
}

bool msg_is_valid(ByteView frame) {
  return frame.size >= 4 && frame[0] == kPanelStart && msg_scan(frame) == static_cast<long>(frame.size);
}

Result<uint8_t> msg_type(ByteView frame) {
  if (frame.size < 2)
    return Status::kMalformed;
  return frame[1];
}

bool msg_is_ack(ByteView frame) { return frame.size >= 2 && frame[1] == kMsgAck; }

bool msg_is_session_ack(ByteView frame) {
  static const uint8_t kAck[] = {0x0D, 0x02, 0xFD, 0x0A};
  return frame.equals(ByteView(kAck, sizeof(kAck)));
}

bool msg_is_normal_ack(ByteView frame) { return frame.size == 5 && frame[1] == kMsgAck && frame[2] == kMsgTrailer; }

bool msg_is_busy(ByteView frame) {
  return frame.size >= 4 && frame[1] == kMsgB0 && frame[2] == kB0Reply && frame[3] == kB0Busy;
}

Result<MemBlock> msg_parse_3f(ByteView frame) {
  if (frame.size < 7 || frame[1] != kTypeData || frame.size < 5u + frame[4] + 2u)
    return Status::kMalformed;
  return MemBlock{static_cast<uint16_t>(frame[2] | frame[3] << 8), ByteView(frame.data + 5, frame[4])};
}

Result<PanelInfo> msg_parse_3c(ByteView frame) {
  if (frame.size < 14 || frame[1] != kTypeInfo)
    return Status::kMalformed;
  return PanelInfo{frame[7], frame[6]};
}

Result<B0Message> msg_parse_b0(ByteView frame) {
  if (frame.size < 8 || frame[1] != kMsgB0 || frame.size < 5u + frame[4] + 3u)
    return Status::kMalformed;
  return B0Message{frame[2], frame[3], ByteView(frame.data + 5, frame[4])};
}

bool B0RecordWalker::next(B0Record *out) {
  if (pos_ + 4 > data_.size)
    return false;
  const size_t stop = pos_ + 4 + data_[pos_ + 3];
  if (stop > data_.size)
    return false;
  *out = B0Record{data_[pos_], data_[pos_ + 1], data_[pos_ + 2], ByteView(data_.data + pos_ + 4, stop - pos_ - 4)};
  pos_ = stop;
  return true;
}

Result<IndexReply> msg_parse_index_reply(ByteView frame) {
  const Result<B0Message> b0 = msg_parse_b0(frame);
  if (!b0.ok() || b0.value.f1 != kB0Reply || b0.value.cmd != kB0Settings)
    return Status::kNotFound;
  B0RecordWalker walk(b0.value.data);
  B0Record first{};
  if (!walk.next(&first) || first.payload.size < 3)
    return Status::kNotFound;
  const ByteView p = first.payload;
  return IndexReply{static_cast<uint16_t>(p[0] | p[1] << 8), p[2], p.skip(3)};
}

Result<TableReply> msg_parse_table_reply(ByteView frame) {
  const Result<B0Message> b0 = msg_parse_b0(frame);
  if (!b0.ok() || b0.value.f1 != kB0Reply || b0.value.cmd != kB0Table)
    return Status::kNotFound;
  B0RecordWalker walk(b0.value.data);
  B0Record first{};
  if (!walk.next(&first) || first.payload.size < kTableHead)
    return Status::kNotFound;
  const ByteView p = first.payload;
  TableReply out{};
  out.table = static_cast<uint16_t>(p[0] | p[1] << 8);
  out.total = static_cast<uint16_t>(p[2] | p[3] << 8);
  out.bits = static_cast<uint16_t>(p[4] | p[5] << 8);
  out.dtype = p[8];
  out.first = static_cast<uint16_t>(p[10] | p[11] << 8);
  out.count = static_cast<uint16_t>(p[12] | p[13] << 8);
  out.values = p.skip(kTableHead);
  return out;
}

bool msg_structure_ok(ByteView frame) {
  const size_t size = frame.size;
  if (size < 4 || frame[0] != kPanelStart || frame[size - 1] != kPanelEnd)
    return false;
  const uint8_t type = frame[1];
  if (type <= kShortMax)
    return size == 4 || (size == 5 && frame[2] == kMsgTrailer);
  size_t body = kFixedBody;
  if (variable_type(type)) {
    if (size <= 4)
      return false;
    body = 3u + frame[4];
  }
  const size_t trailer = type >= kTrailerMin ? 1 : 0;
  return size == 2 + body + trailer + 2;
}

}  // namespace vcore

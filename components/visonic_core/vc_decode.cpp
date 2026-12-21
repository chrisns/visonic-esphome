// Derived from pyvisonic 4.1.6: py_visonic_message_handling.py:136-1198,
// py_visonic_message_b0_chunk.py:327-987, py_visonic_devices.py:146-760,
// py_visonic_message_base.py:64-232, py_sensor.py:194-317, py_sensor_image.py.
#include "vc_decode.h"

#include <cstring>

#include "vc_sha256.h"

namespace vcore {

const EpromBlock kPm30EpromBlocks[kEpromBlocks] = {
    {260, 1},     {284, 1},     {395, 1},     {428, 16},    {522, 128},   {650, 95},    {768, 81},    {1072, 8},
    {2304, 64},   {2400, 64},   {2712, 96},   {2852, 27},   {6400, 128},  {6528, 128},  {6656, 128},  {6784, 112},
    {46338, 128}, {46466, 128}, {46594, 64},  {46818, 128}, {46946, 128}, {47074, 128}, {47202, 128}, {47330, 128},
    {47458, 128}, {47586, 128}, {47714, 128}, {47842, 16},  {49542, 128},
};

namespace {

// B0 chunk data sizes and index names (py_enum.py, RAW and IndexName).
constexpr uint8_t kRawBits = 1, kRawByte = 8, kRawFiveByte = 40;
constexpr uint8_t kIndexZone = 3, kIndexMixed = 0xFF;

// B0 sub-types the decoder acts on (py_enum.py, B0SubType).
constexpr uint8_t kSubInvalid = 0x06, kSubPanelState2 = 0x0F, kSubState1 = 0x24, kSubState3 = 0x3B, kSubTriggered = 0x13,
                  kSubOpenClose = 0x18, kSubBypass = 0x19, kSubEnrol = 0x1D, kSubDeviceTypes = 0x1F, kSubZoneNames = 0x21,
                  kSubZoneTypes = 0x2D, kSubAskMe1 = 0x39, kSubAskMe2 = 0x51, kSubLastEvent = 0x4B, kSubMissing = 0x0E,
                  kSubInactive = 0x08, kSubOneWay = 0x09;

// The sub-types pyvisonic's chunk table knows (py_types_sending.py:166-180): a known one that is
// chunked is walked; an unknown one is only logged.
bool chunky_subtype(uint8_t sub) {
  switch (sub) {
    case 0x02: case 0x04: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0E: case 0x11: case 0x13: case 0x17:
    case 0x18: case 0x19: case 0x1A: case 0x1D: case 0x1F: case 0x20: case 0x21: case 0x22: case 0x24: case 0x27: case 0x28:
    case 0x2A: case 0x2D: case 0x2F: case 0x30: case 0x31: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37: case 0x38:
    case 0x39: case 0x3B: case 0x3C: case 0x3D: case 0x42: case 0x4B: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:
    case 0x58: case 0x59: case 0x5B: case 0x5D: case 0x64: case 0x66: case 0x69: case 0x6A: case 0x75: case 0x76: case 0x77:
    case 0x7A:
      return true;
    default:
      return false;
  }
}

uint32_t le32(ByteView d, size_t at) {
  uint32_t v = 0;
  for (size_t i = 0; i < 4 && at + i < d.size; i++)
    v |= static_cast<uint32_t>(d[at + i]) << (8u * i);
  return v;
}

// The event a zone type makes when the panel reports the zone triggered (py_panel_settings.py:234-252).
int zone_type_event(uint8_t type) {
  switch (type) {
    case 1:
      return 0x23;  // EMERGENCY
    case 2:
      return 0x4D;  // FLOOD_ALERT
    case 3:
      return 0x49;  // GAS_ALERT
    case 4:
    case 5:
    case 7:
    case 8:
      return 0x02;  // ALARM_PERIMETER
    case 6:
    case 12:
      return 0x01;  // ALARM_INTERIOR
    case 11:
      return 0x20;  // FIRE
    default:
      return 0x00;  // NONE
  }
}

bool date_valid(ByteView date) {
  if (date.size < 6)
    return false;
  const unsigned sec = date[0], min = date[1], hour = date[2], day = date[3], month = date[4], year = 2000u + date[5];
  if (sec > 59 || min > 59 || hour > 23 || month < 1 || month > 12 || day < 1)
    return false;
  static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned limit = kDays[month - 1];
  if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
    limit = 29;
  return day <= limit;
}

// Width and height of a JPEG from its first start-of-frame marker. False when the bytes are
// not a JPEG that says its size: pyvisonic's image library raises there (py_visonic_message_handling.py:1127-1136).
bool jpeg_size(ByteView b, unsigned *w, unsigned *h) {
  if (b.size < 4 || b[0] != 0xFF || b[1] != 0xD8)
    return false;
  size_t i = 2;
  while (i + 4 <= b.size) {
    if (b[i] != 0xFF)
      return false;
    const uint8_t marker = b[i + 1];
    if (marker == 0xFF) {
      i++;
      continue;
    }
    if (marker == 0xD9 || marker == 0xDA)
      return false;
    const size_t len = static_cast<size_t>(b[i + 2]) << 8 | b[i + 3];
    if (len < 2)
      return false;
    const bool sof = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
    if (sof) {
      if (i + 9 > b.size)
        return false;
      *h = static_cast<unsigned>(b[i + 5]) << 8 | b[i + 6];
      *w = static_cast<unsigned>(b[i + 7]) << 8 | b[i + 8];
      return true;
    }
    i += 2 + len;
  }
  return false;
}

bool is_wav(ByteView b) {
  return b.size > 12 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' && b[8] == 'W' && b[9] == 'A' && b[10] == 'V' &&
         b[11] == 'E';
}

uint16_t f4_crc_step(uint16_t crc, ByteView body) {
  for (size_t i = 0; i < body.size; i++) {
    crc = static_cast<uint16_t>(crc ^ (body[i] << 8));
    for (int k = 0; k < 8; k++)
      crc = (crc & 0x8000) != 0 ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

void f4_crc(ByteView body, uint8_t out[2]) {
  const uint16_t crc = f4_crc_step(0, body);
  out[0] = static_cast<uint8_t>(crc & 0xFF);
  out[1] = static_cast<uint8_t>(crc >> 8);
}

}  // namespace

// pyvisonic's partition rule on the start-up download (py_visonic_devices.py:103-118 and
// :679-697), on block 768: byte 768 is PartitionEnabled (py_eprom.py, PART_ENABLED), and from
// 785 one partition mask per zone (PART_ZONE_DATA). Partitions count only when that byte is not
// 0 or FF and the masks of the panel's zones are not all the same; then the partitions in use
// are those of the masks (a PowerMaster has three), and fewer than two is one.
uint8_t eprom_partitions(ByteView block, size_t zones) {
  constexpr size_t kMasks = 785 - kPartitionBlock;
  constexpr uint8_t kMaxPartitions = 3;
  if (block.size <= kMasks || block[0] == 0x00 || block[0] == 0xFF)
    return 1;
  const size_t n = zones < block.size - kMasks ? zones : block.size - kMasks;
  bool same = true;
  uint8_t used = 0;
  for (size_t i = 0; i < n; i++) {
    same = same && block[kMasks + i] == block[kMasks];
    used = static_cast<uint8_t>(used | block[kMasks + i]);
  }
  if (same)
    return 1;
  uint8_t count = 0;
  for (uint8_t b = 0; b < kMaxPartitions; b++)
    count = static_cast<uint8_t>(count + ((used >> b) & 1u));
  return count < 2 ? 1 : count;
}

// ---------------------------------------------------------------------------- control

void PanelDecoder::reset_connection(ms_t now, bool keep_download) {
  st_.reset_all();
  flags_ = Flags();
  download_mode_ = false;
  got_panel_details_ = false;
  panel_type_ = 0;
  panel_revision_ = 0;
  eprom_done_ = false;
  if (!keep_download)
    blocks_have_ = 0;  // a warm restart keeps the memory image it read (boot-recovery.md section 4)
  set_ = Settings();
  names_len_ = types_len_ = 0;
  enrolled_old_ = 0;
  force_arm_ = false;
  ep_bell_have_ = false;
  pending_count_ = 0;
  last_event_have_ = false;
  crc_count_ = 0;
  crc_first_ = now >= 1000 ? now - 1000 : 0;
  if (img_.active && sink_ != nullptr)
    sink_->file_dropped(img_.slot, now);
  img_ = Image();
  image_ignore_ = false;
  zones_asked_ = 0;
  std::memset(attempts_, 0, sizeof(attempts_));
  degraded_ = false;
  // A new connection: the first 4B record of each zone is a baseline again, as after a boot.
  std::memset(last_4b_stamp_, 0, sizeof(last_4b_stamp_));
  std::memset(last_4b_seen_, 0, sizeof(last_4b_seen_));
  sub_4b_count_ = 0;
  panel_offset_known_ = false;
  panel_offset_s_ = 0;
}

void PanelDecoder::drop_last_block() {
  if (last_block_ >= 0)
    blocks_have_ &= ~(1ull << last_block_);
  last_block_ = -1;
}

bool PanelDecoder::user_code_listed(const uint8_t code[2]) const {
  if (!ep_users_have_ || (code[0] == 0 && code[1] == 0))
    return false;
  for (size_t i = 0; i + 1 < sizeof(ep_users_); i += 2)
    if (ep_users_[i] == code[0] && ep_users_[i + 1] == code[1])
      return true;
  return false;
}

namespace {

// Python's str.isspace() for chr(b), b below 256: what str.strip() takes off.
bool py_space(uint8_t b) {
  return (b >= 0x09 && b <= 0x0D) || (b >= 0x1C && b <= 0x20) || b == 0x85 || b == 0xA0;
}

// The delays pyvisonic's tables name (py_eprom.py:89-90). Another value is shown as nothing.
bool entry_named(uint8_t v) { return v == 0 || v == 15 || v == 30 || v == 45 || v == 60 || v == 180 || v == 240; }
bool exit_named(uint8_t v) { return v == 30 || v == 60 || v == 90 || v == 120 || v == 180 || v == 240; }

}  // namespace

bool PanelDecoder::zone_label(unsigned zone, char *out, size_t cap) const {
  if (out != nullptr && cap != 0)
    out[0] = '\0';
  if (zone < 1 || zone > kPanelZones)
    return false;
  const ZoneState *z = st_.zone(zone);
  if (z == nullptr)
    return false;
  return zone_string(z->name_ref & 0x1Fu, out, cap);
}

bool PanelDecoder::zone_string(unsigned ref, char *out, size_t cap) const {
  if (out == nullptr || cap == 0)
    return false;
  out[0] = '\0';
  if (!eprom_done_ || ref > 30)
    return false;
  // 0 to 20 standard, 21 to 30 custom: one run of 31 strings in memory (6400 + 16 * ref).
  const uint8_t *s = ep_zone_str_ + kZoneStringBytes * ref;
  uint8_t kept[kZoneStringBytes];
  size_t n = 0;
  for (size_t i = 0; i < kZoneStringBytes; i++)
    if (s[i] != 0xFF)
      kept[n++] = s[i];
  size_t lo = 0;
  while (lo < n && py_space(kept[lo]))
    lo++;
  while (n > lo && py_space(kept[n - 1]))
    n--;
  size_t w = 0;
  for (size_t i = lo; i < n; i++) {
    uint8_t b = kept[i];
    if (b < 0x20 || b == 0x7F || (b >= 0x80 && b < 0xA0))
      b = '?';
    if (b < 0x80) {
      if (w + 1 >= cap)
        break;
      out[w++] = static_cast<char>(b);
    } else {
      if (w + 2 >= cap)
        break;
      out[w++] = static_cast<char>(0xC0 | (b >> 6));
      out[w++] = static_cast<char>(0x80 | (b & 0x3F));
    }
  }
  out[w] = '\0';
  return w != 0;
}

bool PanelDecoder::exit_delay_s(uint16_t *out) const {
  if (!eprom_done_ || !exit_named(ep_delays_[2]))
    return false;
  if (out != nullptr)
    *out = ep_delays_[2];
  return true;
}

bool PanelDecoder::entry_delay_s(unsigned which, uint16_t *out) const {
  if (!eprom_done_ || which < 1 || which > 2 || !entry_named(ep_delays_[which - 1]))
    return false;
  if (out != nullptr)
    *out = ep_delays_[which - 1];
  return true;
}

bool PanelDecoder::zone_entry_delay_s(unsigned zone, uint16_t *out) const {
  const ZoneState *z = (zone >= 1 && zone <= kPanelZones) ? st_.zone(zone) : nullptr;
  const unsigned which = (z != nullptr && z->zone_type == 5) ? 2 : 1;
  return entry_delay_s(which, out);
}

bool PanelDecoder::bell_minutes(uint8_t *out) const {
  if (!eprom_done_ || !ep_bell_have_)
    return false;
  if (out != nullptr)
    *out = ep_bell_;
  return true;
}

uint64_t PanelDecoder::user_slots() const {
  if (!eprom_done_ || !ep_users_have_)
    return 0;
  uint64_t slots = 0;
  for (size_t n = 0; n < sizeof(ep_users_) / 2; n++) {
    const uint8_t a = ep_users_[2 * n], b = ep_users_[2 * n + 1];
    const bool empty = (a == 0 && b == 0) || (a == 0xFF && b == 0xFF);
    if (!empty)
      slots |= 1ull << n;
  }
  return slots;
}

void PanelDecoder::begin_download() {
  blocks_have_ = 0;
  last_block_ = -1;
  ep_bypass_have_ = false;
  ep_users_have_ = false;
  std::memset(ep_users_, 0, sizeof(ep_users_));
  ep_bell_have_ = false;
  std::memset(ep_zone_data_, 0xFF, sizeof(ep_zone_data_));
  std::memset(ep_zone_name_, 0xFF, sizeof(ep_zone_name_));
  std::memset(ep_zone_ext_, 0xFF, sizeof(ep_zone_ext_));
  std::memset(ep_delays_, 0xFF, sizeof(ep_delays_));
  std::memset(ep_zone_str_, 0xFF, sizeof(ep_zone_str_));
  ep_partitions_ = 0;
}

size_t PanelDecoder::download_blocks() const {
  size_t n = 0;
  for (size_t i = 0; i < kEpromBlocks; i++)
    n += (blocks_have_ >> i) & 1u;
  return n;
}

bool PanelDecoder::dump_range(size_t n, HeldRange *out) const {
  // The allow list. A range added here is shown in public bug reports: it must hold no
  // code, no name, no phone number and no radio id. The zone name references (2400) are
  // left out too: a standard name such as "Bedroom" is a name.
  struct Allowed {
    uint16_t addr;
    const uint8_t *data;
    uint16_t len;
  };
  const Allowed allowed[] = {{257, ep_delays_, sizeof(ep_delays_)},
                             {260, &ep_bell_, 1},
                             {284, &ep_bypass_, 1},
                             {2304, ep_zone_data_, sizeof(ep_zone_data_)}};
  if (n >= sizeof(allowed) / sizeof(allowed[0]) || out == nullptr)
    return false;
  out->addr = allowed[n].addr;
  out->data = allowed[n].data;
  out->len = eprom_done_ ? allowed[n].len : 0;
  return true;
}

void PanelDecoder::store_eprom(uint16_t addr, ByteView data) {
  // Copy the overlap of [addr, addr + size) with each range decode uses.
  struct Range {
    uint32_t start;
    uint8_t *dst;
    size_t len;
  };
  const Range ranges[] = {{257, ep_delays_, sizeof(ep_delays_)},
                          {260, &ep_bell_, 1},
                          {284, &ep_bypass_, 1},
                          {2304, ep_zone_data_, sizeof(ep_zone_data_)},
                          {2400, ep_zone_name_, sizeof(ep_zone_name_)},
                          {2712, ep_users_, sizeof(ep_users_)},
                          {6400, ep_zone_str_, sizeof(ep_zone_str_)},
                          {47218, ep_zone_ext_, sizeof(ep_zone_ext_)}};
  for (const Range &r : ranges) {
    const uint32_t lo = addr > r.start ? addr : r.start;
    const uint32_t end_a = addr + static_cast<uint32_t>(data.size);
    const uint32_t end_r = r.start + static_cast<uint32_t>(r.len);
    const uint32_t hi = end_a < end_r ? end_a : end_r;
    if (lo >= hi)
      continue;
    std::memcpy(r.dst + (lo - r.start), data.data + (lo - addr), hi - lo);
    if (r.dst == &ep_bell_)
      ep_bell_have_ = true;
    if (r.dst == &ep_bypass_)
      ep_bypass_have_ = true;
    if (r.dst == ep_users_)
      ep_users_have_ = true;
  }
}

bool PanelDecoder::finish_download(ms_t now) {
  if (!download_complete())
    return false;
  download_mode_ = false;
  // py_visonic_devices.py:608-614: the bell time in minutes.
  if (ep_bell_have_ && ep_bell_ != 0 && ep_bell_ != 0xFF)
    st_.set_bell_time(static_cast<ms_t>(ep_bell_) * 60000u);
  // py_visonic_devices.py:655-661: a PowerMaster zone is enrolled when bytes 2 to 5 of its
  // record are not all FF and bytes 6 to 9 are not all 00.
  for (size_t i = 0; i < kPanelZones; i++) {
    const uint8_t *rec = ep_zone_ext_ + 10 * i;
    const bool ff = rec[2] == 0xFF && rec[3] == 0xFF && rec[4] == 0xFF && rec[5] == 0xFF;
    const bool zero = rec[6] == 0 && rec[7] == 0 && rec[8] == 0 && rec[9] == 0;
    const bool enrolled = i < zone_cap_ && !ff && !zero;
    if (enrolled)
      set_.enrolled[i / 8] = static_cast<uint8_t>(set_.enrolled[i / 8] | (1u << (i % 8)));
    else
      set_.enrolled[i / 8] = static_cast<uint8_t>(set_.enrolled[i / 8] & ~(1u << (i % 8)));
    set_.zone_type[i] = ep_zone_data_[i];
    set_.device_type[i] = rec[5];
    set_.zone_name[i] = ep_zone_name_[i];
  }
  set_.have = true;
  eprom_done_ = true;
  st_.note_partitions_eprom(ep_partitions_);
  (void) update_all_sensors(now);
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kDownloadSuccess;
  ev.at = now;
  st_.push(ev);
  return true;
}

void PanelDecoder::capture_requested(uint8_t zone, ms_t now) {
  if (zone == 0 || zone > kPanelZones)
    return;
  // py_visonic.py:319-331: a request clears a stale ignore and starts a new capture record.
  image_ignore_ = false;
  if (img_.active) {
    if (now - img_.last_at < kImageTransferTimeoutMs)
      return;
    now_stop_ = now;
    image_stop();
  }
  zones_asked_ |= 1ull << (zone - 1);
  std::memset(attempts_, 0, sizeof(attempts_));
  degraded_ = false;
  img_.done = false;
}

// ---------------------------------------------------------------------------- input

void PanelDecoder::on_damaged(ByteView frame, ms_t now) {
  if (frame.size < 2 || frame[1] == 0xF1 || frame[1] == 0xF4)
    return;
  crc_count_++;
  if (crc_count_ >= kCrcFaultLimit) {
    crc_count_ = 0;
    if (now - crc_first_ <= kCrcFaultPeriodMs) {
      flags_.crc_problem = true;
      DecodeEvent ev;
      ev.kind = DecodeEventKind::kProblem;
      ev.problem = LinkProblem::kCrcError;
      ev.at = now;
      st_.push(ev);
    }
    crc_first_ = now;
  }
}

void PanelDecoder::on_panel_frame(ByteView frame, ms_t now) {
  if (frame.size < 4)
    return;
  flags_.decoded_any = true;
  st_.note_frame(now);
  const uint8_t type = frame[1];
  const MasterMode mode = st_.mode();
  const bool running = master_mode_running(mode);
  const bool process_ab = !download_mode_;
  const bool process_normal = !download_mode_ && running;
  // The handler's view: without 0D and the type, and without the checksum and 0A (F4: and
  // without the second checksum byte).
  const size_t tail = type == 0xF4 ? 3 : 2;
  const ByteView d(frame.data + 2, frame.size > 2 + tail ? frame.size - 2 - tail : 0);
  switch (type) {
    case 0x02:
      flags_.ack_any = true;
      if (!download_mode_ && (mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink) && d.size > 0 && d[0] == 0x43)
        flags_.ack_plink = true;
      break;
    case 0x06:
      flags_.timeout = true;
      break;
    case 0x08:
      flags_.access_denied = true;
      break;
    case 0x0F:
      flags_.exit = true;
      break;
    case 0x25:
      flags_.download_retry = true;
      break;
    case 0x3C:
      handle_3c(d);
      break;
    case 0x3F:
      if (download_mode_)
        handle_3f(d);
      break;
    case 0xA5:
      if (process_normal)
        handle_a5(d, now);
      break;
    case 0xA7:
      if (process_normal)
        handle_a7(d, now);
      break;
    case 0xAB:
      if (process_ab)
        handle_ab(d, now);
      break;
    case 0xB0:
      if (process_normal)
        handle_b0(d, now);
      break;
    case 0xF4:
      if (process_normal)
        handle_f4(d, now);
      break;
    default:
      break;  // STUB or DROP rows of D2 section 1.2: acknowledged by the scheduler, decoded by nobody
  }
  flush_panel_events(now);
}

void PanelDecoder::on_wait_frame(ByteView frame, ms_t now, MasterMode as_mode) {
  if (frame.size < 4)
    return;
  st_.note_frame(now);
  const uint8_t type = frame[1];
  if (download_mode_ || !master_mode_running(as_mode) || (type != 0xA5 && type != 0xB0))
    return;
  // The partition logic reads the mode (the alarm bit acts only outside PowerLink, and a B0
  // keep-alive turns Standard Plus into PowerLink). It is read as the mode the wait began
  // from, and the wait's own mode is put back before anyone else looks.
  const MasterMode wait = st_.mode();
  st_.set_mode(as_mode);
  const ByteView d(frame.data + 2, frame.size > 4 ? frame.size - 4 : 0);
  if (type == 0xA5)
    handle_a5(d, now);
  else
    handle_b0(d, now);
  st_.set_mode(wait);
  flush_panel_events(now);
  flags_ = Flags();
}

void PanelDecoder::tick(ms_t now) {
  (void) st_.tick(now);
  if (img_.active && now - img_.last_at >= kImageTransferTimeoutMs) {
    now_stop_ = now;
    image_stop();
  }
}

// ---------------------------------------------------------------------------- panel events

void PanelDecoder::add_panel_event(int name, int code) {
  // A status event equal to the last one queued is not queued again (py_visonic_protocol_base.py:271-279).
  if (last_event_have_ && last_event_.name == name && last_event_.code == code)
    return;
  last_event_have_ = true;
  last_event_.name = static_cast<int16_t>(name);
  last_event_.code = static_cast<int16_t>(code);
  if (pending_count_ < sizeof(pending_) / sizeof(pending_[0]))
    pending_[pending_count_++] = last_event_;
}

void PanelDecoder::flush_panel_events(ms_t now) {
  for (size_t i = 0; i < pending_count_; i++) {
    DecodeEvent ev;
    ev.kind = DecodeEventKind::kPanelUpdate;
    ev.name = pending_[i].name;
    ev.code = pending_[i].code;
    ev.at = now;
    st_.push(ev);
  }
  pending_count_ = 0;
}

void PanelDecoder::process_event(uint8_t zone, int event, ms_t now) {
  add_panel_event(zone, event);
  const ZoneState *z = zone >= 1 ? st_.zone(zone) : nullptr;
  st_.update_panel_state(event, z != nullptr ? zone : 0, now);
  // Force arm, and the disarm after it, read the bypass list again (py_visonic_message_handling.py:573-579).
  if (event == 0x59 || (force_arm_ && event == 0x55)) {
    force_arm_ = event == 0x59;
    flags_.bypass_wanted = true;
    flags_.b0_bypass_wanted = true;
    flags_.bypasstat_wanted = true;
  }
}

// ---------------------------------------------------------------------------- zones

void PanelDecoder::zone_notify(size_t key, ZoneCond cond, ms_t now) {
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kZoneChange;
  ev.zone = static_cast<uint8_t>(key + 1);
  ev.cond = cond;
  ev.at = now;
  st_.push(ev);
}

void PanelDecoder::apply(size_t key, Fn fn, bool value, ms_t now) {
  ZoneState *z = st_.zone_rw(key + 1);
  if (z == nullptr || !z->present)
    return;
  const Tri tri = value ? Tri::kTrue : Tri::kFalse;
  switch (fn) {
    case Fn::kStatus:
      if (z->open != tri) {
        z->open = tri;
        zone_notify(key, ZoneCond::kState, now);
      }
      break;
    case Fn::kBattery:
      if (z->low_battery != value) {
        z->low_battery = value;
        zone_notify(key, ZoneCond::kBattery, now);
      }
      break;
    case Fn::kTamper:
      if (z->tamper != value) {
        z->tamper = value;
        zone_notify(key, value ? ZoneCond::kTamper : ZoneCond::kRestore, now);
      }
      break;
    case Fn::kZtrip:
      if (z->zone_trip != value) {
        z->zone_trip = value;
        zone_notify(key, ZoneCond::kState, now);
      }
      break;
    case Fn::kZtamper:
      if (z->zone_tamper != value) {
        z->zone_tamper = value;
        zone_notify(key, value ? ZoneCond::kTamper : ZoneCond::kRestore, now);
      }
      break;
    case Fn::kBypass:
      if (z->bypass != value) {
        z->bypass = value;
        zone_notify(key, value ? ZoneCond::kBypass : ZoneCond::kArmed, now);
      }
      break;
    case Fn::kTrigger:
      // A one second debounce (py_sensor.py:202-213).
      if (value && (!z->trigger_seen || now - z->last_trigger >= 1000)) {
        z->triggered = static_cast<uint8_t>((z->triggered + 1) % 100);
        z->last_trigger = now;
        z->trigger_seen = true;
        zone_notify(key, ZoneCond::kTrigger, now);
      }
      break;
    case Fn::kMissing:
      if (z->missing != tri) {
        z->missing = tri;
        zone_notify(key, ZoneCond::kState, now);
      }
      break;
    case Fn::kInactive:
      if (z->inactive != tri) {
        z->inactive = tri;
        zone_notify(key, ZoneCond::kState, now);
      }
      break;
    case Fn::kOneWay:
      if (z->one_way != tri) {
        z->one_way = tri;
        zone_notify(key, ZoneCond::kState, now);
      }
      break;
  }
  st_.touch();
}

// _do_sensor_update (py_visonic_message_base.py:64-76): bits for zones start+1 to end.
void PanelDecoder::sensor_bits(ByteView data, Fn fn, size_t start, size_t end, ms_t now) {
  const size_t end_min = end < kPanelZones ? end : kPanelZones;
  if (end_min <= start)
    return;
  const size_t bytes = 1 + (end_min - start - 1) / 8;
  if (data.size < bytes)
    return;
  const uint32_t val = le32(data, 0);
  for (size_t i = start; i < end_min; i++)
    apply(i, fn, ((val >> (i - start)) & 1u) != 0, now);
}

bool PanelDecoder::update_sensor(size_t key, ms_t now) {
  if (!set_.have)
    return false;
  ZoneState *z = st_.zone_rw(key + 1);
  const bool enrolled = ((set_.enrolled[key / 8] >> (key % 8)) & 1u) != 0;
  if (!enrolled) {
    if (z->present) {
      DecodeEvent ev;
      ev.kind = DecodeEventKind::kZoneRemoved;
      ev.zone = static_cast<uint8_t>(key + 1);
      ev.at = now;
      st_.push(ev);
      *z = ZoneState();
      return true;
    }
    return false;
  }
  bool created = false;
  bool updated = false;
  if (!z->present) {
    *z = ZoneState();
    z->present = true;
    created = true;
  }
  const uint8_t name = set_.zone_name[key] & 0x1F;
  if (created || z->name_ref != name) {
    updated = true;
    z->name_ref = name;
  }
  if (created || z->device_type != set_.device_type[key]) {
    updated = true;
    z->device_type = set_.device_type[key];
  }
  if (created || z->zone_type != set_.zone_type[key]) {
    updated = true;
    z->zone_type = set_.zone_type[key];
  }
  const bool push_enrolled = !z->enrolled;
  z->enrolled = true;
  if (created) {
    DecodeEvent ev;
    ev.kind = DecodeEventKind::kZoneCreated;
    ev.zone = static_cast<uint8_t>(key + 1);
    ev.at = now;
    st_.push(ev);
  }
  if (push_enrolled)
    zone_notify(key, ZoneCond::kEnrolled, now);
  else if (updated)
    zone_notify(key, ZoneCond::kState, now);
  st_.touch();
  return push_enrolled || updated;
}

bool PanelDecoder::update_all_sensors(ms_t now) {
  if (!eprom_done_)
    return false;  // mandatory data comes from the download (py_visonic_devices.py:714-740)
  bool any = false;
  for (size_t i = 0; i < kPanelZones; i++)
    any = update_sensor(i, now) || any;
  return any;
}

void PanelDecoder::zone_event(uint8_t device, uint8_t event_type, ms_t now) {
  const size_t key = static_cast<size_t>(device) - 1;
  if (device == 0 || key >= kPanelZones)
    return;
  const ZoneState *z = st_.zone(device);
  if (z == nullptr && event_type > 0)
    (void) update_sensor(key, now);
  if (st_.zone(device) == nullptr)
    return;
  switch (event_type) {  // pmZoneEventAction (py_sensor_types.py:47-69)
    case 1:
    case 8:
    case 17:
      apply(key, Fn::kTamper, true, now);
      break;
    case 2:
    case 18:
      apply(key, Fn::kTamper, false, now);
      break;
    case 3:
      apply(key, Fn::kStatus, true, now);
      break;
    case 4:
      apply(key, Fn::kStatus, false, now);
      break;
    case 5:
      trig_diag_.zone_events++;
      apply(key, Fn::kTrigger, true, now);
      break;
    case 13:
    case 19:
      apply(key, Fn::kBattery, true, now);
      break;
    default:
      break;  // a problem text or a push only: nothing a reader sees
  }
}

// ---------------------------------------------------------------------------- A-series

void PanelDecoder::handle_a5(ByteView d, ms_t now) {
  if (d.size < 10)
    return;
  const bool sensors = st_.zone_count() > 0;
  switch (d[1]) {
    case 1:
      if (sensors) {
        sensor_bits(d.skip(2).first(4), Fn::kZtrip, 0, 32, now);
        sensor_bits(d.skip(6).first(4), Fn::kZtamper, 0, 32, now);
      }
      break;
    case 2:
      if (sensors) {
        if (st_.mode() != MasterMode::kPowerlink)
          flags_.status_seen = true;
        sensor_bits(d.skip(2).first(4), Fn::kStatus, 0, 32, now);
        sensor_bits(d.skip(6).first(4), Fn::kBattery, 0, 32, now);
      }
      break;
    case 3:
      if (sensors)
        sensor_bits(d.skip(6).first(4), Fn::kTamper, 0, 32, now);
      break;
    case 4: {
      if (st_.mode() != MasterMode::kPowerlink)
        flags_.status_seen = true;
      const uint8_t status = static_cast<uint8_t>(d[2] & 0x1F);
      const uint8_t flags = d[3];
      const uint8_t device = d[4];
      const uint8_t event_type = d[5];
      const PartitionStatus old = st_.status();
      const int event = st_.update_partition(status, flags, now);
      st_.partition_rw().alarm_flag = (flags & 0x80) != 0;  // fixm (review 2 F6)
      st_.stamp_state(now);
      if (event >= 0)
        add_panel_event(0, event);
      if (st_.status() == PartitionStatus::kDisarmed && old != PartitionStatus::kDisarmed) {
        flags_.bypass_wanted = true;
        flags_.bypasstat_wanted = true;
      }
      if ((flags & 0x20) != 0 && event_type > 0 && device != 0xFF)
        zone_event(device, event_type, now);
      break;
    }
    case 6: {
      const uint32_t val = le32(d, 2);
      if (val != enrolled_old_) {
        enrolled_old_ = val;
        bool changed = false;
        for (size_t i = 0; i < 4; i++) {
          changed = changed || set_.enrolled[i] != d[2 + i];
          set_.enrolled[i] = d[2 + i];
        }
        (void) changed;
        (void) update_all_sensors(now);
      }
      sensor_bits(d.skip(6).first(4), Fn::kBypass, 0, 32, now);
      break;
    }
    default:
      break;
  }
}

void PanelDecoder::handle_a7(ByteView d, ms_t now) {
  if (d.size < 2)
    return;
  const uint8_t count = d[0];
  if (count == 0xFF) {
    // A7 FF is a periodic replay of an old report (about every 55 s, same counter), not a live
    // event: pyvisonic calls its timing "all wrong" (py_visonic_message_handling.py:656-662) and
    // drops it when partitions are in use. Real events on a PowerMaster come in count 1-4 frames.
    // Queue nothing and change no state: passing it on showed a stale "Zone 32: Bypass" in Home
    // Assistant at every arm and disarm, and a replayed alarm code could have set the siren.
    return;
  }
  if (count > 4)
    return;
  for (size_t i = 0; i < count && 3 + 2 * i < d.size; i++)
    process_event(d[2 + 2 * i], d[3 + 2 * i], now);
}

void PanelDecoder::handle_ab(ByteView d, ms_t now) {
  (void) now;
  if (d.size < 3)
    return;
  flags_.ab_seen = true;
  const uint8_t sub = d[0];
  const MasterMode mode = st_.mode();
  if (sub == 0x03) {
    if (mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink) {
      flags_.panel_keepalive = true;
      if (mode == MasterMode::kStandardPlus) {
        st_.set_mode(MasterMode::kPowerlink);
        flags_.powerlink_now = true;
      }
    } else {
      flags_.keepalive_unexpected = true;
    }
  } else if (sub == 0x0A && d[2] == 0x01) {
    if (mode != MasterMode::kPowerlink)
      flags_.enrol_request = true;
  }
}

// ---------------------------------------------------------------------------- 3C, 3F

void PanelDecoder::handle_3c(ByteView d) {
  if (got_panel_details_ || d.size < 6)
    return;
  panel_type_ = d[5];
  panel_revision_ = d[4];
  got_panel_details_ = true;
  flags_.panel_details = true;
}

void PanelDecoder::handle_3f(ByteView d) {
  if (st_.mode() != MasterMode::kDownload || d.size < 3)
    return;
  const uint16_t addr = static_cast<uint16_t>(d[0] | (d[1] << 8));
  const uint8_t len = d[2];
  if (static_cast<size_t>(len) != d.size - 3)
    return;
  for (size_t i = 0; i < kEpromBlocks; i++) {
    if (kPm30EpromBlocks[i].addr == addr && kPm30EpromBlocks[i].len == len) {
      store_eprom(addr, d.skip(3));
      if (addr == kPartitionBlock)
        ep_partitions_ = eprom_partitions(d.skip(3), zone_cap_);
      blocks_have_ |= 1ull << i;
      last_block_ = static_cast<int8_t>(i);
      flags_.block_good = true;
      return;
    }
  }
  // Start-up download: a read that is not on the list (pyvisonic's PowerMaster list does not
  // read 257-259) still gives the delays when it holds them. Nothing else is taken from it,
  // and it counts as no block.
  const uint32_t end = static_cast<uint32_t>(addr) + len;
  if (addr <= 259 && end >= 258) {
    for (uint32_t a = addr < 257 ? 257 : addr; a < end && a <= 259; a++)
      ep_delays_[a - 257] = d[3 + (a - addr)];
  }
}

// ---------------------------------------------------------------------------- B0

void PanelDecoder::update_partition_status(uint8_t status, uint8_t flags, uint8_t status2, ms_t now) {
  // py_visonic_message_base.py:183-218: bit 7 of the flags marks the partition valid.
  if ((flags & 0x80) == 0)
    return;
  const uint8_t s = static_cast<uint8_t>((status & 0x0F) | ((status2 << 4) & 0x10));
  const PartitionStatus old = st_.status();
  const int event = st_.update_partition(s, static_cast<uint8_t>(flags & 0x7F), now);
  st_.stamp_state(now);
  if (event >= 0)
    add_panel_event(0, event);
  if (st_.status() == PartitionStatus::kDisarmed && old != PartitionStatus::kDisarmed) {
    flags_.bypass_wanted = true;
    flags_.b0_bypass_wanted = true;
  }
}

void PanelDecoder::decode_24(ByteView panel, ByteView date, ByteView part, ms_t now) {
  PartitionState &p = st_.partition_rw();
  const uint8_t control = panel.size > 4 ? panel[4] : 0;
  p.battery_trouble = (control & 0x02) != 0;
  p.tamper = (control & 0x40) != 0;
  p.communication_trouble = (control & 0x20) != 0;
  st_.touch();
  if (!date_valid(date))
    return;  // pyvisonic raises building the date and drops the rest (D2 section 7, H14)
  flags_.panel_time_valid = true;
  for (size_t i = 0; i < 6; i++)
    flags_.panel_time[i] = date[i];
  if (part.size >= 4)
    update_partition_status(part[0], part[1], part[2], now);
  flags_.panel_state_24 = true;
}

void PanelDecoder::decode_4b(size_t key, ByteView data, ms_t now) {
  // py_visonic_message_b0_chunk.py:367-414. No committed trace carries a 4B record.
  if (key >= kPanelZones || data.size < 5)
    return;
  const ZoneState *z = st_.zone(key + 1);
  if (z == nullptr)
    return;
  // The record is each zone's LAST event, and the panel sends the whole table whenever any
  // zone has a new one. Act on a record only when its time stamp is newer than the last one
  // seen for that zone (py_visonic_message_b0_chunk.py:396, status_log). 20 Dec 2026: without
  // this every motion zone whose last event was a trigger fired on every frame. The first
  // record of a zone after a boot is the baseline: it says nothing about now.
  // With a trusted wall clock and the panel's offset from it measured (pyvisonic's first rule)
  // a record acts when its stamp is the panel's time now, within k4bFreshS, and newer than the
  // zone's last one. Without one,
  // only a newer stamp than a non-zero baseline (its second rule): the first record after a
  // boot, or after a zero stamp, says nothing about now (20 Dec 2026: five zones fired at
  // once after a reboot).
  const uint32_t stamp = le32(data, 0);
  const uint8_t code = data[4];
  if (stamp != last_4b_stamp_[key] && rec_pending_.rec_n < TriggerDiag::kRecs) {
    const uint8_t r = rec_pending_.rec_n++;
    rec_pending_.rec_zone[r] = static_cast<uint8_t>(key + 1);
    rec_pending_.rec_code[r] = code;
    rec_pending_.rec_prev[r] = last_4b_stamp_[key];
    rec_pending_.rec_stamp[r] = stamp;
  }
  const bool seen = last_4b_seen_[key] && last_4b_stamp_[key] != 0;
  const bool newer = stamp > last_4b_stamp_[key];
  bool act = false;
  if (wall_.valid && panel_offset_known_) {
    // The panel's own clock now: a panel whose clock is minutes off still acts (Dec 2026 review).
    const int64_t panel_now = wall_.unix_s + wall_.local_offset_s - panel_offset_s_;
    const int64_t diff = static_cast<int64_t>(stamp) - panel_now;
    act = newer && (diff < 0 ? -diff : diff) <= k4bFreshS;
  } else {
    act = seen && newer;
  }
  // Code 0 ("not a zone") carries no event: live, each message holds a second 4B chunk of code 0
  // records stamped 1 Jan 2000, which flipped every zone's stamp back and made the real one look
  // new on the next message. Such a record never moves the stamp.
  if (code != 0 && (!last_4b_seen_[key] || newer || code == 4)) {
    last_4b_stamp_[key] = stamp;
    last_4b_seen_[key] = true;
  }
  if (!act)
    return;
  if (code == 1)
    apply(key, Fn::kStatus, true, now);
  else if (code == 2)
    apply(key, Fn::kStatus, false, now);
  else if (code == 3) {
    trig_diag_.last_events++;
    apply(key, Fn::kTrigger, true, now);
  }
}

void PanelDecoder::process_chunk(uint8_t msg_type, uint8_t sub, uint8_t datasize, uint8_t index, ByteView data, ms_t now) {
  const size_t len = data.size;
  if (sub != kSubLastEvent)
    sub_4b_count_ = 0;  // py_visonic_message_b0_chunk.py:530-532
  if (sub == kSubState1 && datasize == kRawByte && index == kIndexMixed) {
    // S3 (safety-gates.md): how many partitions are in use is the number of 4-byte records
    // whose flags mark them valid (bit 7, py_visonic_message_base.py:183-218). pyvisonic's own
    // 29-byte example has count byte 03 with records 87 87 07: two in use. Only the first
    // record drives the state; the count gates panel config. None valid: the count stays.
    const auto note_partitions = [&](size_t first, size_t records) {
      uint8_t n = 0;
      for (size_t r = 0; r < records; r++)
        n = static_cast<uint8_t>(n + ((data[first + 4 * r + 1] & 0x80) != 0 ? 1 : 0));
      if (n != 0)
        st_.note_partitions_b0(n);
    };
    if (len == 21 && data[16] == 1) {
      note_partitions(17, 1);
      decode_24(data.first(8), data.skip(8).first(6), data.skip(17).first(4), now);
    } else if (len == 28) {
      note_partitions(16, 3);
      decode_24(data.first(8), data.skip(8).first(6), data.skip(16).first(4), now);  // three partitions, the first kept
    } else if (len == 29 && data[16] >= 1) {
      note_partitions(17, 3);
      decode_24(data.first(8), data.skip(8).first(6), data.skip(17).first(4), now);  // count clamped (D2 section 7)
    }
    return;  // length 20: STUB (D2 section 1.3)
  }
  if (sub == kSubState3 && datasize == kRawFiveByte && index == kIndexMixed && len == 6) {
    // Panic, fire and emergency from the panel (py_visonic_message_b0_chunk.py:619-650), only
    // when data[0] is the PANIC_PANEL event (:639): other events carry other values in data[4].
    int event = -1;
    if (data[0] != 0x0C)
      return;
    if (data[4] == 0x06)
      event = 0x0C;
    else if (data[4] == 0x0F)
      event = 0x20;
    else if (data[4] == 0x10)
      event = 0x23;
    if (event >= 0)
      st_.update_panel_state(event, 0, now);
    return;
  }
  if (datasize == kRawBits && index == kIndexZone) {
    const size_t zone_len = len * 8;
    switch (sub) {
      case kSubTriggered: {
        sensor_bits(data.first(4), Fn::kTrigger, 0, 32, now);
        uint64_t bits = le32(data, 0);
        if (zone_len >= 33) {
          sensor_bits(data.skip(4).first(4), Fn::kTrigger, 32, zone_len, now);
          bits |= static_cast<uint64_t>(le32(data, 4)) << 32;
        }
        if (bits != trig_diag_.bits)
          trig_diag_.prev_bits = trig_diag_.bits;
        trig_diag_.bits = bits;
        trig_diag_.len = static_cast<uint8_t>(len);
        trig_diag_.bitmap_frames++;
        for (size_t i = 0; i < kPanelZones; i++) {
          const ZoneState *z = st_.zone(i + 1);
          if (((bits >> i) & 1u) != 0 && z != nullptr)
            st_.update_panel_state(zone_type_event(z->zone_type), static_cast<uint8_t>(i + 1), now);
        }
        return;
      }
      case kSubOpenClose:
      case kSubBypass: {
        const Fn fn = sub == kSubOpenClose ? Fn::kStatus : Fn::kBypass;
        sensor_bits(data.first(4), fn, 0, 32, now);
        if (zone_len >= 33)
          sensor_bits(data.skip(4).first(4), fn, 32, zone_len, now);
        return;
      }
      case kSubEnrol: {
        for (size_t i = 0; i < len && i < sizeof(set_.enrolled); i++)
          set_.enrolled[i] = data[i];
        (void) update_all_sensors(now);
        return;
      }
      case kSubMissing:
      case kSubInactive:
      case kSubOneWay: {
        const Fn fn = sub == kSubMissing ? Fn::kMissing : sub == kSubInactive ? Fn::kInactive : Fn::kOneWay;
        sensor_bits(data.first(4), fn, 0, 32, now);
        if (zone_len >= 33)
          sensor_bits(data.skip(4).first(4), fn, 32, zone_len, now);
        return;
      }
      default:
        return;
    }
  }
  if (datasize == kRawByte && index == kIndexZone) {
    uint8_t *dst = nullptr;
    if (sub == kSubDeviceTypes)
      dst = set_.device_type;
    else if (sub == kSubZoneNames)
      dst = set_.zone_name;
    else if (sub == kSubZoneTypes)
      dst = set_.zone_type;
    if (dst != nullptr) {
      for (size_t i = 0; i < len && i < kPanelZones; i++)
        dst[i] = data[i];
      if (sub == kSubZoneNames)
        names_len_ = len;
      else if (sub == kSubZoneTypes)
        types_len_ = len;
      (void) update_all_sensors(now);
    }
    return;
  }
  if ((sub == kSubAskMe1 || sub == kSubAskMe2) && datasize == kRawByte && index == kIndexMixed) {
    flags_.ask_me = true;
    for (size_t i = 0; i < len && flags_.ask_me_count < sizeof(flags_.ask_me_tags); i++)
      flags_.ask_me_tags[flags_.ask_me_count++] = data[i];
    return;
  }
  if (sub == kSubLastEvent && datasize == kRawFiveByte && index == kIndexZone && len % 5 == 0) {
    // Paged by message type (py_visonic_message_b0_chunk.py:863-894): a type 2 page holds zones
    // 1..N (36 on a PowerMaster-30), the type 3 page after it zones N+1.. (37 to 64). A type 3
    // page with no type 2 before it starts at zone 1 (PowerMaster-10). Other types are not used.
    size_t first = 0;
    if (msg_type == 2) {
      if (sub_4b_count_ != 0)
        return;
      sub_4b_count_ = len / 5;
    } else if (msg_type == 3) {
      first = sub_4b_count_;
      sub_4b_count_ = 0;
    } else {
      return;
    }
    rec_pending_.rec_n = 0;
    for (size_t i = 0; i < len / 5; i++)
      decode_4b(first + i, data.skip(5 * i).first(5), now);
    if (rec_pending_.rec_n > 0) {
      for (uint8_t r = 0; r < rec_pending_.rec_n; r++) {
        trig_diag_.rec_zone[r] = rec_pending_.rec_zone[r];
        trig_diag_.rec_code[r] = rec_pending_.rec_code[r];
        trig_diag_.rec_prev[r] = rec_pending_.rec_prev[r];
        trig_diag_.rec_stamp[r] = rec_pending_.rec_stamp[r];
      }
      trig_diag_.rec_n = rec_pending_.rec_n;
      trig_diag_.rec_local_now = wall_.valid ? wall_.unix_s + wall_.local_offset_s : 0;
    }
  }
}

void PanelDecoder::handle_b0(ByteView d, ms_t now) {
  flags_.b0_seen = true;
  if (d.size < 3)
    return;
  const uint8_t msg_type = d[0];
  const uint8_t sub = d[1];
  if (d.size != static_cast<size_t>(d[2]) + 4u)
    return;  // the length byte does not fit the frame (py_visonic_message_handling.py:866-869)
  if (sub == kSubInvalid) {
    // Pairs of (command, message): command 0x0D asks for that sub-type again; 2 and 4 are
    // remembered for the sequencer (py_visonic_message_handling.py:902-918).
    const size_t len = d[2];
    if (len % 2 == 0) {
      for (size_t i = 0; i + 1 < len && 4 + i < d.size; i += 2) {
        const uint8_t command = d[3 + i], message = d[4 + i];
        if (command == 0x0D && chunky_subtype(message) && flags_.retry_tag_count < sizeof(flags_.retry_tags))
          flags_.retry_tags[flags_.retry_tag_count++] = message;
        else if (command == 2 || command == 4)
          flags_.b0_invalid = command;
      }
    }
    return;
  }
  if (sub == kSubPanelState2) {
    if (d.size >= 13 && (d[2] == 11 || d[2] == 15))
      update_partition_status(d[11], d[12], 0, now);
    return;
  }
  if (!chunky_subtype(sub))
    return;
  // pyvisonic's chunk walk (py_visonic_message_handling.py:802-847) over d without the counter
  // and the 43. A chunk starts with FF, or anything in a type 2 page. The message is used only
  // when the chunks end exactly where its length byte says.
  const ByteView body = d.first(d.size - 2);
  size_t at = 3;
  size_t found = 0;
  while (at + 3 < body.size && (body[at] == 0xFF || msg_type == 2)) {
    const size_t length = body[at + 3];
    if (at + 4 + length > body.size)
      break;
    at += 4 + length;
    found++;
  }
  if (at - 2 != d[2] || found == 0)
    return;
  at = 3;
  for (size_t i = 0; i < found; i++) {
    const uint8_t datasize = body[at + 1];
    const uint8_t index = body[at + 2];
    const size_t length = body[at + 3];
    process_chunk(msg_type, sub, datasize, index, body.skip(at + 4).first(length), now);
    at += 4 + length;
  }
}

// ---------------------------------------------------------------------------- F4 images

void PanelDecoder::image_event(ImageState state, bool finished, uint8_t zone, bool zone_known, ms_t now) {
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kImageUpdate;
  ev.image = state;
  ev.finished = finished;
  ev.zone = zone;
  ev.zone_known = zone_known;
  ev.at = now;
  st_.push(ev);
}

void PanelDecoder::image_ack(uint8_t zone, uint8_t uid, uint8_t id, uint8_t status) {
  flags_.image_ack_due = true;
  flags_.image_ack_last = img_.last;
  flags_.image_ack_zone = zone;
  flags_.image_ack_uid = uid;
  flags_.image_ack_id = id;
  flags_.image_ack_status = status;
}

void PanelDecoder::image_stop() {
  if (img_.active && sink_ != nullptr)
    sink_->file_dropped(img_.slot, now_stop_);
  activity_known_ = false;
  img_.active = false;
  img_.done = false;
  std::memset(attempts_, 0, sizeof(attempts_));
}

void PanelDecoder::handle_f4(ByteView d, ms_t now) {
  if (d.size < 4)
    return;
  const uint8_t msgtype = d[0];
  const uint8_t sequence = d[2];
  const uint8_t datalen = d[3];
  if (msgtype == 0x03) {
    if (d.size < 17)
      return;
    const uint8_t zone = static_cast<uint8_t>(10 * (d[5] / 16) + d[5] % 16);
    if (img_.active && img_.have > 0) {
      // A new header while a file is half built: drop it and carry on (py_visonic_message_handling.py:1038-1045).
      degraded_ = true;
      img_.active = false;
      if (sink_ != nullptr)
        sink_->file_dropped(img_.slot, now);
      image_event(ImageState::kDegraded, false, zone, true, now);
    }
    if (sink_ != nullptr && zone >= 1 && st_.zone(zone) != nullptr)
      sink_->header(zone, d[5], d[6], d[7], d[14], now);
    const bool asked = zone >= 1 && zone <= kPanelZones && (((zones_asked_ >> (zone - 1)) & 1u) != 0 || every_capture_);
    if (zone >= 1 && st_.zone(zone) != nullptr) {
      if (img_.active || !asked) {
        image_ignore_ = true;
      } else {
        const uint16_t size = static_cast<uint16_t>(d[12] | (d[13] << 8));
        // A file larger than a slot is read past like one with no slot free: ignored, it got
        // no acknowledgement and the panel sent it again for ever.
        const bool fits = size <= kCaptureSlotBytes;
        img_.active = true;
        img_.done = false;
        img_.zone = zone;
        img_.uid = d[6];
        img_.id = d[7];
        img_.last = d[11] == 1;
        img_.size = size;
        img_.have = 0;
        img_.total = d[14];
        img_.crc[0] = d[15];
        img_.crc[1] = d[16];
        img_.next_seq = static_cast<uint8_t>(sequence + 0x10);
        // The next slot in turn that nobody else still reads. F6: none, and the file is still
        // read, past the arena, with a running CRC, and acknowledged on time. It is lost for
        // the cloud and Home Assistant; the panel is never held (film-streaming.md section 7).
        bool found = fits && sink_ == nullptr;
        uint8_t picked = next_slot_;
        if (fits && sink_ != nullptr && sink_->pick_slot(next_slot_, now, &picked)) {
          next_slot_ = picked;
          found = true;
        }
        img_.skip = !found;
        img_.run_crc = 0;
        if (found) {
          img_.slot = next_slot_;
          next_slot_ = static_cast<uint8_t>((next_slot_ + 1) % kCaptureSlots);
          if (sink_ != nullptr)
            sink_->file_started(img_.slot, now);
        } else {
          img_.slot = kNoSlot;
        }
        img_.last_at = now;
        activity_known_ = true;
        activity_at_ = now;
        image_ignore_ = false;
      }
    }
    return;
  }
  if (msgtype != 0x05 || image_ignore_ || !img_.active)
    return;
  img_.last_at = now;
  activity_known_ = true;
  activity_at_ = now;
  const ByteView chunk = d.skip(4).first(datalen);
  bool in_sequence = false;
  if (sequence == img_.next_seq && img_.have + chunk.size <= img_.size) {
    if (img_.skip)
      img_.run_crc = f4_crc_step(img_.run_crc, chunk);
    else
      std::memcpy(slot_data(img_.slot) + img_.have, chunk.data, chunk.size);
    img_.have = static_cast<uint16_t>(img_.have + chunk.size);
    img_.next_seq = static_cast<uint8_t>(img_.next_seq + 0x10);
    in_sequence = true;
  }
  if (!in_sequence) {
    // Out of sequence: the file is refused and the panel sends it again.
    image_ack(img_.zone, img_.uid, img_.id, 1);
    img_.active = false;
    if (sink_ != nullptr)
      sink_->file_dropped(img_.slot, now);
    return;
  }
  if (img_.have != img_.size)
    return;
  // The file is complete.
  img_.active = false;
  const uint8_t zone = img_.zone;
  if (img_.skip) {
    finish_skipped(now);
    return;
  }
  const ByteView file(slot_data(img_.slot), img_.size);
  uint8_t &tries = attempts_[zone - 1][img_.id < 12 ? img_.id : 11];
  tries = static_cast<uint8_t>(tries + 1);
  uint8_t crc[2];
  f4_crc(file, crc);
  const bool crc_ok = crc[0] == img_.crc[0] && crc[1] == img_.crc[1];
  const bool audio = img_.id == 0 || is_wav(file);
  // The sink hears of the file once its fate is known (every return below).
  bool told = false;
  const auto tell = [&](bool kept) {
    if (sink_ == nullptr || told)
      return;
    told = true;
    if (kept)
      sink_->file_ready(img_.slot, img_.size, audio, img_.last, now);
    else
      sink_->file_dropped(img_.slot, now);
  };
  if (!crc_ok) {
    if (tries < kImageMaxAttempts) {
      tell(false);
      image_event(ImageState::kDelayed, false, zone, true, now);
      image_ack(zone, img_.uid, img_.id, 1);
      return;
    }
    if (!audio) {
      tell(false);
      image_ack(zone, img_.uid, img_.id, 0);
      if (img_.last) {
        image_stop();
        image_event(ImageState::kFailed, true, zone, true, now);
      } else {
        degraded_ = true;
        image_event(ImageState::kDegraded, false, zone, true, now);
      }
      return;
    }
    image_event(ImageState::kDegraded, false, zone, true, now);
    degraded_ = true;
  }
  bool keep = audio;
  if (!audio) {
    unsigned w = 0, h = 0;
    if (jpeg_size(file, &w, &h)) {
      keep = w <= 1024 && h <= 768;
    } else {
      image_event(ImageState::kDegraded, false, zone, true, now);
      degraded_ = true;
    }
  }
  ZoneState *z = st_.zone_rw(zone);
  tell(z != nullptr && z->present && keep);
  if (z != nullptr && z->present && keep) {
    uint8_t digest[32];
    Sha256 sha;
    sha.update(file);
    sha.finish(digest);
    z->has_image = true;
    z->image_audio = audio;
    z->image_len = img_.size;
    std::memcpy(z->image_sha, digest, sizeof(z->image_sha));
    z->image_slot = img_.slot;
    zone_notify(static_cast<size_t>(zone - 1), ZoneCond::kCamera, now);
  }
  image_ack(zone, img_.uid, img_.id, 0);
  if (img_.last) {
    image_event(degraded_ ? ImageState::kDegraded : ImageState::kSuccess, true, zone, true, now);
    image_stop();
  }
}

// F6: a file read past the arena is complete. A bad copy is refused as a kept one would be
// (the panel sends it again); a good one, or the last bad copy, is acknowledged good at once.
void PanelDecoder::finish_skipped(ms_t now) {
  const uint8_t zone = img_.zone;
  uint8_t &tries = attempts_[zone - 1][img_.id < 12 ? img_.id : 11];
  tries = static_cast<uint8_t>(tries + 1);
  const bool crc_ok = static_cast<uint8_t>(img_.run_crc & 0xFF) == img_.crc[0] && static_cast<uint8_t>(img_.run_crc >> 8) == img_.crc[1];
  if (!crc_ok && tries < kImageMaxAttempts) {
    image_event(ImageState::kDelayed, false, zone, true, now);
    image_ack(zone, img_.uid, img_.id, 1);
    return;
  }
  if (crc_ok && sink_ != nullptr)
    sink_->file_skipped(img_.id, img_.id == 0, img_.last, now);
  if (!crc_ok)
    degraded_ = true;
  image_ack(zone, img_.uid, img_.id, 0);
  if (img_.last) {
    image_event(degraded_ ? ImageState::kDegraded : ImageState::kSuccess, true, zone, true, now);
    image_stop();
  }
}

}  // namespace vcore

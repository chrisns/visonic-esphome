// The config engine's rig (vt_cfg_rig.h). The panel double follows the reference's
// tests/panel_config/fake_panel.py: same frames, same knobs.
#include "vt_cfg_rig.h"

#include <cstring>
#include <new>

#include "vc_panel_msg.h"

namespace vt {

using vcore::ByteView;
using vcore::MapAccess;
using vcore::MapKind;
using vcore::MapSetting;
using vcore::ms_t;
using vcore::PanelMap;
using vcore::Result;

namespace {

// The double reaches every address of the map, secrets among them: it is the panel.
const vcore::SecretPass kPass = vcore::SecretGate::grant(vcore::SecretGate::Reason::kTableCheck);

const uint8_t kAck[] = {0x0D, 0x02, 0xFD, 0x0A};
const uint8_t kAckPl[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
const uint8_t kDenied[] = {0x0D, 0x08, 0xF7, 0x0A};
const uint8_t kExit[] = {0x0D, 0x0F, 0xF0, 0x0A};
const uint8_t kStatus[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x44, 0x00, 0x00, 0x20, 0x01, 0x00, 0x00, 0x43, 0xAE, 0x0A};
const uint8_t kB024[] = {0x0D, 0xB0, 0x03, 0x24, 0x1A, 0xFF, 0x08, 0xFF, 0x15, 0x04, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00,
                         0x1B, 0x05, 0x14, 0x10, 0x0C, 0x1A, 0x14, 0x04, 0x01, 0x07, 0x84, 0x00, 0x00, 0xCB, 0x43, 0xAF, 0x0A};
constexpr uint8_t kNoiseByte = 0xEE;  // fake_panel.py NOISE_BYTE

PanelMap pm30() { return PanelMap::find(8, 63).value; }

struct ScalarRoute {
  uint16_t index;
  uint16_t addr;
};
struct TableRoute {
  uint16_t table;
  uint16_t element;
  uint16_t addr;
};
ScalarRoute g_scalars[256];
size_t g_scalar_count = 0;
TableRoute g_tables[4096];
size_t g_table_count = 0;
bool g_routes_built = false;

void add_table(uint16_t table, uint16_t element, uint16_t addr) {
  for (size_t i = 0; i < g_table_count; i++) {
    if (g_tables[i].table == table && g_tables[i].element == element)
      return;
  }
  if (g_table_count < sizeof(g_tables) / sizeof(g_tables[0]))
    g_tables[g_table_count++] = TableRoute{table, element, addr};
}

void build_routes() {
  if (g_routes_built)
    return;
  g_routes_built = true;
  const PanelMap map = pm30();
  for (uint16_t id = 0; id < map.size(); id++) {
    const Result<MapSetting> s = map.by_id(id);
    if (!s.ok())
      continue;
    const Result<MapAccess> at = vcore::map_access(s.value, kPass, vcore::MapTrust::kAlsoUnproven);
    if (!at.ok())
      continue;
    if (at.value.route == vcore::MapRoute::kIndexScalar && g_scalar_count < 256)
      g_scalars[g_scalar_count++] = ScalarRoute{at.value.index, at.value.addr};
    else if (at.value.route == vcore::MapRoute::kIndexTable)
      add_table(at.value.index, at.value.element, at.value.addr);
  }
  // The partition tables (fake_panel.py PARTITION_TABLES): the first partition setting of
  // each device.
  const struct {
    MapKind kind;
    uint16_t table;
  } kinds[] = {{MapKind::kZone, 0x36}, {MapKind::kKeyfob, 0x37}, {MapKind::kKeypad, 0x38}, {MapKind::kSiren, 0x39}};
  for (const auto &k : kinds) {
    for (unsigned number = 1; number <= 64; number++) {
      uint16_t cursor = 0;
      bool any = false;
      for (;;) {
        const Result<MapSetting> s = map.next_of_device(k.kind, number, &cursor);
        if (!s.ok())
          break;
        any = true;
        char base[96];
        vcore::map_base_text(s.value, base, sizeof(base));
        if (std::strstr(base, "PARTITON") == nullptr)
          continue;
        add_table(k.table, static_cast<uint16_t>(number - 1), vcore::map_access(s.value, kPass).value.addr);
        break;
      }
      if (!any)
        break;
    }
  }
}

uint16_t u16(ByteView f, size_t at) { return static_cast<uint16_t>(f[at] | f[at + 1] << 8); }

}  // namespace

// ---------------------------------------------------------------------------- the panel double

CfgPanel::CfgPanel() {
  build_routes();
  std::memset(mem, 0, sizeof(mem));
  mem[0x20E] = dc[0];
  mem[0x20F] = dc[1];
}

uint16_t CfgPanel::addr_of(const char *key) const {
  const Result<MapSetting> s = pm30().by_key(key);
  return s.ok() ? vcore::map_access(s.value, kPass).value.addr : 0;
}

uint16_t CfgPanel::record_addr(MapKind kind, unsigned number) const {
  uint16_t cursor = 0;
  for (;;) {
    const Result<MapSetting> s = pm30().next_of_device(kind, number, &cursor);
    if (!s.ok())
      return 0;
    if (s.value.type() == vcore::MapType::kRfid)
      return vcore::map_access(s.value, kPass).value.addr;
  }
}

bool CfgPanel::scalar_addr(uint16_t index, uint16_t *addr) const {
  for (size_t i = 0; i < g_scalar_count; i++) {
    if (g_scalars[i].index == index) {
      *addr = g_scalars[i].addr;
      return true;
    }
  }
  return false;
}

bool CfgPanel::table_addr(uint16_t table, uint16_t element, uint16_t *addr) const {
  for (size_t i = 0; i < g_table_count; i++) {
    if (g_tables[i].table == table && g_tables[i].element == element) {
      *addr = g_tables[i].addr;
      return true;
    }
  }
  return false;
}

uint16_t CfgPanel::table_size(uint16_t table) const {
  uint16_t n = 0;
  for (size_t i = 0; i < g_table_count; i++)
    n = static_cast<uint16_t>(n + (g_tables[i].table == table ? 1 : 0));
  return n;
}

size_t CfgPanel::count(Asked what) const {
  size_t n = 0;
  for (size_t i = 0; i < log_count && i < kLog; i++)
    n += log[i].what == what ? 1 : 0;
  return n;
}

void CfgPanel::note(Asked what, uint16_t a, uint16_t b, ms_t now) {
  if (log_count < kLog)
    log[log_count] = Entry{what, a, b, now};
  log_count++;
}

void CfgPanel::reply(const uint8_t *frame, size_t len, ms_t now) {
  if (out_count_ == kOut || len > sizeof(out_[0].bytes))
    return;
  Out &o = out_[(out_head_ + out_count_) % kOut];
  const ms_t at = now + latency_ms > next_free_ ? now + latency_ms : next_free_;
  next_free_ = at + 5;
  o.at = at;
  o.len = static_cast<uint8_t>(len);
  std::memcpy(o.bytes, frame, len);
  out_count_++;
  if (len > 1 && frame[1] == 0x3C)
    info_at_ = at;
  if (noise && !in_noise_) {
    // fake_panel.py `_with_noise`: after every reply frame, an A5 status and a B0 24.
    in_noise_ = true;
    reply(kStatus, sizeof(kStatus), now);
    reply(kB024, sizeof(kB024), now);
    in_noise_ = false;
  }
}

// fake_panel.py `_with_noise`, the frames before the replies: answers meant for other
// masters. A 3F at 0x0100, an index reply for another index, and for a table read the
// whole table read by somebody else and the same range of another table. Every value in
// them is 0xEE, which no test value has.
void CfgPanel::noise_before(vcore::ByteView request, ms_t now) {
  if (!noise)
    return;
  in_noise_ = true;
  reply(kStatus, sizeof(kStatus), now);
  reply(kB024, sizeof(kB024), now);
  const uint8_t foreign_3f[] = {0x00, 0x01, 0x02, kNoiseByte, kNoiseByte};
  uint8_t buf[240];
  reply_built(vcore::msg_build(0x3F, ByteView(foreign_3f, sizeof(foreign_3f)), buf, sizeof(buf)), buf, now);
  const uint8_t ee[1] = {kNoiseByte};
  index_reply(0x7FFE, ByteView(ee, 1), now);
  if (request.size > 15 && request[1] == 0xB0 && request[2] == 0x01 && request[3] == 0x42) {
    const uint16_t table = u16(request, 10), first = u16(request, 12), last = u16(request, 14);
    const uint16_t total = table_size(table) != 0 ? table_size(table) : 64;
    if (first != 0 || last != total - 1)
      table_reply(table, 0, total, total, now, true);
    table_reply(static_cast<uint16_t>(table ^ 0x4000), first, static_cast<uint16_t>(last - first + 1), total, now, true);
  }
  in_noise_ = false;
}

void CfgPanel::reply_built(Result<size_t> built, const uint8_t *buf, ms_t now) {
  if (built.ok())
    reply(buf, built.value, now);
}

bool CfgPanel::next_out(ms_t now, uint8_t *out, size_t *len) {
  if (out_count_ == 0 || out_[out_head_].at > now)
    return false;
  const Out &o = out_[out_head_];
  std::memcpy(out, o.bytes, o.len);
  *len = o.len;
  out_head_ = (out_head_ + 1) % kOut;
  out_count_--;
  return true;
}

bool CfgPanel::next_time(ms_t *at) const {
  if (out_count_ == 0)
    return false;
  *at = out_[out_head_].at;
  return true;
}

void CfgPanel::index_reply(uint16_t index, ByteView values, ms_t now) {
  uint8_t data[64];
  const size_t payload = 3 + values.size;
  data[0] = 0xFF;
  data[1] = 0x08;
  data[2] = 0xFF;
  data[3] = static_cast<uint8_t>(payload);
  data[4] = static_cast<uint8_t>(index & 0xFF);
  data[5] = static_cast<uint8_t>(index >> 8);
  data[6] = 0x04;
  std::memcpy(data + 7, values.data, values.size);
  data[7 + values.size] = counter_++;
  uint8_t buf[96];
  reply_built(vcore::msg_build_b0(0x03, 0x35, ByteView(data, 8 + values.size), buf, sizeof(buf)), buf, now);
}

void CfgPanel::table_reply(uint16_t table, uint16_t first, uint16_t count, uint16_t total, ms_t now, bool foreign) {
  uint8_t data[220];
  const size_t payload = 14 + count;
  if (8 + payload > sizeof(data))
    return;
  size_t at = 0;
  data[at++] = 0xFF;
  data[at++] = 0x08;
  data[at++] = 0xFF;
  data[at++] = static_cast<uint8_t>(payload);
  const uint16_t head[] = {table, total, 8};
  for (uint16_t v : head) {
    data[at++] = static_cast<uint8_t>(v & 0xFF);
    data[at++] = static_cast<uint8_t>(v >> 8);
  }
  data[at++] = 0x00;
  data[at++] = 0x00;
  data[at++] = 0x04;
  data[at++] = 0x1E;
  data[at++] = static_cast<uint8_t>(first & 0xFF);
  data[at++] = static_cast<uint8_t>(first >> 8);
  data[at++] = static_cast<uint8_t>(count & 0xFF);
  data[at++] = static_cast<uint8_t>(count >> 8);
  for (uint16_t i = 0; i < count; i++) {
    uint16_t addr = 0;
    data[at++] = foreign ? kNoiseByte : table_addr(table, static_cast<uint16_t>(first + i), &addr) ? mem[addr] : 0;
  }
  data[at++] = counter_++;
  uint8_t buf[240];
  reply_built(vcore::msg_build_b0(0x03, 0x42, ByteView(data, at), buf, sizeof(buf)), buf, now);
}

void CfgPanel::end_session(ms_t now) {
  if (in_session) {
    ended_known_ = true;
    ended_at_ = now;
  }
  in_session = false;
}

void CfgPanel::session_done(ms_t now) {
  if (one_command_per_session) {
    end_session(now);
    reply(kExit, sizeof(kExit), now);
  }
}

bool CfgPanel::programming(ms_t now) const {
  return busy_after_session_ms > 0 && ended_known_ && now - ended_at_ < busy_after_session_ms;
}

bool CfgPanel::refused_in_session(ms_t now) {
  if (not_ready_) {
    note(Asked::kIgnored, 0, 0, now);
    return true;
  }
  if (in_session && glue_ms > 0 && now - info_at_ < glue_ms) {
    note(Asked::kDropped, 0, 0, now);  // glued to the 3C
    return true;
  }
  return false;
}

void CfgPanel::on_master(ByteView f, ms_t now) {
  frames_from_master++;
  if (f.size < 4)
    return;
  const uint8_t type = f[1];
  if (type == 0x02)
    return;
  noise_before(f, now);
  if (type == 0x09) {
    note(Asked::kLogin, 0, 0, now);
    if (in_session)
      violations++;  // a login into a session that was not closed
    if (armed) {
      note(Asked::kDenied, 0, 0, now);
      reply(kDenied, sizeof(kDenied), now);
      return;
    }
    if (drop_login_replies > 0) {
      drop_login_replies--;
      note(Asked::kDropped, 0, 0, now);
      return;
    }
    uint8_t body[10] = {0xFD, 0x0A, 0x00, 0x00, identity[0], identity[1], 0x01, 0x00, 0x00, 0x00};
    if (programming(now)) {
      in_session = false;
      not_ready_ = true;
      body[7] = 0x07;
    } else {
      not_ready_ = false;
      in_session = true;
      sessions++;
      if (end_session_after_login > 0) {
        end_session_after_login--;
        in_session = false;
      }
    }
    reply(kAck, sizeof(kAck), now);
    uint8_t buf[32];
    reply_built(vcore::msg_build(0x3C, ByteView(body, sizeof(body)), buf, sizeof(buf)), buf, now);
    return;
  }
  if (type == 0x0F) {
    note(Asked::kLogout, 0, 0, now);
    end_session(now);
    not_ready_ = false;
    return;
  }
  if (type == 0x3E) {
    const uint16_t addr = u16(f, 2), n = u16(f, 4);
    if (addr <= 0x20F && addr + n > 0x20E)
      read_code_address = true;
    if (refused_in_session(now))
      return;
    if (!in_session) {
      note(Asked::kIgnored, addr, n, now);
      reply(kAckPl, sizeof(kAckPl), now);
      return;
    }
    if (busy_replies > 0) {
      busy_replies--;
      note(Asked::kBusy, addr, n, now);
      const uint8_t busy[] = {0x0D, 0x00};
      uint8_t buf[16];
      reply_built(vcore::msg_build_b0(0x03, 0x06, ByteView(busy, 2), buf, sizeof(buf)), buf, now);
      return;
    }
    note(Asked::kRead, addr, n, now);
    uint8_t body[3 + 0xB0];
    body[0] = static_cast<uint8_t>(addr & 0xFF);
    body[1] = static_cast<uint8_t>(addr >> 8);
    body[2] = static_cast<uint8_t>(n);
    std::memcpy(body + 3, mem + addr, n);
    reply(kAck, sizeof(kAck), now);
    uint8_t buf[240];
    reply_built(vcore::msg_build(0x3F, ByteView(body, 3u + n), buf, sizeof(buf)), buf, now);
    session_done(now);
    return;
  }
  if (type == 0x3D) {
    const uint16_t addr = u16(f, 2);
    const uint8_t n = f[4];
    if (refused_in_session(now))
      return;
    if (!in_session) {
      note(Asked::kIgnored, addr, n, now);
      reply(kAckPl, sizeof(kAckPl), now);
      return;
    }
    if (armed)
      violations++;
    note(Asked::kWrite, addr, n, now);
    for (uint8_t i = 0; i < n; i++) {
      if (static_cast<int>(addr + i) != stuck_addr)
        mem[addr + i] = f[5 + i];
    }
    reply(kAck, sizeof(kAck), now);
    session_done(now);
    return;
  }
  if (type == 0xB0) {
    b0(f, now);
    return;
  }
  note(Asked::kOther, type, 0, now);
  reply(kAckPl, sizeof(kAckPl), now);
}

void CfgPanel::b0(ByteView f, ms_t now) {
  if (f.size < 8)
    return;
  const uint8_t f1 = f[2], cmd = f[3];
  const ByteView data(f.data + 5, f[4]);
  if (cmd == 0x25 && (f1 == 0x00 || f1 == 0x04)) {
    if (refused_in_session(now))
      return;
    device(f1, data, now);
    return;
  }
  if (refused_in_session(now))
    return;
  if (!in_session && programming(now)) {
    note(Asked::kBusy, 0, 0, now);
    const uint8_t busy[] = {0x0D, 0x00};
    uint8_t buf[16];
    reply_built(vcore::msg_build_b0(0x03, 0x06, ByteView(busy, 2), buf, sizeof(buf)), buf, now);
    return;
  }
  if ((cmd != 0x35 && cmd != 0x42) || (f1 != 0x01 && f1 != 0x00)) {
    note(Asked::kOther, 0xB0, cmd, now);
    reply(kAckPl, sizeof(kAckPl), now);
    return;
  }
  if (drop_b0_replies > 0) {
    drop_b0_replies--;
    note(Asked::kDropped, 0xB0, cmd, now);
    return;
  }
  if (busy_replies > 0) {
    busy_replies--;
    note(Asked::kBusy, 0xB0, cmd, now);
    const uint8_t busy[] = {0x0D, 0x00};
    uint8_t buf[16];
    reply_built(vcore::msg_build_b0(0x03, 0x06, ByteView(busy, 2), buf, sizeof(buf)), buf, now);
    return;
  }
  const bool session = in_session;
  if (f1 == 0x01) {
    reply(session ? kAck : kAckPl, session ? sizeof(kAck) : sizeof(kAckPl), now);
    if (cmd == 0x35) {
      const uint16_t index = u16(f, 10);
      note(Asked::kIndexRead, index, 0, now);
      if (index == 0x0F)
        asked_code_index = true;
      uint16_t addr = 0;
      if (index == 0x24 && answer_identity)
        index_reply(index, ByteView(identity, 2), now);
      else if (scalar_addr(index, &addr))
        index_reply(index, ByteView(mem + addr, 1), now);
    } else {
      const uint16_t table = u16(f, 10), first = u16(f, 12), last = u16(f, 14);
      note(Asked::kTableRead, table, first, now);
      const uint16_t total = table_size(table);
      if (total != 0 && first < total && last >= first) {
        const uint16_t end = last < total ? last : static_cast<uint16_t>(total - 1);
        table_reply(table, first, static_cast<uint16_t>(end - first + 1), total, now);
      }
    }
  } else {
    if (data.size < 2 || data[0] != dc[0] || data[1] != dc[1] || armed) {
      if (armed)
        violations++;  // a settings write that reached an armed panel
      note(Asked::kDenied, 0xB0, cmd, now);
      reply(kDenied, sizeof(kDenied), now);
      return;
    }
    reply(session ? kAck : kAckPl, session ? sizeof(kAck) : sizeof(kAckPl), now);
    if (cmd == 0x35) {
      const uint16_t index = u16(f, 12);
      note(Asked::kIndexWrite, index, 0, now);
      uint16_t addr = 0;
      if (scalar_addr(index, &addr) && static_cast<int>(addr) != stuck_addr)
        mem[addr] = f[14];
    } else {
      const uint16_t table = u16(f, 12), element = u16(f, 14);
      note(Asked::kTableWrite, table, element, now);
      uint16_t addr = 0;
      if (table_addr(table, element, &addr) && static_cast<int>(addr) != stuck_addr)
        mem[addr] = f[16];
    }
  }
  if (session)
    session_done(now);
}

void CfgPanel::device(uint8_t f1, ByteView data, ms_t now) {
  if (!in_session || ignore_devices) {
    note(Asked::kIgnored, 0x25, f1, now);
    reply(kAckPl, sizeof(kAckPl), now);
    return;
  }
  if (data.size < 9 || data[0] != dc[0] || data[1] != dc[1]) {
    note(Asked::kDenied, 0x25, f1, now);
    reply(kDenied, sizeof(kDenied), now);
    return;
  }
  if (armed)
    violations++;
  const PanelMap map = pm30();
  if (f1 == 0x04) {
    const uint8_t devtype = data[5];
    const uint16_t number = static_cast<uint16_t>(u16(data, 7) + 1);
    const MapKind kind = devtype == 0x03   ? MapKind::kZone
                         : devtype == 0x05 ? MapKind::kKeyfob
                         : devtype == 0x04 ? MapKind::kKeypad
                         : devtype == 0x02 ? MapKind::kSiren
                                           : MapKind::kPendant;
    note(Asked::kDelete, devtype, number, now);
    const uint16_t addr = record_addr(kind, number);
    if (addr != 0) {
      // A PowerMaster zone keeps its class byte when deleted (py_visonic_devices.py:655).
      const uint8_t cls = mem[addr + 5];
      std::memset(mem + addr, 0, 10);
      if (kind == MapKind::kZone && delete_keeps_class)
        mem[addr + 5] = cls;
    }
  } else {
    const unsigned prefix = static_cast<unsigned>((data[7] - '0') * 100 + (data[8] - '0') * 10 + (data[9] - '0'));
    const unsigned id4 = static_cast<unsigned>((data[10] - '0') * 1000 + (data[11] - '0') * 100 + (data[12] - '0') * 10 + (data[13] - '0'));
    const uint16_t zone = static_cast<uint16_t>(u16(data, 14) + 1);
    note(Asked::kEnrol, static_cast<uint16_t>(prefix), zone, now);
    const visonic_map::RfClass *cls = map.rf_class_for_prefix(MapKind::kZone, prefix);
    if (cls != nullptr) {
      const unsigned low = id4 & 0x1FFF;
      const uint8_t record[10] = {static_cast<uint8_t>(low & 0xFF), static_cast<uint8_t>(low >> 8), 0, 0, 0, cls->cls, 0x97, 0x2B, 0x02, 0xEA};
      const uint16_t addr = record_addr(MapKind::kZone, zone);
      if (addr != 0)
        std::memcpy(mem + addr, record, 10);
      const Result<MapSetting> zt = map.by_name(vcore::MapNamed::EE_ZONE_TYPE, zone);
      const Result<MapSetting> loc = map.by_name(vcore::MapNamed::EE_ZONE_DESCRIPT, zone);
      if (zt.ok())
        mem[vcore::map_access(zt.value, kPass).value.addr] = 0x07;  // an enrol resets both
      if (loc.ok())
        mem[vcore::map_access(loc.value, kPass).value.addr] = 0x04;
    }
  }
  if (hang_up > 0) {
    hang_up--;
    end_session(now);
    return;  // carried out, no ACK: the link dropped
  }
  reply(kAck, sizeof(kAck), now);
  session_done(now);
}

// ---------------------------------------------------------------------------- the rig

#if !VCORE_OBSERVER
vcore::Status CfgRig::Wire::transmit(ByteView bytes) {
  written++;
  last_len = bytes.size < sizeof(last) ? bytes.size : sizeof(last);
  std::memcpy(last, bytes.data, last_len);
  if (rig->sent_count < kWritten)
    rig->sent[rig->sent_count] = Sent{rig->now, bytes.size > 1 ? bytes[1] : uint8_t{0}, bytes.size > 2 ? bytes[2] : uint8_t{0}};
  rig->sent_count++;
  rig->panel.on_master(bytes, rig->now);
  return vcore::Status::kOk;
}
#endif

CfgRig::CfgRig(bool auto_refresh) {
  wire.rig = this;
  timers.advance(now);
  (void) vcore::mark_first_boot(store);
  line.load_budget();
  line.set_line_up(true);
  line.set_panel_type_known(true);
  line.set_user(vcore::LineOwner::kMaster, &master);
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  decode(0x00);
  options.map = pm30();
  static const uint8_t kCode[2] = {0x56, 0x78};
  options.download_code = kCode;
  options.allow_write = true;
  options.allow_enrol = true;
  options.auto_refresh = auto_refresh;
  static const char *const kEntities[] = {"EE_KP_BEEPS_VOL_LEVEL", "EE_CHIME_SIGNAL_VOL_LEVEL", "EE_VOICE_OPTIONS",
                                          "EE_SQUAWK_OPTION"};
  options.entity_keys = kEntities;
  options.entity_count = 4;
  engine = new (engine_storage) vcore::CfgEngine(exec, ops, line, state, options);
  engine->attach();
  line.tick(now);
}

CfgRig::~CfgRig() {
  ops.shutdown();
  engine->~CfgEngine();
}

void CfgRig::decode(uint8_t status, uint8_t flags) {
  raw_status = status;
  (void) state.update_partition(status, flags, now);
  state.stamp_state(now);
}

size_t CfgRig::sent_of(uint8_t type) const {
  size_t n = 0;
  for (size_t i = 0; i < sent_count && i < kWritten; i++)
    n += sent[i].type == type ? 1 : 0;
  return n;
}

void CfgRig::pass() {
  pass_line();
  pass_coro();
}

void CfgRig::pass_line() {
  uint8_t buf[240];
  size_t len = 0;
  while (panel.next_out(now, buf, &len))
    line.on_bytes(ByteView(buf, len), now);
  line.tick(now);
  if (answer_polls && master.polls != polls_seen) {
    polls_seen = master.polls;
    decode(raw_status);
  }
}

void CfgRig::pass_coro() {
  timers.advance(now);
  exec.grant(vcore::kMaxStepsPerEntry);
  (void) timers.run_due(vcore::kMaxTimersPerEntry);
  exec.drain();
}

void CfgRig::run_for(ms_t ms, ms_t step) {
  const ms_t until = now + ms;
  while (now < until) {
    now += step;
    pass();
  }
}

bool CfgRig::run_until_done(ms_t limit) {
  const ms_t until = now + limit;
  const int before = completions;
  while (now < until && completions == before && engine->running()) {
    now += 5;
    pass();
  }
  return !engine->running();
}

vcore::Started CfgRig::start(const vcore::CfgRequest &request) {
  const vcore::Started s = engine->start(request, vcore::Completion{&CfgRig::done, this});
  pass();
  return s;
}

void CfgRig::done(void *self, vcore::Ticket, vcore::Status status) {
  auto *rig = static_cast<CfgRig *>(self);
  rig->completions++;
  rig->last_status = status;
}

namespace {
void copy(char *out, size_t cap, const char *text) {
  std::strncpy(out, text, cap - 1);
  out[cap - 1] = '\0';
}
}  // namespace

vcore::CfgRequest cfg_get(const char *key) {
  vcore::CfgRequest r{};
  r.op = vcore::CfgOp::kGet;
  copy(r.key, sizeof(r.key), key);
  return r;
}

vcore::CfgRequest cfg_set(const char *key, const char *value) {
  vcore::CfgRequest r{};
  r.op = vcore::CfgOp::kSet;
  copy(r.key, sizeof(r.key), key);
  copy(r.value, sizeof(r.value), value);
  return r;
}

vcore::CfgRequest cfg_refresh(const char *scope) {
  vcore::CfgRequest r{};
  r.op = vcore::CfgOp::kRefresh;
  copy(r.key, sizeof(r.key), scope);
  return r;
}

vcore::CfgRequest cfg_enrol(int zone, const char *id, const char *partitions, const char *zone_type,
                            const char *location, const char *chime) {
  vcore::CfgRequest r{};
  r.op = vcore::CfgOp::kEnrol;
  r.number = zone;
  copy(r.enrol_id, sizeof(r.enrol_id), id);
  copy(r.partitions, sizeof(r.partitions), partitions);
  copy(r.zone_type, sizeof(r.zone_type), zone_type);
  copy(r.location, sizeof(r.location), location);
  copy(r.chime, sizeof(r.chime), chime);
  return r;
}

vcore::CfgRequest cfg_remove(const char *kind, int number) {
  vcore::CfgRequest r{};
  r.op = vcore::CfgOp::kRemove;
  copy(r.kind, sizeof(r.kind), kind);
  r.number = number;
  return r;
}

}  // namespace vt


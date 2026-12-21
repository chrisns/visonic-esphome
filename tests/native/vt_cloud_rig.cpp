// The cloud rig (vt_cloud_rig.h).
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

#include <cstdio>
#include <new>

#include "vc_dc09.h"

#include "vc_panel_frame.h"

namespace vt {

using vcore::ByteView;
using vcore::Status;

size_t panel_frame(const uint8_t *body, size_t len, uint8_t *out) {
  out[0] = 0x0D;
  std::memcpy(out + 1, body, len);
  out[1 + len] = vcore::panel_checksum(ByteView(body, len));
  out[2 + len] = 0x0A;
  return len + 3;
}

// ---------------------------------------------------------------------------- the log

void ScanLog::put(const char *text) {
  for (const char *c = text; *c != '\0' && size + 1 < kCap; c++)
    buf[size++] = *c;
  if (size + 1 < kCap)
    buf[size++] = '\n';
  buf[size] = '\0';
}

void ScanLog::number(vcore::LogLevel, const char *what, int64_t value) {
  char line[96];
  std::snprintf(line, sizeof(line), "%s %lld", what, static_cast<long long>(value));
  put(line);
}

void ScanLog::frame(vcore::LogLevel, const char *what, const vcore::RedactedFrame &frame) {
  char text[vcore::RedactedFrame::kMaxText];
  (void) frame.render(text, sizeof(text));
  put(what);
  put(text);
}

bool ScanLog::holds(const char *needle) const { return std::strstr(buf, needle) != nullptr; }

// ---------------------------------------------------------------------------- the peer

Status CloudPeer::connect(const char *, uint16_t) {
  if (refuse)
    return Status::kLinkDown;
  connects++;
  connecting = true;
  return Status::kOk;
}

vcore::Result<size_t> CloudPeer::send(ByteView bytes) {
  if (!open)
    return Status::kLinkDown;
  const size_t n = bytes.size < window ? bytes.size : window;
  (void) reader_.feed(ByteView(bytes.data, n), *this);
  return n;
}

void CloudPeer::close() {
  if (open || connecting)
    closes++;
  open = false;
  connecting = false;
  reader_.reset();
}

void CloudPeer::accept() {
  connecting = false;
  open = true;
  link->on_tcp(vcore::TcpEvent::kConnected, ByteView(), *now);
}

void CloudPeer::hang_up_tcp() {
  open = false;
  link->on_tcp(vcore::TcpEvent::kClosed, ByteView(), *now);
}

void CloudPeer::raw(ByteView bytes) { link->on_tcp(vcore::TcpEvent::kData, bytes, *now); }

uint16_t CloudPeer::send_frame(const char *type, ByteView payload, uint16_t id) {
  if (id == 0)
    id = static_cast<uint16_t>(vcore::cloud_next_msg_id(last_id));
  if (vcore::cloud_msg_id_ahead(id, last_id) || last_id == 0)
    last_id = id;
  vcore::Result<size_t> built = Status::kBadArgument;
  if (cipher != nullptr) {
    char stamp[vcore::kDc09StampLen + 1];
    (void) vcore::dc09_format_stamp(wall_s, stamp);
    built = vcore::cloud_build_sealed(type, id, "0", "1A2B3C", payload, *cipher,
                                      ByteView(reinterpret_cast<const uint8_t *>(stamp), vcore::kDc09StampLen), nullptr, pad, true,
                                      last_raw, sizeof(last_raw));
  } else if (std::strncmp(type, "VIS-", 4) == 0) {
    built = vcore::cloud_build(type, id, "0", "1A2B3C", payload, nullptr, last_raw, sizeof(last_raw));
  } else {
    // DUH, NAK: the cloud's own types, which the module's builder does not make.
    char span[600];
    int n = std::snprintf(span, sizeof(span), "\"%s\"%04uL0#1A2B3C[", type, static_cast<unsigned>(id));
    std::memcpy(span + n, payload.data, payload.size);
    n += static_cast<int>(payload.size);
    span[n++] = ']';
    const uint16_t crc = vcore::crc16_arc(ByteView(reinterpret_cast<const uint8_t *>(span), static_cast<size_t>(n)));
    char head[10];
    std::snprintf(head, sizeof(head), "%04X%04X", static_cast<unsigned>(crc), static_cast<unsigned>(n));
    last_raw[0] = 0x0A;
    std::memcpy(last_raw + 1, head, 8);
    std::memcpy(last_raw + 9, span, static_cast<size_t>(n));
    last_raw[9 + n] = 0x0D;
    built = static_cast<size_t>(10 + n);
  }
  if (built.ok()) {
    last_raw_len = built.value;
    raw(ByteView(last_raw, built.value));
  }
  return id;
}

void CloudPeer::ack(uint16_t id) {
  static const uint8_t kAck[] = {0x0D, 0x02, 0xFD, 0x0A};
  (void) send_frame("VIS-ACK", ByteView(kAck, sizeof(kAck)), id);
}

void CloudPeer::on_frame(ByteView frame) {
  vcore::CloudFrame f = vcore::cloud_parse(frame);
  static uint8_t work[1024];
  if (f.ok() && cipher != nullptr) {
    vcore::CloudFrame clear;
    if (vcore::cloud_unseal(f, *cipher, work, sizeof(work), &clear) != Status::kOk)
      return;
    f = clear;
  }
  if (!f.ok() || count >= kFrames)
    return;
  Got &g = got[count++];
  const size_t tl = f.type.size < sizeof(g.type) - 1 ? f.type.size : sizeof(g.type) - 1;
  std::memcpy(g.type, f.type.data, tl);
  g.type[tl] = '\0';
  g.id = static_cast<uint16_t>(f.msg_id);
  g.len = static_cast<uint16_t>(f.payload.size < sizeof(g.payload) ? f.payload.size : sizeof(g.payload));
  std::memcpy(g.payload, f.payload.data, g.len);
  if (vcore::cloud_msg_id_ahead(g.id, last_id) || last_id == 0)
    last_id = g.id;
}

size_t CloudPeer::count_type(const char *type, size_t from) const {
  size_t n = 0;
  for (size_t i = from; i < count; i++)
    n += std::strcmp(got[i].type, type) == 0 ? 1 : 0;
  return n;
}

size_t CloudPeer::acks_for(uint16_t id) const {
  size_t n = 0;
  for (size_t i = 0; i < count; i++)
    n += std::strcmp(got[i].type, "VIS-ACK") == 0 && got[i].id == id ? 1 : 0;
  return n;
}

long CloudPeer::first_bba_from(size_t from) const {
  for (size_t i = from; i < count; i++)
    if (std::strcmp(got[i].type, "VIS-BBA") == 0)
      return static_cast<long>(i);
  return -1;
}

size_t CloudPeer::bba_class(uint8_t cls, size_t from) const {
  size_t n = 0;
  for (size_t i = from; i < count; i++)
    n += std::strcmp(got[i].type, "VIS-BBA") == 0 && got[i].len > 1 && got[i].payload[1] == cls ? 1 : 0;
  return n;
}

void CloudPeer::ack_all() {
  while (acked_index_ < count) {
    const Got &g = got[acked_index_++];
    if (std::strcmp(g.type, "VIS-BBA") == 0)
      ack(g.id);
  }
}

// ---------------------------------------------------------------------------- the rig

CloudRig::CloudRig(const vcore::CloudFlags &flags) {
  (void) vcore::mark_first_boot(store);
  peer.link = &link;
  peer.now = &line.now;
  clock.advance(line.now);
  role.configure(flags);
  line.line.set_user(vcore::LineOwner::kCloud, &role);
  cfg.host = "127.0.0.1";
  cfg.port = 5001;
  cfg.panel_id = "1a2b3c";
  (void) vcore::mark_first_boot(store);
}

void CloudRig::run_for(vcore::ms_t ms, vcore::ms_t step) {
  const vcore::ms_t until = line.now + ms;
  while (line.now < until) {
    line.run_for(step, step);
    clock.advance(line.now);
    role.tick(line.now);
    link.tick(line.now);
    if (auto_accept && peer.connecting && peer.connects > 0)
      peer.accept();
    if (auto_ack)
      peer.ack_all();
  }
}

bool CloudRig::connect() {
  link.start(cfg, &role, line.now);
  run_for(50);
  return link.up() && peer.count_type("VIS-BBA") >= 1;
}

CloudRig &cloud_rig(const vcore::CloudFlags &flags) {
  alignas(CloudRig) static unsigned char storage[sizeof(CloudRig)];
  static CloudRig *rig = nullptr;
  if (rig != nullptr)
    rig->~CloudRig();
  rig = new (storage) CloudRig(flags);
  return *rig;
}

}  // namespace vt

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL

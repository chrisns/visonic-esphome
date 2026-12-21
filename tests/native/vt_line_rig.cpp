// The line scheduler's rig (vt_line_rig.h).
#include "vt_line_rig.h"

#include "vc_panel_frame.h"

namespace vt {

namespace {

// 0D, the body, the checksum, 0A. `body` starts with the type.
size_t seal(const uint8_t *body, size_t len, uint8_t *out) {
  out[0] = 0x0D;
  std::memcpy(out + 1, body, len);
  out[1 + len] = vcore::panel_checksum(vcore::ByteView(body, len));
  out[2 + len] = 0x0A;
  return len + 3;
}

}  // namespace

bool match_nothing(const void *, vcore::ByteView) { return false; }
bool match_a5(const void *, vcore::ByteView frame) { return frame.size > 1 && frame[1] == 0xA5; }
bool match_type(const void *ctx, vcore::ByteView frame) {
  return frame.size > 1 && frame[1] == *static_cast<const uint8_t *>(ctx);
}

size_t line_frame(vcore::LineKind kind, uint8_t *out) {
  using vcore::LineKind;
  switch (kind) {
    case LineKind::kMBaud: {
      const uint8_t b[] = {0xB0, 0x00, 0x41, 0x0D, 0x12, 0x34, 0x01, 0xFF, 0x28, 0x0C, 0x05, 0x01, 0x00, 0x96, 0x00, 0x00, 0x05, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMCmd:
    case LineKind::kCArm: {
      const uint8_t b[] = {0xA1, 0x00, 0x00, 0x05, 0x12, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMRst: {
      const uint8_t b[] = {0x0F};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMEnr: {
      const uint8_t b[] = {0xAB, 0x0A, 0x00, 0x00, 0x56, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMProbe:
    case LineKind::kCA2: {
      const uint8_t b[] = {0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMUrg:
    case LineKind::kMPoll:
    case LineKind::kCB0:
    case LineKind::kGRd: {
      const uint8_t b[] = {0xB0, 0x01, 0x17, 0x06, 0x01, 0xFF, 0x08, 0xFF, 0x01, 0x24, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMKa: {
      const uint8_t b[] = {0xAB, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kMRest: {
      const uint8_t b[] = {0xAB, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kCImg: {
      const uint8_t b[] = {0xAD, 0x0B, 0x04, 0x03, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kCWr:
    case LineKind::kGWr: {
      const uint8_t b[] = {0xB0, 0x00, 0x35, 0x09, 0x56, 0x78, 0x01, 0xFF, 0x08, 0x0B, 0x02, 0x01, 0x00, 0x43};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kCDl: {
      const uint8_t b[] = {0x3E, 0x04, 0x01, 0x01, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      return seal(b, sizeof(b), out);
    }
    case LineKind::kAck:
    case LineKind::kImg:
    case LineKind::kCount:
      break;
  }
  return 0;
}

vcore::LineRequest line_request(vcore::LineKind kind, uint8_t *buf, bool expects_reply) {
  using vcore::LineKind;
  using vcore::LineOrigin;
  using vcore::LineOwner;
  vcore::LineRequest r;
  r.kind = kind;
  r.frame = vcore::ByteView(buf, line_frame(kind, buf));
  const bool cloud = kind == LineKind::kCA2 || kind == LineKind::kCB0 || kind == LineKind::kCImg || kind == LineKind::kCArm ||
                     kind == LineKind::kCWr || kind == LineKind::kCDl;
  const bool config = kind == LineKind::kGRd || kind == LineKind::kGWr;
  r.owner = cloud ? LineOwner::kCloud : config ? LineOwner::kConfig : LineOwner::kMaster;
  r.origin = cloud ? LineOrigin::kCloud : kind == LineKind::kMCmd ? LineOrigin::kHa : LineOrigin::kInternal;
  if (kind == LineKind::kMBaud)
    r.baud_to_38400 = true;
  if (kind == LineKind::kMRst)
    r.post_delay_ms = vcore::kPostSendExitMs;
  if (kind == LineKind::kMEnr)
    r.post_delay_ms = vcore::kPostSendEnrolMs;
  if (expects_reply)
    r.matcher = match_nothing;
  return r;
}

LineRig::LineRig() {
  wire.now = &now;
  master.now = cloud.now = config.now = image.now = &now;
  line.set_user(vcore::LineOwner::kMaster, &master);
  line.set_user(vcore::LineOwner::kCloud, &cloud);
  line.set_user(vcore::LineOwner::kConfig, &config);
  line.set_user(vcore::LineOwner::kImage, &image);
  (void) vcore::mark_first_boot(store);
  line.load_budget();
  line.set_line_up(true);
  line.set_panel_type_known(true);
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  decode(0x00);
  line.tick(now);
}

void LineRig::run(vcore::ms_t until, vcore::ms_t step) {
  while (now < until) {
    now = now + step < until ? now + step : until;
    line.tick(now);
    const size_t polls = master.count_kind(vcore::LineNoteKind::kSettlePoll);
    if (auto_state && polls != polls_seen)
      decode(raw_status);
    polls_seen = polls;
  }
}

void LineRig::panel(const uint8_t *bytes, size_t len) { line.on_bytes(vcore::ByteView(bytes, len), now); }

void LineRig::panel_ack() {
  static const uint8_t kAck[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
  panel(kAck, sizeof(kAck));
}

void LineRig::panel_status() {
  static const uint8_t kStatus[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
  panel(kStatus, sizeof(kStatus));
}

void LineRig::decode(uint8_t status, uint8_t flags) {
  raw_status = status;
  (void) state.update_partition(status, flags, now);
  state.stamp_state(now);
}

vcore::Result<uint16_t> LineRig::submit(vcore::LineKind kind, bool expects_reply) {
  static uint8_t buf[vcore::kLineFrameMax];
  return line.submit(line_request(kind, buf, expects_reply), now);
}

LineOwnerLog &LineRig::log_of(vcore::LineOwner owner) {
  switch (owner) {
    case vcore::LineOwner::kCloud:
      return cloud;
    case vcore::LineOwner::kConfig:
      return config;
    case vcore::LineOwner::kImage:
      return image;
    case vcore::LineOwner::kMaster:
    case vcore::LineOwner::kLine:
      return master;
  }
  return master;
}

bool LineRig::granted(vcore::LineOwner holder, uint16_t ticket, vcore::ms_t limit) {
  const vcore::ms_t until = now + limit;
  while (now < until) {
    if (log_of(holder).when(vcore::LineNoteKind::kGranted, ticket) >= 0)
      return true;
    run_for(10);
  }
  return log_of(holder).when(vcore::LineNoteKind::kGranted, ticket) >= 0;
}

}  // namespace vt

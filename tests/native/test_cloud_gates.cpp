// The cloud gates of safety-gates.md section 1, each under its frozen test name, against the
// cloud role on the Phase 3a line scheduler and the cloud link, on virtual time. Every test
// here was written before the role had the gate it names, and tests/native/mutants_phase4.py
// takes each gate out again: the test must then fail (the Phase 4 report).
#include <cstdio>
#include <cstring>

#include "vt.h"
#include "vc_aes.h"
#include "vc_cloud_gate.h"
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::CloudDrop;
using vcore::CloudFlags;
using vcore::ms_t;
using vt::CloudRig;

namespace {

// A panel frame from its body (type first): checksum and delimiters added.
struct Frame {
  uint8_t bytes[vcore::kPanelMaxFrame];
  size_t len = 0;
  Frame() = default;
  Frame(std::initializer_list<uint8_t> body) {
    uint8_t b[vcore::kPanelMaxFrame];
    size_t n = 0;
    for (uint8_t x : body)
      b[n++] = x;
    len = vt::panel_frame(b, n, bytes);
  }
  ByteView view() const { return ByteView(bytes, len); }
};

Frame from_hex(const char *hex) {
  Frame f;
  for (size_t i = 0; hex[2 * i] != '\0' && hex[2 * i + 1] != '\0'; i++) {
    const int hi = vcore::hex_value(static_cast<uint8_t>(hex[2 * i]));
    const int lo = vcore::hex_value(static_cast<uint8_t>(hex[2 * i + 1]));
    f.bytes[f.len++] = static_cast<uint8_t>(hi << 4 | lo);
  }
  return f;
}

const Frame kStatusRead{0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kDisarm{0xA1, 0x00, 0x00, 0x00, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kArmAway{0xA1, 0x00, 0x00, 0x05, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kMuteA1{0xA1, 0x00, 0x00, 0x0B, 0x12, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kWrite{0xB0, 0x00, 0x35, 0x0A, 0x56, 0x78, 0x01, 0xFF, 0x08, 0xFF, 0x03, 0x58, 0x00, 0x1E, 0x43};
const Frame kDelete{0xB0, 0x04, 0x35, 0x0A, 0x56, 0x78, 0x01, 0xFF, 0x08, 0xFF, 0x03, 0x58, 0x00, 0x00, 0x43};
const Frame kEnter{0x09};
const Frame kExit{0x0F};
const Frame kRead3e{0x3E, 0xE0, 0x01, 0x01, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
const Frame kRead3eCode{0x3E, 0x0E, 0x02, 0x02, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};  // 0x020E: the download code
const Frame kCapture{0xAD, 0x0B, 0x03, 0x0A, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kHangup{0xAD, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
// Settings reads (B0 35): one index, two indexes.
Frame setting_read(uint16_t index) {
  return Frame{0xB0, 0x01, 0x35, 0x07, 0x02, 0xFF, 0x08, 0xFF, 0x02, static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8), 0x43};
}
Frame settings_read2(uint16_t a, uint16_t b) {
  return Frame{0xB0, 0x01, 0x35, 0x09, 0x02, 0xFF, 0x08, 0xFF, 0x04, static_cast<uint8_t>(a), static_cast<uint8_t>(a >> 8),
               static_cast<uint8_t>(b), static_cast<uint8_t>(b >> 8), 0x43};
}
Frame table_read(uint16_t table) {
  return Frame{0xB0, 0x01, 0x42, 0x07, 0x06, 0xFF, 0x08, 0x0C, 0x02, static_cast<uint8_t>(table), static_cast<uint8_t>(table >> 8), 0x43};
}
// The panel's answer to a settings read: one record for `index` with two value bytes.
Frame setting_reply(uint16_t index, uint8_t v1, uint8_t v2) {
  return Frame{0xB0, 0x03, 0x35, 0x08, 0xFF, 0x08, 0xFF, 0x04, static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8), v1, v2, 0x43};
}
const Frame kA5{0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame k3C{0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const Frame k3F{0x3F, 0xE0, 0x01, 0x01, 0x2A};
const uint8_t kPanelAckPl[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};

CloudFlags owner_flags() {
  CloudFlags f;
  f.allow_arm = true;
  f.allow_download = true;
  f.allow_images = true;
  f.allow_code_reads = true;
  return f;
}

CloudRig &up(const CloudFlags &flags) {
  CloudRig &r = vt::cloud_rig(flags);
  VT_CHECK(r.connect());
  return r;
}

uint16_t ask(CloudRig &r, const Frame &f, ms_t run = 200, uint16_t id = 0) {
  const uint16_t got = r.peer.request(f.view(), id);
  r.run_for(run);
  return got;
}

void panel(CloudRig &r, const Frame &f) { r.panel(f.bytes, f.len); }
void panel_ack(CloudRig &r) { r.panel(kPanelAckPl, sizeof(kPanelAckPl)); }

}  // namespace

// G-C01: class allowlist.
VT_TEST(gate_c01_class_not_allowed_writes_nothing) {
  CloudRig &r = up(owner_flags());
  const size_t before = r.line.wire.count;
  const uint16_t enrol = ask(r, Frame{0xAB, 0x0A, 0x00, 0x00, 0x56, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43});
  const uint16_t eeprom = ask(r, Frame{0x3D, 0x0E, 0x02, 0x02, 0x00, 0xB0, 0x00, 0x00, 0x12, 0x34, 0x00});
  const uint16_t unknown = ask(r, Frame{0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43});
  r.run_for(3000);
  VT_CHECK(r.line.wire.count == before);
  VT_CHECK(r.peer.acks_for(enrol) == 0 && r.peer.acks_for(eeprom) == 0 && r.peer.acks_for(unknown) == 0);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kNotAllowed)] == 3);
}

// G-C02: each class has its length.
VT_TEST(gate_c02_wrong_length_is_refused) {
  CloudRig &r = up(owner_flags());
  const size_t before = r.line.wire.count;
  const uint16_t a2 = ask(r, Frame{0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43});
  const uint16_t b0 = ask(r, Frame{0xB0, 0x01, 0x35, 0x07, 0x02, 0xFF, 0x08, 0xFF, 0x02, 0x58, 0x00, 0x00, 0x43});
  const uint16_t a1 = ask(r, Frame{0xA1, 0x00, 0x00, 0x05, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43});
  const uint16_t dl = ask(r, Frame{0x09, 0x00});
  r.run_for(3000);
  VT_CHECK(r.line.wire.count == before);
  VT_CHECK(r.peer.acks_for(a2) + r.peer.acks_for(b0) + r.peer.acks_for(a1) + r.peer.acks_for(dl) == 0);
}

// G-C03: a checksum form the reader takes (one off is a form a panel sends), and no other.
VT_TEST(gate_c03_bad_checksum_is_refused) {
  CloudRig &r = up(owner_flags());
  Frame off1 = kStatusRead;
  off1.bytes[off1.len - 2] = static_cast<uint8_t>(off1.bytes[off1.len - 2] + 1);
  Frame off7 = kStatusRead;
  off7.bytes[off7.len - 2] = static_cast<uint8_t>(off7.bytes[off7.len - 2] + 7);
  const uint16_t bad = ask(r, off7, 1000);
  VT_CHECK(r.wire_type(0xA2) == 0);
  VT_CHECK(r.peer.acks_for(bad) == 0);
  const uint16_t good = ask(r, off1, 100);
  panel_ack(r);
  r.run_for(1000);
  VT_CHECK(r.wire_type(0xA2) == 1);
  VT_CHECK(r.peer.acks_for(good) == 1);
}

// G-C04: exactly one frame, as the uplink's reader and the line's own reader both see it.
VT_TEST(gate_c04_second_frame_inside_a_payload_is_refused) {
  CloudRig &r = up(owner_flags());
  const size_t before = r.line.wire.count;
  // The smuggling payloads of the reference tests (arb-01-0041, -0047, -0048): a frame that
  // carries the start of another.
  const char *smuggled[] = {"0d24000056780d0a00000000f50a", "0d3e0004bd0a000000000000f50a", "0d3e000db00124010543e00aaa0a",
                            "0d3e000da10000051234070a43ff0a"};
  uint16_t ids[4];
  for (size_t i = 0; i < 4; i++)
    ids[i] = ask(r, from_hex(smuggled[i]));
  r.run_for(3000);
  VT_CHECK(r.line.wire.count == before);
  for (uint16_t id : ids)
    VT_CHECK(r.peer.acks_for(id) == 0);
  VT_CHECK(r.wire_type(0xA1) == 0 && r.wire_type(0xB0) == 0);
}

// G-C05: arm and disarm need cloud.allow_arm; the mode byte is an allowlist.
VT_TEST(gate_c05_cloud_arm_refused_without_flag) {
  {
    CloudRig &r = up(CloudFlags());
    r.line.decode(0x05);  // armed away
    const uint16_t id = ask(r, kDisarm, 3000);
    VT_CHECK(r.wire_type(0xA1) == 0);
    VT_CHECK(r.peer.acks_for(id) == 0);
    VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kFlag)] == 1);
  }
  {
    CloudFlags f;
    f.allow_arm = true;
    CloudRig &r = up(f);
    // A mode byte outside the allowlist is refused even with the flag.
    Frame odd = kDisarm;
    odd = Frame{0xA1, 0x00, 0x00, 0x07, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
    const uint16_t bad = ask(r, odd, 2000);
    VT_CHECK(r.wire_type(0xA1) == 0 && r.peer.acks_for(bad) == 0);
    const uint16_t id = ask(r, kDisarm, 100);
    panel_ack(r);
    r.run_for(1000);
    VT_CHECK(r.wire_type(0xA1) == 1);
    VT_CHECK(r.peer.acks_for(id) == 1);
  }
}

// G-C06: writes and deletes need cloud.allow_write.
VT_TEST(gate_c06_cloud_write_and_delete_refused_without_flag) {
  CloudRig &r = up(owner_flags());  // a full-feature YAML: writes off
  const uint16_t w = ask(r, kWrite, 1500);
  const uint16_t d = ask(r, kDelete, 1500);
  VT_CHECK(r.wire_type(0xB0) == 0);
  VT_CHECK(r.peer.acks_for(w) == 0 && r.peer.acks_for(d) == 0);
  CloudFlags f = owner_flags();
  f.allow_write = true;
  CloudRig &r2 = up(f);
  const uint16_t w2 = ask(r2, kWrite, 100);
  panel_ack(r2);
  r2.run_for(1000);
  VT_CHECK(r2.wire_type(0xB0) == 1 && r2.peer.acks_for(w2) == 1);
}

// G-C07: download requests need cloud.allow_download. The live cloud resends its 09 every 10 s.
VT_TEST(gate_c07_cloud_download_refused_without_flag) {
  CloudFlags f = owner_flags();
  f.allow_download = false;
  CloudRig &r = up(f);
  const uint16_t enter = ask(r, kEnter, 500);
  const uint16_t read = ask(r, kRead3e, 500);
  const uint16_t exit = ask(r, kExit, 500);
  for (int i = 0; i < 5; i++) {
    r.peer.request(kEnter.view(), enter);
    r.run_for(10000, 50);
  }
  VT_CHECK(r.wire_type(0x09) == 0 && r.wire_type(0x3E) == 0 && r.wire_type(0x0F) == 0);
  VT_CHECK(r.peer.acks_for(enter) == 0 && r.peer.acks_for(read) == 0 && r.peer.acks_for(exit) == 0);
  VT_CHECK(r.line.line.stats().logins == 0);
}

// G-C08: a request that is refused, dropped or never written is never acknowledged.
VT_TEST(gate_c08_no_ack_for_anything_not_written) {
  CloudRig &r = up(owner_flags());
  const uint16_t refused = ask(r, kWrite, 500);
  // The line stays busy with frames from the panel, so a read is never written (G-C10).
  const uint16_t stale = r.peer.request(kStatusRead.view());
  for (int i = 0; i < 70; i++) {
    panel(r, kA5);
    r.run_for(200);
  }
  VT_CHECK(r.peer.acks_for(refused) == 0);
  VT_CHECK(r.peer.acks_for(stale) == 0);
  VT_CHECK(r.wire_type(0xA2) == 0);
  // Every VIS-ACK the link sent answers a request that was written or is a no-data code read.
  VT_CHECK(r.peer.count_type("VIS-ACK") == r.role.stats().acks_relayed + r.role.stats().acks_synth);
}

// G-C09: the queue holds 2 besides the one in flight; the ACK follows the write.
VT_TEST(gate_c09_queue_bound_and_ack_after_write) {
  CloudRig &r = up(owner_flags());
  uint16_t ids[30];
  for (int i = 0; i < 30; i++)
    ids[i] = r.peer.request(kStatusRead.view());
  // No ACK before any write.
  VT_CHECK(r.peer.count_type("VIS-ACK") == 0);
  r.run_for(10);
  size_t acked = 0;
  for (uint16_t id : ids)
    acked += r.peer.acks_for(id) > 0 ? 1 : 0;
  VT_CHECK(acked <= 1);
  // The panel answers slowly.
  for (int i = 0; i < 8; i++) {
    r.run_for(600);
    panel_ack(r);
    panel(r, kA5);
  }
  r.run_for(3000);
  acked = 0;
  for (uint16_t id : ids)
    acked += r.peer.acks_for(id) > 0 ? 1 : 0;
  // A burst in one instant: the scheduler's queue takes kCloudQueueCap, the rest are dropped.
  VT_CHECK(r.wire_type(0xA2) == vcore::kCloudQueueCap);
  VT_CHECK(acked == vcore::kCloudQueueCap);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kQueueFull)] == 30 - vcore::kCloudQueueCap);
  // With one written and waiting for its reply, two more wait behind it: three in hand, as the
  // reference holds them (one in flight and a queue of two, arb-16).
  const size_t written = r.wire_type(0xA2);
  ask(r, kStatusRead, 20);
  VT_CHECK(r.wire_type(0xA2) == written + 1);
  uint16_t more[5];
  for (uint16_t &id : more)
    id = r.peer.request(kStatusRead.view());
  r.run_for(10);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kQueueFull)] == 30 - vcore::kCloudQueueCap + 3);
  for (int i = 0; i < 6; i++) {
    r.run_for(300);
    panel_ack(r);
    panel(r, kA5);
  }
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA2) == written + 3);
  VT_CHECK(r.peer.acks_for(more[0]) == 1 && r.peer.acks_for(more[1]) == 1 && r.peer.acks_for(more[2]) == 0);
}

// G-C10: a request that waited kCloudMaxDeferMs is dropped unacknowledged.
VT_TEST(gate_c10_stale_request_is_dropped_unacked) {
  CloudRig &r = up(owner_flags());
  const uint16_t id = r.peer.request(kStatusRead.view());
  for (int i = 0; i < 60; i++) {  // 12 s of panel frames 200 ms apart: never a quiet line
    panel(r, kA5);
    r.run_for(200);
  }
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA2) == 0);
  VT_CHECK(r.peer.acks_for(id) == 0);
}

// G-C11: a resent arm that is remembered is acknowledged again and not written again.
VT_TEST(gate_c11_resent_arm_is_not_rewritten) {
  CloudRig &r = up(owner_flags());
  const uint16_t id = ask(r, kArmAway, 100);
  panel_ack(r);
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA1) == 1 && r.peer.acks_for(id) == 1);
  r.peer.request(kArmAway.view(), id);
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA1) == 1);
  VT_CHECK(r.peer.acks_for(id) == 2);
  // A read that was answered is not written again within kCloudDedupeMs; after it, it is.
  const uint16_t rd = ask(r, kStatusRead, 100);
  panel_ack(r);
  panel(r, kA5);
  r.run_for(2000);
  r.peer.request(kStatusRead.view(), rd);
  r.run_for(2000);
  VT_CHECK(r.wire_type(0xA2) == 1);
  r.run_for(vcore::kCloudDedupeMs);
  r.peer.request(kStatusRead.view(), rd);
  r.run_for(2000);
  VT_CHECK(r.wire_type(0xA2) == 2);
}

// G-C12: with a key, a frame seen on an earlier connection, outside the time window, or in
// clear, is dropped unacknowledged.
VT_TEST(gate_c12_replayed_frame_is_dropped) {
  static vcore::SoftAesCbc cipher;
  static const uint8_t key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  (void) cipher.set_key(ByteView(key, sizeof(key)));
  CloudRig &r = vt::cloud_rig(owner_flags());
  r.cfg.cipher = &cipher;
  r.peer.cipher = &cipher;
  r.peer.wall_s = 1800000000;
  r.link.set_wall(vcore::WallTime{1800000000, true}, r.now());
  VT_CHECK(r.connect());
  const uint16_t id = ask(r, kStatusRead, 100);
  panel_ack(r);
  panel(r, kA5);
  r.run_for(2000);
  VT_CHECK(r.wire_type(0xA2) == 1 && r.peer.acks_for(id) == 1);
  uint8_t recorded[1024];
  const size_t recorded_len = r.peer.last_raw_len;
  std::memcpy(recorded, r.peer.last_raw, recorded_len);
  // Reconnect and play the recorded frame back.
  r.peer.hang_up_tcp();
  r.run_for(15000);
  VT_CHECK(r.link.up());
  const size_t acks = r.peer.count_type("VIS-ACK");
  r.peer.raw(ByteView(recorded, recorded_len));
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA2) == 1);
  VT_CHECK(r.peer.count_type("VIS-ACK") == acks);
  VT_CHECK(r.link.stats().replays == 1);
  // A stamp 120 s old.
  r.peer.wall_s = 1800000000 - 120 + 15;
  const uint16_t old = ask(r, kStatusRead, 2000);
  VT_CHECK(r.peer.acks_for(old) == 0 && r.wire_type(0xA2) == 1);
  // A clear frame while the key is set.
  r.peer.wall_s = 1800000000 + 18;
  r.peer.cipher = nullptr;
  const uint16_t clear = ask(r, kStatusRead, 2000);
  r.peer.cipher = &cipher;
  VT_CHECK(r.wire_type(0xA2) == 1);
  (void) clear;
}

// G-C13: a code-bearing settings reply goes up only when the cloud's own request listed it.
VT_TEST(gate_c13_code_bearing_reply_only_when_asked) {
  CloudRig &r = up(owner_flags());  // allow_code_reads on
  const size_t base = r.peer.count;
  ask(r, setting_read(0x000F), 100);
  panel_ack(r);
  panel(r, setting_reply(0x000F, 0x56, 0x78));
  r.run_for(3000);
  VT_CHECK(r.peer.bba_class(0xB0, base) == 1);
  const size_t mid = r.peer.count;
  ask(r, setting_read(0x0058), 100);
  panel_ack(r);
  panel(r, setting_reply(0x000F, 0x56, 0x78));  // not asked for
  r.run_for(3000);
  VT_CHECK(r.peer.bba_class(0xB0, mid) == 0);
}

// G-C14: dry run.
VT_TEST(gate_c14_dry_run_writes_nothing) {
  CloudFlags f = owner_flags();
  f.dry_run = true;
  CloudRig &r = up(f);
  const size_t before = r.line.wire.count - r.wire_type(0x02);
  const uint16_t id = ask(r, kStatusRead, 2000);
  panel(r, kA5);
  r.run_for(2000);
  VT_CHECK(r.line.wire.count - r.wire_type(0x02) == before);  // the panel's own frame is still acknowledged
  VT_CHECK(r.peer.acks_for(id) == 0);
  VT_CHECK(r.peer.count_type("VIS-BBA") == 1);  // the hello only
}

// G-C15: raw F4, AB, C0, E0, E1, F1 and a panel ACK never go up, in a request window or not.
VT_TEST(gate_c15_never_forward_classes) {
  CloudRig &r = up(owner_flags());
  const Frame never[] = {Frame{0xF4, 0x05, 0x00, 0x10, 0x02, 0xAA, 0xBB}, Frame{0xAB, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43},
                         Frame{0xC0, 0x00, 0x00, 0x00}, Frame{0xE0, 0x00, 0x00}, Frame{0xE1, 0x00, 0x00}, Frame{0xF1, 0x00, 0x00}};
  const size_t base = r.peer.count;
  ask(r, kStatusRead, 100);
  panel_ack(r);
  for (const Frame &f : never)
    panel(r, f);
  r.run_for(3000);
  for (const Frame &f : never)
    panel(r, f);
  r.run_for(3000);
  VT_CHECK(r.peer.count_type("VIS-BBA", base) == 0);
}

// G-C16: a VIS-ACK from the cloud never reaches the panel line.
VT_TEST(gate_c16_cloud_ack_never_reaches_uart) {
  CloudRig &r = up(owner_flags());
  const size_t before = r.line.wire.count;
  r.peer.ack(r.link.last_msg_id());
  r.peer.ack(4321);
  r.peer.ack(9999);
  r.run_for(2000);
  VT_CHECK(r.line.wire.count == before);
}

// G-C17: the disconnect is acknowledged, closes the link, and never reaches the panel line.
VT_TEST(gate_c17_disconnect_frame_never_reaches_uart) {
  CloudRig &r = up(owner_flags());
  const size_t before = r.line.wire.count;
  ask(r, kStatusRead, 100);
  panel_ack(r);
  panel(r, kA5);
  r.run_for(2000);
  const size_t written = r.line.wire.count;
  const uint16_t id = r.peer.request(kHangup.view());
  r.run_for(10);
  VT_CHECK(r.peer.acks_for(id) == 1);
  VT_CHECK(!r.link.up());
  VT_CHECK(r.line.wire.count == written);
  VT_CHECK(written > before);
  // The redial: 1 s after a routine hang-up.
  const uint32_t connects = r.peer.connects;
  r.run_for(vcore::kCloudRedialAfterHangupMs - 50);
  VT_CHECK(r.peer.connects == connects);
  r.run_for(100);
  VT_CHECK(r.peer.connects == connects + 1);
  VT_CHECK(r.link.up());
}

// G-C18: no panel frame goes up without a request; the unsolicited table is empty.
VT_TEST(gate_c18_nothing_unsolicited_by_default) {
  CloudRig &r = up(owner_flags());
  const size_t base = r.peer.count;
  panel(r, kA5);
  panel(r, Frame{0xA7, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43});
  panel(r, setting_reply(0x0058, 0x01, 0x02));
  r.run_for(3000);
  VT_CHECK(r.peer.count_type("VIS-BBA", base) == 0);
}

// G-C19: the log sink holds no code and no panel id.
VT_TEST(gate_c19_log_sink_holds_no_code_and_no_id) {
  CloudFlags f = owner_flags();
  CloudRig &r = up(f);
  ask(r, kArmAway, 100);
  panel_ack(r);
  ask(r, kWrite, 1000);  // refused: it is logged as a refusal
  ask(r, setting_read(0x000F), 100);
  panel_ack(r);
  panel(r, setting_reply(0x000F, 0x56, 0x78));
  r.run_for(3000);
  VT_CHECK(r.log.size > 0);
  VT_CHECK(!r.log.holds("12 34") && !r.log.holds("1234") && !r.log.holds("12:34"));
  VT_CHECK(!r.log.holds("56 78") && !r.log.holds("5678"));
  VT_CHECK(!r.log.holds("1A2B3C") && !r.log.holds("1a2b3c"));
}

// G-C20: a cycle that began from the cache stays off the panel, even when the cache expires
// in the middle of it.
VT_TEST(gate_c20_cached_cycle_stays_off_the_panel) {
  CloudRig &r = up(owner_flags());
  // One real cycle fills the cache: enter, read, exit.
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == 1);
  panel(r, k3C);
  r.run_for(300);
  ask(r, kRead3e, 300);
  panel(r, k3F);
  r.run_for(300);
  ask(r, kExit, 300);
  panel_ack(r);
  r.run_for(3000);
  VT_CHECK(r.role.cache().servable(r.now()));
  const size_t on_wire = r.line.wire.count;
  const uint32_t logins = r.line.line.stats().logins;
  // The next cycle's enter is answered from the cache; then the panel changes.
  const uint16_t enter = ask(r, kEnter, 500);
  VT_CHECK(r.peer.acks_for(enter) == 1);
  r.role.on_panel_changed();
  const uint16_t read = ask(r, kRead3e, 500);
  const uint16_t exit = ask(r, kExit, 500);
  r.run_for(3000);
  VT_CHECK(r.line.wire.count == on_wire);
  VT_CHECK(r.line.line.stats().logins == logins);
  VT_CHECK(r.peer.acks_for(read) == 0);  // not answerable, and not for the panel
  VT_CHECK(r.peer.acks_for(exit) == 1);
}

// The cache serves the next cycle with the integration's own expiry wired in, as
// CloudSide::feed does it (panel_changes moved: on_panel_changed). The end of the cloud's own
// read-only session counted as a panel change, so the cycle that filled the cache wiped it and
// every cloud cycle was a real login.
VT_TEST(gate_c20_cloud_session_end_does_not_expire_its_own_cache) {
  CloudRig &r = up(owner_flags());
  uint32_t seen = r.line.line.panel_changes();
  const auto feed = [&] {
    if (r.line.line.panel_changes() != seen) {
      seen = r.line.line.panel_changes();
      r.role.on_panel_changed();
    }
  };
  ask(r, kEnter, 1500);
  feed();
  panel(r, k3C);
  r.run_for(300);
  feed();
  ask(r, kRead3e, 300);
  panel(r, k3F);
  r.run_for(300);
  feed();
  ask(r, kExit, 300);
  panel_ack(r);
  for (int i = 0; i < 30; i++) {
    r.run_for(100);
    feed();
  }
  VT_CHECK(r.role.cache().servable(r.now()));
  const size_t logins = r.line.line.stats().logins;
  const uint16_t enter = ask(r, kEnter, 500);
  feed();
  VT_CHECK(r.peer.acks_for(enter) == 1);
  VT_CHECK(r.wire_type(0x09) == 1);
  VT_CHECK(r.line.line.stats().logins == logins);
}

// G-C21: no image acknowledgement is written when the line is not ours.
VT_TEST(gate_c21_no_image_ack_when_line_is_not_ours) {
  CloudRig &r = up(owner_flags());
  r.line.line.park(r.now());
  (void) r.line.line.submit_image_ack(0x03, 0x01, 0x01, 0, false, r.now());
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xF4) == 0);
}

// G-C22: while the cloud is paused, nothing is admitted and the link stays down.
VT_TEST(gate_c22_request_dropped_while_paused) {
  CloudRig &r = up(owner_flags());
  r.role.set_paused(true, r.now());
  VT_CHECK(!r.link.up());
  // A request the cloud had in flight on the old connection reaches nobody.
  const uint16_t id = r.peer.request(kStatusRead.view());
  r.run_for(20000);
  VT_CHECK(r.wire_type(0xA2) == 0);
  VT_CHECK(r.peer.acks_for(id) == 0);
  VT_CHECK(!r.link.up());
  // The role itself drops while paused, whatever reaches it.
  r.role.on_cloud_request(kStatusRead.view(), 77, r.now());
  r.run_for(2000);
  VT_CHECK(r.wire_type(0xA2) == 0);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kPaused)] == 1);
  // On resume the link waits kCloudResumeDelayMs, then dials.
  const uint32_t connects = r.peer.connects;
  r.role.set_paused(false, r.now());
  r.run_for(vcore::kCloudResumeDelayMs - 100);
  VT_CHECK(r.peer.connects == connects);
  r.run_for(300);
  VT_CHECK(r.link.up());
}

// G-C24: a code read with cloud.allow_code_reads off is acknowledged and gets no data.
VT_TEST(gate_c24_code_read_without_flag_is_acked_with_no_data) {
  CloudFlags f = owner_flags();
  f.allow_code_reads = false;
  CloudRig &r = up(f);
  const size_t base = r.peer.count;
  // Only code-bearing: acknowledged, not written.
  const uint16_t code = ask(r, setting_read(0x000F), 1500);
  VT_CHECK(r.peer.acks_for(code) == 1);
  VT_CHECK(r.wire_type(0xB0) == 0);
  // Mixed: written; the code-bearing record is withheld, the other goes up.
  const uint16_t mixed = ask(r, settings_read2(0x000F, 0x0058), 100);
  VT_CHECK(r.wire_type(0xB0) == 1);
  panel_ack(r);
  panel(r, setting_reply(0x000F, 0x56, 0x78));
  panel(r, setting_reply(0x0058, 0x01, 0x02));
  r.run_for(3000);
  VT_CHECK(r.peer.acks_for(mixed) == 1);
  VT_CHECK(r.peer.bba_class(0xB0, base) == 1);
  VT_CHECK(r.role.stats().replies_withheld == 1);
  // A table read of a code-bearing table: acknowledged, not written.
  const uint16_t table = ask(r, table_read(0x000F), 1500);
  VT_CHECK(r.peer.acks_for(table) == 1 && r.wire_type(0xB0) == 1);
  // Inside a session: a 3E over the download code (no map: every address is code-bearing).
  ask(r, kEnter, 1500);
  panel(r, k3C);
  r.run_for(300);
  const uint16_t dl = ask(r, kRead3eCode, 1500);
  VT_CHECK(r.peer.acks_for(dl) == 1);
  VT_CHECK(r.wire_type(0x3E) == 0);
  // No frame the cloud received holds a code byte.
  for (size_t i = base; i < r.peer.count; i++) {
    const vt::CloudPeer::Got &g = r.peer.got[i];
    for (size_t k = 0; k + 1 < g.len; k++)
      VT_CHECK(!(g.payload[k] == 0x56 && g.payload[k + 1] == 0x78));
  }
}

// G-C25: a cloud mute needs cloud.allow_mute, not the arm or the write flag.
VT_TEST(gate_c25_cloud_mute_refused_without_flag) {
  CloudRig &r = up(owner_flags());  // allow_arm on, allow_mute off
  r.line.decode(0x05, 0x01);
  const uint16_t id = ask(r, kMuteA1, 2000);
  VT_CHECK(r.wire_type(0xA1) == 0 && r.peer.acks_for(id) == 0);
  CloudFlags f = owner_flags();
  f.allow_mute = true;
  f.allow_arm = false;
  CloudRig &r2 = up(f);
  const uint16_t id2 = ask(r2, kMuteA1, 100);
  panel_ack(r2);
  r2.run_for(1000);
  VT_CHECK(r2.wire_type(0xA1) == 1 && r2.peer.acks_for(id2) == 1);
}

VT_TEST(gate_c25_unlisted_3e_body_is_a_write) {
  // The stand-in of the mock cloud's `mute` step: the fixture user code, then 14 zeros.
  const Frame mute{0xB0, 0x00, 0x3E, 0x10, 0x12, 0x34, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x43};
  const Frame siren{0xB0, 0x00, 0x3E, 0x0A, 0x12, 0x34, 0x05, 0xFF, 0x08, 0x02, 0x03, 0x00, 0x00, 0x01, 0x43};
  CloudFlags f = owner_flags();
  f.allow_mute = true;  // write off
  {
    CloudRig &r = up(f);  // the list is empty
    const uint16_t a = ask(r, mute, 1500);
    const uint16_t b = ask(r, siren, 1500);
    VT_CHECK(r.wire_type(0xB0) == 0 && r.peer.acks_for(a) == 0 && r.peer.acks_for(b) == 0);
  }
  {
    static const uint8_t body[16] = {0x12, 0x34};
    static const uint8_t care[16] = {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    static const vcore::CloudMuteBody listed[1] = {{body, care, 16}};
    f.mute_bodies = vcore::CloudMuteList{listed, 1};
    CloudRig &r = up(f);
    const uint16_t b = ask(r, siren, 1500);
    VT_CHECK(r.wire_type(0xB0) == 0 && r.peer.acks_for(b) == 0);
    const uint16_t a = ask(r, mute, 100);
    panel_ack(r);
    r.run_for(1000);
    VT_CHECK(r.wire_type(0xB0) == 1 && r.peer.acks_for(a) == 1);
  }
}

// G-N10: a real cloud cycle is a login under S3; a second login inside the session is dropped.
VT_TEST(gate_n10_cloud_login_refused_while_armed) {
  CloudRig &r = up(owner_flags());
  r.line.raw_status = 0x05;
  r.line.decode(0x05, 0x01);  // armed away
  const uint16_t id = ask(r, kEnter, 12000);
  VT_CHECK(r.wire_type(0x09) == 0);
  VT_CHECK(r.peer.acks_for(id) == 0);
  VT_CHECK(r.line.line.stats().logins == 0);
  // Disarmed: one login; a second 09 inside the session is dropped, a resend of the first is
  // acknowledged again and not written (LS-44).
  r.line.raw_status = 0x00;
  r.line.decode(0x00, 0x01);
  r.run_for(11000);
  const uint16_t first = ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == 1);
  panel(r, k3C);
  r.run_for(200);
  VT_CHECK(r.peer.acks_for(first) == 1);
  const uint16_t second = ask(r, kEnter, 500);
  VT_CHECK(r.peer.acks_for(second) == 0);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kSecondLogin)] == 1);  // dropped at once, by the role
  VT_CHECK(r.role.session_held());  // the session is not disturbed
  r.peer.request(kEnter.view(), first);
  r.run_for(200);
  VT_CHECK(r.peer.acks_for(first) == 2);
  VT_CHECK(r.wire_type(0x09) == 1);
  VT_CHECK(r.line.line.stats().logins == 1);
}


// S7 origin tagging (round 2, camera2): a cloud arm, disarm or capture request that reached the
// wire is handed to the surface once, so that it can say who=cloud. A refused one, a mute, and
// a resend that is not written again are not.
VT_TEST(gate_s7_written_cloud_commands_are_told_once) {
  CloudRig &r = up(owner_flags());
  vcore::Command command = vcore::Command::kMute;
  uint8_t zone = 0xEE;
  VT_CHECK(!r.role.take_written_command(&command, &zone));
  const uint16_t id = ask(r, kArmAway, 100);
  panel_ack(r);
  r.run_for(1000);
  VT_CHECK(r.wire_type(0xA1) == 1 && r.peer.acks_for(id) == 1);
  VT_CHECK(r.role.take_written_command(&command, &zone));
  VT_CHECK(command == vcore::Command::kArmAway && zone == 0);
  VT_CHECK(!r.role.take_written_command(&command, &zone));
  // The same request again (a resend) is not written again, so nothing new is told.
  (void) ask(r, kArmAway, 1000, id);
  VT_CHECK(!r.role.take_written_command(&command, &zone));
  const uint16_t cap = ask(r, kCapture, 100);
  panel_ack(r);
  r.run_for(1000);
  VT_CHECK(r.wire_type(0xAD) == 1 && r.peer.acks_for(cap) == 1);
  VT_CHECK(r.role.take_written_command(&command, &zone));
  VT_CHECK(command == vcore::Command::kCaptureRequest && zone == 0x03);
  VT_CHECK(!r.role.take_written_command(&command, &zone));
}

VT_TEST(gate_s7_a_refused_or_mute_frame_is_not_told) {
  CloudFlags f = owner_flags();
  f.allow_arm = false;
  CloudRig &r = up(f);
  vcore::Command command = vcore::Command::kMute;
  uint8_t zone = 0;
  (void) ask(r, kDisarm, 2000);
  VT_CHECK(r.wire_type(0xA1) == 0);
  VT_CHECK(!r.role.take_written_command(&command, &zone));
  f.allow_mute = true;
  CloudRig &r2 = up(f);
  const uint16_t id = ask(r2, kMuteA1, 100);
  panel_ack(r2);
  r2.run_for(1000);
  VT_CHECK(r2.wire_type(0xA1) == 1 && r2.peer.acks_for(id) == 1);
  VT_CHECK(!r2.role.take_written_command(&command, &zone));
}

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL

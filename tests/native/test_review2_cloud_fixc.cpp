// fixc: the open findings of the integration's second review, cloud area
// (the firmware's cloud review). Each test is the reviewer's experiment made a check, with
// a positive control so that it cannot pass because nothing happened at all.
#include <cstdio>
#include <cstring>

#include "vt.h"
#include "vc_aes.h"
#include "vc_cloud_gate.h"
#include "vc_dc09.h"
#include "vc_dl_cache.h"
#include "vc_map.h"
#include "vc_records.h"
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::CloudDrop;
using vcore::CloudFlags;
using vcore::ms_t;
using vt::CloudRig;

namespace {

struct Frame {
  uint8_t bytes[vcore::kPanelMaxFrame];
  size_t len = 0;
  Frame(std::initializer_list<uint8_t> body) {
    uint8_t b[vcore::kPanelMaxFrame];
    size_t n = 0;
    for (uint8_t x : body)
      b[n++] = x;
    len = vt::panel_frame(b, n, bytes);
  }
  ByteView view() const { return ByteView(bytes, len); }
};

const Frame kStatusRead{0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kArmAway{0xA1, 0x00, 0x00, 0x05, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kJunk{0x3D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};  // refused class
const Frame kHangup{0xAD, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kA5{0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kEnter{0x09};
const Frame kExit{0x0F};
const Frame k3C{0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const Frame kDenied{0x08, 0x43};
const uint8_t kPanelAckPl[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
const uint8_t kBuildCode[2] = {0x56, 0x78};  // the fixture download code

uint16_t ask(CloudRig &r, const Frame &f, ms_t run = 200, uint16_t id = 0) {
  const uint16_t got = r.peer.request(f.view(), id);
  r.run_for(run);
  return got;
}
void panel(CloudRig &r, const Frame &f) { r.panel(f.bytes, f.len); }
void panel_ack(CloudRig &r) { r.panel(kPanelAckPl, sizeof(kPanelAckPl)); }
void disarmed(CloudRig &r) {
  r.line.raw_status = 0x00;
  r.line.decode(0x00, 0x01);
}
void wait_up(CloudRig &r) {
  for (int k = 0; k < 4000 && !r.link.up(); k++)
    r.run_for(100);
}
CloudFlags owner() {
  CloudFlags f;
  f.allow_arm = true;
  f.allow_download = true;
  f.allow_images = true;
  f.allow_code_reads = true;
  f.download_code = kBuildCode;
  return f;
}
Frame login(uint8_t a, uint8_t b) { return Frame{0x24, 0x00, 0x00, a, b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}; }

}  // namespace

// ---------------------------------------------------------------------------- M1

// R2-1: a peer that steps each frame's id to the current mark forced one store write and sync
// per frame (50 of 50). The mark writes are now limited, whatever ids the peer picks.
VT_TEST(fixc_m1_peer_ids_do_not_force_a_mark_write_per_frame) {
  CloudRig &r = vt::cloud_rig(CloudFlags());
  VT_CHECK(r.connect());
  const uint32_t writes0 = r.store.writes, syncs0 = r.store.syncs;
  uint16_t id = r.link.mark();
  for (int i = 0; i < 50; i++) {
    r.peer.request(kJunk.view(), id);  // refused by G-C01, not acknowledged
    r.run_for(20);
    id = r.link.mark();
  }
  std::printf("fixc M1: 50 refused frames -> store writes %u, syncs %u\n", r.store.writes - writes0, r.store.syncs - syncs0);
  VT_CHECK(r.store.writes - writes0 <= vcore::kCloudMarkBurst);
  VT_CHECK(r.store.syncs - syncs0 <= vcore::kCloudMarkBurst);
}

// The same with requests the role admits and answers, where each reply takes an id of ours.
// The writes stay bounded, and the replies still go once the next write is allowed.
VT_TEST(fixc_m1_admitted_reads_with_stepped_ids_stay_bounded) {
  CloudRig &r = vt::cloud_rig(CloudFlags());
  VT_CHECK(r.connect());
  const uint32_t writes0 = r.store.writes;
  const size_t a5_0 = r.peer.bba_class(0xA5);
  for (int i = 0; i < 30; i++) {
    r.peer.request(kStatusRead.view(), r.link.mark());
    r.run_for(100);
    panel_ack(r);
    panel(r, kA5);
    r.run_for(400);
  }
  const uint32_t writes = r.store.writes - writes0;
  std::printf("fixc M1: 30 admitted reads at the mark -> store writes %u, A5 up %zu\n", writes, r.peer.bba_class(0xA5) - a5_0);
  VT_CHECK(writes <= vcore::kCloudMarkBurst + 1);
  VT_CHECK(r.peer.bba_class(0xA5) - a5_0 >= 1);  // positive control: replies went up
  // An id is never originated past the mark that is in the store.
  const vcore::Loaded<vcore::MsgIdRecord> rec = vcore::load<vcore::MsgIdRecord>(r.store);
  VT_CHECK(rec.state == vcore::Status::kOk);
  VT_CHECK(r.link.last_msg_id() == 0 || !vcore::cloud_msg_id_ahead(r.link.last_msg_id(), rec.value.mark) ||
           r.link.last_msg_id() == rec.value.mark);
}

// ---------------------------------------------------------------------------- m1

// R2-2: one refused junk request and a hang-up kept the 1 s redial for ever (60 dials in 66 s).
VT_TEST(fixc_m1_hangup_after_a_refused_request_takes_the_backoff) {
  CloudRig &r = vt::cloud_rig(CloudFlags());
  VT_CHECK(r.connect());
  const uint32_t dials0 = r.link.stats().dials;
  for (int i = 0; i < 60; i++) {
    if (!r.link.up())
      r.run_for(10);
    r.peer.request(kJunk.view());
    r.peer.request(kHangup.view());
    r.run_for(1100);
  }
  std::printf("fixc m1: %u dials in 66 s, fast %u, backoff now %lld ms\n", r.link.stats().dials - dials0,
              r.link.stats().redials_fast, static_cast<long long>(r.link.backoff_ms()));
  VT_CHECK(r.link.stats().dials - dials0 < 20);
  VT_CHECK(r.link.stats().redials_fast == 0);
}

// The control: a session in which the cloud polled (a request served) still gets the 1 s redial.
VT_TEST(fixc_m1_hangup_after_a_served_poll_redials_after_one_second) {
  CloudRig &r = vt::cloud_rig(CloudFlags());
  VT_CHECK(r.connect());
  ask(r, kStatusRead, 100);
  panel_ack(r);
  panel(r, kA5);
  r.run_for(1500);
  const uint32_t dials0 = r.link.stats().dials;
  r.peer.request(kHangup.view());
  r.run_for(vcore::kCloudRedialAfterHangupMs + 200);
  VT_CHECK(r.link.stats().dials == dials0 + 1);
  VT_CHECK(r.link.stats().redials_fast == 1);
}

// ---------------------------------------------------------------------------- M2

namespace {
size_t clear_nak(uint8_t *raw, int64_t stamp_s) {
  char stamp[vcore::kDc09StampLen + 1];
  (void) vcore::dc09_format_stamp(stamp_s, stamp);
  char span[200];
  const int n = std::snprintf(span, sizeof(span), "\"NAK\"0000L0#1A2B3C[]%s", stamp);
  const uint16_t crc = vcore::crc16_arc(ByteView(reinterpret_cast<const uint8_t *>(span), static_cast<size_t>(n)));
  char head[10];
  std::snprintf(head, sizeof(head), "%04X%04X", static_cast<unsigned>(crc), static_cast<unsigned>(n));
  raw[0] = 0x0A;
  std::memcpy(raw + 1, head, 8);
  std::memcpy(raw + 9, span, static_cast<size_t>(n));
  raw[9 + n] = 0x0D;
  return static_cast<size_t>(10 + n);
}
}  // namespace

// R2-5: with a DC-09 key, one clear NAK stamped in the past moved the clock offset and a sealed
// arm recorded fifteen minutes earlier was written to the panel a second time.
VT_TEST(fixc_m2_clear_nak_does_not_reopen_replay) {
  static vcore::SoftAesCbc cipher;
  static const uint8_t key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  (void) cipher.set_key(ByteView(key, sizeof(key)));
  CloudFlags f;
  f.allow_arm = true;
  CloudRig &r = vt::cloud_rig(f);
  r.cfg.cipher = &cipher;
  r.peer.cipher = &cipher;
  const int64_t T = 1800000000;
  r.peer.wall_s = T;
  r.link.set_wall(vcore::WallTime{T, true}, r.now());
  VT_CHECK(r.connect());
  ask(r, kArmAway, 100);
  panel_ack(r);
  r.run_for(3000);
  VT_CHECK(r.wire_type(0xA1) == 1);  // positive control: the sealed arm was written once
  static uint8_t recorded[1024];
  const size_t recorded_len = r.peer.last_raw_len;
  std::memcpy(recorded, r.peer.last_raw, recorded_len);
  r.peer.hang_up_tcp();
  r.run_for(600000, 100);
  r.auto_ack = false;
  r.peer.hang_up_tcp();
  wait_up(r);
  VT_CHECK(r.link.up());
  VT_CHECK(r.link.pending());  // the hello waits for its ACK
  uint8_t raw[256];
  const size_t n = clear_nak(raw, T + 5);
  const uint32_t resends0 = r.link.stats().resends;
  r.peer.raw(ByteView(raw, n));
  r.run_for(10);
  VT_CHECK(r.link.stats().resends == resends0 + 1);  // the NAK still makes us resend
  r.peer.raw(ByteView(recorded, recorded_len));
  r.run_for(10);
  panel_ack(r);
  r.run_for(2000);
  std::printf("fixc M2: replayed sealed arm after a clear NAK: A1 on wire %zu\n", r.wire_type(0xA1));
  VT_CHECK(r.wire_type(0xA1) == 1);
}

// ---------------------------------------------------------------------------- M3

// R2-6: a login whose code is not the build's download code is never written.
VT_TEST(fixc_m3_cloud_login_with_another_code_is_refused) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  for (uint8_t guess = 0; guess < 6; guess++) {
    const uint16_t id = ask(r, login(0x11, guess), 1500);
    VT_CHECK(r.peer.acks_for(id) == 0);
  }
  VT_CHECK(r.wire_type(0x24) == 0);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kWrongCode)] == 6);
  // One byte right is not enough.
  ask(r, login(kBuildCode[0], 0x00), 1500);
  VT_CHECK(r.wire_type(0x24) == 0);
  // The positive control: the build's own code is written.
  ask(r, login(kBuildCode[0], kBuildCode[1]), 1500);
  VT_CHECK(r.wire_type(0x24) == 1);
}

// Fail closed: with no download code in the build no cloud login is written.
VT_TEST(fixc_m3_no_build_code_means_no_cloud_login) {
  CloudFlags f = owner();
  f.download_code = nullptr;
  CloudRig &r = vt::cloud_rig(f);
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  ask(r, login(kBuildCode[0], kBuildCode[1]), 1500);
  VT_CHECK(r.wire_type(0x24) == 0);
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == 1);  // a 09 carries no code
}

namespace {
// One cloud cycle with the build's code, answered 08 by the panel, then the cloud's exit.
void denied_cycle(CloudRig &r, bool late) {
  ask(r, login(kBuildCode[0], kBuildCode[1]), late ? 2500 : 1500);
  panel(r, kDenied);
  r.run_for(300);
  ask(r, kExit, 300);
  panel_ack(r);
  r.run_for(12000);
}
}  // namespace

// G-N07 for the cloud: after a denied cloud login, no cloud login (24 or 09) is written for
// kCloudLoginDeniedHoldMs, and the next one after that is.
VT_TEST(fixc_m3_denied_cloud_login_holds_every_cloud_login) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  denied_cycle(r, false);
  VT_CHECK(r.wire_type(0x24) == 1);  // the first one was written
  ask(r, login(kBuildCode[0], kBuildCode[1]), 1500);
  ask(r, kExit, 300);
  r.run_for(12000);
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x24) == 1 && r.wire_type(0x09) == 0);
  VT_CHECK(r.role.stats().drops[static_cast<size_t>(CloudDrop::kLoginHeld)] >= 2);
  // After the hold.
  r.run_for(vcore::kCloudLoginDeniedHoldMs, 1000);
  wait_up(r);
  disarmed(r);
  r.run_for(11000);
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == 1);
}

// The same when the 08 comes after the login's own reply window has closed.
VT_TEST(fixc_m3_late_denial_still_holds_cloud_logins) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  denied_cycle(r, true);
  VT_CHECK(r.wire_type(0x24) == 1);
  ask(r, login(kBuildCode[0], kBuildCode[1]), 1500);
  VT_CHECK(r.wire_type(0x24) == 1);
}

// ---------------------------------------------------------------------------- M3b

// R2-10: 09 then AD 0A in one burst. The role forgot its session ask, the scheduler granted it
// later and spent a login token with nothing on the wire (ten tokens, zero 09 frames).
VT_TEST(fixc_m3b_enter_then_hangup_spends_no_token) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  const uint32_t l0 = r.line.line.stats().logins;
  for (int i = 0; i < 10; i++) {
    wait_up(r);
    r.peer.request(kEnter.view());
    r.peer.request(kHangup.view());
    r.run_for(25000);
  }
  std::printf("fixc M3b: 10 bursts: budget logins +%u, 09 on wire %zu\n", r.line.line.stats().logins - l0, r.wire_type(0x09));
  VT_CHECK(r.line.line.stats().logins - l0 == r.wire_type(0x09));
  // Positive control: a real 09 still spends one token and goes on the wire.
  wait_up(r);
  disarmed(r);
  r.run_for(11000);
  const uint32_t l1 = r.line.line.stats().logins;
  const size_t w1 = r.wire_type(0x09);
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == w1 + 1 && r.line.line.stats().logins == l1 + 1);
}

// A grant whose login is never written spends no token: here the scheduler grants an ask
// that the role no longer knows, and the role releases it at once with nothing written.
VT_TEST(fixc_m3b_grant_without_a_login_spends_no_token) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  const uint32_t l0 = r.line.line.stats().logins;
  const uint8_t t0 = r.line.line.tokens();
  const vcore::Result<uint16_t> ticket = r.line.line.request_session(vcore::LineOwner::kCloud, vcore::LoginSpender::kCloud, r.now());
  VT_CHECK(ticket.ok());
  r.run_for(20000);
  std::printf("fixc M3b: unknown grant: logins +%u, tokens %u -> %u\n", r.line.line.stats().logins - l0, t0, r.line.line.tokens());
  VT_CHECK(r.wire_type(0x09) == 0 && r.wire_type(0x24) == 0);
  VT_CHECK(r.line.line.stats().logins == l0);
  VT_CHECK(r.line.line.tokens() >= t0);
  // Positive control: the cloud's own 09 is granted, written and charged.
  ask(r, kEnter, 1500);
  VT_CHECK(r.wire_type(0x09) == 1 && r.line.line.stats().logins == l0 + 1);
}

// R2-11: probe cycles (09, 0F never commit) drained the shared budget to the cloud's reserve
// in 564 s. Real cloud cycles now have an allowance of their own.
VT_TEST(fixc_m3b_probe_cycles_are_limited) {
  CloudRig &r = vt::cloud_rig(owner());
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  const uint8_t t0 = r.line.line.tokens();
  const ms_t start = r.now();
  for (int i = 0; i < 40; i++) {
    wait_up(r);
    r.peer.request(kEnter.view());
    r.run_for(1500);
    r.panel(k3C.bytes, k3C.len);
    r.run_for(200);
    r.peer.request(kExit.view());
    r.run_for(200);
    panel_ack(r);
    r.run_for(11000);
    r.peer.request(kHangup.view());
    r.run_for(1200);
  }
  const ms_t secs = (r.now() - start) / 1000;
  std::printf("fixc M3b: %lld s of probes: tokens %u -> %u, 09 on wire %zu\n", static_cast<long long>(secs), t0,
              r.line.line.tokens(), r.wire_type(0x09));
  VT_CHECK(r.wire_type(0x09) >= 1);  // positive control
  VT_CHECK(r.wire_type(0x09) <= vcore::kCloudCycleBurst + static_cast<size_t>(secs * 1000 / vcore::kCloudCycleRefillMs) + 1);
  // An automatic config login (needs kLoginReserveAuto + 1) still has its tokens.
  VT_CHECK(r.line.line.tokens() >= vcore::kLoginReserveAuto + 1);
}

// ---------------------------------------------------------------------------- M3c and m4

// R2-13: a 3E's length is two bytes. With the PowerMaster-30 map and code reads off, a 3E at
// 0x0180 for 0x0110 bytes (which covers 0x020E, a code) was judged as 16 bytes and written.
VT_TEST(fixc_m3c_wide_3e_is_refused) {
  CloudFlags f = owner();
  f.allow_code_reads = false;
  CloudRig &r = vt::cloud_rig(f);
  static const vcore::PanelMap map = vcore::PanelMap::find(8, 63).value;
  r.role.set_panel_map(&map);
  VT_CHECK(map.valid() && map.is_secret_address(0x0180, 0x110) && !map.is_secret_address(0x0180, 16));
  VT_CHECK(r.connect());
  disarmed(r);
  r.run_for(11000);
  ask(r, kEnter, 1500);
  r.panel(k3C.bytes, k3C.len);
  r.run_for(300);
  const Frame wide{0x3E, 0x80, 0x01, 0x10, 0x01, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
  const uint16_t wid = ask(r, wide, 500);
  VT_CHECK(r.wire_type(0x3E) == 0);
  VT_CHECK(r.peer.acks_for(wid) == 0);
  // The positive control: the same address for 16 bytes is not secret and is written.
  const Frame narrow{0x3E, 0x80, 0x01, 0x10, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
  ask(r, narrow, 500);
  VT_CHECK(r.wire_type(0x3E) == 1);
}

// m4: a 3E may not ask for more than one 3F carries, nor for 0 bytes (read as 256).
VT_TEST(fixc_m4_3e_length_is_bounded_in_the_gate) {
  const auto verdict = [](uint8_t lo, uint8_t hi) {
    const Frame f{0x3E, 0x00, 0x01, lo, hi, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
    return vcore::cloud_classify(f.view()).allowed();
  };
  VT_CHECK(verdict(0x01, 0x00));                                                        // the mock's read
  VT_CHECK(verdict(0x80, 0x00));                                                        // pyvisonic's blocks
  VT_CHECK(verdict(static_cast<uint8_t>(vcore::kPanelMaxFrame - 7), 0x00));              // the most one 3F carries
  VT_CHECK(!verdict(static_cast<uint8_t>(vcore::kPanelMaxFrame - 6), 0x00));
  VT_CHECK(!verdict(0x00, 0x00));
  VT_CHECK(!verdict(0x10, 0x01));
  VT_CHECK(!verdict(0x00, 0x01));
}

// The cache keys a read on its whole length: a 3E that differs only in the length's high byte
// is not answered with another read's bytes.
VT_TEST(fixc_m3c_cache_key_is_the_full_length) {
  vcore::DownloadCache cache;
  const Frame enter{0x09};
  const Frame read{0x3E, 0x00, 0x01, 0x10, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
  const Frame wide{0x3E, 0x00, 0x01, 0x10, 0x01, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
  const Frame exit{0x0F};
  const Frame answer{0x3F, 0x00, 0x01, 0x10, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                     0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11};
  ByteView reply;
  VT_CHECK(cache.decide(enter.view(), 0, &reply) == vcore::CacheAnswer::kReal);
  cache.real_login_written(0);
  cache.real_answer(enter.view(), k3C.view());
  cache.real_answer(read.view(), answer.view());
  cache.real_exit_written(100);
  VT_CHECK(cache.servable(200));
  VT_CHECK(cache.decide(enter.view(), 300, &reply) == vcore::CacheAnswer::kReply);
  VT_CHECK(cache.decide(read.view(), 400, &reply) == vcore::CacheAnswer::kReply);  // positive control
  VT_CHECK(cache.decide(wide.view(), 500, &reply) == vcore::CacheAnswer::kDrop);
  VT_CHECK(cache.decide(exit.view(), 600, &reply) == vcore::CacheAnswer::kAck);
}

#endif

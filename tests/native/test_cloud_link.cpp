// The cloud link (TCP 5001 session) on virtual time: the CL scenarios of line-scheduler.md
// section 12 that belong to the session, held to the reference session's behaviour
// (session.py) where it is kept, and the message id mark of options-and-state.md section 5.
// The one change on purpose: the redial after the cloud's routine hang-up is 1 s, not 10 s
// (proven live on 18 Dec 2026).
#include <cstdio>
#include <cstring>
#include <new>

#include "vt.h"
#include "vc_records.h"
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::CloudClose;
using vcore::CloudFlags;
using vcore::CloudLinkState;
using vcore::ms_t;
using vt::CloudRig;

namespace {

const uint8_t kStatusRead[] = {0x0D, 0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
const uint8_t kHangup[] = {0x0D, 0xAD, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x05, 0x0A};
const uint8_t kA5[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
const uint8_t kAck[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};

CloudFlags reads_only() { return CloudFlags(); }

// The id of the link's first VIS-BBA from frame `from` on.
uint16_t first_bba_id(const CloudRig &r, size_t from = 0) {
  const long i = r.peer.first_bba_from(from);
  return i < 0 ? 0 : r.peer.got[i].id;
}

// One request answered by the panel, so that the session counts as having served the cloud.
void serve_one(CloudRig &r) {
  r.peer.request(ByteView(kStatusRead, sizeof(kStatusRead)));
  r.run_for(100);
  r.panel(kAck, sizeof(kAck));
  r.panel(kA5, sizeof(kA5));
  r.run_for(1500);
}

}  // namespace

// CL-01: the hello goes first, with the first id from the store's mark; the mark is written
// before the link opens, and the next start begins after it (no id reused across a restart).
VT_TEST(cl01_hello_first_with_ids_from_the_mark) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  VT_CHECK(std::strcmp(r.peer.got[0].type, "VIS-BBA") == 0);
  VT_CHECK(r.peer.got[0].len == 4 && r.peer.got[0].payload[1] == 0x06);
  VT_CHECK(r.peer.got[0].id == vcore::kCloudStartId);
  const vcore::Loaded<vcore::MsgIdRecord> mark = vcore::load<vcore::MsgIdRecord>(r.store);
  VT_CHECK(mark.state == vcore::Status::kOk && mark.value.mark == vcore::kCloudStartId + vcore::kMsgIdReserve);
  // A restart: a new link on the same store.
  alignas(vcore::CloudLink) static unsigned char again[sizeof(vcore::CloudLink)];
  r.link.stop(r.now());
  vcore::CloudLink *second = new (again) vcore::CloudLink(r.peer, r.store, r.random, r.log);
  r.peer.link = second;
  r.peer.count = 0;
  second->start(r.cfg, &r.role, r.now());
  second->tick(r.now());
  r.peer.accept();
  VT_CHECK(r.peer.count >= 1 && r.peer.got[0].id == vcore::kCloudStartId + vcore::kMsgIdReserve);
  second->~CloudLink();
  r.peer.link = &r.link;
}

// CL-01: one counter for both ends. A request id ahead of ours moves ours on.
VT_TEST(cl01_ids_follow_the_cloud) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  r.peer.request(ByteView(kStatusRead, sizeof(kStatusRead)), 7000);
  r.run_for(100);
  const size_t from = r.peer.count;
  r.panel(kAck, sizeof(kAck));
  r.panel(kA5, sizeof(kA5));
  r.run_for(1500);
  VT_CHECK(first_bba_id(r, from) == 7001);
  // The mark moved with the adopted id.
  VT_CHECK(r.link.mark() == 7000 + vcore::kMsgIdReserve);
}

// The id mark: with the store failing, ids up to the mark still go; at the mark the link holds.
VT_TEST(cl01_ids_hold_at_the_mark_when_the_store_fails) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  r.store.fail_write = true;
  // Push our counter close to the mark with a cloud id.
  const uint16_t near = static_cast<uint16_t>(r.link.mark() - 2);
  r.peer.request(ByteView(kStatusRead, sizeof(kStatusRead)), near);
  r.run_for(100);
  r.panel(kAck, sizeof(kAck));
  r.panel(kA5, sizeof(kA5));
  r.run_for(1500);
  const size_t sent = r.peer.count_type("VIS-BBA");
  r.peer.request(ByteView(kStatusRead, sizeof(kStatusRead)));  // id near + 2: the mark itself
  r.run_for(100);
  r.panel(kAck, sizeof(kAck));
  r.panel(kA5, sizeof(kA5));
  r.run_for(1500);
  VT_CHECK(r.peer.count_type("VIS-BBA") == sent);  // held: no id at or past the mark
  r.store.fail_write = false;
  r.run_for(vcore::kCloudMarkRetryMs + 100);
  VT_CHECK(r.peer.count_type("VIS-BBA") == sent + 1);
}

// CL-05: our frame is resent after 5 s without an ACK, twice, and the link closes after the
// third try. A duplicate ACK is ignored; an ACK with a later unknown id clears what waits.
VT_TEST(cl05_resend_after_five_seconds_and_close_after_the_third) {
  CloudRig &r = vt::cloud_rig(reads_only());
  r.auto_ack = false;
  r.link.start(r.cfg, &r.role, r.now());
  r.run_for(50);
  VT_CHECK(r.link.up() && r.peer.count_type("VIS-BBA") == 1);
  r.run_for(vcore::kCloudAckTimeoutMs);
  VT_CHECK(r.peer.count_type("VIS-BBA") == 2);
  VT_CHECK(r.peer.got[1].id == r.peer.got[0].id);
  r.run_for(vcore::kCloudAckTimeoutMs);
  VT_CHECK(r.peer.count_type("VIS-BBA") == 3);
  r.run_for(vcore::kCloudAckTimeoutMs);
  VT_CHECK(!r.link.up());
  VT_CHECK(r.link.last_close() == CloudClose::kNoAck);
  // "no ACK" keeps the backoff growing.
  VT_CHECK(r.link.backoff_ms() == 2 * vcore::kCloudBackoffInitialMs);
}

VT_TEST(cl05_ack_matching) {
  CloudRig &r = vt::cloud_rig(reads_only());
  r.auto_ack = false;
  r.link.start(r.cfg, &r.role, r.now());
  r.run_for(50);
  const uint16_t hello = r.peer.got[0].id;
  r.peer.ack(hello);
  r.run_for(10);
  VT_CHECK(!r.link.pending());
  r.peer.ack(hello);  // a duplicate
  r.run_for(10);
  VT_CHECK(!r.link.pending());
  serve_one(r);  // a reply goes up and waits for its ACK
  VT_CHECK(r.link.pending());
  r.peer.ack(static_cast<uint16_t>(r.link.last_msg_id() + 3));  // later, unknown: clears the oldest
  r.run_for(10);
  VT_CHECK(!r.link.pending());
  // A DUH for our frame drops it.
  serve_one(r);
  VT_CHECK(r.link.pending());
  static const uint8_t empty[] = {0};
  r.peer.send_frame("DUH", ByteView(empty, 0), r.link.last_msg_id());
  r.run_for(10);
  VT_CHECK(!r.link.pending());
}

// CL-06: the cloud's disconnect is acknowledged with the same id, the link closes once the
// ACK has left, and it dials again after 1 s when the cloud made a request on it.
VT_TEST(cl06_hangup_is_acknowledged_and_redialled_after_one_second) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  serve_one(r);
  // The ACK of the hang-up leaves in pieces: the link waits for the last byte.
  r.peer.window = 7;
  const uint16_t id = r.peer.request(ByteView(kHangup, sizeof(kHangup)));
  VT_CHECK(r.link.state() == CloudLinkState::kClosing);
  r.run_for(200);
  VT_CHECK(r.peer.acks_for(id) == 1);
  VT_CHECK(!r.link.up() && r.link.state() != CloudLinkState::kClosing);
  r.peer.window = 1 << 20;
  const uint32_t connects = r.peer.connects;
  r.run_for(vcore::kCloudRedialAfterHangupMs + 50);
  VT_CHECK(r.peer.connects == connects + 1);
  VT_CHECK(r.link.stats().redials_fast == 1);
}

// CL-06: a hang-up with no request on the link takes the growing backoff; so does a connect
// that fails. A stable link that ended normally starts the backoff again.
VT_TEST(cl06_backoff_rules) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  r.peer.request(ByteView(kHangup, sizeof(kHangup)));
  r.run_for(10);
  VT_CHECK(r.link.not_before() == r.now() - 10 + vcore::kCloudBackoffInitialMs || r.link.not_before() >= r.now());
  const uint32_t connects = r.peer.connects;
  r.run_for(vcore::kCloudRedialAfterHangupMs + 100);
  VT_CHECK(r.peer.connects == connects);  // no fast redial: the cloud asked for nothing
  r.run_for(vcore::kCloudBackoffInitialMs);
  VT_CHECK(r.peer.connects == connects + 1);
  // Refused dials double the wait up to the ceiling.
  r.peer.hang_up_tcp();
  r.peer.refuse = true;
  ms_t last = r.link.backoff_ms();
  for (int i = 0; i < 12; i++) {
    r.run_for(vcore::kCloudBackoffMaxMs + 10, 100);
    VT_CHECK(r.link.backoff_ms() >= last);
    last = r.link.backoff_ms();
  }
  VT_CHECK(r.link.backoff_ms() == vcore::kCloudBackoffMaxMs);
  // A link that stays up past kCloudStableAfterMs and ends normally starts again.
  r.peer.refuse = false;
  r.run_for(vcore::kCloudBackoffMaxMs + 100, 100);
  VT_CHECK(r.link.up());
  r.run_for(vcore::kCloudStableAfterMs + 1000, 100);
  r.peer.hang_up_tcp();
  r.run_for(10);
  VT_CHECK(r.link.backoff_ms() == 2 * vcore::kCloudBackoffInitialMs);
}

// A connect that is never answered ends at kCloudConnectTimeoutMs.
VT_TEST(cl06_connect_timeout) {
  CloudRig &r = vt::cloud_rig(reads_only());
  r.auto_accept = false;
  r.link.start(r.cfg, &r.role, r.now());
  r.run_for(50);
  VT_CHECK(r.link.state() == CloudLinkState::kConnecting);
  r.run_for(vcore::kCloudConnectTimeoutMs);
  VT_CHECK(r.link.state() == CloudLinkState::kWaiting);
  VT_CHECK(r.link.stats().connect_failures == 1);
}

// CL-07: pause and resume. Pausing closes the link; resuming waits kCloudResumeDelayMs; a
// pause that flaps does not dial before the backoff allows it.
VT_TEST(cl07_pause_and_resume_keep_the_backoff) {
  CloudRig &r = vt::cloud_rig(reads_only());
  VT_CHECK(r.connect());
  r.role.set_paused(true, r.now());
  VT_CHECK(!r.link.up() && r.link.state() == CloudLinkState::kPaused);
  const ms_t held = r.link.not_before();
  const uint32_t connects = r.peer.connects;
  for (int i = 0; i < 5; i++) {
    r.role.set_paused(false, r.now());
    r.run_for(500);
    r.role.set_paused(true, r.now());
    r.run_for(500);
  }
  VT_CHECK(r.peer.connects == connects);
  r.role.set_paused(false, r.now());
  r.run_for(vcore::kCloudResumeDelayMs + (held > r.now() ? held - r.now() : 0) + 100);
  VT_CHECK(r.link.up());
}

// CL-08: the receive watchdog, and the idle hello when it is configured.
VT_TEST(cl08_rx_watchdog_and_idle_hello) {
  CloudRig &r = vt::cloud_rig(reads_only());
  r.cfg.idle_hello_ms = 30000;
  VT_CHECK(r.connect());
  const size_t hellos = r.peer.count_type("VIS-BBA");
  r.run_for(30100, 100);
  VT_CHECK(r.peer.count_type("VIS-BBA") == hellos + 1);
  // ACKs keep the link alive only as received data; with the peer silent the watchdog ends it.
  r.auto_ack = false;
  r.run_for(vcore::kCloudRxWatchdogMs + 1000, 100);
  VT_CHECK(r.link.last_close() == CloudClose::kWatchdog || r.link.last_close() == CloudClose::kNoAck);
}

// haent (verifier): the stamps `Cloud state` reads. A refused dial and a connect that times
// out each set dial_failed(); the first frame of the cloud that opens (the ACK of our hello)
// sets last_good() at its time and clears dial_failed().
VT_TEST(haent_last_good_and_dial_failed_follow_the_link) {
  CloudRig &r = vt::cloud_rig(reads_only());
  ms_t at = 0;
  VT_CHECK(!r.link.last_good(&at) && !r.link.dial_failed());
  // A connect that is never answered: the timeout path (end_session, never up).
  r.auto_accept = false;
  r.link.start(r.cfg, &r.role, r.now());
  r.run_for(vcore::kCloudConnectTimeoutMs + 50);
  VT_CHECK(r.link.stats().connect_failures == 1);
  VT_CHECK(r.link.dial_failed() && !r.link.last_good(&at));
  r.link.stop(r.now());
  // A refused dial: the path in dial().
  CloudRig &q = vt::cloud_rig(reads_only());
  q.peer.refuse = true;
  q.link.start(q.cfg, &q.role, q.now());
  q.run_for(50);
  VT_CHECK(q.link.stats().connect_failures >= 1);
  VT_CHECK(q.link.dial_failed() && !q.link.last_good(&at));
  // The cloud takes the next dial and acknowledges the hello.
  q.peer.refuse = false;
  const ms_t before = q.now();
  q.run_for(q.link.backoff_ms() + 100);
  VT_CHECK(q.link.up());
  VT_CHECK(q.link.last_good(&at) && at > before && at <= q.now());
  VT_CHECK(!q.link.dial_failed());
}

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL

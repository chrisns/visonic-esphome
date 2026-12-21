// The integration's arena bookkeeping (vc_cloud_side.h): the reassembler never writes into a
// slot a fetch reads, a resend of a file in hand is not offered twice, a file that finds no
// slot is read past and acknowledged good (F6, round 2: the master no longer holds the image
// acknowledgement; may_ack only says whether a slot is free), a lost picture is filled for the
// cloud (R-09), and Home Assistant's capture event names the shelf's file.
// Cloud posting itself is proven end to end (tests/cloud_rig, make integ-e2e).
#include <cstdio>
#include <cstring>
#include <new>

#include "vc_cloud_side.h"
#include "vc_core.h"
#include "vc_panel_reader.h"
#include "vc_records.h"
#include "vt.h"
#include "vt_rig.h"
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

namespace {

using vcore::ByteView;
using vcore::ms_t;

constexpr uint8_t kZone = 4;
constexpr size_t kFile = 300;

// A whole F4 frame around a body: 0D F4 body <crc lo> <crc hi> 0A. The decoder checks no
// checksum of its own (the reader did), so two zero bytes stand in.
size_t f4_frame(const uint8_t *body, size_t n, uint8_t *out) {
  out[0] = 0x0D;
  out[1] = 0xF4;
  std::memcpy(out + 2, body, n);
  out[2 + n] = 0;
  out[3 + n] = 0;
  out[4 + n] = 0x0A;
  return n + 5;
}

uint16_t crc16(const uint8_t *b, size_t n) {
  uint16_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    crc = static_cast<uint16_t>(crc ^ (b[i] << 8));
    for (int k = 0; k < 8; k++)
      crc = (crc & 0x8000) != 0 ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

struct SideRig {
  vt::Rig rig;
  vcore::CloudSide side{rig.core};
  uint8_t seq = 0;

  SideRig() {
    vcore::PanelLink &link = rig.core.link();
    link.state.set_up(true);
    link.state.set_mode(vcore::MasterMode::kPowerlink);
    link.state.zone_rw(kZone)->present = true;
    link.decoder.set_reassemble_every_capture(true);
    (void) side.start(vcore::CloudUplinkConfig(), false, rig.clock.now_ms());
  }
  // One file of the capture: its header and its data, as the panel sends them. `fill` marks
  // the bytes so that a file written into the wrong slot is seen.
  // `via_master`: the frames go through the master, as the line hands them over, so that it
  // answers the file itself (the image acknowledgement and any hold of it).
  void send_file(uint8_t uid, uint8_t image_id, uint8_t total, bool last, uint8_t fill, bool via_master = false) {
    vcore::PanelLink &link = rig.core.link();
    const auto feed = [&](ByteView f, ms_t at) {
      if (via_master)
        link.master.on_line(vcore::LineNote{vcore::LineNoteKind::kFrame, 0, vcore::Status::kOk, f});
      else
        link.decoder.on_panel_frame(f, at);
    };
    uint8_t file[kFile];
    std::memset(file, fill, sizeof(file));
    std::memcpy(file, "RIFF\0\0\0\0WAVE", 12);  // kept as a clip whatever its id
    const uint16_t crc = crc16(file, sizeof(file));
    uint8_t h[17] = {0x03, 0x00, seq, 0x0D, 0x00, kZone, uid, image_id, 0, 0, 0, static_cast<uint8_t>(last ? 1 : 0),
                     static_cast<uint8_t>(kFile & 0xFF), static_cast<uint8_t>(kFile >> 8), total,
                     static_cast<uint8_t>(crc & 0xFF), static_cast<uint8_t>(crc >> 8)};
    uint8_t frame[160];
    const ms_t now = rig.clock.now_ms();
    feed(ByteView(frame, f4_frame(h, sizeof(h), frame)), now);
    for (size_t at = 0; at < kFile; at += 100) {
      seq = static_cast<uint8_t>(seq + 0x10);
      uint8_t d[104] = {0x05, 0x00, seq, 100};
      std::memcpy(d + 4, file + at, 100);
      feed(ByteView(frame, f4_frame(d, sizeof(d), frame)), now);
    }
    seq = static_cast<uint8_t>(seq + 0x10);
  }
};

SideRig &fresh() {
  alignas(SideRig) static unsigned char storage[sizeof(SideRig)];
  static SideRig *r = nullptr;
  if (r != nullptr)
    r->~SideRig();
  r = new (storage) SideRig();
  return *r;
}

}  // namespace

// Two files, both pinned by a fetch: the third header finds no slot, and the bytes Home
// Assistant is reading do not change. Without the sink the reassembler took the slots in turn
// and wrote over the first file.
VT_TEST(integ_a_pinned_slot_is_never_written) {
  SideRig &r = fresh();
  r.send_file(0x21, 1, 0xFF, false, 0xA1);
  r.send_file(0x21, 2, 3, false, 0xA2);
  vcore::CaptureFile list[8];
  const size_t n = r.side.shelf().list(list, 8);
  VT_CHECK(n == 2);
  const ms_t now = r.rig.clock.now_ms();
  vcore::CaptureFile a, b;
  VT_CHECK(r.side.shelf().pin(list[0].capture_id, list[0].index, now + 4000, &a));
  VT_CHECK(r.side.shelf().pin(list[1].capture_id, list[1].index, now + 4000, &b));
  uint8_t before[kFile];
  std::memcpy(before, r.side.slot_bytes(0).data, kFile);
  VT_CHECK(!r.side.may_ack(now));
  r.send_file(0x21, 3, 3, true, 0xA3);
  VT_CHECK(std::memcmp(before, r.side.slot_bytes(0).data, kFile) == 0);
  VT_CHECK(r.side.slot_bytes(0).data[20] == 0xA1);
  VT_CHECK(r.side.slot_bytes(1).data[20] == 0xA2);
  VT_CHECK(r.side.stats().files == 2);
  // Unpinned and past nothing else: the held slot may be taken by the next file.
  r.side.shelf().unpin(a.capture_id, a.index, true);
  VT_CHECK(r.side.may_ack(now));
  r.send_file(0x21, 3, 3, true, 0xA3);
  VT_CHECK(r.side.stats().files == 3);
}

// FS-13: the same zone and capture id after kCaptureIdleMs of silence is a new capture, not a
// run of resends. Before, cap_ was never cleared and every file of it was dropped as a resend.
VT_TEST(integ_same_uid_after_the_idle_time_is_a_new_capture) {
  SideRig &r = fresh();
  r.send_file(0x24, 1, 0xFF, false, 0xD1);
  r.send_file(0x24, 2, 2, true, 0xD2);
  VT_CHECK(r.side.stats().offered == 2);
  r.rig.clock.now += vcore::kCaptureIdleMs + 1000;
  r.send_file(0x24, 1, 0xFF, false, 0xD3);
  VT_CHECK(r.side.stats().offered == 3);
  VT_CHECK(r.side.stats().duplicates == 0);
}

// The panel sends every file three times on this panel (film-streaming.md section 1): a
// resend of a file in hand is acknowledged by the decoder but offered only once.
VT_TEST(integ_a_resent_file_is_offered_once) {
  SideRig &r = fresh();
  r.send_file(0x22, 1, 0xFF, false, 0xB1);
  r.send_file(0x22, 1, 2, false, 0xB1);
  r.send_file(0x22, 2, 2, true, 0xB2);
  VT_CHECK(r.side.stats().files == 3);
  VT_CHECK(r.side.stats().duplicates == 1);
  VT_CHECK(r.side.stats().offered == 2);
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 2);
  // Home Assistant's capture event names the shelf's capture id and index.
  {
    vcore::PanelLink &link = r.rig.core.link();
    vcore::DecodeEvent de;
    while (link.state.next_event(&de))
      link.model.take(de);
  }
  vcore::PanelEvent ev;
  int files = 0;
  bool named = true;
  while (r.rig.core.link().model.next_event(ev)) {
    if (ev.kind != vcore::PanelEventKind::kCaptureFile)
      continue;
    std::printf("     ev id %08x index %u (list %08x)\n", (unsigned) ev.capture_id, ev.index, (unsigned) list[0].capture_id);
    named = named && ev.capture_id == list[0].capture_id && ev.index == static_cast<uint8_t>(files + 1);
    files++;
  }
  VT_CHECK(files >= 2);
  VT_CHECK(named);
}

namespace {
// Every surface event of the panel model, after the decoder's events are handed over.
size_t drain_events(SideRig &r, vcore::PanelEvent *out, size_t cap) {
  vcore::PanelLink &link = r.rig.core.link();
  vcore::DecodeEvent de;
  while (link.state.next_event(&de))
    link.model.take(de);
  size_t n = 0;
  vcore::PanelEvent ev;
  while (link.model.next_event(ev))
    if (n < cap)
      out[n++] = ev;
  return n;
}
}  // namespace

// camera (19 Dec 2026): the capture file event says which file is the last of the capture
// (ha-surface.md, the `last` field: 1 on the last file, else 0). The real core left it 0 on
// every file; only the fake panel of the 6b contract set it.
VT_TEST(camera_the_last_file_of_a_capture_is_marked_last) {
  SideRig &r = fresh();
  r.send_file(0x24, 1, 0xFF, false, 0xD1);
  r.send_file(0x24, 2, 3, false, 0xD2);
  r.send_file(0x24, 0, 3, true, 0xD0);
  vcore::PanelEvent ev[16];
  const size_t n = drain_events(r, ev, 16);
  int files = 0, last = 0;
  bool last_is_last = false;
  for (size_t i = 0; i < n; i++) {
    if (ev[i].kind != vcore::PanelEventKind::kCaptureFile)
      continue;
    files++;
    last += ev[i].last ? 1 : 0;
    last_is_last = ev[i].last && ev[i].index == 3;
  }
  VT_CHECK(files == 3);
  VT_CHECK(last == 1);
  VT_CHECK(last_is_last);
}

// camera (19 Dec 2026): this panel sends every file three times, the last one included
// (film-streaming.md section 1). The capture ends once, with its files counted: each resend of
// the last file ended it again with 0 files, and Home Assistant's `Last capture` then read
// "<id>,4,0,last" for a capture that had brought all its files.
VT_TEST(camera_a_resent_last_file_does_not_end_the_capture_again) {
  SideRig &r = fresh();
  // The firmware hands the decoder's events to the model on every pass: so does this test.
  int ends = 0, files = 0;
  uint8_t counted = 0;
  const auto send = [&](uint8_t uid, uint8_t id, uint8_t total, bool last, uint8_t fill) {
    r.send_file(uid, id, total, last, fill);
    vcore::PanelEvent ev[16];
    const size_t n = drain_events(r, ev, 16);
    for (size_t i = 0; i < n; i++) {
      if (ev[i].kind == vcore::PanelEventKind::kCaptureFile)
        files++;
      if (ev[i].kind == vcore::PanelEventKind::kCaptureEnd) {
        ends++;
        counted = ev[i].files;
      }
    }
  };
  send(0x25, 1, 0xFF, false, 0xE1);
  send(0x25, 0, 2, true, 0xE0);
  send(0x25, 1, 2, false, 0xE1);
  send(0x25, 0, 2, true, 0xE0);
  send(0x25, 1, 2, false, 0xE1);
  send(0x25, 0, 2, true, 0xE0);
  VT_CHECK(files == 2);
  VT_CHECK(ends == 1);
  VT_CHECK(counted == 2);
  // A new capture after it still ends on its own, with its own files.
  send(0x26, 1, 0xFF, false, 0xF1);
  send(0x26, 0, 2, true, 0xF0);
  VT_CHECK(files == 4);
  VT_CHECK(ends == 2);
  VT_CHECK(counted == 2);
}

// camera (19 Dec 2026): the master writes a capture request to the panel at once and has no
// queue of its own (the panel queues a second capture itself). A request whose command ended
// well was sent: Home Assistant's `request_capture` answered `ignored_full` for every one.
VT_TEST(camera_a_capture_request_that_went_out_reads_sent) {
  SideRig &r = fresh();
  VT_CHECK(r.rig.core.link().model.capture_queued(1) == vcore::CaptureQueued::kSent);
  VT_CHECK(r.rig.core.link().model.view().captures_queued == 0);
}

// camera (19 Dec 2026): a capture Home Assistant asked for (request_capture) is Home
// Assistant's: the file and end events say origin `ha` (ha-surface.md). The real core said
// `panel` for every capture the cloud had not asked for.
VT_TEST(camera_a_capture_home_assistant_asked_for_says_ha) {
  SideRig &r = fresh();
  vcore::PanelMaster &master = r.rig.core.link().master;
  master.note_ha_capture(kZone, r.rig.clock.now_ms());
  r.send_file(0x27, 1, 0xFF, false, 0x71);
  r.send_file(0x27, 0, 2, true, 0x70);
  vcore::PanelEvent ev[16];
  size_t n = drain_events(r, ev, 16);
  int files = 0;
  bool ha = true;
  for (size_t i = 0; i < n; i++)
    if (ev[i].kind == vcore::PanelEventKind::kCaptureFile) {
      files++;
      ha = ha && ev[i].origin == vcore::CaptureOrigin::kHa;
    }
  VT_CHECK(files == 2);
  VT_CHECK(ha);
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 2 && list[0].origin == vcore::CaptureOrigin::kHa);
  // The next capture of the zone, which nobody asked for, is the panel's own.
  r.send_file(0x28, 1, 0xFF, false, 0x81);
  n = drain_events(r, ev, 16);
  bool panel = false;
  for (size_t i = 0; i < n; i++)
    if (ev[i].kind == vcore::PanelEventKind::kCaptureFile)
      panel = ev[i].origin == vcore::CaptureOrigin::kPanel;
  VT_CHECK(panel);
  // A request that no capture followed within kCaptureExpectMs is forgotten.
  master.note_ha_capture(kZone, r.rig.clock.now_ms());
  r.rig.clock.now += vcore::kCaptureExpectMs + 1;
  r.send_file(0x29, 1, 0xFF, false, 0x91);
  n = drain_events(r, ev, 16);
  panel = false;
  for (size_t i = 0; i < n; i++)
    if (ev[i].kind == vcore::PanelEventKind::kCaptureFile)
      panel = ev[i].origin == vcore::CaptureOrigin::kPanel;
  VT_CHECK(panel);
}

// The pacer the master asks before it acknowledges a good file: no while no slot could take
// the next file, yes the moment one could.
VT_TEST(integ_the_pacer_holds_while_no_slot_is_free) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  r.send_file(0x23, 1, 0xFF, false, 0xC1);
  VT_CHECK(!link.master.ack_held());
  // Pin the first file, then the second fills the other slot: nothing could take a third.
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 1);
  vcore::CaptureFile a;
  ms_t now = r.rig.clock.now_ms();
  VT_CHECK(r.side.shelf().pin(list[0].capture_id, list[0].index, now + 5000, &a));
  r.send_file(0x23, 2, 3, false, 0xC2);
  VT_CHECK(link.decoder.flags().image_ack_due);
  VT_CHECK(r.side.shelf().list(list, 8) == 2);
  vcore::CaptureFile b;
  VT_CHECK(r.side.shelf().pin(list[1].capture_id, list[1].index, now + 5000, &b));
  VT_CHECK(!r.side.may_ack(now));
  const uint32_t paced = r.side.stats().paced;
  VT_CHECK(paced >= 1);
  // The pin ends: a slot is free again and the acknowledgement may go.
  r.side.shelf().unpin(a.capture_id, a.index, true);
  VT_CHECK(r.side.may_ack(now));
}

// F6 (round 2): a file that finds no slot is read past the arena and acknowledged good at
// once, so the panel is never held for a slot. Nothing is written into the files being read,
// and the file counts as skipped, not kept. Before the fix it got no acknowledgement at all.
VT_TEST(integ_f6_a_file_with_no_slot_is_read_past_and_acknowledged_good) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  r.send_file(0x24, 1, 0xFF, false, 0xD1);
  r.send_file(0x24, 2, 3, false, 0xD2);
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 2);
  const ms_t now = r.rig.clock.now_ms();
  vcore::CaptureFile a, b;
  VT_CHECK(r.side.shelf().pin(list[0].capture_id, list[0].index, now + 5000, &a));
  VT_CHECK(r.side.shelf().pin(list[1].capture_id, list[1].index, now + 5000, &b));
  uint8_t keep0[kFile], keep1[kFile];
  std::memcpy(keep0, r.side.slot_bytes(0).data, kFile);
  std::memcpy(keep1, r.side.slot_bytes(1).data, kFile);
  link.decoder.clear_flags();
  r.send_file(0x24, 3, 3, false, 0xD3);
  VT_CHECK(link.decoder.flags().image_ack_due);
  VT_CHECK(link.decoder.flags().image_ack_status == 0);
  VT_CHECK(link.decoder.flags().image_ack_id == 3);
  VT_CHECK(std::memcmp(keep0, r.side.slot_bytes(0).data, kFile) == 0);
  VT_CHECK(std::memcmp(keep1, r.side.slot_bytes(1).data, kFile) == 0);
  VT_CHECK(r.side.stats().files == 2);
  VT_CHECK(r.side.stats().skipped == 1);
  VT_CHECK(r.side.stats().no_slot >= 1);
  // The panel's resend regime sends it again: with a slot free by then, that copy is kept
  // and offered, not taken for a resend of a file in hand.
  r.side.shelf().unpin(a.capture_id, a.index, true);
  link.decoder.clear_flags();
  r.send_file(0x24, 3, 3, true, 0xD3);
  VT_CHECK(link.decoder.flags().image_ack_due && link.decoder.flags().image_ack_status == 0);
  VT_CHECK(r.side.stats().files == 3);
  VT_CHECK(r.side.stats().duplicates == 0);
  VT_CHECK(r.side.stats().offered == 3);
  VT_CHECK(std::memcmp(keep1, r.side.slot_bytes(1).data, kFile) == 0);
}

// A file larger than a slot (captures.slot_size set low, or a big frame) was ignored with no
// acknowledgement, so the panel sent it again for ever. It is read past and answered like a
// file that finds no slot.
VT_TEST(integ_a_file_larger_than_a_slot_is_read_past_and_acknowledged) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  constexpr size_t kBig = vcore::kCaptureSlotBytes + 200;
  static uint8_t file[kBig];
  for (size_t i = 0; i < kBig; i++)
    file[i] = static_cast<uint8_t>(i * 7);
  const uint16_t crc = crc16(file, kBig);
  uint8_t h[17] = {0x03, 0x00, r.seq, 0x0D, 0x00, kZone, 0x30, 1, 0, 0, 0, 0,
                   static_cast<uint8_t>(kBig & 0xFF), static_cast<uint8_t>(kBig >> 8), 3,
                   static_cast<uint8_t>(crc & 0xFF), static_cast<uint8_t>(crc >> 8)};
  uint8_t frame[260];
  const ms_t now = r.rig.clock.now_ms();
  link.decoder.clear_flags();
  link.decoder.on_panel_frame(ByteView(frame, f4_frame(h, sizeof(h), frame)), now);
  for (size_t at = 0; at < kBig; at += 200) {
    r.seq = static_cast<uint8_t>(r.seq + 0x10);
    const size_t n = kBig - at < 200 ? kBig - at : 200;
    uint8_t d[204] = {0x05, 0x00, r.seq, static_cast<uint8_t>(n)};
    std::memcpy(d + 4, file + at, n);
    link.decoder.on_panel_frame(ByteView(frame, f4_frame(d, 4 + n, frame)), now);
  }
  VT_CHECK(link.decoder.flags().image_ack_due);
  VT_CHECK(link.decoder.flags().image_ack_status == 0);
  VT_CHECK(r.side.stats().skipped == 1);
}

// F6 (round 2), verifier: the master itself answers a good file at once while no slot could
// take the next one. Before the fix it asked the pacer and held the acknowledgement (up to
// kFilmPaceMaxMs), which put F4-07 past T-A06 end to end. The decoder half of the fix alone
// does not show this: only the master holds.
VT_TEST(integ_f6_the_master_never_holds_the_image_ack_for_a_slot) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  // The master runs and is past its probe (a status frame ends it), in PowerLink.
  link.master.start(r.rig.clock.now_ms(), 0);
  const uint8_t a5[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x00, 0x0A};
  link.master.on_line(vcore::LineNote{vcore::LineNoteKind::kFrame, 0, vcore::Status::kOk, ByteView(a5, sizeof(a5))});
  link.state.set_up(true);
  link.state.set_mode(vcore::MasterMode::kPowerlink);
  link.state.zone_rw(kZone)->present = true;
  link.decoder.set_reassemble_every_capture(true);
  VT_CHECK(link.master.step() != vcore::MasterStep::kProbe);
  r.send_file(0x26, 1, 0xFF, false, 0xF1, true);
  VT_CHECK(!link.master.ack_held());
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 1);
  const ms_t now = r.rig.clock.now_ms();
  vcore::CaptureFile a, b;
  VT_CHECK(r.side.shelf().pin(list[0].capture_id, list[0].index, now + 5000, &a));
  // The second file fills the other slot; once it is pinned too, nothing could take a third.
  r.send_file(0x26, 2, 3, false, 0xF2, true);
  VT_CHECK(r.side.shelf().list(list, 8) == 2);
  VT_CHECK(r.side.shelf().pin(list[1].capture_id, list[1].index, now + 5000, &b));
  VT_CHECK(!r.side.may_ack(now));
  VT_CHECK(!link.master.ack_held());
  // The third, not the last, finds no slot: read past and answered, never held.
  r.send_file(0x26, 3, 3, false, 0xF3, true);
  VT_CHECK(!link.master.ack_held());
  VT_CHECK(r.side.stats().skipped == 1);
}

// F6 (round 2): a copy with a bad CRC that found no slot is refused (status 1) as a kept one
// would be, so the panel sends it again; it is not counted as skipped.
VT_TEST(integ_f6_a_bad_copy_with_no_slot_is_refused_for_a_resend) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  r.send_file(0x25, 1, 0xFF, false, 0xE1);
  r.send_file(0x25, 2, 3, false, 0xE2);
  vcore::CaptureFile list[8];
  VT_CHECK(r.side.shelf().list(list, 8) == 2);
  const ms_t now = r.rig.clock.now_ms();
  vcore::CaptureFile a, b;
  VT_CHECK(r.side.shelf().pin(list[0].capture_id, list[0].index, now + 5000, &a));
  VT_CHECK(r.side.shelf().pin(list[1].capture_id, list[1].index, now + 5000, &b));
  link.decoder.clear_flags();
  // The header's CRC does not match the bytes that follow.
  uint8_t file[kFile];
  std::memset(file, 0xE3, sizeof(file));
  std::memcpy(file, "RIFF\0\0\0\0WAVE", 12);
  const uint16_t crc = static_cast<uint16_t>(crc16(file, sizeof(file)) ^ 0x5A5A);
  uint8_t h[17] = {0x03, 0x00, r.seq, 0x0D, 0x00, kZone, 0x25, 3, 0, 0, 0, 0,
                   static_cast<uint8_t>(kFile & 0xFF), static_cast<uint8_t>(kFile >> 8), 3,
                   static_cast<uint8_t>(crc & 0xFF), static_cast<uint8_t>(crc >> 8)};
  uint8_t frame[160];
  link.decoder.on_panel_frame(ByteView(frame, f4_frame(h, sizeof(h), frame)), now);
  for (size_t at = 0; at < kFile; at += 100) {
    r.seq = static_cast<uint8_t>(r.seq + 0x10);
    uint8_t d[104] = {0x05, 0x00, r.seq, 100};
    std::memcpy(d + 4, file + at, 100);
    link.decoder.on_panel_frame(ByteView(frame, f4_frame(d, sizeof(d), frame)), now);
  }
  r.seq = static_cast<uint8_t>(r.seq + 0x10);
  VT_CHECK(link.decoder.flags().image_ack_due);
  VT_CHECK(link.decoder.flags().image_ack_status == 1);
  VT_CHECK(r.side.stats().skipped == 0);
  VT_CHECK(r.side.stats().files == 2);
}

// F6 (round 2), R-09 option B: the lost picture ids that go before a post, in index order,
// only those below the post's own index.
VT_TEST(integ_f6_the_fill_plan_posts_lost_pictures_below_the_index_in_order) {
  uint8_t out[15];
  // Pictures 3 and 5 lost (indexes 2 and 4); picture 6 (index 5) is posted: both go first.
  VT_CHECK(vcore::film_fill_plan((1u << 3) | (1u << 5), 5, out, sizeof(out)) == 2);
  VT_CHECK(out[0] == 3 && out[1] == 5);
  // Picture 4 (index 3) is posted: only picture 3 is below it.
  VT_CHECK(vcore::film_fill_plan((1u << 3) | (1u << 5), 3, out, sizeof(out)) == 1);
  VT_CHECK(out[0] == 3);
  // Picture 10 lost and the audio clip is index 10 of 11: it is filled before the clip.
  VT_CHECK(vcore::film_fill_plan(1u << 10, 10, out, sizeof(out)) == 1);
  VT_CHECK(out[0] == 10);
  // Nothing lost, or nothing below: nothing to fill. Bit 0 (the clip's id) is never filled.
  VT_CHECK(vcore::film_fill_plan(0, 10, out, sizeof(out)) == 0);
  VT_CHECK(vcore::film_fill_plan(1u << 0, 10, out, sizeof(out)) == 0);
  VT_CHECK(vcore::film_fill_plan(1u << 7, 6, out, sizeof(out)) == 0);
  // The cap holds.
  VT_CHECK(vcore::film_fill_plan(0xFFFE, 15, out, 2) == 2);
}

// A cloud capture request for a zone of 10 or more is matched to the capture's header. The
// AD 0B carries the zone in binary, the F4 03 header in BCD: the side looked the tag up by the
// header's byte, so zone 12 (0x0C asked, 0x12 sent) was never the cloud's.
VT_TEST(integ_cloud_capture_tag_matches_zone_12) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  link.state.zone_rw(12)->present = true;
  vcore::CloudUplinkConfig up;
  up.host = "127.0.0.1";
  up.port = 5001;
  up.https_port = 8443;
  up.panel_id = "1a2b3c";
  up.flags.allow_images = true;
  VT_CHECK(r.side.start(up, true, r.rig.clock.now_ms()) == vcore::Status::kOk);
  (void) vcore::mark_first_boot(r.rig.store);
  link.line.load_budget();
  link.line.set_line_up(true);
  link.line.set_panel_type_known(true);
  const uint8_t body[] = {0xAD, 0x0B, 12, 0x0A, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  uint8_t req[32];
  const size_t n = vt::panel_frame(body, sizeof(body), req);
  r.side.uplink().role().on_cloud_request(ByteView(req, n), 7, r.rig.clock.now_ms());
  vcore::Command command = vcore::Command::kMute;
  uint8_t zone = 0;
  bool written = false;
  for (int i = 0; i < 300 && !written; i++) {
    r.rig.clock.now += 10;
    (void) link.state.update_partition(0x00, 0x00, r.rig.clock.now_ms());
    link.state.stamp_state(r.rig.clock.now_ms());
    link.line.tick(r.rig.clock.now_ms());
    r.side.uplink().role().tick(r.rig.clock.now_ms());
    written = r.side.uplink().role().take_written_command(&command, &zone);
  }
  VT_CHECK(written && command == vcore::Command::kCaptureRequest && zone == 12);
  // The capture's header, zone byte 0x12 (BCD for 12).
  const uint8_t h[17] = {0x03, 0x00, 0x00, 0x0D, 0x00, 0x12, 0x31, 1, 0, 0, 0, 0, 0x2C, 0x01, 0xFF, 0, 0};
  uint8_t frame[64];
  link.decoder.on_panel_frame(ByteView(frame, f4_frame(h, sizeof(h), frame)), r.rig.clock.now_ms());
  VT_CHECK(r.side.stats().cloud_captures == 1);
}

// Review 2 (config F1): inside a session of our own the panel reads installer programming or
// downloading. The view says own_session then, so that the surface keeps the value it showed
// and an arm from the alarm card is not dropped by ESPHome as "not disarmed".
VT_TEST(integ_own_session_is_shown_while_we_hold_the_line) {
  SideRig &r = fresh();
  vcore::PanelLink &link = r.rig.core.link();
  (void) vcore::mark_first_boot(r.rig.store);
  link.line.load_budget();
  link.line.set_line_up(true);
  link.line.set_panel_type_known(true);
  link.model.refresh(r.rig.clock.now_ms());
  VT_CHECK(!link.model.view().own_session);
  const auto t = link.line.request_session(vcore::LineOwner::kConfig, vcore::LoginSpender::kUser, r.rig.clock.now_ms());
  bool granted = false;
  for (int i = 0; i < 2000 && t.ok() && !granted; i++) {
    r.rig.clock.now += 10;
    // A fresh disarmed state on every pass, as the master's reads would give.
    (void) link.state.update_partition(0x00, 0x00, r.rig.clock.now_ms());
    link.state.stamp_state(r.rig.clock.now_ms());
    link.line.tick(r.rig.clock.now_ms());
    granted = link.line.session_held();
  }
  link.model.refresh(r.rig.clock.now_ms());
  VT_CHECK(granted);
  VT_CHECK(link.model.view().own_session);
  link.line.release_session(r.rig.clock.now_ms());
  link.model.refresh(r.rig.clock.now_ms());
  VT_CHECK(!link.model.view().own_session);
}

// haent: the words of `Cloud state` and the truth of `Cloud link`, case by case
// (docs/design/ha-entity-semantics.md section 3). The wiring is proven in test_fixt.cpp.
VT_TEST(haent_cloud_health_words_and_link) {
  using vcore::CloudClose;
  using vcore::CloudHealthIn;
  using vcore::CloudLinkState;
  using vcore::CloudStage;
  using vcore::cloud_health;
  const ms_t t = 10000000;
  CloudHealthIn in;
  in.now = t;
  // No cloud role: off, and the link off.
  VT_CHECK(cloud_health(in).stage == CloudStage::kOff && !cloud_health(in).link);
  in.on = true;
  // Started, nothing has worked yet.
  in.link = CloudLinkState::kWaiting;
  VT_CHECK(cloud_health(in).stage == CloudStage::kConnecting && !cloud_health(in).link);
  // The panel's session is up: in session, link on, even with no keep-alive.
  in.link = CloudLinkState::kUp;
  VT_CHECK(cloud_health(in).stage == CloudStage::kInSession && cloud_health(in).link);
  // The panel hung up 3 minutes after its last good frame: idle, link on until 240 s.
  in.link = CloudLinkState::kWaiting;
  in.last_close = CloudClose::kHangup;
  in.have_session_ok = true;
  in.session_ok_ms = t - 180000;
  VT_CHECK(cloud_health(in).stage == CloudStage::kIdle && cloud_health(in).link);
  in.session_ok_ms = t - vcore::kCloudHealthyMs;
  VT_CHECK(!cloud_health(in).link && cloud_health(in).stage == CloudStage::kConnecting);
  // A keep-alive worked a minute ago: that word wins over the session's comings and goings.
  in.have_poll_ok = true;
  in.poll_ok_ms = t - 60000;
  VT_CHECK(cloud_health(in).stage == CloudStage::kKeepAliveOk && cloud_health(in).link);
  in.link = CloudLinkState::kUp;
  VT_CHECK(cloud_health(in).stage == CloudStage::kKeepAliveOk && cloud_health(in).link);
  in.link = CloudLinkState::kConnecting;
  VT_CHECK(cloud_health(in).stage == CloudStage::kKeepAliveOk);
  // Three keep-alives failed: an error at once, the link on until the cloud's own timer.
  in.poll_failures_in_a_row = vcore::kKeepAliveWarnAfter;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorKeepAlive && cloud_health(in).link);
  in.poll_ok_ms = t - vcore::kCloudHealthyMs - 1;
  in.link = CloudLinkState::kWaiting;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorKeepAlive && !cloud_health(in).link);
  // Errors of the session, with nothing fresh.
  in.poll_failures_in_a_row = 0;
  in.last_close = CloudClose::kNoAck;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorNoAck);
  in.last_close = CloudClose::kNak;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorNak);
  in.last_close = CloudClose::kWatchdog;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorWatchdog);
  in.last_close = CloudClose::kClosedByPeer;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorClosed);
  in.dial_failed = true;
  VT_CHECK(cloud_health(in).stage == CloudStage::kErrorConnect && !cloud_health(in).link);
  // Paused: why, whatever else is true. A fresh keep-alive still keeps the link on.
  in.poll_ok_ms = t - 1000;
  in.paused = true;
  in.panel_reachable = false;
  VT_CHECK(cloud_health(in).stage == CloudStage::kWaitingForPanel && cloud_health(in).link);
  in.panel_reachable = true;
  VT_CHECK(cloud_health(in).stage == CloudStage::kPaused);
  // cloud.dry_run says so, below the pause; the link is still the cloud's truth.
  in.paused = false;
  in.dry_run = true;
  VT_CHECK(cloud_health(in).stage == CloudStage::kDryRun && cloud_health(in).link);
  in.dry_run = false;
  // A keep-alive stamped a little after the now of this pass is fresh, not ancient.
  in.paused = false;
  in.poll_ok_ms = t + 16;
  in.now = t;
  VT_CHECK(cloud_health(in).stage == CloudStage::kKeepAliveOk && cloud_health(in).link);
  // The monotonic now near its top: the subtraction still holds.
  in.now = static_cast<ms_t>(-1) - 5;
  in.poll_ok_ms = in.now - 1000;
  VT_CHECK(cloud_health(in).stage == CloudStage::kKeepAliveOk && cloud_health(in).link);
}

#endif

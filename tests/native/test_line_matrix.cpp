// The contention matrix (docs/design/line-scheduler.md section 11), one cell at a time.
//
// The expected cells below are transcribed from the design document, apart from
// vc_line_matrix.cpp. Each cell drives a real scheduler into the state of its column, asks for
// the request of its row, and reads the verdict off what happens on the wire:
//
//   SEND      written within 400 ms
//   PRE-EMPT  written after the request in the slot has had 400 ms, within 1 s
//   DEFER     not written within 1 s, and later either written or ended by its own limit
//   DROP      not written, and ended at once with kCancelled
//   REFUSE    the call itself answers an error
//   NEVER     the call answers kBadArgument and the scheduler counts a "never"; or, where
//             the design gives a reason that can be shown, that reason is checked
#include <cstdio>
#include <cstring>
#include <new>

#include "vt.h"
#include "vt_line_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::LineColumn;
using vcore::LineKind;
using vcore::LineNoteKind;
using vcore::LineOwner;
using vcore::ms_t;
using vcore::Status;

namespace {

// Matrix B as the design writes it. Columns: S-CFG S-CLD IMAGE M-DL AFTER FLOOD DELAY WAIT NOLINK STD.
// S send, D defer, X drop, R refuse, N never.
struct RowB {
  LineKind kind;
  const char *cells;
};
const RowB kDesignB[] = {
    {LineKind::kAck, "SSSSSXDXSS"},   {LineKind::kImg, "DDSXSXDXXS"},   {LineKind::kMBaud, "DDDNDRDNNN"},
    {LineKind::kMCmd, "DDSRDRDSRS"},  {LineKind::kMRst, "DDSSSXDNSS"},  {LineKind::kMEnr, "DDSNDXDNNN"},
    {LineKind::kMProbe, "NNSNSNDNSN"}, {LineKind::kMUrg, "DDSXSXDNNS"},  {LineKind::kMPoll, "DDDXSXDNNS"},
    {LineKind::kMKa, "DDSNSXDNNS"},   {LineKind::kMRest, "DDSNDXDNNS"}, {LineKind::kCA2, "DDSXDXDXXS"},
    {LineKind::kCB0, "DDDXDXDXXS"},   {LineKind::kCImg, "DDSXDXDXXS"},  {LineKind::kCArm, "DDSXDXDXXS"},
    {LineKind::kCWr, "DDDXDXDXXS"},   {LineKind::kCDl, "XSXXXXDXXX"},   {LineKind::kGRd, "NDRRDRDRRR"},
    {LineKind::kGWr, "NDRRDRDRRR"},
};
enum class Col : uint8_t { kSCfg, kSCld, kImage, kMDl, kAfter, kFlood, kDelay, kWait, kNoLink, kStd, kCount };
const char *const kColNames[] = {"S-CFG", "S-CLD", "IMAGE", "M-DL", "AFTER", "FLOOD", "DELAY", "WAIT", "NOLINK", "STD"};

// Matrix A as the design writes it. Columns: master, HA command, cloud, config, image pair.
// P pre-empt.
const RowB kDesignA[] = {
    {LineKind::kAck, "SSSSS"},   {LineKind::kImg, "DDDDN"},   {LineKind::kMBaud, "DDDDD"}, {LineKind::kMCmd, "PDPPD"},
    {LineKind::kMRst, "SPPPD"},  {LineKind::kMEnr, "PDPPD"},  {LineKind::kMProbe, "DDNNN"}, {LineKind::kMUrg, "DDDDD"},
    {LineKind::kMPoll, "DDDDD"}, {LineKind::kMKa, "NNNNN"},   {LineKind::kMRest, "DDDDD"}, {LineKind::kCA2, "DDDDD"},
    {LineKind::kCB0, "DDDDD"},   {LineKind::kCImg, "DDDDD"},  {LineKind::kCArm, "DDDDD"},  {LineKind::kCWr, "DDDDD"},
    {LineKind::kCDl, "DDDDD"},   {LineKind::kGRd, "DDDND"},   {LineKind::kGWr, "DDDND"},
};

const uint8_t kF4Header[] = {0x0d, 0xf4, 0x03, 0x00, 0x00, 0x15, 0x00, 0x04, 0x0f, 0x01, 0x00, 0x00, 0x00, 0x00, 0xa4,
                             0x01, 0xff, 0xcd, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x88, 0x0a};

// The scheduler in the state of one column of matrix B. False when the state could not be made.
bool enter(vt::LineRig &rig, Col col) {
  switch (col) {
    case Col::kSCfg: {
      const auto t = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
      return t.ok() && rig.granted(LineOwner::kConfig, t.value);
    }
    case Col::kSCld: {
      const auto t = rig.line.request_session(LineOwner::kCloud, vcore::LoginSpender::kCloud, rig.now);
      return t.ok() && rig.granted(LineOwner::kCloud, t.value);
    }
    case Col::kImage:
      rig.panel(kF4Header, sizeof(kF4Header));
      rig.run_for(400);
      return rig.line.image_stream(rig.now);
    case Col::kMDl: {
      const auto t = rig.line.request_master_download(rig.now);
      return t.ok() && rig.granted(LineOwner::kMaster, t.value);
    }
    case Col::kAfter: {
      const auto t = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
      if (!t.ok() || !rig.granted(LineOwner::kConfig, t.value))
        return false;
      rig.decode(0x08);  // installer, as after a login (mock-panel.md, installer period)
      rig.line.release_session(rig.now);
      rig.run_for(200);
      return rig.line.column_active(LineColumn::kAfterGap, rig.now) && rig.line.column_active(LineColumn::kAfterHold, rig.now);
    }
    case Col::kFlood:
      for (int i = 0; i < 31 * 4; i++) {
        rig.panel_status();
        rig.run_for(250);
        if (rig.line.flood_silent())
          return true;
      }
      return rig.line.flood_silent();
    case Col::kDelay: {
      const auto t = rig.submit(LineKind::kMRst);
      rig.run_for(200);
      return t.ok() && rig.line.column_active(LineColumn::kDelay, rig.now);
    }
    case Col::kWait:
      rig.line.set_restart_wait(true, rig.now);
      return true;
    case Col::kNoLink: {
      // The master has written its first frame, the boot probe: the line is down until a
      // valid frame and a decoded state come back.
      rig.line.set_line_up(false);
      const auto t = rig.submit(LineKind::kMProbe);
      rig.run_for(200);
      return t.ok() && rig.master.when(LineNoteKind::kWritten, t.value) >= 0;
    }
    case Col::kStd:
      rig.state.set_mode(vcore::MasterMode::kStandard);
      return true;
    case Col::kCount:
      break;
  }
  return false;
}

// What happened to a request: one letter of the design's words.
char observe(vt::LineRig &rig, LineOwner owner, uint16_t ticket, ms_t t0, size_t wire_before) {
  vt::LineOwnerLog &log = rig.log_of(owner);
  rig.run(t0 + 1000);
  const long long written = log.when(LineNoteKind::kWritten, ticket);
  const long long done = log.when(LineNoteKind::kDone, ticket);
  (void) wire_before;
  if (written >= 0 && written < static_cast<long long>(t0 + 400))
    return 'S';
  if (written >= 0)
    return 'P';
  if (done >= 0 && log.has(LineNoteKind::kDone, ticket, Status::kCancelled))
    return 'X';
  // Deferred: it must come to something once the state is over.
  rig.run(t0 + 40000, 50);
  if (log.when(LineNoteKind::kWritten, ticket) >= 0 || log.when(LineNoteKind::kDone, ticket) >= 0)
    return 'D';
  return '?';
}

int g_cells = 0;

}  // namespace

VT_TEST(line_matrix_b_every_cell_as_the_design_writes_it) {
  int checked = 0;
  for (const RowB &row : kDesignB) {
    for (size_t c = 0; c < static_cast<size_t>(Col::kCount); c++) {
      const Col col = static_cast<Col>(c);
      const char want = row.cells[c];
      static vt::LineRig *rig_mem = nullptr;
      alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
      if (rig_mem != nullptr)
        rig_mem->~LineRig();
      rig_mem = new (storage) vt::LineRig();
      vt::LineRig &rig = *rig_mem;
      rig.auto_state = false;  // the panel says nothing of its own: each state lasts its full time
      char where[64];
      std::snprintf(where, sizeof(where), "%s x %s", vcore::line_kind_name(row.kind), kColNames[c]);
      vt::g_where = where;
      const bool made = enter(rig, col);
      VT_CHECK(made);
      if (!made)
        continue;
      char got = '?';
      const ms_t t0 = rig.now;
      const size_t before = rig.wire.count;
      if (row.kind == LineKind::kAck) {
        // A panel frame that wants an acknowledgement arrives in this state.
        const size_t acks = rig.wire.of_type(0x02);
        rig.panel_status();
        rig.run(t0 + 1000);
        const bool soon = rig.wire.of_type(0x02) > acks;
        if (soon) {
          got = 'S';
          for (size_t i = before; i < rig.wire.count; i++)
            if (rig.wire.log[i].bytes[1] == 0x02 && rig.wire.log[i].at >= t0 + 400)
              got = 'D';
        } else {
          rig.run(t0 + 40000, 50);
          got = rig.wire.of_type(0x02) > acks ? 'D' : 'X';
        }
      } else if (row.kind == LineKind::kImg) {
        const size_t f4 = rig.wire.of_type(0xF4);
        (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
        rig.run(t0 + 1000);
        if (rig.wire.of_type(0xF4) > f4) {
          got = 'S';
        } else {
          // Past the longest column (flood silence, 180 s): a dropped acknowledgement never comes.
          rig.run(t0 + 200000, 100);
          got = rig.wire.of_type(0xF4) > f4 ? 'D' : 'X';
        }
      } else {
        uint8_t scratch[vcore::kLineFrameMax];
        const LineOwner owner = vt::line_request(row.kind, scratch, false).owner;
        const auto t = rig.submit(row.kind);
        if (!t.ok())
          got = t.status == Status::kBadArgument && rig.line.stats().never != 0 ? 'N' : 'R';
        else
          got = observe(rig, owner, t.value, t0, before);
      }
      if (got != want)
        std::printf("     cell %s: design %c, scheduler %c\n", where, want, got);
      VT_CHECK(got == want);
      checked++;
    }
  }
  vt::g_where = "";
  g_cells += checked;
  std::printf("     matrix B: %d cells\n", checked);
  VT_CHECK(checked == static_cast<int>(sizeof(kDesignB) / sizeof(kDesignB[0])) * 10);
}


// Matrix A: a request arrives while another holds the slot.
namespace {

enum class Holder : uint8_t { kMaster, kCommand, kCloud, kConfig, kImagePair, kCount };
const char *const kHolderNames[] = {"master", "command", "cloud", "config", "image pair"};

bool hold_slot(vt::LineRig &rig, Holder holder) {
  if (holder == Holder::kImagePair) {
    (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
    rig.run_for(150);
    return rig.line.slot_column() == vcore::SlotColumn::kImagePair || rig.wire.of_type(0xF4) == 1;
  }
  const LineKind kind = holder == Holder::kMaster ? LineKind::kMPoll : holder == Holder::kCommand ? LineKind::kMCmd
                        : holder == Holder::kCloud ? LineKind::kCA2 : LineKind::kGRd;
  const auto t = rig.submit(kind, true);
  rig.run_for(20);
  return t.ok() && rig.line.slot_busy();
}

}  // namespace

VT_TEST(line_matrix_a_every_cell_as_the_design_writes_it) {
  int checked = 0;
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  static vt::LineRig *rig_mem = nullptr;
  for (const RowB &row : kDesignA) {
    for (size_t c = 0; c < static_cast<size_t>(Holder::kCount); c++) {
      const char want = row.cells[c];
      if (rig_mem != nullptr)
        rig_mem->~LineRig();
      rig_mem = new (storage) vt::LineRig();
      vt::LineRig &rig = *rig_mem;
      char where[64];
      std::snprintf(where, sizeof(where), "%s x slot %s", vcore::line_kind_name(row.kind), kHolderNames[c]);
      vt::g_where = where;
      const bool made = hold_slot(rig, static_cast<Holder>(c));
      VT_CHECK(made);
      if (!made)
        continue;
      char got = '?';
      const ms_t t0 = rig.now;
      if (row.kind == LineKind::kAck) {
        const size_t acks = rig.wire.of_type(0x02);
        rig.panel_status();
        rig.run(t0 + 400);
        got = rig.wire.of_type(0x02) > acks ? 'S' : 'D';
      } else if (row.kind == LineKind::kImg) {
        if (static_cast<Holder>(c) == Holder::kImagePair) {
          // NEVER, for the reason the design gives: a new pair first flushes the F4-10 of the last.
          const size_t before = rig.wire.count;
          (void) rig.line.submit_image_ack(4, 0x0f, 2, 0, false, rig.now);
          got = rig.wire.count == before + 1 && rig.wire.log[before].bytes[2] == 0x10 ? 'N' : '?';
        } else {
          const size_t f4 = rig.wire.of_type(0xF4);
          (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
          rig.run(t0 + 1000);
          if (rig.wire.of_type(0xF4) > f4) {
            got = 'S';
          } else {
            rig.run(t0 + 40000, 50);
            got = rig.wire.of_type(0xF4) > f4 ? 'D' : 'X';
          }
        }
      } else {
        uint8_t scratch[vcore::kLineFrameMax];
        const LineOwner owner = vt::line_request(row.kind, scratch, false).owner;
        // The cell of the master's reset sequence against its own slot is the starting case.
        if (row.kind == LineKind::kMRst && static_cast<Holder>(c) == Holder::kMaster)
          rig.line.set_master_starting(true);
        const auto t = rig.submit(row.kind);
        if (!t.ok())
          got = t.status == Status::kBadArgument && rig.line.stats().never != 0 ? 'N' : 'R';
        else
          got = observe(rig, owner, t.value, t0, 0);
        // A second command behind a command: the third is refused at once (section 4.3).
        if (row.kind == LineKind::kMCmd && static_cast<Holder>(c) == Holder::kCommand && got == 'D') {
          vt::LineRig again;
          (void) hold_slot(again, Holder::kCommand);
          (void) again.submit(LineKind::kMCmd);
          (void) again.submit(LineKind::kMCmd);
          const auto third = again.submit(LineKind::kMCmd);
          VT_CHECK(!third.ok() && third.status == Status::kBusy);
        }
      }
      if (got != want)
        std::printf("     cell %s: design %c, scheduler %c\n", where, want, got);
      VT_CHECK(got == want);
      checked++;
    }
  }
  vt::g_where = "";
  g_cells += checked;
  std::printf("     matrix A: %d cells\n", checked);
  VT_CHECK(checked == static_cast<int>(sizeof(kDesignA) / sizeof(kDesignA[0])) * 5);
}

// Matrix C: a mode is asked for. Columns: idle, S-CFG, S-CLD, IMAGE, M-DL, AFTER, FLOOD,
// WAIT or NOLINK, STD, not safe. G grant, E enter, D defer, X drop, R refuse, P pre-empt, N never.
namespace {

struct RowC {
  vcore::ModeKind kind;
  const char *cells;
};
const RowC kDesignC[] = {
    {vcore::ModeKind::kConfigSession, "GNDRRDRRRR"},
    {vcore::ModeKind::kCloudSession, "GDXXXDXXXX"},
    {vcore::ModeKind::kImageStream, "EEEENEEXEE"},
    {vcore::ModeKind::kMasterDownload, "GDDPNDDDGR"},
};
const char *const kModeColNames[] = {"idle", "S-CFG", "S-CLD", "IMAGE", "M-DL", "AFTER", "FLOOD", "WAIT", "STD", "not safe"};

bool enter_mode_column(vt::LineRig &rig, size_t c) {
  switch (c) {
    case 0:
      return true;
    case 1:
      return enter(rig, Col::kSCfg);
    case 2:
      return enter(rig, Col::kSCld);
    case 3:
      return enter(rig, Col::kImage);
    case 4:
      return enter(rig, Col::kMDl);
    case 5:
      return enter(rig, Col::kAfter);
    case 6:
      return enter(rig, Col::kFlood);
    case 7:
      return enter(rig, Col::kWait);
    case 8:
      return enter(rig, Col::kStd);
    case 9:
      rig.decode(0x05);  // armed away
      return true;
    default:
      return false;
  }
}

}  // namespace

VT_TEST(line_matrix_c_every_cell_as_the_design_writes_it) {
  int checked = 0;
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  static vt::LineRig *rig_mem = nullptr;
  for (const RowC &row : kDesignC) {
    for (size_t c = 0; c < 10; c++) {
      const char want = row.cells[c];
      if (rig_mem != nullptr)
        rig_mem->~LineRig();
      rig_mem = new (storage) vt::LineRig();
      vt::LineRig &rig = *rig_mem;
      char where[64];
      std::snprintf(where, sizeof(where), "%s x %s", row.kind == vcore::ModeKind::kConfigSession ? "config session"
                    : row.kind == vcore::ModeKind::kCloudSession ? "cloud session"
                    : row.kind == vcore::ModeKind::kImageStream ? "image stream" : "master download", kModeColNames[c]);
      vt::g_where = where;
      const bool made = enter_mode_column(rig, c);
      VT_CHECK(made);
      if (!made)
        continue;
      char got = '?';
      const ms_t t0 = rig.now;
      if (row.kind == vcore::ModeKind::kImageStream) {
        if (c == 4) {
          // NEVER entered: in the master's download the F4 is dropped and the image aborted:
          // no image acknowledgement is written in the mode.
          rig.panel(kF4Header, sizeof(kF4Header));
          const size_t f4 = rig.wire.of_type(0xF4);
          (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
          rig.run_for(1000);
          got = rig.wire.of_type(0xF4) == f4 ? 'N' : '?';
        } else {
          const bool before = rig.line.image_stream(rig.now) && c == 3;
          rig.panel(kF4Header, sizeof(kF4Header));
          rig.run_for(10);
          got = rig.line.image_stream(rig.now) ? 'E' : 'X';
          if (c == 7) {
            // WAIT or NOLINK: the frame is heard and nothing of it is acknowledged.
            const size_t f4 = rig.wire.of_type(0xF4);
            (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
            rig.run_for(2000);
            got = rig.wire.of_type(0xF4) == f4 ? 'X' : 'E';
          }
          (void) before;
        }
      } else {
        const bool master = row.kind == vcore::ModeKind::kMasterDownload;
        const LineOwner holder = master ? LineOwner::kMaster : row.kind == vcore::ModeKind::kCloudSession ? LineOwner::kCloud : LineOwner::kConfig;
        const auto t = master ? rig.line.request_master_download(rig.now)
                              : rig.line.request_session(holder, holder == LineOwner::kCloud ? vcore::LoginSpender::kCloud
                                                                                              : vcore::LoginSpender::kUser, rig.now);
        if (!t.ok()) {
          got = t.status == Status::kBadArgument && rig.line.stats().never != 0 ? 'N' : 'R';
        } else {
          vt::LineOwnerLog &log = rig.log_of(holder);
          rig.run(t0 + 600);
          const bool image_was = rig.line.image_stream(t0);
          if (log.when(LineNoteKind::kGranted, t.value) >= 0) {
            got = c == 3 && master && image_was ? 'P' : 'G';
          } else if (log.has(LineNoteKind::kGrantFailed, t.value, Status::kRefused)) {
            got = 'R';
          } else if (log.has(LineNoteKind::kGrantFailed, t.value, Status::kCancelled)) {
            got = 'X';
          } else {
            rig.run(t0 + 200000, 100);
            got = log.when(LineNoteKind::kGranted, t.value) >= 0 || log.when(LineNoteKind::kGrantFailed, t.value) >= 0 ? 'D' : '?';
          }
        }
      }
      if (got != want)
        std::printf("     cell %s: design %c, scheduler %c\n", where, want, got);
      VT_CHECK(got == want);
      checked++;
    }
  }
  vt::g_where = "";
  g_cells += checked;
  std::printf("     matrix C: %d cells; %d cells in all\n", checked, g_cells);
  VT_CHECK(checked == 40);
}

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL

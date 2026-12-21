#pragma once
// The config engine's rig: the engine on its own executor and operation table, the real line
// scheduler, and a panel double that answers what the engine writes the way the reference's
// tests/panel_config/fake_panel.py does (sessions, B0 by index and table, enrol and delete,
// with its fault knobs). Time is virtual and moves only when the test moves it.
//
// The panel double is a stand-in for the scenarios of the native suite. The strict mock
// panel of tools/mock_panel judges the same engine in its own target (make phase5-mock).

#include <cstddef>
#include <cstdint>

#include "vc_cfg_engine.h"
#include "vc_coro.h"
#include "vc_line.h"
#include "vc_ops.h"
#include "vc_panel_state.h"
#include "vc_records.h"
#include "vc_timers.h"
#include "vt.h"
#include "vt_stubs.h"

namespace vt {

// What the panel was asked, in order.
enum class Asked : uint8_t {
  kLogin,
  kLogout,
  kRead,
  kWrite,
  kIndexRead,
  kIndexWrite,
  kTableRead,
  kTableWrite,
  kEnrol,
  kDelete,
  kIgnored,
  kBusy,
  kDenied,
  kDropped,
  kOther,
};

class CfgPanel {
 public:
  static constexpr size_t kLog = 256;
  static constexpr size_t kOut = 64;
  struct Entry {
    Asked what;
    uint16_t a;  // address, index or table
    uint16_t b;  // count or element
    vcore::ms_t at;
  };

  CfgPanel();
  // A frame the master wrote, whole, at `now`. Replies are queued.
  void on_master(vcore::ByteView frame, vcore::ms_t now);
  // The next reply due at or before `now`. False when none.
  bool next_out(vcore::ms_t now, uint8_t *out, size_t *len);
  bool pending() const { return out_count_ != 0; }
  bool next_time(vcore::ms_t *at) const;

  // ---- the memory image
  uint8_t mem[0x10000];
  void poke(uint16_t addr, uint8_t value) { mem[addr] = value; }
  uint16_t addr_of(const char *key) const;
  uint16_t record_addr(vcore::MapKind kind, unsigned number) const;

  // ---- knobs (fake_panel.py)
  bool armed = false;               // every login and every write answered 08
  int drop_login_replies = 0;
  int end_session_after_login = 0;  // another master stole the session
  int busy_replies = 0;             // next commands get B0 03 06
  int drop_b0_replies = 0;
  bool noise = false;               // fake_panel.py: answers meant for other masters around every reply
  int stuck_addr = -1;              // writes to it are acknowledged and not stored
  int hang_up = 0;                  // enrol/delete carried out, no ACK (the link dropped)
  bool delete_keeps_class = true;  // a deleted zone keeps byte 5, as a PowerMaster does
  bool ignore_devices = false;      // device commands ACKed with 43 BA and not carried out
  bool one_command_per_session = true;
  vcore::ms_t glue_ms = 200;        // a command sooner than this after the 3C is dropped (firmware profile)
  vcore::ms_t busy_after_session_ms = 0;  // installer programming after a session
  vcore::ms_t latency_ms = 20;
  uint8_t dc[2] = {0x56, 0x78};
  bool answer_identity = true;
  uint8_t identity[2] = {0x3F, 0x08};

  // ---- what happened
  Entry log[kLog];
  size_t log_count = 0;
  size_t count(Asked what) const;
  bool in_session = false;
  uint32_t sessions = 0;
  uint32_t violations = 0;   // a login while another session of ours is open, a write while armed
  uint32_t frames_from_master = 0;
  bool asked_code_index = false;
  bool read_code_address = false;

 private:
  void note(Asked what, uint16_t a, uint16_t b, vcore::ms_t now);
  void reply(const uint8_t *frame, size_t len, vcore::ms_t now);
  void reply_built(vcore::Result<size_t> built, const uint8_t *buf, vcore::ms_t now);
  void index_reply(uint16_t index, vcore::ByteView values, vcore::ms_t now);
  void table_reply(uint16_t table, uint16_t first, uint16_t count, uint16_t total, vcore::ms_t now, bool foreign = false);
  void noise_before(vcore::ByteView request, vcore::ms_t now);
  bool in_noise_ = false;
  void session_done(vcore::ms_t now);
  void end_session(vcore::ms_t now);
  bool programming(vcore::ms_t now) const;
  bool refused_in_session(vcore::ms_t now);
  void b0(vcore::ByteView frame, vcore::ms_t now);
  void device(uint8_t f1, vcore::ByteView data, vcore::ms_t now);
  bool scalar_addr(uint16_t index, uint16_t *addr) const;
  bool table_addr(uint16_t table, uint16_t element, uint16_t *addr) const;
  uint16_t table_size(uint16_t table) const;

  struct Out {
    vcore::ms_t at;
    uint8_t len;
    uint8_t bytes[240];
  };
  Out out_[kOut];
  size_t out_head_ = 0, out_count_ = 0;
  vcore::ms_t next_free_ = 0;
  vcore::ms_t info_at_ = 0;
  bool not_ready_ = false;
  bool ended_known_ = false;
  vcore::ms_t ended_at_ = 0;
  uint8_t counter_ = 0x80;
};

// The master's part, as far as the scheduler needs it: it answers a request for the state
// with the panel's state, as a decode of the panel's next status would.
class CfgMaster final : public vcore::LineUser {
 public:
  void on_line(const vcore::LineNote &note) override {
    if (note.kind == vcore::LineNoteKind::kSettlePoll)
      polls++;
  }
  uint32_t polls = 0;
};

struct CfgRig {
  explicit CfgRig(bool auto_refresh = false);
  ~CfgRig();
  CfgRig(const CfgRig &) = delete;
  CfgRig &operator=(const CfgRig &) = delete;

  vcore::ms_t now = 100000;
  vcore::Timers timers;
  vcore::Executor exec{timers};
  vcore::OpTable ops{exec};
  class Wire final : public vcore::SerialPort {
   public:
    vcore::Status set_baud(uint32_t) override { return vcore::Status::kOk; }
    bool tx_idle() override { return true; }
#if !VCORE_OBSERVER
    vcore::Status transmit(vcore::ByteView bytes) override;
#endif
    CfgRig *rig = nullptr;
    uint32_t written = 0;
    uint8_t last[64] = {};
    size_t last_len = 0;
  } wire;
  MemStore store;
  vcore::PanelState state;
  vcore::LineScheduler line{wire, store, state};
  CfgPanel panel;
  CfgMaster master;
  vcore::CfgOptions options;
  vcore::CfgEngine *engine = nullptr;
  alignas(vcore::CfgEngine) uint8_t engine_storage[sizeof(vcore::CfgEngine)];

  // The state the master decodes. A request for a state (kSettlePoll) is answered with it.
  uint8_t raw_status = 0x00;
  bool answer_polls = true;
  void decode(uint8_t status, uint8_t flags = 0x01);

  // Frames the scheduler wrote, kept for the scenario's checks.
  static constexpr size_t kWritten = 512;
  struct Sent {
    vcore::ms_t at;
    uint8_t type;
    uint8_t sub;  // B0: f1, 01 a request and 00 a write
  };
  Sent sent[kWritten];
  size_t sent_count = 0;
  size_t sent_of(uint8_t type) const;

  // One loop pass at `now`, then move on by `step`. A pass is two halves: the line (panel
  // bytes in, the scheduler's tick, the master's state) and the coroutines (timers, drain).
  void pass();
  void pass_line();
  void pass_coro();
  void run_for(vcore::ms_t ms, vcore::ms_t step = 5);
  // Run until the operation in hand has completed, at most `limit` ms.
  bool run_until_done(vcore::ms_t limit = 400000);

  // Start an operation. The completion is counted.
  vcore::Started start(const vcore::CfgRequest &request);
  int completions = 0;
  vcore::Status last_status = vcore::Status::kOk;
  static void done(void *self, vcore::Ticket ticket, vcore::Status status);

  uint32_t polls_seen = 0;
};

vcore::CfgRequest cfg_get(const char *key);
vcore::CfgRequest cfg_set(const char *key, const char *value);
vcore::CfgRequest cfg_refresh(const char *scope);
vcore::CfgRequest cfg_enrol(int zone, const char *id, const char *partitions = "", const char *zone_type = "",
                            const char *location = "", const char *chime = "");
vcore::CfgRequest cfg_remove(const char *kind, int number);

}  // namespace vt

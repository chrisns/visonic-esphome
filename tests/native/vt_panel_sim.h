#pragma once
// A small scripted PowerMaster for the rules of the Phase 3b master that have no oracle
// (docs/design/boot-recovery.md sections 2a, 3, 4, 6 and 7): S3 before every login, the
// login cap and the fault ladder, the enrol limit, the clock write behind its flag, park,
// and the kill tests. It is not the strict mock panel (tools/mock_panel): it answers what
// the master sends with the frames the oracle traces show, keeps the few facts these tests
// judge (is a session open, when was the last EXIT, which code did each login carry), and
// counts what a correct master never does. The memory image it serves is MO-03's.
//
// It is the master's SerialPort: transmit() is the panel hearing a frame, and run()
// delivers the panel's answers to the Core at their times. Native builds only.

#include <cstddef>
#include <cstdint>
#include <new>

#include "vc_core.h"
#include "vt_stubs.h"

#if !defined(VT_BAREMETAL)

namespace vt {

class PanelSim final : public vcore::SerialPort {
 public:
  PanelSim();

  // ---- the panel's own state, set by a test
  uint8_t status = 0x00;      // raw partition status: 0 disarmed, 5 armed away, 2 exit delay ...
  uint8_t status_flags = 0x01;  // fixm: the A5 status flags (0x01 ready, 0x80 alarm)
  bool deny_commands = false;   // fixm: an arm or disarm is answered 08 (access denied), as MO-45's panel does
  bool deny_logins = false;   // every login is answered 08
  bool answer_logins = true;  // false: a login gets nothing at all
  bool answer_blocks = true;  // false: block reads get only their ACK (a stalled download)
  bool keepalive_after_enrol = true;
  bool installer_after_session = false;
  uint8_t download_code[2] = {0x56, 0x78};
  uint8_t panel_type = 0x08;  // the type byte of the 3C: 8 is a PowerMaster-30
  // The panel's clock as it reports it, seconds since 1970 (MO-03's date by default).
  int64_t clock_s = 1773480413;
  uint32_t baud = 38400;
  // robust: the panel's power. Off: it hears nothing, answers nothing and sends nothing, and
  // what it had queued is lost. On again: no session is open (a power cycle ends it); the
  // enrolment survives, as the panel keeps it in its EEPROM.
  bool powered = true;
  int frames_while_off = 0;  // frames the master sent while the panel was off

  // ---- what the panel saw
  int logins = 0;
  int logins_while_armed = 0;
  int logins_in_gap = 0;       // a login less than 10 s after the last EXIT that ended a session
  int logins_wrong_code = 0;
  int logins_other_code = 0;   // codes other than the first one any login carried (G-N07)
  int exits = 0;
  int enrols = 0;
  int blocks_asked = 0;  // 3E frames heard
  int ab_alt = 0;        // AB frames with pyvisonic's alternate checksum
  int ab_plain = 0;      // AB frames with the ordinary checksum
  int arms = 0;
  int disarms = 0;
  int bypasses = 0;        // B0 00 19 and B0 04 19 frames heard
  int time_writes = 0;
  int baud_commands = 0;    // B0 00 41 frames heard: the master's set-baud (PM_SETBAUD)
  int openclose_asked = 0;  // review 3: B0 requests that list ZONE_OPENCLOSE (0x18, poll set 2)
  // Review 3: the spacing of the clock write. 24 (login) to 46, and 46 to the next 0F.
  int64_t last_login_ms = -1;
  int64_t last_time_write_ms = -1;
  int64_t login_to_time_write_ms = -1;
  int64_t time_write_to_exit_ms = -1;
  int frames_heard = 0;
  // fixm: acknowledgements the master wrote, and frames of the panel that want one (A5, B0,
  // AB, A7), both counted from the moment a test sets count_acks.
  bool count_acks = false;
  int acks_heard = 0;
  int acks_owed = 0;
  int frames_in_session_foreign = 0;  // a frame inside an open session that is not a session frame
  bool session = false;
  int64_t session_opened_ms = -1;
  int64_t last_exit_ms = -1;
  uint8_t first_code[2] = {0, 0};
  bool first_code_known = false;

  // ---- the SerialPort the master writes to
  vcore::Status set_baud(uint32_t b) override {
    port_baud_ = b;
    return vcore::Status::kOk;
  }
  bool tx_idle() override { return true; }
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView bytes) override;
#endif

  // Push a frame from the panel at `at` (a test's own event).
  void say(vcore::ByteView frame, int64_t at);
  void say_status(int64_t at);
  // The panel's own keep-alive (AB 03).
  void say_keepalive(int64_t at);

  // Drive `core` and the panel to `until` (virtual ms), in order.
  void run(vcore::Core &core, VirtualClock &clock, int64_t until);
  int64_t now() const { return now_; }
  // fixt (test review F6): the soak starts the panel's clock just below 2^32 ms, as its own.
  void start_at(int64_t t) { now_ = t; }

 private:
  struct Out {
    bool used = false;
    int64_t at = 0;
    uint8_t len = 0;
    uint8_t bytes[200];
  };
  void queue(const uint8_t *frame, size_t len, int64_t at);
  void frame_from_master(vcore::ByteView f);
  void ack(int64_t at, bool plink);
  void b0_state(int64_t at);
  void block(uint16_t addr, uint8_t len, int64_t at);

  Out out_[48];
  uint32_t port_baud_ = 0;
  int64_t now_ = 0;
  bool enrolled_ = false;
  int64_t next_keepalive_ = 0;
  // MO-03's memory image: the 29 blocks of the start-up download, by address.
  struct Block {
    uint16_t addr = 0;
    uint8_t len = 0;
    uint8_t frame[140];
    uint8_t frame_len = 0;
  };
  Block blocks_[32];
  int block_count_ = 0;
};

}  // namespace vt

#endif  // !VT_BAREMETAL

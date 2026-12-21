#pragma once
// The glue between the trace walker and the Phase 3b master: a TraceSubject that drives a
// whole vcore::Core, as the adapter does, with the walker's serial port as the panel UART.
// A "start" of the trace is a boot of the firmware: a new Core over the same store, so that
// what the firmware keeps across a reset (the baud, the login budget) is kept, and nothing
// else. A "stop" stops the master without a park, as a power cut would.
//
// Two settings differ from the firmware, both because a replay cannot answer a frame the
// oracle never sent (the Phase 3b report, "Deviations"):
//   * the master does not ask for the panel state before a login (boot_state_reads off);
//   * the scheduler accepts a state as old as kStateStaleMs at the grant of the download
//     mode, where the firmware wants one younger than kStateFreshMs.
// S3 itself is not loosened: an armed, delayed, alarmed or unknown state still refuses the
// login. tests/native/test_master3b.cpp proves the firmware settings against a live panel.
//
// Native builds only.

#include <cstddef>
#include <cstdint>
#include <new>

#include "vc_command_desk.h"
#include "vc_core.h"
#include "vt_stubs.h"
#include "vt_trace.h"

#if !defined(VT_BAREMETAL)

namespace vt {

// A planted fault, for the stand-ins that must fail.
enum class MasterFault : uint8_t {
  kNone,
  kNoGate,         // lets a command through with its gate off
  kEarlyState,     // publishes the boot's own read at once, where pyvisonic shows unknown
};

class MasterSubject final : public TraceSubject {
 public:
  explicit MasterSubject(TraceSerial &serial);
  ~MasterSubject();
  MasterSubject(const MasterSubject &) = delete;
  MasterSubject &operator=(const MasterSubject &) = delete;

  // The build's codes for the next start (the fixture values unless a trace says otherwise).
  uint8_t download_code[2] = {0x56, 0x78};
  uint8_t user_code[2] = {0x12, 0x34};
  bool replay_settings = true;  // the two settings of the file comment
  MasterFault fault = MasterFault::kNone;

  void start(us_t now, uint32_t saved_baud, bool download_code_given) override;
  void stop(us_t now) override;
  const char *command(us_t now, const char *cmd, const char *args, CommandOrigin origin, bool allowed) override;
  void on_frame(us_t now, vcore::ByteView bytes) override;
  void tick(us_t now) override;
  bool next_wake(us_t *out) override;
  bool state(const char *kind, int zone, const char *key, char *out, size_t cap) override;
  bool next_event(char *out, size_t cap) override;

  vcore::Core *core() { return core_; }
  MemStore &store() { return store_; }
  VirtualClock &clock() { return clock_; }

 private:
  void remember();

  TraceSerial &serial_;
  VirtualClock clock_;
  SeqRandom random_;
  MemStore store_;
  RecordingLog log_;
  ScriptedHttps https_{clock_};
  ScriptedTcp tcp_{clock_};
  alignas(vcore::Core) unsigned char core_mem_[sizeof(vcore::Core)];
  vcore::Core *core_ = nullptr;
  bool down_ = true;
  // The last values each zone showed, kept across a stop (the trace keeps a zone's last
  // line when pyvisonic drops it without a `gone` line, as vt_observer.h does).
  vcore::ZoneState shown_[vcore::kPanelZones];
  bool ever_[vcore::kPanelZones] = {};
  char result_[48] = "";
};

}  // namespace vt

#endif  // !VT_BAREMETAL

#pragma once
// THE STALL TEST, real-thread form (the Phase 1 gate, docs/design/core-contracts.md
// section 12). Host builds with `self_test: true` only.
//
// What it shows: while the HTTPS worker is stuck in a job for several seconds of wall time,
// loop() keeps ticking and the core keeps up with a serial stream.
//
//   * The worker's job sleeps (VCORE_STALL_MS, default 5000).
//   * A generator in here makes the byte stream that a panel would send at 38400 baud,
//     from the wall clock, with the same 2048 byte ring model as the native test: what the
//     loop does not take in time is dropped and counted.
//   * The core's stream consumer acknowledges each chunk. The acks land here.
//
// The mode comes from the environment at run time, so one binary serves the test and its
// negative control:
//   VCORE_SELFTEST=stall          the job runs on the worker thread. Must PASS.
//   VCORE_SELFTEST=stall-inline   the job runs on the loop thread. Must FAIL.
//   (unset)                       no stall test.
// The verdict is one log line that starts "stall self-test RESULT:".

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_SELF_TEST

#include <atomic>
#include <thread>

#include "esphome/components/visonic_core/vc_core.h"
#include "va_https.h"
#include "va_serial.h"

namespace esphome::visonic {

class StallSelfTest final : public TxSink {
 public:
  static constexpr uint32_t BAUD = 38400;
  static constexpr uint16_t CHUNK = 128;
  static constexpr size_t RING = 2048;
  static constexpr uint32_t MAX_TICK_GAP_MS = 50;
  static constexpr uint32_t ACK_DEADLINE_MS = 100 + 16;
  static constexpr uint32_t MAX_PASS_MS = 20;

  // Reads the mode. True when a stall test will run.
  bool configure(TcpSerial *serial, HttpsWorker *https, uint16_t job_port);
  bool active() const { return this->phase_ != Phase::OFF && this->phase_ != Phase::DONE; }
  bool wants_the_line() const { return this->phase_ != Phase::OFF; }

  // From the hub's loop, around Core::tick: `before` feeds the stream, `after` measures.
  void before_tick(vcore::Core &core, vcore::ms_t now);
  void after_tick(vcore::Core &core, vcore::ms_t now, uint32_t pass_us);
  // The hub says when its boot self-test has ended, which is when this one may start.
  void boot_done() { this->boot_done_ = true; }

  void on_tx(vcore::ByteView bytes) override;

 private:
  enum class Phase : uint8_t { OFF, WAITING, RUNNING, DONE };

  uint64_t stream_us_(uint64_t now_us) const { return now_us - this->stream_start_us_; }
  void report_(vcore::Core &core);

  TcpSerial *serial_{nullptr};
  HttpsWorker *https_{nullptr};
  uint16_t job_port_{0};
  Phase phase_{Phase::OFF};
  bool inline_{false};
  bool boot_done_{false};
  uint32_t stall_ms_{5000};
  uint32_t max_gap_limit_ms_{MAX_TICK_GAP_MS};

  uint64_t stream_start_us_{0};
  uint64_t now_us_{0};
  vcore::ms_t submitted_at_{0};
  vcore::ms_t job_seen_done_at_{0};
  vcore::ms_t last_tick_{0};
  uint32_t ticks_{0};
  uint32_t max_gap_ms_{0};
  uint32_t max_pass_us_{0};
  uint64_t generated_{0};  // bytes the "panel" has put on the wire
  uint64_t taken_{0};      // bytes the loop took out of the ring model
  uint64_t dropped_{0};
  uint32_t acks_{0};
  uint32_t late_acks_{0};
  uint32_t max_ack_ms_{0};
  uint32_t acks_out_of_order_{0};
};

// The link self-test: the two TCP adapters against a peer on 127.0.0.1
// (tests/esphome/loopback_peer.py). VCORE_SELFTEST=link.
//   * TcpSerial: connect, announce the baud, change it, send the self-test's probe through
//     the record framing, take the echo back, send the release.
//   * HttpsWorker: the stand-in transport sends the canned request and reads the reply.
// The verdict is one log line that starts "link self-test RESULT:".
class LinkSelfTest {
 public:
  bool configure();
  void boot_done() { this->boot_done_ = true; }
  void after_tick(vcore::Core &core, TcpSerial &serial, uint16_t job_port, vcore::ms_t now);

 private:
  enum class Phase : uint8_t { OFF, WAITING, RUNNING, DONE };
  static void op_done_(void *self, vcore::Ticket ticket, vcore::Status status);

  Phase phase_{Phase::OFF};
  bool boot_done_{false};
  bool op_done_seen_{false};
  vcore::Status op_status_{vcore::Status::kFailed};
  vcore::ms_t deadline_{0};
};

// The panel self-test: the TCP panel link against the mock panel's own TCP server
// (tools/mock_panel), driven by tests/esphome/panel_link.sh. VCORE_SELFTEST=panel.
//
// It plays a script of steps over the real adapter, so what is tested is what the core
// will use: transmit() and set_baud() of vcore::SerialPort, and the bytes that come back.
// The script comes from the environment, because the frames in it are built by the mock's
// own Python at test time:
//   VCORE_PANEL_SCRIPT   steps with ';' between them:
//       tx:<hex>       send these bytes, as one transmit() call (one frame)
//       rx:<hex>       wait until these bytes have arrived, in this order, without a gap
//       baud:<rate>    wait until transmit is drained, then set_baud(rate) must succeed
//       busybaud:<rate>  right after a tx step: set_baud(rate) must be refused with kBusy
//                      and the rate must stay, because the frame is still on the wire
//       badbaud:<rate> set_baud(rate) must be refused, and the link must stay up
//       quiet:<ms>     nothing at all may arrive for this long
//       wait:<ms>      let time pass
//       gate:<name>    log "GATE <name>" and wait until the file <VCORE_PANEL_GATES>/<name>
//                      exists: the driving script looks at the mock's state in between
//   VCORE_PANEL_PORT     the port of the mock's UART socket on 127.0.0.1
//   VCORE_PANEL_GATES    the directory for the gate files
// The verdict is one log line that starts "panel self-test RESULT:".
class PanelSelfTest final : public RxTap {
 public:
  static constexpr uint32_t STEP_TIMEOUT_MS = 4000;
  static constexpr uint32_t GATE_TIMEOUT_MS = 20000;

  bool configure(TcpSerial *serial);
  void boot_done() { this->boot_done_ = true; }
  void after_tick(vcore::Core &core, vcore::ms_t now);

  void on_rx(vcore::ByteView bytes) override;

 private:
  enum class Phase : uint8_t { OFF, WAITING, RUNNING, DONE };

  // The step that starts at `at` of the script: its verb and its argument.
  bool parse_step_(char *verb, size_t verb_cap, const char **arg, size_t *arg_len) const;
  void next_step_(vcore::ms_t now);
  void finish_(bool pass, const char *why);
  // true: the step is done. false: keep waiting. A failure calls finish_ itself.
  bool run_step_(vcore::Core &core, vcore::ms_t now);

  TcpSerial *serial_{nullptr};
  Phase phase_{Phase::OFF};
  bool boot_done_{false};
  const char *script_{nullptr};
  const char *gates_{nullptr};
  const char *at_{nullptr};  // the current step
  bool step_started_{false};
  vcore::ms_t step_deadline_{0};
  uint32_t steps_done_{0};
  uint32_t exchanges_{0};  // rx steps that were satisfied
  uint32_t busy_refusals_{0};  // busybaud steps: set_baud was refused while a frame was on the wire
  // What has arrived and not yet been matched.
  uint8_t window_[1024];
  size_t window_len_{0};
  uint32_t window_lost_{0};  // bytes that did not fit the window
};

// THE STALL GATE AGAINST THE REAL MOCKS (docs/design/INDEX.md section 14, item 13), driven
// by tests/e2e/runner.py. VCORE_SELFTEST=gate, and gate-inline for its negative control.
//
// A stand-in for the firmware's roles, with no protocol logic of its own:
//   * the mock panel streams a camera capture at 38400 baud. The bytes come in through the
//     real host serial adapter (TcpSerial) and the core's entry point, and the core's
//     stream consumer counts them. This class counts them a second time at the adapter;
//   * the acknowledgements the mock panel needs to go on to the next picture are frames the
//     runner built with the mock's own code. Each is sent when the count of received bytes
//     reaches the number the runner gave with it. Nothing here reads a frame;
//   * as the first byte of the stream arrives, one HTTPS job is handed to the real worker
//     thread. Its request bytes are the runner's too. The far end is the mock cloud, which
//     starts its handshake late or holds its reply back.
// What is measured: the gap between loop passes while the job is outstanding, the bytes
// counted against the bytes expected, and how the job ended.
//
// One more measurement is there to tell the firmware from the machine. A real-time limit of
// 50 ms is judged on a computer that does other things, and that computer can hold this
// whole program up for longer. So a third thread, which does nothing but sleep 5 ms at a
// time, records how late it was ever woken (probe_worst_late_ms). A loop that is blocked by
// the firmware's own doing leaves that thread alone. A machine that is too busy holds it
// up as well. The runner reads the number. It changes no verdict here.
//
//   VCORE_PANEL_PORT    the mock panel's UART port on 127.0.0.1
//   VCORE_HTTPS_PORT    the port of the TLS shim in front of the mock cloud
//   VCORE_GATE_REQUEST  the HTTP request, as hex
//   VCORE_GATE_ACKS     "count:hex;count:hex;...": send these bytes when this many have arrived
//   VCORE_GATE_ACK_GAP_MS  the quiet to leave between two of them (the panel drops a frame
//                       that follows another too closely)
//   VCORE_GATE_BYTES    how many bytes the whole stream has
//   VCORE_GATE_JOB_MS   the limit of the HTTPS job
//   VCORE_GATE_EXPECT   how the job must end: ok or timeout
// The verdict is one log line that starts "gate self-test RESULT:". "gate self-test READY"
// is logged when the link is up at 38400 baud and the capture may start.
class GateSelfTest final : public RxTap {
 public:
  static constexpr uint32_t BAUD = 38400;
  static constexpr uint32_t MAX_TICK_GAP_MS = 50;
  static constexpr uint32_t MAX_PASS_MS = 20;
  static constexpr size_t RING = 2048;  // the UART driver's receive ring on the device
  static constexpr uint32_t DEADLINE_MS = 90000;
  static constexpr size_t MAX_REQUEST = 1024;
  // Phase 7: the loop thread's real-time class (va_realtime.h). ESPHome runs the loop every
  // 16 ms; a pass of the gate takes well under 1 ms, so 5 ms of work per period is ample.
  static constexpr unsigned LOOP_PERIOD_MS = 16;
  static constexpr unsigned LOOP_WORK_MS = 5;

  bool configure(TcpSerial *serial, HttpsWorker *https);
  void set_job_port(uint16_t port) { this->job_port_ = port; }
  void boot_done() { this->boot_done_ = true; }
  void after_tick(vcore::Core &core, vcore::ms_t now, uint32_t pass_us);

  void on_rx(vcore::ByteView bytes) override {
    this->tapped_ += static_cast<uint32_t>(bytes.size);
    // CRC-32 (the zlib one) of every byte seen, so that the runner can compare it with what
    // the mock panel says it sent (harness review M5). A count can be right with wrong bytes.
    for (size_t i = 0; i < bytes.size; i++) {
      this->tapped_crc_ ^= bytes[i];
      for (int bit = 0; bit < 8; bit++)
        this->tapped_crc_ = (this->tapped_crc_ & 1u) != 0 ? (this->tapped_crc_ >> 1) ^ 0xEDB88320u : this->tapped_crc_ >> 1;
    }
  }

 private:
  enum class Phase : uint8_t { OFF, WAITING, READY, RUNNING, SETTLING, DONE };

  bool send_due_acks_(vcore::Core &core, vcore::ms_t now);
  void report_(vcore::Core &core, const char *why);
  void plant_stall_(vcore::Core &core);  // Phase 7: the gap's negative control

  TcpSerial *serial_{nullptr};
  HttpsWorker *https_{nullptr};
  uint16_t job_port_{0};
  Phase phase_{Phase::OFF};
  bool inline_{false};
  bool boot_done_{false};
  bool expect_timeout_{false};
  uint32_t job_ms_{20000};
  uint32_t ack_gap_ms_{150};
  vcore::ms_t last_ack_at_{0};
  uint32_t total_{0};
  const char *acks_{nullptr};  // what is left of VCORE_GATE_ACKS
  uint8_t request_[MAX_REQUEST];
  size_t request_len_{0};

  // Phase 7
  bool loop_rt_{false};       // the loop thread runs in the real-time class
  std::atomic<bool> late_waking_{false};  // VCORE_GATE_QOS=utility: timers wake late on purpose
  uint32_t stall_ms_{0};      // VCORE_GATE_STALL_MS: the planted stall, 0 for none
  bool stall_sleeps_{false};  // VCORE_GATE_STALL_HOW=sleep: block instead of spin
  bool stall_done_{false};

  uint32_t tapped_{0};  // bytes seen at the adapter, before the core
  uint32_t tapped_crc_{0xFFFFFFFFu};  // their CRC-32, before the final inversion
  uint32_t acks_sent_{0};
  uint32_t ack_retries_{0};
  uint32_t acks_malformed_{0};
  vcore::ms_t ready_at_{0};
  vcore::ms_t first_byte_at_{0};
  vcore::ms_t last_tick_{0};
  vcore::ms_t job_done_at_{0};
  vcore::ms_t job_freed_at_{0};
  vcore::ms_t settle_until_{0};
  uint32_t ticks_{0};
  uint32_t max_gap_ms_{0};
  uint32_t max_pass_us_{0};
  uint64_t ring_model_lost_{0};  // bytes a 2048 byte UART ring would have lost in the gaps seen

  // The probe thread. It shares nothing with the loop but these two words.
  void probe_();
  std::thread probe_thread_;
  std::atomic<bool> probe_on_{false};
  std::atomic<uint32_t> probe_worst_ms_{0};
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_SELF_TEST

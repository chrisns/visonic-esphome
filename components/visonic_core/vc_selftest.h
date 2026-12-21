#pragma once
// SelfTest: the core's own proof that it runs on this build.
//
// It holds three small things, none of them panel protocol:
//   * the self-test operation, a coroutine that uses every part of the runtime (a sleep, an
//     event that is answered, an event that times out, a child task, a guard). The firmware
//     runs it quietly at boot. The native tests run it with the line and put it through
//     the cancel sweep;
//   * the stream consumer of the stall test: it counts received bytes and acknowledges
//     every chunk. It is a state machine. When the real frame reader and image path exist
//     the stall test moves to them and this consumer goes;
//   * one canned HTTPS job and one store round trip, so the worker and the store adapter
//     can be driven end to end;
//   * the echo run: it connects the TCP client, sends a pattern, takes the same bytes
//     back and closes. It is the only consumer of TCP events until the cloud role exists.
//
// Only the quiet operation is safe on a real panel line. Everything that sends bytes is
// reached from the native tests and from the host self-test only.

#include <cstdint>

#include "vc_bytes.h"
#include "vc_coro.h"
#include "vc_https.h"
#include "vc_ops.h"
#include "vc_ports.h"
#include "vc_result.h"
#include "vc_store.h"

namespace vcore {

class SelfTest final : public CoroOwner {
 public:
  // The tokens of the self-test. They mean nothing to a panel.
  static constexpr uint8_t kProbe = 0xA5;    // the operation asks for an echo
  static constexpr uint8_t kEcho = 0x5A;     // the far end answers
  static constexpr uint8_t kRelease = 0xA6;  // the operation lets the line go, on every way out
  static constexpr uint8_t kAck = 0x06;      // the stream consumer acknowledges a chunk; a counter byte follows

  static constexpr uint32_t kPauseMs = 5;
  static constexpr uint32_t kNudgeMs = 10;
  static constexpr uint32_t kAnswerTimeoutMs = 200;
  static constexpr uint32_t kSilenceMs = 20;

  struct StreamStats {
    uint32_t bytes = 0;
    uint32_t chunks = 0;
    uint32_t acks = 0;         // acknowledgements the serial port took
    uint32_t ack_retries = 0;  // times the port was busy and the ack was kept for later
  };

  struct JobStats {
    uint32_t started = 0;
    uint32_t finished = 0;
    uint32_t reply_bytes = 0;
    Status last = Status::kOk;
    bool lent = false;  // the request bytes are out on loan to the worker
  };

  // The boot counter of the store round trip.
  struct BootRecord {
    uint32_t boots;
    static constexpr RecordSpec kSpec{RecordId::kSelfTest, 1, 4};
    static BootRecord fallback(Status) { return BootRecord{0}; }
  };

  SelfTest(Executor &exec, OpTable &ops, SerialPort &serial, HttpsSlot &https, Store &store, TcpClient &tcp);
  SelfTest(const SelfTest &) = delete;
  SelfTest &operator=(const SelfTest &) = delete;

  // Start the self-test operation. One at a time: kBusy while one is in hand.
  // Quiet (with_line false): nothing leaves the core. With the line: it sends kProbe,
  // waits for kEcho and sends kRelease when it ends, however it ends. Observer builds
  // refuse the line.
  Started start(Completion done, bool with_line);
  void cancel(Ticket ticket) { ops_.cancel(ticket); }
  bool running() const { return running_; }
  bool holds_line() const { return holders_ > 0; }
  uint32_t passes() const { return passes_; }

  // The stream consumer. `chunk_bytes` of 0 is refused. With `acknowledge` false it only
  // counts: nothing is sent, which is what a run against a real peer needs, where the
  // self-test's ack tokens would be noise on the line.
  Status begin_stream(uint16_t chunk_bytes, bool acknowledge = true);
  void end_stream();
  bool streaming() const { return chunk_bytes_ != 0; }
  const StreamStats &stream() const { return stream_; }

  // Submit the canned request to `port` on the stub transport.
  Result<JobId> start_job(uint16_t port, uint32_t timeout_ms);
  // The same with request bytes of the caller's. They are lent to the worker: they must
  // stay as they are until job().lent is false again.
  Result<JobId> start_job(ByteView head, uint16_t port, uint32_t timeout_ms);
  const JobStats &job() const { return job_; }

  // ---- the TCP client, end to end
  enum class EchoState : uint8_t { kIdle, kConnecting, kRunning, kDone, kFailed };
  struct EchoStats {
    uint32_t wanted = 0;       // bytes of pattern to send and to get back
    uint32_t sent = 0;         // bytes the client took
    uint32_t received = 0;     // bytes that came back
    uint32_t mismatched = 0;   // bytes that came back and were not the pattern
    uint32_t short_sends = 0;  // sends that took fewer bytes than were offered: back-pressure
    uint32_t connected = 0;    // kConnected events seen
    uint32_t closed = 0;       // kClosed events seen
    Status last = Status::kOk;  // why the last run ended: kOk, kLinkDown (closed under us), or what connect() said
  };
  static constexpr size_t kEchoChunk = 256;
  static uint8_t echo_pattern(uint32_t index) { return static_cast<uint8_t>(0x5A + 7u * index + (index >> 8)); }
  // Connect to `host`:`port` and echo `count` bytes through it. kBusy while a run is on.
  // `host` must stay valid for the run. The run ends in kDone (every byte came back and
  // the link was closed by us) or kFailed.
  Status start_echo(const char *host, uint16_t port, uint32_t count);
  // Give the run up and close the link. No event follows a close of our own.
  void stop_echo();
  EchoState echo_state() const { return echo_state_; }
  const EchoStats &echo() const { return echo_; }

  // Read the boot counter, add one, save it. Returns the new count. `was` gets the state
  // the record was found in (kOk, kBlank, kCorrupt, kOldVersion).
  Result<uint32_t> count_boot(Status *was);

  // Called by the Core.
  void on_bytes(Dir dir, ByteView bytes);
  void on_tcp(TcpEvent event, ByteView bytes);
  void on_tick();

 private:
  class LineHold;

  Root run(OpTable::Slot *slot, bool with_line);
  Task<uint32_t> add_later(uint32_t a, uint32_t b);

  Status send_token(uint8_t token);
  void flush_acks();
  static void nudged(void *self);
  static void finished(void *self, Ticket ticket, Status status);
  static void job_done(void *self, Status status, ByteView reply);
  static void lease_ended(void *self);

  Executor &exec_;
  OpTable &ops_;
  [[maybe_unused]] SerialPort &serial_;  // not used by an observer build, which cannot send
  HttpsSlot &https_;
  Store &store_;
  TcpClient &tcp_;

  Event<uint32_t> answer_;
  Timer nudge_;
  Completion done_;
  bool running_ = false;
  uint8_t holders_ = 0;
  uint32_t passes_ = 0;

  uint16_t chunk_bytes_ = 0;  // 0: not streaming
  bool stream_acks_ = true;
  uint32_t in_chunk_ = 0;
  uint32_t acks_owed_ = 0;
  StreamStats stream_;

  JobStats job_;

  void pump_echo();
  EchoState echo_state_ = EchoState::kIdle;
  EchoStats echo_;
};

}  // namespace vcore

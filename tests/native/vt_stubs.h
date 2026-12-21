#pragma once
// Test doubles for every interface in vc_ports.h. All of them run on virtual time, are
// deterministic and use no heap.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_core.h"
#include "vc_ports.h"

namespace vt {

using namespace vcore;

// ---------------------------------------------------------------------------- clock, random, log

class VirtualClock final : public Clock {
 public:
  ms_t now = 1000;
  WallTime wall_time;

  ms_t now_ms() override { return now; }
  WallTime wall() override { return wall_time; }
};

// A fixed sequence (xorshift32 from a seed), or one fixed value when `fixed` is set.
class SeqRandom final : public Random {
 public:
  explicit SeqRandom(uint32_t seed = 0x1234567u) : state_(seed) {}

  uint32_t next_u32() override {
    calls++;
    if (use_fixed)
      return fixed;
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_;
  }

  uint32_t calls = 0;
  bool use_fixed = false;
  uint32_t fixed = 0;

 private:
  uint32_t state_;
};

class RecordingLog final : public Log {
 public:
  void text(LogLevel level, const char *message) override {
    lines[static_cast<size_t>(level)]++;
    last_text = message;
  }
  void number(LogLevel level, const char *what, int64_t value) override {
    lines[static_cast<size_t>(level)]++;
    last_text = what;
    last_number = value;
  }
  void frame(LogLevel level, const char *what, const RedactedFrame &redacted) override {
    lines[static_cast<size_t>(level)]++;
    last_text = what;
    frames++;
    last_frame_size = redacted.frame_size();
    last_shown = redacted.shown().size;
  }

  uint32_t lines[4] = {0, 0, 0, 0};
  uint32_t frames = 0;
  const char *last_text = "";
  int64_t last_number = 0;
  size_t last_frame_size = 0;
  size_t last_shown = 0;
};

// ---------------------------------------------------------------------------- store

// An in-memory Store that behaves like ESPHome preferences: a value comes back only when
// the requested length equals the stored length, a write is visible at once and durable
// only after sync(), and nothing checks integrity. Tests can damage what is stored.
class MemStore final : public Store {
 public:
  static constexpr size_t kEntries = 8;

  Status read(uint32_t key, uint8_t *out, size_t len) override;
  Status write(uint32_t key, const uint8_t *data, size_t len) override;
  Status sync() override;

  // Power loss: everything not synced is gone.
  void crash();
  // Damage the stored value as it would be read now.
  bool flip_bit(uint32_t key, size_t offset, uint8_t mask);
  bool set_byte(uint32_t key, size_t offset, uint8_t value);
  bool truncate(uint32_t key, size_t new_len);
  bool erase(uint32_t key);
  // Put raw bytes under a key, staged and durable (an "older firmware wrote this" setup).
  bool plant(uint32_t key, ByteView bytes);
  bool copy(uint32_t from_key, uint32_t to_key);
  size_t stored_len(uint32_t key) const;

  // As the ESP32's store really behaves (NVS under ESPHome preferences, review finding 8):
  // it checks each record itself and DROPS one that is damaged, and a store it cannot open
  // reads as empty. So with this on, a record that was damaged here reads as "nothing
  // stored", and so does every read while `fail_read` is set. Off, the bytes come back as
  // they are, damage and all, which is what the host's preference file does.
  bool nvs_like = false;
  bool fail_write = false;
  bool fail_sync = false;
  bool fail_read = false;
  uint32_t writes = 0;
  uint32_t syncs = 0;

 private:
  struct Entry {
    uint32_t key = 0;
    bool used = false;
    bool present = false;         // as read now
    bool durable_present = false;  // as it would be after a power loss
    bool damaged = false;          // a test changed its bytes since it was written
    uint8_t len = 0;
    uint8_t durable_len = 0;
    uint8_t bytes[Store::kMaxBytes];
    uint8_t durable[Store::kMaxBytes];
  };
  Entry *find(uint32_t key);
  const Entry *find(uint32_t key) const;
  Entry *find_or_add(uint32_t key);

  Entry entries_[kEntries];
};

// ---------------------------------------------------------------------------- serial port

// The panel's serial line as a script. Bytes "arrive on the wire" at baud pacing whether
// or not anyone reads them, and collect in a 2048 byte ring, as in the UART driver. What
// does not fit is dropped and counted, so a loop that stops reading is detectable.
class ScriptedSerial final : public SerialPort {
 public:
  static constexpr size_t kRingBytes = 2048;
  static constexpr size_t kBursts = 4;
  static constexpr size_t kNotes = 16;
  static constexpr size_t kTxLog = 64;

  using Tap = void (*)(void *ctx, ms_t at, ByteView bytes);

  explicit ScriptedSerial(VirtualClock &clock) : clock_(clock) {}

  // ---- the script
  // `count` bytes, back to back at the current baud, the first one starting at `start`.
  // Byte i has the value pattern(seed, i). Returns the burst's index, or -1 when the table is full.
  int stream(ms_t start, uint32_t count, uint8_t seed);
  // A few bytes that are all on the wire at `at` (a short reply).
  bool inject(ms_t at, ByteView bytes);
  static uint8_t pattern(uint8_t seed, uint32_t index) { return static_cast<uint8_t>(seed + 31u * index); }
  // The millisecond at which byte `index` of a burst has fully arrived.
  ms_t arrival_ms(int burst, uint32_t index) const;

  // ---- the adapter's side
  // Move everything that has arrived by `now` from the wire into the ring.
  void advance(ms_t now);
  // Take up to `cap` bytes out of the ring.
  size_t read(uint8_t *out, size_t cap);
  // When the next byte arrives on the wire. False when the script has run out.
  bool next_arrival(ms_t *out) const;
  bool quiet() const;  // nothing left on the wire and nothing in the ring

  // ---- SerialPort
  // The rule of vc_ports.h: kBusy while a transmitted byte is still on the wire.
  Status set_baud(uint32_t baud) override;
  bool tx_idle() override { return wire_.idle(clock_.now * 1000); }
#if !VCORE_OBSERVER
  Status transmit(ByteView bytes) override;
#endif
  // When the last transmitted bit has left, in milliseconds, rounded up.
  ms_t tx_drained_at() const { return (wire_.free_at_us() + 999) / 1000; }

  void set_tap(Tap tap, void *ctx) {
    tap_ = tap;
    tap_ctx_ = ctx;
  }

  // ---- what happened
  uint32_t baud = 9600;
  uint32_t baud_changes = 0;
  uint32_t baud_refused = 0;  // set_baud calls that got kBusy: transmit was not drained
  uint32_t wire_bytes = 0;  // arrived on the wire so far
  uint32_t dropped = 0;     // arrived while the ring was full
  uint32_t read_bytes = 0;  // taken out by the adapter
  bool link_up = true;
  uint32_t refuse_tx = 0;  // the next this many transmits get kBusy
  uint32_t tx_count = 0;
  uint32_t tx_bytes = 0;
  uint32_t tx_refused = 0;

  struct Sent {
    ms_t at;
    uint8_t len;
    uint8_t bytes[4];  // the first few
  };
  FixedVec<Sent, kTxLog> sent;  // the first kTxLog transmits
  uint32_t count_sent(uint8_t first_byte) const;

 private:
  struct Burst {
    uint64_t start_us;
    uint32_t count;
    uint32_t next;  // bytes already moved to the ring or dropped
    uint32_t baud;
    uint8_t seed;
  };
  struct Note {
    ms_t at;
    uint8_t len;
    uint8_t bytes[8];
    bool done;
  };
  static uint64_t arrival_us(const Burst &burst, uint32_t index);
  void land(uint8_t byte);

  VirtualClock &clock_;
  TxWire wire_;
  Tap tap_ = nullptr;
  void *tap_ctx_ = nullptr;
  Ring<uint8_t, kRingBytes> ring_;
  FixedVec<Burst, kBursts> bursts_;
  FixedVec<Note, kNotes> notes_;
};

// ---------------------------------------------------------------------------- https jobs

// The HTTPS worker as a script: each job takes a planned time and ends with a planned
// status and reply. It keeps the request, and so the leases, until that time. It keeps the
// request's whole-job limit as the real worker does: a planned time past job_timeout_ms
// ends at the limit with kTimeout.
//
// It owns its reply bytes the way the real worker does (va_https.h): two buffers, the
// worker writes one, and the one a completion is given is not written again before that
// completion returns. This double writes a job's reply the moment the job is submitted,
// which is the worst moment the real worker could choose. `one_reply_buffer` models the
// fault of review finding 2, so that a test can show it would notice.
class ScriptedHttps final : public HttpsJobs {
 public:
  using Block = void (*)(void *ctx, uint32_t ms);

  explicit ScriptedHttps(VirtualClock &clock) : clock_(clock) {}

  // What the next submitted job will do.
  void plan(uint32_t duration_ms, Status status, const char *reply);
  // The negative control: run the job inside submit(), as a blocking call on the loop
  // thread would. `block` makes that much time pass with no loop pass.
  void set_inline(Block block, void *ctx) {
    block_ = block;
    block_ctx_ = ctx;
  }

  Status submit(HttpsRequest &&request, JobId id) override;

  // The adapter's side: if the job in hand has finished by `now`, end the leases and
  // deliver the completion. True when something was delivered.
  bool deliver_due(Core &core, ms_t now);
  bool next_due(ms_t *out) const;
  bool busy() const { return busy_; }

  uint32_t submitted = 0;
  uint32_t refused = 0;
  uint32_t delivered = 0;
  uint32_t limited = 0;  // jobs that ran into their own job_timeout_ms
  bool one_reply_buffer = false;  // the fault: the next job's reply lands in the buffer a completion still reads
  JobId last_id = 0;
  uint16_t last_port = 0;
  ByteBuf<128> last_head;  // the first bytes of the last request's head

 private:
  VirtualClock &clock_;
  Block block_ = nullptr;
  void *block_ctx_ = nullptr;
  bool busy_ = false;
  bool hit_limit_ = false;
  HttpsRequest held_;
  JobId held_id_ = 0;
  ms_t finish_at_ = 0;
  uint32_t plan_ms_ = 0;
  Status plan_status_ = Status::kOk;
  const char *plan_reply_ = "";
  static constexpr size_t kReplyBytes = 128;
  uint8_t reply_[2][kReplyBytes] = {};
  size_t reply_len_ = 0;
  bool reply_cut_ = false;
  uint8_t fill_ = 0;  // the buffer the worker writes
};

// ---------------------------------------------------------------------------- tcp client

// One outbound TCP connection as a script, on virtual time. The far end is an echo: what
// the client sends comes back `echo_delay_ms` later. The link takes at most `window` bytes
// before it is full, which is how a test makes back-pressure. Events are handed to the
// core by deliver_due(), never from inside connect(), send() or close().
class ScriptedTcp final : public TcpClient {
 public:
  static constexpr size_t kQueueBytes = 4096;  // bytes on their way back
  static constexpr size_t kSegments = 64;
  static constexpr size_t kUnlimited = static_cast<size_t>(-1);

  explicit ScriptedTcp(VirtualClock &clock) : clock_(clock) {}

  // ---- the script
  uint32_t connect_ms = 20;     // how long a connect takes
  bool connect_fails = false;   // the next connect ends in kClosed
  uint32_t echo_delay_ms = 5;
  bool echo = true;
  size_t window = kUnlimited;   // bytes the link still has room for
  // The far end closes the link at `at`. Bytes that are due before then still arrive.
  void peer_close_at(ms_t at) {
    peer_close_ = true;
    peer_close_at_ = at;
  }

  // ---- TcpClient
  Status connect(const char *host, uint16_t port) override;
  Result<size_t> send(ByteView bytes) override;
  void close() override;

  // ---- the adapter's side
  // Hand the core every event that is due by `now`, in order. True when there was one.
  bool deliver_due(Core &core, ms_t now);
  bool next_due(ms_t *out) const;
  bool connected() const { return state_ == State::kUp; }
  // No link, none being made, and nothing on its way.
  bool idle() const { return state_ == State::kDown; }

  // ---- what happened
  uint32_t connects = 0;      // connect() calls that were taken
  uint32_t refused = 0;       // connect() calls that got kBusy
  uint32_t sends = 0;
  uint32_t sent_bytes = 0;
  uint32_t short_sends = 0;   // sends that took fewer bytes than offered
  uint32_t closes = 0;        // close() calls of our own on a link that was there
  uint32_t events = 0;        // events handed to the core
  const char *last_host = "";
  uint16_t last_port = 0;

 private:
  enum class State : uint8_t { kDown, kConnecting, kUp };
  struct Segment {
    ms_t due;
    uint32_t count;
  };

  VirtualClock &clock_;
  State state_ = State::kDown;
  ms_t connect_done_ = 0;
  bool will_fail_ = false;
  bool peer_close_ = false;
  ms_t peer_close_at_ = 0;
  Ring<uint8_t, kQueueBytes> queue_;
  Ring<Segment, kSegments> segments_;
};

}  // namespace vt

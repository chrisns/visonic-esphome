#pragma once
// The interfaces between the core and the outside world. The adapter (components/visonic)
// implements them for ESPHome, tests/native implements them as scripted stubs.
// Contract: docs/design/core-contracts.md, "Interfaces" and "Threading".
//
// Input does not come through these interfaces. The adapter pushes it into the Core's
// entry points (on_bytes, on_tcp, on_https_done), each with the time it was read.

#include <cstddef>
#include <cstdint>
#include <utility>

#include "vc_bytes.h"
#include "vc_config.h"
#include "vc_log.h"
#include "vc_result.h"
#include "vc_time.h"

namespace vcore {

// ---------------------------------------------------------------------------- clock, random

class Clock {
 public:
  // Monotonic milliseconds. The adapter reads this once per loop pass and hands the value
  // to the Core. The core itself never calls it, so a run can be replayed from its inputs.
  virtual ms_t now_ms() = 0;
  virtual WallTime wall() = 0;

 protected:
  ~Clock() = default;
};

class Random {
 public:
  virtual uint32_t next_u32() = 0;

  // A number from lo to hi, both included. For jitter and backoff, not for secrets.
  uint32_t between(uint32_t lo, uint32_t hi) {
    if (hi <= lo)
      return lo;
    const uint32_t span = hi - lo;
    return span == UINT32_MAX ? next_u32() : lo + next_u32() % (span + 1);
  }

 protected:
  ~Random() = default;
};

// ---------------------------------------------------------------------------- store

// Raw storage of small blobs under fixed 32-bit keys. Use it through vc_store.h, which
// adds the version, the checksum and the stated default.
class Store {
 public:
  static constexpr size_t kMaxBytes = 255;

  // Fill `out` with the blob stored under `key`. kBlank when there is none, and also when
  // what is stored has another length than `len`: the backends cannot tell those apart.
  virtual Status read(uint32_t key, uint8_t *out, size_t len) = 0;
  // Stage a blob. It is not durable until sync() has returned kOk.
  virtual Status write(uint32_t key, const uint8_t *data, size_t len) = 0;
  virtual Status sync() = 0;

 protected:
  ~Store() = default;
};

// ---------------------------------------------------------------------------- serial port

// Which way bytes travelled on the panel's serial line. A master only ever receives
// kFromPanel. An observer on a passive tap receives both.
enum class Dir : uint8_t { kFromPanel, kToPanel };

// How long bytes that were handed to a UART stay on the wire: ten bit times each (8N1),
// one after the other. Every SerialPort keeps this count the same way, so "transmit is
// drained" means the same thing on the ESP32, on host and in the tests.
class TxWire {
 public:
  // `bytes` were handed over at `now_us`, at `baud`. They follow what is still going out.
  void add(uint64_t now_us, size_t bytes, uint32_t baud) {
    if (baud == 0 || bytes == 0)
      return;
    const uint64_t start = now_us > free_at_us_ ? now_us : free_at_us_;
    free_at_us_ = start + (static_cast<uint64_t>(bytes) * 10u * 1000000u + baud - 1) / baud;
  }
  // True when the last bit has left.
  bool idle(uint64_t now_us) const { return now_us >= free_at_us_; }
  uint64_t free_at_us() const { return free_at_us_; }
  // The line itself went away: nothing is on it any more.
  void reset() { free_at_us_ = 0; }

 private:
  uint64_t free_at_us_ = 0;
};

// THE RULE FOR CHANGING BAUD, the same on every platform:
//   * The rate of our UART changes only when transmit is drained: every byte handed to
//     transmit() has left the wire. Until then set_baud() answers kBusy and changes
//     nothing. So no frame is ever cut in two rates, and none leaves at a rate it was
//     not handed over at.
//   * tx_idle() says whether transmit is drained. A caller that wants to change rate
//     after a frame waits for it, then calls set_baud().
//   * A byte is on the wire for ten bit times at the rate it was handed over at (TxWire).
//   * Asking for the rate the port is already at is kOk at any time and does nothing.
//   * kBadArgument for a rate the line cannot have. kOk: the new rate holds for everything
//     sent and received from now on.
//   * Nothing here can make the receive side safe. A byte that is arriving while the rate
//     changes is lost or garbled. The caller changes rate at a quiet moment: after the
//     panel's acknowledgement has come in at the old rate.
class SerialPort {
 public:
  virtual Status set_baud(uint32_t baud) = 0;
  // A port that does not say is never idle: its caller then never changes rate. That is
  // the safe answer, and it is what a port gets until it keeps the rule above.
  virtual bool tx_idle() { return false; }

#if !VCORE_OBSERVER
  // The one way to put bytes on the line. It takes all of them or none (kBusy when the
  // transmit buffer has no room, kLinkDown when there is no line) and never waits.
  // Observer builds do not have this function, so they cannot contain a call to it.
  virtual Status transmit(ByteView bytes) = 0;
#endif

 protected:
  ~SerialPort() = default;
};

// ---------------------------------------------------------------------------- tcp client

enum class TcpEvent : uint8_t {
  kConnected,  // connect() succeeded
  kData,       // bytes arrived
  kClosed,     // the peer closed, connect() failed, or the link was lost
};

// One outbound TCP connection. Every call returns at once. What happens later arrives
// through Core::on_tcp.
class TcpClient {
 public:
  // Start connecting. kConnected or kClosed follows as an event. `host` must stay valid:
  // it is a string from the build configuration, never one built at run time.
  virtual Status connect(const char *host, uint16_t port) = 0;
  // Queue bytes for sending. Returns how many were taken, which can be fewer than offered.
  virtual Result<size_t> send(ByteView bytes) = 0;
  // Synchronous and cannot fail. No event follows a close() of our own.
  virtual void close() = 0;

 protected:
  ~TcpClient() = default;
};

// ---------------------------------------------------------------------------- https jobs

// A loan of bytes that the core owns to someone who will read them later (the HTTPS
// worker). Move-only. The loan ends when the Lease is destroyed or end() is called, and
// the lender is told through `ended`. While a loan is out the lender must not change the
// bytes. Ending a loan happens on the loop thread only.
class Lease {
 public:
  using Ended = void (*)(void *ctx);

  Lease() = default;
  explicit Lease(ByteView bytes, Ended ended = nullptr, void *ctx = nullptr)
      : bytes_(bytes), ended_(ended), ctx_(ctx), active_(true) {}
  Lease(Lease &&other) noexcept { take(other); }
  Lease &operator=(Lease &&other) noexcept {
    if (this != &other) {
      end();
      take(other);
    }
    return *this;
  }
  Lease(const Lease &) = delete;
  Lease &operator=(const Lease &) = delete;
  ~Lease() { end(); }

  bool active() const { return active_; }
  ByteView bytes() const { return active_ ? bytes_ : ByteView(); }

  void end() {
    if (!active_)
      return;
    active_ = false;
    bytes_ = ByteView();
    if (ended_ != nullptr)
      ended_(ctx_);
  }

 private:
  void take(Lease &other) {
    bytes_ = other.bytes_;
    ended_ = other.ended_;
    ctx_ = other.ctx_;
    active_ = other.active_;
    other.active_ = false;
    other.bytes_ = ByteView();
  }

  ByteView bytes_;
  Ended ended_ = nullptr;
  void *ctx_ = nullptr;
  bool active_ = false;
};

using JobId = uint32_t;  // 0 is "none". Ids are never reused.

// One HTTPS exchange: connect, send head then body, read the reply. The core builds the
// HTTP/1.1 bytes itself. Move-only, because of the leases.
struct HttpsRequest {
  const char *host = nullptr;  // from the build configuration. The host build ignores it and dials 127.0.0.1
  uint16_t port = 0;
  uint32_t io_timeout_ms = 10000;  // for each of the worker's own connect, write and read calls
  // The limit for the whole job, from the moment the worker takes it: connect, handshake,
  // write and read together. A job that is still running at its limit ends there with
  // kTimeout, and the worker is free for the next job. The worker checks the limit between
  // transport calls and never lets one call run past it, so it is free at most one
  // scheduling delay later. 0 is not a limit and is refused: every job has a bound. So is a
  // limit above kMaxJobTimeoutMs. An I/O timeout of 0, or one longer than the job's limit,
  // means "as long as the job has left": the worker cuts every wait to that anyway.
  uint32_t job_timeout_ms = kDefaultJobTimeoutMs;
  Lease head;
  Lease body;  // may be empty

  static constexpr uint32_t kDefaultJobTimeoutMs = 30000;
  // The longest limit a job may ask for: ten minutes. Past it a request is refused, as it
  // is for 0. The worker hands these times to calls that count them in a signed 32-bit
  // number of milliseconds, where a value from 2^31 up reads as "no limit at all", so
  // "very long" would have been "for ever".
  static constexpr uint32_t kMaxJobTimeoutMs = 600000;
};

struct HttpsResult {
  Status status = Status::kFailed;
  // The adapter's buffer. It is the receiver's for the length of on_https_done and does
  // not change in that time, also when a job is submitted from inside the call: the
  // adapter gives that job another buffer to write its reply into.
  ByteView reply;
};

class HttpsJobs {
 public:
  // Loop thread only. kOk: the adapter has taken the request (it is moved from) and will
  // report through Core::on_https_done(id, ...) on the loop thread, after it has ended
  // the leases. A submit made from inside on_https_done is allowed, and must leave the
  // reply of the job that just ended untouched until that call returns. Any other status: the request is untouched. kBusy while the worker holds
  // a job, including one whose result nobody wants any more. The worker holds a job no
  // longer than its job_timeout_ms: at that limit it reports kTimeout.
  virtual Status submit(HttpsRequest &&request, JobId id) = 0;

 protected:
  ~HttpsJobs() = default;
};

// ---------------------------------------------------------------------------- local-only guard

// True for a dotted IPv4 address in 127.0.0.0/8 and for nothing else: not a name, not
// "localhost", not IPv6, not an address with anything after it. Host adapters call this
// before any socket call and refuse to go on when it is false.
bool is_loopback_ipv4(const char *address);

}  // namespace vcore

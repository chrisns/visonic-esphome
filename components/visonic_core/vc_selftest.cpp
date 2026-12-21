#include "vc_selftest.h"

#include <utility>

namespace vcore {

namespace {

// The canned request of the self-test job. The address is the loopback stub and nothing else.
const char kJobHost[] = "127.0.0.1";
const uint8_t kJobHead[] = "GET /vcore-selftest HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";

}  // namespace

// The `finally` of the operation. It is made before the first side effect, so every way
// out lets go of the line: a return, an error, or the coroutine being destroyed by a cancel.
class SelfTest::LineHold {
 public:
  LineHold(SelfTest &self_test, bool with_line) : self_test_(self_test), with_line_(with_line) {
    self_test_.holders_++;
  }
  ~LineHold() {
    self_test_.holders_--;
    self_test_.exec_.timers().disarm(self_test_.nudge_);
    if (with_line_)
      (void) self_test_.send_token(kRelease);  // a dead line is not an error here
  }
  LineHold(const LineHold &) = delete;
  LineHold &operator=(const LineHold &) = delete;

 private:
  SelfTest &self_test_;
  bool with_line_;
};

SelfTest::SelfTest(Executor &exec, OpTable &ops, SerialPort &serial, HttpsSlot &https, Store &store, TcpClient &tcp)
    : exec_(exec), ops_(ops), serial_(serial), https_(https), store_(store), tcp_(tcp) {}

// ---------------------------------------------------------------------------- the operation

Started SelfTest::start(Completion done, bool with_line) {
  if (running_)
    return Started{Status::kBusy, 0};
  if (with_line && kObserver)
    return Started{Status::kRefused, 0};
  OpTable::Slot *slot = ops_.claim(Completion{&SelfTest::finished, this});
  if (slot == nullptr)
    return Started{Status::kQueueFull, 0};
  const Started started = ops_.launch(slot, run(slot, with_line));
  if (started.ok()) {
    running_ = true;
    done_ = done;
  }
  return started;
}

void SelfTest::finished(void *self, Ticket ticket, Status status) {
  auto *self_test = static_cast<SelfTest *>(self);
  const Completion done = self_test->done_;
  self_test->done_ = Completion{};
  self_test->running_ = false;
  if (status == Status::kOk)
    self_test->passes_++;
  if (done.fn != nullptr)
    done.fn(done.ctx, ticket, status);
}

Root SelfTest::run(OpTable::Slot *slot, bool with_line) {
  LineHold hold(*this, with_line);  // from here on every way out releases
  co_await SleepUntil(exec_.now() + kPauseMs);
  if (with_line) {
    if (send_token(kProbe) != Status::kOk) {
      slot->result = Status::kLinkDown;
      co_return;
    }
  } else {
    exec_.timers().arm_in(nudge_, kNudgeMs, &SelfTest::nudged, this);  // we answer ourselves
  }
  Result<uint32_t> answer = co_await answer_.wait(kAnswerTimeoutMs);
  if (!answer.ok()) {
    slot->result = answer.status;
    co_return;
  }
  Result<uint32_t> silence = co_await answer_.wait(kSilenceMs);  // nobody answers this one
  if (silence.status != Status::kTimeout) {
    slot->result = Status::kFailed;
    co_return;
  }
  Result<uint32_t> sum = co_await add_later(answer.value, 1);
  if (!sum.ok()) {
    slot->result = sum.status;
    co_return;
  }
  slot->result = sum.value == answer.value + 1 ? Status::kOk : Status::kFailed;
}

Task<uint32_t> SelfTest::add_later(uint32_t a, uint32_t b) {
  co_await SleepUntil(exec_.now() + kPauseMs);
  co_return a + b;
}

void SelfTest::nudged(void *self) { (void) static_cast<SelfTest *>(self)->answer_.signal(kEcho); }

Status SelfTest::send_token(uint8_t token) {
#if !VCORE_OBSERVER
  return serial_.transmit(ByteView(&token, 1));
#else
  (void) token;
  return Status::kRefused;
#endif
}

// ---------------------------------------------------------------------------- the stream consumer

Status SelfTest::begin_stream(uint16_t chunk_bytes, bool acknowledge) {
  if (chunk_bytes == 0)
    return Status::kBadArgument;
  chunk_bytes_ = chunk_bytes;
  stream_acks_ = acknowledge;
  in_chunk_ = 0;
  acks_owed_ = 0;
  stream_ = StreamStats{};
  return Status::kOk;
}

void SelfTest::end_stream() {
  chunk_bytes_ = 0;
  acks_owed_ = 0;
}

void SelfTest::on_bytes(Dir dir, ByteView bytes) {
  if (dir != Dir::kFromPanel)
    return;
  if (chunk_bytes_ != 0) {
    stream_.bytes += static_cast<uint32_t>(bytes.size);
    in_chunk_ += static_cast<uint32_t>(bytes.size);
    while (in_chunk_ >= chunk_bytes_) {
      in_chunk_ -= chunk_bytes_;
      stream_.chunks++;
      if (stream_acks_)
        acks_owed_++;
    }
    flush_acks();
    return;
  }
  for (size_t i = 0; i < bytes.size; i++) {
    if (bytes[i] == kEcho)
      (void) answer_.signal(kEcho);  // dropped when no operation waits for it
  }
}

void SelfTest::on_tick() {
  if (chunk_bytes_ != 0)
    flush_acks();  // an ack the port had no room for goes out as soon as it has
  if (echo_state_ == EchoState::kRunning)
    pump_echo();  // what the link had no room for goes out as soon as it has
}

// ---------------------------------------------------------------------------- the echo run

Status SelfTest::start_echo(const char *host, uint16_t port, uint32_t count) {
  if (echo_state_ == EchoState::kConnecting || echo_state_ == EchoState::kRunning)
    return Status::kBusy;
  if (count == 0)
    return Status::kBadArgument;
  const uint32_t connected = echo_.connected;
  const uint32_t closed = echo_.closed;
  echo_ = EchoStats{};
  echo_.connected = connected;  // these two count over the life of the core
  echo_.closed = closed;
  echo_.wanted = count;
  const Status started = tcp_.connect(host, port);
  echo_.last = started;
  echo_state_ = started == Status::kOk ? EchoState::kConnecting : EchoState::kFailed;
  return started;
}

void SelfTest::stop_echo() {
  if (echo_state_ == EchoState::kConnecting || echo_state_ == EchoState::kRunning) {
    tcp_.close();
    echo_.last = Status::kCancelled;
    echo_state_ = EchoState::kFailed;
  }
}

void SelfTest::pump_echo() {
  while (echo_.sent < echo_.wanted) {
    uint8_t chunk[kEchoChunk];
    const uint32_t left = echo_.wanted - echo_.sent;
    const size_t offered = left < sizeof(chunk) ? left : sizeof(chunk);
    for (size_t i = 0; i < offered; i++)
      chunk[i] = echo_pattern(echo_.sent + static_cast<uint32_t>(i));
    const Result<size_t> taken = tcp_.send(ByteView(chunk, offered));
    if (!taken.ok())
      return;  // the link is going down: the kClosed event ends the run
    echo_.sent += static_cast<uint32_t>(taken.value);
    if (taken.value < offered) {
      echo_.short_sends++;
      return;  // no room for more now. The next tick tries again
    }
  }
}

void SelfTest::on_tcp(TcpEvent event, ByteView bytes) {
  switch (event) {
    case TcpEvent::kConnected:
      echo_.connected++;
      if (echo_state_ == EchoState::kConnecting) {
        echo_state_ = EchoState::kRunning;
        pump_echo();
      }
      return;
    case TcpEvent::kData:
      if (echo_state_ != EchoState::kRunning)
        return;
      for (size_t i = 0; i < bytes.size; i++) {
        if (echo_.received >= echo_.wanted || bytes[i] != echo_pattern(echo_.received))
          echo_.mismatched++;
        echo_.received++;
      }
      if (echo_.received >= echo_.wanted) {
        tcp_.close();
        echo_.last = echo_.mismatched == 0 && echo_.received == echo_.wanted ? Status::kOk : Status::kFailed;
        echo_state_ = echo_.last == Status::kOk ? EchoState::kDone : EchoState::kFailed;
      }
      return;
    case TcpEvent::kClosed:
      echo_.closed++;
      if (echo_state_ == EchoState::kConnecting || echo_state_ == EchoState::kRunning) {
        echo_.last = Status::kLinkDown;
        echo_state_ = EchoState::kFailed;
      }
      return;
  }
}

void SelfTest::flush_acks() {
#if !VCORE_OBSERVER
  while (acks_owed_ > 0) {
    const uint8_t ack[2] = {kAck, static_cast<uint8_t>(stream_.acks)};
    if (serial_.transmit(ByteView(ack, sizeof(ack))) != Status::kOk) {
      stream_.ack_retries++;
      return;
    }
    stream_.acks++;
    acks_owed_--;
  }
#else
  acks_owed_ = 0;  // an observer never answers
#endif
}

// ---------------------------------------------------------------------------- the job and the store

Result<JobId> SelfTest::start_job(uint16_t port, uint32_t timeout_ms) {
  return start_job(ByteView(kJobHead, sizeof(kJobHead) - 1), port, timeout_ms);
}

Result<JobId> SelfTest::start_job(ByteView head, uint16_t port, uint32_t timeout_ms) {
  if (job_.lent)
    return Status::kBusy;  // the worker still reads the request bytes of the last job
  if (head.empty())
    return Status::kBadArgument;
  HttpsRequest request;
  request.host = kJobHost;
  request.port = port;
  // The worker gets the same limit as the slot: when the slot stops waiting the worker stops
  // too. Each transport call may use all of it, so that the limit of the whole job is the
  // one that counts: a far end that is silent for longer than the default I/O timeout,
  // and answers inside the job's limit, is still answered.
  if (timeout_ms != 0) {
    request.job_timeout_ms = timeout_ms;
    request.io_timeout_ms = timeout_ms;
  }
  request.head = Lease(head, &SelfTest::lease_ended, this);
  job_.lent = true;
  Result<JobId> id = https_.start(std::move(request), timeout_ms, HttpsDone{&SelfTest::job_done, this});
  // If the job was refused the request was not taken: it dies here and the loan ends.
  if (id.ok())
    job_.started++;
  return id;
}

void SelfTest::lease_ended(void *self) { static_cast<SelfTest *>(self)->job_.lent = false; }

void SelfTest::job_done(void *self, Status status, ByteView reply) {
  auto *self_test = static_cast<SelfTest *>(self);
  self_test->job_.finished++;
  self_test->job_.last = status;
  self_test->job_.reply_bytes = static_cast<uint32_t>(reply.size);
}

Result<uint32_t> SelfTest::count_boot(Status *was) {
  Loaded<BootRecord> loaded = load<BootRecord>(store_);
  if (was != nullptr)
    *was = loaded.state;
  BootRecord next{loaded.value.boots + 1};
  const Status saved = save(store_, next);
  if (saved != Status::kOk)
    return saved;
  return next.boots;
}

}  // namespace vcore

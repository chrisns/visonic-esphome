// The HTTPS worker hand-off under ThreadSanitizer.
//
// What is built: the real adapter source, components/visonic/va_https.cpp, as a host build
// compiles it, against the real core. ESPHome itself is replaced by three small headers in
// shim/. So the code under test is the code that ships: the worker thread, the two
// mutex-guarded flags that are its queue of depth one, and the delivery of the result on
// the loop thread (docs/design/core-contracts.md, section 2).
//
// What runs: this file is the loop thread. It submits several hundred jobs through the
// core's HttpsSlot and polls the worker as the hub's loop() does. A second thread in here
// is a small server on 127.0.0.1 that the worker's transport talks to. The jobs come in
// nine kinds, in turn: plain ones, one that is cancelled while the worker is still
// in its transport call, one that the slot times out, one through the worker's sleep hook,
// one to a port where nobody listens, one whose far end is slower than the job's own limit,
// one whose connect is never answered, and one whose completion starts the next job and
// then goes on reading its own reply while the worker runs that next job (review finding
// 2: the reply buffer must not be the worker's again while the completion holds it).
// While the worker is busy the loop keeps offering it work, which it must refuse and
// leave untouched.
//
// What is checked, besides ThreadSanitizer finding no race:
//   * every accepted job is answered exactly once, cancelled, or timed out, never two of
//     those, and the answer is that job's own (the id and the checksum of its body);
//   * a job that was given up is still finished by the worker and its completion is
//     dropped by id;
//   * a job that reaches its own limit, and a connect that is never answered, end with a
//     timeout from the worker itself, in time, and the worker takes the next job;
//   * a refused request is untouched: its loans are still out;
//   * every loan ends once, on the loop thread, and the worker never wrote a lent byte;
//   * a reply stays as it was for the whole of its completion, also when that completion
//     has started the next job.
//
// Exit status 0 when all of that holds. ThreadSanitizer makes it non-zero by itself when
// it reports. tests/native/tsan/run.sh also builds this against two changed copies of the
// adapter, each of which must be reported: one with a lock taken out (a race on a flag),
// and one in which the next job's reply goes into the buffer the completion still reads
// (a race on the bytes that cross the threads).
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include "esphome/core/application.h"
#include "va_https.h"

namespace esphome {
Application App;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
}  // namespace esphome

namespace {

using esphome::visonic::HttpsWorker;

int g_failures = 0;
#define EXPECT(cond) \
  do { \
    if (!(cond)) { \
      g_failures++; \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
  } while (0)

vcore::ms_t now_ms() {
  static const auto start = std::chrono::steady_clock::now();
  return static_cast<vcore::ms_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

// ---- what the core needs besides the worker: none of it is used by this test.
class QuietClock final : public vcore::Clock {
 public:
  vcore::ms_t now_ms() override { return ::now_ms(); }
  vcore::WallTime wall() override { return vcore::WallTime{}; }
};
class CountingRandom final : public vcore::Random {
 public:
  uint32_t next_u32() override { return this->state_ = this->state_ * 1664525u + 1013904223u; }

 private:
  uint32_t state_{12345};
};
class NoStore final : public vcore::Store {
 public:
  vcore::Status read(uint32_t, uint8_t *, size_t) override { return vcore::Status::kBlank; }
  vcore::Status write(uint32_t, const uint8_t *, size_t) override { return vcore::Status::kOk; }
  vcore::Status sync() override { return vcore::Status::kOk; }
};
class NoLog final : public vcore::Log {
 public:
  void text(vcore::LogLevel, const char *) override {}
  void number(vcore::LogLevel, const char *, int64_t) override {}
  void frame(vcore::LogLevel, const char *, const vcore::RedactedFrame &) override {}
};
class NoTcp final : public vcore::TcpClient {
 public:
  vcore::Status connect(const char *, uint16_t) override { return vcore::Status::kLinkDown; }
  vcore::Result<size_t> send(vcore::ByteView) override { return vcore::Status::kLinkDown; }
  void close() override {}
};
class NoSerial final : public vcore::SerialPort {
 public:
  vcore::Status set_baud(uint32_t) override { return vcore::Status::kOk; }
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView) override { return vcore::Status::kLinkDown; }
#endif
};

// ---- the far end: a server on 127.0.0.1 that answers one request per connection.
// Request: "J <id> <body bytes> <delay ms>\n" and then the body. Reply, after the delay:
// "R <id> <sum of the body bytes>\n", and the connection is closed. A delay of
// kLongReplyMark asks for no delay and for kLongReplyPad more bytes after that line: a
// reply that does not fit the worker's buffer.
constexpr unsigned kLongReplyMark = 9999;
constexpr unsigned kLongReplyPad = 2500;  // with the reply line, well past the worker's 2048 bytes

class StubServer {
 public:
  bool start() {
    this->listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (this->listener_ < 0)
      return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // loopback and nothing else
    addr.sin_port = 0;
    if (::bind(this->listener_, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0 ||
        ::listen(this->listener_, 4) != 0)
      return false;
    socklen_t size = sizeof(addr);
    ::getsockname(this->listener_, reinterpret_cast<sockaddr *>(&addr), &size);
    this->port_ = ntohs(addr.sin_port);
    this->thread_ = std::thread([this]() { this->serve_(); });
    return true;
  }
  void stop() {
    this->stopping_.store(true);
    ::shutdown(this->listener_, SHUT_RDWR);
    ::close(this->listener_);
    if (this->thread_.joinable())
      this->thread_.join();
  }
  uint16_t port() const { return this->port_; }
  unsigned served() const { return this->served_.load(); }

 private:
  void serve_() {
    while (!this->stopping_.load()) {
      const int fd = ::accept(this->listener_, nullptr, nullptr);
      if (fd < 0)
        break;
      this->answer_(fd);
      ::close(fd);
    }
  }
  void answer_(int fd) {
    char line[64];
    size_t have = 0;
    while (have + 1 < sizeof(line)) {
      if (::recv(fd, line + have, 1, 0) != 1)
        return;
      if (line[have++] == '\n')
        break;
    }
    line[have] = '\0';
    unsigned id = 0, length = 0, delay = 0;
    if (std::sscanf(line, "J %u %u %u", &id, &length, &delay) != 3)
      return;
    unsigned sum = 0;
    uint8_t body[512];
    unsigned got = 0;
    while (got < length) {
      const ssize_t n = ::recv(fd, body, length - got < sizeof(body) ? length - got : sizeof(body), 0);
      if (n <= 0)
        return;
      for (ssize_t i = 0; i < n; i++)
        sum += body[i];
      got += static_cast<unsigned>(n);
    }
    const bool long_reply = delay == kLongReplyMark;
    if (delay > 0 && !long_reply)
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    char reply[48];
    const int size = std::snprintf(reply, sizeof(reply), "R %u %u\n", id, sum);
    ::send(fd, reply, static_cast<size_t>(size), 0);
    if (long_reply) {
      char pad[kLongReplyPad];
      std::memset(pad, '.', sizeof(pad));
      ::send(fd, pad, sizeof(pad), 0);
    }
    this->served_.fetch_add(1);
  }

  int listener_{-1};
  uint16_t port_{0};
  std::thread thread_;
  std::atomic<bool> stopping_{false};
  std::atomic<unsigned> served_{0};
};

// ---- the loop thread's side of one job
enum class Kind : uint8_t { PLAIN, CANCEL, SLOT_TIMEOUT, SLEEP_HOOK, DEAD_PORT, JOB_LIMIT, CONNECT_HANG, CHAIN, LONG_REPLY };

// How long a CHAIN completion goes on reading its reply after it has started the next
// job. Long enough for the worker to connect, send and receive that job's reply.
constexpr unsigned kHoldReplyMs = 30;

// The far end of a JOB_LIMIT job answers after this long, and the job's limit is much shorter.
constexpr unsigned kSlowReplyMs = 250;
constexpr uint32_t kJobLimitMs = 25;
// The I/O timeout of a CONNECT_HANG job: how long its connect may go unanswered.
constexpr uint32_t kConnectTimeoutMs = 25;
// A worker that reports this much after its limit did not keep it.
constexpr vcore::ms_t kLimitSlackMs = 150;

struct Buffers {
  char head[48];
  uint8_t body[200];
  uint8_t copy[200];  // what the body was when it was lent: the worker must not change it
  size_t body_size = 0;
  int on_loan = 0;  // loans of this pair that are out (head and body)
};

struct Driver {
  std::thread::id loop_thread;
  Buffers buffers[2];
  // the job in hand
  Kind kind = Kind::PLAIN;
  vcore::JobId id = 0;
  unsigned body_sum = 0;
  bool answered = false;
  vcore::ms_t cancel_at = 0;
  vcore::ms_t started_at = 0;
  // totals
  unsigned accepted = 0, answered_ok = 0, answered_error = 0, timed_out = 0, cancelled = 0;
  unsigned refused_busy = 0, refused_untouched = 0, loans_ended = 0, loans_off_thread = 0, wrong_reply = 0;
  unsigned double_answer = 0, changed_by_worker = 0;
  unsigned limited = 0, connect_timeouts = 0, limit_kept_late = 0;
  // the loop's own counts, here so that a completion can start a job as the loop does
  vcore::HttpsSlot *slot = nullptr;
  uint16_t port = 0;
  unsigned jobs = 0;      // how many the run is for
  unsigned next = 0;      // jobs offered and accepted so far
  unsigned finished = 0;  // jobs that are over for the loop (answered, timed out or cancelled)
  vcore::JobId last_id = 0;
  unsigned chained = 0;        // jobs started from inside a completion
  unsigned chain_refused = 0;  // ... that the slot or the worker did not take
  unsigned reply_changed = 0;  // times a completion saw its own reply change under it
  unsigned cut_replies = 0;    // replies longer than the worker's buffer, reported as cut
};

Driver g;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void loan_ended(void *ctx) {
  auto *buffers = static_cast<Buffers *>(ctx);
  buffers->on_loan--;
  g.loans_ended++;
  if (std::this_thread::get_id() != g.loop_thread)
    g.loans_off_thread++;
  if (buffers->on_loan == 0 && std::memcmp(buffers->body, buffers->copy, buffers->body_size) != 0)
    g.changed_by_worker++;
}

vcore::Result<vcore::JobId> offer(vcore::HttpsSlot &slot, Buffers &buffers, unsigned number, uint16_t port, unsigned delay_ms,
                                  uint32_t timeout_ms, vcore::JobId next_id, uint32_t io_timeout_ms, uint32_t job_timeout_ms);

// From inside the completion of a CHAIN job: start the next job, then keep reading this
// job's reply for kHoldReplyMs. The contract (vc_https.h) allows both, so the bytes must
// stay as they were. Returns true when the next job was started and is now the one in hand.
bool chain_and_hold(vcore::ByteView reply) {
  char mine[64];
  const size_t size = reply.size < sizeof(mine) ? reply.size : sizeof(mine);
  std::memcpy(mine, reply.data, size);
  Buffers *pair = g.buffers[0].on_loan == 0 ? &g.buffers[0] : g.buffers[1].on_loan == 0 ? &g.buffers[1] : nullptr;
  if (pair == nullptr) {
    g.chain_refused++;  // the loans of the finished job must have ended before its completion
    return false;
  }
  const vcore::Result<vcore::JobId> started = offer(*g.slot, *pair, g.next, g.port, 0, 5000, g.last_id + 1, 2000, 5000);
  if (!started.ok()) {
    g.chain_refused++;
    return false;
  }
  const vcore::ms_t until = now_ms() + kHoldReplyMs;
  bool changed = false;
  while (now_ms() < until) {
    changed = changed || std::memcmp(reply.data, mine, size) != 0;
    std::this_thread::yield();
  }
  g.reply_changed += changed ? 1 : 0;
  // The finished job is over, and the new one takes its place as the job in hand.
  g.finished++;
  g.chained++;
  g.last_id = started.value;
  g.kind = Kind::PLAIN;
  g.id = started.value;
  g.started_at = now_ms();
  g.accepted++;
  g.next++;
  g.answered = false;
  return true;
}

void job_done(void *, vcore::Status status, vcore::ByteView reply) {
  if (g.answered)
    g.double_answer++;
  g.answered = true;
  if (g.kind == Kind::JOB_LIMIT || g.kind == Kind::CONNECT_HANG) {
    // The worker's own timeout: no reply, and reported at the limit, not when the far end
    // would have answered (kSlowReplyMs) or never.
    if (status != vcore::Status::kTimeout || reply.size != 0) {
      g.wrong_reply++;
      return;
    }
    (g.kind == Kind::JOB_LIMIT ? g.limited : g.connect_timeouts)++;
    if (now_ms() - g.started_at > (g.kind == Kind::JOB_LIMIT ? kJobLimitMs : kConnectTimeoutMs) + kLimitSlackMs)
      g.limit_kept_late++;
    return;
  }
  if (status == vcore::Status::kTimeout) {
    g.timed_out++;
    return;
  }
  if (g.kind == Kind::LONG_REPLY) {
    // A reply longer than the worker's buffer: said to be cut, with the buffer full of its start.
    char start[48];
    const int start_size = std::snprintf(start, sizeof(start), "R %u %u\n", static_cast<unsigned>(g.id), g.body_sum);
    const bool right = status == vcore::Status::kOverflow && reply.size == HttpsWorker::REPLY_BYTES &&
                       std::memcmp(reply.data, start, static_cast<size_t>(start_size)) == 0 &&
                       reply.data[reply.size - 1] == '.';
    (right ? g.cut_replies : g.wrong_reply)++;
    return;
  }
  if (g.kind == Kind::DEAD_PORT) {
    g.answered_error += status == vcore::Status::kLinkDown ? 1 : 0;
    g.wrong_reply += status == vcore::Status::kLinkDown ? 0 : 1;
    return;
  }
  char expected[48];
  int size = 0;
  if (g.kind == Kind::SLEEP_HOOK)
    size = std::snprintf(expected, sizeof(expected), "HTTP/1.1 200 OK\r\n\r\n");
  else
    size = std::snprintf(expected, sizeof(expected), "R %u %u\n", static_cast<unsigned>(g.id), g.body_sum);
  if (status == vcore::Status::kOk && reply.size == static_cast<size_t>(size) && std::memcmp(reply.data, expected, reply.size) == 0)
    g.answered_ok++;
  else
    g.wrong_reply++;
  if (g.kind == Kind::CHAIN && g.next < g.jobs)
    (void) chain_and_hold(reply);
}

// Build job `number` in a buffer pair that is not on loan and offer it to the slot.
vcore::Result<vcore::JobId> offer(vcore::HttpsSlot &slot, Buffers &buffers, unsigned number, uint16_t port, unsigned delay_ms,
                                  uint32_t timeout_ms, vcore::JobId next_id, uint32_t io_timeout_ms, uint32_t job_timeout_ms) {
  buffers.body_size = 20 + number % 180;
  unsigned sum = 0;
  for (size_t i = 0; i < buffers.body_size; i++) {
    buffers.body[i] = static_cast<uint8_t>(number * 7 + i * 13);
    sum += buffers.body[i];
  }
  std::memcpy(buffers.copy, buffers.body, buffers.body_size);
  const int head_size = std::snprintf(buffers.head, sizeof(buffers.head), "J %u %u %u\n", static_cast<unsigned>(next_id),
                                      static_cast<unsigned>(buffers.body_size), delay_ms);
  vcore::HttpsRequest request;
  request.host = "ignored.invalid";  // the host transport dials 127.0.0.1 whatever this says
  request.port = port;
  request.io_timeout_ms = io_timeout_ms;
  request.job_timeout_ms = job_timeout_ms;
  buffers.on_loan = 2;
  request.head = vcore::Lease(vcore::ByteView(reinterpret_cast<const uint8_t *>(buffers.head), static_cast<size_t>(head_size)),
                              &loan_ended, &buffers);
  request.body = vcore::Lease(vcore::ByteView(buffers.body, buffers.body_size), &loan_ended, &buffers);
  const vcore::Result<vcore::JobId> started = slot.start(std::move(request), timeout_ms, vcore::HttpsDone{&job_done, nullptr});
  if (!started.ok()) {
    // Refused: the request must be untouched, so both loans are still out until it dies here.
    if (request.head.active() && request.body.active() && buffers.on_loan == 2)
      g.refused_untouched++;
    g.refused_busy += started.status == vcore::Status::kBusy ? 1 : 0;
  } else {
    g.body_sum = sum;
  }
  return started;
}

}  // namespace

int main(int argc, char **argv) {
  const unsigned jobs = argc > 1 ? static_cast<unsigned>(std::atoi(argv[1])) : 400;
  g.loop_thread = std::this_thread::get_id();

  static StubServer server;
  if (!server.start()) {
    std::printf("tsan driver: cannot listen on 127.0.0.1\n");
    return 2;
  }
  // A port where nobody listens: one the system has just handed out and that is closed
  // again, so a connect to it is refused at once. (A port that is bound and not listening
  // does not refuse on this system. The connect then hangs, and the stand-in transport has
  // no time limit of its own on connect.)
  const int dead = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in dead_addr{};
  dead_addr.sin_family = AF_INET;
  dead_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(dead, reinterpret_cast<const sockaddr *>(&dead_addr), sizeof(dead_addr));
  socklen_t dead_size = sizeof(dead_addr);
  ::getsockname(dead, reinterpret_cast<sockaddr *>(&dead_addr), &dead_size);
  const uint16_t dead_port = ntohs(dead_addr.sin_port);
  ::close(dead);
  // A port where a connect is never answered: bound, not listening, and kept that way for
  // the whole run. On this system such a connect neither succeeds nor is refused.
  const int hang = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in hang_addr{};
  hang_addr.sin_family = AF_INET;
  hang_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(hang, reinterpret_cast<const sockaddr *>(&hang_addr), sizeof(hang_addr));
  socklen_t hang_size = sizeof(hang_addr);
  ::getsockname(hang, reinterpret_cast<sockaddr *>(&hang_addr), &hang_size);
  const uint16_t hang_port = ntohs(hang_addr.sin_port);

  // The worker and the core are never destroyed: the worker thread is detached and lives
  // as long as the program, as in the firmware.
  static QuietClock clock;
  static CountingRandom random;
  static NoStore store;
  static NoLog log;
  static NoSerial serial;
  static NoTcp tcp;
  auto *worker = new HttpsWorker();
  auto *core = new vcore::Core(vcore::Ports{clock, random, store, log, serial, *worker, tcp});
  worker->set_stub_port(server.port());
  worker->setup();
  vcore::HttpsSlot &slot = core->https();

  g.slot = &slot;
  g.port = server.port();
  g.jobs = jobs;
  unsigned &next = g.next;
  unsigned &finished = g.finished;
  vcore::JobId &last_id = g.last_id;
  bool in_hand = false;
  const vcore::ms_t give_up_at = now_ms() + 120000;

  while (finished < jobs && now_ms() < give_up_at) {
    const vcore::ms_t now = now_ms();
    // One loop pass, in the hub's order: completions, then timers.
    worker->poll(*core, now);
    core->tick(now);

    if (in_hand && (g.answered || !slot.waiting())) {
      in_hand = false;
      finished++;
    }
    if (in_hand && g.kind == Kind::CANCEL && now >= g.cancel_at && slot.current() == g.id) {
      slot.cancel();  // cancel by id: the completion of this job will be dropped when it comes
      g.cancelled++;
      in_hand = false;
      finished++;
    }
    if (!in_hand && next < jobs) {
      Buffers *free_pair = g.buffers[0].on_loan == 0 ? &g.buffers[0] : g.buffers[1].on_loan == 0 ? &g.buffers[1] : nullptr;
      if (free_pair != nullptr) {
        static const Kind kinds[10] = {Kind::PLAIN, Kind::CHAIN, Kind::CANCEL, Kind::LONG_REPLY, Kind::SLOT_TIMEOUT,
                                       Kind::SLEEP_HOOK, Kind::JOB_LIMIT, Kind::CHAIN, Kind::DEAD_PORT, Kind::CONNECT_HANG};
        // The turn counts the jobs this loop started. A job that a completion started is
        // not one of them, so every kind keeps its turn.
        static unsigned turn = 0;
        const Kind kind = kinds[turn % 10];
        // The hooks and the port are the loop thread's to change only while the worker is idle.
        const bool idle = !worker->busy();
        if (idle) {
          worker->test_sleep(kind == Kind::SLEEP_HOOK ? 3 : 0, false);
          worker->set_stub_port(kind == Kind::DEAD_PORT ? dead_port : kind == Kind::CONNECT_HANG ? hang_port : server.port());
        }
        const unsigned delay = kind == Kind::LONG_REPLY ? kLongReplyMark
                               : kind == Kind::JOB_LIMIT ? kSlowReplyMs
                               : kind == Kind::CANCEL || kind == Kind::SLOT_TIMEOUT ? 12 + random.between(0, 10)
                               : random.between(0, 2);
        const uint32_t timeout = kind == Kind::SLOT_TIMEOUT ? 4 : 5000;
        g.answered = false;
        const vcore::Result<vcore::JobId> started =
            offer(slot, *free_pair, next, server.port(), delay, timeout, last_id + 1,
                  kind == Kind::CONNECT_HANG ? kConnectTimeoutMs : 2000, kind == Kind::JOB_LIMIT ? kJobLimitMs : 5000);
        if (started.ok()) {
          EXPECT(idle);  // a busy worker must never accept
          EXPECT(started.value == last_id + 1);
          last_id = started.value;
          g.kind = kind;
          g.id = started.value;
          g.cancel_at = now + random.between(0, 8);
          g.started_at = now;
          g.accepted++;
          in_hand = true;
          next++;
          turn++;
        } else {
          EXPECT(started.status == vcore::Status::kBusy && !idle);
        }
      }
    }
    esphome::App.wait_for_wake(300);
  }

  // Let the worker finish what was given up, and take the last completions.
  const vcore::ms_t drain_until = now_ms() + 5000;
  while ((worker->busy() || g.buffers[0].on_loan != 0 || g.buffers[1].on_loan != 0) && now_ms() < drain_until) {
    const vcore::ms_t now = now_ms();
    worker->poll(*core, now);
    core->tick(now);
    esphome::App.wait_for_wake(300);
  }
  server.stop();
  ::close(hang);

  const vcore::HttpsSlot::Stats stats = slot.stats();
  std::printf("tsan driver: %u jobs: %u answered, %u errors as expected, %u timed out, %u cancelled, %u ended by their own "
              "limit, %u connects never answered and given up; %u started from inside a completion that went on reading "
              "its reply (%u saw it change); %u replies too long for the buffer, reported as cut; %u offers refused while busy; %u late completions dropped "
              "by id; %u loans ended; server answered %u; worker woke the loop %u times\n",
              g.accepted, g.answered_ok, g.answered_error, g.timed_out, g.cancelled, g.limited, g.connect_timeouts,
              g.chained, g.reply_changed, g.cut_replies, g.refused_busy, stats.dropped, g.loans_ended, server.served(), esphome::App.wakes());
  EXPECT(finished == jobs && g.accepted == jobs);
  EXPECT(g.answered_ok + g.answered_error + g.timed_out + g.cancelled + g.limited + g.connect_timeouts + g.cut_replies == jobs);
  EXPECT(g.cut_replies > 0);  // a reply that did not fit was never passed off as a whole one
  EXPECT(g.wrong_reply == 0 && g.double_answer == 0);
  // A completion may start the next job and still read its own reply: the worker was free
  // for it every time, and the bytes never changed under the completion.
  EXPECT(g.chained > jobs / 20 && g.chain_refused == 0 && g.reply_changed == 0);
  EXPECT(g.timed_out > 0 && g.cancelled > 0 && g.answered_error > 0 && g.answered_ok > jobs / 3);
  // The whole-job limit and the connect timeout: the worker reported each itself, in
  // time, and went on to the next job. Without a connect timeout the first CONNECT_HANG
  // job would hold the worker for ever and this run would not finish.
  EXPECT(g.limited > 0 && g.connect_timeouts > 0 && g.limit_kept_late == 0);
  EXPECT(g.refused_busy > 0 && g.refused_untouched == g.refused_busy);
  EXPECT(stats.submitted == jobs &&
         stats.completed == g.answered_ok + g.answered_error + g.limited + g.connect_timeouts + g.cut_replies);
  EXPECT(stats.timed_out == g.timed_out && stats.cancelled == g.cancelled);
  // Every job that was given up was still finished by the worker, and dropped.
  EXPECT(stats.dropped == g.timed_out + g.cancelled);
  EXPECT(g.loans_ended == 2 * jobs + 2 * g.refused_busy && g.loans_off_thread == 0 && g.changed_by_worker == 0);
  EXPECT(!worker->busy() && core->stats().reentered == 0);
  EXPECT(esphome::App.wakes() == jobs);  // one wake per job the worker ran
  std::printf("tsan driver: %s\n", g_failures == 0 ? "PASS" : "FAIL");
  std::fflush(stdout);
  // No static destructors: the detached worker may be waiting on its condition variable.
  std::_Exit(g_failures == 0 ? 0 : 1);
}

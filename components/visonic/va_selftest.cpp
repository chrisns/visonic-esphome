#include "va_selftest.h"

#ifdef USE_VISONIC_SELF_TEST

#include <cinttypes>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "esphome/core/log.h"
#include "va_realtime.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.selftest";

// Microseconds on a monotonic clock of its own, finer than the loop's milliseconds.
static uint64_t wall_us() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

bool StallSelfTest::configure(TcpSerial *serial, HttpsWorker *https, uint16_t job_port) {
  this->serial_ = serial;
  this->https_ = https;
  this->job_port_ = job_port;
  const char *mode = std::getenv("VCORE_SELFTEST");
  if (mode == nullptr || mode[0] == '\0')
    return false;
  if (std::strcmp(mode, "link") == 0 || std::strcmp(mode, "panel") == 0 || std::strcmp(mode, "gate") == 0 ||
      std::strcmp(mode, "gate-inline") == 0)
    return false;  // the other self-tests' modes
  if (std::strcmp(mode, "stall-inline") == 0) {
    this->inline_ = true;
  } else if (std::strcmp(mode, "stall") != 0) {
    ESP_LOGE(TAG, "VCORE_SELFTEST='%s' is not a mode. Use stall, stall-inline, link, panel, gate or gate-inline.", mode);
    return false;
  }
  if (const char *ms = std::getenv("VCORE_STALL_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value >= 100 && value <= 60000)
      this->stall_ms_ = static_cast<uint32_t>(value);
  }
  // A shared CI machine can hold the whole program up for longer than 50 ms. The limit can
  // be raised there, never above 250 ms: a 2048 byte ring at 38400 baud fills in 533 ms, and
  // dropped bytes and late acks are judged on their own whatever this limit is.
  if (const char *ms = std::getenv("VCORE_STALL_MAX_GAP_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value >= MAX_TICK_GAP_MS && value <= 250)
      this->max_gap_limit_ms_ = static_cast<uint32_t>(value);
  }
  this->phase_ = Phase::WAITING;
  this->serial_->divert_to(this);  // the acks come here. The socket is never opened
  ESP_LOGI(TAG, "stall self-test armed: the HTTPS job will block for %u ms %s", (unsigned) this->stall_ms_,
           this->inline_ ? "ON THE LOOP THREAD (negative control)" : "on the worker thread");
  return true;
}

void StallSelfTest::before_tick(vcore::Core &core, vcore::ms_t now) {
  if (this->phase_ == Phase::WAITING && this->boot_done_) {
    // Start: open the stream, then submit the job that will be stuck.
    this->phase_ = Phase::RUNNING;
    (void) core.self_test().begin_stream(CHUNK);
    this->https_->test_sleep(this->stall_ms_, this->inline_);
    this->stream_start_us_ = wall_us();
    this->last_tick_ = now;
    this->submitted_at_ = now;
    const vcore::Result<vcore::JobId> job = core.self_test().start_job(this->job_port_, this->stall_ms_ + 5000);
    if (!job.ok())
      ESP_LOGE(TAG, "the job was not accepted: %s", vcore::status_name(job.status));
    // In the inline mode the call above has just blocked this thread for the whole job.
  }
  if (this->phase_ != Phase::RUNNING)
    return;
  // The wire: bytes arrive by the wall clock whether or not this loop is running.
  this->now_us_ = wall_us();
  const uint64_t arrived = this->stream_us_(this->now_us_) * (BAUD / 10) / 1000000ull;
  uint64_t waiting = arrived - this->generated_ + 0;
  this->generated_ = arrived;
  // The ring: it holds 2048 bytes. What arrived beyond that since the last pass is lost.
  const uint64_t in_ring_before = this->generated_ - waiting - this->taken_ - this->dropped_;
  uint64_t fits = RING - in_ring_before;
  if (waiting > fits) {
    this->dropped_ += waiting - fits;
    waiting = fits;
  }
  // The read: this pass takes everything the ring holds.
  uint64_t to_take = in_ring_before + waiting;
  uint8_t chunk[SERIAL_CHUNK];
  while (to_take > 0) {
    const size_t count = to_take < sizeof(chunk) ? static_cast<size_t>(to_take) : sizeof(chunk);
    for (size_t i = 0; i < count; i++)
      chunk[i] = static_cast<uint8_t>(this->taken_ + i);
    core.on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(chunk, count), now);
    this->taken_ += count;
    to_take -= count;
  }
}

void StallSelfTest::on_tx(vcore::ByteView bytes) {
  if (bytes.size != 2 || bytes[0] != vcore::SelfTest::kAck)
    return;
  if (bytes[1] != static_cast<uint8_t>(this->acks_))
    this->acks_out_of_order_++;
  // When the last byte of this chunk reached the wire, had nothing been dropped before it.
  const uint64_t last_byte = (static_cast<uint64_t>(this->acks_) + 1) * CHUNK + this->dropped_;
  const uint64_t on_wire_us = last_byte * 1000000ull / (BAUD / 10);
  const uint64_t now = this->stream_us_(this->now_us_);
  const uint32_t waited_ms = now > on_wire_us ? static_cast<uint32_t>((now - on_wire_us) / 1000) : 0;
  if (waited_ms > this->max_ack_ms_)
    this->max_ack_ms_ = waited_ms;
  if (waited_ms > ACK_DEADLINE_MS)
    this->late_acks_++;
  this->acks_++;
}

void StallSelfTest::after_tick(vcore::Core &core, vcore::ms_t now, uint32_t pass_us) {
  if (this->phase_ != Phase::RUNNING)
    return;
  this->ticks_++;
  const uint32_t gap = static_cast<uint32_t>(now - this->last_tick_);
  if (gap > this->max_gap_ms_)
    this->max_gap_ms_ = gap;
  this->last_tick_ = now;
  if (pass_us > this->max_pass_us_)
    this->max_pass_us_ = pass_us;
  if (this->job_seen_done_at_ == 0 && core.self_test().job().finished > 0)
    this->job_seen_done_at_ = now;
  // The measured window is from the job's submission to its completion, and a little more
  // so that the last chunks are acknowledged.
  if (this->job_seen_done_at_ != 0 && now >= this->job_seen_done_at_ + 300) {
    this->phase_ = Phase::DONE;
    this->report_(core);
  }
}

void StallSelfTest::report_(vcore::Core &core) {
  const vcore::SelfTest::StreamStats stream = core.self_test().stream();
  const vcore::SelfTest::JobStats job = core.self_test().job();
  const vcore::Core::Stats stats = core.stats();
  core.self_test().end_stream();
  const uint32_t max_pass_ms = this->max_pass_us_ / 1000;
  const bool pass = this->max_gap_ms_ < this->max_gap_limit_ms_ && this->dropped_ == 0 && stream.bytes == this->taken_ &&
                    this->acks_ == stream.chunks && this->late_acks_ == 0 && this->acks_out_of_order_ == 0 &&
                    job.finished == 1 && job.last == vcore::Status::kOk && !job.lent && stats.over_budget == 0 &&
                    stats.reentered == 0 && max_pass_ms < MAX_PASS_MS;
  ESP_LOGI(TAG,
           "stall self-test RESULT: %s mode=%s job_ms=%u max_tick_gap_ms=%u ticks=%u bytes=%" PRIu64 " dropped=%" PRIu64
           " acks=%u/%u late_acks=%u max_ack_ms=%u job=%s job_reported_after_ms=%u max_pass_ms=%u over_budget=%u "
           "reentered=%u",
           pass ? "PASS" : "FAIL", this->inline_ ? "inline" : "worker", (unsigned) this->stall_ms_,
           (unsigned) this->max_gap_ms_, (unsigned) this->ticks_, this->taken_, this->dropped_, (unsigned) this->acks_,
           (unsigned) stream.chunks, (unsigned) this->late_acks_, (unsigned) this->max_ack_ms_,
           vcore::status_name(job.last), (unsigned) (this->job_seen_done_at_ - this->submitted_at_),
           (unsigned) max_pass_ms, (unsigned) stats.over_budget, (unsigned) stats.reentered);
}

// ---------------------------------------------------------------------------- link self-test

bool LinkSelfTest::configure() {
  const char *mode = std::getenv("VCORE_SELFTEST");
  if (mode == nullptr || std::strcmp(mode, "link") != 0)
    return false;
  this->phase_ = Phase::WAITING;
  ESP_LOGI(TAG, "link self-test armed: waiting for the panel link");
  return true;
}

void LinkSelfTest::op_done_(void *self, vcore::Ticket, vcore::Status status) {
  auto *test = static_cast<LinkSelfTest *>(self);
  test->op_done_seen_ = true;
  test->op_status_ = status;
}

void LinkSelfTest::after_tick(vcore::Core &core, TcpSerial &serial, uint16_t job_port, vcore::ms_t now) {
  if (this->phase_ == Phase::WAITING && this->boot_done_ && serial.connected()) {
    this->phase_ = Phase::RUNNING;
    this->deadline_ = now + 10000;
    const vcore::Status baud = core.ports().serial.set_baud(38400);
    const vcore::Started op = core.self_test().start(vcore::Completion{&LinkSelfTest::op_done_, this}, true);
    const vcore::Result<vcore::JobId> job = core.self_test().start_job(job_port, 5000);
    ESP_LOGI(TAG, "link self-test started: baud change %s, operation %s, job %s", vcore::status_name(baud),
             vcore::status_name(op.status), vcore::status_name(job.status));
    return;
  }
  if (this->phase_ != Phase::RUNNING)
    return;
  const vcore::SelfTest::JobStats job = core.self_test().job();
  const bool finished = this->op_done_seen_ && job.finished == 1;
  if (!finished && now < this->deadline_)
    return;
  this->phase_ = Phase::DONE;
  const TcpSerial::Stats &link = serial.stats();
  const bool pass = finished && this->op_status_ == vcore::Status::kOk && job.last == vcore::Status::kOk &&
                    job.reply_bytes > 0 && !job.lent && link.protocol_errors == 0 && link.rx_bytes == 1 &&
                    link.tx_bytes == 2 && core.stats().reentered == 0;
  ESP_LOGI(TAG,
           "link self-test RESULT: %s operation=%s job=%s reply_bytes=%u serial_rx=%u serial_tx=%u connects=%u "
           "protocol_errors=%u",
           pass ? "PASS" : "FAIL", finished ? vcore::status_name(this->op_status_) : "unfinished",
           vcore::status_name(job.last), (unsigned) job.reply_bytes, (unsigned) link.rx_bytes, (unsigned) link.tx_bytes,
           (unsigned) link.connects, (unsigned) link.protocol_errors);
}

// ---------------------------------------------------------------------------- panel self-test

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

// Decode `len` hex characters. Returns the byte count, or -1 when it is not lower-case hex in pairs.
static int unhex(const char *text, size_t len, uint8_t *out, size_t cap) {
  if (len % 2 != 0 || len / 2 > cap)
    return -1;
  for (size_t i = 0; i < len / 2; i++) {
    const int high = hex_nibble(text[2 * i]);
    const int low = hex_nibble(text[2 * i + 1]);
    if (high < 0 || low < 0)
      return -1;
    out[i] = static_cast<uint8_t>(high * 16 + low);
  }
  return static_cast<int>(len / 2);
}

bool PanelSelfTest::configure(TcpSerial *serial) {
  this->serial_ = serial;
  const char *mode = std::getenv("VCORE_SELFTEST");
  if (mode == nullptr || std::strcmp(mode, "panel") != 0)
    return false;
  this->script_ = std::getenv("VCORE_PANEL_SCRIPT");
  this->gates_ = std::getenv("VCORE_PANEL_GATES");
  if (this->script_ == nullptr || this->script_[0] == '\0') {
    ESP_LOGE(TAG, "panel self-test RESULT: FAIL no script in VCORE_PANEL_SCRIPT");
    return false;
  }
  this->at_ = this->script_;
  this->phase_ = Phase::WAITING;
  serial->tap_rx(this);
  ESP_LOGI(TAG, "panel self-test armed: waiting for the panel link on port %u", (unsigned) serial->port());
  return true;
}

void PanelSelfTest::on_rx(vcore::ByteView bytes) {
  for (size_t i = 0; i < bytes.size; i++) {
    if (this->window_len_ < sizeof(this->window_))
      this->window_[this->window_len_++] = bytes[i];
    else
      this->window_lost_++;
  }
}

bool PanelSelfTest::parse_step_(char *verb, size_t verb_cap, const char **arg, size_t *arg_len) const {
  const char *p = this->at_;
  size_t used = 0;
  while (*p != '\0' && *p != ':' && *p != ';' && used + 1 < verb_cap)
    verb[used++] = *p++;
  verb[used] = '\0';
  if (*p != ':')
    return false;
  p++;
  *arg = p;
  while (*p != '\0' && *p != ';')
    p++;
  *arg_len = static_cast<size_t>(p - *arg);
  return used > 0;
}

void PanelSelfTest::next_step_(vcore::ms_t now) {
  while (*this->at_ != '\0' && *this->at_ != ';')
    this->at_++;
  while (*this->at_ == ';' || *this->at_ == ' ' || *this->at_ == '\n')
    this->at_++;
  this->steps_done_++;
  this->step_started_ = false;
  this->step_deadline_ = now;
}

void PanelSelfTest::finish_(bool pass, const char *why) {
  this->phase_ = Phase::DONE;
  const TcpSerial::Stats &link = this->serial_->stats();
  char step[48] = "";
  if (!pass) {
    size_t used = 0;
    for (const char *p = this->at_; *p != '\0' && *p != ';' && used + 1 < sizeof(step); p++)
      step[used++] = *p;
    step[used] = '\0';
  }
  ESP_LOGI(TAG,
           "panel self-test RESULT: %s steps=%u exchanges=%u serial_tx=%u serial_rx=%u baud_records=%u baud=%u "
           "baud_refused_busy=%u of %u asked connects=%u disconnects=%u protocol_errors=%u notes=%u unmatched=%u%s%s%s%s",
           pass ? "PASS" : "FAIL", (unsigned) this->steps_done_, (unsigned) this->exchanges_, (unsigned) link.tx_bytes,
           (unsigned) link.rx_bytes, (unsigned) link.baud_records, (unsigned) this->serial_->baud(),
           (unsigned) link.baud_refused, (unsigned) this->busy_refusals_, (unsigned) link.connects, (unsigned) link.disconnects, (unsigned) link.protocol_errors, (unsigned) link.notes,
           (unsigned) this->window_len_, pass ? "" : " why=", pass ? "" : why, pass ? "" : " at step ", step);
}

bool PanelSelfTest::run_step_(vcore::Core &core, vcore::ms_t now) {
  char verb[12];
  const char *arg = nullptr;
  size_t arg_len = 0;
  if (!this->parse_step_(verb, sizeof(verb), &arg, &arg_len)) {
    this->finish_(false, "a step is not verb:argument");
    return false;
  }
  char number_text[16] = "";
  if (arg_len < sizeof(number_text))
    std::memcpy(number_text, arg, arg_len);
  const uint32_t number = static_cast<uint32_t>(std::strtoul(number_text, nullptr, 10));
  const bool first = !this->step_started_;
  this->step_started_ = true;

  if (std::strcmp(verb, "tx") == 0) {
    uint8_t bytes[300];
    const int count = unhex(arg, arg_len, bytes, sizeof(bytes));
    if (count <= 0) {
      this->finish_(false, "tx needs lower-case hex");
      return false;
    }
#if !VCORE_OBSERVER
    const vcore::Status sent = core.ports().serial.transmit(vcore::ByteView(bytes, static_cast<size_t>(count)));
#else
    const vcore::Status sent = vcore::Status::kRefused;
    (void) core;
#endif
    if (sent != vcore::Status::kOk) {
      this->finish_(false, vcore::status_name(sent));
      return false;
    }
    return true;
  }
  if (std::strcmp(verb, "rx") == 0) {
    uint8_t wanted[300];
    const int count = unhex(arg, arg_len, wanted, sizeof(wanted));
    if (count <= 0) {
      this->finish_(false, "rx needs lower-case hex");
      return false;
    }
    if (first)
      this->step_deadline_ = now + STEP_TIMEOUT_MS;
    const size_t want = static_cast<size_t>(count);
    for (size_t start = 0; start + want <= this->window_len_; start++) {
      if (std::memcmp(this->window_ + start, wanted, want) != 0)
        continue;
      // Found. What came before it and the match itself are done with.
      const size_t used = start + want;
      std::memmove(this->window_, this->window_ + used, this->window_len_ - used);
      this->window_len_ -= used;
      this->exchanges_++;
      return true;
    }
    if (now >= this->step_deadline_) {
      this->finish_(false, "the bytes did not arrive");
      return false;
    }
    return false;
  }
  if (std::strcmp(verb, "busybaud") == 0) {
    // Straight after a tx step: the frame is still on the wire, so the rate must not
    // change. The rule of vc_ports.h, asked of the real host adapter.
    const uint32_t before = this->serial_->baud();
    const bool idle = core.ports().serial.tx_idle();
    const vcore::Status status = core.ports().serial.set_baud(number);
    if (idle || status != vcore::Status::kBusy || this->serial_->baud() != before) {
      this->finish_(false, idle ? "transmit read as drained straight after a frame"
                                : "set_baud was not refused while a frame was on the wire");
      return false;
    }
    this->busy_refusals_++;
    return true;
  }
  if (std::strcmp(verb, "baud") == 0) {
    // Wait for the line to drain, as a caller of the port has to, then change.
    if (first)
      this->step_deadline_ = now + STEP_TIMEOUT_MS;
    if (!core.ports().serial.tx_idle()) {
      if (now >= this->step_deadline_) {
        this->finish_(false, "transmit never drained");
        return false;
      }
      return false;
    }
  }
  if (std::strcmp(verb, "baud") == 0 || std::strcmp(verb, "badbaud") == 0) {
    const vcore::Status status = core.ports().serial.set_baud(number);
    const bool refused = std::strcmp(verb, "badbaud") == 0;
    if (refused ? (status != vcore::Status::kBadArgument || !this->serial_->connected()) : status != vcore::Status::kOk) {
      this->finish_(false, refused ? "a rate no panel has was not refused" : vcore::status_name(status));
      return false;
    }
    return true;
  }
  if (std::strcmp(verb, "quiet") == 0) {
    if (first) {
      this->window_len_ = 0;
      this->step_deadline_ = now + number;
    }
    if (this->window_len_ != 0) {
      this->finish_(false, "bytes arrived where there must be none");
      return false;
    }
    return now >= this->step_deadline_;
  }
  if (std::strcmp(verb, "wait") == 0) {
    if (first)
      this->step_deadline_ = now + number;
    return now >= this->step_deadline_;
  }
  if (std::strcmp(verb, "gate") == 0) {
    char name[32] = "";
    if (arg_len == 0 || arg_len >= sizeof(name) || this->gates_ == nullptr) {
      this->finish_(false, "gate needs a short name and VCORE_PANEL_GATES");
      return false;
    }
    std::memcpy(name, arg, arg_len);
    if (first) {
      this->step_deadline_ = now + GATE_TIMEOUT_MS;
      ESP_LOGI(TAG, "panel self-test GATE %s", name);
    }
    char path[256];
    std::snprintf(path, sizeof(path), "%s/%s", this->gates_, name);
    if (::access(path, F_OK) == 0)
      return true;
    if (now >= this->step_deadline_) {
      this->finish_(false, "the gate was not opened");
      return false;
    }
    return false;
  }
  this->finish_(false, "an unknown step");
  return false;
}

void PanelSelfTest::after_tick(vcore::Core &core, vcore::ms_t now) {
  if (this->phase_ == Phase::WAITING && this->boot_done_ && this->serial_->connected()) {
    this->phase_ = Phase::RUNNING;
    this->window_len_ = 0;
    ESP_LOGI(TAG, "panel self-test started");
  }
  if (this->phase_ != Phase::RUNNING)
    return;
  if (!this->serial_->connected()) {
    this->finish_(false, "the link went down");
    return;
  }
  // As many steps as are ready in this pass. A step that waits ends the pass.
  for (int budget = 0; budget < 8 && this->phase_ == Phase::RUNNING; budget++) {
    if (*this->at_ == '\0') {
      this->finish_(this->window_lost_ == 0 && core.stats().reentered == 0, "bytes were lost in the test's own window");
      return;
    }
    if (!this->run_step_(core, now))
      return;
    this->next_step_(now);
  }
}

// ---------------------------------------------------------------------------- the gate against the mocks

bool GateSelfTest::configure(TcpSerial *serial, HttpsWorker *https) {
  this->serial_ = serial;
  this->https_ = https;
  const char *mode = std::getenv("VCORE_SELFTEST");
  if (mode == nullptr || (std::strcmp(mode, "gate") != 0 && std::strcmp(mode, "gate-inline") != 0))
    return false;
  this->inline_ = std::strcmp(mode, "gate-inline") == 0;
  const char *request = std::getenv("VCORE_GATE_REQUEST");
  const char *bytes = std::getenv("VCORE_GATE_BYTES");
  this->acks_ = std::getenv("VCORE_GATE_ACKS");
  const int request_len = request != nullptr ? unhex(request, std::strlen(request), this->request_, sizeof(this->request_)) : -1;
  if (request_len <= 0 || bytes == nullptr || this->acks_ == nullptr) {
    ESP_LOGE(TAG, "gate self-test RESULT: FAIL why=it needs VCORE_GATE_REQUEST (hex), VCORE_GATE_BYTES and VCORE_GATE_ACKS");
    return false;
  }
  this->request_len_ = static_cast<size_t>(request_len);
  this->total_ = static_cast<uint32_t>(std::strtoul(bytes, nullptr, 10));
  if (const char *ms = std::getenv("VCORE_GATE_JOB_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value >= 100 && value <= 60000)
      this->job_ms_ = static_cast<uint32_t>(value);
  }
  if (const char *ms = std::getenv("VCORE_GATE_ACK_GAP_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value <= 2000)
      this->ack_gap_ms_ = static_cast<uint32_t>(value);
  }
  const char *expect = std::getenv("VCORE_GATE_EXPECT");
  this->expect_timeout_ = expect != nullptr && std::strcmp(expect, "timeout") == 0;
  // ---- Phase 7: the loop thread in the real-time class, and the planted stall (va_realtime.h)
  if (const char *ms = std::getenv("VCORE_GATE_STALL_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value >= 1 && value <= 2000)
      this->stall_ms_ = static_cast<uint32_t>(value);
    const char *how = std::getenv("VCORE_GATE_STALL_HOW");
    this->stall_sleeps_ = how != nullptr && std::strcmp(how, "sleep") == 0;
  }
  // This runs on the loop thread (setup). 16 ms is ESPHome's loop interval.
  // VCORE_GATE_REALTIME=0 leaves it time-shared: the A/B that shows what the class is for.
  // The runner fails a gate run whose loop thread was not real-time (tests/e2e/runner.py).
  const char *qos = std::getenv("VCORE_GATE_QOS");
  this->late_waking_ = qos != nullptr && std::strcmp(qos, "utility") == 0 && make_this_thread_late_waking();
  const char *rt = std::getenv("VCORE_GATE_REALTIME");
  this->loop_rt_ = (rt == nullptr || std::strcmp(rt, "0") != 0) && make_this_thread_realtime(LOOP_PERIOD_MS, LOOP_WORK_MS);
  ESP_LOGI(TAG, "gate self-test: the loop thread is %s%s", this->loop_rt_ ? "in the real-time class" : "NOT in the real-time class",
           this->late_waking_ ? ", the program's threads wake late on purpose (VCORE_GATE_QOS=utility)" : "");
  // ---- end Phase 7
  this->phase_ = Phase::WAITING;
  serial->tap_rx(this);
  ESP_LOGI(TAG, "gate self-test armed: %u bytes expected, the HTTPS job has %u ms and runs %s", (unsigned) this->total_,
           (unsigned) this->job_ms_, this->inline_ ? "ON THE LOOP THREAD (negative control)" : "on the worker thread");
  return true;
}

// A thread that only sleeps, 5 ms at a time, and notes the longest it was ever kept waiting
// beyond that. It is the measure of the machine, not of the firmware.
void GateSelfTest::probe_() {
  if (this->late_waking_)
    (void) make_this_thread_late_waking();  // the witness suffers what the loop would
  while (this->probe_on_.load()) {
    const uint64_t before = wall_us();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const uint64_t took = wall_us() - before;
    const uint32_t late_ms = took > 5000 ? static_cast<uint32_t>((took - 5000) / 1000) : 0;
    if (late_ms > this->probe_worst_ms_.load())
      this->probe_worst_ms_.store(late_ms);
  }
}

// Send every acknowledgement whose byte count has been reached. False when the list is
// malformed. An acknowledgement the port has no room for is tried again in the next pass.
bool GateSelfTest::send_due_acks_(vcore::Core &core, vcore::ms_t now) {
  while (this->acks_ != nullptr && *this->acks_ != '\0') {
    if (this->last_ack_at_ != 0 && now < this->last_ack_at_ + this->ack_gap_ms_)
      return true;  // the line must be quiet for a while after the frame before
    char *end = nullptr;
    const unsigned long at = std::strtoul(this->acks_, &end, 10);
    if (end == this->acks_ || *end != ':')
      return false;
    if (core.self_test().stream().bytes < at)
      return true;  // not yet
    const char *hex = end + 1;
    size_t hex_len = 0;
    while (hex[hex_len] != '\0' && hex[hex_len] != ';')
      hex_len++;
    uint8_t frame[64];
    const int count = unhex(hex, hex_len, frame, sizeof(frame));
    if (count <= 0)
      return false;
#if !VCORE_OBSERVER
    const vcore::Status sent = core.ports().serial.transmit(vcore::ByteView(frame, static_cast<size_t>(count)));
#else
    const vcore::Status sent = vcore::Status::kRefused;
#endif
    if (sent != vcore::Status::kOk) {
      this->ack_retries_++;
      return true;
    }
    this->acks_sent_++;
    this->last_ack_at_ = now;
    this->acks_ = hex[hex_len] == ';' ? hex + hex_len + 1 : hex + hex_len;
  }
  return true;
}

void GateSelfTest::after_tick(vcore::Core &core, vcore::ms_t now, uint32_t pass_us) {
  if (this->phase_ == Phase::WAITING && this->boot_done_ && this->serial_->connected()) {
    // The line is up. Go to the rate the panel streams at, and count without answering:
    // the consumer's own ack tokens would be noise to a real panel.
    const vcore::Status baud = core.ports().serial.set_baud(BAUD);
    (void) core.self_test().begin_stream(128, false);
    this->tapped_ = 0;
    this->tapped_crc_ = 0xFFFFFFFFu;
    this->phase_ = Phase::READY;
    this->ready_at_ = now;
    ESP_LOGI(TAG, "gate self-test READY (baud change %s)", vcore::status_name(baud));
    return;
  }
  if (this->phase_ == Phase::READY) {
    if (core.self_test().stream().bytes == 0) {
      if (now - this->ready_at_ > DEADLINE_MS)
        this->report_(core, "no byte of the stream ever arrived");
      return;
    }
    // The stream has begun: now the job, so that it is outstanding while the stream flows.
    this->phase_ = Phase::RUNNING;
    this->first_byte_at_ = now;
    this->last_tick_ = now;
    this->probe_on_.store(true);
    this->probe_thread_ = std::thread([this]() { this->probe_(); });
    this->https_->test_sleep(0, this->inline_);
    const vcore::Result<vcore::JobId> job =
        core.self_test().start_job(vcore::ByteView(this->request_, this->request_len_), this->job_port_, this->job_ms_);
    // In the inline mode the call above has just held this thread for the whole job.
    ESP_LOGI(TAG, "gate self-test: the stream began, HTTPS job %s", vcore::status_name(job.status));
    if (!job.ok()) {
      this->report_(core, "the HTTPS job was not accepted");
      return;
    }
  }
  if (this->phase_ != Phase::RUNNING && this->phase_ != Phase::SETTLING)
    return;
  this->ticks_++;
  const uint32_t gap = static_cast<uint32_t>(now - this->last_tick_);
  if (gap > this->max_gap_ms_)
    this->max_gap_ms_ = gap;
  this->plant_stall_(core);
  // What a UART would have made of this gap: the panel sends 3840 bytes a second whether
  // or not anybody reads, and the driver's ring holds 2048 of them.
  const uint64_t arrived = static_cast<uint64_t>(gap) * (BAUD / 10) / 1000;
  if (arrived > RING)
    this->ring_model_lost_ += arrived - RING;
  this->last_tick_ = now;
  if (pass_us > this->max_pass_us_)
    this->max_pass_us_ = pass_us;
  const vcore::SelfTest::JobStats &job = core.self_test().job();
  if (this->job_done_at_ == 0 && job.finished > 0)
    this->job_done_at_ = now;
  if (this->job_freed_at_ == 0 && !job.lent)
    this->job_freed_at_ = now;
  if (!this->send_due_acks_(core, now)) {
    this->acks_malformed_++;
    this->report_(core, "VCORE_GATE_ACKS is not count:hex;count:hex");
    return;
  }
  if (!this->serial_->connected()) {
    this->report_(core, "the panel link went down");
    return;
  }
  if (this->phase_ == Phase::RUNNING) {
    const bool all_in = core.self_test().stream().bytes >= this->total_ && (this->acks_ == nullptr || *this->acks_ == '\0');
    if (all_in && job.finished > 0 && !job.lent) {
      this->phase_ = Phase::SETTLING;  // a little longer, to see that nothing more arrives
      this->settle_until_ = now + 500;
    } else if (now - this->first_byte_at_ > DEADLINE_MS) {
      this->report_(core, "the run did not end in time");
    }
    return;
  }
  if (now >= this->settle_until_)
    this->report_(core, "");
}

// The negative control of the gap itself: once, half way through the stream, the loop
// thread stands still for VCORE_GATE_STALL_MS, after the pass was timed, so that only the
// gap between passes can show it. It spins (a firmware stuck in a loop) or, with
// VCORE_GATE_STALL_HOW=sleep, blocks (a firmware stuck in a call).
void GateSelfTest::plant_stall_(vcore::Core &core) {
  if (this->stall_ms_ == 0 || this->stall_done_ || core.self_test().stream().bytes < this->total_ / 2)
    return;
  this->stall_done_ = true;
  const uint64_t until = wall_us() + static_cast<uint64_t>(this->stall_ms_) * 1000;
  if (this->stall_sleeps_) {
    std::this_thread::sleep_for(std::chrono::milliseconds(this->stall_ms_));
  } else {
    volatile uint32_t spin = 0;
    while (wall_us() < until)
      spin = spin + 1;
  }
}

void GateSelfTest::report_(vcore::Core &core, const char *why) {
  this->phase_ = Phase::DONE;
  this->probe_on_.store(false);
  if (this->probe_thread_.joinable())
    this->probe_thread_.join();
  const vcore::SelfTest::StreamStats stream = core.self_test().stream();
  const vcore::SelfTest::JobStats job = core.self_test().job();
  const vcore::Core::Stats stats = core.stats();
  const TcpSerial::Stats &link = this->serial_->stats();
  core.self_test().end_stream();
  const uint32_t max_pass_ms = this->max_pass_us_ / 1000;
  const vcore::Status wanted = this->expect_timeout_ ? vcore::Status::kTimeout : vcore::Status::kOk;
  const bool acks_left = this->acks_ != nullptr && *this->acks_ != '\0';
  const bool pass = why[0] == '\0' && stream.bytes == this->total_ && this->tapped_ == this->total_ &&
                    link.rx_bytes == this->total_ && !acks_left && this->max_gap_ms_ < MAX_TICK_GAP_MS &&
                    this->ring_model_lost_ == 0 && job.finished == 1 && job.last == wanted && !job.lent &&
                    (this->expect_timeout_ || job.reply_bytes > 0) && stats.over_budget == 0 && stats.reentered == 0 &&
                    link.protocol_errors == 0 && link.disconnects == 0 && max_pass_ms < MAX_PASS_MS;
  ESP_LOGI(TAG,
           "gate self-test RESULT: %s mode=%s bytes=%u expected=%u adapter_rx=%u tapped=%u tapped_crc32=%08" PRIx32 " acks_sent=%u acks_left=%d "
           "max_tick_gap_ms=%u ticks=%u ring_model_lost=%" PRIu64 " job=%s job_limit_ms=%u job_reported_after_ms=%u "
           "job_freed_after_ms=%u reply_bytes=%u stream_ms=%u max_pass_ms=%u over_budget=%u reentered=%u protocol_errors=%u "
           "disconnects=%u probe_worst_late_ms=%u loop_rt=%d late_waking=%d planted_stall_ms=%u%s%s",
           pass ? "PASS" : "FAIL", this->inline_ ? "inline" : "worker", (unsigned) stream.bytes, (unsigned) this->total_,
           (unsigned) link.rx_bytes, (unsigned) this->tapped_, static_cast<uint32_t>(~this->tapped_crc_), (unsigned) this->acks_sent_, acks_left ? 1 : 0,
           (unsigned) this->max_gap_ms_, (unsigned) this->ticks_, this->ring_model_lost_, vcore::status_name(job.last),
           (unsigned) this->job_ms_, (unsigned) (this->job_done_at_ != 0 ? this->job_done_at_ - this->first_byte_at_ : 0),
           (unsigned) (this->job_freed_at_ != 0 ? this->job_freed_at_ - this->first_byte_at_ : 0), (unsigned) job.reply_bytes,
           (unsigned) (this->last_tick_ - this->first_byte_at_), (unsigned) max_pass_ms, (unsigned) stats.over_budget,
           (unsigned) stats.reentered, (unsigned) link.protocol_errors, (unsigned) link.disconnects,
           (unsigned) this->probe_worst_ms_.load(), this->loop_rt_ ? 1 : 0, this->late_waking_ ? 1 : 0, (unsigned) (this->stall_done_ ? this->stall_ms_ : 0), why[0] != '\0' ? " why=" : "", why);
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_SELF_TEST

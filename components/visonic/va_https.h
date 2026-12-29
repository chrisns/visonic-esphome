#pragma once
// vcore::HttpsJobs: one worker that runs one HTTPS exchange at a time, off the loop thread.
// Contract: docs/design/core-contracts.md, "Threading: the one worker".
//
// The threading shape is the final one. The transport is a stand-in until Phase 4:
//   host   a std::thread. A plain TCP exchange with 127.0.0.1 on the configured stub port:
//          send head and body, read until the peer closes. It can dial nothing else.
//          Every wait (connect, send, receive) is bounded by the request's I/O timeout.
//   esp32  a FreeRTOS task with a static 8 KB stack, below the loop task's priority.
//          An esp-tls exchange (dynamic mbedTLS buffers). Server verification follows
//          cloud.tls_verify on this connection only (set_ca_certificate). Compiled and
//          linked; never run on a device.
//
// The whole-job limit (HttpsRequest::job_timeout_ms) is kept here, by the worker: a job
// that reaches it ends with kTimeout and the worker takes the next one. On host that is
// exact to a poll() wake-up. On esp32 it is written and compiled and has never run.
//
// Who touches what:
//   job_      written by the loop thread while idle, read by the worker while it runs.
//   reply_[fill_], outcome_   written by the worker while it runs, read by the loop thread after.
//   fill_     written by the loop thread while idle, read by the worker while it runs.
//   The hand-over in each direction is one queue (esp32) or one mutex-guarded flag (host),
//   which is what orders those accesses. Nothing else is shared.
//   The request, and so its leases, is destroyed on the loop thread, in poll().
//
// WHO OWNS A REPLY. There are two reply buffers. The worker fills one. When the job is
// done, poll() gives that buffer to the completion and points the worker at the other one.
// So the reply a completion is given stays as it is until that completion returns, also
// when the completion starts the next job: the worker writes that job's reply elsewhere.
// A third job cannot start before the completion of the second has been delivered, which
// is a later poll(), so two buffers are enough. With one buffer the worker would be
// receiving into the bytes the completion still reads (review finding 2).

#include "esphome/components/visonic_core/vc_core.h"
#include "esphome/components/visonic_core/vc_ports.h"
#include "esphome/core/defines.h"

#ifdef USE_VISONIC_LTE
#include "va_lte.h"
#endif

#ifdef USE_HOST
#include <condition_variable>
#include <mutex>
#include <thread>
#endif
#ifdef USE_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#endif

namespace esphome::visonic {

class HttpsWorker final : public vcore::HttpsJobs {
 public:
  static constexpr size_t REPLY_BYTES = 2048;  // the live cloud overflowed 512 (20 Dec 2026, status 5 on every keep-alive)
  static constexpr uint32_t STACK_BYTES = 8192;

  // Start the worker. Loop thread, once.
  void setup();
  bool started() const { return this->started_; }
  bool busy() const { return this->state_ != State::IDLE; }

  vcore::Status submit(vcore::HttpsRequest &&request, vcore::JobId id) override;
  // Loop thread, once per loop pass: if the worker has finished, end the leases and
  // deliver the completion to the core.
  void poll(vcore::Core &core, vcore::ms_t now);

#ifdef USE_HOST
  void set_stub_port(uint16_t port) { this->stub_port_ = port; }
#endif
#ifdef USE_ESP32
  // fixc (review 2, M4): how the server's certificate is checked, on this worker's
  // connections only. `pem` is one root certificate (cloud.tls_verify: ca): the chain must
  // verify against it and name the host. Null (cloud.tls_verify: none): not checked. Loop
  // thread, before setup().
  void set_ca_certificate(const char *pem) { this->ca_pem_ = pem; }
#ifdef USE_VISONIC_LTE
  // Every job then runs on the network the LteLink names when the job is submitted.
  void set_lte(LteLink *lte) { this->lte_ = lte; }
#endif
#endif
#ifdef USE_VISONIC_SELF_TEST
  // Self-test hooks. Instead of the transport, the job sleeps for `ms`. With `inline_job`
  // it runs inside submit(), on the loop thread: the negative control of the stall test.
  void test_sleep(uint32_t ms, bool inline_job) {
    this->test_sleep_ms_ = ms;
    this->test_inline_ = inline_job;
  }
#endif

 private:
  enum class State : uint8_t { IDLE, RUNNING };

  // The worker's side.
  void work_();  // waits for a job, runs it, reports, for ever
  void run_job_();
  void transport_();
  void fail_(vcore::Status status) {
    this->outcome_status_ = status;
    this->reply_len_ = 0;
  }
  bool take_done_();

  bool started_{false};
  State state_{State::IDLE};  // loop thread only

  vcore::HttpsRequest job_;
  vcore::JobId job_id_{0};
  vcore::Status outcome_status_{vcore::Status::kFailed};
  size_t reply_len_{0};
  uint8_t fill_{0};  // which of the two buffers the worker writes
  uint8_t reply_[2][REPLY_BYTES];

#ifdef USE_HOST
  uint16_t stub_port_{0};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool have_job_{false};  // guarded by mutex_
  bool have_done_{false};  // guarded by mutex_
#endif
#ifdef USE_ESP32
  static void task_entry_(void *self);
  const char *ca_pem_{nullptr};
#ifdef USE_VISONIC_LTE
  LteLink *lte_{nullptr};  // loop thread only
  Route route_;            // as job_: written while idle, read by the worker while it runs
#endif
  QueueHandle_t start_queue_{nullptr};
  QueueHandle_t done_queue_{nullptr};
#endif
#ifdef USE_VISONIC_SELF_TEST
  uint32_t test_sleep_ms_{0};
  bool test_inline_{false};
  bool inline_done_{false};
#endif
};

}  // namespace esphome::visonic

#pragma once
// HttpsSlot: the core's end of the HTTPS worker. One job in hand at a time, named by an
// id. A completion is taken only if it carries the id in hand; any other is dropped.
// So a job that was cancelled, that timed out, or that belongs to a slot since reset can
// finish as late as it likes and do no harm.
// Contract: docs/design/core-contracts.md, "Threading: the one worker".
//
// This is a state machine, not a coroutine: it lives as long as the firmware. The policy
// above it (keep-alive ahead of film files, the gap between keep-alives) comes in Phase 4.

#include <cstdint>

#include "vc_ports.h"
#include "vc_result.h"
#include "vc_timers.h"

namespace vcore {

// Called once for a job that start() accepted, unless the job is cancelled first:
// with the worker's status and reply, or with kTimeout and no reply.
//
// WHO OWNS `reply`: the callback, for as long as it runs, and nobody after. The bytes do
// not change until the callback returns. That holds when the callback starts the next job
// as well, which it may: the worker's reply to that job goes into another buffer (the
// adapter keeps two, va_https.h). So "start the next job, then act on this reply" is safe.
// After the callback returns the bytes are the worker's again: copy what must be kept.
struct HttpsDone {
  void (*fn)(void *ctx, Status status, ByteView reply) = nullptr;
  void *ctx = nullptr;
};

class HttpsSlot {
 public:
  struct Stats {
    uint32_t submitted = 0;
    uint32_t completed = 0;  // the worker's answer reached the client
    uint32_t timed_out = 0;
    uint32_t cancelled = 0;
    uint32_t dropped = 0;  // completions that carried an id nobody was waiting for
  };

  HttpsSlot(Timers &timers, HttpsJobs &jobs) : timers_(timers), jobs_(jobs) {}
  HttpsSlot(const HttpsSlot &) = delete;
  HttpsSlot &operator=(const HttpsSlot &) = delete;

  // Hand a request to the worker. kOk with the job's id: the request has been moved from
  // and `done` will be called later, never inside this call. kBusy: a job is already in
  // hand here, or the worker still holds an earlier one. On any failure the request is
  // untouched. `timeout_ms` is when the slot stops waiting, and 0 means no deadline of our
  // own. The request's job_timeout_ms is when the worker stops working: at that limit the
  // worker itself completes the job with kTimeout and is free again. A request whose
  // job_timeout_ms is 0, or above HttpsRequest::kMaxJobTimeoutMs, is refused with
  // kBadArgument. A reply that did not fit the worker's buffer arrives with kOverflow and
  // its first bytes: it is never passed off as a whole reply.
  Result<JobId> start(HttpsRequest &&request, uint32_t timeout_ms, HttpsDone done);

  // Give up the job in hand, if any. `done` will not be called for it. Synchronous.
  void cancel();
  // Forget everything, as after a restart of the role above. Same effect as cancel().
  void reset() { cancel(); }

  bool waiting() const { return current_ != 0; }
  JobId current() const { return current_; }
  const Stats &stats() const { return stats_; }

  // From Core::on_https_done.
  void on_done(JobId id, const HttpsResult &result);

 private:
  static void timed_out(void *self);
  HttpsDone take();

  Timers &timers_;
  HttpsJobs &jobs_;
  Timer deadline_;
  HttpsDone done_;
  JobId current_ = 0;
  JobId last_id_ = 0;
  Stats stats_;
};

}  // namespace vcore

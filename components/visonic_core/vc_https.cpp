#include "vc_https.h"

#include <utility>

namespace vcore {

Result<JobId> HttpsSlot::start(HttpsRequest &&request, uint32_t timeout_ms, HttpsDone done) {
  if (current_ != 0)
    return Status::kBusy;
  if (!request.head.active() || request.port == 0 || request.job_timeout_ms == 0)
    return Status::kBadArgument;  // a job with no limit of its own is not a job this slot starts
  if (request.job_timeout_ms > HttpsRequest::kMaxJobTimeoutMs)
    return Status::kBadArgument;  // nor one whose limit is so long that the worker would read it as none
  JobId id = last_id_ + 1;
  if (id == 0)
    id = 1;  // 0 means "none"; after four thousand million jobs the count starts again
  const Status accepted = jobs_.submit(std::move(request), id);
  if (accepted != Status::kOk)
    return accepted;
  last_id_ = id;
  current_ = id;
  done_ = done;
  stats_.submitted++;
  if (timeout_ms > 0)
    timers_.arm_in(deadline_, timeout_ms, &HttpsSlot::timed_out, this);
  return id;
}

// Leave the waiting state and hand back the callback, so that the state is already clean
// when the callback runs and may start the next job.
HttpsDone HttpsSlot::take() {
  const HttpsDone done = done_;
  done_ = HttpsDone{};
  current_ = 0;
  timers_.disarm(deadline_);
  return done;
}

void HttpsSlot::cancel() {
  if (current_ == 0)
    return;
  (void) take();
  stats_.cancelled++;
}

void HttpsSlot::on_done(JobId id, const HttpsResult &result) {
  if (id == 0 || id != current_) {
    stats_.dropped++;
    return;
  }
  const HttpsDone done = take();
  stats_.completed++;
  if (done.fn != nullptr)
    done.fn(done.ctx, result.status, result.reply);
}

void HttpsSlot::timed_out(void *self) {
  auto *slot = static_cast<HttpsSlot *>(self);
  const HttpsDone done = slot->take();
  slot->stats_.timed_out++;
  if (done.fn != nullptr)
    done.fn(done.ctx, Status::kTimeout, ByteView());
}

}  // namespace vcore

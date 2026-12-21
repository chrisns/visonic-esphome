#include "vh_jobs.h"

#include <cstring>

namespace esphome::visonic {

const char *job_op_text(JobOp op) {
  switch (op) {
    case JobOp::kGetSetting:
      return "get_setting";
    case JobOp::kSetSetting:
      return "set_setting";
    case JobOp::kRefresh:
      return "refresh";
    case JobOp::kEnrol:
      return "enrol";
    case JobOp::kRemove:
      return "remove";
  }
  return "get_setting";
}

const char *job_action_text(JobOp op) {
  switch (op) {
    case JobOp::kGetSetting:
      return "get_setting";
    case JobOp::kSetSetting:
      return "set_setting";
    case JobOp::kRefresh:
      return "refresh_start";
    case JobOp::kEnrol:
      return "enrol_start";
    case JobOp::kRemove:
      return "remove_start";
  }
  return "get_setting";
}

bool job_writes(JobOp op) { return op == JobOp::kSetSetting || op == JobOp::kEnrol || op == JobOp::kRemove; }

bool same_request(const JobRequest &a, const JobRequest &b) {
  return a.op == b.op && a.number == b.number && std::strcmp(a.key, b.key) == 0 &&
         std::strcmp(a.value, b.value) == 0 && std::strcmp(a.enrol_id, b.enrol_id) == 0 &&
         std::strcmp(a.zone_type, b.zone_type) == 0 && std::strcmp(a.location, b.location) == 0 &&
         std::strcmp(a.chime, b.chime) == 0 && std::strcmp(a.partitions, b.partitions) == 0;
}

const char *job_state_text(JobState state) {
  switch (state) {
    case JobState::kFree:
      return "free";
    case JobState::kQueued:
      return "queued";
    case JobState::kRunning:
      return "running";
    case JobState::kDone:
      return "done";
    case JobState::kError:
      return "error";
  }
  return "error";
}

// A read has the short deadline. A change has the long one since the integration: a raw
// write is three sessions with the 10 s gap twice, more with retries (mgr-33 allowed 300 s).
static vcore::ms_t deadline_of(JobOp op) {
  return op == JobOp::kGetSetting ? JobTable::kOpDeadlineMs : JobTable::kLongDeadlineMs;
}

void JobTable::configure(ConfigEngine *engine, vcore::Store *store, JobListener *listener, uint32_t first_id) {
  engine_ = engine;
  store_ = store;
  listener_ = listener;
  // 0 names no job, and ids stay clear of the top so that int32 arguments can carry them.
  next_id_ = (first_id % 0x3FFFFFFFu) + 1;
}

JobTable::Entry *JobTable::entry_(uint32_t id) {
  for (Entry &entry : entries_) {
    if (entry.state != JobState::kFree && entry.id == id && id != 0)
      return &entry;
  }
  return nullptr;
}

const JobTable::Entry *JobTable::entry_(uint32_t id) const {
  for (const Entry &entry : entries_) {
    if (entry.state != JobState::kFree && entry.id == id && id != 0)
      return &entry;
  }
  return nullptr;
}

JobTable::Entry *JobTable::free_entry_(vcore::ms_t now) {
  for (Entry &entry : entries_) {
    if (entry.state == JobState::kFree)
      return &entry;
  }
  // A finished entry may give way once it is old enough and 4 newer jobs, this one
  // included, have come after it. The oldest goes first. fixh (F6): an error with no result
  // gives way at once: its caller was told the error when it ended (inline answer, event).
  Entry *oldest = nullptr;
  for (Entry &entry : entries_) {
    const bool finished = entry.state == JobState::kDone || entry.state == JobState::kError;
    const bool bare_error = entry.state == JobState::kError && entry.result[0] == '\0';
    if (!finished || (!bare_error && (now - entry.done_ms < kKeepMs || (seq_ + 1) - entry.seq < kCap)))
      continue;
    if (oldest == nullptr || entry.seq < oldest->seq)
      oldest = &entry;
  }
  return oldest;
}

JobTable::Started JobTable::submit(const JobRequest &request, vcore::ms_t now) {
  if (engine_ == nullptr)
    return Started{ErrorCode::kInternal, 0, JobState::kFree};
  for (Entry &entry : entries_) {
    if ((entry.state == JobState::kQueued || entry.state == JobState::kRunning) && same_request(entry.request, request))
      return Started{ErrorCode::kOk, entry.id, entry.state};
  }
  Entry *slot = free_entry_(now);
  if (slot == nullptr)
    return Started{ErrorCode::kQueueFull, 0, JobState::kFree};
  *slot = Entry{};
  slot->id = next_id_;
  next_id_ = next_id_ >= 0x3FFFFFFFu ? 1 : next_id_ + 1;
  slot->state = JobState::kQueued;
  slot->request = request;
  slot->queued_ms = now;
  slot->seq = ++seq_;
  tick(now);
  return Started{ErrorCode::kOk, slot->id, slot->state};
}

void JobTable::tick(vcore::ms_t now) {
  if (engine_ == nullptr)
    return;
  for (Entry &entry : entries_) {
    if (entry.state == JobState::kRunning && now - entry.started_ms >= deadline_of(entry.request.op)) {
      // fixh (F4): a job cut after it handed the panel a change keeps what it tried.
      if (!engine_->cut_result(entry.id, entry.result, kResultBytes))
        entry.result[0] = '\0';
      engine_->cancel(entry.id);
      end_(entry, ErrorCode::kTimeout, entry.result, now);
    }
  }
  if (running())
    return;
  Entry *next = nullptr;
  for (Entry &entry : entries_) {
    if (entry.state == JobState::kQueued && (next == nullptr || entry.seq < next->seq))
      next = &entry;
  }
  if (next == nullptr)
    return;
  next->state = JobState::kRunning;
  next->started_ms = now;
  if (!engine_->start(next->id, next->request, *this)) {
    // The engine cannot take it now: back in the queue. fixh (F0): nothing was written to
    // the store for it, so a job that waits many passes costs no flash.
    next->state = JobState::kQueued;
    return;
  }
  // The marker is written once the engine has the job and before its first frame: the
  // engine's first step runs from a timer, never inside start(). A job that ended inside
  // start() has nothing to mark.
  if (next->state == JobState::kRunning && job_writes(next->request.op))
    mark_(*next, true);
}

void JobTable::finish(uint32_t id, ErrorCode error, const char *result_json, vcore::ms_t now) {
  Entry *entry = entry_(id);
  if (entry == nullptr || entry->state != JobState::kRunning)
    return;
  end_(*entry, error, result_json, now);
  tick(now);
}

char *JobTable::result_room(uint32_t id) {
  Entry *entry = entry_(id);
  return entry != nullptr && entry->state == JobState::kRunning ? entry->result : nullptr;
}

void JobTable::end_(Entry &entry, ErrorCode error, const char *result, vcore::ms_t now) {
  entry.state = error == ErrorCode::kOk ? JobState::kDone : JobState::kError;
  entry.error = error;
  entry.done_ms = now;
  if (result != entry.result) {
    std::strncpy(entry.result, result != nullptr ? result : "", kResultBytes - 1);
    entry.result[kResultBytes - 1] = '\0';
  }
  if (job_writes(entry.request.op))
    mark_(entry, false);
  if (listener_ != nullptr)
    listener_->on_job_done(entry.id, entry.request.op, error);
}

JobMarkerRecord job_marker_of(const JobRequest &request) {
  JobMarkerRecord marker{0, 0, 0, 0};
  marker.op = static_cast<uint8_t>(static_cast<uint8_t>(request.op) + 1);
  marker.kind = request.op == JobOp::kRemove && request.key[0] != '\0'
                    ? static_cast<uint8_t>(request.key[0])
                    : static_cast<uint8_t>(request.op == JobOp::kSetSetting ? 'P' : 'Z');
  marker.number = static_cast<uint8_t>(request.number & 0xFF);
  marker.state = 1;
  return marker;
}

void JobTable::mark_(const Entry &entry, bool running) {
  if (store_ == nullptr)
    return;
  const JobMarkerRecord marker = running ? job_marker_of(entry.request) : JobMarkerRecord{0, 0, 0, 0};
  // A failed save is not fatal to the job: the marker is a help for the next boot.
  (void) vcore::save(*store_, marker);
}

JobTable::View JobTable::find(uint32_t id) const {
  const Entry *entry = entry_(id);
  if (entry == nullptr)
    return View{false, id, JobOp::kGetSetting, JobState::kFree, 0, ErrorCode::kUnknownJob, ""};
  uint8_t progress = 0;
  if (entry->state == JobState::kDone || entry->state == JobState::kError) {
    progress = 100;
  } else if (entry->state == JobState::kRunning && engine_ != nullptr) {
    progress = engine_->progress(entry->id);
  }
  return View{true, entry->id, entry->request.op, entry->state, progress, entry->error, entry->result};
}

bool JobTable::request_of(uint32_t id, JobRequest *out) const {
  const Entry *entry = entry_(id);
  if (entry == nullptr)
    return false;
  *out = entry->request;
  return true;
}

bool JobTable::running() const {
  for (const Entry &entry : entries_) {
    if (entry.state == JobState::kRunning)
      return true;
  }
  return false;
}

size_t JobTable::used() const {
  size_t count = 0;
  for (const Entry &entry : entries_)
    count += entry.state != JobState::kFree ? 1U : 0U;
  return count;
}

}  // namespace esphome::visonic

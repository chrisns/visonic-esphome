#include "vh_cfg_engine.h"

#include <cstdio>
#include <cstring>

#include "vh_json.h"

namespace esphome::visonic {

namespace {

const char *kind_text(vcore::MapKind kind) {
  switch (kind) {
    case vcore::MapKind::kZone:
      return "zone";
    case vcore::MapKind::kKeyfob:
      return "keyfob";
    case vcore::MapKind::kKeypad:
      return "keypad";
    case vcore::MapKind::kSiren:
      return "siren";
    case vcore::MapKind::kPendant:
      return "pendant";
    case vcore::MapKind::kNone:
    case vcore::MapKind::kUser:
    case vcore::MapKind::kPgm:
    case vcore::MapKind::kX10:
      return "panel";
  }
  return "panel";
}

const char *scope_text(vcore::CfgScope scope) {
  switch (scope) {
    case vcore::CfgScope::kCore:
      return "core";
    case vcore::CfgScope::kEntities:
      return "entities";
    case vcore::CfgScope::kZone:
      return "zone";
    case vcore::CfgScope::kPanel:
      return "panel";
  }
  return "core";
}

// The text of an option, or null (a value with no option, or a build with no text).
const char *option_label(const vcore::MapSetting &s, uint64_t value) {
#if VISONIC_MAP_HAS_TEXT
  const unsigned options = vcore::map_option_count(s);
  for (unsigned i = 0; i < options; i++) {
    if (vcore::map_option_value(s, i) == value)
      return vcore::map_option_label(s, i);
  }
#else
  (void) s;
  (void) value;
#endif
  return nullptr;
}

void label_or_null(JsonOut &json, const char *name, const char *label) {
  json.key(name);
  if (label != nullptr)
    json.str(label);
  else
    json.null();
}

void zone_list(JsonOut &json, const char *name, uint64_t mask) {
  json.key(name);
  json.begin_array();
  for (unsigned zone = 1; zone <= 64; zone++) {
    if ((mask >> (zone - 1)) & 1u)
      json.num(zone);
  }
  json.end_array();
}

// The request reaches the engine whole: a key cut short can name another setting.
static_assert(sizeof(JobRequest::key) == sizeof(vcore::CfgRequest::key), "the key would be cut on its way to the engine");
static_assert(sizeof(JobRequest::value) == sizeof(vcore::CfgRequest::value), "the value would be cut on its way to the engine");

void copy_text(char *out, size_t cap, const char *text) {
  std::strncpy(out, text, cap - 1);
  out[cap - 1] = '\0';
}

}  // namespace

ErrorCode error_of(vcore::CfgCode code) {
  switch (code) {
    case vcore::CfgCode::kOk:
      return ErrorCode::kOk;
    case vcore::CfgCode::kNotReady:
      return ErrorCode::kNotReady;
    case vcore::CfgCode::kNotDisarmed:
      return ErrorCode::kNotDisarmed;
    case vcore::CfgCode::kBusy:
      return ErrorCode::kBusy;
    case vcore::CfgCode::kDenied:
      return ErrorCode::kDenied;
    case vcore::CfgCode::kBudget:
      return ErrorCode::kBudget;
    case vcore::CfgCode::kInvalid:
      return ErrorCode::kInvalid;
    case vcore::CfgCode::kUnknownKey:
      return ErrorCode::kUnknownKey;
    case vcore::CfgCode::kNoMap:
      return ErrorCode::kNoMap;
    case vcore::CfgCode::kSensitive:
      return ErrorCode::kSensitive;
    case vcore::CfgCode::kReadOnly:
      return ErrorCode::kReadOnly;
    case vcore::CfgCode::kVerifyFailed:
      return ErrorCode::kVerifyFailed;
    case vcore::CfgCode::kZoneOccupied:
      return ErrorCode::kZoneOccupied;
    case vcore::CfgCode::kTimeout:
      return ErrorCode::kTimeout;
    case vcore::CfgCode::kInternal:
      return ErrorCode::kInternal;
    case vcore::CfgCode::kGateOff:
      return ErrorCode::kGateOff;
    case vcore::CfgCode::kNotApplicable:
      return ErrorCode::kNotApplicable;
    case vcore::CfgCode::kNoInput:
      return ErrorCode::kNoInput;
    case vcore::CfgCode::kPartitions:
      return ErrorCode::kPartitions;
  }
  return ErrorCode::kInternal;
}

vcore::CfgRequest cfg_request_of(const JobRequest &request) {
  vcore::CfgRequest r{};
  switch (request.op) {
    case JobOp::kGetSetting:
      r.op = vcore::CfgOp::kGet;
      break;
    case JobOp::kSetSetting:
      r.op = vcore::CfgOp::kSet;
      break;
    case JobOp::kRefresh:
      r.op = vcore::CfgOp::kRefresh;
      break;
    case JobOp::kEnrol:
      r.op = vcore::CfgOp::kEnrol;
      break;
    case JobOp::kRemove:
      r.op = vcore::CfgOp::kRemove;
      break;
  }
  if (request.op == JobOp::kRemove)
    copy_text(r.kind, sizeof(r.kind), request.key);  // remove carries the kind in `key`
  else
    copy_text(r.key, sizeof(r.key), request.key);
  copy_text(r.value, sizeof(r.value), request.value);
  r.number = request.number;
  copy_text(r.enrol_id, sizeof(r.enrol_id), request.enrol_id);
  copy_text(r.zone_type, sizeof(r.zone_type), request.zone_type);
  copy_text(r.location, sizeof(r.location), request.location);
  copy_text(r.chime, sizeof(r.chime), request.chime);
  copy_text(r.partitions, sizeof(r.partitions), request.partitions);
  return r;
}

bool cfg_result_json(const vcore::CfgOutcome &o, const vcore::PanelMap &map, char *out, size_t cap) {
  JsonOut json(out, cap);
  json.begin_object();
  switch (o.op) {
    case vcore::CfgOp::kGet:
    case vcore::CfgOp::kSet: {
      const vcore::Result<vcore::MapSetting> s = map.by_id(o.setting_id);
      char key[64] = "";
      if (s.ok())
        vcore::map_key_text(s.value, key, sizeof(key));
      json.kv("key", key);
      if (o.op == vcore::CfgOp::kGet) {
#if VISONIC_MAP_HAS_TEXT
        json.kv("name", s.ok() ? vcore::map_label(s.value) : key);
#else
        json.kv("name", key);
#endif
        json.key("value");
        if (o.value.is_text)
          json.str(o.text);
        else
          json.num(static_cast<int64_t>(o.value.number));
        label_or_null(json, "label", s.ok() && !o.value.is_text ? option_label(s.value, o.value.number) : nullptr);
      } else {
        json.kn("old", static_cast<int64_t>(o.old_value));
        json.kn("new", static_cast<int64_t>(o.new_value));
        label_or_null(json, "old_label", s.ok() ? option_label(s.value, o.old_value) : nullptr);
        label_or_null(json, "new_label", s.ok() ? option_label(s.value, o.new_value) : nullptr);
        json.kb("verified", o.verified);
      }
      break;
    }
    case vcore::CfgOp::kRefresh:
      if (o.scope == vcore::CfgScope::kZone) {
        char scope[16];
        std::snprintf(scope, sizeof(scope), "zone:%u", static_cast<unsigned>(o.zone));
        json.kv("scope", scope);
      } else {
        json.kv("scope", scope_text(o.scope));
      }
      json.kn("settings_read", o.settings_read);
      zone_list(json, "zones_enrolled", o.zones_enrolled);
      zone_list(json, "zones_pre_enrolled", o.zones_pre_enrolled);
      json.kb("more", o.more);
      break;
    case vcore::CfgOp::kEnrol: {
      static const char *const kSteps[5] = {"partitions", "zone_type", "location", "chime", "enrol"};
      json.kn("zone", o.zone);
      json.kv("enrol_id", o.enrol_text);
      json.kb("complete", o.complete);
      json.key("errors");
      json.begin_array();
      for (unsigned step = 0; step < 5; step++) {
        if ((o.step_failed >> step) & 1u) {
          char text[40];
          std::snprintf(text, sizeof(text), "%s: %s", kSteps[step], vcore::cfg_code_text(o.step_code[step]));
          json.str(text);
        }
      }
      json.end_array();
      json.kb("restart_required", true);
      json.kv("note", "pre-enrolled: trigger the device to join");
      break;
    }
    case vcore::CfgOp::kRemove:
      json.kv("kind", kind_text(o.kind));
      json.kn("number", o.number);
      json.key("removed");
      if (!o.removed_any) {
        json.null();
      } else {
        json.begin_object();
        json.key("enrol_id");
        if (o.removed.has_enrol_id)
          json.str(o.removed.enrol_id);
        else
          json.null();
        json.kn("rf_class", o.removed.rf_class);
        static const char *const kBasics[3] = {"zone_type", "location", "chime"};
        for (unsigned i = 0; i < 3; i++) {
          if (!o.basics_known[i])
            continue;
          json.kn(kBasics[i], o.basics[i]);
        }
        if (o.partitions_known)
          json.kn("partitions", o.partitions);
        json.end_object();
      }
      json.kb("restart_required", o.removed_any);
      break;
  }
  json.end_object();
  if (json.overflow()) {
    if (cap > 0)
      out[0] = '\0';
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------- the ConfigEngine

bool CoreConfigEngine::start(uint32_t id, const JobRequest &request, JobTable &table) {
  if (engine_.running()) {
    // One at a time: the job stays queued and is offered again. A person's job does not
    // wait behind the engine's own refresh: that refresh is given up and runs again later.
    if (job_ == 0 && engine_.automatic())
      engine_.cancel(engine_.ticket());
    waiting_ = true;
    return false;
  }
  table_ = &table;
  job_ = id;
  const vcore::Started started = engine_.start(cfg_request_of(request), vcore::Completion{&CoreConfigEngine::done, this});
  if (started.status == vcore::Status::kBusy || started.status == vcore::Status::kQueueFull) {
    job_ = 0;
    waiting_ = true;
    return false;
  }
  waiting_ = false;
  if (!started.ok()) {
    // Refused before anything was sent: the job ends at the next tick, with the engine's
    // reason. Not from inside the table's own call.
    refused_ = error_of(started.status == vcore::Status::kRefused ? engine_.outcome().code : vcore::CfgCode::kInternal);
    refused_pending_ = true;
  }
  return true;
}

void CoreConfigEngine::cancel(uint32_t id) {
  if (id != job_ || job_ == 0)
    return;
  job_ = 0;
  refused_pending_ = false;  // the table does not want finish() for it any more
  engine_.cancel(engine_.ticket());
}

uint8_t CoreConfigEngine::progress(uint32_t id) const { return id == job_ ? engine_.progress() : 0; }

vcore::Result<vcore::PanelMap> CoreConfigEngine::panel_map() const {
  if (!engine_.map().valid())
    return vcore::Status::kNoMap;
  return engine_.map();
}

bool CoreConfigEngine::known_value(uint16_t setting_id, uint64_t *value) const {
  return engine_.known_value(setting_id, value);
}

// fixh (F4, F10): the job's deadline cuts it. If it handed the panel a write, an enrol or a
// delete, the result says what it tried, unfinished.
bool CoreConfigEngine::cut_result(uint32_t id, char *out, size_t cap) {
  if (id != job_ || job_ == 0 || !engine_.outcome().written)
    return false;
  vcore::CfgOutcome o = engine_.outcome();
  o.complete = false;
  o.verified = false;
  if (o.op == vcore::CfgOp::kRemove)
    o.removed_any = true;
  return cfg_result_json(o, engine_.map(), out, cap);
}

void CoreConfigEngine::tick(vcore::ms_t now) {
  now_ = now;
  if (refused_pending_) {
    refused_pending_ = false;
    finish_(refused_);
  }
  // fixh (F0): not while a job of the table waits its turn, whatever order the loop ticks the
  // table and this in: the refresh it would start is the one that job just gave up.
  if (job_ == 0 && !waiting_)
    (void) engine_.poll(now);
}

void CoreConfigEngine::done(void *self, vcore::Ticket, vcore::Status status) {
  auto *me = static_cast<CoreConfigEngine *>(self);
  if (me->job_ == 0)
    return;  // cancelled by the table, or the engine's own refresh
  const vcore::CfgCode code = status == vcore::Status::kCancelled ? vcore::CfgCode::kTimeout : me->engine_.outcome().code;
  me->finish_(error_of(code));
}

void CoreConfigEngine::finish_(ErrorCode code) {
  const uint32_t id = job_;
  JobTable *table = table_;
  job_ = 0;
  if (table == nullptr)
    return;
  // fixh (F7): the result is written straight into the job's own entry: no second buffer.
  char *out = table->result_room(id);
  if (out == nullptr)
    return;  // not running any more: the table has ended it
  out[0] = '\0';
  // fixh (F4): an operation that may have changed the panel says what it did even when it
  // ends in error. fixh (F7): a result that does not fit is an error, not "{}".
  if (code == ErrorCode::kOk || engine_.outcome().written) {
    if (!cfg_result_json(engine_.outcome(), engine_.map(), out, JobTable::kResultBytes) && code == ErrorCode::kOk)
      code = ErrorCode::kInternal;
  }
  table->finish(id, code, out, now_);
}

}  // namespace esphome::visonic

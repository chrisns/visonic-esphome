// Mirrors the reference tree's panel_config/engine.py and manager.py.
// Each coroutine names the lines it ports (coroutine rule 12): eng: is engine.py, mgr: is
// manager.py, both at the oracle tag.
#include "vc_cfg_engine.h"

#include <cstring>

#include "vc_panel_msg.h"
#include "vc_zone_params.h"

namespace vcore {

namespace {

constexpr uint8_t kLogin[] = {0x0D, 0x09, 0xF6, 0x0A};
constexpr uint8_t kRecordSize = 10;
constexpr uint32_t kIdMask = 0x1FFF;
constexpr uint16_t kIdentityIndex = 0x24;  // revision and panel type, as the 3C carries them
constexpr uint8_t kPartitionTableZone = 0x36;
constexpr uint8_t kNotReadyStatus = 0x00;  // byte 9 of a 3C that lets commands through

// eng:72-79 and frames.py DEVICE_TYPES, PARTITION_TABLES.
struct DeviceKind {
  const char *name;
  MapKind kind;
  uint8_t devtype;
  uint8_t partition_table;  // 0: none known
};
constexpr DeviceKind kDeviceKinds[] = {
    {"zone", MapKind::kZone, 0x03, 0x36},   {"keyfob", MapKind::kKeyfob, 0x05, 0x37},
    {"keypad", MapKind::kKeypad, 0x04, 0x38}, {"siren", MapKind::kSiren, 0x02, 0x39},
    {"pendant", MapKind::kPendant, 0x01, 0},
};

constexpr MapNamed kBasics[3] = {MapNamed::EE_ZONE_TYPE, MapNamed::EE_ZONE_DESCRIPT, MapNamed::EE_ZONE_CHIME};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// A number in text: optional blanks, an optional sign, decimal digits, optional blanks.
// False for anything else, which is then the name of an option.
bool text_number(const char *text, int64_t *out) {
  const char *p = text;
  while (*p == ' ')
    p++;
  bool negative = false;
  if (*p == '+' || *p == '-')
    negative = *p++ == '-';
  if (!is_digit(*p))
    return false;
  int64_t value = 0;
  while (is_digit(*p)) {
    value = value * 10 + (*p - '0');
    if (value > 0xFFFFFFFF)
      return false;
    p++;
  }
  while (*p == ' ')
    p++;
  if (*p != '\0')
    return false;
  *out = negative ? -value : value;
  return true;
}

MapValue value_of(const char *text) {
  int64_t number = 0;
  if (text_number(text, &number))
    return MapValue::of_int(number);
  return MapValue::of_text(text);
}

// The value given for a setting is one the map allows: it encodes over a blank current
// value. A shared byte is checked with its other bits clear, as the reference does
// (mgr:1297-1305, eng:1236-1237).
bool value_fits(const MapSetting &s, const char *text) {
  uint8_t zero[kMapMaxBytes] = {};
  uint8_t out[kMapMaxBytes];
  const ByteView current(zero, s.nbytes());
  return map_encode_setting(s, value_of(text), &current, out, sizeof(out)).ok();
}

// The number a one-byte write puts in the setting's byte (over a blank one). Only for a
// value that value_fits.
uint64_t value_number(const MapSetting &s, const char *text) {
  uint8_t zero[kMapMaxBytes] = {};
  uint8_t out[kMapMaxBytes] = {};
  const ByteView current(zero, s.nbytes());
  (void) map_encode_setting(s, value_of(text), &current, out, sizeof(out));
  return out[0];
}

bool engine_known(const void *ctx, uint16_t setting_id, uint64_t *value) {
  return static_cast<const CfgEngine *>(ctx)->known_value(setting_id, value);
}

bool installer_like(PartitionStatus s) { return s == PartitionStatus::kInstaller || s == PartitionStatus::kDownloading; }

}  // namespace

const char *cfg_code_text(CfgCode code) {
  switch (code) {
    case CfgCode::kOk:
      return "ok";
    case CfgCode::kNotReady:
      return "not_ready";
    case CfgCode::kNotDisarmed:
      return "not_disarmed";
    case CfgCode::kBusy:
      return "busy";
    case CfgCode::kDenied:
      return "denied";
    case CfgCode::kBudget:
      return "budget";
    case CfgCode::kInvalid:
      return "invalid";
    case CfgCode::kUnknownKey:
      return "unknown_key";
    case CfgCode::kNoMap:
      return "no_map";
    case CfgCode::kSensitive:
      return "sensitive";
    case CfgCode::kReadOnly:
      return "read_only";
    case CfgCode::kVerifyFailed:
      return "verify_failed";
    case CfgCode::kZoneOccupied:
      return "zone_occupied";
    case CfgCode::kTimeout:
      return "timeout";
    case CfgCode::kInternal:
      return "internal";
    case CfgCode::kGateOff:
      return "gate_off";
    case CfgCode::kNotApplicable:
      return "not_applicable";
    case CfgCode::kNoInput:
      return "no_input";
    case CfgCode::kPartitions:
      return "partitions";
  }
  return "internal";
}

// mgr:226-265. Each refusal is one gate of safety-gates.md. The scheduler's own checks
// (parked, image stream, freshness) stay where they are: this is the engine's view of the
// decoded state, asked before every attempt.
CfgCode cfg_check_safe(const PanelState &state, bool write, ms_t now) {
  (void) now;
  if (!state.up())
    return CfgCode::kNotReady;  // G-K01c: not connected
  if (state.mode() == MasterMode::kDownload)
    return CfgCode::kBusy;  // G-K01d: the master is still reading the panel
  if (state.mode() != MasterMode::kPowerlink && state.mode() != MasterMode::kStandardPlus)
    return CfgCode::kNotReady;  // G-K01e
  if (!state.state_known())
    return CfgCode::kNotReady;  // G-K01j: unknown means refuse
  if (write && state.partitioned())
    return CfgCode::kPartitions;  // S3: only partition 1 is read, so more than one refuses
  const PartitionState &p = state.partition();
  if (p.siren || p.alarm != AlarmType::kNone || p.status == PartitionStatus::kUnknown)
    return CfgCode::kNotDisarmed;  // G-K01f (reads too), G-K01j
  if (write)
    return p.status == PartitionStatus::kDisarmed ? CfgCode::kOk : CfgCode::kNotDisarmed;  // G-K01g
  switch (p.status) {  // G-K01h: a read may run while armed, never in a delay, test, installer or download
    case PartitionStatus::kDisarmed:
    case PartitionStatus::kArmedHome:
    case PartitionStatus::kArmedAway:
    case PartitionStatus::kArmedHomeInstant:
    case PartitionStatus::kArmedAwayInstant:
      return CfgCode::kOk;
    case PartitionStatus::kUnknown:
    case PartitionStatus::kArmingHome:
    case PartitionStatus::kArmingAway:
    case PartitionStatus::kEntryDelay:
    case PartitionStatus::kEntryDelayInstant:
    case PartitionStatus::kUserTest:
    case PartitionStatus::kDownloading:
    case PartitionStatus::kInstaller:
      return CfgCode::kNotDisarmed;
  }
  return CfgCode::kNotDisarmed;
}

// ---------------------------------------------------------------------------- guards

// The `finally` of one attempt (eng:477-482, eng:571). Made before the first request leaves,
// so every way out of the attempt lets go of what it holds: a return, an error, a cancel. A
// queued or written B0 request is taken back. A session ask that was not granted yet is
// withdrawn. A granted session is released, which makes the scheduler write the 0F.
class CfgEngine::SessionScope {
 public:
  explicit SessionScope(CfgEngine &engine) : engine_(engine) {}
  ~SessionScope() {
    const ms_t now = engine_.exec_.now();
    if (engine_.b0_ticket_ != 0) {
      engine_.line_.cancel(engine_.b0_ticket_, now);
      engine_.b0_ticket_ = 0;
    }
    if (engine_.frame_ticket_ != 0) {
      // A login or a command still in the queue must not leave after the release.
      engine_.line_.cancel(engine_.frame_ticket_, now);
      engine_.frame_ticket_ = 0;
    }
    if (engine_.ask_ticket_ != 0)
      engine_.line_.cancel(engine_.ask_ticket_, now);  // an ask not granted yet is withdrawn
    // A session mode held by `config` is ours: one operation at a time, and nobody else holds
    // as config. It may have been granted after the last step this coroutine ran, so the
    // scheduler is asked, not the engine's own flag. The 0F is owed only for a login that
    // went out: a grant that ends before its login was written ends with no frame at all.
    if (engine_.line_.session_held() && engine_.line_.mode_holder() == LineOwner::kConfig)
      engine_.line_.release_session(now, !engine_.login_out_);
    // fixh (F4): a session that logged in ends here. The panel may read installer for up to
    // kInstallerSettleMaxMs after it (S5); retrying() waits that out without spending tries.
    if (engine_.logged_in_) {
      engine_.settle_known_ = true;
      engine_.settle_from_ = now;
      engine_.logged_in_ = false;
    }
    engine_.in_session_ = false;
    engine_.login_out_ = false;
    engine_.ask_ticket_ = 0;
    engine_.mail_count_ = 0;  // notes of this attempt mean nothing to the next one
  }
  SessionScope(const SessionScope &) = delete;
  SessionScope &operator=(const SessionScope &) = delete;

 private:
  CfgEngine &engine_;
};

// ---------------------------------------------------------------------------- the engine

CfgEngine::CfgEngine(Executor &exec, OpTable &ops, LineScheduler &line, const PanelState &state, const CfgOptions &options)
    : exec_(exec), ops_(ops), line_(line), state_(state), options_(options) {
  for (Known &k : known_)
    k = Known{0xFFFF, 0};
}

// The operation table is destroyed before every role (vc_core.h, member order), so its
// coroutines and their guards are gone by now: nothing here may call into it.
CfgEngine::~CfgEngine() { exec_.timers().disarm(mail_timer_); }

void CfgEngine::attach() { line_.set_user(LineOwner::kConfig, this); }

uint8_t CfgEngine::progress() const {
  if (!running_)
    return 100;
  if (total_ == 0)
    return 0;
  const unsigned pct = 100u * finished_ / total_;
  return static_cast<uint8_t>(pct > 99 ? 99 : pct);
}

Started CfgEngine::start(const CfgRequest &request, Completion done) {
  if (kObserver)
    return Started{Status::kRefused, 0};  // G-K01b: an observer has no config path
  if (running_)
    return Started{Status::kBusy, 0};  // EN-01: one operation at a time
  req_ = request;
  req_.key[sizeof(req_.key) - 1] = '\0';
  req_.value[sizeof(req_.value) - 1] = '\0';
  req_.kind[sizeof(req_.kind) - 1] = '\0';
  req_.enrol_id[sizeof(req_.enrol_id) - 1] = '\0';
  req_.zone_type[sizeof(req_.zone_type) - 1] = '\0';
  req_.location[sizeof(req_.location) - 1] = '\0';
  req_.chime[sizeof(req_.chime) - 1] = '\0';
  req_.partitions[sizeof(req_.partitions) - 1] = '\0';
  out_ = CfgOutcome{};
  out_.op = request.op;
  total_ = finished_ = 0;
  final_ = CfgCode::kOk;
  op_had_session_ = false;
  const CfgCode early = check(req_);
  if (early != CfgCode::kOk) {
    out_.code = early;
    stats_.refused_early++;
    stats_.last_code = early;
    return Started{Status::kRefused, 0};
  }
  OpTable::Slot *slot = ops_.claim(Completion{&CfgEngine::finished, this});
  if (slot == nullptr)
    return Started{Status::kQueueFull, 0};
  const Started started = ops_.launch(slot, run(slot));
  if (started.ok()) {
    running_ = true;
    ticket_ = started.ticket;
    done_ = done;
    stats_.operations++;
  }
  return started;
}

void CfgEngine::finished(void *self, Ticket ticket, Status status) {
  auto *engine = static_cast<CfgEngine *>(self);
  if (status == Status::kCancelled)
    engine->out_.code = CfgCode::kTimeout;  // a cancel comes from the job's deadline
  else if (status == Status::kNoMemory)
    engine->out_.code = CfgCode::kInternal;
  engine->stats_.last_code = engine->out_.code;
  if (engine->req_.automatic) {
    // T-M09: a failing automatic refresh is tried again later, a few times.
    engine->auto_deferred_ = false;
    if (engine->out_.code == CfgCode::kOk) {
      engine->auto_done_ = true;
      engine->auto_failures_ = 0;
      engine->auto_next_ = engine->exec_.now() + kConfigAutoSessionPeriodMs;
    } else {
      // A refresh given up for a person's job is not a failure of its own. fixh (F0): it is
      // put off all the same, so poll() does not start it again on the next pass.
      if (status != Status::kCancelled)
        engine->auto_failures_++;
      else
        engine->auto_deferred_ = true;
      engine->auto_next_ = engine->exec_.now() + kConfigRetryMs;
    }
  }
  const Completion done = engine->done_;
  engine->done_ = Completion{};
  engine->running_ = false;
  engine->ticket_ = 0;
  if (done.fn != nullptr)
    done.fn(done.ctx, ticket, status);
}

bool CfgEngine::poll(ms_t now) {
  if (!options_.auto_refresh || running_ || !options_.map.valid() || options_.entity_count == 0)
    return false;
  if (cfg_check_safe(state_, true, now) != CfgCode::kOk) {
    safe_known_ = false;  // T-M08: the delay runs from a state that reads disarmed and idle
    return false;
  }
  if (!safe_known_) {
    safe_known_ = true;
    safe_since_ = now;
  }
  if (now - safe_since_ < kConfigFirstRefreshMs)
    return false;
  if ((auto_done_ || auto_deferred_ || auto_failures_ != 0) && now < auto_next_)
    return false;
  if (auto_failures_ >= kConfigMaxAutoFailures)
    return false;
  CfgRequest request{};
  request.op = CfgOp::kRefresh;
  std::memcpy(request.key, "entities", sizeof("entities"));
  request.automatic = true;
  if (!start(request, Completion{}).ok())
    return false;
  stats_.auto_refreshes++;
  return true;
}

// ---------------------------------------------------------------------------- argument checks

bool CfgEngine::record_addr(MapKind kind, unsigned number, uint16_t *addr) const {
  uint16_t cursor = 0;
  for (;;) {
    const Result<MapSetting> s = options_.map.next_of_device(kind, number, &cursor);
    if (!s.ok())
      return false;
    if (s.value.type() != MapType::kRfid)
      continue;
    const Result<MapAccess> at = map_access(s.value);
    if (!at.ok())
      return false;
    *addr = at.value.addr;
    return true;
  }
}

// Every refusal that needs no panel, in the reference's order, before anything is sent
// (G-K02, G-K04, G-K12, G-K15, G-K17, G-N21, G-N22).
CfgCode CfgEngine::check(const CfgRequest &request) {
  if (!options_.map.valid())
    return CfgCode::kNoMap;
  const PanelMap &map = options_.map;
  switch (request.op) {
    case CfgOp::kGet: {
      Applies applies = Applies::kUnknown;
      unsigned zone = 0;
      ZoneAlias alias = ZoneAlias::kReedSwitch;
      const bool by_alias = parse_zone_key(request.key, &zone, &alias);
      const Result<MapSetting> s = cfg_resolve_key(map, state_, request.key, &applies);
      if (!s.ok())
        return CfgCode::kUnknownKey;
      if (map_is_secret(s.value))
        return CfgCode::kSensitive;
      out_.setting_id = s.value.id;
      // A read by a map key may read any byte, as before. A read by name of a setting the
      // zone's device does not have would spend a login on an unused byte, and with the class
      // not known the row read could be another device class's.
      if (by_alias && applies == Applies::kNo)
        return CfgCode::kNotApplicable;
      if (by_alias && applies == Applies::kUnknown)
        return CfgCode::kNotReady;
      return CfgCode::kOk;
    }
    case CfgOp::kSet: {
      if (!options_.allow_write)
        return CfgCode::kGateOff;
      Applies applies = Applies::kUnknown;
      unsigned zone = 0;
      ZoneAlias alias = ZoneAlias::kReedSwitch;
      const Result<MapSetting> s = cfg_resolve_key(map, state_, request.key, &applies);
      if (!s.ok())
        return CfgCode::kUnknownKey;
      out_.setting_id = s.value.id;
      if (map_is_secret(s.value))
        return CfgCode::kSensitive;
      if (s.value.record_field())
        return CfgCode::kReadOnly;  // G-K15
      if (!s.value.writable_type() || s.value.type() == MapType::kBytes || s.value.nbytes() != 1)
        return CfgCode::kReadOnly;  // G-K04
      // The map's show_if rule on the zone's device class, by alias or by map key: a byte the
      // device is known not to use is never written. A class not known yet refuses a write by
      // name (retry once the zones are read); a write by map key goes ahead as it always did.
      if (applies == Applies::kUnknown && parse_zone_key(request.key, &zone, &alias))
        return CfgCode::kNotReady;
      if (applies == Applies::kNo)
        return CfgCode::kNotApplicable;
      if (request.value[0] == '\0' || !value_fits(s.value, request.value))
        return CfgCode::kInvalid;  // G-K17
      // A contact keeps at least one input: its reed switch off while its wired input is
      // disabled, or the other way round, is refused. With the other input not read yet the
      // write is not_ready: read it first (get_setting, or Refresh panel config).
      switch (contact_input_guard(map, s.value, value_number(s.value, request.value), KnownSource{&engine_known, this})) {
        case InputGuard::kNoInput:
          return CfgCode::kNoInput;
        case InputGuard::kPartnerUnknown:
          return CfgCode::kNotReady;
        case InputGuard::kFine:
          break;
      }
      return CfgCode::kOk;
    }
    case CfgOp::kRefresh: {
      if (std::strcmp(request.key, "core") == 0) {
        out_.scope = CfgScope::kCore;
      } else if (std::strcmp(request.key, "entities") == 0) {
        out_.scope = CfgScope::kEntities;
      } else if (std::strcmp(request.key, "panel") == 0) {
        out_.scope = CfgScope::kPanel;
      } else if (std::strncmp(request.key, "zone:", 5) == 0) {
        int64_t zone = 0;
        uint16_t addr = 0;
        if (!text_number(request.key + 5, &zone) || zone < 1 || zone > 64 ||
            !record_addr(MapKind::kZone, static_cast<unsigned>(zone), &addr))
          return CfgCode::kInvalid;
        out_.scope = CfgScope::kZone;
        out_.zone = static_cast<uint8_t>(zone);
      } else {
        return CfgCode::kInvalid;
      }
      return CfgCode::kOk;
    }
    case CfgOp::kEnrol: {
      if (!options_.allow_enrol)
        return CfgCode::kGateOff;
      if (request.number < 1 || request.number > 64 ||
          !record_addr(MapKind::kZone, static_cast<unsigned>(request.number), &record_at_))
        return CfgCode::kInvalid;
      if (map.is_secret_address(record_at_, kRecordSize))
        return CfgCode::kSensitive;  // fixh (F9): the 10-byte record read goes through the gate
      record_zone_ = true;
      out_.zone = static_cast<uint8_t>(request.number);
      // "104-6329" or seven digits (eng:94, eng:1218-1224).
      const char *id = request.enrol_id;
      const size_t len = std::strlen(id);
      const bool dashed = len == 8 && id[3] == '-';
      if (!(dashed || len == 7))
        return CfgCode::kInvalid;
      for (size_t i = 0; i < len; i++) {
        if (!(is_digit(id[i]) || (dashed && i == 3)))
          return CfgCode::kInvalid;
      }
      std::memcpy(enrol_prefix_, id, 3);
      enrol_prefix_[3] = '\0';
      std::memcpy(enrol_id4_, id + (dashed ? 4 : 3), 4);
      enrol_id4_[4] = '\0';
      const unsigned prefix = static_cast<unsigned>((enrol_prefix_[0] - '0') * 100 + (enrol_prefix_[1] - '0') * 10 + (enrol_prefix_[2] - '0'));
      if (prefix == 0 || map.rf_class_for_prefix(MapKind::kZone, prefix) == nullptr)
        return CfgCode::kInvalid;
      std::memcpy(out_.enrol_text, enrol_prefix_, 3);
      out_.enrol_text[3] = '-';
      std::memcpy(out_.enrol_text + 4, enrol_id4_, 5);
      // Partitions: "1,3" (mgr:1418-1422). Not given: partition 1, as the reference's default.
      mask_ = 0;
      for (const char *p = request.partitions; *p != '\0'; p++) {
        if (*p == ',' || *p == ' ')
          continue;
        if (*p < '1' || *p > '3' || (p[1] != '\0' && p[1] != ',' && p[1] != ' '))
          return CfgCode::kInvalid;
        mask_ = static_cast<uint8_t>(mask_ | (1u << (*p - '1')));
      }
      if (request.partitions[0] != '\0' && mask_ == 0)
        return CfgCode::kInvalid;
      if (mask_ == 0)
        mask_ = 0x01;
      const char *given[3] = {request.zone_type, request.location, request.chime};
      for (size_t i = 0; i < 3; i++) {
        basics_given_[i] = given[i][0] != '\0';
        if (!basics_given_[i])
          continue;
        const Result<MapSetting> s = map.by_name(kBasics[i], static_cast<unsigned>(request.number));
        if (!s.ok() || map_is_secret(s.value) || !value_fits(s.value, given[i]))
          return CfgCode::kInvalid;
        basics_[i] = s.value.id;
      }
      return CfgCode::kOk;
    }
    case CfgOp::kRemove: {
      if (!options_.allow_enrol)
        return CfgCode::kGateOff;
      const DeviceKind *found = nullptr;
      for (const DeviceKind &k : kDeviceKinds) {
        if (std::strcmp(k.name, request.kind) == 0)
          found = &k;
      }
      if (found == nullptr || request.number < 1 || request.number > 255 ||
          !record_addr(found->kind, static_cast<unsigned>(request.number), &record_at_))
        return CfgCode::kInvalid;
      if (map.is_secret_address(record_at_, kRecordSize))
        return CfgCode::kSensitive;  // fixh (F9)
      record_zone_ = found->kind == MapKind::kZone;
      out_.kind = found->kind;
      out_.number = static_cast<uint8_t>(request.number);
      devtype_ = found->devtype;
      partition_table_ = found->partition_table;
      for (size_t i = 0; i < 3; i++) {
        basics_given_[i] = false;
        if (found->kind != MapKind::kZone)
          continue;
        const Result<MapSetting> s = map.by_name(kBasics[i], static_cast<unsigned>(request.number));
        if (s.ok() && !map_is_secret(s.value)) {
          basics_[i] = s.value.id;
          basics_given_[i] = true;
        }
      }
      return CfgCode::kOk;
    }
  }
  return CfgCode::kInvalid;
}

// ---------------------------------------------------------------------------- known values

void CfgEngine::remember(uint16_t id, uint64_t value) {
  if (value > 0xFFFF) {
    forget(id);
    return;
  }
  for (Known &k : known_) {
    if (k.id == id) {
      k.value = static_cast<uint16_t>(value);
      return;
    }
  }
  known_[known_next_] = Known{id, static_cast<uint16_t>(value)};
  known_next_ = (known_next_ + 1) % kConfigKnownCap;
}

void CfgEngine::forget(uint16_t id) {
  for (Known &k : known_) {
    if (k.id == id)
      k.id = 0xFFFF;
  }
}

bool CfgEngine::known_value(uint16_t setting_id, uint64_t *value) const {
  for (const Known &k : known_) {
    if (k.id == setting_id && k.id != 0xFFFF) {
      *value = k.value;
      return true;
    }
  }
  return false;
}

// Decode a setting's bytes, keep a number among the known values. Never a secret: the
// decode without a pass refuses one.
bool CfgEngine::store_bytes(uint16_t id, ByteView raw) {
  const Result<MapSetting> s = options_.map.by_id(id);
  if (!s.ok() || raw.size != s.value.nbytes())
    return false;
  char text[kMapTextBytes] = {};
  const Result<MapDecoded> got = map_decode_setting(s.value, raw, text, sizeof(text));
  if (!got.ok())
    return false;
  if (!got.value.is_text)
    remember(id, got.value.number);
  if (req_.op == CfgOp::kGet && id == out_.setting_id) {
    out_.value = got.value;  // get_setting hands the value back, text or number
    std::memcpy(out_.text, text, sizeof(out_.text));
  }
  out_.settings_read++;
  return true;
}

bool CfgEngine::given_up(uint16_t id) const {
  for (const GiveUp &g : give_up_) {
    if (g.failures != 0 && g.id == id)
      return g.given_up;
  }
  return false;
}

void CfgEngine::count_failure(uint16_t id) {
  for (GiveUp &g : give_up_) {
    if (g.failures != 0 && g.id == id) {
      if (g.failures < 0xFF)
        g.failures++;
      g.given_up = g.failures >= kSessionFailureLimit;
      return;
    }
  }
  give_up_[give_up_next_] = GiveUp{id, 1, kSessionFailureLimit <= 1};
  give_up_next_ = (give_up_next_ + 1) % kConfigGiveUpCap;
}

void CfgEngine::clear_failure(uint16_t id) {
  for (GiveUp &g : give_up_) {
    if (g.failures != 0 && g.id == id)
      g = GiveUp{};
  }
}

void CfgEngine::zones_from_state() {
  for (size_t zone = 1; zone <= kPanelZones; zone++) {
    const ZoneState *z = state_.zone(zone);
    if (z != nullptr && z->present && z->enrolled)
      out_.zones_enrolled |= uint64_t{1} << (zone - 1);
  }
}

bool CfgEngine::frame_to_tx(Result<size_t> built) {
  if (!built.ok() || built.value > sizeof(tx_))
    return false;
  tx_len_ = static_cast<uint8_t>(built.value);
  return true;
}

// ---------------------------------------------------------------------------- the line

bool CfgEngine::wanted_reply(ByteView frame) const {
  switch (want_) {
    case Want::kIndex: {
      const Result<IndexReply> r = msg_parse_index_reply(frame);
      return r.ok() && r.value.index == want_index_;
    }
    case Want::kTable: {
      // eng:727-743: other masters read whole tables; table, start and count must be ours.
      const Result<TableReply> r = msg_parse_table_reply(frame);
      return r.ok() && r.value.table == want_index_ && r.value.first == want_first_ &&
             (r.value.count == want_count_ || (r.value.count < want_count_ && r.value.first + r.value.count == r.value.total));
    }
    case Want::kLogin:
      return engine_login_answer(frame);
    case Want::kMemRead: {
      // eng:617-625: only our address and length count.
      const Result<MemBlock> r = msg_parse_3f(frame);
      return r.ok() && r.value.addr == want_first_ && r.value.data.size == want_count_;
    }
    case Want::kSessionAck:
      return msg_is_session_ack(frame);
    case Want::kDeviceAck:
      return msg_is_ack(frame);
    case Want::kNone:
      return false;
  }
  return false;
}

// The scheduler's matcher of a session-less request (eng:567-570): the reply asked for,
// busy, or denied. ctx is the engine, which outlives the scheduler's grace entries.
bool CfgEngine::match_b0(const void *ctx, ByteView frame) {
  const auto *engine = static_cast<const CfgEngine *>(ctx);
  if (msg_is_busy(frame))
    return true;
  const Result<uint8_t> type = msg_type(frame);
  if (type.ok() && type.value == 0x08)
    return true;
  return !engine->tx_write_ && engine->wanted_reply(frame);
}

// In a session every session-class frame comes to the holder. The attempt takes what it is
// waiting for and drops the rest, as the reference's expect does (eng:451, eng:469).
bool CfgEngine::session_wanted(ByteView frame) const {
  if (want_ == Want::kLogin)
    return engine_login_answer(frame);
  return wanted_reply(frame) || engine_session_over(frame);
}

void CfgEngine::post_note(Note note, Status status) {
  if (mail_count_ == kMailCap) {
    mail_head_ = (mail_head_ + 1) % kMailCap;
    mail_count_--;
  }
  mail_[(mail_head_ + mail_count_) % kMailCap] = Mail{note, status};
  mail_count_++;
  exec_.timers().arm_at(mail_timer_, exec_.now(), &CfgEngine::deliver, this);
}

void CfgEngine::deliver(void *self) {
  auto *engine = static_cast<CfgEngine *>(self);
  if (engine->mail_count_ == 0 || !engine->mail_event_.waiting())
    return;  // kept until the coroutine waits again
  const Mail mail = engine->mail_[engine->mail_head_];
  engine->mail_head_ = (engine->mail_head_ + 1) % kMailCap;
  engine->mail_count_--;
  engine->note_status_ = mail.status;
  (void) engine->mail_event_.signal(static_cast<uint8_t>(mail.note));
}

void CfgEngine::on_line(const LineNote &note) {
  if (note.ticket == 0)
    return;
  const bool b0 = note.ticket == b0_ticket_;
  const bool mode = note.ticket == ask_ticket_;
  if (note.kind == LineNoteKind::kWritten && note.ticket == frame_ticket_ && in_session_) {
    login_out_ = true;  // the first session frame written is the login
    if (phase_ == Phase::kReply) {
      sent_ = true;  // fixh (F4, F11): the command is on the wire, not only handed over
      if (tx_write_)
        out_.written = true;
    }
    return;
  }
  if (note.kind == LineNoteKind::kDone && note.ticket == frame_ticket_ && frame_ticket_ != 0 &&
      note.status == Status::kRefused) {
    // fixh (F11): the scheduler refused the session's login or command at the wire (S3 since
    // the grant). Nothing went out: the attempt ends now and does not wait for a reply.
    frame_ticket_ = 0;
    post_note(Note::kReleased, Status::kRefused);
    return;
  }
  if (note.kind == LineNoteKind::kWritten && note.ticket == b0_ticket_ && b0_ticket_ != 0 && tx_write_) {
    out_.written = true;  // fixh (F4): a session-less write reached the wire
    return;
  }
  if (!b0 && !mode)
    return;  // a note for an attempt that is over
  switch (note.kind) {
    case LineNoteKind::kPanelAck:
      if (b0)
        post_note(Note::kAck, Status::kOk);
      return;
    case LineNoteKind::kReply:
      if (b0 && note.status == Status::kRefused) {
        // An access denied that may answer a request we pre-empted is not ours to judge.
        post_note(note.after_preempt ? Note::kDone : Note::kDenied, note.after_preempt ? Status::kBusy : Status::kRefused);
        return;
      }
      if (rx_held_)
        return;  // the first answer is kept until the attempt has looked at it; the rest are dropped
      if (b0 || (mode && in_session_ && session_wanted(note.frame))) {
        rx_held_ = true;
        const size_t n = note.frame.size < sizeof(rx_) ? note.frame.size : sizeof(rx_);
        std::memcpy(rx_, note.frame.data, n);
        rx_len_ = static_cast<uint8_t>(n);
        post_note(Note::kFrame, Status::kOk);
      }
      return;
    case LineNoteKind::kDone:
      post_note(Note::kDone, note.status);
      return;
    case LineNoteKind::kGranted:
      if (mode)
        post_note(Note::kGranted, Status::kOk);
      return;
    case LineNoteKind::kGrantFailed:
      if (mode)
        post_note(Note::kGrantFailed, note.status);
      return;
    case LineNoteKind::kReleased:
      if (mode)
        post_note(Note::kReleased, note.status);
      return;
    case LineNoteKind::kWritten:
    case LineNoteKind::kSettlePoll:
    case LineNoteKind::kRefill:
    case LineNoteKind::kFrame:
    case LineNoteKind::kFloodEnd:
      return;
  }
}

// How long a wait on the mailbox may last to keep `deadline`. A note already in the box is
// handed over from a timer right away, so the wait that follows still suspends (rule: every
// await suspends).
uint32_t CfgEngine::mail_wait(ms_t deadline) {
  const ms_t now = exec_.now();
  if (mail_count_ != 0)
    exec_.timers().arm_at(mail_timer_, now, &CfgEngine::deliver, this);
  return deadline > now ? static_cast<uint32_t>(deadline - now) : 0;
}

// Before an attempt, with nothing held (eng:374-378, eng:484-493, mgr:757-811). kOk: go.
// kBusy: wait and look again. kRefused: the operation ends, final_ says why.
Status CfgEngine::line_ready(ms_t until) {
  const ms_t now = exec_.now();
  if (line_.parked()) {
    final_ = CfgCode::kBusy;  // G-K01a: shutting down or an update: the wait ends at once
    return Status::kRefused;
  }
  const CfgCode safe = cfg_check_safe(state_, write_class_, now);
  if (safe != CfgCode::kOk) {
    // S5: an installer or download reading inside the settle time after a session is a
    // retryable busy (MG-36). Armed or alarm never is.
    if (installer_like(state_.status()) && line_.column_active(LineColumn::kAfterSettle, now) && now < until)
      return Status::kBusy;
    final_ = safe;
    return Status::kRefused;
  }
  // S3 wants a state no older than the limit for the request (T-N03, T-N04). Ask the master
  // for one and wait (G-N05).
  // A write must still be fresh when it reaches the wire, after its queue and the panel's
  // acknowledgements: it asks for a state once half the limit has gone.
  const ms_t limit = write_class_ ? kStateFreshMs / 2 : kStateStaleMs;
  if (now - state_.state_at() > limit) {
    if (now >= until) {
      final_ = CfgCode::kNotReady;
      return Status::kRefused;
    }
    line_.request_state(now);
    return Status::kBusy;
  }
  // The session gap is line-global: no login and no session-less config request in it.
  if (line_.column_active(LineColumn::kAfterGap, now))
    return Status::kBusy;
  return Status::kOk;
}

// ---------------------------------------------------------------------------- attempts
//
// The coroutines below are thin on purpose: each has as few awaits and locals as it can, and
// the work between two awaits is a plain function. GCC gives every await and every local
// of a coroutine its own room in the frame, and the frames come from a pool of fixed blocks
// (core-contracts.md section 6, rules 3 and 6).

// _retrying (eng:394-424) with the waits before each attempt (eng:374-378, eng:484-493,
// mgr:787-811). A failed attempt is kBusy; any other status ends the operation, final_ says why.
Task<Unit> CfgEngine::retrying(bool session, uint8_t attempts) {
  attempt_session_ = session;
  tries_left_ = attempts;
  settle_until_ = exec_.now() + kInstallerSettleMaxMs;
  for (;;) {
    const Status ready = line_ready(settle_until_);
    if (ready == Status::kBusy) {
      if (exec_.now() >= settle_until_) {
        final_ = CfgCode::kBusy;  // the settle wait gives up
        co_return Status::kRefused;
      }
      retry_until_ = exec_.now() + kConfigSettleLookMs;
    } else if (ready != Status::kOk) {
      co_return ready;
    } else {
      Result<Unit> got = co_await attempt();
      if (got.ok())
        co_return Unit{};
      if (got.status != Status::kBusy)
        co_return got.status;
      if (panel_busy_ && settle_known_ && exec_.now() < settle_from_ + kInstallerSettleMaxMs) {
        // fixh (F4): the panel is still programming after our own last session (S5, up to
        // kInstallerSettleMaxMs). Wait until that has passed, once, and spend no try on it.
        retry_until_ = settle_from_ + kInstallerSettleMaxMs;
      } else {
        if (--tries_left_ == 0) {
          final_ = CfgCode::kBusy;
          co_return Status::kBusy;
        }
        retry_until_ = exec_.now() + (attempt_session_ ? kSessionBackoffMs : kConfigB0BackoffMs);
      }
      stats_.retries++;
      settle_until_ = retry_until_ + kInstallerSettleMaxMs;
    }
    co_await SleepUntil(retry_until_);
  }
}

// One attempt: a session-less request and its answer (_b0, eng:549-579), or one download
// session (_session, eng:426-482): the grant, the login, the 3C, 200 ms, ONE command, its
// answer. The request is tx_, what answers it is cmd_want_. The scope lets go of what the
// attempt holds on every way out; for a session the scheduler then writes the 0F.
Task<Unit> CfgEngine::attempt() {
  SessionScope scope(*this);
  Step step = attempt_begin();
  while (step == Step::kWait) {
    Result<uint8_t> got = co_await mail_event_.wait(mail_wait(until_));
    step = attempt_step(got.ok() ? static_cast<Note>(got.value) : Note::kNone);
  }
  if (step == Step::kDone)
    co_return Unit{};
  co_return step == Step::kFailed ? Status::kBusy : Status::kRefused;
}

CfgEngine::Step CfgEngine::attempt_begin() {
  rx_held_ = false;
  sent_ = false;
  session_acked_ = false;
  panel_busy_ = false;
  const ms_t now = exec_.now();
  // fixh (F9): every memory read, the 10-byte device records and the read-backs included,
  // goes through the address gate at the last point before its frame is handed over.
  if (cmd_want_ == Want::kMemRead && options_.map.is_secret_address(want_first_, want_count_)) {
    final_ = CfgCode::kSensitive;
    return Step::kFinal;
  }
  if (!attempt_session_) {
    want_ = cmd_want_;
    LineRequest request;
    request.owner = LineOwner::kConfig;
    request.origin = LineOrigin::kInternal;
    request.kind = tx_write_ ? LineKind::kGWr : LineKind::kGRd;
    request.frame = ByteView(tx_, tx_len_);
    request.matcher = &CfgEngine::match_b0;
    request.matcher_ctx = this;
    const Result<uint16_t> ticket = line_.submit(request, now);
    if (!ticket.ok()) {
      if (ticket.status == Status::kBusy || ticket.status == Status::kQueueFull)
        return Step::kFailed;
      const CfgCode why = cfg_check_safe(state_, write_class_, now);
      final_ = ticket.status == Status::kRefused ? (why != CfgCode::kOk ? why : CfgCode::kBusy) : CfgCode::kInternal;
      return Step::kFinal;
    }
    b0_ticket_ = ticket.value;
    stats_.b0_requests++;
    if (tx_write_)
      stats_.b0_writes++;
    phase_ = Phase::kB0;
    until_ = now + kConfigAdmitWaitMs + kConfigB0ReplyTimeoutMs + kSettlePollFirstMs;
    return Step::kWait;
  }
  // fixh (F3): a person's share of the logins, asked before an operation's first session
  // only, so that an enrol is never cut between its enrol and its zone type by it.
  if (!req_.automatic && !op_had_session_ && user_share_spent(now)) {
    final_ = CfgCode::kBudget;
    return Step::kFinal;
  }
  // The login budget (T-N01, T-N02): a spent bucket is said at once, not waited out.
  const LoginSpender spender = req_.automatic ? LoginSpender::kAuto : LoginSpender::kUser;
  const uint8_t need = static_cast<uint8_t>((req_.automatic ? kLoginReserveAuto : kLoginReserveUser) + 1);
  if (line_.tokens() < need) {
    final_ = CfgCode::kBudget;
    return Step::kFinal;
  }
  const Result<uint16_t> ask = line_.request_session(LineOwner::kConfig, spender, now);
  if (!ask.ok())
    return Step::kFailed;
  ask_ticket_ = ask.value;
  phase_ = Phase::kGrant;
  until_ = now + kSessionGrantWaitMs + kSettlePollMs;
  return Step::kWait;
}

bool CfgEngine::submit_session_frame(ByteView frame, bool login) {
  LineRequest request;
  request.owner = LineOwner::kConfig;
  request.origin = LineOrigin::kInternal;
  request.kind = tx_write_ && !login ? LineKind::kGWr : LineKind::kGRd;
  request.frame = frame;
  request.session = true;
  request.login = login;
  const Result<uint16_t> ticket = line_.submit(request, exec_.now());
  if (!ticket.ok())
    return false;
  frame_ticket_ = ticket.value;
  return true;
}

// One note, or kNone when the wait ran out. What the attempt does next.
CfgEngine::Step CfgEngine::attempt_step(Note note) {
  const ms_t now = exec_.now();
  const ByteView frame(rx_, rx_len_);
  switch (phase_) {
    case Phase::kB0:
      if (note == Note::kNone)
        return Step::kFailed;  // no answer
      if (note == Note::kAck)
        return tx_write_ ? Step::kDone : Step::kWait;
      if (note == Note::kDenied) {
        final_ = CfgCode::kDenied;  // G-K13: no retry
        return Step::kFinal;
      }
      if (note == Note::kFrame) {
        if (msg_is_busy(frame)) {
          panel_busy_ = true;  // fixh (F4)
          return Step::kFailed;  // B0 03 06: retried
        }
        if (frame.size > 1 && frame[1] == 0x08) {
          final_ = CfgCode::kDenied;
          return Step::kFinal;
        }
        if (!tx_write_ && wanted_reply(frame))
          return Step::kDone;
        rx_held_ = false;
        return Step::kWait;
      }
      if (note == Note::kDone) {
        if (note_status_ == Status::kOk)
          return Step::kWait;  // the answer came first and was taken
        if (note_status_ == Status::kRefused) {
          // Refused at the write: the scheduler's S3 failed by then. Armed, alarm and the
          // like are final. A state that only grew too old on the way is one failed attempt:
          // the next one asks the master for a fresh state first.
          const CfgCode why = cfg_check_safe(state_, write_class_, now);
          if (why == CfgCode::kOk)
            return Step::kFailed;
          final_ = why;
          return Step::kFinal;
        }
        return Step::kFailed;  // a timeout, the admit wait, a cancel
      }
      return Step::kWait;
    case Phase::kGrant:
      if (note == Note::kNone)
        return Step::kFailed;
      if (note == Note::kGrantFailed) {
        if (note_status_ != Status::kRefused)
          return Step::kFailed;  // EN-06: busy is one failed attempt
        // S3 at the grant: armed, alarm, the wrong mode. Final (MG-16).
        const CfgCode why = cfg_check_safe(state_, true, now);
        final_ = why != CfgCode::kOk ? why : CfgCode::kNotDisarmed;
        return Step::kFinal;
      }
      if (note != Note::kGranted)
        return Step::kWait;
      in_session_ = true;
      stats_.sessions++;
      op_had_session_ = true;
      if (!req_.automatic) {  // fixh (F3): the person's share counts every granted login
        user_logins_[user_login_next_] = now;
        user_login_next_ = static_cast<uint8_t>((user_login_next_ + 1) % kConfigUserLoginsPerHour);
        if (user_login_count_ < kConfigUserLoginsPerHour)
          user_login_count_++;
      }
      if (!submit_session_frame(ByteView(kLogin, sizeof(kLogin)), true))
        return Step::kFailed;
      want_ = Want::kLogin;
      phase_ = Phase::kLogin;
      until_ = now + kSessionLoginTimeoutMs + kMinGapMs;
      return Step::kWait;
    case Phase::kLogin:
      if (note == Note::kNone || note == Note::kReleased)
        return Step::kFailed;  // no 3C after the login
      if (note != Note::kFrame)
        return Step::kWait;
      if (frame[1] == 0x08) {
        final_ = CfgCode::kDenied;  // G-K13: armed, or a wrong download code
        return Step::kFinal;
      }
      if (frame[1] == 0x25) {
        panel_busy_ = true;  // fixh (F4)
        return Step::kFailed;  // the panel blocked the login
      }
      if (frame.size > 9 && frame[9] != kNotReadyStatus) {
        panel_busy_ = true;  // fixh (F4)
        return Step::kFailed;  // G-K14: logged in but not ready: a command would be ignored
      }
      logged_in_ = true;
      // T-E04: not in the same instant as the 3C. The wait is the mailbox's own timeout.
      phase_ = Phase::kDelay;
      until_ = now + kSessionCommandDelayMs;
      return Step::kWait;
    case Phase::kDelay:
      if (note == Note::kReleased)
        return Step::kFailed;
      if (note != Note::kNone)
        return Step::kWait;
      rx_held_ = false;  // the 3C has been read: the command's answer is next
      // fixh (F11): S3 again before the command. The grant judged the state; a decode since
      // then that reads armed, alarm or siren stops a write here (and alarm or siren a read).
      // Inside the session the panel may read installer or downloading: that is ours.
      if (session_unsafe(tx_write_)) {
        final_ = tx_write_ && state_.partitioned() ? CfgCode::kPartitions : CfgCode::kNotDisarmed;
        return Step::kFinal;
      }
      // sent_ and out_.written are set when the scheduler says the command was written,
      // which may be inside submit: the phase is the reply's from here.
      want_ = cmd_want_;
      phase_ = Phase::kReply;
      if (!submit_session_frame(ByteView(tx_, tx_len_), false))
        return Step::kFailed;
      until_ = now + kSessionReplyTimeoutMs + kMinGapMs;
      return Step::kWait;
    case Phase::kReply:
      if (note == Note::kNone || note == Note::kReleased)
        return Step::kFailed;  // no reply to the command
      if (note != Note::kFrame)
        return Step::kWait;
      if (wanted_reply(frame)) {
        session_acked_ = msg_is_session_ack(frame);
        return Step::kDone;
      }
      if (frame[1] == 0x08) {
        final_ = CfgCode::kDenied;
        return Step::kFinal;
      }
      panel_busy_ = msg_is_busy(frame);  // fixh (F4)
      return Step::kFailed;  // busy, blocked, ended, or ignored outside a session (eng:185-193)
  }
  return Step::kFailed;
}

// ---------------------------------------------------------------------------- building requests

void CfgEngine::prep_mem_read(uint16_t addr, uint16_t count) {
  tx_write_ = false;
  (void) frame_to_tx(msg_read_req(addr, count, tx_, sizeof(tx_)));
  cmd_want_ = Want::kMemRead;
  want_first_ = addr;
  want_count_ = count;
}

void CfgEngine::prep_index_read(uint16_t index) {
  tx_write_ = false;
  (void) frame_to_tx(msg_index_read_req(index, tx_, sizeof(tx_)));
  cmd_want_ = Want::kIndex;
  want_index_ = index;
}

void CfgEngine::prep_table_read(uint16_t table, uint16_t first, uint16_t last) {
  tx_write_ = false;
  (void) frame_to_tx(msg_table_read_req(table, first, last, tx_, sizeof(tx_)));
  cmd_want_ = Want::kTable;
  want_index_ = table;
  want_first_ = first;
  want_count_ = static_cast<uint16_t>(last - first + 1);
}

// The 10 byte device record or a setting's bytes, from the 3F in rx_, into data_.
bool CfgEngine::take_mem() {
  const Result<MemBlock> r = msg_parse_3f(ByteView(rx_, rx_len_));
  if (!r.ok() || r.value.data.size > sizeof(data_))
    return false;
  std::memcpy(data_, r.value.data.data, r.value.data.size);
  return true;
}

// The command of a device step (eng:1103-1134), built again before each send: tx_ carries
// the read-backs in between.
bool CfgEngine::prep_device(uint8_t which) {
  if (options_.download_code == nullptr)
    return false;
  const ByteView dc(options_.download_code, 2);
  tx_write_ = true;
  cmd_want_ = Want::kDeviceAck;
  if (which == kStepEnrol)
    return frame_to_tx(msg_enrol_req(dc, enrol_prefix_, enrol_id4_, req_.number, tx_, sizeof(tx_)));
  if (which == kStepDelete)
    return frame_to_tx(msg_delete_req(dc, devtype_, req_.number, tx_, sizeof(tx_)));
  return frame_to_tx(msg_partition_req(dc, kPartitionTableZone, req_.number, mask_, tx_, sizeof(tx_)));
}

// What a device step's read-back is: the record for enrol and delete, the partition table
// for partitions (eng:1107-1131).
bool CfgEngine::prep_effect(uint8_t which) {
  if (which == kStepPartitions) {
    const uint16_t element = static_cast<uint16_t>(req_.number - 1);
    prep_table_read(kPartitionTableZone, element, element);
    return false;  // by B0
  }
  prep_mem_read(record_at_, kRecordSize);
  return true;  // in a session
}

bool CfgEngine::judge_effect(uint8_t which) {
  if (which == kStepPartitions) {
    const Result<TableReply> r = msg_parse_table_reply(ByteView(rx_, rx_len_));
    return r.ok() && r.value.values.size >= 1 && r.value.values[0] == mask_;
  }
  if (!take_mem())
    return false;
  const bool empty = record_empty();
  if (which == kStepDelete)
    return empty;
  const uint32_t low = (static_cast<uint32_t>(data_[0]) | static_cast<uint32_t>(data_[1]) << 8) & kIdMask;
  const uint32_t id4 = static_cast<uint32_t>((enrol_id4_[0] - '0') * 1000 + (enrol_id4_[1] - '0') * 100 +
                                             (enrol_id4_[2] - '0') * 10 + (enrol_id4_[3] - '0'));
  return !empty && low == (id4 & kIdMask);
}

// The settings of a zone, or the next batch of the panel's own (refresh scopes zone:<n>
// and panel). Never a secret, never a device record field.
void CfgEngine::collect_device_ids() {
  const bool zone = out_.scope == CfgScope::kZone;
  uint16_t cursor = zone ? 0 : cursor_;
  MapPageFilter filter{};
  filter.no_secrets = true;
  filter.one_device = true;
  filter.kind = zone ? MapKind::kZone : MapKind::kNone;
  filter.number = zone ? out_.zone : 0;
  MapSetting page[8];
  for (;;) {
    const size_t n = options_.map.page(&cursor, filter, page, 8);
    for (size_t i = 0; i < n && id_count_ < kConfigBatch; i++) {
      // A zone refresh reads only what the zone's device has (or all, while its class is
      // not known): each row is its own download session.
      if (!map_is_secret(page[i]) && !page[i].record_field() && setting_applies(page[i], state_) != Applies::kNo)
        ids_[id_count_++] = page[i].id;
    }
    if (n < 8 || id_count_ >= kConfigBatch)
      break;
  }
  if (!zone) {
    cursor_ = id_count_ >= kConfigBatch ? cursor : 0;
    out_.more = cursor_ != 0;
  }
}

// The bytes that make the setting hold the asked value, over the current bytes in value_:
// only its own bits change (eng:1069). The old and new values go to the outcome, and
// value_ ends up holding the new bytes, which are what the read-back must find.
bool CfgEngine::encode_change(uint16_t id) {
  const Result<MapSetting> s = options_.map.by_id(id);
  if (!s.ok())
    return false;
  const char *text = req_.op == CfgOp::kSet ? req_.value : step_text_;
  const ByteView current(value_, value_len_);
  uint8_t next[kMapMaxBytes];
  const Result<uint16_t> built = map_encode_setting(s.value, value_of(text), &current, next, sizeof(next));
  if (!built.ok() || built.value != value_len_)
    return false;
  char scratch[kMapTextBytes];
  const Result<MapDecoded> old_value = map_decode_setting(s.value, current, scratch, sizeof(scratch));
  const Result<MapDecoded> new_value = map_decode_setting(s.value, ByteView(next, built.value), scratch, sizeof(scratch));
  out_.old_value = old_value.ok() ? old_value.value.number : 0;
  out_.new_value = new_value.ok() ? new_value.value.number : 0;
  out_.changed = std::memcmp(value_, next, value_len_) != 0;
  std::memcpy(value_, next, value_len_);
  return true;
}

// ---------------------------------------------------------------------------- reading settings

// Where a setting is, through the gate and without a pass: a secret has no address to give.
bool CfgEngine::access_of(uint16_t id, MapAccess *out) const {
  const Result<MapSetting> s = options_.map.by_id(id);
  if (!s.ok())
    return false;
  const Result<MapAccess> at = map_access(s.value);
  if (!at.ok())
    return false;
  *out = at.value;
  return true;
}

void CfgEngine::read_begin() {
  for (uint8_t i = 0; i < id_count_; i++) {
    id_done_[i] = false;
    id_tried_[i] = false;
  }
  more_ = false;
}

// The next group of settings to read by B0 (eng:954-973): a table as one range, or one
// scalar index. tx_ is the request. False when no setting with an index is left.
bool CfgEngine::next_b0_group() {
  for (uint8_t i = 0; i < id_count_; i++) {
    MapAccess at;
    if (id_done_[i] || id_tried_[i] || !access_of(ids_[i], &at) || at.route == MapRoute::kMemory)
      continue;
    group_table_ = at.route == MapRoute::kIndexTable;
    group_index_ = at.index;
    uint16_t first = at.element, last = at.element;
    for (uint8_t j = i; j < id_count_; j++) {
      MapAccess other;
      if (id_done_[j] || !access_of(ids_[j], &other) || other.route != at.route || other.index != at.index)
        continue;
      if (!group_table_ && j != i)
        continue;
      id_tried_[j] = true;
      first = other.element < first ? other.element : first;
      last = other.element > last ? other.element : last;
    }
    group_first_ = first;
    if (group_table_)
      prep_table_read(group_index_, first, last);
    else
      prep_index_read(group_index_);
    return true;
  }
  return false;
}

// The values of a group, from the answer in rx_. A reply of an unexpected shape stores
// nothing: those settings go the raw way (eng:960-962, eng:970-973).
void CfgEngine::store_group() {
  if (group_table_) {
    const Result<TableReply> r = msg_parse_table_reply(ByteView(rx_, rx_len_));
    if (!r.ok() || r.value.bits != 8 || r.value.count != want_count_ || r.value.values.size != r.value.count)
      return;
    for (uint8_t j = 0; j < id_count_; j++) {
      MapAccess at;
      if (id_done_[j] || !id_tried_[j] || !access_of(ids_[j], &at) || at.route != MapRoute::kIndexTable ||
          at.index != group_index_)
        continue;
      id_done_[j] = store_bytes(ids_[j], r.value.values.skip(at.element - group_first_).first(1));
    }
    return;
  }
  const Result<IndexReply> r = msg_parse_index_reply(ByteView(rx_, rx_len_));
  if (!r.ok() || r.value.values.size != 1)
    return;
  for (uint8_t j = 0; j < id_count_; j++) {
    MapAccess at;
    if (!id_done_[j] && id_tried_[j] && access_of(ids_[j], &at) && at.route == MapRoute::kIndexScalar &&
        at.index == group_index_)
      id_done_[j] = store_bytes(ids_[j], r.value.values);
  }
}

// The raw reads for what is left, planned around every secret byte (G-K03), at most `cap`.
bool CfgEngine::plan_raw(uint16_t merge_gap, uint8_t cap) {
  size_t spans = 0;
  for (uint8_t i = 0; i < id_count_; i++) {
    MapAccess at;
    if (!id_done_[i] && access_of(ids_[i], &at))
      spans_[spans++] = CfgSpan{at.addr, at.nbytes};
  }
  const Result<size_t> plan = cfg_plan_reads(options_.map, spans_, spans, merge_gap, reads_, kConfigBatch);
  if (!plan.ok())
    return false;
  read_count_ = static_cast<uint8_t>(plan.value < cap ? plan.value : cap);
  more_ = plan.value > read_count_;
  total_ = static_cast<uint16_t>(total_ + read_count_);
  return true;
}

void CfgEngine::store_raw(uint8_t r) {
  if (!take_mem())
    return;
  for (uint8_t i = 0; i < id_count_; i++) {
    MapAccess at;
    if (!id_done_[i] && access_of(ids_[i], &at) && at.addr >= reads_[r].addr && at.end() <= reads_[r].end())
      id_done_[i] = store_bytes(ids_[i], ByteView(data_ + (at.addr - reads_[r].addr), at.nbytes));
  }
}

bool CfgEngine::identity_matches() const {
  const Result<IndexReply> r = msg_parse_index_reply(ByteView(rx_, rx_len_));
  return r.ok() && r.value.values.size == 2 && r.value.values[0] == options_.map.revision() &&
         r.value.values[1] == options_.map.panel_type();
}

// ---------------------------------------------------------------------------- changing a setting

// The current bytes of a setting from the B0 answer in rx_ (an index or a one-element table).
bool CfgEngine::take_b0_value() {
  if (where_.route == MapRoute::kIndexTable) {
    const Result<TableReply> r = msg_parse_table_reply(ByteView(rx_, rx_len_));
    if (!r.ok() || r.value.bits != 8 || r.value.values.size != 1)
      return false;
    value_[0] = r.value.values[0];
  } else {
    const Result<IndexReply> r = msg_parse_index_reply(ByteView(rx_, rx_len_));
    if (!r.ok() || r.value.values.size != 1)
      return false;
    value_[0] = r.value.values[0];
  }
  value_len_ = 1;
  return true;
}

void CfgEngine::prep_value_read() {
  if (where_.route == MapRoute::kIndexTable)
    prep_table_read(where_.index, where_.element, where_.element);
  else if (where_.route == MapRoute::kIndexScalar)
    prep_index_read(where_.index);
  else
    prep_mem_read(where_.addr, where_.nbytes);
}

// The write of value_ by the setting's route. False with no download code for a B0 write.
bool CfgEngine::prep_value_write() {
  const ByteView value(value_, value_len_);
  if (where_.route == MapRoute::kMemory) {
    tx_write_ = true;
    cmd_want_ = Want::kSessionAck;
    return frame_to_tx(msg_write_req(where_.addr, value, tx_, sizeof(tx_)));
  }
  if (options_.download_code == nullptr)
    return false;
  const ByteView dc(options_.download_code, 2);
  tx_write_ = true;
  cmd_want_ = Want::kNone;
  if (where_.route == MapRoute::kIndexTable)
    return frame_to_tx(msg_table_write_req(dc, where_.index, where_.element, value, tx_, sizeof(tx_)));
  return frame_to_tx(msg_index_write_req(dc, where_.index, value, tx_, sizeof(tx_)));
}

// Does the read-back in rx_ hold value_?
bool CfgEngine::read_back_matches() {
  if (where_.route == MapRoute::kMemory)
    return take_mem() && std::memcmp(data_, value_, value_len_) == 0;
  const uint8_t wanted = value_[0];
  const bool got = take_b0_value();
  const bool same = got && value_[0] == wanted;
  value_[0] = wanted;  // value_ keeps what is to be written, for the next attempt
  return same;
}

// ---------------------------------------------------------------------------- operations

Root CfgEngine::run(OpTable::Slot *slot) {
  Result<Unit> got(Status::kFailed);
  write_class_ = req_.op != CfgOp::kGet;
  if (req_.op == CfgOp::kGet) {
    got = co_await op_get();
  } else if (req_.op == CfgOp::kSet) {
    got = co_await write_setting(out_.setting_id);
  } else if (req_.op == CfgOp::kRefresh) {
    got = co_await op_refresh();
  } else if (req_.op == CfgOp::kEnrol) {
    got = co_await op_enrol();
  } else {
    got = co_await op_remove();
  }
  if (got.ok())
    out_.code = CfgCode::kOk;
  else
    out_.code = final_ != CfgCode::kOk ? final_ : (got.status == Status::kBusy ? CfgCode::kBusy : CfgCode::kInternal);
  slot->result = got.ok() ? Status::kOk : Status::kFailed;
}

// MG-41: the panel type comes from the build. Index 0x24 says what the panel is, without a
// session (eng:812-833). A panel that is not the build's map is no_map.
Task<Unit> CfgEngine::identify() {
  if (identified_)
    co_return Unit{};
  const bool write = write_class_;
  write_class_ = false;  // a read, whatever the operation
  prep_index_read(kIdentityIndex);
  Result<Unit> got = co_await retrying(false, kEngineMaxAttempts);
  write_class_ = write;
  if (!got.ok())
    co_return got.status;
  if (!identity_matches()) {
    final_ = CfgCode::kNoMap;
    co_return Status::kRefused;
  }
  identified_ = true;
  co_return Unit{};
}

// The settings in ids_, by B0 index where one is proven and by raw reads in sessions for
// the rest (eng:932-984). A B0 read that fails falls back to the raw path, unless sessions
// are not allowed: then it is left out (id_done_ false). At most `session_cap` raw reads.
Task<Unit> CfgEngine::read_ids(bool allow_session, uint16_t merge_gap, uint8_t session_cap) {
  read_begin();
  while (next_b0_group()) {
    total_++;
    Result<Unit> got = co_await retrying(false, kEngineMaxAttempts);
    finished_++;
    if (!got.ok() && got.status != Status::kBusy)
      co_return got.status;  // final: denied, not safe
    if (got.ok())
      store_group();
    final_ = CfgCode::kOk;  // a busy B0 read is not the end: the raw path may still read it
  }
  if (!allow_session)
    co_return Unit{};
  if (!plan_raw(merge_gap, session_cap)) {
    final_ = CfgCode::kInternal;
    co_return Status::kRefused;
  }
  for (read_at_ = 0; read_at_ < read_count_; read_at_++) {
    prep_mem_read(reads_[read_at_].addr, reads_[read_at_].nbytes);
    Result<Unit> got = co_await retrying(true, kEngineMaxAttempts);
    finished_++;
    if (!got.ok())
      co_return got.status;
    store_raw(read_at_);
  }
  co_return Unit{};
}

// get (eng:1040-1045, mgr:1222-1258): one setting. A session read needs a disarmed panel,
// whatever the reference allowed (safety-gates.md section 6, point 2).
Task<Unit> CfgEngine::op_get() {
  Result<Unit> got = co_await identify();
  if (!got.ok())
    co_return got.status;
  ids_[0] = out_.setting_id;
  id_count_ = 1;
  got = co_await read_ids(true, kReadMergeGap, 1);
  if (!got.ok())
    co_return got.status;
  if (!id_done_[0]) {
    final_ = CfgCode::kBusy;
    co_return Status::kBusy;
  }
  co_return Unit{};
}

// _set (eng:1059-1089), mgr:1318-1370: read the current bytes, change only this setting's
// bits, write if they differ, read back (G-K06). A B0 write that is not read back is sent
// again (eng:581-605). A raw write is sent until a session ACKs it and never again, and a
// read-back that differs is final (eng:631-656).
Task<Unit> CfgEngine::write_setting(uint16_t id) {
  Result<Unit> got = co_await identify();
  if (!got.ok())
    co_return got.status;
  if (!access_of(id, &where_)) {
    final_ = CfgCode::kSensitive;
    co_return Status::kRefused;
  }
  value_len_ = 0;
  if (where_.route != MapRoute::kMemory) {
    prep_value_read();
    got = co_await retrying(false, kEngineMaxAttempts);
    if (!got.ok() && got.status != Status::kBusy)
      co_return got.status;
    if (got.ok())
      (void) take_b0_value();
    final_ = CfgCode::kOk;
  }
  if (value_len_ == 0) {
    // No index, or the index read did not get through: the raw bytes in a session (eng:937).
    prep_mem_read(where_.addr, where_.nbytes);
    got = co_await retrying(true, kEngineMaxAttempts);
    if (!got.ok())
      co_return got.status;
    if (!take_mem() || where_.nbytes > sizeof(value_)) {
      final_ = CfgCode::kInternal;
      co_return Status::kRefused;
    }
    std::memcpy(value_, data_, where_.nbytes);
    value_len_ = static_cast<uint8_t>(where_.nbytes);
  }
  if (!encode_change(id)) {
    final_ = CfgCode::kInvalid;
    co_return Status::kRefused;
  }
  out_.by_index = where_.route != MapRoute::kMemory;
  if (out_.changed) {
    const bool raw = where_.route == MapRoute::kMemory;
    bool acked = false;
    bool differs = false;
    bool verified = false;
    for (uint8_t n = 0; n < kEngineMaxAttempts && !verified; n++) {
      if (n != 0) {
        stats_.retries++;
        co_await SleepUntil(exec_.now() + (raw ? kSessionBackoffMs : kConfigB0BackoffMs));
      }
      if (!acked) {
        if (!prep_value_write()) {
          final_ = CfgCode::kInternal;
          co_return Status::kRefused;
        }
        got = co_await retrying(raw, 1);
        if (!got.ok() && got.status != Status::kBusy)
          co_return got.status;
        if (!got.ok())
          continue;
        acked = raw;  // a raw write is never sent again once a session ACKed it
      }
      prep_value_read();
      got = co_await retrying(raw, 1);
      if (!got.ok() && got.status != Status::kBusy)
        co_return got.status;
      if (!got.ok())
        continue;  // the read-back did not get through: the next attempt reads again
      verified = read_back_matches();
      if (!verified && raw) {
        final_ = CfgCode::kVerifyFailed;
        co_return Status::kRefused;
      }
      differs = !verified;
    }
    if (!verified) {
      final_ = differs ? CfgCode::kVerifyFailed : CfgCode::kBusy;
      co_return Status::kRefused;
    }
  }
  out_.verified = true;
  remember(id, out_.new_value);
  co_return Unit{};
}

// _device_command (eng:505-547): a command judged by reading back what it should have
// changed. An attempt whose outcome is not known looks first next time, and sends again only
// if the effect is still missing: an enrol is never sent twice blind (G-K07).
Task<Unit> CfgEngine::device_command(uint8_t which) {
  bool unsure = false;
  bool in_session = false;
  step_sent_ = false;
  step_written_before_ = out_.written;
  Result<Unit> got(Status::kOk);
  for (uint8_t n = 0; n < kEngineMaxAttempts; n++) {
    if (n != 0) {
      stats_.retries++;
      co_await SleepUntil(exec_.now() + kSessionBackoffMs);
    }
    if (unsure) {
      got = co_await retrying(prep_effect(which), 1);
      if (!got.ok() && got.status != Status::kBusy)
        co_return got.status;
      if (!got.ok())
        continue;  // still not known: never send again blind
      if (judge_effect(which))
        co_return Unit{};
    }
    unsure = true;
    if (!prep_device(which)) {
      final_ = CfgCode::kInternal;
      co_return Status::kRefused;
    }
    got = co_await retrying(true, 1);
    step_sent_ = step_sent_ || sent_;
    if (!got.ok() && got.status != Status::kBusy)
      co_return got.status;
    if (!got.ok() && !sent_) {
      unsure = false;  // nothing went out
      continue;
    }
    const bool acked = got.ok() && session_acked_;
    got = co_await retrying(prep_effect(which), 1);
    if (!got.ok() && got.status != Status::kBusy)
      co_return got.status;
    if (!got.ok())
      continue;  // the read-back did not get through: look first next time
    unsure = false;
    if (judge_effect(which))
      co_return Unit{};
    in_session = in_session || acked;
  }
  // fixh (F4): a command that went out and whose effect could not be read back since is not a
  // plain busy: it may be there. Say verify_failed, so that nobody is told to simply try
  // again. A read-back that saw no effect leaves the panel as it was: busy, as before.
  const bool unknown = in_session || (step_sent_ && unsure);
  if (!unknown)
    out_.written = step_written_before_;
  final_ = unknown ? CfgCode::kVerifyFailed : CfgCode::kBusy;
  co_return Status::kRefused;
}

// The record of the operation's device, read in a session, into data_. A PowerMaster zone
// that was enrolled and then deleted keeps its class byte (00 00 00 00 00 1E 00 00 00 00,
// py_visonic_devices.py:655-658): a zone is free when bytes 2 to 5 are all FF or bytes 6 to
// 9 are all 00, as the decoder judges it (vc_decode.cpp finish_download). Other kinds: all 00.
bool CfgEngine::record_empty() const {
  if (record_zone_) {
    const bool ff = data_[2] == 0xFF && data_[3] == 0xFF && data_[4] == 0xFF && data_[5] == 0xFF;
    const bool zero = data_[6] == 0 && data_[7] == 0 && data_[8] == 0 && data_[9] == 0;
    return ff || zero;
  }
  for (uint8_t i = 0; i < kRecordSize; i++) {
    if (data_[i] != 0)
      return false;
  }
  return true;
}

// enrol_device (eng:1199-1271), mgr:1371-1440: an empty zone, the enrol, the record holds
// the id, then partitions, zone type, location and chime. Once the enrol is through a later
// step that fails does not fail the operation: complete is false and the step is named.
Task<Unit> CfgEngine::op_enrol() {
  Result<Unit> got = co_await identify();
  if (!got.ok())
    co_return got.status;
  prep_mem_read(record_at_, kRecordSize);
  got = co_await retrying(true, kEngineMaxAttempts);
  if (!got.ok())
    co_return got.status;
  if (!take_mem()) {
    final_ = CfgCode::kInternal;
    co_return Status::kRefused;
  }
  if (!record_empty()) {
    final_ = CfgCode::kZoneOccupied;  // G-K16
    co_return Status::kRefused;
  }
  got = co_await device_command(kStepEnrol);
  if (!got.ok()) {
    if (out_.written) {  // fixh (F4): the enrol may be in the panel: the result names it
      out_.step_failed = static_cast<uint8_t>(out_.step_failed | 0x10u);
      out_.step_code[4] = final_ != CfgCode::kOk ? final_ : CfgCode::kVerifyFailed;
    }
    co_return got.status;
  }
  out_.complete = true;
  for (step_ = 0; step_ < 4; step_++) {
    if (step_ > 0 && !basics_given_[step_ - 1])
      continue;
    final_ = CfgCode::kOk;
    if (step_ == 0) {
      got = co_await device_command(kStepPartitions);
    } else {
      step_text_ = step_ == 1 ? req_.zone_type : step_ == 2 ? req_.location : req_.chime;
      got = co_await write_setting(basics_[step_ - 1]);
    }
    if (!got.ok() && step_failed())
      break;  // the panel or a gate refuses: nothing further will get through (eng:1264-1265)
  }
  final_ = CfgCode::kOk;
  co_return Unit{};
}

// A step of an enrol failed: note it. True when nothing further can get through.
bool CfgEngine::step_failed() {
  out_.complete = false;
  out_.step_failed = static_cast<uint8_t>(out_.step_failed | (1u << step_));
  out_.step_code[step_] = final_ != CfgCode::kOk ? final_ : CfgCode::kBusy;
  return final_ == CfgCode::kDenied || final_ == CfgCode::kNotDisarmed || final_ == CfgCode::kNotReady ||
         final_ == CfgCode::kBudget;
}

void CfgEngine::describe_removed() {
  const Result<DeviceRecord> described = engine_describe(options_.map, out_.kind, ByteView(data_, kRecordSize));
  if (described.ok())
    out_.removed = described.value;
  id_count_ = 0;
  for (uint8_t i = 0; i < 3; i++) {
    if (basics_given_[i])
      ids_[id_count_++] = basics_[i];
  }
}

void CfgEngine::removed_basics(bool partitions_read) {
  for (uint8_t i = 0; i < 3; i++) {
    uint64_t value = 0;
    out_.basics_known[i] = basics_given_[i] && known_value(basics_[i], &value);
    out_.basics[i] = static_cast<uint16_t>(value);
  }
  if (partitions_read) {
    const Result<TableReply> r = msg_parse_table_reply(ByteView(rx_, rx_len_));
    out_.partitions_known = r.ok() && r.value.values.size >= 1;
    out_.partitions = out_.partitions_known ? r.value.values[0] : 0;
  }
}

// remove_device (eng:1274-1305): what was there, so that it can be enrolled again, then the
// delete, checked by an empty record.
Task<Unit> CfgEngine::op_remove() {
  Result<Unit> got = co_await identify();
  if (!got.ok())
    co_return got.status;
  prep_mem_read(record_at_, kRecordSize);
  got = co_await retrying(true, kEngineMaxAttempts);
  if (!got.ok())
    co_return got.status;
  if (!take_mem()) {
    final_ = CfgCode::kInternal;
    co_return Status::kRefused;
  }
  if (record_empty())
    co_return Unit{};  // already empty: nothing is sent
  describe_removed();
  if (out_.kind == MapKind::kZone) {
    got = co_await read_ids(true, kReadMergeGap, kConfigSessionReadsPerJob);
    if (!got.ok())
      co_return got.status;
    prep_table_read(partition_table_, static_cast<uint16_t>(req_.number - 1), static_cast<uint16_t>(req_.number - 1));
    got = co_await retrying(false, kEngineMaxAttempts);
    if (!got.ok() && got.status != Status::kBusy)
      co_return got.status;
    removed_basics(got.ok());
    final_ = CfgCode::kOk;
  }
  got = co_await device_command(kStepDelete);
  if (!got.ok()) {
    out_.removed_any = out_.written;  // fixh (F4): the delete may have gone through
    co_return got.status;
  }
  out_.removed_any = true;
  for (uint8_t i = 0; i < 3; i++) {
    if (basics_given_[i])
      forget(basics_[i]);
  }
  co_return Unit{};
}

// The ids of one core table (zone type, location or chime of every zone).
void CfgEngine::collect_core_ids(uint8_t base) {
  id_count_ = 0;
  for (unsigned zone = 1; zone <= kPanelZones && id_count_ < kConfigBatch; zone++) {
    const Result<MapSetting> s = options_.map.by_name(kBasics[base], zone);
    if (s.ok() && !map_is_secret(s.value))
      ids_[id_count_++] = s.value.id;
  }
}

bool CfgEngine::all_read() const {
  for (uint8_t i = 0; i < id_count_; i++) {
    if (!id_done_[i])
      return false;
  }
  return true;
}

void CfgEngine::collect_scope_ids() {
  id_count_ = 0;
  if (out_.scope == CfgScope::kEntities) {
    for (uint8_t n = 0; n < options_.entity_count && n < kConfigEntityCap; n++) {
      Applies applies = Applies::kUnknown;
      const Result<MapSetting> s = cfg_resolve_key(options_.map, state_, options_.entity_keys[n], &applies);
      if (!s.ok() || map_is_secret(s.value) || applies != Applies::kYes)
        continue;  // a zone entity whose device is not known, or has no such setting, reads nothing
      bool dup = false;
      for (uint8_t i = 0; i < id_count_; i++)
        dup = dup || ids_[i] == s.value.id;
      if (!dup)
        ids_[id_count_++] = s.value.id;
    }
    return;
  }
  collect_device_ids();
}

// What is left for sessions after the B0 reads: what has no value yet first, so a cap never
// starves the same settings (mgr:1046-1053). The engine's own refresh reads only what has no
// value yet and leaves out what it has given up on (MG-46). True when anything is left.
bool CfgEngine::keep_for_sessions() {
  uint8_t keep = 0;
  for (uint8_t i = 0; i < id_count_; i++) {
    uint64_t v = 0;
    if (id_done_[i])
      continue;
    if (req_.automatic && (known_value(ids_[i], &v) || given_up(ids_[i])))
      continue;
    ids_[keep++] = ids_[i];
  }
  uint8_t front = 0;
  for (uint8_t i = 0; i < keep; i++) {
    uint64_t v = 0;
    if (!known_value(ids_[i], &v)) {
      const uint16_t t = ids_[front];
      ids_[front] = ids_[i];
      ids_[i] = t;
      front++;
    }
  }
  id_count_ = keep;
  return keep != 0;
}

// The automatic refresh's share of the login budget (T-M12): one pass an hour.
bool CfgEngine::user_share_spent(ms_t now) const {
  if (user_login_count_ < kConfigUserLoginsPerHour)
    return false;
  // The ring is full: the oldest entry is the one next to be written.
  return now - user_logins_[user_login_next_] < kConfigAutoSessionPeriodMs;
}

// fixh (F11): the state inside our own session, before its command. The grant checked S3;
// this stops on anything decoded since that is plainly not safe. Installer and downloading
// are what our own session looks like, and the state may have aged: neither stops it.
bool CfgEngine::session_unsafe(bool write) const {
  if (!state_.state_known())
    return true;
  if (write && state_.partitioned())
    return true;
  const PartitionState &p = state_.partition();
  if (p.siren || p.alarm != AlarmType::kNone)
    return true;
  switch (p.status) {
    case PartitionStatus::kDisarmed:
    case PartitionStatus::kInstaller:
    case PartitionStatus::kDownloading:
      return false;
    case PartitionStatus::kArmedHome:
    case PartitionStatus::kArmedAway:
    case PartitionStatus::kArmedHomeInstant:
    case PartitionStatus::kArmedAwayInstant:
      return write;
    case PartitionStatus::kUnknown:
    case PartitionStatus::kArmingHome:
    case PartitionStatus::kArmingAway:
    case PartitionStatus::kEntryDelay:
    case PartitionStatus::kEntryDelayInstant:
    case PartitionStatus::kUserTest:
      return true;
  }
  return true;
}

bool CfgEngine::auto_budget_free() const {
  return !auto_session_known_ || exec_.now() - auto_session_at_ >= kConfigAutoSessionPeriodMs;
}

void CfgEngine::count_pass(bool ok) {
  for (uint8_t i = 0; i < id_count_; i++) {
    if (id_done_[i])
      clear_failure(ids_[i]);
    else if (!ok)
      count_failure(ids_[i]);
  }
}

// async_refresh (mgr:1148-1221). The core is read by B0 only, and a busy B0 read fails it.
// Then the scope: session-less first, settings that need a session last, a few sessions at
// most, and for the engine's own refresh only inside its share of the login budget (G-K11).
Task<Unit> CfgEngine::op_refresh() {
  Result<Unit> got = co_await identify();
  if (!got.ok())
    co_return got.status;
  if (out_.scope == CfgScope::kCore || !core_known_ || exec_.now() - core_at_ >= kConfigCoreFreshMs) {
    for (step_ = 0; step_ < 3; step_++) {
      collect_core_ids(step_);
      got = co_await read_ids(false, kReadMergeGap, 0);
      if (!got.ok())
        co_return got.status;
      if (!all_read()) {
        final_ = CfgCode::kBusy;  // mgr-07: a busy B0 read fails the refresh
        co_return Status::kRefused;
      }
    }
    core_known_ = true;
    core_at_ = exec_.now();
  }
  if (out_.scope != CfgScope::kCore) {
    collect_scope_ids();
    got = co_await read_ids(false, kReadMergeGap, 0);
    if (!got.ok())
      co_return got.status;
    if (keep_for_sessions()) {
      if (req_.automatic && !auto_budget_free()) {
        out_.more = true;  // put off: the hourly budget of the automatic refresh
      } else {
        if (req_.automatic) {
          auto_session_known_ = true;
          auto_session_at_ = exec_.now();  // any attempt uses the budget, a failed one too
          stats_.auto_session_passes++;
        }
        got = co_await read_ids(true, kSessionMergeGap, req_.automatic ? kConfigAutoSessionReads : kConfigSessionReadsPerJob);
        if (req_.automatic)
          count_pass(got.ok());
        out_.more = out_.more || more_;
        if (!got.ok())
          co_return got.status;
      }
    }
  }
  zones_from_state();
  co_return Unit{};
}

}  // namespace vcore

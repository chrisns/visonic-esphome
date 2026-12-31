#include "va_home.h"

#ifdef USE_VISONIC_HOME

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/components/visonic_home/hm_canvas.h"
#include "esphome/components/visonic_home/hm_no_picture.h"
#include "va_ha.h"
#include "va_picture.h"
#include "vh_text.h"
#include "visonic_generated.h"
#include "visonic_secrets.h"  // the setup code and the page's password. Nothing here may log one

#ifdef USE_ESP32
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mdns.h>
#else
#include <arpa/inet.h>
#include <thread>
#endif

namespace esphome::visonic {

static const char *const TAG = "visonic.home";

using vcore::Command;
using vcore::CommandRequest;
using vcore::Origin;
using vcore::PanelWord;
using vcore::SensorKind;
using vhome::HomeCommand;
using vhome::HomeMode;
using vhome::HomeResult;
using vhome::HomeSensor;
using vhome::JsonReader;
using vhome::JsonWriter;

static constexpr uint32_t kCallMark = HaSurface::kDirectCall;
static constexpr uint32_t kIdentityKey = 0x56484D31;  // fixed numbers, as every record of this component
static constexpr uint32_t kKindsKey = 0x56484D32;
static constexpr uint8_t kKindsVersion = 1;

// The page's arguments, by name: what each is, and where it goes in Args.
static const char *const TEXTS[] = {"mode", "key", "value", "kind", "scope", "enrol_id", "zone_type", "location", "chime"};
enum : uint8_t { kMode, kKey, kValue, kKind, kScope, kEnrolId, kZoneType, kLocation, kChime };
static const char *const NUMBERS[] = {"zone", "number", "cursor", "detail", "job_id", "first", "frames"};
enum : uint8_t { kZone, kNumber, kCursor, kDetail, kJob, kFirst, kFrames };

static void *big_realloc(void *block, size_t size) {
#ifdef USE_ESP32
  return heap_caps_realloc_prefer(block, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
#else
  return std::realloc(block, size);
#endif
}

// The servers are 30 KB of buffers. With PSRAM they go there: internal memory is what TLS, Wi-Fi
// and a mobile connection need. They live as long as the board runs.
template<typename T, typename... A> static T *make_big(A &&...args) {
  void *room = big_realloc(nullptr, sizeof(T));
  return room == nullptr ? nullptr : new (room) T(std::forward<A>(args)...);
}

static uint64_t task_clock() {
#ifdef USE_ESP32
  return static_cast<uint64_t>(esp_timer_get_time() / 1000);
#else
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

static void give_way() {
#ifdef USE_ESP32
  vTaskDelay(1);
#endif
}

static HomeSensor sensor_of(uint8_t stored) {
  if (stored == 0)
    return HomeSensor::kNone;
  switch (static_cast<SensorKind>(stored - 1)) {
    case SensorKind::kMotion:
    case SensorKind::kCamera:
    // HomeKit has no sensor for glass, shock or sound: they are a movement that was noticed.
    case SensorKind::kGlassBreak:
    case SensorKind::kSound:
    case SensorKind::kShock:
      return HomeSensor::kMotion;
    case SensorKind::kSmoke:
      return HomeSensor::kSmoke;
    case SensorKind::kFlood:
      return HomeSensor::kLeak;
    // Nor one for gas. Carbon monoxide is the one that asks for the same: air, and get out.
    case SensorKind::kGas:
      return HomeSensor::kCarbonMonoxide;
    case SensorKind::kTemperature:
    case SensorKind::kRepeater:
      return HomeSensor::kNone;
    case SensorKind::kUnknown:
    case SensorKind::kMagnet:
    case SensorKind::kWired:
    case SensorKind::kShockContact:
      return HomeSensor::kContact;
  }
  return HomeSensor::kContact;
}

// ---------------------------------------------------------------------------- the loop thread

void HomeLink::setup(HaSurface *ha) {
  ha_ = ha;
  vhome::g_realloc = big_realloc;
  kinds_pref_ = global_preferences->make_preference<Kinds>(kKindsKey, true);
  for (size_t i = 0; i < kIdentityParts; i++)
    identity_pref_[i] = global_preferences->make_preference(part_size(i), kIdentityKey + 0x100 * static_cast<uint32_t>(i), true);
  // Read here and not in the task: ESPHome's preferences belong to this thread.
  loaded_ = new vhome::Identity{};
  for (size_t i = 0; i < kIdentityParts; i++)
    identity_good_ = identity_pref_[i].load(reinterpret_cast<uint8_t *>(loaded_) + i * kIdentityPart, part_size(i)) && (i == 0 || identity_good_);
  if (!kinds_pref_.load(&kinds_) || kinds_.version != kKindsVersion)
    kinds_ = Kinds{};
}

bool HomeLink::write_identity_() {
  const uint32_t started = micros();
  bool good = true;
  for (size_t i = 0; i < kIdentityParts; i++)
    good = good && identity_pref_[i].save(reinterpret_cast<const uint8_t *>(identity_) + i * kIdentityPart, part_size(i));
  good = good && global_preferences->sync();
  ESP_LOGD(TAG, "pairing record written in %u us", static_cast<unsigned>(micros() - started));
  return good;
}

void HomeLink::triggered(uint8_t zone, vcore::ms_t now) {
  if (zone >= 1 && zone <= vcore::kZoneSlots)
    triggered_at_[zone - 1] = now == 0 ? 1 : now;
}

// The panel's own list, once it has been read in this boot. The sensor types come with it.
void HomeLink::read_kinds_(vcore::ms_t) {
  const vcore::PanelModel &model = ha_->model();
  if (!model.view().zone_list_read)
    return;
  Kinds now{};
  now.version = kKindsVersion;
  const vcore::ZoneTableRecord &list = model.zone_list();
  for (unsigned zone = 1; zone <= ha_->options().slots && zone <= vcore::kZoneSlots; zone++) {
    if (list.shape(zone) == vcore::ZoneShape::kNotEnrolled)
      continue;
    const auto kind = static_cast<uint8_t>(static_cast<uint8_t>(model.zone(zone).sensor) + 1);
    const uint8_t before = kinds_.kind[zone - 1];
    // A type that is not known yet never replaces one that was.
    now.kind[zone - 1] = kind == 1 && before != 0 ? before : kind;
  }
  if (std::memcmp(&now, &kinds_, sizeof(now)) == 0)
    return;
  kinds_ = now;
  (void) kinds_pref_.save(&kinds_);  // reaches flash with ESPHome's next write, or before the next pairing record
  kinds_unwritten_ = true;
}

void HomeLink::build_(vcore::ms_t now) {
  const vcore::PanelModel &model = ha_->model();
  const vcore::PanelView &view = model.view();
  const Surface &surface = *ha_->surface();
  const vcore::CommandFlags &flags = ha_->flags();
  vhome::HomeState &s = state_;
  s = vhome::HomeState{};
  s.link = surface.link_on();
  s.fault = view.trouble_known && view.trouble;
  s.can_bypass = flags.home.bypass;
  s.can_capture = flags.home.capture && options_.home_pictures;
  switch (surface.alarm_state()) {
    case acp::kDisarmed: s.mode = HomeMode::kDisarmed; break;
    case acp::kArming:
      s.mode = HomeMode::kDisarmed;
      s.target = view.word == PanelWord::kArmingHome ? HomeMode::kStay : HomeMode::kAway;
      break;
    case acp::kArmedHome: armed_ = s.mode = HomeMode::kStay; break;
    case acp::kArmedAway: armed_ = s.mode = HomeMode::kAway; break;
    case acp::kPending: s.mode = armed_; break;  // the entry delay: still armed
    case acp::kTriggered: s.mode = HomeMode::kTriggered; break;
    default: break;
  }
  for (unsigned zone = 1; zone <= vcore::kZoneSlots; zone++) {
    const uint8_t kind = kinds_.kind[zone - 1];
    vhome::HomeZone &z = s.zones[zone - 1];
    z.sensor = sensor_of(kind);
    if (z.sensor == HomeSensor::kNone)
      continue;
    const vcore::ZoneView v = model.zone(zone);
    const vcore::ms_t at = triggered_at_[zone - 1];
    const bool seen = at != 0 && now - at < kMotionMs;
    z.camera = kind == static_cast<uint8_t>(SensorKind::kCamera) + 1;
    z.known = v.known;
    // Only a plain contact is known to report nothing but open and closed.
    const bool plain = kind == static_cast<uint8_t>(SensorKind::kMagnet) + 1 || kind == static_cast<uint8_t>(SensorKind::kWired) + 1;
    z.on = z.sensor == HomeSensor::kMotion ? seen : (v.open || (!plain && seen));
    z.active = !v.missing && !v.inactive;
    z.fault = v.trouble || v.missing || v.one_way;
    z.tamper = v.tamper;
    z.battery_low = v.battery_low;
    z.bypassed = v.bypassed;
    if (names_[zone - 1] != nullptr)
      std::snprintf(z.name, sizeof(z.name), "%s", names_[zone - 1]);
    else if (!model.zone_label(zone, z.name, sizeof(z.name)) || z.name[0] == '\0')
      std::snprintf(z.name, sizeof(z.name), "Zone %u", zone);
  }
  pending_.apply(&s, static_cast<uint32_t>(now));
  std::snprintf(last_, sizeof(last_), "%s", surface.last_command());
  restart_needed_ = surface.restart_needed();
}

// Each camera's newest picture, copied while the arena holds it. RAM only (S10, amended).
void HomeLink::copy_pictures_() {
  vcore::CaptureFiles *files = ha_->files();
  if (files == nullptr || (!options_.home_pictures && !options_.web_pictures))
    return;
  vcore::CaptureFile list[16];
  const size_t count = files->list(list, 16);
  for (size_t n = 0; n < count; n++) {
    const vcore::CaptureFile &f = list[n];
    if (f.type != vcore::CaptureFileType::kImage)
      continue;
    // The newest of this zone in the list, which is oldest first.
    bool newest = true;
    for (size_t m = n + 1; m < count; m++)
      newest = newest && (list[m].zone != f.zone || list[m].type != vcore::CaptureFileType::kImage);
    Picture *place = nullptr;
    for (Picture &p : pictures_) {
      if (p.zone == f.zone) {
        place = &p;
        break;
      }
      if (p.zone == 0 && place == nullptr)
        place = &p;
    }
    if (!newest || place == nullptr || place->in_use ||
        (place->zone == f.zone && place->capture_id == f.capture_id && place->index == f.index))
      continue;
    vcore::CaptureFile bytes{};
    if (!files->peek(f.capture_id, f.index, &bytes) || bytes.size == 0)
      continue;
    if (bytes.size > place->cap) {
      auto *grown = static_cast<uint8_t *>(big_realloc(place->data, bytes.size));
      if (grown == nullptr)
        continue;
      place->data = grown;
      place->cap = bytes.size;
    }
    std::memcpy(place->data, bytes.data, bytes.size);
    place->zone = f.zone;
    place->capture_id = f.capture_id;
    place->index = f.index;
    place->size = bytes.size;
    place->at = built_at_;
    place->unix_s = 0;
  }
  for (Picture &p : pictures_) {
    if (p.size == 0 || p.unix_s != 0)
      continue;
    // Later than the picture when the clock was set after it came.
    const vcore::WallTime wall = ha_->wall();
    if (wall.valid)
      p.unix_s = wall.unix_s - static_cast<int64_t>((built_at_ - p.at) / 1000);
  }
}

static HomeResult result_of(const char *error) {
  auto is = [error](const char *code) { return std::strncmp(error, code, std::strlen(code)) == 0; };
  if (is("gate_off") || is("denied"))
    return HomeResult::kRefused;
  if (is("busy") || is("queue_full"))
    return HomeResult::kBusy;
  return is("invalid") ? HomeResult::kInvalid : HomeResult::kNotReady;
}

// Loop thread. A refusal comes inside Surface's own call, with lock_ held by loop().
void HomeLink::answered(uint32_t call, bool ok, const char *error, const char *json, size_t length) {
  if (call == command_call_) {
    command_call_ = 0;
    if (!ok) {
      if (in_loop_)  // refused at once: the task is waiting to hear it
        result_ = result_of(error);
      pending_.failed(command_sent_, command_zone_);
    }
    return;
  }
  // The page's answer may come from inside do_web_ (lock_ held) or from a later pass.
  std::unique_lock<std::mutex> guard(lock_, std::defer_lock);
  if (!in_loop_)
    guard.lock();  // the task holds it only for copies
  if (call != web_call_ || web_status_ != 0)
    return;
  web_answer_.clear();
  if (ok) {
    web_answer_.write(json != nullptr && length != 0 ? json : "{}", json != nullptr && length != 0 ? length : 2);
    web_status_ = 200;
  } else {
    JsonWriter out(web_answer_);
    out.begin_object();
    out.kv("error", error);
    out.end_object();
    web_status_ = std::strncmp(error, "gate_off", 8) == 0 ? 403 : 422;
  }
}

void HomeLink::do_web_(vcore::ms_t now) {
  Surface &s = *ha_->surface();
  const uint32_t call = web_call_;
  const char *a = web_action_;
  auto is = [a](const char *name) { return std::strcmp(a, name) == 0; };
  auto refuse = [&](ErrorCode code) { this->answered(call, false, error_message(code), nullptr, 0); };
  auto command = [&](Command what, uint8_t frames = 0) {
    const int32_t asked = args_.number[kZone];
    const auto zone = static_cast<uint8_t>(asked < 0 || asked > vcore::kZoneSlots ? 0 : asked);
    pending_.overtaken(zone);
    s.act_command(call, CommandRequest{Origin::kWeb, what, zone, frames}, now);
  };
  if (is("arm")) {
    const bool home = std::strcmp(args_.text[kMode], "home") == 0;
    if (!home && std::strcmp(args_.text[kMode], "away") != 0) {
      refuse(ErrorCode::kInvalid);
      return;
    }
    command(home ? Command::kArmHome : Command::kArmAway);
  } else if (is("disarm")) {
    command(Command::kDisarm);
  } else if (is("mute")) {
    command(Command::kMute);
  } else if (is("set_bypass")) {
    command(args_.on ? Command::kBypassOn : Command::kBypassOff);
  } else if (is("request_capture")) {
    command(Command::kCaptureRequest, 1);
  } else if (is("status")) {
    s.act_status(call, now);
  } else if (is("zone_info")) {
    s.act_zone_info(call, args_.number[kFirst]);
  } else if (is("get_settings")) {
    s.act_get_settings(call, args_.text[kKind], args_.number[kNumber], args_.number[kCursor], args_.number[kDetail]);
  } else if (is("get_setting")) {
    s.act_get_setting(call, args_.text[kKey], now);
  } else if (is("refresh_start")) {
    s.act_refresh_start(call, true, args_.text[kScope], now);
  } else if (is("job_status")) {
    s.act_job_status(call, args_.number[kJob]);
  } else if (is("set_setting")) {
    if (!options_.web_write) {
      refuse(ErrorCode::kGateOff);
      return;
    }
    s.act_set_setting(call, true, args_.text[kKey], args_.text[kValue], now);
  } else if (is("enrol_start") || is("remove_start")) {
    if (!options_.web_enrol) {
      refuse(ErrorCode::kGateOff);
    } else if (a[0] == 'e') {
      s.act_enrol_start(call, true, args_.number[kZone], args_.text[kEnrolId], args_.text[kZoneType], args_.text[kLocation],
                        args_.text[kChime], "", now);
    } else {
      s.act_remove_start(call, true, args_.text[kKind], args_.number[kNumber], now);
    }
  } else {
    refuse(ErrorCode::kInvalid);
  }
}

void HomeLink::loop(vcore::ms_t now) {
  if (ha_ == nullptr || ha_->surface() == nullptr || !ha_->surface()->hold_ended())
    return;
  std::unique_lock<std::mutex> guard(lock_, std::try_to_lock);
  if (!guard.owns_lock())
    return;
  const bool asked = post_now_ != Post::kNone && !post_done_;
  if (now - built_at_ >= 100 || !ready_) {
    built_at_ = now;
    this->read_kinds_(now);
    this->build_(now);
    ready_ = true;
    // Home gets no list of accessories before this board has seen the real one, once. The page
    // does not wait: it is where somebody looks when the panel is not heard.
    // And not in the middle of the start, whose dialogue a write to flash would hold up.
    const vcore::PanelView &view = ha_->model().view();
    if (view.exclusive_held || view.own_session || view.word == PanelWord::kInstaller || view.word == PanelWord::kDownloading)
      settled_at_ = now;
    kinds_known_ = kinds_known_ || (kinds_.version == kKindsVersion && now - settled_at_ >= 5000);
  }
  if (now - pictures_at_ >= 500) {
    pictures_at_ = now;
    this->copy_pictures_();
  }
  if (asked) {
    bool done = true;
    in_loop_ = true;
    switch (post_now_) {
      case Post::kCommand: {
        static constexpr Command MAP[] = {Command::kArmHome, Command::kArmAway, Command::kDisarm, Command::kBypassOn, Command::kBypassOff, Command::kCaptureRequest};
        result_ = HomeResult::kOk;
        command_sent_ = command_;
        command_zone_ = zone_;
        pending_.taken(command_, zone_, static_cast<uint32_t>(now));
        command_call_ = kCallMark | 0x40000000 | (++next_call_ & 0x3FFFFFFF);
        ha_->surface()->act_command(command_call_,
                                    CommandRequest{Origin::kHome, MAP[static_cast<size_t>(command_)], zone_,
                                                   static_cast<uint8_t>(command_ == HomeCommand::kCapture ? 1 : 0)},
                                    now);
        this->build_(now);  // so that the answer to a read right after it is already right
        break;
      }
      case Post::kSave:
      {
        // A write to flash holds everything up for up to 80 ms: only while the panel's line is
        // quiet, never inside a session or a picture.
        const vcore::PanelView &view = ha_->model().view();
        if (save_since_ == 0)
          save_since_ = now;
        // A panel that never stops talking gets it after 3 s all the same.
        const bool quiet = !view.have_frame || now - view.last_frame_ms >= 300 || now - save_since_ >= 3000;
        done = !view.exclusive_held && !view.capture_active && quiet;
        if (done && kinds_unwritten_) {
          // Two records are two passes: this one now, the other when the line is quiet again.
          kinds_unwritten_ = false;
          (void) global_preferences->sync();
          done = false;
        }
        if (done) {
          saved_ = this->write_identity_();
          save_since_ = 0;
        }
        break;
      }
      case Post::kWeb:
        this->do_web_(now);
        break;
      case Post::kRestart:
        saved_ = ha_->surface()->safe_now();
        if (saved_)
          restart_at_ = now + 1000;  // the answer goes out first
        break;
      case Post::kNone:
        break;
    }
    in_loop_ = false;
    if (done) {
      post_done_ = true;
      done_.notify_all();
    }
  }
  if (restart_at_ != 0 && now >= restart_at_) {
    restart_at_ = 0;
    if (ha_->surface()->safe_now()) {
      ESP_LOGI(TAG, "restart, asked for on the page");
      App.safe_reboot();
    }
  }
  if (ready_ && !started_) {
    started_ = true;
#ifdef USE_ESP32
    // Low priority, on the other core from the loop where there are two.
    if (xTaskCreatePinnedToCore(task_, "visonic_home", 9216, this, 1, nullptr, portNUM_PROCESSORS > 1 ? 0 : tskNO_AFFINITY) != pdPASS) {
      started_ = false;
      ESP_LOGE(TAG, "no memory for the task");
    }
#else
    std::thread(task_, static_cast<void *>(this)).detach();
#endif
  }
}

void HomeLink::dump_config() {
  if (options_.home_port != 0)
    ESP_LOGCONFIG(TAG, "  Apple Home: port %u, setup code %s, pictures %s", options_.home_port,
                  visonic_generated::HOME_SETUP_CODE[0] != '\0' ? "set" : "NOT set", options_.home_pictures ? "allowed" : "off");
  if (options_.web_port != 0)
    ESP_LOGCONFIG(TAG, "  Page: port %u, password %s, settings %s, devices %s", options_.web_port,
                  visonic_generated::WEB_PASSWORD[0] != '\0' ? "set" : "NOT set", options_.web_write ? "can be changed" : "read only",
                  options_.web_enrol ? "can be changed" : "read only");
}

// ---------------------------------------------------------------------------- the task

bool HomeLink::post_(std::unique_lock<std::mutex> &guard, Post post, uint32_t wait_ms) {
  post_now_ = post;
  post_done_ = false;
  const bool done = done_.wait_for(guard, std::chrono::milliseconds(wait_ms), [this] { return post_done_; });
  post_now_ = Post::kNone;  // not taken in time: withdrawn, so that nothing happens later unasked
  return done;
}

void HomeLink::snapshot(vhome::HomeState *out) {
  std::lock_guard<std::mutex> guard(lock_);
  *out = state_;
  if (!options_.home_pictures) {
    for (vhome::HomeZone &z : out->zones)
      z.camera = false;
  }
}

HomeResult HomeLink::command(HomeCommand command, uint8_t zone) {
  std::unique_lock<std::mutex> guard(lock_);
  command_ = command;
  zone_ = zone;
  return this->post_(guard, Post::kCommand, 1500) ? result_ : HomeResult::kTimeout;
}

bool HomeLink::picture(uint8_t zone, const uint8_t **data, size_t *length) {
  std::lock_guard<std::mutex> guard(lock_);
  for (Picture &p : pictures_) {
    if (p.zone == zone && p.size != 0) {
      p.in_use = true;
      *data = p.data;
      *length = p.size;
      return true;
    }
  }
  return false;
}

void HomeLink::picture_done(uint8_t zone) {
  std::lock_guard<std::mutex> guard(lock_);
  for (Picture &p : pictures_) {
    if (p.zone == zone)
      p.in_use = false;
  }
}

// The picture and what is written on it: when it came, or its age while this board does not know
// the time. Nobody shall take an old picture for a live one.
uint32_t HomeLink::version(uint8_t zone) {
  std::lock_guard<std::mutex> guard(lock_);
  for (const Picture &p : pictures_) {
    if (p.zone == zone && p.size != 0) {
      const auto minutes = static_cast<uint32_t>((built_at_ - p.at) / 60000);
      return 1 + p.capture_id * 100003U + p.index * 1009U + (p.unix_s != 0 ? 997 : minutes < 60 ? minutes : 60 + minutes / 60);
    }
  }
  return 0;
}

bool HomeLink::draw(uint8_t zone, uint8_t *i420) {
  const uint8_t *data = nullptr;
  size_t length = 0;
  if (!this->picture(zone, &data, &length))
    return draw_jpeg(vhome::kNoPicture, vhome::kNoPictureBytes, nullptr, i420);
  uint64_t age = 0;
  int64_t unix_s = 0;
  {
    std::lock_guard<std::mutex> guard(lock_);
    for (const Picture &p : pictures_) {
      if (p.zone == zone) {
        age = built_at_ - p.at;
        unix_s = p.unix_s;
      }
    }
  }
  char text[24];
  if (unix_s != 0) {
    vhome::stamp_text(unix_s, text, sizeof(text));
  } else {
    vhome::age_text(age, text, sizeof(text));
  }
  const bool good = draw_jpeg(data, length, text, i420);
  this->picture_done(zone);
  return good;
}

void HomeLink::state_json_(vhome::Buffer *out) {
  static const char *const MODES[] = {"unknown", "disarmed", "stay", "away", "triggered"};
  static const char *const KINDS[] = {"", "contact", "motion", "smoke", "leak", "gas"};
  const vcore::CommandFlags::Direct &allow = ha_->flags().web;
  std::lock_guard<std::mutex> guard(lock_);
  JsonWriter j(*out);
  j.begin_object();
  j.kv("mode", state_.link ? MODES[static_cast<size_t>(state_.mode)] : "unknown");
  j.kv("target", MODES[static_cast<size_t>(state_.target)]);
  j.kb("link", state_.link);
  j.kb("trouble", state_.fault);
  j.kv("last", last_);
  j.kb("restart", restart_needed_);
  j.kv("version", visonic_generated::COMPONENT_VERSION);
  if (pairing_ != nullptr && options_.home_port != 0) {
    j.key("home");
    j.begin_object();
    j.kn("paired", static_cast<int64_t>(pairing_->count()));
    j.end_object();
  }
  j.key("allow");
  j.begin_object();
  j.kb("arm", allow.arm);
  j.kb("disarm", allow.disarm);
  j.kb("bypass", allow.bypass);
  j.kb("mute", allow.mute);
  j.kb("capture", allow.capture);
  j.kb("config", ha_->options().config_enabled);
  j.kb("config_write", options_.web_write);
  j.kb("enrol", options_.web_enrol);
  j.end_object();
  j.key("zones");
  j.begin_array();
  for (size_t i = 0; i < vhome::kHomeZones; i++) {
    const vhome::HomeZone &z = state_.zones[i];
    if (z.sensor == HomeSensor::kNone)
      continue;
    bool held = false;
    for (const Picture &p : pictures_)
      held = held || (p.zone == i + 1 && p.size != 0);
    j.begin_object();
    j.kn("zone", static_cast<int64_t>(i + 1));
    j.kv("name", z.name);
    j.kv("kind", KINDS[static_cast<size_t>(z.sensor)]);
    j.kb("known", z.known && state_.link);
    j.kb("on", z.on);
    j.kb("bypassed", z.bypassed);
    j.kb("battery_low", z.battery_low);
    j.kb("tamper", z.tamper);
    j.kb("fault", z.fault || !z.active);
    if (z.camera && options_.web_pictures) {
      j.kb("camera", true);
      j.kb("picture", held);
    }
    j.end_object();
  }
  j.end_array();
  j.end_object();
}

bool HomeLink::start(const char *action, const char *body, size_t length) {
  Args args{};
  args.number[kFirst] = 1;
  char text[48];
  JsonReader json(body, length, text, sizeof(text));
  bool good = length == 0 || json.next() == JsonReader::Token::kObject;
  JsonReader::Token t = length == 0 ? JsonReader::Token::kObjectEnd : good ? json.next() : JsonReader::Token::kError;
  for (; t == JsonReader::Token::kKey; t = json.next()) {
    int as_text = -1, as_number = -1;
    for (size_t i = 0; i < std::size(TEXTS); i++)
      as_text = std::strcmp(text, TEXTS[i]) == 0 ? static_cast<int>(i) : as_text;
    for (size_t i = 0; i < std::size(NUMBERS); i++)
      as_number = std::strcmp(text, NUMBERS[i]) == 0 ? static_cast<int>(i) : as_number;
    const bool on = std::strcmp(text, "bypass") == 0;
    const JsonReader::Token v = json.next();
    if (as_text >= 0 && v == JsonReader::Token::kString && std::strlen(text) < sizeof(args.text[0])) {
      std::snprintf(args.text[as_text], sizeof(args.text[0]), "%s", text);
    } else if (as_number >= 0 && v == JsonReader::Token::kNumber && json.number() >= INT32_MIN && json.number() <= INT32_MAX) {
      args.number[as_number] = static_cast<int32_t>(json.number());
    } else if (on && (v == JsonReader::Token::kTrue || v == JsonReader::Token::kFalse)) {
      args.on = v == JsonReader::Token::kTrue;
    } else {
      good = false;
      break;
    }
  }
  good = good && t == JsonReader::Token::kObjectEnd && std::strlen(action) < sizeof(web_action_);

  std::unique_lock<std::mutex> guard(lock_);
  if (web_call_ != 0)
    return false;
  web_call_ = kCallMark | (++next_call_ & 0x3FFFFFFF) | 1;
  web_status_ = 0;
  web_answer_.clear();
  auto answer = [this](int status, const char *what) {
    web_answer_.write(what, std::strlen(what));
    web_status_ = status;
  };
  if (!good) {
    answer(400, "{\"error\":\"that is not a request this board knows\"}");
  } else if (std::strcmp(action, "state") == 0) {
    guard.unlock();
    this->state_json_(&web_answer_);
    guard.lock();
    web_status_ = 200;
  } else if (std::strcmp(action, "forget_home") == 0) {
    guard.unlock();  // the pairing record is saved through the loop thread
    if (home_ != nullptr)
      home_->forget_all();
    guard.lock();
    answer(200, "{}");
  } else if (std::strcmp(action, "restart") == 0) {
    if (this->post_(guard, Post::kRestart, 1500) && saved_) {
      answer(200, "{}");
    } else {
      answer(422, "{\"error\":\"the panel is armed or busy: disarm it first\"}");
    }
  } else {
    std::snprintf(web_action_, sizeof(web_action_), "%s", action);
    args_ = args;
    if (!this->post_(guard, Post::kWeb, 1500) && web_status_ == 0)
      answer(503, "{\"error\":\"the board is busy, try again\"}");
  }
  return true;
}

int HomeLink::take(vhome::Buffer *answer) {
  std::lock_guard<std::mutex> guard(lock_);
  if (web_call_ == 0 || web_status_ == 0)
    return 0;
  const int status = web_status_;
  if (web_answer_.size() != 0)
    answer->write(web_answer_.data(), web_answer_.size());
  web_answer_.release();
  web_call_ = 0;
  web_status_ = 0;
  return status;
}

void HomeLink::cancel() {
  std::lock_guard<std::mutex> guard(lock_);
  web_call_ = 0;  // a later answer finds nobody
  web_status_ = 0;
  web_answer_.release();
}

// The task's first act, before any save. The loop thread has read the record by then.
bool HomeLink::load(vhome::Identity *out) {
  const bool good = identity_good_;
  if (good)
    *out = *loaded_;
  vhome::wipe(loaded_, sizeof(*loaded_));
  delete loaded_;
  loaded_ = nullptr;
  return good;
}

bool HomeLink::save(const vhome::Identity &identity) {
  std::unique_lock<std::mutex> guard(lock_);
  identity_ = &identity;
  saved_ = false;
  return this->post_(guard, Post::kSave, 15000) && saved_;
}

void HomeLink::fill(uint8_t *out, size_t length) { random_bytes(out, length); }

uint32_t HomeLink::address_() {
#ifdef USE_ESP32
  // Named, never "the default one": with LTE in the build that could be the modem.
  for (const char *key : {"WIFI_STA_DEF", "ETH_DEF"}) {
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(key);
    esp_netif_ip_info_t ip{};
    if (netif != nullptr && esp_netif_is_netif_up(netif) && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0)
      return ip.ip.addr;
  }
  return 0;
#else
  return htonl(INADDR_LOOPBACK);
#endif
}

void HomeLink::announce_(bool again) {
#ifdef USE_ESP32
  const vhome::Identity &id = pairing_->identity();
  char config[12], hash[9], mac[18];
  std::snprintf(config, sizeof(config), "%u", static_cast<unsigned>(id.config_number));
  std::snprintf(mac, sizeof(mac), "%s", pairing_->device_text());
  // The setup id goes with a QR code, which this board does not have: made from its own id.
  const char setup_id[5] = {mac[0], mac[1], mac[3], mac[4], '\0'};
  vhome::setup_hash(setup_id, mac, hash);
  mdns_txt_item_t txt[] = {{"c#", config}, {"ff", "0"}, {"id", mac}, {"md", "visonic-esphome"}, {"pv", "1.1"},
                           {"s#", "1"}, {"sf", pairing_->paired() ? "0" : "1"}, {"ci", "2"}, {"sh", hash}};
  if (!announced_)
    announced_ = mdns_service_add(options_.name, "_hap", "_tcp", options_.home_port, txt, std::size(txt)) == ESP_OK;
  else if (again)
    (void) mdns_service_txt_set("_hap", "_tcp", txt, std::size(txt));
#else
  (void) again;
  if (!announced_)
    ESP_LOGI(TAG, "Apple Home id %s on port %u", pairing_->device_text(), options_.home_port);
  announced_ = true;
#endif
}

void HomeLink::task_(void *self) {
  static_cast<HomeLink *>(self)->run_();  // comes back only when there was no memory
#ifdef USE_ESP32
  vTaskDelete(nullptr);
#endif
}

void HomeLink::run_() {
  vhome::NetLoop net;
  static char serial[18];
  {
    pairing_ = make_big<vhome::PairingManager>(static_cast<vhome::IdentityStore &>(*this), static_cast<vhome::Random &>(*this));
    if (pairing_ == nullptr) {
      ESP_LOGE(TAG, "no memory");
      return;
    }
    pairing_->begin(visonic_generated::HOME_SETUP_CODE, give_way);
    std::snprintf(serial, sizeof(serial), "%s", pairing_->device_text());
  }
  if (options_.web_port != 0) {
    web_ = make_big<vhome::WebServer>(static_cast<vhome::WebHost &>(*this), static_cast<vhome::Random &>(*this));
    if (web_ == nullptr || pairing_ == nullptr) {
      ESP_LOGE(TAG, "no memory for the page");
      return;
    }
    web_->begin(visonic_generated::WEB_PASSWORD, serial);
    net.add(*web_, options_.web_port);
  }
  uint64_t looked = 0;
  bool told = false, waiting = false;
  while (true) {
    const uint64_t now = task_clock();
    if (looked == 0 || now - looked >= 1000) {
      looked = now;
      if (options_.home_port != 0 && home_ == nullptr) {
        bool known;
        {
          std::lock_guard<std::mutex> guard(lock_);
          known = kinds_known_;
        }
        if (known) {
          home_ = make_big<vhome::HapServer>(*pairing_, static_cast<vhome::HomeHost &>(*this),
                                             vhome::AccessoryInfo{options_.name, "visonic-esphome", serial, "1.0.0"});
          if (home_ == nullptr)
            continue;
          if (options_.home_pictures) {
            camera_ = make_big<vhome::Camera>(static_cast<vhome::PictureSource &>(*this), static_cast<vhome::Random &>(*this));
            home_->set_camera(camera_);
          }
          net.stop();  // both ports open together, below
          net.add(*home_, options_.home_port);
        } else if (!waiting) {
          waiting = true;
          ESP_LOGI(TAG, "Apple Home waits until the panel's zones have been read once");
        }
      }
      const uint32_t address = this->address_();
      if (net.running() && address != bound_) {
        net.stop();
        if (camera_ != nullptr)
          camera_->set_address(0);
        ESP_LOGI(TAG, "the network changed: closed");
      }
      if (!net.running() && address != 0) {
        if (net.start(address)) {
          bound_ = address;
          ESP_LOGI(TAG, "serving %s", home_ == nullptr ? "the page" : (web_ == nullptr ? "Apple Home" : "Apple Home and the page"));
        } else if (!told) {
          told = true;
          ESP_LOGE(TAG, "a port cannot be opened, trying again every second");
        }
      }
      if (home_ != nullptr && net.running())
        this->announce_(pairing_->take_changed());
    }
    if (net.running()) {
      const bool playing = camera_ != nullptr && camera_->busy();
      net.run_once(task_clock, playing ? 10 : 50);
      if (camera_ != nullptr) {
        camera_->set_address(bound_);
        camera_->poll(task_clock());
      }
    } else {
      delay(200);
    }
    if (home_ != nullptr && home_->take_identify())
      ESP_LOGI(TAG, "Apple Home asked this board to show itself");
#ifdef USE_ESP32
    const uint32_t low = uxTaskGetStackHighWaterMark(nullptr);
    if (stack_low_ == 0 || low + 256 < stack_low_) {
      stack_low_ = low;
      ESP_LOGD(TAG, "stack never used: %u bytes", static_cast<unsigned>(low));
    }
#endif
  }
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HOME

#pragma once
// Apple Home and the board's own page (docs/apple-home.md), joined to the panel.
//
// Two threads meet here. The servers (components/visonic_home) run in a task of their own,
// because a pairing takes seconds of arithmetic and a slow phone may block a send. The panel
// belongs to the loop thread. Nothing of one is touched by the other: they share the members
// under `lock_`, and the loop thread never waits for it.
//
//   the loop    builds the picture of the panel 10 times a second, takes one posted request
//               at a time, gives it to the Surface (the same path, gates and jobs as an action
//               of Home Assistant, with an origin of its own), writes the pairing record, and
//               copies each camera's newest picture.
//   the task    serves both ports on the Wi-Fi or Ethernet address only, and announces itself.

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_HOME

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "esphome/components/visonic_core/vc_panel_model.h"
#include "esphome/components/visonic_home/hm_camera.h"
#include "esphome/components/visonic_home/hm_server.h"
#include "esphome/components/visonic_home/hm_web.h"
#include "esphome/core/preferences.h"

namespace esphome::visonic {

class HaSurface;

struct HomeOptions {
  const char *name = "";
  uint16_t home_port = 0;  // 0: no Apple Home in this build
  uint16_t web_port = 0;   // 0: no page
  bool home_pictures = false;
  bool web_pictures = false;
  bool web_write = false;
  bool web_enrol = false;
};

class HomeLink final : public vhome::HomeHost, public vhome::WebHost, public vhome::IdentityStore, public vhome::Random,
                       public vhome::PictureSource {
 public:
  void configure(const HomeOptions &options) { options_ = options; }
  // `name` is a string of the build (zones.names). It goes before the panel's own.
  void set_zone_name(uint8_t zone, const char *name) {
    if (zone >= 1 && zone <= vcore::kZoneSlots)
      names_[zone - 1] = name;
  }

  // ---- the loop thread
  void setup(HaSurface *ha);
  void loop(vcore::ms_t now);
  void dump_config();
  void triggered(uint8_t zone, vcore::ms_t now);
  void answered(uint32_t call, bool ok, const char *error, const char *json, size_t length);

  // ---- the task
  void snapshot(vhome::HomeState *out) override;
  vhome::HomeResult command(vhome::HomeCommand command, uint8_t zone) override;
  bool picture(uint8_t zone, const uint8_t **data, size_t *length) override;
  void picture_done(uint8_t zone) override;
  uint32_t version(uint8_t zone) override;
  bool draw(uint8_t zone, uint8_t *i420) override;
  bool start(const char *action, const char *body, size_t length) override;
  int take(vhome::Buffer *answer) override;
  void cancel() override;
  bool load(vhome::Identity *out) override;
  bool save(const vhome::Identity &identity) override;
  void fill(uint8_t *out, size_t length) override;

 private:
  static constexpr uint32_t kMotionMs = 30000;  // how long a trigger shows as motion
  static constexpr size_t kPictures = 16;       // camera zones whose picture is kept
  // Which sensor each zone has. Kept over a restart, so that Home finds the same accessories
  // before the panel has been read again. Home deletes the rooms and automations of one that
  // goes missing.
  struct Kinds {
    uint8_t version;
    uint8_t kind[vcore::kZoneSlots];  // SensorKind + 1. 0: no such zone
  };
  struct Picture {
    uint8_t zone = 0;
    uint32_t capture_id = 0;
    uint8_t index = 0;
    uint8_t *data = nullptr;
    uint32_t size = 0, cap = 0;
    vcore::ms_t at = 0;   // when it came
    int64_t unix_s = 0;   // the same in UTC, 0 while this board does not know the time
    bool in_use = false;  // the task is sending it
  };
  struct Args {
    char text[9][40];
    int32_t number[7];
    bool on;
  };
  enum class Post : uint8_t { kNone, kCommand, kSave, kWeb, kRestart };

  static void task_(void *self);
  void run_();
  void announce_(bool again);
  uint32_t address_();
  void state_json_(vhome::Buffer *out);
  bool post_(std::unique_lock<std::mutex> &guard, Post post, uint32_t wait_ms);
  void build_(vcore::ms_t now);
  void read_kinds_(vcore::ms_t now);
  void copy_pictures_();
  void do_web_(vcore::ms_t now);

  HomeOptions options_{};
  const char *names_[vcore::kZoneSlots]{};  // zones.names, nullptr: none given
  HaSurface *ha_{nullptr};

  // ---- the loop thread's own
  Kinds kinds_{};
  // One record, so that a power cut leaves the old one or the new one. The host platform (tests)
  // keeps no record above 255 bytes, so there it is cut up.
#ifdef USE_HOST
  static constexpr size_t kIdentityPart = 240;
#else
  static constexpr size_t kIdentityPart = sizeof(vhome::Identity);
#endif
  static constexpr size_t kIdentityParts = (sizeof(vhome::Identity) + kIdentityPart - 1) / kIdentityPart;
  static constexpr size_t part_size(size_t i) {
    return i + 1 < kIdentityParts ? kIdentityPart : sizeof(vhome::Identity) - i * kIdentityPart;
  }
  bool write_identity_();
  ESPPreferenceObject kinds_pref_, identity_pref_[kIdentityParts];
  vhome::Identity *loaded_{nullptr};
  bool identity_good_{false};
  vhome::HomePending pending_;
  vhome::HomeMode armed_{vhome::HomeMode::kAway};  // what the entry delay and the alarm came from
  vcore::ms_t triggered_at_[vcore::kZoneSlots]{};
  vcore::ms_t built_at_{0}, pictures_at_{0};
  uint32_t next_call_{0};
  uint32_t command_call_{0};  // the last command of Apple Home, until its answer
  vhome::HomeCommand command_sent_{};
  uint8_t command_zone_{0};
  bool started_{false};
  bool in_loop_{false};  // loop() holds lock_ and is carrying out what was posted
  vcore::ms_t restart_at_{0};
  vcore::ms_t settled_at_{0};
  bool kinds_unwritten_{false};
  vcore::ms_t save_since_{0};  // 0: no save waits

  // ---- shared, under lock_
  std::mutex lock_;
  std::condition_variable done_;
  bool ready_{false};        // state_ has been built once
  bool kinds_known_{false};  // the panel's zones have been read, in this boot or an earlier one
  vhome::HomeState state_;
  char last_[64]{};
  bool restart_needed_{false};
  Post post_now_{Post::kNone};
  bool post_done_{false};
  vhome::HomeCommand command_{};
  uint8_t zone_{0};
  vhome::HomeResult result_{};
  bool saved_{false};
  const vhome::Identity *identity_{nullptr};
  uint32_t web_call_{0};  // 0: nothing asked
  int web_status_{0};     // 0: not answered yet
  char web_action_[24]{};
  Args args_{};
  vhome::Buffer web_answer_{17000};
  Picture pictures_[kPictures];

  // ---- the task's own
  vhome::PairingManager *pairing_{nullptr};
  vhome::HapServer *home_{nullptr};
  vhome::Camera *camera_{nullptr};
  vhome::WebServer *web_{nullptr};
  uint32_t bound_{0};
  bool announced_{false};
  uint32_t stack_low_{0};
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HOME

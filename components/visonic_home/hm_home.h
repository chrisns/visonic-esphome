#pragma once
// The alarm as Apple Home sees it: a flat picture of the panel, the commands Home may give,
// and the interface to whoever holds the panel. Nothing here knows Visonic frames or ESPHome.

#include <cstddef>
#include <cstdint>

namespace vhome {

inline constexpr size_t kHomeZones = 64;

enum class HomeMode : uint8_t { kUnknown = 0, kDisarmed, kStay, kAway, kTriggered };

// What a zone is in Home. HomeKit has no glass, shock or gas sensor: the glue decides.
enum class HomeSensor : uint8_t { kNone = 0, kContact, kMotion, kSmoke, kLeak, kCarbonMonoxide };

struct HomeZone {
  HomeSensor sensor = HomeSensor::kNone;  // kNone: no accessory for this slot
  bool camera = false;
  bool known = false;  // the panel has told us its state
  bool on = false;     // open, motion, smoke...
  bool active = true;  // false: missing or inactive
  bool fault = false;
  bool tamper = false;
  bool battery_low = false;
  bool bypassed = false;
  char name[40] = "";
};

struct HomeState {
  bool link = false;  // the panel is heard. False: Home shows "No Response", never a stale state
  HomeMode mode = HomeMode::kUnknown;
  HomeMode target = HomeMode::kUnknown;  // where it is going: differs from `mode` in the exit delay
  bool fault = false;
  bool can_bypass = false;   // the build allows it: each zone gets a Bypass switch
  bool can_capture = false;  // the build allows it: each camera gets a Take picture switch
  HomeZone zones[kHomeZones];
};

enum class HomeCommand : uint8_t { kStay = 0, kAway, kDisarm, kBypassOn, kBypassOff, kCapture };
enum class HomeResult : uint8_t { kOk = 0, kRefused, kNotReady, kBusy, kInvalid, kTimeout };

class HomeHost {
 public:
  virtual void snapshot(HomeState *out) = 0;
  // Waits a short time for the panel side to take or refuse it. kOk: taken. What became of
  // it shows in later snapshots.
  virtual HomeResult command(HomeCommand command, uint8_t zone) = 0;
  // The newest picture of a camera zone, held until picture_done. False: none is held.
  virtual bool picture(uint8_t zone, const uint8_t **data, size_t *length) = 0;
  virtual void picture_done(uint8_t zone) = 0;

 protected:
  ~HomeHost() = default;
};

// Home expects what it asked for to show at once, and the panel takes a second or more to
// say so. This keeps a taken command in the picture until the panel agrees, refuses, or
// kPendingMs pass. It also gives `target` its value when the panel names none.
class HomePending {
 public:
  static constexpr uint32_t kPendingMs = 10000;
  void taken(HomeCommand command, uint8_t zone, uint32_t now);
  void failed(HomeCommand command, uint8_t zone);
  // Somebody else has asked since: what was asked here no longer counts. Zone 0: the arming.
  void overtaken(uint8_t zone);
  // `state` is what the panel says; target kUnknown means it does not say.
  void apply(HomeState *state, uint32_t now);

 private:
  HomeMode target_ = HomeMode::kUnknown;  // asked for
  HomeMode last_target_ = HomeMode::kDisarmed;
  uint32_t target_at_ = 0;
  uint8_t bypass_[kHomeZones] = {};  // 0: nothing asked, 1: off, 2: on
  uint32_t bypass_at_[kHomeZones] = {};
};

}  // namespace vhome

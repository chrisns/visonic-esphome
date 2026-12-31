#include "hm_home.h"

namespace vhome {

static HomeMode wanted(HomeCommand command) {
  switch (command) {
    case HomeCommand::kStay: return HomeMode::kStay;
    case HomeCommand::kAway: return HomeMode::kAway;
    case HomeCommand::kDisarm: return HomeMode::kDisarmed;
    case HomeCommand::kBypassOn:
    case HomeCommand::kBypassOff:
    case HomeCommand::kCapture: break;
  }
  return HomeMode::kUnknown;
}

void HomePending::taken(HomeCommand command, uint8_t zone, uint32_t now) {
  const HomeMode mode = wanted(command);
  if (mode != HomeMode::kUnknown) {
    target_ = mode;
    target_at_ = now;
  } else if (command != HomeCommand::kCapture && zone >= 1 && zone <= kHomeZones) {
    bypass_[zone - 1] = command == HomeCommand::kBypassOn ? 2 : 1;
    bypass_at_[zone - 1] = now;
  }
}

void HomePending::failed(HomeCommand command, uint8_t zone) {
  if (wanted(command) != HomeMode::kUnknown) {
    if (target_ == wanted(command))
      target_ = HomeMode::kUnknown;
  } else if (command != HomeCommand::kCapture && zone >= 1 && zone <= kHomeZones) {
    bypass_[zone - 1] = 0;
  }
}

void HomePending::overtaken(uint8_t zone) {
  if (zone == 0) {
    target_ = HomeMode::kUnknown;
  } else if (zone <= kHomeZones) {
    bypass_[zone - 1] = 0;
  }
}

void HomePending::apply(HomeState *state, uint32_t now) {
  if (state->target == HomeMode::kUnknown) {
    // An alarm or an entry delay does not change what was asked for.
    state->target = state->mode == HomeMode::kTriggered || state->mode == HomeMode::kUnknown ? last_target_ : state->mode;
  }
  if (target_ != HomeMode::kUnknown) {
    if (state->target == target_ || now - target_at_ >= kPendingMs) {
      target_ = HomeMode::kUnknown;
    } else {
      state->target = target_;
    }
  }
  if (target_ == HomeMode::kUnknown)
    last_target_ = state->target;
  for (size_t i = 0; i < kHomeZones; i++) {
    if (bypass_[i] == 0)
      continue;
    const bool want = bypass_[i] == 2;
    if (state->zones[i].bypassed == want || now - bypass_at_[i] >= kPendingMs) {
      bypass_[i] = 0;
    } else {
      state->zones[i].bypassed = want;
    }
  }
}

}  // namespace vhome

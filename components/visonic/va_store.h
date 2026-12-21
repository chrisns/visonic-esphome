#pragma once
// vcore::Store over ESPHome preferences (NVS on esp32, a file on host).
//
// What ESPHome gives, and what the core's record layer (vc_store.h) therefore adds itself:
//   * a value comes back only when its stored length equals the requested length;
//   * "not there" is all a failed read says. On esp32 that covers a record NVS dropped
//     because its own check failed, and a store that could not be opened. The core cannot
//     tell those from "never written" by this record alone, which is why the login budget
//     has a mark beside it (vc_records.h);
//   * the backend checks nothing, so version and checksum are inside the record;
//   * a write is staged in RAM and reaches flash only in sync().
// Keys are the core's fixed numbers. No key is derived from an entity name.
//
// sync() on esp32 writes flash on the loop thread and can take tens of milliseconds.
// Callers sync at a quiet moment, never inside a panel session or an image stream.

#include "esphome/components/visonic_core/vc_ports.h"
#include "esphome/core/preferences.h"

namespace esphome::visonic {

class PrefStore final : public vcore::Store {
 public:
  vcore::Status read(uint32_t key, uint8_t *out, size_t len) override;
  vcore::Status write(uint32_t key, const uint8_t *data, size_t len) override;
  vcore::Status sync() override;

 private:
  // One slot for each (key, length) pair the core asks for. The core has six records
  // today (vc_store.h, RecordId). A pair that finds no slot is refused with kFailed and
  // logged once: the table must grow with the list of records, and never silently.
  static constexpr size_t MAX_RECORDS = 12;
  struct Slot {
    uint32_t key;
    size_t len;
    ESPPreferenceObject object;
    bool used;
  };
  // The preference object for (key, len), made on first use. nullptr when the table is full.
  ESPPreferenceObject *object_(uint32_t key, size_t len);

  Slot slots_[MAX_RECORDS]{};
  bool full_reported_{false};
};

}  // namespace esphome::visonic

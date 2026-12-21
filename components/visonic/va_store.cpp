#include "va_store.h"

#include "esphome/core/log.h"

namespace esphome::visonic {

ESPPreferenceObject *PrefStore::object_(uint32_t key, size_t len) {
  for (Slot &slot : this->slots_) {
    if (slot.used && slot.key == key && slot.len == len)
      return &slot.object;
  }
  for (Slot &slot : this->slots_) {
    if (slot.used)
      continue;
    slot.used = true;
    slot.key = key;
    slot.len = len;
    slot.object = global_preferences->make_preference(len, key, true);  // true: flash, not RTC memory
    return &slot.object;
  }
  if (!this->full_reported_) {
    this->full_reported_ = true;
    ESP_LOGE("visonic.store", "no slot left for record key %08x of %u bytes: MAX_RECORDS (%u) is too small", (unsigned) key,
             (unsigned) len, (unsigned) MAX_RECORDS);
  }
  return nullptr;
}

vcore::Status PrefStore::read(uint32_t key, uint8_t *out, size_t len) {
  if (len == 0 || len > vcore::Store::kMaxBytes)
    return vcore::Status::kBadArgument;
  ESPPreferenceObject *object = this->object_(key, len);
  if (object == nullptr)
    return vcore::Status::kFailed;
  // load() is false for "never written" and for "written with another length" alike.
  return object->load(out, len) ? vcore::Status::kOk : vcore::Status::kBlank;
}

vcore::Status PrefStore::write(uint32_t key, const uint8_t *data, size_t len) {
  if (len == 0 || len > vcore::Store::kMaxBytes)
    return vcore::Status::kBadArgument;
  ESPPreferenceObject *object = this->object_(key, len);
  if (object == nullptr)
    return vcore::Status::kFailed;
  return object->save(data, len) ? vcore::Status::kOk : vcore::Status::kFailed;
}

vcore::Status PrefStore::sync() { return global_preferences->sync() ? vcore::Status::kOk : vcore::Status::kFailed; }

}  // namespace esphome::visonic

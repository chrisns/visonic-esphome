#include "vc_store.h"

namespace vcore {

namespace {

constexpr uint8_t kMagic = 0xA7;

uint16_t record_crc(uint32_t key, const uint8_t *record, size_t covered) {
  const uint8_t key_bytes[4] = {static_cast<uint8_t>(key), static_cast<uint8_t>(key >> 8),
                                static_cast<uint8_t>(key >> 16), static_cast<uint8_t>(key >> 24)};
  return crc16(ByteView(record, covered), crc16(ByteView(key_bytes, sizeof(key_bytes))));
}

}  // namespace

uint16_t crc16(ByteView bytes, uint16_t crc) {
  for (size_t i = 0; i < bytes.size; i++) {
    crc = static_cast<uint16_t>(crc ^ (static_cast<uint16_t>(bytes[i]) << 8));
    for (int bit = 0; bit < 8; bit++)
      crc = static_cast<uint16_t>((crc & 0x8000) != 0 ? (crc << 1) ^ 0x1021 : crc << 1);
  }
  return crc;
}

Status load_record(Store &store, const RecordSpec &spec, uint8_t *out, uint8_t *version) {
  if (spec.size > kMaxRecordPayload || spec.version == 0)
    return Status::kBadArgument;
  const uint32_t key = store_key(spec.id);
  const size_t total = spec.size + kRecordOverhead;
  uint8_t record[Store::kMaxBytes];
  const Status read = store.read(key, record, total);
  if (read == Status::kBlank)
    return Status::kBlank;
  if (read != Status::kOk)
    return Status::kCorrupt;  // the backend failed: treat what is there as unusable
  const uint16_t stored_crc = static_cast<uint16_t>(record[total - 2] | (record[total - 1] << 8));
  if (record[0] != kMagic || record[2] != spec.size || record[1] == 0 ||
      stored_crc != record_crc(key, record, total - 2))
    return Status::kCorrupt;
  if (record[1] > spec.version)
    return Status::kCorrupt;  // written by newer firmware: this one cannot know the layout
  if (version != nullptr)
    *version = record[1];
  std::memcpy(out, record + 3, spec.size);
  return record[1] == spec.version ? Status::kOk : Status::kOldVersion;
}

Status save_record(Store &store, const RecordSpec &spec, const uint8_t *payload) {
  if (spec.size > kMaxRecordPayload || spec.version == 0)
    return Status::kBadArgument;
  const uint32_t key = store_key(spec.id);
  const size_t total = spec.size + kRecordOverhead;
  uint8_t record[Store::kMaxBytes];
  record[0] = kMagic;
  record[1] = spec.version;
  record[2] = spec.size;
  std::memcpy(record + 3, payload, spec.size);
  const uint16_t crc = record_crc(key, record, total - 2);
  record[total - 2] = static_cast<uint8_t>(crc);
  record[total - 1] = static_cast<uint8_t>(crc >> 8);
  const Status written = store.write(key, record, total);
  if (written != Status::kOk)
    return written;
  return store.sync();
}

}  // namespace vcore

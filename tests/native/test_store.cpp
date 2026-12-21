// Records over the raw Store: every state a read can end in, and what the firmware runs
// on in each. The two record types below stand for the two the product will have. The real
// ones arrive with the packages that own them.
#include <cstring>

#include "vc_selftest.h"
#include "vc_store.h"
#include "vt.h"
#include "vt_rig.h"
#include "vt_stubs.h"

using namespace vcore;

namespace {

// Stands for the allow flags: anything but a sound record of this version means "all off".
struct AllowLike {
  uint8_t cloud_arm;
  uint8_t cloud_write;
  uint8_t ha_arm;
  uint8_t ha_disarm;
  static constexpr RecordSpec kSpec{static_cast<RecordId>(0x70), 2, 4};
  static AllowLike fallback(Status) { return AllowLike{0, 0, 0, 0}; }
};

// Stands for the enrolment set: "we do not know" is a different answer from "no zones".
struct EnrolLike {
  uint8_t known;  // 1: the set below is what the panel has. 0: nobody knows yet
  uint8_t zones[8];
  static constexpr RecordSpec kSpec{static_cast<RecordId>(0x71), 1, 9};
  static EnrolLike fallback(Status) { return EnrolLike{0, {0, 0, 0, 0, 0, 0, 0, 0}}; }
};

static_assert(StoreRecord<AllowLike> && StoreRecord<EnrolLike> && StoreRecord<SelfTest::BootRecord>);

// These must not be usable as records: the compiler refuses load<> and save<> for them.
struct NoFallback {
  uint8_t value;
  static constexpr RecordSpec kSpec{static_cast<RecordId>(0x72), 1, 1};
};
struct Padded {
  uint8_t small;
  uint32_t big;  // three bytes of padding before this
  static constexpr RecordSpec kSpec{static_cast<RecordId>(0x73), 1, 8};
  static Padded fallback(Status) { return Padded{0, 0}; }
};
static_assert(!StoreRecord<NoFallback>, "a record type must state its default");
static_assert(!StoreRecord<Padded>, "a record type must have no padding");
static_assert(!StoreRecord<uint32_t>, "a record type must have a spec");
static_assert(NoFallback::kSpec.size == 1 && Padded::kSpec.size == 8);  // the specs themselves are fine

constexpr uint32_t kAllowKey = store_key(AllowLike::kSpec.id);
constexpr uint32_t kEnrolKey = store_key(EnrolLike::kSpec.id);

bool all_off(const AllowLike &flags) {
  return flags.cloud_arm == 0 && flags.cloud_write == 0 && flags.ha_arm == 0 && flags.ha_disarm == 0;
}

}  // namespace

VT_TEST(store_keys_are_fixed_numbers) {
  VT_CHECK(store_key(RecordId::kSelfTest) == 0x56434F01u);
  VT_CHECK(kAllowKey == 0x56434F70u && kEnrolKey == 0x56434F71u);
  VT_CHECK(kMaxRecordPayload == 250 && kRecordOverhead == 5);
}

VT_TEST(crc16_matches_the_published_check_value) {
  const uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  VT_CHECK(crc16(ByteView(digits, 9)) == 0x29B1);  // CRC-16/CCITT-FALSE
  VT_CHECK(crc16(ByteView()) == 0xFFFF);
  VT_CHECK(crc16(ByteView(digits + 4, 5), crc16(ByteView(digits, 4))) == 0x29B1);  // it continues
}

VT_TEST(a_blank_store_gives_the_stated_default) {
  vt::MemStore store;
  const Loaded<AllowLike> flags = load<AllowLike>(store);
  VT_CHECK(flags.state == Status::kBlank && !flags.stored() && all_off(flags.value));  // fail closed
  const Loaded<EnrolLike> zones = load<EnrolLike>(store);
  VT_CHECK(zones.state == Status::kBlank && zones.value.known == 0);  // unknown, not "no zones"
}

VT_TEST(a_saved_record_reads_back_and_is_synced) {
  vt::MemStore store;
  VT_CHECK(save(store, AllowLike{1, 0, 1, 0}) == Status::kOk);
  VT_CHECK(store.writes == 1 && store.syncs == 1);  // save() syncs by itself
  VT_CHECK(store.stored_len(kAllowKey) == 4 + kRecordOverhead);
  const Loaded<AllowLike> flags = load<AllowLike>(store);
  VT_CHECK(flags.stored() && flags.value.cloud_arm == 1 && flags.value.cloud_write == 0 && flags.value.ha_arm == 1);
  store.crash();  // synced, so a power loss changes nothing
  VT_CHECK(load<AllowLike>(store).stored());

  EnrolLike set{1, {1, 2, 3, 0, 0, 0, 0, 30}};
  VT_CHECK(save(store, set) == Status::kOk);
  const Loaded<EnrolLike> zones = load<EnrolLike>(store);
  VT_CHECK(zones.stored() && zones.value.known == 1 && zones.value.zones[7] == 30);
  VT_CHECK(load<AllowLike>(store).stored());  // records do not disturb each other
}

VT_TEST(nothing_is_durable_before_sync) {
  vt::MemStore store;
  VT_CHECK(save(store, AllowLike{1, 1, 1, 1}) == Status::kOk);
  store.fail_sync = true;
  VT_CHECK(save(store, AllowLike{0, 0, 0, 1}) == Status::kFailed);  // the caller is told
  store.crash();
  const Loaded<AllowLike> flags = load<AllowLike>(store);
  VT_CHECK(flags.stored() && flags.value.cloud_arm == 1);  // the last synced record is what survived
  store.fail_sync = false;
  store.fail_write = true;
  VT_CHECK(save(store, AllowLike{0, 0, 0, 0}) == Status::kFailed);
}

VT_TEST(every_kind_of_damage_reads_as_corrupt_and_gives_the_default) {
  const size_t total = 4 + kRecordOverhead;
  for (size_t offset = 0; offset < total; offset++) {  // one flipped bit anywhere: header, payload or checksum
    vt::MemStore store;
    VT_CHECK(save(store, AllowLike{1, 1, 1, 1}) == Status::kOk);
    VT_CHECK(store.flip_bit(kAllowKey, offset, 0x10));
    const Loaded<AllowLike> flags = load<AllowLike>(store);
    VT_CHECK(flags.state == Status::kCorrupt && all_off(flags.value));
  }
  {
    vt::MemStore store;  // garbage of the right length
    uint8_t junk[4 + kRecordOverhead];
    std::memset(junk, 0xFF, sizeof(junk));
    VT_CHECK(store.plant(kAllowKey, ByteView(junk, sizeof(junk))));
    VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt);
    std::memset(junk, 0x00, sizeof(junk));
    VT_CHECK(store.plant(kAllowKey, ByteView(junk, sizeof(junk))));
    VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt);
  }
  {
    vt::MemStore store;  // the backend itself fails
    VT_CHECK(save(store, AllowLike{1, 1, 1, 1}) == Status::kOk);
    store.fail_read = true;
    const Loaded<AllowLike> flags = load<AllowLike>(store);
    VT_CHECK(flags.state == Status::kCorrupt && all_off(flags.value));
  }
  {
    vt::MemStore store;  // corrupt enrolment: still "unknown", never "hide every zone"
    VT_CHECK(save(store, EnrolLike{1, {1, 2, 3, 4, 5, 6, 7, 8}}) == Status::kOk);
    VT_CHECK(store.flip_bit(kEnrolKey, 5, 0x01));
    const Loaded<EnrolLike> zones = load<EnrolLike>(store);
    VT_CHECK(zones.state == Status::kCorrupt && zones.value.known == 0);
  }
}

VT_TEST(a_record_of_another_length_reads_as_blank) {
  // ESPHome preferences return nothing when the stored length differs from the asked one.
  vt::MemStore store;
  VT_CHECK(save(store, AllowLike{1, 1, 1, 1}) == Status::kOk);
  VT_CHECK(store.truncate(kAllowKey, 6));
  const Loaded<AllowLike> flags = load<AllowLike>(store);
  VT_CHECK(flags.state == Status::kBlank && all_off(flags.value));
  VT_CHECK(store.erase(kAllowKey));
  VT_CHECK(load<AllowLike>(store).state == Status::kBlank);
}

VT_TEST(an_older_version_is_recognised_and_a_newer_one_is_refused) {
  vt::MemStore store;
  const RecordSpec old_spec{AllowLike::kSpec.id, 1, 4};  // version 1 of the same key and size
  const uint8_t old_payload[4] = {1, 1, 0, 0};
  VT_CHECK(save_record(store, old_spec, old_payload) == Status::kOk);
  const Loaded<AllowLike> flags = load<AllowLike>(store);
  VT_CHECK(flags.state == Status::kOldVersion && all_off(flags.value));  // the default until someone migrates
  uint8_t raw[4] = {9, 9, 9, 9};
  uint8_t version = 0;
  VT_CHECK(load_record(store, AllowLike::kSpec, raw, &version) == Status::kOldVersion);
  VT_CHECK(version == 1 && std::memcmp(raw, old_payload, 4) == 0);  // the old bytes are there to migrate from

  const RecordSpec newer{AllowLike::kSpec.id, 3, 4};
  VT_CHECK(save_record(store, newer, old_payload) == Status::kOk);
  VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt);  // written by firmware newer than this
  VT_CHECK(load_record(store, AllowLike::kSpec, raw, nullptr) == Status::kCorrupt);
}

VT_TEST(a_record_copied_under_another_key_does_not_pass) {
  vt::MemStore store;
  VT_CHECK(save(store, AllowLike{1, 1, 1, 1}) == Status::kOk);
  const RecordSpec elsewhere{static_cast<RecordId>(0x75), 2, 4};
  VT_CHECK(store.copy(kAllowKey, store_key(elsewhere.id)));
  uint8_t raw[4];
  VT_CHECK(load_record(store, elsewhere, raw, nullptr) == Status::kCorrupt);
}

VT_TEST(record_size_limits) {
  vt::MemStore store;
  uint8_t payload[251];
  std::memset(payload, 0x5A, sizeof(payload));
  const RecordSpec largest{static_cast<RecordId>(0x76), 1, 250};
  VT_CHECK(save_record(store, largest, payload) == Status::kOk);
  VT_CHECK(store.stored_len(store_key(largest.id)) == 255);
  uint8_t back[250];
  VT_CHECK(load_record(store, largest, back, nullptr) == Status::kOk && std::memcmp(back, payload, 250) == 0);
  const RecordSpec too_large{static_cast<RecordId>(0x77), 1, 251};
  VT_CHECK(save_record(store, too_large, payload) == Status::kBadArgument);
  VT_CHECK(load_record(store, too_large, payload, nullptr) == Status::kBadArgument);
  const RecordSpec no_version{static_cast<RecordId>(0x78), 0, 4};
  VT_CHECK(save_record(store, no_version, payload) == Status::kBadArgument);
}

VT_TEST(the_boot_counter_survives_restarts_and_restarts_from_damage) {
  vt::Rig rig;
  Status was = Status::kOk;
  Result<uint32_t> boots = rig.core.self_test().count_boot(&was);
  VT_CHECK(boots.ok() && boots.value == 1 && was == Status::kBlank);
  boots = rig.core.self_test().count_boot(&was);
  VT_CHECK(boots.ok() && boots.value == 2 && was == Status::kOk);
  rig.store.crash();
  boots = rig.core.self_test().count_boot(&was);
  VT_CHECK(boots.value == 3 && was == Status::kOk);
  VT_CHECK(rig.store.flip_bit(store_key(RecordId::kSelfTest), 4, 0x80));
  boots = rig.core.self_test().count_boot(&was);
  VT_CHECK(boots.ok() && boots.value == 1 && was == Status::kCorrupt);
  rig.store.fail_sync = true;
  boots = rig.core.self_test().count_boot(nullptr);
  VT_CHECK(boots.status == Status::kFailed);
}

namespace {

// A record as save_record lays it out, with a checksum that is right for whatever the
// header says. So only the header check under test can refuse it.
size_t forge(uint32_t key, uint8_t magic, uint8_t version, uint8_t length_byte, ByteView payload, uint8_t *out) {
  out[0] = magic;
  out[1] = version;
  out[2] = length_byte;
  std::memcpy(out + 3, payload.data, payload.size);
  const uint8_t key_bytes[4] = {static_cast<uint8_t>(key), static_cast<uint8_t>(key >> 8),
                                static_cast<uint8_t>(key >> 16), static_cast<uint8_t>(key >> 24)};
  const uint16_t crc = crc16(ByteView(out, payload.size + 3), crc16(ByteView(key_bytes, sizeof(key_bytes))));
  out[payload.size + 3] = static_cast<uint8_t>(crc);
  out[payload.size + 4] = static_cast<uint8_t>(crc >> 8);
  return payload.size + 5;
}

}  // namespace

VT_TEST(a_record_with_a_sound_checksum_is_still_refused_for_each_bad_header_byte) {
  vt::MemStore store;
  const uint32_t key = store_key(AllowLike::kSpec.id);
  const uint8_t payload[4] = {1, 1, 1, 1};  // every flag on: what a wrongly accepted record would turn on
  uint8_t record[16];
  uint8_t raw[4];
  // The control: the forged record is one the reader takes.
  size_t size = forge(key, 0xA7, AllowLike::kSpec.version, 4, ByteView(payload, 4), record);
  VT_CHECK(store.plant(key, ByteView(record, size)));
  VT_CHECK(load<AllowLike>(store).state == Status::kOk && load<AllowLike>(store).value.cloud_arm == 1);
  // Version 0 is no version: save_record never writes it.
  size = forge(key, 0xA7, 0, 4, ByteView(payload, 4), record);
  VT_CHECK(store.plant(key, ByteView(record, size)));
  VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt && all_off(load<AllowLike>(store).value));
  VT_CHECK(load_record(store, AllowLike::kSpec, raw, nullptr) == Status::kCorrupt);
  // A length byte that is not the size of the payload.
  for (const uint8_t length_byte : {uint8_t{3}, uint8_t{5}, uint8_t{0}, uint8_t{255}}) {
    size = forge(key, 0xA7, AllowLike::kSpec.version, length_byte, ByteView(payload, 4), record);
    VT_CHECK(store.plant(key, ByteView(record, size)));
    VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt && all_off(load<AllowLike>(store).value));
  }
  // A wrong first byte.
  size = forge(key, 0xA6, AllowLike::kSpec.version, 4, ByteView(payload, 4), record);
  VT_CHECK(store.plant(key, ByteView(record, size)));
  VT_CHECK(load<AllowLike>(store).state == Status::kCorrupt);
}

// The four store records (vc_records.h): ids, sizes and versions that are fixed for life,
// and what the firmware runs on when a record is blank, damaged, of another version or
// could not be saved.
#include <cstring>

#include "vc_records.h"
#include "vc_store.h"
#include "vt.h"
#include "vt_stubs.h"

using namespace vcore;

namespace {

constexpr uint32_t kZoneKey = store_key(RecordId::kZoneTable);
constexpr uint32_t kMsgKey = store_key(RecordId::kMsgId);
constexpr uint32_t kBaudKey = store_key(RecordId::kBaud);
constexpr uint32_t kBudgetKey = store_key(RecordId::kLoginBudget);

unsigned shown_slots(const ZoneTableRecord &table) {
  unsigned count = 0;
  for (unsigned zone = 1; zone <= kZoneSlots; zone++)
    count += table.shown(zone) ? 1 : 0;
  return count;
}

// A sound record of this id whose version byte says `version`, as other firmware would have left it.
template<typename R> void plant_version(vt::MemStore &store, const R &value, uint8_t version) {
  uint8_t payload[sizeof(R)];
  std::memcpy(payload, &value, sizeof(R));
  const RecordSpec spec{R::kSpec.id, version, R::kSpec.size};
  VT_CHECK(save_record(store, spec, payload) == Status::kOk);
}

}  // namespace

VT_TEST(the_four_records_have_their_ids_sizes_and_versions_for_life) {
  // These numbers are storage keys and stored sizes. A change here orphans what devices hold.
  VT_CHECK(static_cast<int>(RecordId::kSelfTest) == 1 && static_cast<int>(RecordId::kZoneTable) == 2);
  VT_CHECK(static_cast<int>(RecordId::kMsgId) == 3 && static_cast<int>(RecordId::kBaud) == 4);
  VT_CHECK(static_cast<int>(RecordId::kLoginBudget) == 5);
  VT_CHECK(kZoneKey == 0x56434F02u && kMsgKey == 0x56434F03u && kBaudKey == 0x56434F04u && kBudgetKey == 0x56434F05u);
  // The mark that stands beside the login budget: RecordId 6, one byte, for life as well.
  VT_CHECK(store_key(RecordId::kStoreMark) == 0x56434F06u && StoreMarkRecord::kSpec.size == 1 &&
           StoreMarkRecord::kSpec.version == 1 && sizeof(StoreMarkRecord) == 1);
  VT_CHECK(ZoneTableRecord::kSpec.size == 64 && sizeof(ZoneTableRecord) == 64 && ZoneTableRecord::kSpec.version == 1);
  VT_CHECK(MsgIdRecord::kSpec.size == 2 && sizeof(MsgIdRecord) == 2 && MsgIdRecord::kSpec.version == 1);
  VT_CHECK(BaudRecord::kSpec.size == 1 && sizeof(BaudRecord) == 1 && BaudRecord::kSpec.version == 1);
  VT_CHECK(LoginBudgetRecord::kSpec.size == 1 && sizeof(LoginBudgetRecord) == 1 && LoginBudgetRecord::kSpec.version == 1);
  // The shape numbers are stored too.
  VT_CHECK(static_cast<int>(ZoneShape::kNotEnrolled) == 0 && static_cast<int>(ZoneShape::kContact) == 1 &&
           static_cast<int>(ZoneShape::kTrigger) == 2 && static_cast<int>(ZoneShape::kContactTrigger) == 3 &&
           static_cast<int>(ZoneShape::kNone) == 4 && static_cast<int>(ZoneShape::kUnknown) == 5);
}

VT_TEST(a_blank_zone_table_hides_no_zone) {
  vt::MemStore store;
  const Loaded<ZoneTableRecord> loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.state == Status::kBlank && !loaded.stored() && record_was_reset(loaded.state));
  // Every slot is shown, as "unknown". Hiding them would make Home Assistant delete the entities.
  VT_CHECK(shown_slots(loaded.value) == kZoneSlots);
  for (unsigned zone = 1; zone <= kZoneSlots; zone++)
    VT_CHECK(loaded.value.shape(zone) == ZoneShape::kUnknown);
}

VT_TEST(a_zone_table_round_trips_and_a_damaged_one_hides_no_zone) {
  vt::MemStore store;
  ZoneTableRecord table{};  // all zeros: nothing enrolled, written on purpose
  table.set(1, ZoneShape::kContact);
  table.set(4, ZoneShape::kTrigger);
  table.set(5, ZoneShape::kContactTrigger);
  table.set(64, ZoneShape::kNone);
  table.set(0, ZoneShape::kContact);   // outside the table: ignored
  table.set(65, ZoneShape::kContact);  // outside the table: ignored
  VT_CHECK(save(store, table) == Status::kOk && store.stored_len(kZoneKey) == 64 + kRecordOverhead);
  Loaded<ZoneTableRecord> loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.stored() && !record_was_reset(loaded.state) && shown_slots(loaded.value) == 4);
  VT_CHECK(loaded.value.shape(1) == ZoneShape::kContact && loaded.value.shape(4) == ZoneShape::kTrigger);
  VT_CHECK(loaded.value.shape(5) == ZoneShape::kContactTrigger && loaded.value.shape(64) == ZoneShape::kNone);
  VT_CHECK(!loaded.value.shown(2) && loaded.value.shape(2) == ZoneShape::kNotEnrolled);
  // A zone the table does not have is never hidden, and neither is a stored number that is no shape.
  VT_CHECK(loaded.value.shown(0) && loaded.value.shown(65) && loaded.value.shape(200) == ZoneShape::kUnknown);
  ZoneTableRecord odd = table;
  odd.slot[9] = 0x77;
  VT_CHECK(odd.shape(10) == ZoneShape::kUnknown && odd.shown(10));

  // One flipped bit anywhere: corrupt, and the value is "every slot shown", not the damaged table.
  for (size_t offset : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{40}, size_t{67}, size_t{68}}) {
    VT_CHECK(save(store, table) == Status::kOk);
    VT_CHECK(store.flip_bit(kZoneKey, offset, 0x10));
    loaded = load<ZoneTableRecord>(store);
    VT_CHECK(loaded.state == Status::kCorrupt && record_was_reset(loaded.state));
    VT_CHECK(shown_slots(loaded.value) == kZoneSlots && loaded.value.shape(2) == ZoneShape::kUnknown);
  }
  // Cut short, as a record of another size would be: the backend returns nothing. Still no zone hidden.
  VT_CHECK(save(store, table) == Status::kOk && store.truncate(kZoneKey, 40));
  loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.state == Status::kBlank && shown_slots(loaded.value) == kZoneSlots);
  // Written by newer firmware (a version this one does not know): corrupt, every slot shown.
  plant_version(store, table, 2);
  loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.state == Status::kCorrupt && shown_slots(loaded.value) == kZoneSlots);
  // A read that fails in the backend is no better.
  VT_CHECK(save(store, table) == Status::kOk);
  store.fail_read = true;
  loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.state == Status::kCorrupt && shown_slots(loaded.value) == kZoneSlots);
}

VT_TEST(a_zone_table_that_could_not_be_saved_leaves_the_old_one) {
  vt::MemStore store;
  ZoneTableRecord before{};
  before.set(3, ZoneShape::kContact);
  VT_CHECK(save(store, before) == Status::kOk);
  ZoneTableRecord after = before;
  after.set(7, ZoneShape::kTrigger);
  store.fail_sync = true;
  VT_CHECK(save(store, after) != Status::kOk);  // the caller is told: nothing is durable
  store.fail_sync = false;
  store.crash();
  const Loaded<ZoneTableRecord> loaded = load<ZoneTableRecord>(store);
  VT_CHECK(loaded.stored() && loaded.value.shown(3) && !loaded.value.shown(7));
  store.fail_write = true;
  VT_CHECK(save(store, after) != Status::kOk);
}

VT_TEST(the_message_id_mark_falls_back_to_the_start_id) {
  vt::MemStore store;
  Loaded<MsgIdRecord> loaded = load<MsgIdRecord>(store);
  VT_CHECK(loaded.state == Status::kBlank && loaded.value.mark == 0 && loaded.value.first_id(6000) == 6000);
  VT_CHECK(save(store, MsgIdRecord{6123}) == Status::kOk && store.stored_len(kMsgKey) == 2 + kRecordOverhead);
  loaded = load<MsgIdRecord>(store);
  VT_CHECK(loaded.stored() && loaded.value.mark == 6123 && loaded.value.first_id(6000) == 6123);
  VT_CHECK(MsgIdRecord{1}.first_id(6000) == 1 && MsgIdRecord{9999}.first_id(6000) == 9999);
  // A sound record that holds a number no message id can have is not a mark.
  VT_CHECK(MsgIdRecord{0}.first_id(6000) == 6000 && MsgIdRecord{10000}.first_id(6000) == 6000);
  VT_CHECK(store.flip_bit(kMsgKey, 3, 0x01));
  loaded = load<MsgIdRecord>(store);
  VT_CHECK(loaded.state == Status::kCorrupt && loaded.value.first_id(6000) == 6000);
  plant_version(store, MsgIdRecord{7000}, 3);
  VT_CHECK(load<MsgIdRecord>(store).value.first_id(6000) == 6000);  // newer firmware wrote it
  // A failed save is reported, and after a power loss the old mark is what is read.
  VT_CHECK(save(store, MsgIdRecord{6200}) == Status::kOk);
  store.fail_sync = true;
  VT_CHECK(save(store, MsgIdRecord{6300}) != Status::kOk);
  store.fail_sync = false;
  store.crash();
  VT_CHECK(load<MsgIdRecord>(store).value.first_id(6000) == 6200);
  // A record kept under another key does not pass for this one.
  VT_CHECK(save(store, BaudRecord::of(38400)) == Status::kOk && store.copy(kBaudKey, kMsgKey));
  VT_CHECK(load<MsgIdRecord>(store).value.first_id(6000) == 6000);
}

VT_TEST(the_baud_record_falls_back_to_9600_first) {
  vt::MemStore store;
  Loaded<BaudRecord> loaded = load<BaudRecord>(store);
  VT_CHECK(loaded.state == Status::kBlank && !loaded.value.known());
  VT_CHECK(loaded.value.first() == 9600 && loaded.value.second() == 38400);
  VT_CHECK(save(store, BaudRecord::of(38400)) == Status::kOk && store.stored_len(kBaudKey) == 1 + kRecordOverhead);
  loaded = load<BaudRecord>(store);
  VT_CHECK(loaded.stored() && loaded.value.known() && loaded.value.first() == 38400 && loaded.value.second() == 9600);
  VT_CHECK(save(store, BaudRecord::of(9600)) == Status::kOk);
  loaded = load<BaudRecord>(store);
  VT_CHECK(loaded.value.known() && loaded.value.first() == 9600 && loaded.value.second() == 38400);
  // A rate no panel has is not stored as one, and a sound record with an unknown code is "not known".
  VT_CHECK(!BaudRecord::of(19200).known() && BaudRecord::of(19200).first() == 9600);
  VT_CHECK(!BaudRecord{3}.known() && BaudRecord{3}.first() == 9600 && BaudRecord{0xFF}.second() == 38400);
  for (size_t offset = 0; offset < 1 + kRecordOverhead; offset++) {
    VT_CHECK(save(store, BaudRecord::of(38400)) == Status::kOk && store.flip_bit(kBaudKey, offset, 0x02));
    loaded = load<BaudRecord>(store);
    VT_CHECK(loaded.state == Status::kCorrupt && !loaded.value.known() && loaded.value.first() == 9600);
  }
  store.fail_sync = true;
  VT_CHECK(save(store, BaudRecord::of(38400)) != Status::kOk);
}

VT_TEST(the_login_budget_is_full_when_blank_and_empty_when_damaged) {
  vt::MemStore store;
  Loaded<LoginBudgetRecord> loaded = load_login_budget(store);
  // Nothing at all in the store: nothing proves a new device. An empty bucket.
  VT_CHECK(loaded.state == Status::kCorrupt && loaded.value.left(30) == 0);
  // Marked at its first flash: a new device. A full bucket, whatever size this build gives it.
  VT_CHECK(mark_first_boot(store) == Status::kOk);
  loaded = load_login_budget(store);
  VT_CHECK(loaded.state == Status::kBlank && loaded.value.left(30) == 30 && loaded.value.left(4) == 4);
  VT_CHECK(save(store, LoginBudgetRecord{17}) == Status::kOk && store.stored_len(kBudgetKey) == 1 + kRecordOverhead);
  loaded = load<LoginBudgetRecord>(store);
  VT_CHECK(loaded.stored() && loaded.value.left(30) == 17 && loaded.value.left(10) == 10);  // never more than the bucket holds
  VT_CHECK(save(store, LoginBudgetRecord{0}) == Status::kOk && load<LoginBudgetRecord>(store).value.left(30) == 0);
  // Gate G-N17: damage of any kind is an empty bucket, never a full one.
  for (size_t offset = 0; offset < 1 + kRecordOverhead; offset++) {
    for (uint8_t mask : {uint8_t{0x01}, uint8_t{0x80}}) {
      VT_CHECK(save(store, LoginBudgetRecord{17}) == Status::kOk && store.flip_bit(kBudgetKey, offset, mask));
      loaded = load<LoginBudgetRecord>(store);
      VT_CHECK(loaded.state == Status::kCorrupt && loaded.value.left(30) == 0);
    }
  }
  plant_version(store, LoginBudgetRecord{30}, 2);  // a layout this firmware does not know
  VT_CHECK(load<LoginBudgetRecord>(store).value.left(30) == 0);
  VT_CHECK(save(store, LoginBudgetRecord{17}) == Status::kOk);
  store.fail_read = true;
  VT_CHECK(load<LoginBudgetRecord>(store).value.left(30) == 0);
  store.fail_read = false;
  // A spend that could not be saved must be seen by the caller: the login then does not go ahead.
  store.fail_sync = true;
  VT_CHECK(save(store, LoginBudgetRecord{16}) != Status::kOk);
  store.fail_sync = false;
  store.crash();
  VT_CHECK(load<LoginBudgetRecord>(store).value.left(30) == 17);
  // The fallback by itself, for each reason a read can give.
  VT_CHECK(LoginBudgetRecord::fallback(Status::kBlank).left(30) == 0);  // "full" needs the mark to have been asked
  VT_CHECK(LoginBudgetRecord::fallback(Status::kCorrupt).left(30) == 0);
  VT_CHECK(LoginBudgetRecord::fallback(Status::kOldVersion).left(30) == 0);
}

// ---- the login budget on a store that drops what is damaged (review finding 8)

namespace {

constexpr uint32_t kMarkKey = store_key(RecordId::kStoreMark);

// What a role does with the budget at boot, and when it spends: read, and on the very
// first boot write the full bucket down.
uint8_t boot_and_read(vt::MemStore &store, Status *state) {
  const Loaded<LoginBudgetRecord> loaded = load_login_budget(store);
  *state = loaded.state;
  if (loaded.state == Status::kBlank)
    VT_CHECK(save_login_budget(store, loaded.value) == Status::kOk);
  return loaded.value.left(30);
}

}  // namespace

VT_TEST(a_login_budget_that_the_store_lost_is_an_empty_bucket_not_a_full_one) {
  // The ESP32's store does not hand back a damaged record: it drops it, and the read
  // says "nothing stored". That must not read as a new device with a full bucket.
  vt::MemStore store;
  store.nvs_like = true;
  VT_CHECK(mark_first_boot(store) == Status::kOk);  // the first-flash step
  Status state = Status::kOk;
  VT_CHECK(boot_and_read(store, &state) == 30 && state == Status::kBlank);  // a new device: full
  VT_CHECK(store.stored_len(kBudgetKey) != 0 && store.stored_len(kMarkKey) != 0);  // and both are written down
  VT_CHECK(boot_and_read(store, &state) == 30 && state == Status::kOk);
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{17}) == Status::kOk);
  VT_CHECK(boot_and_read(store, &state) == 17 && state == Status::kOk);

  // Damage of any kind to the record: the store drops it. The bucket is empty.
  for (size_t offset = 0; offset < 1 + kRecordOverhead; offset++) {
    VT_CHECK(save_login_budget(store, LoginBudgetRecord{17}) == Status::kOk && store.flip_bit(kBudgetKey, offset, 0x10));
    const Loaded<LoginBudgetRecord> lost = load_login_budget(store);
    VT_CHECK(lost.state == Status::kCorrupt && lost.value.left(30) == 0 && record_was_reset(lost.state));
  }
  // The record gone altogether, as after the store erased its entry.
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{17}) == Status::kOk && store.erase(kBudgetKey));
  VT_CHECK(load_login_budget(store).state == Status::kCorrupt && load_login_budget(store).value.left(30) == 0);
  // A store that cannot be opened: every read says "nothing". Still not a full bucket,
  // because the firmware cannot tell that from a first boot only if it had no mark, and
  // a store that cannot be read gives no mark either. See the next test for that limit.
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{17}) == Status::kOk);
  // A device that restarts in a loop and loses its record each time gets nothing each time.
  for (int boot = 0; boot < 5; boot++) {
    VT_CHECK(store.erase(kBudgetKey));
    VT_CHECK(boot_and_read(store, &state) == 0 && state == Status::kCorrupt);
    VT_CHECK(save_login_budget(store, LoginBudgetRecord{0}) == Status::kOk);  // the role writes what it runs on
    VT_CHECK(boot_and_read(store, &state) == 0 && state == Status::kOk);
  }
  // A reset after the mark became durable and before the marker was spent, then the budget
  // lost: the mark alone says the store held a budget. Empty, though the marker says fresh.
  vt::MemStore cut;
  cut.nvs_like = true;
  VT_CHECK(mark_first_boot(cut) == Status::kOk && save(cut, LoginBudgetRecord{5}) == Status::kOk &&
           save(cut, StoreMarkRecord{StoreMarkRecord::kWritten}) == Status::kOk);
  VT_CHECK(cut.erase(kBudgetKey) && load<FirstBootRecord>(cut).value.fresh());
  VT_CHECK(load_login_budget(cut).state == Status::kCorrupt && load_login_budget(cut).value.left(30) == 0);
  // The mark is written after the budget and only once.
  const uint32_t writes = store.writes;
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{9}) == Status::kOk && store.writes == writes + 1);
}

VT_TEST(the_login_budget_with_the_mark_on_a_store_that_hands_back_damage) {
  // The host's preference file, and any store that checks nothing: the damaged bytes
  // come back and the record's own checksum refuses them.
  vt::MemStore store;
  VT_CHECK(mark_first_boot(store) == Status::kOk);
  Status state = Status::kOk;
  VT_CHECK(boot_and_read(store, &state) == 30 && state == Status::kBlank);
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{12}) == Status::kOk);
  VT_CHECK(store.flip_bit(kBudgetKey, 3, 0x01));
  VT_CHECK(load_login_budget(store).state == Status::kCorrupt && load_login_budget(store).value.left(30) == 0);
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{12}) == Status::kOk);
  store.fail_read = true;  // this store reports a failed read as a failure
  VT_CHECK(load_login_budget(store).value.left(30) == 0);
  store.fail_read = false;
  VT_CHECK(load_login_budget(store).value.left(30) == 12);
  // A mark that is itself damaged still shows that the store was written before.
  VT_CHECK(store.erase(kBudgetKey) && store.flip_bit(kMarkKey, 1, 0x40));
  VT_CHECK(load_login_budget(store).state == Status::kCorrupt && load_login_budget(store).value.left(30) == 0);
  // A save that fails is seen by the caller, at either of its two steps.
  vt::MemStore fresh;
  VT_CHECK(mark_first_boot(fresh) == Status::kOk);
  fresh.fail_sync = true;
  VT_CHECK(save_login_budget(fresh, LoginBudgetRecord{30}) != Status::kOk);
  fresh.fail_sync = false;
  fresh.crash();
  VT_CHECK(load_login_budget(fresh).state == Status::kBlank);  // nothing became durable, so it is still a first boot
}

VT_TEST(a_store_that_lost_everything_reads_as_an_empty_bucket_not_a_new_device) {
  // Review finding 8, and the verifier's dead-handle case: the budget AND the mark gone
  // (the whole store erased, or a store that cannot be opened at all). Nothing there is
  // proof of a new device, so the bucket is empty. Only the first-flash marker makes a
  // device new, and the firmware never writes it.
  vt::MemStore store;
  store.nvs_like = true;
  VT_CHECK(mark_first_boot(store) == Status::kOk);
  Status state = Status::kOk;
  VT_CHECK(boot_and_read(store, &state) == 30);
  VT_CHECK(save_login_budget(store, LoginBudgetRecord{3}) == Status::kOk);
  VT_CHECK(store.erase(kBudgetKey) && store.erase(kMarkKey));
  VT_CHECK(load<FirstBootRecord>(store).stored() && !load<FirstBootRecord>(store).value.fresh());  // spent at the first save
  VT_CHECK(boot_and_read(store, &state) == 0 && state == Status::kCorrupt);
  VT_CHECK(store.erase(store_key(RecordId::kFirstBoot)));
  VT_CHECK(boot_and_read(store, &state) == 0 && state == Status::kCorrupt);  // erased whole
  // A store that cannot be read at all: every read fails. Empty, on every boot of a loop.
  for (int boot = 0; boot < 3; boot++) {
    store.fail_read = true;
    const Loaded<LoginBudgetRecord> dead = load_login_budget(store);
    VT_CHECK(dead.value.left(30) == 0 && dead.state != Status::kBlank && dead.state != Status::kOk);
    store.fail_read = false;
  }
  // A store that hands back nothing for every key, as a dead NVS handle does.
  vt::MemStore dead;
  dead.nvs_like = true;
  VT_CHECK(load_login_budget(dead).value.left(30) == 0 && load_login_budget(dead).state == Status::kCorrupt);
  // A marker that is not sound, or not the fresh value, proves nothing.
  VT_CHECK(save(dead, FirstBootRecord{0x00}) == Status::kOk);
  VT_CHECK(load_login_budget(dead).value.left(30) == 0);
  VT_CHECK(mark_first_boot(dead) == Status::kOk && dead.flip_bit(store_key(RecordId::kFirstBoot), 3, 0x01));
  VT_CHECK(load_login_budget(dead).value.left(30) == 0);
  // Read on its own, without the mark, the record has no "full".
  VT_CHECK(LoginBudgetRecord::fallback(Status::kBlank).left(30) == 0);
  VT_CHECK(store_key(RecordId::kFirstBoot) == 0x56434F08u && FirstBootRecord::kSpec.size == 1 && sizeof(FirstBootRecord) == 1);
}

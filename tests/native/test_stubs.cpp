// The test doubles themselves. The stall test rests on the serial model, so the model is
// checked first: pacing, the 2048 byte ring, and what it does when nobody reads.
#include "vt.h"
#include "vt_stubs.h"

using namespace vcore;

VT_TEST(serial_model_paces_bytes_at_the_baud_rate) {
  vt::VirtualClock clock;
  vt::ScriptedSerial serial(clock);
  VT_CHECK(serial.set_baud(38400) == Status::kOk && serial.baud_changes == 1);
  VT_CHECK(serial.set_baud(0) == Status::kBadArgument && serial.baud == 38400);
  const int burst = serial.stream(1000, 20000, 7);
  VT_CHECK(burst == 0);
  // 38400 baud, ten bit times per byte: 3840 bytes a second, one every 260.4 microseconds.
  VT_CHECK(serial.arrival_ms(burst, 0) == 1001);
  VT_CHECK(serial.arrival_ms(burst, 3839) == 2000);
  VT_CHECK(serial.arrival_ms(burst, 3840) == 2001);
  ms_t next = 0;
  VT_CHECK(serial.next_arrival(&next) && next == 1001);
  serial.advance(1000);
  VT_CHECK(serial.wire_bytes == 0);
  serial.advance(1016);
  VT_CHECK(serial.wire_bytes == 61);  // 16 ms of line time
  uint8_t out[128];
  VT_CHECK(serial.read(out, sizeof(out)) == 61 && serial.read(out, sizeof(out)) == 0);
  VT_CHECK(out[0] == vt::ScriptedSerial::pattern(7, 0) && out[60] == vt::ScriptedSerial::pattern(7, 60));
  serial.advance(1500);
  VT_CHECK(serial.wire_bytes == 1920 && serial.dropped == 0);
}

VT_TEST(serial_model_drops_what_does_not_fit_the_ring) {
  vt::VirtualClock clock;
  vt::ScriptedSerial serial(clock);
  (void) serial.set_baud(38400);
  (void) serial.stream(0, 4000, 1);
  serial.advance(533);  // 2046 bytes: just inside the ring
  VT_CHECK(serial.wire_bytes == 2046 && serial.dropped == 0);
  serial.advance(600);  // 2304 bytes have arrived and nobody read: 256 are gone
  VT_CHECK(serial.wire_bytes == 2304 && serial.dropped == 2304 - 2048);
  uint8_t out[4096];
  VT_CHECK(serial.read(out, sizeof(out)) == 2048 && serial.read_bytes == 2048);
  VT_CHECK(out[2047] == vt::ScriptedSerial::pattern(1, 2047));  // the oldest 2048 are the ones kept
  serial.advance(2000);
  VT_CHECK(serial.wire_bytes == 4000 && !serial.quiet());
  (void) serial.read(out, sizeof(out));
  VT_CHECK(serial.quiet());
}

VT_TEST(serial_model_notes_bursts_and_baud_changes) {
  vt::VirtualClock clock;
  vt::ScriptedSerial serial(clock);
  const uint8_t reply[3] = {9, 8, 7};
  VT_CHECK(serial.inject(50, ByteView(reply, 3)));
  const uint8_t too_long[9] = {};
  VT_CHECK(!serial.inject(50, ByteView(too_long, 9)));
  ms_t next = 0;
  VT_CHECK(serial.next_arrival(&next) && next == 50 && !serial.quiet());
  serial.advance(49);
  VT_CHECK(serial.wire_bytes == 0);
  serial.advance(50);
  uint8_t out[8];
  VT_CHECK(serial.read(out, sizeof(out)) == 3 && out[0] == 9 && out[2] == 7 && serial.quiet());
  for (int i = 0; i < 40; i++) {  // spent notes are reused, so a long test does not run out
    VT_CHECK(serial.inject(60, ByteView(reply, 1)));
    serial.advance(60);
    VT_CHECK(serial.read(out, sizeof(out)) == 1);
  }
  // A stream is paced at the baud that was set when it was scheduled.
  const int slow = serial.stream(1000, 100, 0);  // 9600: 960 bytes a second
  (void) serial.set_baud(38400);
  const int fast = serial.stream(1000, 100, 0);
  VT_CHECK(serial.arrival_ms(slow, 95) == 1100 && serial.arrival_ms(fast, 95) == 1025);
  for (int i = 0; i < 2; i++)
    VT_CHECK(serial.stream(2000, 1, 0) >= 0);
  VT_CHECK(serial.stream(2000, 1, 0) == -1);  // the burst table is full
}

#if !VCORE_OBSERVER
VT_TEST(serial_model_records_and_refuses_transmits) {
  vt::VirtualClock clock;
  vt::ScriptedSerial serial(clock);
  const uint8_t bytes[2] = {0x06, 0x01};
  clock.now = 77;
  VT_CHECK(serial.transmit(ByteView(bytes, 2)) == Status::kOk);
  VT_CHECK(serial.tx_count == 1 && serial.tx_bytes == 2 && serial.sent.size() == 1);
  VT_CHECK(serial.sent[0].at == 77 && serial.sent[0].bytes[1] == 0x01 && serial.count_sent(0x06) == 1);
  serial.refuse_tx = 1;
  VT_CHECK(serial.transmit(ByteView(bytes, 2)) == Status::kBusy && serial.tx_refused == 1);
  VT_CHECK(serial.transmit(ByteView(bytes, 2)) == Status::kOk);
  serial.link_up = false;
  VT_CHECK(serial.transmit(ByteView(bytes, 2)) == Status::kLinkDown && serial.tx_count == 2);
}
#endif

VT_TEST(mem_store_behaves_like_esphome_preferences) {
  vt::MemStore store;
  uint8_t out[8] = {};
  const uint8_t five[5] = {1, 2, 3, 4, 5};
  VT_CHECK(store.read(1, out, 5) == Status::kBlank);
  VT_CHECK(store.write(1, five, 5) == Status::kOk);
  VT_CHECK(store.read(1, out, 5) == Status::kOk && out[4] == 5);  // visible at once
  VT_CHECK(store.read(1, out, 4) == Status::kBlank && store.read(1, out, 6) == Status::kBlank);  // exact length only
  store.crash();
  VT_CHECK(store.read(1, out, 5) == Status::kBlank);  // never synced
  VT_CHECK(store.write(1, five, 5) == Status::kOk && store.sync() == Status::kOk);
  const uint8_t other[5] = {9, 9, 9, 9, 9};
  VT_CHECK(store.write(1, other, 5) == Status::kOk);
  store.crash();
  VT_CHECK(store.read(1, out, 5) == Status::kOk && out[0] == 1);  // back to the synced value
  uint8_t big[256] = {};
  VT_CHECK(store.write(2, big, 256) == Status::kFailed);
  for (uint32_t key = 10; key < 10 + vt::MemStore::kEntries - 1; key++)
    VT_CHECK(store.write(key, five, 5) == Status::kOk);
  VT_CHECK(store.write(99, five, 5) == Status::kFailed);  // the table is full
}

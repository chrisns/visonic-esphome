// The Home Assistant side of the capture arena (vc_capture_shelf.h): FS-11 as far as the core
// goes (listing, fetch with a pin, fetchable for kCaptureFetchHoldMs, not after a release),
// the fetched bit that decides a second chance (FS-25), and the index in arrival order.
#include <cstring>

#include "vt.h"
#include "vc_capture_shelf.h"

using vcore::ByteView;
using vcore::CaptureFile;
using vcore::CaptureFileType;
using vcore::CaptureOrigin;
using vcore::CaptureShelf;

namespace {

class Arena final : public vcore::ShelfSource {
 public:
  ByteView slot_bytes(uint8_t slot) const override { return ByteView(bytes[slot], size[slot]); }
  uint8_t bytes[2][64] = {};
  size_t size[2] = {10, 20};
};

}  // namespace

VT_TEST(fs11_shelf_lists_and_serves_held_files) {
  static Arena arena;
  CaptureShelf shelf(arena);
  shelf.set_nonce(0xBEEF);
  const uint32_t id = shelf.new_capture_id();
  VT_CHECK(id == 0xBEEF0001u);
  shelf.tick(1000);
  VT_CHECK(shelf.offered(id, 1, 3, CaptureOrigin::kCloud, CaptureFileType::kImage, 0, 1000) == 1);
  VT_CHECK(shelf.offered(id, 2, 3, CaptureOrigin::kCloud, CaptureFileType::kImage, 1, 1100) == 2);
  CaptureFile files[4];
  shelf.tick(1200);
  VT_CHECK(shelf.list(files, 4) == 2);
  VT_CHECK(files[0].index == 1 && files[1].index == 2 && files[1].size == 20 && files[0].data == nullptr);
  CaptureFile f;
  VT_CHECK(shelf.pin(id, 2, 1200 + 60000, &f));
  VT_CHECK(f.data == arena.bytes[1] && f.size == 20);
  VT_CHECK(shelf.held(1, 1200 + vcore::kShelfPinMaxMs - 1));
  shelf.unpin(id, 2, true);
  VT_CHECK(shelf.fetched(id, 2) && !shelf.fetched(id, 1));
  // Released: no longer served.
  shelf.released(1);
  VT_CHECK(!shelf.pin(id, 2, 1300, &f));
  VT_CHECK(shelf.list(files, 4) == 1);
  // Past the hold time: not listed, and the arena may take the slot.
  shelf.tick(1000 + vcore::kCaptureFetchHoldMs);
  VT_CHECK(shelf.list(files, 4) == 0);
  VT_CHECK(!shelf.held(0, 1000 + vcore::kCaptureFetchHoldMs));
}

VT_TEST(fs25_second_chance_keeps_its_index) {
  static Arena arena;
  CaptureShelf shelf(arena);
  const uint32_t id = shelf.new_capture_id();
  VT_CHECK(shelf.offered(id, 1, 3, CaptureOrigin::kPanel, CaptureFileType::kImage, 0, 1000) == 1);
  shelf.released(0);
  VT_CHECK(!shelf.fetched(id, 1));
  // The panel sends it again and a slot is free: offered again under the same index.
  VT_CHECK(shelf.offered(id, 1, 3, CaptureOrigin::kPanel, CaptureFileType::kImage, 1, 40000) == 1);
  shelf.tick(40000);
  CaptureFile f;
  VT_CHECK(shelf.pin(id, 1, 41000, &f) && f.data == arena.bytes[1]);
}

// camera (19 Dec 2026): on the ESP32 the server streams the pinned bytes from its own task and
// says when it is done (va_ha_http_esp32.cpp). Its last chunk may still be going out when the
// pin's time has run out (a send may block for its own second), so a slot stays pinned until
// the fetch is ended, or until kShelfPinSlackMs past its time if the end never comes back. Before,
// the pin ended on the clock alone and a new file could be written over bytes still being sent.
VT_TEST(camera_a_pin_holds_until_the_fetch_ends) {
  static Arena arena;
  CaptureShelf shelf(arena);
  const uint32_t id = shelf.new_capture_id();
  shelf.tick(1000);
  VT_CHECK(shelf.offered(id, 1, 3, CaptureOrigin::kPanel, CaptureFileType::kImage, 0, 1000) == 1);
  CaptureFile f;
  VT_CHECK(shelf.pin(id, 1, 1000 + vcore::kShelfPinMaxMs, &f));
  // The pin's time is over, the server has not said it is done: still pinned.
  VT_CHECK(shelf.pinned(0, 1000 + vcore::kShelfPinMaxMs));
  VT_CHECK(shelf.pinned(0, 1000 + vcore::kShelfPinMaxMs + vcore::kShelfPinSlackMs - 1));
  // An end that never came back does not hold the slot for ever.
  VT_CHECK(!shelf.pinned(0, 1000 + vcore::kShelfPinMaxMs + vcore::kShelfPinSlackMs));
  // A fetch that ends releases the pin at once.
  shelf.tick(2000);
  VT_CHECK(shelf.pin(id, 1, 2000 + vcore::kShelfPinMaxMs, &f));
  VT_CHECK(shelf.pinned(0, 2500));
  shelf.unpin(id, 1, true);
  VT_CHECK(!shelf.pinned(0, 2500));
}

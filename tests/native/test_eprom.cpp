// Round 2 (eprom): what the start-up download says, against pyvisonic 4.1.6. The vectors
// (tests/eprom/eprom_decode.jsonl) are made by pyvisonic itself (tools/oracle/eprom_vectors.py):
// each is a memory image read as the blocks of the download list, fed here to the decoder as
// the panel's 3F frames, and then the zone strings, the zone labels, the delays, the bell time
// and which user code slots hold a code are compared with what pyvisonic decodes.
// The user code slots are compared as a mask: no slot's value leaves the decoder.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "vc_decode.h"
#include "vc_panel_state.h"
#include "vt.h"

#if !defined(VT_BAREMETAL)

#include "vt_jsonl.h"

namespace {

struct EpromRig {
  EpromRig() {
    state.set_up(true);
    state.set_mode(vcore::MasterMode::kDownload);
    decoder.begin_download();
    decoder.set_download_mode(true);
  }
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  vcore::ms_t now = 1000;

  // The panel's answer to a block read: 0D 3F address (low, high) length data checksum 0A.
  void block(uint16_t addr, const uint8_t *data, size_t len) {
    uint8_t buf[200];
    size_t n = 0;
    buf[n++] = 0x0D;
    buf[n++] = 0x3F;
    buf[n++] = static_cast<uint8_t>(addr & 0xFF);
    buf[n++] = static_cast<uint8_t>(addr >> 8);
    buf[n++] = static_cast<uint8_t>(len);
    std::memcpy(buf + n, data, len);
    n += len;
    buf[n++] = 0x00;  // the reader has checked the checksum
    buf[n++] = 0x0A;
    decoder.on_panel_frame(vcore::ByteView(buf, n), now);
  }
};

alignas(EpromRig) unsigned char g_rig_mem[sizeof(EpromRig)];

EpromRig &fresh() {
  static EpromRig *rig = nullptr;
  if (rig != nullptr)
    rig->~EpromRig();
  rig = new (g_rig_mem) EpromRig();
  return *rig;
}

// Feed every block a vector lists ("address=hex;..."). False when the vector does not parse.
bool feed(EpromRig &rig, const vt::JsonLine &line) {
  static char list[16384];
  if (!line.get_str("blocks", list, sizeof(list)))
    return false;
  for (char *p = list; *p != '\0';) {
    char *end = nullptr;
    const unsigned long addr = std::strtoul(p, &end, 10);
    if (end == p || *end != '=' || addr > 0xFFFF)
      return false;
    p = end + 1;
    uint8_t data[160];
    size_t len = 0;
    while (p[0] != '\0' && p[0] != ';') {
      if (p[1] == '\0' || len == sizeof(data))
        return false;
      const char pair[3] = {p[0], p[1], '\0'};
      data[len++] = static_cast<uint8_t>(std::strtoul(pair, nullptr, 16));
      p += 2;
    }
    rig.block(static_cast<uint16_t>(addr), data, len);
    if (*p == ';')
      p++;
  }
  return true;
}

// Field `n` of a string joined by U+001F, into `out`.
void part(const char *joined, unsigned n, char *out, size_t cap) {
  const char *p = joined;
  for (unsigned i = 0; i < n && p != nullptr; i++) {
    p = std::strchr(p, '\x1f');
    if (p != nullptr)
      p++;
  }
  size_t w = 0;
  for (; p != nullptr && *p != '\0' && *p != '\x1f' && w + 1 < cap; p++)
    out[w++] = *p;
  out[w] = '\0';
}

int64_t want_int(const vt::JsonLine &line, const char *key) {
  int64_t v = -2;
  (void) line.get_int(key, &v);
  return v;
}

}  // namespace

VT_TEST(eprom_decode_matches_pyvisonic) {
  vt::JsonFile file("tests/eprom/eprom_decode.jsonl");
  VT_CHECK(file.is_open());
  if (!file.is_open())
    return;
  vt::JsonLine line;
  VT_CHECK(file.next(&line));  // the header
  VT_CHECK(line.str_equals("kind", "vectors") && line.str_equals("fn", "eprom_decode"));
  int vectors = 0;
  while (file.next(&line)) {
    static char id[32];
    id[0] = '\0';
    (void) line.get_str("id", id, sizeof(id));
    vt::g_where = id;
    EpromRig &rig = fresh();
    VT_CHECK(feed(rig, line));
    bool complete = false;
    VT_CHECK(line.get_bool("x_complete", &complete));
    VT_CHECK(rig.decoder.finish_download(rig.now) == complete);
    VT_CHECK(rig.decoder.eprom_done() == complete);
    rig.state.set_mode(vcore::MasterMode::kPowerlink);

    char got[64];
    char want[64];
    static char strings[2048];
    static char labels[512];
    VT_CHECK(line.get_str("x_strings", strings, sizeof(strings)));
    VT_CHECK(line.get_str("x_labels", labels, sizeof(labels)));
    for (unsigned ref = 0; ref < 31; ref++) {
      part(strings, ref, want, sizeof(want));
      const bool have = rig.decoder.zone_string(ref, got, sizeof(got));
      VT_CHECK(have == (want[0] != '\0'));
      VT_CHECK(std::strcmp(got, want) == 0);
      if (std::strcmp(got, want) != 0)
        std::printf("  %s string %u: got '%s' want '%s'\n", id, ref, got, want);
    }
    VT_CHECK(!rig.decoder.zone_string(31, got, sizeof(got)) && got[0] == '\0');
    for (unsigned zone = 1; zone <= 6; zone++) {
      part(labels, zone - 1, want, sizeof(want));
      const bool have = rig.decoder.zone_label(zone, got, sizeof(got));
      VT_CHECK(have == (want[0] != '\0'));
      VT_CHECK(std::strcmp(got, want) == 0);
      if (std::strcmp(got, want) != 0)
        std::printf("  %s zone %u: got '%s' want '%s'\n", id, zone, got, want);
    }
    uint16_t s = 0;
    const int64_t entry1 = want_int(line, "x_entry1"), entry2 = want_int(line, "x_entry2"), exit_s = want_int(line, "x_exit");
    VT_CHECK(rig.decoder.entry_delay_s(1, &s) == (entry1 >= 0) && (entry1 < 0 || s == entry1));
    VT_CHECK(rig.decoder.entry_delay_s(2, &s) == (entry2 >= 0) && (entry2 < 0 || s == entry2));
    VT_CHECK(rig.decoder.exit_delay_s(&s) == (exit_s >= 0) && (exit_s < 0 || s == exit_s));
    // Zone 3 of the images is of type delay_2 (5), the others delay_1 (4).
    VT_CHECK(rig.decoder.zone_entry_delay_s(3, &s) == (entry2 >= 0) && (entry2 < 0 || s == entry2));
    VT_CHECK(rig.decoder.zone_entry_delay_s(1, &s) == (entry1 >= 0) && (entry1 < 0 || s == entry1));
    uint8_t bell = 0;
    const int64_t want_bell = want_int(line, "x_bell");
    VT_CHECK(rig.decoder.bell_minutes(&bell) == (want_bell >= 0) && (want_bell < 0 || bell == want_bell));
    char slots[16] = "";
    VT_CHECK(line.get_str("x_slots", slots, sizeof(slots)));
    VT_CHECK(rig.decoder.user_slots() == std::strtoull(slots, nullptr, 16));
    vectors++;
  }
  vt::g_where = "";
  VT_CHECK(!file.failed());
  VT_CHECK(vectors == 6);
}

// A read the list does not make gives the delays and nothing else: it counts as no block,
// and a code slot or a zone name in it is not taken.
VT_TEST(eprom_an_off_list_read_gives_the_delays_only) {
  EpromRig &rig = fresh();
  const uint8_t bytes[6] = {0x00, 45, 15, 60, 0x07, 0x01};  // 256 to 261
  rig.block(256, bytes, sizeof(bytes));
  VT_CHECK(rig.decoder.download_blocks() == 0);
  VT_CHECK(!rig.decoder.flags().block_good);
  uint16_t s = 0;
  VT_CHECK(!rig.decoder.exit_delay_s(&s));  // nothing is known before the download completes
  // A read outside 257-259 changes nothing.
  const uint8_t other[4] = {1, 2, 3, 4};
  rig.block(253, other, sizeof(other));  // 253 to 256
  rig.block(260, other, sizeof(other));  // 260 to 263: no block of the list has that length
  VT_CHECK(rig.decoder.download_blocks() == 0);
  // The whole list, all FF: the delays of the first read stand.
  uint8_t ff[128];
  std::memset(ff, 0xFF, sizeof(ff));
  for (size_t i = 0; i < vcore::kEpromBlocks; i++)
    rig.block(vcore::kPm30EpromBlocks[i].addr, ff, vcore::kPm30EpromBlocks[i].len);
  // Then an off-list read over the code slots and one over the zone strings: not taken.
  const uint8_t code[4] = {0x12, 0x34, 0x12, 0x34};
  rig.block(2712, code, sizeof(code));
  const uint8_t text[4] = {'S', 'h', 'e', 'd'};
  rig.block(6400, text, sizeof(text));
  VT_CHECK(rig.decoder.finish_download(rig.now));
  VT_CHECK(rig.decoder.entry_delay_s(1, &s) && s == 45);
  VT_CHECK(rig.decoder.entry_delay_s(2, &s) && s == 15);
  VT_CHECK(rig.decoder.exit_delay_s(&s) && s == 60);
  VT_CHECK(rig.decoder.user_slots() == 0);
  char got[40];
  VT_CHECK(!rig.decoder.zone_string(0, got, sizeof(got)) && got[0] == '\0');
}


// 20 Dec 2026, live: the panel sends B0 4B, every zone's LAST event with its time stamp,
// whenever any zone has a new one. Each frame fired a trigger on every motion zone whose
// last event was a trigger (six at once, every 2 s). A record acts only when its time stamp
// is newer than the zone's last; the first record after a boot is the baseline.
namespace {
size_t frame_4b(uint8_t *buf, const uint32_t *stamps, const uint8_t *codes, size_t zones, uint8_t msg_type = 0x03) {
  size_t n = 0;
  buf[n++] = 0x0D;
  buf[n++] = 0xB0;
  buf[n++] = msg_type;
  buf[n++] = 0x4B;  // sub type: zone last event
  buf[n++] = static_cast<uint8_t>(5 + 5 * zones);
  buf[n++] = 0xFF;
  buf[n++] = 40;  // five-byte records
  buf[n++] = 3;   // indexed by zone
  buf[n++] = static_cast<uint8_t>(5 * zones);
  for (size_t i = 0; i < zones; i++) {
    for (int b = 0; b < 4; b++)
      buf[n++] = static_cast<uint8_t>(stamps[i] >> (8 * b));
    buf[n++] = codes[i];
  }
  buf[n++] = 0x11;  // counter
  buf[n++] = 0x43;
  buf[n++] = 0x00;  // the reader has checked the checksum
  buf[n++] = 0x0A;
  return n;
}
}  // namespace

VT_TEST(eprom_zone_last_event_fires_only_on_a_new_time_stamp) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  for (size_t z = 1; z <= 3; z++)
    state.zone_rw(z)->present = true;
  uint8_t buf[64];
  uint32_t stamps[3] = {1000, 2000, 3000};
  const uint8_t codes[3] = {3, 3, 2};  // zones 1 and 2 last triggered, zone 3 last closed
  vcore::ms_t now = 10000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  // The baseline: nothing fires.
  VT_CHECK(state.zone(1)->triggered == 0 && state.zone(2)->triggered == 0);
  // The same table again, 2 s later: still nothing (live this fired zones 1 and 2).
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0 && state.zone(2)->triggered == 0);
  // Zone 2 trips: only zone 2 has a new stamp, only zone 2 fires.
  stamps[1] = 2600;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0);
  VT_CHECK(state.zone(2)->triggered == 1);
  // Repeated: no second trigger.
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(2)->triggered == 1);
  // Live: each message also carries code 0 records stamped 1 Jan 2000. They must not reset the
  // stamps, or the next real table looks new and every zone fires.
  {
    uint32_t junk[3] = {946728001u, 946728001u, 946728001u};
    const uint8_t zero[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
      now += 1000;
      decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, junk, zero, 3)), now);
      now += 1000;
      decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
    }
    VT_CHECK(state.zone(1)->triggered == 0 && state.zone(2)->triggered == 1);
  }
  // An older stamp never acts.
  stamps[0] = 500;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0);
}


// With a trusted wall clock: a record acts only when its stamp is the panel's time now (within
// k4bFreshS) and newer. Live after a reboot, five zones fired at once on old stamps.
VT_TEST(eprom_zone_last_event_with_a_wall_clock_acts_only_when_fresh) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  for (size_t z = 1; z <= 3; z++)
    state.zone_rw(z)->present = true;
  vcore::WallTime wall;
  wall.valid = true;
  wall.unix_s = 1800000000;
  wall.local_offset_s = 0;
  decoder.set_wall(wall);
  decoder.set_panel_offset(0);  // the panel's clock agrees with the wall clock
  const uint32_t now_local = 1800000000u;
  uint8_t buf[64];
  // After a reboot: zeros first, then the old stamps of real trips an hour ago.
  uint32_t stamps[3] = {0, 0, 0};
  const uint8_t codes[3] = {3, 3, 3};
  vcore::ms_t now = 10000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  stamps[0] = now_local - 3600;
  stamps[1] = now_local - 3500;
  stamps[2] = now_local - 3400;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0 && state.zone(2)->triggered == 0 && state.zone(3)->triggered == 0);
  // Zone 3 trips now: only zone 3 fires.
  stamps[2] = now_local - 1;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0 && state.zone(2)->triggered == 0);
  VT_CHECK(state.zone(3)->triggered == 1);
  // The same table 2 s later: nothing new.
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(3)->triggered == 1);
  // A newer stamp that is not now (a minute old) does not act.
  stamps[0] = now_local - 60;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0);
}


// A PowerMaster-30 pages 4B: a type 2 message holds zones 1 to 36, the type 3 message after it
// zones 37 to 64 (py_visonic_message_b0_chunk.py:863-894). The type 3 page landed on zones 1-28.
VT_TEST(eprom_zone_last_event_type_3_page_follows_the_type_2_page) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  for (size_t z = 1; z <= 64; z++)
    state.zone_rw(z)->present = true;
  static uint8_t buf[256];
  uint32_t lo[36], hi[28];
  uint8_t lo_codes[36], hi_codes[28];
  for (size_t i = 0; i < 36; i++) {
    lo[i] = 1000 + static_cast<uint32_t>(i);
    lo_codes[i] = 2;
  }
  for (size_t i = 0; i < 28; i++) {
    hi[i] = 5000 + static_cast<uint32_t>(i);
    hi_codes[i] = 2;
  }
  vcore::ms_t now = 10000;
  // Baselines.
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, lo, lo_codes, 36, 0x02)), now);
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, hi, hi_codes, 28, 0x03)), now);
  // Zone 37 trips.
  hi[0] = 9000;
  hi_codes[0] = 3;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, lo, lo_codes, 36, 0x02)), now);
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, hi, hi_codes, 28, 0x03)), now);
  VT_CHECK(state.zone(37)->triggered == 1);
  VT_CHECK(state.zone(1)->triggered == 0);
  // A type 3 page on its own (PowerMaster-10) starts at zone 1.
  uint32_t pm10[3] = {7000, 7000, 7000};
  const uint8_t pm10_codes[3] = {3, 3, 3};
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, pm10, pm10_codes, 3, 0x03)), now);
  VT_CHECK(state.zone(1)->triggered == 1 && state.zone(37)->triggered == 1);
}

// A link restart is a new connection: the first 4B table after it is a baseline, or every zone
// whose last event changed during the outage fires as if live.
VT_TEST(eprom_zone_last_event_baseline_resets_with_the_connection) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  uint8_t buf[64];
  uint32_t stamps[3] = {1000, 2000, 3000};
  const uint8_t codes[3] = {3, 3, 3};
  vcore::ms_t now = 10000;
  auto ready = [&]() {
    state.set_up(true);
    state.set_mode(vcore::MasterMode::kPowerlink);
    for (size_t z = 1; z <= 3; z++)
      state.zone_rw(z)->present = true;
  };
  ready();
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  decoder.reset_connection(now, true);
  ready();
  stamps[0] = 1300;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 0);
  stamps[0] = 1400;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 3)), now);
  VT_CHECK(state.zone(1)->triggered == 1);
}

// B0 3B: data[4] names panic, fire or emergency only when data[0] is PANIC_PANEL (0x0C,
// py_visonic_message_b0_chunk.py:639). An interior alarm record with data[4] = 06 read as panic.
VT_TEST(b0_3b_maps_data4_only_for_a_panel_panic) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  auto frame_3b = [](uint8_t *buf, uint8_t stype, uint8_t d4) {
    const uint8_t f[] = {0x0D, 0xB0, 0x03, 0x3B, 0x0B, 0xFF, 40, 0xFF, 6, stype, 0x05, 0x00, 0x01, d4, 0x00, 0x11, 0x43, 0x00, 0x0A};
    std::memcpy(buf, f, sizeof(f));
    return sizeof(f);
  };
  uint8_t buf[32];
  vcore::ms_t now = 10000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_3b(buf, 0x01, 0x06)), now);
  VT_CHECK(state.partition().alarm == vcore::AlarmType::kNone);
  now += 1000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_3b(buf, 0x0C, 0x0F)), now);
  VT_CHECK(state.partition().alarm == vcore::AlarmType::kFire);
}

// The panel's clock is often minutes off, or an hour off after a DST change it did not follow.
// Freshness is measured against the panel's own clock (pyvisonic's
// panel_integration_time_difference), not the wall clock: with the wall clock every 4B record
// of a panel 2 minutes slow was stale and dropped.
VT_TEST(eprom_zone_last_event_freshness_follows_the_panel_clock) {
  const int64_t offsets[] = {120, -120, 3600};
  for (int64_t off : offsets) {
    vcore::PanelState state;
    vcore::CaptureArena arena;
    vcore::PanelDecoder decoder{state, arena};
    state.set_up(true);
    state.set_mode(vcore::MasterMode::kPowerlink);
    state.zone_rw(1)->present = true;
    vcore::WallTime wall;
    wall.valid = true;
    wall.unix_s = 1800000000;
    decoder.set_wall(wall);
    decoder.set_panel_offset(off);  // local wall time minus panel time
    const uint32_t panel_now = static_cast<uint32_t>(1800000000 - off);
    uint8_t buf[64];
    uint32_t stamps[1] = {panel_now - 600};
    const uint8_t codes[1] = {3};
    vcore::ms_t now = 10000;
    decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 1)), now);
    VT_CHECK(state.zone(1)->triggered == 0);
    stamps[0] = panel_now - 1;
    now += 2000;
    decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 1)), now);
    VT_CHECK(state.zone(1)->triggered == 1);
  }
  // Wall clock valid, panel offset not yet read: the newer-stamp rule.
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  state.zone_rw(1)->present = true;
  vcore::WallTime wall;
  wall.valid = true;
  wall.unix_s = 1800000000;
  decoder.set_wall(wall);
  uint8_t buf[64];
  uint32_t stamps[1] = {1700000000u};
  const uint8_t codes[1] = {3};
  vcore::ms_t now = 10000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 1)), now);
  stamps[0] = 1700000100u;
  now += 2000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_4b(buf, stamps, codes, 1)), now);
  VT_CHECK(state.zone(1)->triggered == 1);
}

// Zones 33 to 64 (PowerMaster-30/33): the second word of the B0 18 open/close, 19 bypass and
// 0E/08/09 missing/inactive/one-way bitmaps. No other test sends a bit past zone 32.
VT_TEST(b0_bitmaps_reach_zones_33_to_64) {
  vcore::PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);
  for (size_t z = 1; z <= 64; z++)
    state.zone_rw(z)->present = true;
  auto frame_bits = [](uint8_t *buf, uint8_t sub, uint64_t bits) {
    size_t n = 0;
    const uint8_t head[] = {0x0D, 0xB0, 0x03, sub, 13, 0xFF, 1, 3, 8};
    for (uint8_t b : head)
      buf[n++] = b;
    for (int b = 0; b < 8; b++)
      buf[n++] = static_cast<uint8_t>(bits >> (8 * b));
    const uint8_t tail[] = {0x11, 0x43, 0x00, 0x0A};
    for (uint8_t b : tail)
      buf[n++] = b;
    return n;
  };
  const uint64_t bits = (1ull << 32) | (1ull << 39) | (1ull << 63);  // zones 33, 40, 64
  uint8_t buf[32];
  vcore::ms_t now = 10000;
  decoder.on_panel_frame(vcore::ByteView(buf, frame_bits(buf, 0x18, bits)), now);
  decoder.on_panel_frame(vcore::ByteView(buf, frame_bits(buf, 0x19, bits)), now);
  // One zone each, so that a swap of missing, inactive and one-way shows.
  decoder.on_panel_frame(vcore::ByteView(buf, frame_bits(buf, 0x0E, 1ull << 32)), now);
  decoder.on_panel_frame(vcore::ByteView(buf, frame_bits(buf, 0x08, 1ull << 39)), now);
  decoder.on_panel_frame(vcore::ByteView(buf, frame_bits(buf, 0x09, 1ull << 63)), now);
  const size_t on[] = {33, 40, 64};
  for (size_t z : on) {
    const vcore::ZoneState *zs = state.zone(z);
    VT_CHECK(zs->open == vcore::Tri::kTrue);
    VT_CHECK(zs->bypass);
    VT_CHECK((zs->missing == vcore::Tri::kTrue) == (z == 33));
    VT_CHECK((zs->inactive == vcore::Tri::kTrue) == (z == 40));
    VT_CHECK((zs->one_way == vcore::Tri::kTrue) == (z == 64));
  }
  const size_t off[] = {1, 32, 34, 63};
  for (size_t z : off) {
    VT_CHECK(state.zone(z)->open != vcore::Tri::kTrue);
    VT_CHECK(!state.zone(z)->bypass);
    VT_CHECK(state.zone(z)->missing != vcore::Tri::kTrue);
  }
}

#endif  // !VT_BAREMETAL

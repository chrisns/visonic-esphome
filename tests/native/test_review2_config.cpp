// fixh: the config-ha review's findings that the engine alone shows
// (the firmware's config-ha review F9 and F11). The review's experiments X4 and X7, made
// tests. The engine runs against the panel double of tests/native/vt_cfg_rig.h.
#include <cstdio>
#include <cstring>
#include <new>

#include "vt_cfg_rig.h"

#if !VCORE_OBSERVER  // nothing is written in an observer build: gate_k01b covers it

namespace {

using vcore::ms_t;

bool changes_panel(vt::Asked what) {
  return what == vt::Asked::kLogin || what == vt::Asked::kWrite || what == vt::Asked::kIndexWrite ||
         what == vt::Asked::kTableWrite || what == vt::Asked::kEnrol || what == vt::Asked::kDelete;
}

// One run of X7: start the operation, let it run for `offset` ms, then decode armed. Returns
// how many frames that change the panel (or log in) reached it after the armed decode.
unsigned armed_at(int op, ms_t offset, bool *ran) {
  alignas(vt::CfgRig) static uint8_t storage[sizeof(vt::CfgRig)];
  vt::CfgRig &rig = *new (storage) vt::CfgRig();
  if (op == 2) {  // a device to remove
    const uint16_t at = rig.panel.record_addr(vcore::MapKind::kZone, 6);
    const uint8_t rec[10] = {0x41, 0x18, 0x2D, 0, 0, 0, 0x97, 0x2B, 0x02, 0xEA};
    for (uint16_t i = 0; i < 10; i++)
      rig.panel.poke(static_cast<uint16_t>(at + i), rec[i]);
  }
  const vcore::CfgRequest r = op == 0   ? vt::cfg_set("EE_MIC_AGC_ENABLE", "1")
                              : op == 1 ? vt::cfg_enrol(6, "104-6329", "1", "5", "4", "1")
                                        : vt::cfg_remove("zone", 6);
  *ran = false;
  unsigned bad = 0;
  if (rig.start(r).ok()) {
    const ms_t t0 = rig.now;
    while (rig.now - t0 < offset && rig.engine->running())
      rig.run_for(5, 5);
    if (rig.engine->running()) {
      *ran = true;
      const ms_t armed = rig.now;
      rig.raw_status = 0x04;
      rig.decode(0x04);
      (void) rig.run_until_done(400000);
      for (size_t i = 0; i < rig.panel.log_count && i < vt::CfgPanel::kLog; i++) {
        const vt::CfgPanel::Entry &e = rig.panel.log[i];
        // A frame that reached the panel later than one latency after the decode was written after it.
        if (changes_panel(e.what) && e.at > armed + rig.panel.latency_ms + 5) {
          bad++;
          std::printf("r2h F11:   asked %d at +%lld ms after the armed decode\n", static_cast<int>(e.what),
                      static_cast<long long>(e.at) - static_cast<long long>(armed));
        }
      }
    }
  }
  rig.~CfgRig();
  return bad;
}

}  // namespace

// F11 (X7): the state decodes armed at any moment of a change. Nothing that changes the panel
// leaves after that decode: not between a login and its command either (the review found a
// 3D write, an enrol, a partitions write and a delete 85 to 170 ms after it). The sweep is
// fine enough to land inside the 200 ms between the 3C and the command.
VT_TEST(r2h_nothing_changes_the_panel_after_an_armed_decode) {
  static const char *const kNames[3] = {"set by memory", "enrol", "remove"};
  for (int op = 0; op < 3; op++) {
    unsigned runs = 0, bad_runs = 0;
    for (ms_t offset = 0; offset <= 40000; offset += 125) {
      bool ran = false;
      const unsigned bad = armed_at(op, offset, &ran);
      if (!ran)
        break;
      runs++;
      if (bad != 0) {
        bad_runs++;
        std::printf("r2h F11: %s armed at %llu ms: %u frames after the decode\n", kNames[op], (unsigned long long) offset, bad);
      }
    }
    std::printf("r2h F11: %s: %u runs armed mid-way, %u with a change after the decode\n", kNames[op], runs, bad_runs);
    VT_CHECK(runs > 20);
    VT_CHECK(bad_runs == 0);
  }
}

// F9 (X4): the 10-byte record reads of enrol and remove go through the address gate. In the
// baked maps no record window touches a secret (the review checked all 151), so the gate
// refuses nothing here: this is the guard that keeps it so, and that every record an enrol or
// a remove would read is one the gate lets out. The refusal itself is in check() and in
// attempt_begin() (vc_cfg_engine.cpp, "fixh (F9)").
VT_TEST(r2h_record_reads_agree_with_the_address_gate) {
  unsigned records = 0;
  for (unsigned m = 0; m < vcore::PanelMap::baked(); m++) {
    const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::at(m);
    VT_CHECK(map.ok());
    for (unsigned n = 1; n <= 64; n++) {
      uint16_t cursor = 0;
      for (;;) {
        const vcore::Result<vcore::MapSetting> s = map.value.next_of_device(vcore::MapKind::kZone, n, &cursor);
        if (!s.ok())
          break;
        if (s.value.type() != vcore::MapType::kRfid)
          continue;
        const vcore::Result<vcore::MapAccess> at = vcore::map_access(s.value);
        VT_CHECK(at.ok());
        VT_CHECK(!map.value.is_secret_address(at.value.addr, 10));
        records++;
        break;
      }
    }
  }
  VT_CHECK(records > 0);
  // The gate itself refuses a 10-byte window over the download code, the case the engine
  // now asks about before every memory read.
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::at(0);
  VT_CHECK(map.value.is_secret_address(0x20E - 9, 10) && map.value.is_secret_address(0x20F, 10));
  // An enrol and a remove still run on map 0: the gate lets every record read out.
  alignas(vt::CfgRig) static uint8_t storage[sizeof(vt::CfgRig)];
  vt::CfgRig &rig = *new (storage) vt::CfgRig();
  VT_CHECK(rig.start(vt::cfg_enrol(6, "104-6329")).ok() && rig.run_until_done() &&
           rig.engine->outcome().code == vcore::CfgCode::kOk);
  rig.~CfgRig();
}

#endif  // !VCORE_OBSERVER

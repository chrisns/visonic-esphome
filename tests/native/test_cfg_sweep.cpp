// The cancel sweep of the config engine (coroutine rule 13, core-contracts.md section 6).
//
// vt_sweep.h drives operations that live in the Core's operation table. The engine lives
// beside the line scheduler, which the Core does not hold yet, so its sweep is here, on the
// engine's rig, with the same three parts:
//   1. each operation straight through, with its own check;
//   2. for every instant at which anything happened on the line in that run, the same
//      operation again, cancelled just before the loop pass at that instant, and once just
//      after it;
//   3. after every cancelled run: the operation completed exactly once, the rig is at rest
//      (no mode held, nothing queued, no frame in use, one logout for every login, no login
//      written after the cancel), and the same operation started again succeeds.
#include <cstring>

#include "vt_cfg_rig.h"

#if !VCORE_OBSERVER  // nothing is written in an observer build: gate_k01b covers it

using vcore::CfgCode;
using vcore::ms_t;
using vt::CfgRig;

namespace {

struct CfgSweepCase {
  const char *name;
  vcore::CfgRequest (*request)();
  void (*arrange)(CfgRig &rig);  // may be nullptr
};

vcore::CfgRequest get_index() { return vt::cfg_get("EE_KP_BEEPS_VOL_LEVEL"); }
vcore::CfgRequest get_memory() { return vt::cfg_get("EE_MIC_AGC_ENABLE"); }
vcore::CfgRequest set_index() { return vt::cfg_set("EE_KP_BEEPS_VOL_LEVEL", "2"); }
vcore::CfgRequest set_table() { return vt::cfg_set("EE_ZONE_CHIME+0", "1"); }
vcore::CfgRequest set_memory() { return vt::cfg_set("EE_FLAGS8_BYPASS_MODE", "1"); }
vcore::CfgRequest refresh_core() { return vt::cfg_refresh("core"); }
vcore::CfgRequest refresh_zone() { return vt::cfg_refresh("zone:2"); }
vcore::CfgRequest enrol() { return vt::cfg_enrol(5, "104-6329", "1", "5"); }
vcore::CfgRequest remove_zone() { return vt::cfg_remove("zone", 3); }

void occupied_zone_3(CfgRig &rig) {
  rig.panel.poke(rig.panel.record_addr(vcore::MapKind::kZone, 3), 0x21);
  rig.panel.poke(static_cast<uint16_t>(rig.panel.record_addr(vcore::MapKind::kZone, 3) + 6), 0x97);
}
void busy_once(CfgRig &rig) { rig.panel.busy_replies = 1; }

const CfgSweepCase kCases[] = {
    {"get by index", get_index, nullptr},       {"get by session", get_memory, busy_once},
    {"set by index", set_index, nullptr},       {"set by table", set_table, nullptr},
    {"set by session", set_memory, nullptr},    {"refresh core", refresh_core, nullptr},
    {"refresh zone", refresh_zone, nullptr},    {"enrol", enrol, nullptr},
    {"remove", remove_zone, occupied_zone_3},
};

// Something happened on the line: a frame written or answered, or the operation ended.
size_t activity(const CfgRig &rig) { return rig.sent_count + rig.panel.log_count + static_cast<size_t>(rig.completions); }

void check_rest(CfgRig &rig, ms_t cancelled_at) {
  rig.run_for(25000, 20);
  VT_CHECK(!rig.engine->running());
  VT_CHECK(!rig.line.session_held());
  VT_CHECK(rig.line.queued() == 0);
  VT_CHECK(vcore::FramePool::stats().in_use == 0);
  VT_CHECK(rig.sent_of(0x09) == rig.sent_of(0x0F));  // G-K08
  VT_CHECK(!rig.panel.in_session);
  VT_CHECK(rig.panel.violations == 0);
  // No login after the cancel: an ask that was not granted yet was withdrawn.
  for (size_t i = 0; i < rig.sent_count && i < CfgRig::kWritten; i++)
    VT_CHECK(!(rig.sent[i].type == 0x09 && rig.sent[i].at > cancelled_at));
}

}  // namespace

VT_TEST(ce28_cancel_sweep_every_operation) {
  int runs = 0;
  uint32_t high_water = 0;
  for (const CfgSweepCase &c : kCases) {
    vt::g_where = c.name;
    // 1. Straight through, noting every instant at which something happened.
    static ms_t instants[2048];
    size_t count = 0;
    ms_t start_at = 0;
    {
      CfgRig rig;
      if (c.arrange != nullptr)
        c.arrange(rig);
      start_at = rig.now;
      VT_CHECK(rig.start(c.request()).ok());
      size_t seen = activity(rig);
      bool held = rig.line.session_held();
      while (rig.engine->running() && rig.now < start_at + 400000) {
        rig.now += 5;
        rig.pass();
        // A grant or a release is an instant too: nothing is written in the pass of a grant.
        if ((activity(rig) != seen || rig.line.session_held() != held) && count < sizeof(instants) / sizeof(instants[0]))
          instants[count++] = rig.now - start_at;
        seen = activity(rig);
        held = rig.line.session_held();
      }
      VT_CHECK(rig.engine->outcome().code == CfgCode::kOk);
      VT_CHECK(rig.completions == 1);
      check_rest(rig, rig.now);
    }
    // 2. Cancelled before and after each of those instants, and between the two halves of
    //    the pass at it: after the scheduler has acted (a grant, a reply) and before the
    //    coroutine has seen it.
    for (size_t k = 0; k < count; k++) {
      for (int leg = 0; leg < 3; leg++) {
        const ms_t shift = leg == 1 ? 0 : 5;
        CfgRig rig;
        if (c.arrange != nullptr)
          c.arrange(rig);
        const ms_t t0 = rig.now;
        VT_CHECK(rig.start(c.request()).ok());
        while (rig.engine->running() && rig.now + 5 < t0 + instants[k] + 5 - shift) {
          rig.now += 5;
          rig.pass();
        }
        if (leg == 2 && rig.engine->running()) {
          rig.now += 5;
          rig.pass_line();
        }
        rig.engine->cancel(rig.engine->ticket());
        if (leg == 2)
          rig.pass_coro();
        rig.run_for(5);
        // 3. Exactly once, at rest, and the same operation works again.
        VT_CHECK(rig.completions == 1);
        check_rest(rig, rig.now);
        rig.panel.busy_replies = 0;
        const int before = rig.completions;
        VT_CHECK(rig.start(c.request()).ok());
        VT_CHECK(rig.run_until_done());
        VT_CHECK(rig.completions == before + 1);
        const CfgCode again = rig.engine->outcome().code;
        // An enrol that was cut after the device went on finds the zone occupied, as it must.
        VT_CHECK(again == CfgCode::kOk || (c.request == enrol && again == CfgCode::kZoneOccupied));
        if (vcore::FramePool::stats().high_water > high_water)
          high_water = vcore::FramePool::stats().high_water;
        runs++;
      }
    }
  }
  vt::g_where = "";
  std::printf("config engine cancel sweep: %u operations, %d cancelled runs, pool high water %u of %u blocks\n",
              static_cast<unsigned>(sizeof(kCases) / sizeof(kCases[0])), runs, static_cast<unsigned>(high_water),
              static_cast<unsigned>(vcore::FramePool::kBlocks));
}

#endif  // !VCORE_OBSERVER

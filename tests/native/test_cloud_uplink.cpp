// The cloud uplink as the Core carries it: attach, the routing of TCP events and ticks, the
// keep-alive through the Core's HTTPS slot, and gate G-C23 (no film post without
// cloud.allow_images).
#include <cstring>
#include <new>

#include "vt.h"
#include "vc_cloud_uplink.h"
#include "vc_line.h"
#include "vc_panel_state.h"
#include "vt_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::ms_t;
using vcore::FilmOutcome;

namespace {

class Arena final : public vcore::FilmSource {
 public:
  ByteView film_bytes(uint8_t) override { return ByteView(bytes, 100); }
  uint8_t *film_tail(uint8_t) override { return bytes + 100; }
  void film_done(uint8_t, FilmOutcome outcome) override {
    dones++;
    last = outcome;
  }
  uint8_t bytes[102] = {};
  int dones = 0;
  FilmOutcome last = FilmOutcome::kPosted;
};

struct UplinkCore {
  vt::Rig rig;
  vcore::PanelState state;
  vcore::LineScheduler line{rig.serial, rig.store, state};
  vcore::CloudUplink uplink{rig.core, line};
  Arena arena;
  vcore::CloudUplinkConfig config(bool images) {
    vcore::CloudUplinkConfig c;
    c.host = "127.0.0.1";
    c.port = 5001;
    c.https_port = 8443;
    c.panel_id = "1a2b3c";
    c.flags.allow_images = images;
    return c;
  }
};

UplinkCore &fresh() {
  alignas(UplinkCore) static unsigned char storage[sizeof(UplinkCore)];
  static UplinkCore *u = nullptr;
  if (u != nullptr)
    u->~UplinkCore();
  u = new (storage) UplinkCore();
  return *u;
}

}  // namespace

VT_TEST(uplink_attached_to_the_core_takes_the_tcp_events_and_polls) {
  UplinkCore &u = fresh();
  u.rig.core.attach_cloud(&u.uplink);
  VT_CHECK(u.uplink.start(u.config(false), u.rig.clock.now) == vcore::Status::kOk);
  u.rig.run_cadence(u.rig.clock.now + 2000);
  VT_CHECK(u.uplink.link().up());
  VT_CHECK(u.uplink.link().stats().hellos == 1);
  VT_CHECK(u.rig.core.stats().tcp_events > 0);
  VT_CHECK(u.rig.https.submitted >= 1);  // the keep-alive went through the Core's slot
  VT_CHECK(std::memcmp(u.rig.https.last_head.view().data, "POST /scripts/update.php", 24) == 0);
  ms_t wake = 0;
  VT_CHECK(u.rig.core.next_wake(&wake));
  u.rig.core.attach_cloud(nullptr);
}

VT_TEST(uplink_refuses_to_start_without_where_to_dial) {
  UplinkCore &u = fresh();
  vcore::CloudUplinkConfig c = u.config(false);
  c.host = nullptr;
  VT_CHECK(u.uplink.start(c, u.rig.clock.now) == vcore::Status::kBadArgument);
  c = u.config(false);
  c.panel_id = "";
  VT_CHECK(u.uplink.start(c, u.rig.clock.now) == vcore::Status::kBadArgument);
}

// G-C23: capture files are posted only with cloud.allow_images. The file is told back as not
// posted at once; the panel's image acknowledgements are the master's and do not depend on it.
VT_TEST(gate_c23_no_post_without_images_flag) {
  UplinkCore &u = fresh();
  u.rig.core.attach_cloud(&u.uplink);
  u.uplink.set_film_source(&u.arena);
  VT_CHECK(u.uplink.start(u.config(false), u.rig.clock.now) == vcore::Status::kOk);
  u.rig.run_cadence(u.rig.clock.now + 500);
  vcore::FilmPost f;
  f.zone_bcd = 0x03;
  f.count = 1;
  VT_CHECK(u.uplink.post_film(f, u.rig.clock.now));
  VT_CHECK(u.arena.dones == 1 && u.arena.last == FilmOutcome::kNotPosted);
  const uint32_t jobs = u.rig.https.submitted;
  u.rig.run_cadence(u.rig.clock.now + 5000);
  VT_CHECK(std::memcmp(u.rig.https.last_head.view().data, "POST /scripts/pir_film", 22) != 0);
  VT_CHECK(u.uplink.jobs().stats().posts == 0);
  (void) jobs;
  // With the flag the same file is posted.
  UplinkCore &v = fresh();
  v.rig.core.attach_cloud(&v.uplink);
  v.uplink.set_film_source(&v.arena);
  VT_CHECK(v.uplink.start(v.config(true), v.rig.clock.now) == vcore::Status::kOk);
  v.rig.run_cadence(v.rig.clock.now + 500);
  VT_CHECK(v.uplink.post_film(f, v.rig.clock.now));
  v.rig.run_cadence(v.rig.clock.now + 5000);
  VT_CHECK(v.uplink.jobs().stats().posts >= 1);
  v.rig.core.attach_cloud(nullptr);
  u.rig.core.attach_cloud(nullptr);
}

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL

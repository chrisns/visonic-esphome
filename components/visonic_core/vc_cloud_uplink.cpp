// The cloud uplink of Phase 4 (vc_cloud_uplink.h).
#include "vc_cloud_uplink.h"

#include "vc_core.h"

namespace vcore {

CloudUplink::CloudUplink(Core &core, LineScheduler &line)
    : line_(line),
      link_(core.ports().tcp, core.ports().store, core.ports().random, core.ports().log),
      role_(line, link_, core.ports().log, core.timers()),
      jobs_(core.https(), core.ports().random, core.ports().log, core.timers()) {}

Status CloudUplink::start(const CloudUplinkConfig &config, ms_t now) {
  if (config.host == nullptr || config.port == 0 || config.https_port == 0 || config.panel_id == nullptr || config.panel_id[0] == '\0')
    return Status::kBadArgument;  // no default for where the cloud role dials (plan core contract 6)
  flags_ = config.flags;
  role_.configure(config.flags);
  line_.set_user(LineOwner::kCloud, &role_);
  if (config.flags.dry_run) {
    // The role runs and never opens a socket (yaml-schema.md section 3.5).
    started_ = true;
    return Status::kOk;
  }
  CloudLinkConfig link;
  link.host = config.host;
  link.port = config.port;
  link.panel_id = config.panel_id;
  link.start_id = config.start_id;
  link.idle_hello_ms = config.session_keepalive_ms;
  link.cipher = config.cipher;
  link_.start(link, &role_, now);
  UplinkConfig jobs;
  jobs.host = config.host;
  jobs.https_port = config.https_port;
  jobs.keepalive_path = config.keepalive_path;
  jobs.film_path = config.film_path;
  jobs.panel_id = config.panel_id;
  jobs.keepalive = config.keepalive;
  const Status s = jobs_.start(jobs, now);
  started_ = s == Status::kOk;
  return s;
}

bool CloudUplink::post_film(const FilmPost &file, ms_t now) {
  if (!flags_.allow_images) {
    jobs_.skip(file);  // G-C23: never posted; the panel is still acknowledged and HA still served
    return true;
  }
  return jobs_.post(file, now);
}

void CloudUplink::tick(ms_t now) {
  if (!started_)
    return;
  role_.tick(now);
  link_.tick(now);
  jobs_.tick(now);
}

bool CloudUplink::next_wake(ms_t *out) const {
  if (!started_)
    return false;
  bool any = false;
  ms_t at = 0;
  ms_t t = 0;
  if (role_.next_wake(&t)) {
    at = t;
    any = true;
  }
  if (link_.next_wake(&t) && (!any || t < at)) {
    at = t;
    any = true;
  }
  if (jobs_.next_wake(&t) && (!any || t < at)) {
    at = t;
    any = true;
  }
  if (any)
    *out = at;
  return any;
}

}  // namespace vcore

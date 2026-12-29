#pragma once
// CloudUplink: the cloud role of Phase 4 as one piece the Core can carry. It owns the TCP 5001
// session (CloudLink), the admit path and the reply forwarding on the line scheduler
// (CloudRole), and the HTTPS jobs: the keep-alive and the streamed film posts (UplinkJobs).
//
// It does not own the line scheduler, the master or the capture arena: those are Phase 3b's.
// The owner of the scheduler builds the uplink with it, attaches it to the Core
// (Core::attach_cloud), and tells it what the master knows:
//
//   set_paused       the cloud pause of line-scheduler.md section 7.4: the master is starting
//                    or in its own download, flood silence, the panel unreachable. The 5001
//                    link is held down and nothing is admitted (G-C22). The keep-alive goes on.
//   set_reachable    R-15: while the panel is unreachable the keep-alive stops too, so the app
//                    shows the panel offline.
//   on_panel_changed the panel may have changed: the download cache is forgotten.
//   take_capture_tag a capture header for this zone came: was it the cloud's? (film-streaming.md
//                    section 3)
//   post_film        a file of a cloud capture is READY with its count known (section 5)
//
// Every input comes through the Core's entry points (on_tcp, on_https_done, tick).

#include <cstddef>
#include <cstdint>

#include "vc_cloud_link.h"
#include "vc_cloud_role.h"
#include "vc_line.h"
#include "vc_uplink_https.h"

namespace vcore {

class Core;

struct CloudUplinkConfig {
  const char *host = nullptr;
  uint16_t port = 0;           // the session port (5001)
  uint16_t https_port = 0;     // the keep-alive and film port (8443)
  const char *panel_id = "";   // six hex digits, a build secret
  uint16_t start_id = kCloudStartId;
  ms_t session_keepalive_ms = 0;
  const char *keepalive_path = "/scripts/update.php";
  const char *film_path = "/scripts/pir_film.php";
  bool keepalive = true;
  AesCbc *cipher = nullptr;    // DC-09 when `cloud.encryption_key` is set
  CloudFlags flags;
};

class CloudUplink {
 public:
  CloudUplink(Core &core, LineScheduler &line);
  CloudUplink(const CloudUplink &) = delete;
  CloudUplink &operator=(const CloudUplink &) = delete;

  Status start(const CloudUplinkConfig &config, ms_t now);

  void set_paused(bool paused, ms_t now) { role_.set_paused(paused, now); }
  void moved(ms_t now) { link_.moved(now); }
  void set_reachable(bool reachable, ms_t now) { jobs_.set_panel_reachable(reachable, now); }
  void set_wall(WallTime wall, ms_t now) { link_.set_wall(wall, now); }
  void set_panel_map(const PanelMap *map) { role_.set_panel_map(map); }
  void on_panel_changed() { role_.on_panel_changed(); }
  bool take_capture_tag(uint8_t zone, ms_t now) { return role_.take_capture_tag(zone, now); }
  bool take_written_command(Command *command, uint8_t *zone) { return role_.take_written_command(command, zone); }
  void set_film_source(FilmSource *source) { jobs_.set_film_source(source); }
  // A file of a capture the cloud asked for. Posted only with cloud.allow_images (G-C23).
  // False: the queue is full, keep the file and offer it again.
  bool post_film(const FilmPost &file, ms_t now);
  bool images_allowed() const { return flags_.allow_images; }
  bool dry_run() const { return flags_.dry_run; }  // haent: `Cloud state` says so

  // From the Core's entry points.
  void on_tcp(TcpEvent event, ByteView bytes, ms_t now) { link_.on_tcp(event, bytes, now); }
  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  CloudLink &link() { return link_; }
  CloudRole &role() { return role_; }
  UplinkJobs &jobs() { return jobs_; }
  const CloudLink &link() const { return link_; }
  const CloudRole &role() const { return role_; }
  const UplinkJobs &jobs() const { return jobs_; }

 private:
  LineScheduler &line_;
  CloudLink link_;
  CloudRole role_;
  UplinkJobs jobs_;
  CloudFlags flags_;
  bool started_ = false;
};

}  // namespace vcore

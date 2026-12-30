// The integration of the cloud uplink, the master's capture arena and the capture shelf
// (vc_cloud_side.h). New design, no Python oracle: film-streaming.md sections 2 to 7.
#include "vc_cloud_side.h"

#include <cstring>

#include "vc_core.h"
#include "vc_map.h"

namespace vcore {

static_assert(PanelMaster::kHaCaptureExpectMs == kCaptureExpectMs, "one wait for the capture that follows a request");

CloudSide::CloudSide(Core &core)
    : core_(core), arena_(core.link().arena), uplink_(core, core.link().line), shelf_(*this) {}

Status CloudSide::start(const CloudUplinkConfig &config, bool cloud, ms_t now) {
  now_ = now;
  PanelLink &link = core_.link();
  link.decoder.set_capture_sink(this);
  link.master.set_ack_pacer(this);
  link.model.set_capture_namer(this);
  shelf_.set_nonce(static_cast<uint16_t>(core_.ports().random.next_u32()));
  core_.attach_side(this);
  started_ = true;
  cloud_ = cloud;
  if (!cloud)
    return Status::kOk;
  uplink_.set_film_source(this);
  const Status s = uplink_.start(config, now);
  if (s != Status::kOk) {
    cloud_ = false;
    return s;
  }
  core_.attach_cloud(&uplink_);
  return Status::kOk;
}

void CloudSide::set_bearers(BearerPort *port, const BearerConfig &config, ms_t now) {
  bearers_ = port;
  bearer_.start(config, now);
  if (port != nullptr)
    port->select(bearer_.active());
}

void CloudSide::feed_bearer(ms_t now) {
  bool reached = false;
  if (bearers_->probe_take(&reached))
    bearer_.probe_ended(reached);
  BearerInputs in;
  in.primary_up = bearers_->link_up(Bearer::kPrimary);
  in.backup_up = bearers_->link_up(Bearer::kBackup);
  // Proof is a frame of the cloud on the session, or a good keep-alive, whichever is later.
  const UplinkJobs::Stats &js = uplink_.jobs().stats();
  in.have_good = uplink_.link().last_good(&in.good_at);
  if (js.have_poll_ok && (!in.have_good || js.last_poll_ok_ms > in.good_at)) {
    in.have_good = true;
    in.good_at = js.last_poll_ok_ms;
  }
  in.failures = uplink_.link().stats().connect_failures + js.poll_failures;
  if (bearer_.step(in, now)) {
    const bool backup = bearer_.active() == Bearer::kBackup;
    core_.ports().log.text(LogLevel::kWarn, backup ? "cloud: moved to LTE" : "cloud: moved back to Wi-Fi");
    // The adapter first: the dial that moved() allows goes out on the new network.
    bearers_->select(bearer_.active());
    uplink_.moved(now);
  }
  if (bearer_.probe_due(now)) {
    bearer_.probe_started(now);
    if (!bearers_->probe_start())
      bearer_.probe_ended(false);
  }
}

void CloudSide::feed(ms_t now) {
  now_ = now;
  shelf_.tick(now);
  if (!cloud_)
    return;
  PanelLink &link = core_.link();
  // S7: the cloud's commands that reached the panel, to the surface (who=cloud).
  Command command;
  uint8_t command_zone = 0;
  while (uplink_.take_written_command(&command, &command_zone))
    link.model.note_cloud_command(command, command_zone);
  const PanelState &st = link.state;
  // R-15: the panel is reachable while frames come from it.
  const bool reachable = link.master.started() && st.up() && st.frame_at() != 0 && now - st.frame_at() < kPanelSilentMs;
  if (reachable != reachable_) {
    reachable_ = reachable;
    uplink_.set_reachable(reachable, now);
  }
  // The cloud pause (line-scheduler.md section 7.4).
  const bool paused = !master_mode_running(st.mode()) || link.master.download_mode() || link.line.flood_silent() || !reachable;
  if (paused != paused_) {
    paused_ = paused;
    uplink_.set_paused(paused, now);
  }
  // The panel may have changed: a session ended, or a command or config write reached it
  // (the scheduler counts both), or the master started again.
  const uint32_t changes = link.line.panel_changes() + link.master.stats().restarts;
  if (changes != changes_seen_) {
    changes_seen_ = changes;
    uplink_.on_panel_changed();
  }
  // The settings map, once the panel has said its type (the code-read gate, G-C24).
  if (!map_set_ && link.decoder.panel_type() != 0) {
    for (unsigned i = 0; i < PanelMap::baked(); i++) {
      const Result<PanelMap> map = PanelMap::at(i);
      if (map.ok() && map.value.panel_type() == link.decoder.panel_type()) {
        static PanelMap held;  // the map is a view of the baked tables: one copy is kept
        held = map.value;
        uplink_.set_panel_map(&held);
        map_set_ = true;
        break;
      }
    }
  }
  // DC-09 stamps come from the wall clock the adapter gives.
  const WallTime wall = core_.ports().clock.wall();
  if (wall.valid)
    uplink_.set_wall(wall, now);
  // haent: what Home Assistant's cloud entities say. Before this nothing fed them.
  CloudHealthIn in;
  in.on = true;
  in.paused = paused_;
  in.dry_run = uplink_.dry_run();
  in.panel_reachable = reachable_;
  in.link = uplink_.link().state();
  in.last_close = uplink_.link().last_close();
  in.dial_failed = uplink_.link().dial_failed();
  in.have_session_ok = uplink_.link().last_good(&in.session_ok_ms);
  const UplinkJobs::Stats &js = uplink_.jobs().stats();
  in.have_poll_ok = js.have_poll_ok;
  in.poll_ok_ms = js.last_poll_ok_ms;
  in.poll_failures_in_a_row = js.poll_failures_in_a_row;
  in.now = now;
  const CloudHealth h = cloud_health(in);
  link.model.set_cloud(h.link, h.stage);
  if (bearers_ != nullptr)
    feed_bearer(now);
}

CloudHealth cloud_health(const CloudHealthIn &in) {
  CloudHealth out;
  if (!in.on)
    return out;
  // A stamp from later in this pass than `now` (a completion carries the clock's own now) is
  // fresh, not 2^64 ms old.
  const bool poll_fresh = in.have_poll_ok && (in.poll_ok_ms >= in.now || in.now - in.poll_ok_ms < kCloudHealthyMs);
  const bool session_fresh = in.have_session_ok && (in.session_ok_ms >= in.now || in.now - in.session_ok_ms < kCloudHealthyMs);
  const bool up = in.link == CloudLinkState::kUp;
  out.link = up || poll_fresh || session_fresh;
  // One word, by precedence. The keep-alive comes before the session, so that a healthy
  // night, with the panel's short sessions coming and going, rests on one word.
  if (in.paused) {
    out.stage = in.panel_reachable ? CloudStage::kPaused : CloudStage::kWaitingForPanel;
  } else if (in.dry_run) {
    out.stage = CloudStage::kDryRun;
  } else if (in.poll_failures_in_a_row >= kKeepAliveWarnAfter) {
    out.stage = CloudStage::kErrorKeepAlive;
  } else if (poll_fresh) {
    out.stage = CloudStage::kKeepAliveOk;
  } else if (up || in.link == CloudLinkState::kClosing) {
    out.stage = CloudStage::kInSession;
  } else if (in.link == CloudLinkState::kConnecting) {
    out.stage = CloudStage::kConnecting;
  } else if (session_fresh) {
    out.stage = CloudStage::kIdle;
  } else if (in.dial_failed) {
    out.stage = CloudStage::kErrorConnect;
  } else {
    switch (in.last_close) {
      case CloudClose::kNoAck:
        out.stage = CloudStage::kErrorNoAck;
        break;
      case CloudClose::kNak:
        out.stage = CloudStage::kErrorNak;
        break;
      case CloudClose::kWatchdog:
        out.stage = CloudStage::kErrorWatchdog;
        break;
      case CloudClose::kClosedByPeer:
        out.stage = CloudStage::kErrorClosed;
        break;
      case CloudClose::kNone:
      case CloudClose::kHangup:
      case CloudClose::kPaused:
      case CloudClose::kStopped:
      case CloudClose::kMoved:
        // Nothing has worked yet, or a hang-up long ago: the next dial is on its way.
        out.stage = CloudStage::kConnecting;
        break;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------- the arena

void CloudSide::release(uint8_t slot) {
  if (slots_[slot].state == SlotState::kHeld)
    shelf_.released(slot);
  slots_[slot] = Slot();
}

bool CloudSide::pick_slot(uint8_t from, ms_t now, uint8_t *out) {
  // An empty slot first, then the oldest file only held for Home Assistant that no fetch
  // reads now (film-streaming.md section 4, rule 1).
  for (size_t k = 0; k < kCaptureSlots; k++) {
    const uint8_t s = static_cast<uint8_t>((from + k) % kCaptureSlots);
    if (slots_[s].state == SlotState::kFree) {
      *out = s;
      return true;
    }
  }
  int best = -1;
  for (size_t k = 0; k < kCaptureSlots; k++) {
    const uint8_t s = static_cast<uint8_t>((from + k) % kCaptureSlots);
    if (slots_[s].state == SlotState::kHeld && !shelf_.pinned(s, now) && (best < 0 || slots_[s].ready_at < slots_[best].ready_at))
      best = s;
  }
  if (best < 0) {
    stats_.no_slot++;
    return false;
  }
  if (shelf_.held(static_cast<uint8_t>(best), now))
    stats_.taken_from_ha++;
  release(static_cast<uint8_t>(best));
  *out = static_cast<uint8_t>(best);
  return true;
}

void CloudSide::header(uint8_t zone, uint8_t zone_byte, uint8_t uid, uint8_t image_id, uint8_t total, ms_t now) {
  if (!cap_.used || cap_.zone != zone || cap_.uid != uid || now - cap_.last_at >= kCaptureIdleMs) {
    // A new capture: the key is the zone and the capture id together (film:160-161), and the
    // same key after kCaptureIdleMs with nothing heard is a new capture too (FS-13).
    cap_ = Capture();
    cap_.used = true;
    cap_.zone = zone;
    cap_.zone_byte = zone_byte;
    cap_.uid = uid;
    cap_.id = shelf_.new_capture_id();
    cap_.cloud = cloud_ && uplink_.take_capture_tag(zone, now);  // binary, as the AD 0B carried it (not the BCD header byte)
    cap_.ha = !cap_.cloud && core_.link().master.take_ha_capture(zone, now);
    if (cap_.cloud)
      stats_.cloud_captures++;
  }
  cap_.last_at = now;
  filling_image_ = image_id;
  if (total != 0xFF && total != 0 && cap_.count == 0) {
    cap_.count = total;
    // The count is known: the first file, which waited for it, goes now (section 5).
    for (uint8_t s = 0; s < kCaptureSlots; s++)
      if (slots_[s].state == SlotState::kWaitCount)
        post(s, now);
  }
}

void CloudSide::file_started(uint8_t slot, ms_t now) {
  (void) now;
  if (slot >= kCaptureSlots)
    return;
  if (slots_[slot].state == SlotState::kHeld)
    shelf_.released(slot);
  slots_[slot] = Slot();
  slots_[slot].state = SlotState::kFilling;
  slots_[slot].image_id = filling_image_;
}

void CloudSide::file_dropped(uint8_t slot, ms_t now) {
  (void) now;
  if (slot < kCaptureSlots && slots_[slot].state == SlotState::kFilling)
    slots_[slot] = Slot();
}

void CloudSide::file_ready(uint8_t slot, uint16_t size, bool audio, bool last, ms_t now) {
  if (last && slot < kCaptureSlots && slots_[slot].state == SlotState::kFilling)
    stats_.captures_done++;
  if (slot >= kCaptureSlots || slots_[slot].state != SlotState::kFilling)
    return;
  Slot &s = slots_[slot];
  s.size = size;
  s.audio = audio;
  s.ready_at = now;
  stats_.files++;
  const uint16_t bit = static_cast<uint16_t>(1u << (s.image_id & 0x0F));
  if ((cap_.seen & bit) != 0) {
    // A resend of a file already in hand or posted (rule 3): taken no further.
    stats_.duplicates++;
    CaptureName n;
    n.resend = true;
    n.last = last;
    name(n);
    s = Slot();
    return;
  }
  cap_.seen = static_cast<uint16_t>(cap_.seen | bit);
  cap_.lost = static_cast<uint16_t>(cap_.lost & ~bit);  // F6: read past once, kept now
  const CaptureOrigin origin = cap_.cloud ? CaptureOrigin::kCloud : cap_.ha ? CaptureOrigin::kHa : CaptureOrigin::kPanel;
  const uint8_t index = shelf_.offered(cap_.id, s.image_id, cap_.zone, origin,
                                       audio ? CaptureFileType::kAudio : CaptureFileType::kImage, slot, now);
  CaptureName n;
  n.capture_id = cap_.id;
  n.index = index;
  n.count = cap_.count;
  n.origin = origin;
  n.last = last;
  name(n);
  if (index != 0)
    stats_.offered++;
  s.state = SlotState::kHeld;
  if (!cap_.cloud || !uplink_.images_allowed())
    return;
  // The poster needs two spare bytes after the file for its closing CRLF.
  if (static_cast<size_t>(size) + 2 > kCaptureSlotBytes) {
    stats_.post_refused++;
    return;
  }
  if (cap_.count == 0) {
    s.state = SlotState::kWaitCount;
    return;
  }
  post(slot, now);
}

// F6: a good file that found no slot. The panel had its acknowledgement; the file is lost
// here. A lost picture of a cloud capture is filled with the next picture posted (R-09,
// film-streaming.md section 6, option B). A lost audio clip cannot be filled.
void CloudSide::file_skipped(uint8_t image_id, bool audio, bool last, ms_t now) {
  (void) now;
  stats_.skipped++;
  if (last)
    stats_.captures_done++;
  if (!cap_.used || audio || image_id == 0)
    return;
  const uint16_t bit = static_cast<uint16_t>(1u << (image_id & 0x0F));
  if ((cap_.seen & bit) == 0)
    cap_.lost = static_cast<uint16_t>(cap_.lost | bit);
}

size_t film_fill_plan(uint16_t lost, uint16_t own, uint8_t *out, size_t cap) {
  size_t n = 0;
  for (uint8_t id = 1; id <= 15 && n < cap; id++) {
    if ((lost & (1u << id)) != 0 && static_cast<uint16_t>(id - 1) < own)
      out[n++] = id;
  }
  return n;
}

// A picture still in the arena to fill a lost index with when the file being posted is the
// audio clip: the newest kept picture of the capture. -1: none.
int CloudSide::fill_source(uint8_t not_slot) const {
  int best = -1;
  for (uint8_t s = 0; s < kCaptureSlots; s++) {
    const Slot &x = slots_[s];
    if (s == not_slot || x.audio || x.image_id == 0 || (x.state != SlotState::kHeld && x.state != SlotState::kCloud))
      continue;
    if (best < 0 || x.image_id > slots_[best].image_id)
      best = s;
  }
  return best;
}

void CloudSide::post(uint8_t slot, ms_t now) {
  Slot &s = slots_[slot];
  // The picture with id k is index k-1; the audio clip is the last index (section 5).
  const uint16_t own = static_cast<uint16_t>(s.audio || s.image_id == 0 ? cap_.count - 1 : s.image_id - 1);
  // F6: the indexes before this one that were lost go first, in index order, with this
  // picture's bytes (or, for the audio clip, the newest picture still held). Each is then
  // taken as posted: a later copy of it from the panel is a resend.
  uint8_t ids[15];
  const size_t n = film_fill_plan(cap_.lost, own, ids, sizeof(ids));
  for (size_t k = 0; k < n; k++) {
    const uint8_t id = ids[k];
    const uint16_t bit = static_cast<uint16_t>(1u << id);
    const int from = s.audio || s.image_id == 0 ? fill_source(slot) : slot;
    if (from < 0 || !post_one(static_cast<uint8_t>(from), static_cast<uint16_t>(id - 1), now))
      break;
    cap_.lost = static_cast<uint16_t>(cap_.lost & ~bit);
    cap_.seen = static_cast<uint16_t>(cap_.seen | bit);
    stats_.filled++;
  }
  (void) post_one(slot, own, now);
}

bool CloudSide::post_one(uint8_t slot, uint16_t index, ms_t now) {
  Slot &s = slots_[slot];
  FilmPost p;
  p.slot = slot;
  p.zone_bcd = cap_.zone_byte;
  p.uid = cap_.uid;
  p.count = cap_.count;
  p.index = index;
  p.audio = s.audio;
  // Counted before the call: the poster may answer at once (film_done from inside post_film).
  s.posts++;
  s.state = SlotState::kCloud;
  if (uplink_.post_film(p, now)) {
    stats_.posted++;
    return true;
  }
  s.posts--;
  if (s.posts == 0)
    s.state = SlotState::kHeld;
  stats_.post_refused++;
  return false;
}

ByteView CloudSide::film_bytes(uint8_t slot) { return ByteView(arena_.data(slot), slots_[slot % kCaptureSlots].size); }

uint8_t *CloudSide::film_tail(uint8_t slot) { return arena_.data(slot) + slots_[slot % kCaptureSlots].size; }

void CloudSide::film_done(uint8_t slot, FilmOutcome outcome) {
  (void) outcome;
  if (slot >= kCaptureSlots)
    return;
  Slot &s = slots_[slot];
  if (s.posts > 0)
    s.posts--;
  if (s.posts == 0 && s.state == SlotState::kCloud)
    s.state = SlotState::kHeld;  // fetchable for Home Assistant until a new file needs it
}

ByteView CloudSide::slot_bytes(uint8_t slot) const {
  return ByteView(arena_.slot[slot % kCaptureSlots], slots_[slot % kCaptureSlots].size);
}

// ---------------------------------------------------------------------------- pacing

bool CloudSide::may_ack(ms_t now) {
  for (uint8_t s = 0; s < kCaptureSlots; s++) {
    const Slot &x = slots_[s];
    if (x.state == SlotState::kFree || (x.state == SlotState::kHeld && !shelf_.pinned(s, now)))
      return true;
  }
  stats_.paced++;
  return false;
}

void CloudSide::pace_expired(ms_t now) {
  (void) now;
  // A file that waits for the count is dropped for the cloud. A file the poster has taken
  // cannot be taken back: the next header then finds no slot and the panel sends it again.
  for (uint8_t s = 0; s < kCaptureSlots; s++) {
    if (slots_[s].state == SlotState::kWaitCount) {
      slots_[s].state = SlotState::kHeld;
      stats_.pace_dropped++;
    }
  }
}

void CloudSide::name(const CaptureName &n) {
  if (name_count_ == kNames) {  // nobody took the oldest: it goes
    name_head_ = (name_head_ + 1) % kNames;
    name_count_--;
  }
  const size_t at = (name_head_ + name_count_) % kNames;
  names_[at] = n;
  name_zone_[at] = cap_.zone;
  name_count_++;
}

bool CloudSide::take_name(uint8_t zone, CaptureName *out) {
  while (name_count_ > 0) {
    const size_t at = name_head_;
    name_head_ = (name_head_ + 1) % kNames;
    name_count_--;
    if (name_zone_[at] == zone) {
      *out = names_[at];
      return true;
    }
  }
  return false;
}

}  // namespace vcore

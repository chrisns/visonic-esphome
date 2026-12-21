// The observer's shadow of the tapped master. The mode steps and timers follow pyvisonic 4.1.6
// at py_visonic_sequencer.py:614-723 (download), 863-884 and 1196-1216 (silence, PowerLink
// lost), 1390-1477 (panel errors, watchdog); py_visonic_message_handling.py:724-751 (PowerLink);
// client_connection_test.py (the baud probe).
#include "vc_tap.h"

namespace vcore {

namespace {

// The connection test's status request: A2 with mask 08 (client_connection_test.py).
bool is_probe(ByteView f) { return f.size >= 5 && f[1] == 0xA2 && f[4] == 0x08; }
// The tapped master's periodic reads: a status request or a B0 data request.
bool is_poll(ByteView f) { return f.size >= 4 && (f[1] == 0xA2 || (f[1] == 0xB0 && f[2] == 0x01)); }

}  // namespace

void TapObserver::start(ms_t now, uint32_t saved_baud) {
  now_ = now;
  running_ = true;
  saved_baud_ = saved_baud;
  probe_tries_ = 0;
  baud_pending_ = false;
  restart();
  set_rate(saved_baud);
}

void TapObserver::restart() {
  dec_.reset_connection(now_);
  down_ = false;
  st_.set_up(true);
  st_.set_mode(MasterMode::kPaused);
  details_since_exit_ = false;
  finish_pending_ = false;
  startup_done_ = false;
  status_in_mode_ = false;
  probing_ = true;
  valid_at_rate_ = false;
  last_rx_ = now_;
  watchdog_at_ = now_;
  powerlink_at_ = now_;
  last_command_ = 0;
  last_tx_ = now_;
  panel_alive_seen_ = false;
}

void TapObserver::stop(ms_t now) {
  now_ = now;
  running_ = false;
  st_.set_up(false);
  st_.set_mode(MasterMode::kStopped);
}

void TapObserver::set_rate(uint32_t baud) {
  if (baud == 0)
    return;
  (void) serial_.set_baud(baud);
  if (baud != baud_) {
    from_panel_.reset();
    from_master_.reset();
  }
  baud_ = baud;
  opened_at_ = now_;
  valid_at_rate_ = false;
}

void TapObserver::push(DecodeEventKind kind) {
  DecodeEvent ev;
  ev.kind = kind;
  ev.at = now_;
  st_.push(ev);
}

void TapObserver::enter(MasterMode mode) {
  if (mode != st_.mode() && (mode == MasterMode::kStandard || mode == MasterMode::kPowerlink)) {
    mode_at_ = now_;
    status_in_mode_ = false;
  }
  st_.set_mode(mode);
}

// The tapped master reports a link problem and closes its port: until it opens it again,
// nothing it holds is shown (the oracle's harness writes "down").
void TapObserver::problem(LinkProblem what) {
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kProblem;
  ev.problem = what;
  ev.at = now_;
  st_.push(ev);
  down_ = true;
  st_.set_up(false);
  finish_pending_ = false;
}

void TapObserver::finish() {
  finish_pending_ = false;
  if (st_.mode() != MasterMode::kDownload || !dec_.finish_download(now_))
    return;
  enter(MasterMode::kStandardPlus);
}

// The shadow is PAUSED or STARTING and the master's traffic shows it is past its download
// (vc_tap.h). How it got there was not heard: no start-up success is raised for it.
void TapObserver::join_running(bool powerlink) {
  probing_ = false;
  valid_at_rate_ = true;
  startup_done_ = true;
  dec_.set_download_mode(false);
  powerlink_at_ = now_;
  watchdog_at_ = now_;
  enter(powerlink ? MasterMode::kPowerlink : MasterMode::kStandardPlus);
}

void TapObserver::on_bytes(Dir dir, ByteView bytes, ms_t now) {
  now_ = now;
  if (!running_)
    return;
  reading_ = dir;
  if (dir == Dir::kFromPanel) {
    last_rx_ = now;
    from_panel_.feed(bytes, now, *this);
  } else {
    from_master_.feed(bytes, now, *this);
  }
}

void TapObserver::on_read(const PanelReadEvent &event) {
  if (reading_ == Dir::kToPanel) {
    if (event.what == PanelRead::kFrame || event.what == PanelRead::kUnknownFrame)
      master_frame(event.frame);
    return;
  }
  panel_frame(event);
}

void TapObserver::panel_frame(const PanelReadEvent &event) {
  if (down_)
    return;
  if (event.what == PanelRead::kDamaged) {
    dec_.on_damaged(event.frame, now_);
    if (dec_.flags().crc_problem) {
      dec_.clear_flags();
      down_ = true;
      st_.set_up(false);
    }
    return;
  }
  if (event.what != PanelRead::kFrame)
    return;
  if (probing_ && event.frame.size > 1 && event.frame[1] == 0xA5) {
    // The connection test ends on the first status frame (client_connection_test.py:176-183).
    probing_ = false;
    valid_at_rate_ = true;
    if (baud_ != saved_baud_) {
      DecodeEvent ev;
      ev.kind = DecodeEventKind::kBaudSaved;
      ev.baud = baud_;
      ev.at = now_;
      st_.push(ev);
      saved_baud_ = baud_;
    }
    enter(MasterMode::kStarting);
  }
  const bool was_known = st_.state_known() && st_.state_at() == now_;
  dec_.on_panel_frame(event.frame, now_);
  PanelDecoder::Flags &f = dec_.flags();
  if (f.panel_details)
    details_since_exit_ = true;
  if (f.ack_any || f.ab_seen || f.b0_seen || f.status_seen)
    watchdog_at_ = now_;
  if (f.panel_keepalive || f.b0_seen)
    powerlink_at_ = now_;
  // The panel's keep-alive: a master past its download answers it with its own.
  if (f.panel_keepalive || f.keepalive_unexpected) {
    panel_alive_seen_ = true;
    panel_alive_at_ = now_;
  }
  if (f.powerlink_now)
    enter(MasterMode::kPowerlink);
  if (st_.state_known() && st_.state_at() == now_ && !was_known)
    status_in_mode_ = true;
  if (f.access_denied && (last_command_ == 0xA1)) {
    watchdog_at_ = now_;
    push(DecodeEventKind::kPinRejected);
  }
  dec_.clear_flags();
  if (st_.mode() == MasterMode::kDownload && !finish_pending_ && dec_.download_complete()) {
    finish_pending_ = true;
    finish_at_ = now_ + kTapFinishMs;
  }
}

void TapObserver::master_frame(ByteView frame) {
  if (frame.size < 4)
    return;
  const uint8_t type = frame[1];
  if (type == 0xAB && frame.size > 3 && (frame[2] == 0x03 || frame[2] == 0x0A) && !down_ &&
      (st_.mode() == MasterMode::kPaused || st_.mode() == MasterMode::kStarting))
    join_running(frame[2] == 0x03 && panel_alive_seen_ && now_ - panel_alive_at_ <= kTapAliveAnswerMs);
  if (is_probe(frame)) {
    if (down_ || (!probing_ && now_ - last_tx_ >= kTapRestartQuietMs)) {
      // The tapped master has started again: what it held is gone.
      restart();
      probe_tries_ = 0;
    }
    if (probing_) {
      // Each request of a probe is made at the next rate: the saved one, then the other.
      if (probe_tries_ % kBaudProbeTries == 0)
        set_rate(saved_baud_);
      else
        set_rate(baud_ == 38400 ? 9600 : 38400);
      probe_tries_++;
    }
  }
  last_tx_ = now_;
  if (type != 0x02)
    last_command_ = type;
  switch (type) {
    case 0x24:  // a login: after the panel has described itself, the download begins
      if (details_since_exit_ && st_.mode() != MasterMode::kDownload) {
        enter(MasterMode::kDownload);
        dec_.set_download_mode(true);
        dec_.begin_download();
        PartitionState &p = st_.partition_rw();
        p.status = PartitionStatus::kDownloading;
        p.source = -1;
        st_.touch();
      }
      break;
    case 0x3E:  // a block read written after every block arrived: pyvisonic has built the
                // download on its tick and reads a late block again (MO-27)
      if (finish_pending_)
        finish();
      break;
    case 0x0F:  // EXIT
      if (st_.mode() == MasterMode::kDownload) {
        if (dec_.download_complete()) {
          finish();
        } else {
          // The download ran out of time: pyvisonic falls to Standard mode.
          dec_.set_download_mode(false);
          push(DecodeEventKind::kDownloadTimeout);
          enter(MasterMode::kStandard);
        }
      }
      details_since_exit_ = false;
      break;
    case 0xAD:  // AD 0B: an image request, zone in byte 3
      if (frame.size > 4 && frame[2] == 0x0B)
        dec_.capture_requested(frame[3], now_);
      break;
    case 0xB0:  // B0 00 41: the set-baud write
      if (frame.size > 4 && frame[2] == 0x00 && frame[3] == 0x41) {
        baud_pending_ = true;
        baud_at_ = now_ + kBaudRerateMs;
      }
      break;
    default:
      break;
  }
  const MasterMode mode = st_.mode();
  if (!startup_done_ && is_poll(frame) && !is_probe(frame) && (mode == MasterMode::kPowerlink || mode == MasterMode::kStandard) &&
      status_in_mode_ && now_ - mode_at_ >= kTapTickMs) {
    startup_done_ = true;
    push(DecodeEventKind::kStartupSuccess);
  }
  // pyvisonic writes STATUS (A2 3F) or RESTORE (AB 06) when it restarts its watchdog
  // (py_visonic_despatcher.py:158-171). After 120 ticks with nothing that reset it, that write
  // is the watchdog's retry (py_visonic_sequencer.py:1431-1477).
  const bool restore = (type == 0xA2 && frame.size >= 5 && frame[4] == 0x3F) || (type == 0xAB && frame.size >= 3 && frame[2] == 0x06);
  if (restore) {
    if (master_mode_running(mode) && now_ - watchdog_at_ >= kTapWatchdogMs)
      push(DecodeEventKind::kWatchdogTimeout);
    watchdog_at_ = now_;
  }
}

void TapObserver::tick(ms_t now) {
  now_ = now;
  if (!running_)
    return;
  if (baud_pending_ && now >= baud_at_) {
    baud_pending_ = false;
    set_rate(38400);
    DecodeEvent ev;
    ev.kind = DecodeEventKind::kBaudSaved;
    ev.baud = 38400;
    ev.at = now;
    st_.push(ev);
    saved_baud_ = 38400;
  }
  if (finish_pending_ && now >= finish_at_)
    finish();
  if (!down_ && !probing_) {
    if (st_.mode() == MasterMode::kPowerlink && now - powerlink_at_ >= kTapPowerlinkLostMs) {
      enter(MasterMode::kStandardPlus);
      problem(LinkProblem::kNoPowerlinkForPeriod);
    } else if (now - last_rx_ >= kTapSilentMs) {
      problem(LinkProblem::kNoDataFromPanel);
    }
  }
  dec_.tick(now);
}

bool TapObserver::next_wake(ms_t *out) const {
  bool any = false;
  ms_t best = 0;
  const auto take = [&](ms_t at) {
    if (!any || at < best)
      best = at;
    any = true;
  };
  if (running_ && baud_pending_)
    take(baud_at_);
  if (running_ && finish_pending_)
    take(finish_at_);
  if (running_ && !down_ && !probing_) {
    if (st_.mode() == MasterMode::kPowerlink)
      take(powerlink_at_ + kTapPowerlinkLostMs);
    take(last_rx_ + kTapSilentMs);
  }
  const PartitionState &p = st_.partition();
  if (p.alarm_timer_at != 0)
    take(p.alarm_timer_at);
  if (p.intruder_timer_at != 0)
    take(p.intruder_timer_at);
  if (any)
    *out = best;
  return any;
}

}  // namespace vcore

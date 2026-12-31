// The scripted panel of the Phase 3b rule tests (vt_panel_sim.h).
#include "vt_panel_sim.h"

#if !defined(VT_BAREMETAL)

#include <cstring>

#include "vc_panel_frame.h"
#include "vt_jsonl.h"

namespace vt {

namespace {

constexpr int64_t kGapMs = 10000;  // the panel's session gap (mock-panel.md D05)
constexpr int64_t kReplyMs = 20;   // how long the panel takes to answer

size_t build(const uint8_t *body, size_t len, uint8_t *out) {
  out[0] = 0x0D;
  std::memcpy(out + 1, body, len);
  out[len + 1] = vcore::panel_checksum(vcore::ByteView(body, len));
  out[len + 2] = 0x0A;
  return len + 3;
}

bool armed_raw(uint8_t s) { return s != 0x00 && s != 0x06 && s != 0x08; }  // disarmed, user test, installer read "not armed"

}  // namespace

PanelSim::PanelSim() {
  // MO-03's memory image: every 3F the panel sent in that trace, by address.
  JsonFile file("tests/scenarios/mo_03_zone_open_close.jsonl");
  JsonLine line;
  while (file.next(&line) && block_count_ < 32) {
    if (!line.str_equals("ch", "panel") || !line.str_equals("dir", "rx"))
      continue;
    uint8_t buf[200];
    size_t len = 0;
    if (!line.get_hex("hex", buf, sizeof(buf), &len) || len < 6 || buf[1] != 0x3F || len > sizeof(blocks_[0].frame))
      continue;
    Block &b = blocks_[block_count_++];
    b.addr = static_cast<uint16_t>(buf[2] | (buf[3] << 8));
    b.len = buf[4];
    std::memcpy(b.frame, buf, len);
    b.frame_len = static_cast<uint8_t>(len);
  }
}

void PanelSim::queue(const uint8_t *frame, size_t len, int64_t at) {
  if (count_acks && len > 1 && (frame[1] == 0xA5 || frame[1] == 0xB0 || frame[1] == 0xAB || frame[1] == 0xA7))
    acks_owed++;  // fixm
  for (Out &o : out_) {
    if (o.used)
      continue;
    o.used = true;
    o.at = at;
    o.len = static_cast<uint8_t>(len);
    std::memcpy(o.bytes, frame, len);
    return;
  }
}

void PanelSim::say(vcore::ByteView frame, int64_t at) { queue(frame.data, frame.size, at); }

void PanelSim::ack(int64_t at, bool plink) {
  static const uint8_t kPlain[] = {0x0D, 0x02, 0xFD, 0x0A};
  static const uint8_t kPlink[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
  if (plink)
    queue(kPlink, sizeof(kPlink), at);
  else
    queue(kPlain, sizeof(kPlain), at);
}

void PanelSim::say_status(int64_t at) {
  // A5 04: status, flags (ready), no zone event.
  const uint8_t body[] = {0xA5, 0x00, 0x04, status, status_flags, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  uint8_t f[20];
  queue(f, build(body, sizeof(body), f), at);
}

void PanelSim::say_keepalive(int64_t at) {
  static const uint8_t kAlive[] = {0x0D, 0xAB, 0x03, 0x00, 0x1E, 0x00, 0x31, 0x2E, 0x31, 0x35, 0x00, 0x00, 0x43, 0x2B, 0x0A};
  queue(kAlive, sizeof(kAlive), at);
}

void PanelSim::b0_state(int64_t at) {
  // B0 03 24: panel bytes, the panel's clock, one partition (vc_decode.cpp decode_24).
  const int64_t days = clock_s / 86400;
  const int64_t sod = clock_s % 86400;
  // civil date of `days` (Howard Hinnant)
  int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const int64_t doe = z - era * 146097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t d = doy - (153 * mp + 2) / 5 + 1;
  const int64_t m = mp < 10 ? mp + 3 : mp - 9;
  const int64_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
  const uint8_t body[] = {0xB0, 0x03, 0x24, 0x1A, 0xFF, 0x08, 0xFF, 0x15, 0, 0, 0, 0, 0, 0, 0, 0,
                          static_cast<uint8_t>(sod % 60), static_cast<uint8_t>((sod / 60) % 60), static_cast<uint8_t>(sod / 3600),
                          static_cast<uint8_t>(d), static_cast<uint8_t>(m), static_cast<uint8_t>(y - 2000), 0x00, 0x00, 0x01,
                          static_cast<uint8_t>(installer_after_session && session ? 0x08 : status), 0x81, 0x00, 0x00, 0x42, 0x43};
  uint8_t f[48];
  queue(f, build(body, sizeof(body), f), at);
}

void PanelSim::block(uint16_t addr, uint8_t len, int64_t at) {
  for (int i = 0; i < block_count_; i++) {
    if (blocks_[i].addr == addr && blocks_[i].len == len) {
      queue(blocks_[i].frame, blocks_[i].frame_len, at);
      return;
    }
  }
}

#if !VCORE_OBSERVER
vcore::Status PanelSim::transmit(vcore::ByteView bytes) {
  frame_from_master(bytes);
  return vcore::Status::kOk;
}
#endif

void PanelSim::frame_from_master(vcore::ByteView f) {
  if (f.size < 4 || f[0] != 0x0D)
    return;
  if (!powered) {
    frames_while_off++;
    session = false;
    return;
  }
  if (port_baud_ != baud)
    return;  // noise at the other rate
  frames_heard++;
  const int64_t t = now_ + kReplyMs;
  const uint8_t type = f[1];
  const bool session_frame = type == 0x24 || type == 0x3E || type == 0x0F || type == 0x0B || type == 0x02 || type == 0x46;
  if (session && !session_frame)
    frames_in_session_foreign++;
  switch (type) {
    case 0x02:
      if (count_acks)
        acks_heard++;  // fixm
      return;
    case 0x0F:
      exits++;
      if (last_time_write_ms >= 0 && time_write_to_exit_ms < 0)
        time_write_to_exit_ms = now_ - last_time_write_ms;
      if (session)
        last_exit_ms = now_;
      session = false;
      ack(t, false);
      return;
    case 0x0B:
      ack(t, false);
      return;
    case 0x24: {
      logins++;
      last_login_ms = now_;
      if (!first_code_known) {
        first_code_known = true;
        first_code[0] = f[4];
        first_code[1] = f[5];
      } else if (f[4] != first_code[0] || f[5] != first_code[1]) {
        logins_other_code++;
      }
      if (armed_raw(status))
        logins_while_armed++;
      if (last_exit_ms >= 0 && now_ - last_exit_ms < kGapMs)
        logins_in_gap++;
      if (!answer_logins)
        return;
      if (deny_logins || f[4] != download_code[0] || f[5] != download_code[1]) {
        if (f[4] != download_code[0] || f[5] != download_code[1])
          logins_wrong_code++;
        static const uint8_t kDenied[] = {0x0D, 0x08, 0xF7, 0x0A};
        queue(kDenied, sizeof(kDenied), t);
        return;
      }
      if (!session) {
        session = true;
        session_opened_ms = now_;
      }
      ack(t, false);
      const uint8_t k3C[] = {0x3C, 0xFD, 0x0A, 0x00, 0x00, 0x3F, panel_type, 0x01, 0x00, 0x00, 0x00};
      uint8_t f3c[16];
      queue(f3c, build(k3C, sizeof(k3C), f3c), t + 9);
      return;
    }
    case 0x3E:
      blocks_asked++;
      ack(t, false);
      if (session && answer_blocks)
        block(static_cast<uint16_t>(f[2] | (f[3] << 8)), f[4], t + 20);
      return;
    case 0x46:
      time_writes++;
      if (last_time_write_ms < 0 && last_login_ms >= 0)
        login_to_time_write_ms = now_ - last_login_ms;
      last_time_write_ms = now_;
      if (session && f.size >= 11) {
        // 46 F8 00 sec min hour day month year: the panel's clock is set.
        const int y = 2000 + f[9], mo = f[8], d = f[7];
        const int yy = y - (mo <= 2 ? 1 : 0);
        const int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
        const int64_t yoe = yy - era * 400;
        const int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        clock_s = (era * 146097 + doe - 719468) * 86400 + f[6] * 3600 + f[5] * 60 + f[4];
      }
      ack(t, false);
      return;
    case 0xA2:
      ack(t, true);
      say_status(t + 9);
      return;
    case 0xA1: {
      if (deny_commands) {  // fixm: MO-45's refusal
        static const uint8_t kRefused[] = {0x0D, 0x08, 0xF7, 0x0A};
        queue(kRefused, sizeof(kRefused), t);
        return;
      }
      ack(t, true);
      const uint8_t mode = f[4];
      if (mode == 0x00) {
        disarms++;
        status = 0x00;
      } else if (mode == 0x05 || mode == 0x04 || mode == 0x14 || mode == 0x15) {
        arms++;
        status = mode == 0x04 || mode == 0x14 ? 0x04 : 0x05;
      }
      say_status(t + 9);
      return;
    }
    case 0xAB: {
      // 0D AB body(11) checksum 0A: which checksum the master chose (py_checksum.py).
      if (f.size >= 4) {
        const vcore::ByteView body(f.data + 1, f.size - 3);
        unsigned sum = 0;
        for (size_t i = 0; i < body.size; i++)
          sum += body[i];
        const unsigned alt = 256u - (sum % 255u) == 256u ? 1u : 256u - (sum % 255u);
        if (f[f.size - 2] == vcore::panel_checksum(body))
          ab_plain++;
        else if (f[f.size - 2] == static_cast<uint8_t>(alt))
          ab_alt++;
      }
      ack(t, true);
      if (f.size > 3 && f[2] == 0x0A && f[4] == 0x00) {
        enrols++;
        if (keepalive_after_enrol && !enrolled_) {
          enrolled_ = true;
          next_keepalive_ = t + 2000;  // then every 30 s, as an enrolled panel does
        }
      } else if (f.size > 3 && f[2] == 0x06) {
        say_status(t + 9);
      }
      return;
    }
    case 0xB0:
      ack(t, true);
      if (f.size > 3 && f[2] == 0x00 && f[3] == 0x41)
        baud_commands++;
      if (f.size > 3 && (f[2] == 0x00 || f[2] == 0x04) && f[3] == 0x19)
        bypasses++;
      if (f.size > 10 && f[2] == 0x01 && f[3] == 0x17) {
        for (size_t i = 10; i + 3 < f.size; i++) {
          if (f[i] == 0x24)
            b0_state(t + 13);
          if (f[i] == 0x18)
            openclose_asked++;
        }
      }
      return;
    default:
      ack(t, true);
      return;
  }
}

void PanelSim::run(vcore::Core &core, VirtualClock &clock, int64_t until) {
  int guard = 0;
  while (now_ < until && guard++ < 2000000) {
    int64_t next = until;
    vcore::ms_t wake = 0;
    if (core.next_wake(&wake) && static_cast<int64_t>(wake) < next)
      next = static_cast<int64_t>(wake) <= now_ ? now_ + 1 : static_cast<int64_t>(wake);
    for (const Out &o : out_)
      if (o.used && o.at < next)
        next = o.at > now_ ? o.at : now_;
    if (enrolled_ && next_keepalive_ < next)
      next = next_keepalive_ > now_ ? next_keepalive_ : now_;
    if (next > now_ + 1000)
      next = now_ + 1000;  // the sequencer counts ticks: never step past one
    now_ = next;
    clock.now = static_cast<vcore::ms_t>(now_);
    if (enrolled_ && now_ >= next_keepalive_) {
      next_keepalive_ = now_ + 30000;
      if (powered)
        say_keepalive(now_);
    }
    for (Out &o : out_) {
      if (!o.used || o.at > now_)
        continue;
      o.used = false;
      if (port_baud_ == baud && powered)
        core.on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(o.bytes, o.len), static_cast<vcore::ms_t>(now_));
    }
    core.tick(static_cast<vcore::ms_t>(now_));
  }
}

}  // namespace vt

#endif  // !VT_BAREMETAL

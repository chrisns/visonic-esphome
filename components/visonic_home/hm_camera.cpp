#include "hm_camera.h"

#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "hm_http.h"
#include "hm_tlv.h"

namespace vhome {

static constexpr uint8_t kPictureUnit = 0x65;  // the first byte of a picture's unit
static constexpr uint64_t kFrameMs = 200;      // 5 frames a second, nearly all of them "as before"
static constexpr uint64_t kWholeMs = 4000;     // the whole picture again, for whoever lost a part
static constexpr uint64_t kStartMs = 15000;    // an endpoint nobody used
static constexpr uint64_t kSilentMs = 30000;   // a phone that says nothing has gone
static constexpr unsigned kBurst = 2;          // packets in one go: each is 1.4 KB of internal memory until it has left
static constexpr int kSame = 100;

static void put16(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
static void put32(uint8_t *p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}

void Camera::set_address(uint32_t address) {
  if (address != address_)
    this->end_();
  address_ = address;
}

void Camera::stop_() {
  if (socket_ >= 0)
    ::close(socket_);
  socket_ = -1;
  if (picture_ != nullptr)
    wipe(picture_, kVideoBytes);
  std::free(picture_);
  std::free(nal_);
  picture_ = nal_ = nullptr;
  state_ = State::kFree;
  owner_ = nullptr;
  part_ = -1;
  packet_len_ = 0;
  chosen_len_ = 0;
  wipe(video_key_, sizeof(video_key_));
}

void Camera::end_() {
  this->stop_();
  wipe(answer_, sizeof(answer_));
  answer_len_ = 0;
  answer_to_ = nullptr;
}

bool Camera::read(uint8_t zone, Field field, const void *owner, char *out, size_t cap) {
  uint8_t room[256], inner[160], deep[48];
  TlvWriter all(room, sizeof(room));
  switch (field) {
    case Field::kStreaming:
      all.u8(1, static_cast<uint8_t>(this->streaming(zone)));
      break;
    case Field::kVideoConfig: {
      TlvWriter config(inner, sizeof(inner));
      config.u8(1, 0);  // H.264
      TlvWriter codec(deep, sizeof(deep));
      for (uint8_t profile = 0; profile < 3; profile++) {
        if (profile != 0)
          codec.separator(0);
        codec.u8(1, profile);
      }
      for (uint8_t level = 0; level < 3; level++) {
        if (level != 0)
          codec.separator(0);
        codec.u8(2, level);
      }
      codec.u8(3, 0);
      config.tlv(2, codec);
      // What Apple Home was proven to take. Whichever it picks, the stream says 320 by 240 itself,
      // and Home shows that in its true shape.
      static constexpr uint16_t SIZES[][3] = {{1280, 720, 30}, {640, 480, 30}, {640, 360, 30},
                                              {320, 240, 30},  {320, 240, 15}, {320, 180, 30}};
      for (const auto &one : SIZES) {
        if (&one != &SIZES[0])
          config.separator(0);
        TlvWriter size(deep, sizeof(deep));
        size.u16(1, one[0]);
        size.u16(2, one[1]);
        size.u8(3, static_cast<uint8_t>(one[2]));
        config.tlv(3, size);
      }
      all.tlv(1, config);
      break;
    }
    case Field::kAudioConfig: {
      // HomeKit wants an audio format to be named. None is ever sent.
      TlvWriter config(inner, sizeof(inner));
      config.u8(1, 3);  // Opus
      TlvWriter codec(deep, sizeof(deep));
      codec.u8(1, 1);
      codec.u8(2, 0);
      codec.u8(3, 1);
      codec.separator(0);
      codec.u8(3, 2);
      config.tlv(2, codec);
      all.tlv(1, config);
      all.u8(2, 0);
      break;
    }
    case Field::kRtpConfig:
      all.u8(2, 0);  // AES_CM_128_HMAC_SHA1_80
      break;
    case Field::kEndpoints:
      // Home reads it in a request of its own, after the one that asked.
      if (owner != nullptr && owner == refused_to_ && zone == refused_zone_)
        return base64_encode(refused_, refused_len_, out, cap) != 0;
      if (owner != nullptr && owner == answer_to_ && zone == answer_zone_ && answer_len_ != 0)
        return base64_encode(answer_, answer_len_, out, cap) != 0;
      if (cap != 0)
        out[0] = '\0';
      return cap != 0;
    case Field::kSelected:
      if (chosen_len_ != 0)
        return base64_encode(chosen_, chosen_len_, out, cap) != 0;
      if (cap != 0)
        out[0] = '\0';
      return cap != 0;
    case Field::kSystemCurrent: case Field::kSystemTarget: case Field::kState: case Field::kActive: case Field::kFault:
    case Field::kTamper: case Field::kBattery: case Field::kBypass: case Field::kCapture: case Field::kCameraOn: case Field::kMute:
    case Field::kCount: case Field::kIdentify: case Field::kMaker: case Field::kModel: case Field::kName: case Field::kSerial:
    case Field::kFirmware: case Field::kVersion: case Field::kBypassName: case Field::kCaptureName: case Field::kNone:
      return false;
  }
  return all.ok() && base64_encode(all.data(), all.size(), out, cap) != 0;
}

bool Camera::write(uint8_t zone, Field field, const void *owner, const char *base64) {
  uint8_t data[400];
  const int length = base64_decode(base64, data, sizeof(data));
  if (length <= 0 || !TlvReader(data, static_cast<size_t>(length)).valid())
    return false;
  if (field == Field::kEndpoints)
    return this->setup_(zone, owner, data, static_cast<size_t>(length));
  return field == Field::kSelected && this->select_(zone, owner, data, static_cast<size_t>(length));
}

bool Camera::setup_(uint8_t zone, const void *owner, const uint8_t *data, size_t length) {
  const TlvReader ask(data, length);
  uint8_t id[16], part[64], video[48], audio[48];
  if (!ask.exact(1, id, sizeof(id)))
    return false;
  const bool taken = state_ == State::kPlaying || (state_ == State::kReady && owner != owner_);
  if (taken) {
    TlvWriter refusal(refused_, sizeof(refused_));
    refusal.bytes(1, id, sizeof(id));
    refusal.u8(2, 1);
    refused_len_ = refusal.size();
    refused_to_ = owner;
    refused_zone_ = zone;
    return true;
  }
  this->end_();
  if (refused_to_ == owner)
    refused_to_ = nullptr;
  answer_to_ = owner;
  answer_zone_ = zone;
  TlvWriter answer(answer_, sizeof(answer_));
  answer.bytes(1, id, sizeof(id));
  const auto fail = [&] {
    answer.u8(2, 2);
    answer_len_ = answer.size();
    return true;
  };
  char text[40] = {};
  uint32_t port = 0;
  int n = ask.get(3, part, sizeof(part));
  const TlvReader where(part, n < 0 ? 0 : static_cast<size_t>(n));
  const int text_len = where.get(2, reinterpret_cast<uint8_t *>(text), sizeof(text) - 1);
  in_addr peer{};
  if (address_ == 0 || where.u8(1) != 0 || text_len < 7 || inet_pton(AF_INET, text, &peer) != 1 || !where.uint(3, &port) ||
      port == 0 || port > 65535 || (ntohl(peer.s_addr) >> 28) >= 14 || peer.s_addr == 0)  // one phone, never a group
    return fail();
  const int video_len = ask.get(4, video, sizeof(video)), audio_len = ask.get(5, audio, sizeof(audio));
  const TlvReader keys(video, video_len < 0 ? 0 : static_cast<size_t>(video_len));
  if (audio_len < 0 || keys.u8(1) != 0 || !keys.exact(2, video_key_, 16) || !keys.exact(3, video_key_ + 16, 14))
    return fail();
  // Bound to the servers' own address, so it never leaves by another network.
  sockaddr_in own{};
  own.sin_family = AF_INET;
  own.sin_addr.s_addr = address_;
  socklen_t own_len = sizeof(own);
  socket_ = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (socket_ < 0 || ::bind(socket_, reinterpret_cast<const sockaddr *>(&own), sizeof(own)) != 0 ||
      ::getsockname(socket_, reinterpret_cast<sockaddr *>(&own), &own_len) != 0 ||
      ::fcntl(socket_, F_SETFL, ::fcntl(socket_, F_GETFL, 0) | O_NONBLOCK) != 0) {
    this->stop_();
    return fail();
  }
  peer_ = peer.s_addr;
  peer_port_ = static_cast<uint16_t>(port);
  std::memcpy(session_, id, sizeof(id));
  uint8_t noise[14];
  random_.fill(noise, sizeof(noise));
  ssrc_ = static_cast<uint32_t>(noise[0] & 0x7F) << 24 | static_cast<uint32_t>(noise[1]) << 16 | static_cast<uint32_t>(noise[2]) << 8 | noise[3];
  sequence_ = static_cast<uint16_t>((noise[4] & 0x7F) << 8 | noise[5]);
  stamp_base_ = static_cast<uint32_t>(noise[6]) << 16 | static_cast<uint32_t>(noise[7]) << 8 | noise[8];
  inet_ntop(AF_INET, &own.sin_addr, text, sizeof(text));
  const uint16_t mine = ntohs(own.sin_port);
  answer.u8(2, 0);
  TlvWriter here(part, sizeof(part));
  here.u8(1, 0);
  here.text(2, text);
  here.u16(3, mine);
  here.u16(4, mine);  // no audio is sent or heard
  answer.tlv(3, here);
  answer.bytes(4, video, static_cast<size_t>(video_len));
  answer.bytes(5, audio, static_cast<size_t>(audio_len));
  answer.u32(6, ssrc_);
  answer.u32(7, ssrc_ ^ 1);
  answer_len_ = answer.ok() ? answer.size() : 0;
  zone_ = zone;
  owner_ = owner;
  since_ = now_;
  state_ = State::kReady;
  return answer_len_ != 0;
}

bool Camera::select_(uint8_t zone, const void *owner, const uint8_t *data, size_t length) {
  const TlvReader ask(data, length);
  uint8_t part[96], deep[48], id[16];
  const int n = ask.get(1, part, sizeof(part));
  const TlvReader control(part, n < 0 ? 0 : static_cast<size_t>(n));
  if (!control.exact(1, id, sizeof(id)))
    return false;
  const int command = control.u8(2);
  const bool ours = state_ != State::kFree && zone == zone_ && owner == owner_ && std::memcmp(id, session_, sizeof(id)) == 0;
  if (command == 0) {
    if (ours)
      this->end_();
    return true;  // over already is over
  }
  if (!ours)
    return false;
  if (command != 1)
    return command <= 4;  // pause, go on, change: a still picture has nothing to change
  const int video_len = ask.get(2, part, sizeof(part));
  const TlvReader video(part, video_len < 0 ? 0 : static_cast<size_t>(video_len));
  const int rtp_len = video.get(4, deep, sizeof(deep));
  const TlvReader rtp(deep, rtp_len < 0 ? 0 : static_cast<size_t>(rtp_len));
  const int type = rtp.u8(1);
  if (type < 0 || type > 127 || state_ == State::kPlaying)
    return false;
  uint32_t every = 0;
  if (rtp.uint(4, &every)) {
    float seconds;
    std::memcpy(&seconds, &every, sizeof(seconds));
    report_every_ = seconds >= 0.5f && seconds <= 5.0f ? static_cast<uint32_t>(seconds * 1000.0f) : 500;
  }
  picture_ = static_cast<uint8_t *>(g_realloc(nullptr, kVideoBytes));
  nal_ = static_cast<uint8_t *>(g_realloc(nullptr, kNalBytes));
  if (picture_ == nullptr || nal_ == nullptr) {
    this->stop_();
    return false;
  }
  type_ = static_cast<uint8_t>(type);
  chosen_len_ = length <= sizeof(chosen_) ? length : 0;
  std::memcpy(chosen_, data, chosen_len_);
  srtp_.set_key(video_key_, video_key_ + 16);
  packets_ = bytes_ = 0;
  since_ = heard_ = now_;
  frame_at_ = whole_at_ = reported_ = 0;
  have_picture_ = false;
  id_ = number_ = 0;
  state_ = State::kPlaying;
  return true;
}

bool Camera::send_(const uint8_t *data, size_t length) {
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = peer_;
  to.sin_port = htons(peer_port_);
  return ::sendto(socket_, data, length, 0, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) == static_cast<ssize_t>(length);
}

// How far the stream is, for the phone to keep time by.
void Camera::report_(uint64_t now) {
  uint8_t p[28 + Srtp::kExtra] = {0x80, 200, 0, 6};
  put32(p + 4, ssrc_);
  put32(p + 8, static_cast<uint32_t>(now / 1000) + 3000000000U);  // any clock, as long as it runs
  put32(p + 12, static_cast<uint32_t>((now % 1000) * 4294967U));
  put32(p + 16, stamp_base_ + static_cast<uint32_t>((now - since_) * 90));
  put32(p + 20, packets_);
  put32(p + 24, bytes_);
  (void) this->send_(p, srtp_.protect_rtcp(p, 28));
}

// The next unit of the frame in hand. False: the frame is whole.
bool Camera::next_nal_() {
  nal_at_ = 0;
  if (part_ == kSame + 1 || part_ == static_cast<int>(2 + kVideoRows))
    return false;
  if (part_ == kSame) {
    nal_len_ = h264_same(nal_, ++number_);
  } else if (part_ == 0) {
    nal_len_ = h264_sps(nal_);
  } else if (part_ == 1) {
    nal_len_ = h264_pps(nal_);
  } else {
    nal_len_ = h264_row(nal_, picture_, static_cast<unsigned>(part_ - 2), id_);
  }
  part_++;
  return true;
}

void Camera::poll(uint64_t now) {
  now_ = now;
  if (state_ == State::kFree)
    return;
  uint8_t heard[128];
  sockaddr_in from{};
  socklen_t from_len = sizeof(from);
  for (int i = 0; i < 8 && ::recvfrom(socket_, heard, sizeof(heard), 0, reinterpret_cast<sockaddr *>(&from), &from_len) > 0; i++) {
    if (from.sin_addr.s_addr == peer_)
      heard_ = now;
  }
  if (state_ == State::kReady ? now - since_ > kStartMs : now - heard_ > kSilentMs) {
    this->end_();
    return;
  }
  if (state_ != State::kPlaying)
    return;
  if (part_ < 0 && packet_len_ == 0 && (frame_at_ == 0 || now - frame_at_ >= kFrameMs)) {
    const uint32_t version = source_.version(zone_);
    const bool other = !have_picture_ || version != drawn_;
    if (other) {
      if (!source_.draw(zone_, picture_)) {
        std::memset(picture_, 40, kVideoWidth * kVideoHeight);
        std::memset(picture_ + kVideoWidth * kVideoHeight, 128, kVideoWidth * kVideoHeight / 2);
      }
      // No sample may be 0 (hm_h264.cpp).
      for (size_t i = 0; i < kVideoBytes; i++)
        picture_[i] = picture_[i] == 0 ? 1 : picture_[i];
      drawn_ = version;
      have_picture_ = true;
    }
    const bool whole = other || now - whole_at_ >= kWholeMs;
    if (whole) {
      whole_at_ = now;
      id_++;
      number_ = 0;
    }
    frame_at_ = now;
    stamp_ = stamp_base_ + static_cast<uint32_t>((now - since_) * 90);
    part_ = whole ? 0 : kSame;
    (void) this->next_nal_();
  }
  for (unsigned n = 0; n < kBurst && (part_ >= 0 || packet_len_ != 0); n++) {
    if (packet_len_ == 0) {
      const bool small = nal_len_ <= kPayload;
      const size_t left = nal_len_ - nal_at_;
      size_t used;
      if (small) {
        std::memcpy(packet_ + 12, nal_, nal_len_);
        used = nal_len_;
        nal_at_ = nal_len_;
      } else {
        // Cut into pieces (RFC 6184, FU-A). The unit's own first byte is in the two of each piece.
        // Only a picture is this long, and it comes in parts: part_ is already the one after this.
        const bool first = nal_at_ == 0 && part_ == 3;
        const size_t skip = first ? 1 : 0;
        const size_t part = left - skip < kPayload - 2 ? left - skip : kPayload - 2;
        const bool last = left - skip == part && part_ == static_cast<int>(2 + kVideoRows);
        packet_[12] = (kPictureUnit & 0xE0) | 28;
        packet_[13] = static_cast<uint8_t>((first ? 0x80 : 0) | (last ? 0x40 : 0) | (kPictureUnit & 0x1F));
        std::memcpy(packet_ + 14, nal_ + nal_at_ + skip, part);
        nal_at_ += skip + part;
        used = 2 + part;
      }
      const bool done = nal_at_ >= nal_len_ && !this->next_nal_();
      if (done)
        part_ = -1;
      packet_[0] = 0x80;
      packet_[1] = static_cast<uint8_t>((done ? 0x80 : 0) | type_);
      put16(packet_ + 2, sequence_++);
      put32(packet_ + 4, stamp_);
      put32(packet_ + 8, ssrc_);
      packets_++;
      bytes_ += static_cast<uint32_t>(used);
      packet_len_ = srtp_.protect(packet_, 12 + used);
    }
    if (!this->send_(packet_, packet_len_))
      break;  // no room now: the same packet, next time
    packet_len_ = 0;
  }
  if (reported_ == 0 || now - reported_ >= report_every_) {
    reported_ = now;
    this->report_(now);
  }
}

}  // namespace vhome

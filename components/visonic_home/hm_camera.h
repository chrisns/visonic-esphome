#pragma once
// The camera of Apple Home. A PIR camera of the panel has no live picture: it takes a few when
// it is asked, over the panel's radio, in half a minute. So the tile and the "live" view both
// show the newest picture this board holds, and opening them never asks the panel for more.
// One phone watches at a time; another is told that it is in use.

#include <cstddef>
#include <cstdint>

#include "hm_crypto.h"
#include "hm_h264.h"
#include "hm_server.h"
#include "hm_srtp.h"

namespace vhome {

class PictureSource {
 public:
  // A number that changes with what draw() would make for `zone`.
  virtual uint32_t version(uint8_t zone) = 0;
  // The newest picture, or one that says there is none, as kVideoBytes of Y, U and V (hm_canvas.h).
  // False: it cannot be shown.
  virtual bool draw(uint8_t zone, uint8_t *i420) = 0;

 protected:
  ~PictureSource() = default;
};

class Camera final : public CameraService {
 public:
  Camera(PictureSource &source, Random &random) : source_(source), random_(random) {}
  ~Camera() { this->end_(); }

  // The address of the servers, network order. 0: none now.
  void set_address(uint32_t address);
  // Sends what is due. Often while busy() is true, about every 10 ms.
  void poll(uint64_t now);
  bool busy() const { return state_ == State::kPlaying; }

  bool read(uint8_t zone, Field field, const void *owner, char *out, size_t cap) override;
  bool write(uint8_t zone, Field field, const void *owner, const char *base64) override;
  int streaming(uint8_t zone) override { return state_ != State::kFree && zone == zone_ ? 1 : 0; }
  void closed(const void *owner) override {
    if (owner == owner_ || owner == answer_to_)
      this->end_();
    if (owner == refused_to_)
      refused_to_ = nullptr;
  }

 private:
  enum class State : uint8_t { kFree, kReady, kPlaying };
  static constexpr size_t kPayload = 1200;
  bool setup_(uint8_t zone, const void *owner, const uint8_t *data, size_t length);
  bool select_(uint8_t zone, const void *owner, const uint8_t *data, size_t length);
  void stop_();
  void end_();  // and forgets the answer, which repeats the phone's keys
  void report_(uint64_t now);
  bool next_nal_();
  bool send_(const uint8_t *data, size_t length);

  PictureSource &source_;
  Random &random_;
  uint32_t address_ = 0;
  State state_ = State::kFree;
  uint8_t zone_ = 0;
  const void *owner_ = nullptr;
  int socket_ = -1;
  uint32_t peer_ = 0;
  uint16_t peer_port_ = 0;
  uint8_t session_[16] = {};
  uint8_t answer_[200];
  size_t answer_len_ = 0;
  const void *answer_to_ = nullptr;  // who asked, and may read it: it repeats the phone's keys
  uint8_t answer_zone_ = 0;
  uint8_t refused_[24];  // "in use", for another phone than the one that watches
  size_t refused_len_ = 0;
  const void *refused_to_ = nullptr;
  uint8_t refused_zone_ = 0;
  uint8_t chosen_[256];
  size_t chosen_len_ = 0;
  uint8_t video_key_[30] = {};
  uint32_t ssrc_ = 0;
  uint8_t type_ = 99;
  uint32_t report_every_ = 500;
  uint64_t since_ = 0, now_ = 0, heard_ = 0, reported_ = 0;

  // The frame in hand
  uint8_t *picture_ = nullptr;  // kVideoBytes
  uint8_t *nal_ = nullptr;      // kNalBytes
  size_t nal_len_ = 0, nal_at_ = 0;
  int part_ = -1;  // -1: no frame in hand. 0 SPS, 1 PPS, then the rows. 100: "as before"
  uint64_t frame_at_ = 0, whole_at_ = 0;
  uint32_t drawn_ = 0;
  bool have_picture_ = false;
  unsigned id_ = 0, number_ = 0;
  uint8_t packet_[12 + 2 + kPayload + Srtp::kExtra];
  size_t packet_len_ = 0;  // a packet that could not be sent yet
  uint16_t sequence_ = 0;
  uint32_t stamp_ = 0, stamp_base_ = 0;
  uint32_t packets_ = 0, bytes_ = 0;
  Srtp srtp_;
};

}  // namespace vhome

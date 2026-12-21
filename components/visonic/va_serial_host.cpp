#include "va_serial.h"

#ifdef USE_HOST

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.serial";

void TcpSerial::configure(const char *address, uint16_t port) {
  this->address_ = address;
  this->port_ = port;
}

void TcpSerial::open_(vcore::ms_t now) {
  // The local-only guard. It comes before socket(): a build that names any other
  // address never creates a socket at all.
  if (!vcore::is_loopback_ipv4(this->address_)) {
    this->state_ = State::REFUSED;
    this->stats_.refused = true;
    ESP_LOGE(TAG, "REFUSED: panel link address '%s' is not loopback. No socket was opened.", this->address_);
    return;
  }
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(this->port_);
  if (inet_pton(AF_INET, this->address_, &peer.sin_addr) != 1) {
    this->state_ = State::REFUSED;
    this->stats_.refused = true;
    return;
  }
  this->stats_.socket_calls++;
  this->fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (this->fd_ < 0) {
    this->next_try_ = now + RETRY_MS;
    return;
  }
  ::fcntl(this->fd_, F_SETFL, ::fcntl(this->fd_, F_GETFL, 0) | O_NONBLOCK);
  int on = 1;
  ::setsockopt(this->fd_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifdef SO_NOSIGPIPE
  ::setsockopt(this->fd_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
  const int rc = ::connect(this->fd_, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer));
  if (rc == 0) {
    this->on_connected_();
  } else if (errno == EINPROGRESS) {
    this->state_ = State::CONNECTING;
  } else {
    this->close_(now);
  }
}

void TcpSerial::close_(vcore::ms_t now) {
  if (this->fd_ >= 0)
    ::close(this->fd_);
  if (this->state_ == State::UP) {
    this->stats_.disconnects++;
    ESP_LOGW(TAG, "panel link to %s:%u lost", this->address_, (unsigned) this->port_);
  }
  this->fd_ = -1;
  this->state_ = State::IDLE;
  this->next_try_ = now + RETRY_MS;
  this->header_have_ = 0;
  this->record_left_ = 0;
  this->note_len_ = 0;
  this->out_.clear();
  this->wire_.reset();  // no line: nothing is on it
}

void TcpSerial::on_connected_() {
  this->state_ = State::UP;
  this->stats_.connects++;
  ESP_LOGI(TAG, "panel link up: tcp %s:%u", this->address_, (unsigned) this->port_);
  // Tell the far end the rate our UART is at. Until it hears, it takes us to be at 9600.
  (void) this->queue_baud_();
}

// A BAUD record: the rate of this end's UART from this point of the stream on.
bool TcpSerial::queue_baud_() {
  const uint8_t baud[4] = {static_cast<uint8_t>(this->baud_ >> 24), static_cast<uint8_t>(this->baud_ >> 16),
                           static_cast<uint8_t>(this->baud_ >> 8), static_cast<uint8_t>(this->baud_)};
  if (!this->queue_record_(RECORD_BAUD, vcore::ByteView(baud, sizeof(baud))))
    return false;
  this->stats_.baud_records++;
  return true;
}

bool TcpSerial::queue_record_(uint8_t type, vcore::ByteView payload) {
  if (payload.size > MAX_PAYLOAD || this->out_.room() < payload.size + 3)
    return false;
  const uint8_t header[3] = {type, static_cast<uint8_t>(payload.size >> 8), static_cast<uint8_t>(payload.size)};
  (void) this->out_.append(vcore::ByteView(header, sizeof(header)));
  (void) this->out_.append(payload);
  return true;
}

void TcpSerial::flush_(vcore::ms_t now) {
  while (this->state_ == State::UP && !this->out_.empty()) {
#ifdef MSG_NOSIGNAL
    const ssize_t sent = ::send(this->fd_, this->out_.data(), this->out_.size(), MSG_NOSIGNAL);
#else
    const ssize_t sent = ::send(this->fd_, this->out_.data(), this->out_.size(), 0);
#endif
    if (sent > 0) {
      this->out_.consume(static_cast<size_t>(sent));
    } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      return;  // the socket is full: the rest goes out in a later pass
    } else {
      this->close_(now);
    }
  }
}

// Feed received stream bytes through the record parser. False on a protocol error.
bool TcpSerial::parse_(vcore::Core &core, vcore::ms_t now, const uint8_t *data, size_t len) {
  size_t at = 0;
  while (at < len) {
    if (this->record_left_ == 0 && this->header_have_ < 3) {
      this->header_[this->header_have_++] = data[at++];
      if (this->header_have_ < 3)
        continue;
      this->record_type_ = this->header_[0];
      const size_t length = (static_cast<size_t>(this->header_[1]) << 8) | this->header_[2];
      if (length > MAX_PAYLOAD)
        return false;
      this->record_left_ = static_cast<uint16_t>(length);
      if (length == 0)
        this->header_have_ = 0;  // an empty record: straight on to the next header
      continue;
    }
    size_t take = len - at;
    if (take > this->record_left_)
      take = this->record_left_;
    if (take > SERIAL_CHUNK)
      take = SERIAL_CHUNK;
    if (this->record_type_ == RECORD_DATA) {
      this->stats_.rx_bytes += static_cast<uint32_t>(take);
      if (this->tap_ != nullptr)
        this->tap_->on_rx(vcore::ByteView(data + at, take));
      core.on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(data + at, take), now);
    } else if (this->record_type_ == RECORD_NOTE) {
      // Keep the printable start of the text. It is the far end's reason for closing.
      for (size_t i = 0; i < take && this->note_len_ + 1u < sizeof(this->note_); i++) {
        const uint8_t c = data[at + i];
        this->note_[this->note_len_++] = c >= 0x20 && c <= 0x7E ? static_cast<char>(c) : '?';
      }
    }
    // Any other record type is skipped by its length.
    at += take;
    this->record_left_ = static_cast<uint16_t>(this->record_left_ - take);
    if (this->record_left_ == 0) {
      this->header_have_ = 0;
      if (this->record_type_ == RECORD_NOTE) {
        this->note_[this->note_len_] = '\0';
        this->note_len_ = 0;
        this->stats_.notes++;
        ESP_LOGW(TAG, "panel link: the far end says: %s", this->note_);
      }
    }
  }
  return true;
}

void TcpSerial::receive_(vcore::Core &core, vcore::ms_t now) {
  uint8_t buffer[512];
  // A bounded amount per loop pass. What is left stays in the socket for the next pass.
  for (int round = 0; round < 4 && this->state_ == State::UP; round++) {
    const ssize_t got = ::recv(this->fd_, buffer, sizeof(buffer), 0);
    if (got > 0) {
      if (!this->parse_(core, now, buffer, static_cast<size_t>(got))) {
        this->stats_.protocol_errors++;
        ESP_LOGE(TAG, "panel link: a record longer than %u bytes. Closing.", (unsigned) MAX_PAYLOAD);
        this->close_(now);
      }
      if (static_cast<size_t>(got) < sizeof(buffer))
        return;
    } else if (got == 0) {
      this->close_(now);  // the peer closed
    } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return;
    } else {
      this->close_(now);
    }
  }
}

void TcpSerial::poll(vcore::Core &core, vcore::ms_t now) {
  if (this->address_ == nullptr || this->sink_ != nullptr || this->state_ == State::REFUSED)
    return;
  if (this->state_ == State::IDLE) {
    if (now < this->next_try_)
      return;
    this->open_(now);
  }
  if (this->state_ == State::CONNECTING) {
    // A non-blocking connect is finished when the socket has a verdict in SO_ERROR and a peer.
    int error = 0;
    socklen_t size = sizeof(error);
    sockaddr_in peer{};
    socklen_t peer_size = sizeof(peer);
    if (::getsockopt(this->fd_, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) {
      this->close_(now);
    } else if (::getpeername(this->fd_, reinterpret_cast<sockaddr *>(&peer), &peer_size) == 0) {
      this->on_connected_();
    }
  }
  if (this->state_ != State::UP)
    return;
  this->flush_(now);
  this->receive_(core, now);
}

uint64_t TcpSerial::now_us_() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool TcpSerial::tx_idle() { return this->out_.empty() && this->wire_.idle(now_us_()); }

// Change the rate of our own UART. This says nothing to the panel: the panel moves when it
// accepts the set-baud command, which is a frame like any other and goes through transmit().
// The rate changes only when transmit is drained (vc_ports.h). A real UART that is
// reconfigured in the middle of a frame cuts the frame, so a host build that queued the
// change behind the frame would pass where the device fails.
vcore::Status TcpSerial::set_baud(uint32_t baud) {
  // The far end treats any other rate as a protocol error and closes the link.
  if (baud != BAUD_LOW && baud != BAUD_HIGH)
    return vcore::Status::kBadArgument;
  if (baud == this->baud_)
    return vcore::Status::kOk;
  if (!this->tx_idle()) {
    this->stats_.baud_refused++;
    return vcore::Status::kBusy;
  }
  const uint32_t before = this->baud_;
  this->baud_ = baud;
  if (this->sink_ != nullptr || this->state_ != State::UP)
    return vcore::Status::kOk;  // it is announced when the link comes up
  if (!this->queue_baud_()) {
    this->baud_ = before;  // not announced, so not changed
    return vcore::Status::kBusy;
  }
  return vcore::Status::kOk;
}

#if !VCORE_OBSERVER
vcore::Status TcpSerial::transmit(vcore::ByteView bytes) {
  if (this->sink_ != nullptr) {
    this->wire_.add(now_us_(), bytes.size, this->baud_);
    this->sink_->on_tx(bytes);
    return vcore::Status::kOk;
  }
  if (this->state_ != State::UP)
    return vcore::Status::kLinkDown;
  if (bytes.empty())
    return vcore::Status::kOk;
  if (!this->queue_record_(RECORD_DATA, bytes))
    return vcore::Status::kBusy;  // all or nothing: the record did not fit what is waiting
  this->stats_.tx_bytes += static_cast<uint32_t>(bytes.size);
  this->wire_.add(now_us_(), bytes.size, this->baud_);
  // The bytes leave in poll(), not here: transmit runs inside a core entry point and a
  // lost link must not be reported from inside it.
  return vcore::Status::kOk;
}
#endif

}  // namespace esphome::visonic

#endif  // USE_HOST

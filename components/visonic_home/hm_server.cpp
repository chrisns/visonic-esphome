#include "hm_server.h"
#include "hm_no_picture.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace vhome {

namespace {
constexpr char kJson[] = "application/hap+json";
constexpr char kTlvType[] = "application/pairing+tlv8";

enum : int {
  kOk = 0, kNoPrivilege = -70401, kCannotTalk = -70402, kBusyNow = -70403, kReadOnly = -70404, kWriteOnly = -70405,
  kNoNotify = -70406, kNotThere = -70409, kBadValue = -70410,
};

int status_of(HomeResult result) {
  switch (result) {
    case HomeResult::kOk: return kOk;
    case HomeResult::kRefused: return kNoPrivilege;
    case HomeResult::kBusy: return kBusyNow;
    case HomeResult::kInvalid: return kBadValue;
    case HomeResult::kNotReady:
    case HomeResult::kTimeout: break;
  }
  return kCannotTalk;
}

class Counter final : public TextSink {
 public:
  void write(const char *, size_t length) override { total += length; }
  size_t total = 0;
};
}  // namespace

// Collects small writes into whole frames.
class HapServer::Out final : public TextSink {
 public:
  Out(HapServer &server, Connection &c) : server_(server), c_(c) {}
  void write(const char *data, size_t length) override {
    while (length > 0 && ok_) {
      const size_t part = length < sizeof(buffer_) - used_ ? length : sizeof(buffer_) - used_;
      std::memcpy(buffer_ + used_, data, part);
      used_ += part;
      data += part;
      length -= part;
      if (used_ == sizeof(buffer_))
        this->flush();
    }
  }
  bool flush() {
    if (used_ != 0 && ok_)
      ok_ = server_.raw_send_(c_, buffer_, used_);
    used_ = 0;
    return ok_;
  }

 private:
  HapServer &server_;
  Connection &c_;
  char buffer_[kFrameBytes];
  size_t used_ = 0;
  bool ok_ = true;
};

// How often Home is told what changed.
static constexpr uint32_t kPollMs = 250;
// A connection that has proved nothing gets this long. One that has may be quiet for hours:
// Home keeps them open, and TCP keep-alive finds the dead ones.
static constexpr uint64_t kUnprovenMs = 150000;

void HapServer::opened(size_t place, Wire &wire, uint64_t now) {
  Connection &c = connections_[place];
  c.wire_ = &wire;
  c.session_ = Session{};
  c.frame_len_ = 0;
  std::memset(c.wants_, 0, sizeof(c.wants_));
  c.heard_ = now;
  c.prepared_until_ = 0;
  doomed_[place] = false;
}

bool HapServer::finished(size_t place, uint64_t now) const {
  const Connection &c = connections_[place];
  return doomed_[place] || (!c.session_.secure && now - c.heard_ > kUnprovenMs);
}

void HapServer::closed(size_t place) {
  Connection &c = connections_[place];
  if (c.wire_ == nullptr)
    return;
  pairing_.closed(&c);
  if (camera_ != nullptr)
    camera_->closed(&c);
  c.wire_ = nullptr;
  wipe(&c.session_, sizeof(c.session_));
  c.session_ = Session{};
  c.in_.release();
}

bool HapServer::raw_send_(Connection &c, const char *data, size_t length) {
  if (!c.session_.secure)
    return c.wire_->send(reinterpret_cast<const uint8_t *>(data), length);
  while (length > 0) {
    const size_t part = length < kFrameBytes ? length : kFrameBytes;
    uint8_t frame[2 + kFrameBytes + kTagBytes];
    frame[0] = static_cast<uint8_t>(part);
    frame[1] = static_cast<uint8_t>(part >> 8);
    std::memcpy(frame + 2, data, part);
    uint8_t nonce[12];
    nonce_counter(c.session_.sent++, nonce);
    chacha_seal(c.session_.read_key, nonce, frame, 2, frame + 2, part, frame + 2 + part);
    if (!c.wire_->send(frame, 2 + part + kTagBytes))
      return false;
    data += part;
    length -= part;
  }
  return true;
}

bool HapServer::decrypt_(Connection &c, const uint8_t *data, size_t length) {
  while (length > 0) {
    // The two length bytes first, then the rest of the frame.
    size_t need = 2;
    if (c.frame_len_ >= 2) {
      const size_t body = c.frame_[0] | static_cast<size_t>(c.frame_[1]) << 8;
      if (body == 0 || body > kFrameBytes)
        return false;
      need = 2 + body + kTagBytes;
    }
    const size_t part = length < need - c.frame_len_ ? length : need - c.frame_len_;
    std::memcpy(c.frame_ + c.frame_len_, data, part);
    c.frame_len_ += part;
    data += part;
    length -= part;
    if (c.frame_len_ <= 2 || c.frame_len_ < need)
      continue;
    const size_t body = need - 2 - kTagBytes;
    uint8_t nonce[12];
    nonce_counter(c.session_.received++, nonce);
    if (!chacha_open(c.session_.write_key, nonce, c.frame_, 2, c.frame_ + 2, body, c.frame_ + 2 + body))
      return false;
    c.frame_len_ = 0;
    if (!c.in_.append(c.frame_ + 2, body))
      return false;
  }
  return true;
}

bool HapServer::received(size_t place, const uint8_t *data, size_t length, uint64_t now) {
  Connection &c = connections_[place];
  c.heard_ = now;
  // A client that has proved nothing gets room for a pairing message and no more.
  if (c.session_.secure ? !this->decrypt_(c, data, length)
                        : c.in_.size() + length > kUnprovenBytes || !c.in_.append(data, length))
    return false;
  while (c.in_.size() > 0) {
    Request request;
    const Parse parsed = parse_request(c.in_.data(), c.in_.size(), &request);
    if (parsed == Parse::kMore)
      return true;
    if (parsed == Parse::kBad)
      return false;
    if (!this->handle_(c, request, now))
      return false;
    c.in_.drop_front(request.total);
    if (c.session_.keys_ready) {
      // The answer went out in the clear; from here on everything is encrypted. Bytes sent
      // before the controller had that answer are not from a controller.
      c.session_.keys_ready = false;
      c.session_.secure = true;
      if (c.in_.size() != 0)
        return false;
    }
    if (doomed_[place])
      return false;
  }
  c.in_.release();
  return true;
}

bool HapServer::reply_(Connection &c, int status, const char *type, const void *body, size_t length, const char *protocol) {
  char head[160];
  const int n = length == 0 ? std::snprintf(head, sizeof(head), "%s %s\r\n%s\r\n", protocol, status_text(status),
                                            status == 204 ? "" : "Content-Length: 0\r\n")
                            : std::snprintf(head, sizeof(head), "%s %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n\r\n",
                                            protocol, status_text(status), type, static_cast<unsigned>(length));
  Out out(*this, c);
  out.write(head, static_cast<size_t>(n));
  if (length != 0)
    out.write(static_cast<const char *>(body), length);
  return out.flush();
}

bool HapServer::reply_status_(Connection &c, int http, int status) {
  char body[32];
  const int n = std::snprintf(body, sizeof(body), "{\"status\":%d}", status);
  return this->reply_(c, http, kJson, body, static_cast<size_t>(n));
}

bool HapServer::handle_(Connection &c, Request &request, uint64_t now) {
  const bool get = std::strcmp(request.method, "GET") == 0;
  const bool post = std::strcmp(request.method, "POST") == 0;
  const bool put = std::strcmp(request.method, "PUT") == 0;
  auto *answer = reinterpret_cast<uint8_t *>(text_);
  if (post && std::strcmp(request.path, "/pair-setup") == 0) {
    const size_t n = c.session_.secure ? 0 : pairing_.pair_setup(request.body, request.body_len, answer, sizeof(text_), &c, now);
    return n != 0 ? this->reply_(c, 200, kTlvType, answer, n) : this->reply_(c, 400, kTlvType, nullptr, 0);
  }
  if (post && std::strcmp(request.path, "/pair-verify") == 0) {
    const size_t n = c.session_.secure ? 0 : pairing_.pair_verify(request.body, request.body_len, answer, sizeof(text_), c.session_);
    return n != 0 ? this->reply_(c, 200, kTlvType, answer, n) : this->reply_(c, 400, kTlvType, nullptr, 0);
  }
  if (post && std::strcmp(request.path, "/identify") == 0) {
    if (pairing_.paired())
      return this->reply_status_(c, 400, kNoPrivilege);
    identify_ = true;
    return this->reply_(c, 204, kJson, nullptr, 0);
  }
  if (!c.session_.secure)
    return this->reply_status_(c, 470, kNoPrivilege);
  if (post && std::strcmp(request.path, "/pairings") == 0) {
    char removed[37];
    const size_t n = pairing_.pairings(request.body, request.body_len, answer, sizeof(text_), c.session_, removed);
    const bool sent = n != 0 ? this->reply_(c, 200, kTlvType, answer, n) : this->reply_(c, 400, kTlvType, nullptr, 0);
    if (removed[0] != '\0') {
      for (size_t i = 0; i < kConnections; i++) {
        const Session &s = connections_[i].session_;
        if (connections_[i].open() && s.secure && (removed[0] == '*' || std::strcmp(s.controller, removed) == 0))
          doomed_[i] = true;
      }
    }
    return sent;
  }
  if (get && std::strcmp(request.path, "/accessories") == 0)
    return this->accessories_(c);
  if (std::strcmp(request.path, "/characteristics") == 0 && (get || put))
    return get ? this->read_chars_(c, request) : this->write_chars_(c, request, now);
  if (put && std::strcmp(request.path, "/prepare") == 0)
    return this->prepare_(c, request, now);
  if (post && std::strcmp(request.path, "/resource") == 0)
    return this->picture_(c, request);
  return this->reply_status_(c, 404, kNotThere);
}

const char *HapServer::tlv_value(size_t index, Field field) {
  // A stream's own two stay blank in the list: they belong to the phone that watches.
  if (field == Field::kEndpoints || field == Field::kSelected || camera_ == nullptr || index < 2 ||
      !camera_->read(static_cast<uint8_t>(index - 1), field, nullptr, text_, sizeof(text_)))
    return "";
  return text_;
}

bool HapServer::accessories_(Connection &c) {
  host_.snapshot(&state_);
  Counter counter;
  JsonWriter count(counter);
  write_accessories(count, state_, info_, *this);
  char head[128];
  const int n = std::snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %u\r\n\r\n", kJson,
                              static_cast<unsigned>(counter.total));
  Out out(*this, c);
  out.write(head, static_cast<size_t>(n));
  JsonWriter json(out);
  write_accessories(json, state_, info_, *this);
  return out.flush();
}

int HapServer::number_(size_t index, Field field) {
  if (field == Field::kStreaming)
    return camera_ != nullptr && index >= 2 ? camera_->streaming(static_cast<uint8_t>(index - 1)) : 0;
  return field_value(state_, index, field);
}

int HapServer::read_status_(const Connection &c, size_t index, const CharDef &def) {
  if ((def.perms & kRead) == 0)
    return kWriteOnly;
  if (!field_readable(state_, index, def.field))
    return kCannotTalk;
  if (def.format == Format::kTlv &&
      (camera_ == nullptr || index < 2 || !camera_->read(static_cast<uint8_t>(index - 1), def.field, &c, text_, sizeof(text_))))
    return kCannotTalk;
  return kOk;
}

// After read_status_ said yes: text_ holds the value of a TLV.
void HapServer::value_(JsonWriter &json, const Connection &, size_t index, const CharDef &def) {
  json.key("value");
  if (def.format == Format::kTlv) {
    json.str(text_);
  } else {
    write_value(json, state_, info_, index, def);
  }
}

static bool flag(const char *query, const char *name) {
  size_t length = 0;
  const char *value = query_value(query, name, &length);
  return value != nullptr && length > 0 && (value[0] == '1' || value[0] == 't');
}

bool HapServer::read_chars_(Connection &c, const Request &request) {
  size_t length = 0;
  const char *ids = query_value(request.query, "id", &length);
  if (ids == nullptr)
    return this->reply_status_(c, 422, kBadValue);
  const bool meta = flag(request.query, "meta"), perms = flag(request.query, "perms"), type = flag(request.query, "type"),
             ev = flag(request.query, "ev");
  host_.snapshot(&state_);
  Buffer body(65536);
  // Two passes: when any of them fails, every one carries its status.
  bool bad = false;
  for (int pass = 0; pass < 2; pass++) {
    JsonWriter json(body);
    if (pass == 1) {
      json.begin_object();
      json.key("characteristics");
      json.begin_array();
    }
    const char *p = ids;
    const char *end = ids + length;
    while (p < end) {
      char *next = nullptr;
      const unsigned long aid = std::strtoul(p, &next, 10);
      if (next == p || *next != '.')
        return this->reply_status_(c, 400, kBadValue);
      p = next + 1;
      const unsigned long iid = std::strtoul(p, &next, 10);
      if (next == p || (next < end && *next != ','))
        return this->reply_status_(c, 400, kBadValue);
      p = next < end ? next + 1 : end;
      const int index = accessory_index(state_, static_cast<uint32_t>(aid));
      const CharDef *def = index >= 0 ? find_char(state_, static_cast<size_t>(index), static_cast<uint32_t>(iid)) : nullptr;
      const int status = def == nullptr ? kNotThere : this->read_status_(c, static_cast<size_t>(index), *def);
      if (pass == 0) {
        bad = bad || status != kOk;
        continue;
      }
      json.begin_object();
      json.kn("aid", static_cast<int64_t>(aid));
      json.kn("iid", static_cast<int64_t>(iid));
      if (def != nullptr) {
        write_meta(json, *def, type, perms, meta);
        const auto field = static_cast<size_t>(def->field);
        if (ev && field < kFields)
          json.kb("ev", (c.wants_[index] >> field & 1) != 0);
        if (status == kOk) {
          this->value_(json, c, static_cast<size_t>(index), *def);
          if (field < kFields)
            c.knows_[index][field] = static_cast<int8_t>(this->number_(static_cast<size_t>(index), def->field));
        }
      }
      if (bad)
        json.kn("status", status);
      json.end_object();
    }
    if (pass == 1) {
      json.end_array();
      json.end_object();
    }
  }
  if (body.failed())
    return this->reply_(c, 503, kJson, nullptr, 0);
  return this->reply_(c, bad ? 207 : 200, kJson, body.data(), body.size());
}

bool HapServer::prepare_(Connection &c, const Request &request, uint64_t now) {
  JsonReader json(reinterpret_cast<const char *>(request.body), request.body_len, text_, sizeof(text_));
  int64_t ttl = -1;
  uint64_t pid = 0;  // a home hub's is random, of 64 bits
  if (json.next() != JsonReader::Token::kObject)
    return this->reply_status_(c, 400, kBadValue);
  for (JsonReader::Token t = json.next(); t == JsonReader::Token::kKey; t = json.next()) {
    const bool is_ttl = std::strcmp(text_, "ttl") == 0;
    if (!is_ttl && std::strcmp(text_, "pid") != 0) {
      if (!json.skip())
        return this->reply_status_(c, 400, kBadValue);
    } else if (json.next() != JsonReader::Token::kNumber) {
      return this->reply_status_(c, 400, kBadValue);
    } else if (is_ttl) {
      ttl = json.number();
    } else {
      pid = json.whole();
    }
  }
  if (ttl < 0 || pid == 0)
    return this->reply_status_(c, 400, kBadValue);
  c.prepared_pid_ = pid;
  c.prepared_until_ = now + static_cast<uint64_t>(ttl < 30000 ? ttl : 30000);
  return this->reply_status_(c, 200, kOk);
}

bool HapServer::write_chars_(Connection &c, const Request &request, uint64_t now) {
  using Token = JsonReader::Token;
  const auto *text = reinterpret_cast<const char *>(request.body);
  // The first pass only checks: a request that is not whole does nothing at all. It also
  // finds a pid, which may stand after the list.
  uint64_t pid = 0;
  {
    JsonReader json(text, request.body_len, text_, sizeof(text_));
    if (json.next() != Token::kObject)
      return this->reply_status_(c, 400, kBadValue);
    Token t = json.next();
    for (; t == Token::kKey; t = json.next()) {
      if (std::strcmp(text_, "pid") == 0) {
        if (json.next() != Token::kNumber)
          return this->reply_status_(c, 400, kBadValue);
        pid = json.whole();
      } else if (!json.skip()) {
        return this->reply_status_(c, 400, kBadValue);
      }
    }
    if (t != Token::kObjectEnd || json.next() != Token::kEnd)
      return this->reply_status_(c, 400, kBadValue);
  }
  const bool stale = pid != 0 && (pid != c.prepared_pid_ || now > c.prepared_until_);
  c.prepared_until_ = 0;
  host_.snapshot(&state_);
  JsonReader json(text, request.body_len, text_, sizeof(text_));
  Buffer body(65536);
  JsonWriter out(body);
  out.begin_object();
  out.key("characteristics");
  out.begin_array();
  bool multi = false;
  json.next();
  for (Token t = json.next(); t == Token::kKey; t = json.next()) {
    if (std::strcmp(text_, "characteristics") != 0) {
      json.skip();
      continue;
    }
    if (json.next() != Token::kArray)
      return this->reply_status_(c, 400, kBadValue);
    for (t = json.next(); t == Token::kObject; t = json.next()) {
      int64_t aid = 0, iid = 0, number = 0;
      int subscribe = -1;
      bool have_number = false, want_response = false;
      char *tlv = nullptr;  // a string value: kept behind the key in text_
      for (t = json.next(); t == Token::kKey; t = json.next()) {
        char name[8];
        std::snprintf(name, sizeof(name), "%.7s", text_);
        if (std::strcmp(name, "value") != 0 && std::strcmp(name, "aid") != 0 && std::strcmp(name, "iid") != 0 &&
            std::strcmp(name, "ev") != 0 && std::strcmp(name, "r") != 0) {
          json.skip();
          continue;
        }
        const Token v = json.next();
        const bool plain = v == Token::kNumber || v == Token::kTrue || v == Token::kFalse;
        const int64_t n = v == Token::kNumber ? json.number() : (v == Token::kTrue ? 1 : 0);
        if (v == Token::kObject || v == Token::kArray)
          return this->reply_status_(c, 400, kBadValue);
        if (name[0] == 'a') {
          aid = n;
        } else if (name[0] == 'i') {
          iid = n;
        } else if (name[0] == 'e') {
          subscribe = n != 0 ? 1 : 0;
        } else if (name[0] == 'r') {
          want_response = n != 0;
        } else if (v == Token::kString) {
          // The members come in any order, so the text moves out of the reader's way.
          std::free(tlv);
          tlv = static_cast<char *>(std::malloc(std::strlen(text_) + 1));
          if (tlv != nullptr)
            std::memcpy(tlv, text_, std::strlen(text_) + 1);
        } else {
          have_number = plain;
          number = n;
        }
      }
      const int index = aid > 0 && aid < 1000 ? accessory_index(state_, static_cast<uint32_t>(aid)) : -1;
      const CharDef *def =
          index >= 0 && iid > 0 && iid < 1000 ? find_char(state_, static_cast<size_t>(index), static_cast<uint32_t>(iid)) : nullptr;
      int status = kOk;
      if (stale) {
        status = kBadValue;
      } else if (def == nullptr) {
        status = kNotThere;
      } else {
        const auto field = static_cast<size_t>(def->field);
        const auto zone = static_cast<uint8_t>(index >= 2 ? index - 1 : 0);
        if (subscribe >= 0) {
          if ((def->perms & kNotify) == 0) {
            status = kNoNotify;
          } else if (subscribe == 1) {
            if ((c.wants_[index] >> field & 1) == 0)
              c.knows_[index][field] = static_cast<int8_t>(this->number_(static_cast<size_t>(index), def->field));
            c.wants_[index] = static_cast<uint16_t>(c.wants_[index] | 1U << field);
          } else {
            c.wants_[index] = static_cast<uint16_t>(c.wants_[index] & ~(1U << field));
          }
        }
        if (status == kOk && (have_number || tlv != nullptr)) {
          HomeCommand command = HomeCommand::kDisarm;
          bool send = false;
          if ((def->perms & kWrite) == 0) {
            status = kReadOnly;
          } else if (def->format == Format::kTlv) {
            status = tlv != nullptr && camera_ != nullptr && camera_->write(zone, def->field, &c, tlv) ? kOk : kBadValue;
          } else if (!have_number) {
            status = kBadValue;
          } else if (def->field == Field::kIdentify) {
            identify_ = true;
          } else if (def->field == Field::kSystemTarget) {
            send = number == 0 || number == 1 || number == 3;
            status = send ? kOk : kBadValue;
            command = number == 0 ? HomeCommand::kStay : (number == 1 ? HomeCommand::kAway : HomeCommand::kDisarm);
          } else if (def->field == Field::kBypass) {
            send = (number != 0) != state_.zones[zone - 1].bypassed;
            command = number != 0 ? HomeCommand::kBypassOn : HomeCommand::kBypassOff;
          } else if (def->field == Field::kCapture) {
            send = number != 0;
            command = HomeCommand::kCapture;
            if (send)
              c.knows_[index][field] = 1;  // so that the next poll turns the switch off again
          }
          if (send)
            status = status_of(host_.command(command, zone));
          if (status == kOk && send && def->field != Field::kCapture)
            c.knows_[index][field] = static_cast<int8_t>(number);
        }
      }
      std::free(tlv);
      out.begin_object();
      out.kn("aid", aid);
      out.kn("iid", iid);
      out.kn("status", status);
      if (status == kOk && want_response && def != nullptr && this->read_status_(c, static_cast<size_t>(index), *def) == kOk) {
        this->value_(out, c, static_cast<size_t>(index), *def);
        multi = true;
      }
      out.end_object();
      multi = multi || status != kOk;
    }
  }
  out.end_array();
  out.end_object();
  if (!multi)
    return this->reply_(c, 204, kJson, nullptr, 0);
  if (body.failed())
    return this->reply_(c, 503, kJson, nullptr, 0);
  return this->reply_(c, 207, kJson, body.data(), body.size());
}

bool HapServer::picture_(Connection &c, const Request &request) {
  JsonReader json(reinterpret_cast<const char *>(request.body), request.body_len, text_, sizeof(text_));
  int64_t aid = 0;
  if (json.next() != JsonReader::Token::kObject)
    return this->reply_status_(c, 400, kBadValue);
  for (JsonReader::Token t = json.next(); t == JsonReader::Token::kKey; t = json.next()) {
    if (std::strcmp(text_, "aid") != 0) {
      if (!json.skip())
        return this->reply_status_(c, 400, kBadValue);
    } else if (json.next() == JsonReader::Token::kNumber) {
      aid = json.number();
    }
  }
  host_.snapshot(&state_);
  const int index = aid > 0 && aid < 1000 ? accessory_index(state_, static_cast<uint32_t>(aid)) : -1;
  if (index < 2 || !state_.zones[index - 2].camera)
    return this->reply_status_(c, 404, kNotThere);
  const auto zone = static_cast<uint8_t>(index - 1);
  const uint8_t *data = nullptr;
  size_t length = 0;
  if (!host_.picture(zone, &data, &length))
    return this->reply_(c, 200, "image/jpeg", kNoPicture, kNoPictureBytes);
  const bool sent = this->reply_(c, 200, "image/jpeg", data, length);
  host_.picture_done(zone);
  return sent;
}

void HapServer::poll(uint64_t now) {
  if (now - polled_ < kPollMs)
    return;
  polled_ = now;
  host_.snapshot(&state_);
  pairing_.set_shape(accessories_shape(state_));
  for (size_t i = 0; i < kConnections; i++) {
    Connection &c = connections_[i];
    if (!c.open() || !c.session_.secure || doomed_[i])
      continue;
    Buffer body(65536);
    JsonWriter json(body);
    bool any = false;
    for (size_t index = 0; index < kAccessories; index++) {
      if (c.wants_[index] == 0 || !accessory_exists(state_, index))
        continue;
      for (size_t f = 0; f < kFields; f++) {
        const auto field = static_cast<Field>(f);
        if ((c.wants_[index] >> f & 1) == 0 || !field_readable(state_, index, field))
          continue;
        const auto value = static_cast<int8_t>(this->number_(index, field));
        if (value == c.knows_[index][f])
          continue;
        const CharDef *def = find_field(state_, index, field);
        if (def == nullptr || this->read_status_(c, index, *def) != kOk)
          continue;
        c.knows_[index][f] = value;
        if (!any) {
          json.begin_object();
          json.key("characteristics");
          json.begin_array();
          any = true;
        }
        json.begin_object();
        json.kn("aid", accessory_aid(index));
        json.kn("iid", def->iid);
        this->value_(json, c, index, *def);
        json.end_object();
      }
    }
    if (!any)
      continue;
    json.end_array();
    json.end_object();
    if (body.failed() || !this->reply_(c, 200, kJson, body.data(), body.size(), "EVENT/1.0"))
      doomed_[i] = true;
  }
}

}  // namespace vhome

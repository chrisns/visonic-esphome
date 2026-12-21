#include "vt_stubs.h"

#include <cstring>
#include <utility>

namespace vt {

// ---------------------------------------------------------------------------- MemStore

MemStore::Entry *MemStore::find(uint32_t key) {
  for (Entry &entry : entries_) {
    if (entry.used && entry.key == key)
      return &entry;
  }
  return nullptr;
}

const MemStore::Entry *MemStore::find(uint32_t key) const {
  for (const Entry &entry : entries_) {
    if (entry.used && entry.key == key)
      return &entry;
  }
  return nullptr;
}

MemStore::Entry *MemStore::find_or_add(uint32_t key) {
  if (Entry *entry = find(key))
    return entry;
  for (Entry &entry : entries_) {
    if (!entry.used) {
      entry = Entry{};
      entry.used = true;
      entry.key = key;
      return &entry;
    }
  }
  return nullptr;
}

Status MemStore::read(uint32_t key, uint8_t *out, size_t len) {
  if (fail_read)
    return nvs_like ? Status::kBlank : Status::kFailed;  // a store that cannot be opened reads as empty
  const Entry *entry = find(key);
  if (entry == nullptr || !entry->present || entry->len != len)
    return Status::kBlank;  // absent, or stored with another length: the backends cannot tell
  if (nvs_like && entry->damaged)
    return Status::kBlank;  // the store's own check failed: it has dropped the record
  std::memcpy(out, entry->bytes, len);
  return Status::kOk;
}

Status MemStore::write(uint32_t key, const uint8_t *data, size_t len) {
  if (fail_write || len > Store::kMaxBytes)
    return Status::kFailed;
  Entry *entry = find_or_add(key);
  if (entry == nullptr)
    return Status::kFailed;
  std::memcpy(entry->bytes, data, len);
  entry->len = static_cast<uint8_t>(len);
  entry->present = true;
  entry->damaged = false;
  writes++;
  return Status::kOk;
}

Status MemStore::sync() {
  if (fail_sync)
    return Status::kFailed;
  for (Entry &entry : entries_) {
    if (!entry.used)
      continue;
    entry.durable_present = entry.present;
    entry.durable_len = entry.len;
    std::memcpy(entry.durable, entry.bytes, entry.len);
  }
  syncs++;
  return Status::kOk;
}

void MemStore::crash() {
  for (Entry &entry : entries_) {
    if (!entry.used)
      continue;
    entry.present = entry.durable_present;
    entry.len = entry.durable_len;
    std::memcpy(entry.bytes, entry.durable, entry.durable_len);
  }
}

bool MemStore::flip_bit(uint32_t key, size_t offset, uint8_t mask) {
  Entry *entry = find(key);
  if (entry == nullptr || !entry->present || offset >= entry->len)
    return false;
  entry->bytes[offset] = static_cast<uint8_t>(entry->bytes[offset] ^ mask);
  entry->damaged = true;
  return true;
}

bool MemStore::set_byte(uint32_t key, size_t offset, uint8_t value) {
  Entry *entry = find(key);
  if (entry == nullptr || !entry->present || offset >= entry->len)
    return false;
  entry->bytes[offset] = value;
  entry->damaged = true;
  return true;
}

bool MemStore::truncate(uint32_t key, size_t new_len) {
  Entry *entry = find(key);
  if (entry == nullptr || !entry->present || new_len > entry->len)
    return false;
  entry->len = static_cast<uint8_t>(new_len);
  entry->damaged = true;
  return true;
}

bool MemStore::erase(uint32_t key) {
  Entry *entry = find(key);
  if (entry == nullptr)
    return false;
  entry->present = false;
  entry->durable_present = false;
  return true;
}

bool MemStore::plant(uint32_t key, ByteView bytes) {
  if (bytes.size > Store::kMaxBytes)
    return false;
  Entry *entry = find_or_add(key);
  if (entry == nullptr)
    return false;
  std::memcpy(entry->bytes, bytes.data, bytes.size);
  std::memcpy(entry->durable, bytes.data, bytes.size);
  entry->len = entry->durable_len = static_cast<uint8_t>(bytes.size);
  entry->present = entry->durable_present = true;
  return true;
}

bool MemStore::copy(uint32_t from_key, uint32_t to_key) {
  const Entry *from = find(from_key);
  if (from == nullptr || !from->present)
    return false;
  uint8_t bytes[Store::kMaxBytes];
  const size_t len = from->len;
  std::memcpy(bytes, from->bytes, len);
  return plant(to_key, ByteView(bytes, len));
}

size_t MemStore::stored_len(uint32_t key) const {
  const Entry *entry = find(key);
  return entry != nullptr && entry->present ? entry->len : 0;
}

// ---------------------------------------------------------------------------- ScriptedSerial

uint64_t ScriptedSerial::arrival_us(const Burst &burst, uint32_t index) {
  // Ten bit times per byte: start bit, eight data bits, stop bit.
  return burst.start_us + (static_cast<uint64_t>(index) + 1) * 10000000ull / burst.baud;
}

ms_t ScriptedSerial::arrival_ms(int burst, uint32_t index) const {
  const uint64_t us = arrival_us(bursts_[static_cast<size_t>(burst)], index);
  return (us + 999) / 1000;
}

int ScriptedSerial::stream(ms_t start, uint32_t count, uint8_t seed) {
  if (bursts_.full())
    return -1;
  (void) bursts_.push_back(Burst{start * 1000ull, count, 0, baud, seed});
  return static_cast<int>(bursts_.size() - 1);
}

bool ScriptedSerial::inject(ms_t at, ByteView bytes) {
  Note note{};
  if (bytes.size > sizeof(note.bytes))
    return false;
  note.at = at;
  note.len = static_cast<uint8_t>(bytes.size);
  std::memcpy(note.bytes, bytes.data, bytes.size);
  note.done = false;
  // Reuse a spent entry before growing the list.
  for (Note &old : notes_) {
    if (old.done) {
      old = note;
      return true;
    }
  }
  return notes_.push_back(note) == Status::kOk;
}

void ScriptedSerial::land(uint8_t byte) {
  wire_bytes++;
  if (ring_.push(byte) != Status::kOk)
    dropped++;  // the ring is full: this byte is lost, as on the real UART
}

void ScriptedSerial::advance(ms_t now) {
  const uint64_t now_us = now * 1000ull;
  for (Note &note : notes_) {
    if (note.done || note.at > now)
      continue;
    for (uint8_t i = 0; i < note.len; i++)
      land(note.bytes[i]);
    note.done = true;
  }
  for (Burst &burst : bursts_) {
    while (burst.next < burst.count && arrival_us(burst, burst.next) <= now_us) {
      land(pattern(burst.seed, burst.next));
      burst.next++;
    }
  }
}

size_t ScriptedSerial::read(uint8_t *out, size_t cap) {
  size_t count = 0;
  while (count < cap && ring_.pop(&out[count]))
    count++;
  read_bytes += static_cast<uint32_t>(count);
  return count;
}

bool ScriptedSerial::next_arrival(ms_t *out) const {
  bool any = false;
  ms_t first = 0;
  for (const Note &note : notes_) {
    if (!note.done && (!any || note.at < first)) {
      first = note.at;
      any = true;
    }
  }
  for (const Burst &burst : bursts_) {
    if (burst.next >= burst.count)
      continue;
    const ms_t at = (arrival_us(burst, burst.next) + 999) / 1000;
    if (!any || at < first) {
      first = at;
      any = true;
    }
  }
  if (any)
    *out = first;
  return any;
}

bool ScriptedSerial::quiet() const {
  ms_t ignored = 0;
  return ring_.empty() && !next_arrival(&ignored);
}

Status ScriptedSerial::set_baud(uint32_t new_baud) {
  if (new_baud == 0)
    return Status::kBadArgument;
  if (new_baud == baud)
    return Status::kOk;  // already there: nothing to do, busy or not
  if (!tx_idle()) {
    baud_refused++;
    return Status::kBusy;  // a transmitted byte is still on the wire: the rate stays
  }
  baud = new_baud;
  baud_changes++;
  return Status::kOk;
}

#if !VCORE_OBSERVER
Status ScriptedSerial::transmit(ByteView bytes) {
  if (!link_up) {
    tx_refused++;
    return Status::kLinkDown;
  }
  if (refuse_tx > 0) {
    refuse_tx--;
    tx_refused++;
    return Status::kBusy;
  }
  tx_count++;
  tx_bytes += static_cast<uint32_t>(bytes.size);
  wire_.add(clock_.now * 1000, bytes.size, baud);
  Sent record{};
  record.at = clock_.now;
  record.len = static_cast<uint8_t>(bytes.size > 255 ? 255 : bytes.size);
  for (size_t i = 0; i < bytes.size && i < sizeof(record.bytes); i++)
    record.bytes[i] = bytes[i];
  (void) sent.push_back(record);  // only the first kTxLog are kept
  if (tap_ != nullptr)
    tap_(tap_ctx_, clock_.now, bytes);
  return Status::kOk;
}
#endif

uint32_t ScriptedSerial::count_sent(uint8_t first_byte) const {
  uint32_t count = 0;
  for (const Sent &record : sent) {
    if (record.len > 0 && record.bytes[0] == first_byte)
      count++;
  }
  return count;
}

// ---------------------------------------------------------------------------- ScriptedHttps

void ScriptedHttps::plan(uint32_t duration_ms, Status status, const char *reply) {
  plan_ms_ = duration_ms;
  plan_status_ = status;
  plan_reply_ = reply;
}

Status ScriptedHttps::submit(HttpsRequest &&request, JobId id) {
  if (busy_) {
    refused++;
    return Status::kBusy;  // the request is left untouched
  }
  submitted++;
  last_id = id;
  last_port = request.port;
  last_head.clear();
  (void) last_head.append(request.head.bytes().first(last_head.room()));
  held_ = std::move(request);
  held_id_ = id;
  busy_ = true;
  // The whole-job limit, as the real worker keeps it: a job that would run past it ends
  // at the limit with kTimeout and no reply, and the worker is free from then on.
  const uint32_t limit_ms = held_.job_timeout_ms;
  hit_limit_ = limit_ms != 0 && plan_ms_ > limit_ms;
  const uint32_t runs_ms = hit_limit_ ? limit_ms : plan_ms_;
  if (hit_limit_)
    limited++;
  // The worker receives the reply into the buffer that is its own to write.
  reply_len_ = std::strlen(plan_reply_);
  reply_cut_ = reply_len_ > kReplyBytes;  // as the real worker: what does not fit is cut, and said to be
  if (reply_cut_)
    reply_len_ = kReplyBytes;
  std::memcpy(reply_[fill_], plan_reply_, reply_len_);
  if (block_ != nullptr) {
    block_(block_ctx_, runs_ms);  // the job runs here, on the loop thread, and time passes
    finish_at_ = clock_.now;
  } else {
    finish_at_ = clock_.now + runs_ms;
  }
  return Status::kOk;
}

bool ScriptedHttps::deliver_due(Core &core, ms_t now) {
  if (!busy_ || finish_at_ > now)
    return false;
  busy_ = false;
  held_ = HttpsRequest{};  // the worker is done with the bytes: the loans end here, on the loop thread
  HttpsResult result;
  result.status = hit_limit_ ? Status::kTimeout : plan_status_ == Status::kOk && reply_cut_ ? Status::kOverflow : plan_status_;
  // This buffer is the completion's until it returns. The worker gets the other one.
  const uint8_t *const reply = reply_[fill_];
  if (!one_reply_buffer)
    fill_ ^= 1;
  if (!hit_limit_)
    result.reply = ByteView(reply, reply_len_);
  delivered++;
  core.on_https_done(held_id_, result, now);
  return true;
}

bool ScriptedHttps::next_due(ms_t *out) const {
  if (!busy_)
    return false;
  *out = finish_at_;
  return true;
}

// ---------------------------------------------------------------------------- ScriptedTcp

Status ScriptedTcp::connect(const char *host, uint16_t port) {
  if (host == nullptr || port == 0)
    return Status::kBadArgument;
  if (state_ != State::kDown) {
    refused++;
    return Status::kBusy;  // one connection
  }
  connects++;
  last_host = host;
  last_port = port;
  state_ = State::kConnecting;
  connect_done_ = clock_.now + connect_ms;
  will_fail_ = connect_fails;
  connect_fails = false;
  peer_close_ = false;
  return Status::kOk;
}

Result<size_t> ScriptedTcp::send(ByteView bytes) {
  if (state_ != State::kUp)
    return Status::kLinkDown;
  sends++;
  size_t take = bytes.size;
  if (take > window)
    take = window;
  if (echo && take > queue_.room())
    take = queue_.room();
  if (echo && take > 0 && segments_.full())
    take = 0;
  if (take < bytes.size)
    short_sends++;
  if (window != kUnlimited)
    window -= take;
  sent_bytes += static_cast<uint32_t>(take);
  if (echo && take > 0) {
    for (size_t i = 0; i < take; i++)
      (void) queue_.push(bytes[i]);
    (void) segments_.push(Segment{clock_.now + echo_delay_ms, static_cast<uint32_t>(take)});
  }
  return take;
}

void ScriptedTcp::close() {
  if (state_ != State::kDown)
    closes++;
  // Our own close is final and silent: what was on its way is gone and no event follows.
  state_ = State::kDown;
  peer_close_ = false;
  queue_.clear();
  segments_.clear();
}

bool ScriptedTcp::next_due(ms_t *out) const {
  if (state_ == State::kConnecting) {
    *out = connect_done_;
    return true;
  }
  if (state_ != State::kUp)
    return false;
  bool any = false;
  if (!segments_.empty()) {
    *out = segments_.front().due;
    any = true;
  }
  if (peer_close_ && (!any || peer_close_at_ < *out)) {
    *out = peer_close_at_;
    any = true;
  }
  return any;
}

bool ScriptedTcp::deliver_due(Core &core, ms_t now) {
  bool any = false;
  if (state_ == State::kConnecting && connect_done_ <= now) {
    any = true;
    events++;
    if (will_fail_) {
      state_ = State::kDown;
      core.on_tcp(TcpEvent::kClosed, ByteView(), now);
      return true;
    }
    state_ = State::kUp;
    core.on_tcp(TcpEvent::kConnected, ByteView(), now);
  }
  // The core may close the link from inside an event, so the state is looked at again each time.
  while (state_ == State::kUp && !segments_.empty() && segments_.front().due <= now &&
         !(peer_close_ && peer_close_at_ < segments_.front().due)) {
    Segment segment{};
    (void) segments_.pop(&segment);
    uint8_t chunk[128];
    while (state_ == State::kUp && segment.count > 0) {
      size_t count = 0;
      while (count < sizeof(chunk) && segment.count > 0 && queue_.pop(&chunk[count])) {
        count++;
        segment.count--;
      }
      if (count == 0)
        break;
      any = true;
      events++;
      core.on_tcp(TcpEvent::kData, ByteView(chunk, count), now);
    }
  }
  if (state_ == State::kUp && peer_close_ && peer_close_at_ <= now) {
    any = true;
    events++;
    state_ = State::kDown;
    peer_close_ = false;
    queue_.clear();
    segments_.clear();
    core.on_tcp(TcpEvent::kClosed, ByteView(), now);
  }
  return any;
}

}  // namespace vt

// vtap record stream: the format the tap sends to the Mac, and the code that builds it.
//
// This file has no ESP-IDF or ESPHome includes on purpose. The firmware uses it, and
// bench/firmware/host_test builds it on the Mac so the Python reader can be checked
// against the real packer. The Python twin is bench/vtap_format.py. Keep the two in step.
//
// One record on the wire (all integers little-endian):
//
//   A5 5A | type u8 | len u8 | seq u16 | payload[len] | crc u16
//
// The CRC is CRC-16/CCITT-FALSE (poly 0x1021, start 0xFFFF) over type, len, seq and payload.
// A reader that loses its place looks for A5 5A, checks the CRC, and if that fails moves on
// by one byte. Nothing in the stream is escaped, so a payload may hold A5 5A; the CRC is what
// tells a real record from a look-alike.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vtapwire {

static const uint8_t SYNC0 = 0xA5;
static const uint8_t SYNC1 = 0x5A;
static const uint8_t PROTO_VERSION = 1;
static const size_t MAX_PAYLOAD = 255;
static const size_t RECORD_OVERHEAD = 8;  // sync 2, type 1, len 1, seq 2, crc 2

enum RecordType : uint8_t {
  REC_HELLO = 0x01,
  REC_HEARTBEAT = 0x02,
  REC_BYTES = 0x03,
  REC_EDGES = 0x04,
  REC_EVENT = 0x05,
  REC_TEXT = 0x06,
  // 0x80 and up are written by the Mac recorder only. The firmware never sends them.
};

enum HelloFlags : uint8_t {
  HELLO_FIRST = 0x01,     // first hello after boot
  HELLO_EDGES = 0x02,     // edge capture is compiled in
  HELLO_LOOPBACK = 0x04,  // loopback test build
  HELLO_USB_JTAG = 0x08,  // stream goes out over the native USB port
};

enum ByteFlags : uint8_t {
  BF_FRAME_ERR = 0x01,   // UART reported a bad stop bit near this byte
  BF_BREAK = 0x02,       // UART reported a break near this byte
  BF_BATCHED = 0x04,     // more than one byte was waiting, so this time stamp is late
  BF_AFTER_OVF = 0x08,   // the hardware FIFO overflowed before this byte
  BF_PARITY = 0x10,
};

enum EventCode : uint8_t {
  EV_BAUD_BY_EDGES = 1,    // wire, a = old baud, b = new baud, c = measured bit time in ticks
  EV_BAUD_BY_ERRORS = 2,   // wire, a = old baud, b = new baud
  EV_STORM_BEGIN = 3,      // wire, a = edges counted in the window
  EV_STORM_END = 4,        // wire
  EV_BYTE_RING_DROP = 5,   // a = byte items lost since the last report
  EV_EDGE_RING_DROP = 6,   // a = edge items lost since the last report
  EV_FIFO_OVERFLOW = 7,    // wire, a = total overflows on that UART
  EV_LOOP_CYCLE = 8,       // loopback build: a = cycle number
  EV_LOOP_STEP = 9,        // loopback build: a = step index, b = cycle number
  EV_SETUP_ERROR = 10,     // a = stage, b = esp_err_t
};

// CRC-16/CCITT-FALSE, bit by bit. Records are short and the writer task has time to spare.
inline uint16_t crc16(const uint8_t *data, size_t len, uint16_t crc = 0xFFFF) {
  for (size_t i = 0; i < len; i++) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (int b = 0; b < 8; b++)
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

inline size_t put_u16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  return 2;
}
inline size_t put_u32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++)
    p[i] = static_cast<uint8_t>(v >> (8 * i));
  return 4;
}
inline size_t put_u64(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 8; i++)
    p[i] = static_cast<uint8_t>(v >> (8 * i));
  return 8;
}
// Unsigned LEB128. Returns the number of bytes written (1 to 5).
inline size_t put_varint(uint8_t *p, uint32_t v) {
  size_t n = 0;
  while (v >= 0x80) {
    p[n++] = static_cast<uint8_t>(v) | 0x80;
    v >>= 7;
  }
  p[n++] = static_cast<uint8_t>(v);
  return n;
}

// Where finished records go. Returns false if the bytes could not be queued.
typedef bool (*SinkFn)(void *ctx, const uint8_t *data, size_t len);

// Frames a payload as one record and hands it to the sink. Owns the sequence number.
class RecordWriter {
 public:
  RecordWriter(SinkFn sink, void *ctx) : sink_(sink), ctx_(ctx) {}

  bool emit(uint8_t type, const uint8_t *payload, size_t len) {
    if (len > MAX_PAYLOAD)
      return false;
    uint8_t buf[MAX_PAYLOAD + RECORD_OVERHEAD];
    buf[0] = SYNC0;
    buf[1] = SYNC1;
    buf[2] = type;
    buf[3] = static_cast<uint8_t>(len);
    put_u16(buf + 4, seq_);
    if (len)
      memcpy(buf + 6, payload, len);
    put_u16(buf + 6 + len, crc16(buf + 2, 4 + len));
    seq_++;
    records_++;
    bytes_ += len + RECORD_OVERHEAD;
    return sink_(ctx_, buf, len + RECORD_OVERHEAD);
  }

  uint32_t records() const { return records_; }
  uint32_t bytes() const { return bytes_; }

 private:
  SinkFn sink_;
  void *ctx_;
  uint16_t seq_{0};
  uint32_t records_{0};
  uint32_t bytes_{0};
};

// Builds BYTES records for one wire.
//
//   payload: wire u8 | base time u64 (microseconds) | entries
//   entry:   varint((dt << 1) | flagged) | value u8 | [flags u8 when flagged]
//
// dt is the time since the entry before it (since the base time for the first entry).
class BytesBuilder {
 public:
  void attach(RecordWriter *w, uint8_t wire) {
    w_ = w;
    wire_ = wire;
  }

  void add(uint64_t t_us, uint8_t value, uint8_t flags) {
    uint64_t dt = t_us >= last_ ? t_us - last_ : 0;
    // A long gap, a time that runs backwards or a full record starts a new record.
    if (len_ == 0 || t_us < last_ || dt > MAX_DT || len_ + 7 > LIMIT) {
      flush();
      buf_[0] = wire_;
      put_u64(buf_ + 1, t_us);
      len_ = 9;
      dt = 0;
    }
    uint32_t v = (static_cast<uint32_t>(dt) << 1) | (flags ? 1u : 0u);
    len_ += put_varint(buf_ + len_, v);
    buf_[len_++] = value;
    if (flags)
      buf_[len_++] = flags;
    last_ = t_us;
  }

  void flush() {
    if (len_ > 9 && w_ != nullptr)
      w_->emit(REC_BYTES, buf_, len_);
    len_ = 0;
  }

  // True while a record is being filled.
  bool open() const { return len_ > 0; }

 private:
  static const uint64_t MAX_DT = 1u << 26;  // 67 s
  static const size_t LIMIT = 240;
  RecordWriter *w_{nullptr};
  uint8_t wire_{0};
  uint8_t buf_[MAX_PAYLOAD];
  size_t len_{0};
  uint64_t last_{0};
};

// Builds EDGES records for one wire.
//
//   payload: wire u8 | time of first edge u64 (microseconds) | capture count of first edge u32
//            | level after first edge u8 | entries
//   entry:   varint((dticks << 1) | level after the edge)
//
// dticks is the capture-timer count since the edge before it, modulo 2^32. The capture timer
// latches in hardware, so these gaps do not depend on how late the interrupt ran. Every
// record carries its own absolute start, so a lost record costs only its own edges.
//
// The time of the first edge is read from the microsecond clock inside the interrupt, so it
// is late by the interrupt latency. Every later edge of the record gives a second opinion:
// its own clock reading minus its exact distance in ticks from the first edge. Latency only
// ever makes a reading late, so the earliest of these is the best one, and that is what the
// record carries.
class EdgesBuilder {
 public:
  void attach(RecordWriter *w, uint8_t wire) {
    w_ = w;
    wire_ = wire;
  }
  // Capture-timer ticks per microsecond (80 at 80 MHz). 0 switches the refinement off.
  void set_ticks_per_us(uint32_t tpu) { tpu_ = tpu; }

  void add(uint64_t t_us, uint32_t cap, uint8_t level) {
    uint32_t dticks = cap - last_cap_;
    // The count wraps (every 54 s at 80 MHz), so a long pause is judged by the clock, not
    // by the count. A long pause or a full record starts a new record.
    bool gap = t_us < last_t_ || t_us - last_t_ > MAX_GAP_US;
    if (len_ == 0 || gap || dticks > MAX_DTICKS || len_ + 5 > LIMIT) {
      flush();
      buf_[0] = wire_;
      put_u32(buf_ + 9, cap);
      buf_[13] = level & 1u;
      len_ = HEADER;
      first_t_ = t_us;
      first_cap_ = cap;
    } else {
      len_ += put_varint(buf_ + len_, (dticks << 1) | (level & 1u));
      if (tpu_ != 0) {
        const uint64_t back = static_cast<uint32_t>(cap - first_cap_) / tpu_;
        if (t_us >= back && t_us - back < first_t_)
          first_t_ = t_us - back;
      }
    }
    last_cap_ = cap;
    last_t_ = t_us;
  }

  void flush() {
    if (len_ >= HEADER && w_ != nullptr) {
      put_u64(buf_ + 1, first_t_);
      w_->emit(REC_EDGES, buf_, len_);
    }
    len_ = 0;
  }

  // True while a record is being filled.
  bool open() const { return len_ > 0; }

 private:
  static const uint32_t MAX_DTICKS = 1u << 24;  // 0.2 s at 80 MHz
  static const uint64_t MAX_GAP_US = 100000;
  static const size_t HEADER = 14;
  static const size_t LIMIT = 240;
  RecordWriter *w_{nullptr};
  uint8_t wire_{0};
  uint32_t tpu_{0};
  uint8_t buf_[MAX_PAYLOAD];
  size_t len_{0};
  uint32_t last_cap_{0};
  uint64_t last_t_{0};
  uint64_t first_t_{0};
  uint32_t first_cap_{0};
};

struct HelloInfo {
  uint8_t flags;
  uint64_t t_us;
  uint32_t tick_hz;
  uint32_t cpu_hz;
  uint32_t out_baud;
  uint8_t tap_pin[2];
  uint32_t uart_baud[2];
  uint8_t rx_full_thr;
  uint8_t rx_tout_symbols;
  uint16_t byte_ring_items;
  uint16_t edge_ring_items;
  uint8_t reset_reason;
  uint8_t board;  // 0 = ESP32, 1 = ESP32-S3
  uint8_t test_pin[2];  // 0xFF when there is no test transmitter
  const char *fw;
};

inline bool emit_hello(RecordWriter &w, const HelloInfo &h) {
  uint8_t p[MAX_PAYLOAD];
  size_t n = 0;
  p[n++] = PROTO_VERSION;
  p[n++] = h.flags;
  n += put_u64(p + n, h.t_us);
  n += put_u32(p + n, h.tick_hz);
  n += put_u32(p + n, h.cpu_hz);
  n += put_u32(p + n, h.out_baud);
  p[n++] = h.tap_pin[0];
  p[n++] = h.tap_pin[1];
  n += put_u32(p + n, h.uart_baud[0]);
  n += put_u32(p + n, h.uart_baud[1]);
  p[n++] = h.rx_full_thr;
  p[n++] = h.rx_tout_symbols;
  n += put_u16(p + n, h.byte_ring_items);
  n += put_u16(p + n, h.edge_ring_items);
  p[n++] = h.reset_reason;
  p[n++] = h.board;
  p[n++] = h.test_pin[0];
  p[n++] = h.test_pin[1];
  size_t fwlen = h.fw ? strlen(h.fw) : 0;
  if (fwlen > 100)
    fwlen = 100;
  p[n++] = static_cast<uint8_t>(fwlen);
  if (fwlen)
    memcpy(p + n, h.fw, fwlen);
  n += fwlen;
  return w.emit(REC_HELLO, p, n);
}

struct WireStats {
  uint32_t uart_baud;
  uint32_t bytes;
  uint32_t frame_errs;
  uint32_t breaks;
  uint32_t fifo_ovf;
  uint32_t edges;
  uint32_t edge_missed;
  uint32_t storms;
  uint32_t bit_ticks;
  // Items of this wire that the writer has put into records so far. Unlike the counts above
  // (taken in the interrupts), these match the stream exactly: between two heartbeats the
  // Mac must find just this many bytes and edges, or records were lost on the way.
  uint32_t sent_bytes;
  uint32_t sent_edges;
  uint8_t level;
  uint8_t flags;  // bit0 edge path seen recently, bit1 storm guard active
};

struct HeartbeatInfo {
  uint64_t t_us;
  uint32_t records_sent;
  uint32_t out_bytes;
  uint32_t byte_ring_drops;
  uint32_t edge_ring_drops;
  uint16_t byte_ring_high;
  uint16_t edge_ring_high;
  uint32_t out_stall_ms;
  uint32_t free_heap_min;
  WireStats wire[2];
};

inline bool emit_heartbeat(RecordWriter &w, const HeartbeatInfo &h) {
  uint8_t p[MAX_PAYLOAD];
  size_t n = 0;
  n += put_u64(p + n, h.t_us);
  n += put_u32(p + n, h.records_sent);
  n += put_u32(p + n, h.out_bytes);
  n += put_u32(p + n, h.byte_ring_drops);
  n += put_u32(p + n, h.edge_ring_drops);
  n += put_u16(p + n, h.byte_ring_high);
  n += put_u16(p + n, h.edge_ring_high);
  n += put_u32(p + n, h.out_stall_ms);
  n += put_u32(p + n, h.free_heap_min);
  for (int i = 0; i < 2; i++) {
    const WireStats &s = h.wire[i];
    n += put_u32(p + n, s.uart_baud);
    n += put_u32(p + n, s.bytes);
    n += put_u32(p + n, s.frame_errs);
    n += put_u32(p + n, s.breaks);
    n += put_u32(p + n, s.fifo_ovf);
    n += put_u32(p + n, s.edges);
    n += put_u32(p + n, s.edge_missed);
    n += put_u32(p + n, s.storms);
    n += put_u32(p + n, s.bit_ticks);
    n += put_u32(p + n, s.sent_bytes);
    n += put_u32(p + n, s.sent_edges);
    p[n++] = s.level;
    p[n++] = s.flags;
  }
  return w.emit(REC_HEARTBEAT, p, n);
}

inline bool emit_event(RecordWriter &w, uint64_t t_us, uint8_t code, uint8_t wire, uint32_t a, uint32_t b,
                       uint32_t c) {
  uint8_t p[22];
  size_t n = 0;
  n += put_u64(p + n, t_us);
  p[n++] = code;
  p[n++] = wire;
  n += put_u32(p + n, a);
  n += put_u32(p + n, b);
  n += put_u32(p + n, c);
  return w.emit(REC_EVENT, p, n);
}

inline bool emit_text(RecordWriter &w, uint64_t t_us, const char *text) {
  uint8_t p[MAX_PAYLOAD];
  size_t n = put_u64(p, t_us);
  size_t len = strlen(text);
  if (len > MAX_PAYLOAD - n)
    len = MAX_PAYLOAD - n;
  memcpy(p + n, text, len);
  return w.emit(REC_TEXT, p, n + len);
}

// What the interrupt handlers put in the rings. Both are 8 bytes.
struct ByteItem {
  uint32_t t_lo;  // low 32 bits of the microsecond clock at interrupt entry
  uint8_t value;
  uint8_t wire;
  uint8_t flags;
  uint8_t pad;
};

struct EdgeItem {
  uint32_t cap;   // capture timer count, latched by hardware at the edge
  uint32_t meta;  // (low 30 bits of the microsecond clock << 2) | (wire << 1) | level
};

// Rebuild a full time stamp from its low bits. `now` is a full reading taken close to the
// item: up to half a wrap before or after it (35 minutes for 32 bits, 9 minutes for 30).
inline uint64_t unwrap32(uint64_t now, uint32_t t_lo) {
  return now + static_cast<int64_t>(static_cast<int32_t>(t_lo - static_cast<uint32_t>(now)));
}
inline uint64_t unwrap30(uint64_t now, uint32_t t_lo30) {
  // Shift the 30-bit difference to the top of the word so its sign bit is real, then back.
  int32_t d = static_cast<int32_t>((t_lo30 - static_cast<uint32_t>(now)) << 2) >> 2;
  return now + static_cast<int64_t>(d);
}

// Single-producer, single-consumer ring. The producer is interrupt code on one core and the
// consumer is one task, so two indices and no lock are enough. A full ring drops the new
// item and counts it: the loss is reported, never hidden.
template<typename T> class SpscRing {
 public:
  // `storage` must hold `capacity` items and `capacity` must be a power of two.
  void init(T *storage, uint32_t capacity) {
    buf_ = storage;
    mask_ = capacity - 1;
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
  }

  inline bool push(const T &item) __attribute__((always_inline)) {
    uint32_t head = head_.load(std::memory_order_relaxed);
    uint32_t used = head - tail_.load(std::memory_order_acquire);
    if (used > mask_) {
      drops_.store(drops_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      return false;
    }
    buf_[head & mask_] = item;
    head_.store(head + 1, std::memory_order_release);
    if (used + 1 > high_)
      high_ = used + 1;
    return true;
  }

  bool pop(T &item) {
    uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == head_.load(std::memory_order_acquire))
      return false;
    item = buf_[tail & mask_];
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  uint32_t drops() const { return drops_.load(std::memory_order_relaxed); }
  uint32_t high_water() const { return high_; }
  uint32_t capacity() const { return mask_ + 1; }

 private:
  T *buf_{nullptr};
  uint32_t mask_{0};
  std::atomic<uint32_t> head_{0};
  std::atomic<uint32_t> tail_{0};
  std::atomic<uint32_t> drops_{0};
  volatile uint32_t high_{0};
};

// Picks a standard baud rate from pulse widths seen on the wire.
//
// Every pulse on a UART line is a whole number of bit times, and a frame that starts with
// 0D holds three pulses of exactly one bit. So the fastest standard rate whose bit time was
// seen at least three times in a burst is the rate of that burst. Slower rates also collect
// hits (four bits at 38400 look like one bit at 9600), which is why the fastest one wins.
struct BaudVote {
  static const int RATES = 5;
  static uint32_t rate(int i) {
    static const uint32_t table[RATES] = {115200, 57600, 38400, 19200, 9600};
    return table[i];
  }
  // True when `ticks` is within 12 percent of one bit at rate i.
  static bool near_bit(uint32_t ticks, uint32_t tick_hz, int i) {
    uint32_t bit = tick_hz / rate(i);
    uint32_t tol = bit / 8;
    return ticks + tol >= bit && ticks <= bit + tol;
  }
  // `hits[i]` counts pulses near one bit at rate i. Returns 0 when no rate has enough.
  static uint32_t pick(const uint16_t *hits) {
    for (int i = 0; i < RATES; i++)
      if (hits[i] >= 3)
        return rate(i);
    return 0;
  }
};

}  // namespace vtapwire

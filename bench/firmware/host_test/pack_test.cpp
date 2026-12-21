// Host-side check of vtap_wire.h. Built and run on the Mac by bench/tests/test_bench.py.
//
//   pack_test --check        run the built-in checks of the helpers, exit 0 if all hold
//   pack_test < script       read one command per line and write the record stream to stdout
//
// Script commands (all numbers decimal):
//   B wire t_us value flags          add a byte to the BYTES builder of that wire
//   E wire t_us cap level            add an edge to the EDGES builder of that wire
//   F                                flush all four builders, bytes first (one writer pass)
//   V t_us code wire a b c           event record
//   T t_us text...                   text record
//   H                                a fixed hello record
//   K                                a fixed heartbeat record
#include "../components/vtap/vtap_wire.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace vtapwire;

static bool to_stdout(void *, const uint8_t *data, size_t len) { return fwrite(data, 1, len, stdout) == len; }

static int fails = 0;
#define EXPECT(cond) \
  do { \
    if (!(cond)) { \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
      fails++; \
    } \
  } while (0)

static int self_check() {
  // CRC-16/CCITT-FALSE of "123456789" is 0x29B1.
  EXPECT(crc16(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0x29B1);

  uint8_t buf[8];
  EXPECT(put_varint(buf, 0) == 1 && buf[0] == 0);
  EXPECT(put_varint(buf, 127) == 1 && buf[0] == 127);
  EXPECT(put_varint(buf, 128) == 2 && buf[0] == 0x80 && buf[1] == 0x01);
  EXPECT(put_varint(buf, 0xFFFFFFFFu) == 5);

  // Time stamps rebuilt from their low bits, a little before and a little after "now".
  const uint64_t now = 0x1234567890ULL;
  EXPECT(unwrap32(now, static_cast<uint32_t>(now - 5000)) == now - 5000);
  EXPECT(unwrap32(now, static_cast<uint32_t>(now + 70)) == now + 70);
  const uint64_t edge = 0x100000010ULL;  // just past a 32-bit wrap
  EXPECT(unwrap32(edge, static_cast<uint32_t>(edge - 100)) == edge - 100);
  EXPECT(unwrap30(now, static_cast<uint32_t>(now - 5000) & 0x3FFFFFFFu) == now - 5000);
  EXPECT(unwrap30(now, static_cast<uint32_t>(now + 70) & 0x3FFFFFFFu) == now + 70);
  const uint64_t edge30 = 0x40000005ULL;  // just past a 30-bit wrap
  EXPECT(unwrap30(edge30, static_cast<uint32_t>(edge30 - 100) & 0x3FFFFFFFu) == edge30 - 100);

  // The ring keeps order, reports a full ring as a drop, and never overwrites.
  static int store[8];
  SpscRing<int> ring;
  ring.init(store, 8);
  for (int i = 0; i < 8; i++)
    EXPECT(ring.push(i));
  EXPECT(!ring.push(99));
  EXPECT(ring.drops() == 1);
  EXPECT(ring.high_water() == 8);
  int v = -1;
  for (int i = 0; i < 8; i++) {
    EXPECT(ring.pop(v) && v == i);
  }
  EXPECT(!ring.pop(v));
  EXPECT(ring.push(5) && ring.pop(v) && v == 5);

  // Rate vote at an 80 MHz capture clock.
  const uint32_t hz = 80000000;
  EXPECT(BaudVote::near_bit(2083, hz, 2));    // one bit at 38400
  EXPECT(BaudVote::near_bit(8333, hz, 4));    // one bit at 9600
  EXPECT(!BaudVote::near_bit(4167, hz, 2));   // two bits at 38400 are not one
  EXPECT(BaudVote::near_bit(8333, hz, 4) && !BaudVote::near_bit(8333, hz, 3));
  uint16_t at_38400[BaudVote::RATES] = {0, 0, 5, 3, 4};  // slower rates collect hits too
  EXPECT(BaudVote::pick(at_38400) == 38400);
  uint16_t at_9600[BaudVote::RATES] = {0, 0, 0, 0, 6};
  EXPECT(BaudVote::pick(at_9600) == 9600);
  uint16_t too_few[BaudVote::RATES] = {0, 0, 2, 1, 2};
  EXPECT(BaudVote::pick(too_few) == 0);

  EXPECT(sizeof(ByteItem) == 8);
  EXPECT(sizeof(EdgeItem) == 8);
  if (fails == 0)
    fprintf(stderr, "vtap_wire.h self-check: all checks hold\n");
  return fails == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc > 1 && std::string(argv[1]) == "--check")
    return self_check();

  RecordWriter rw(to_stdout, nullptr);
  BytesBuilder bytes_b[2];
  EdgesBuilder edges_b[2];
  for (uint8_t i = 0; i < 2; i++) {
    bytes_b[i].attach(&rw, i);
    edges_b[i].attach(&rw, i);
    edges_b[i].set_ticks_per_us(80);
  }
  char line[512];
  while (fgets(line, sizeof(line), stdin)) {
    unsigned long long t = 0;
    unsigned a = 0, b = 0, c = 0, d = 0, e = 0;
    switch (line[0]) {
      case 'B':
        if (sscanf(line + 1, "%u %llu %u %u", &a, &t, &b, &c) == 4)
          bytes_b[a & 1].add(t, static_cast<uint8_t>(b), static_cast<uint8_t>(c));
        break;
      case 'E':
        if (sscanf(line + 1, "%u %llu %u %u", &a, &t, &b, &c) == 4)
          edges_b[a & 1].add(t, b, static_cast<uint8_t>(c));
        break;
      case 'F':
        bytes_b[0].flush();
        bytes_b[1].flush();
        edges_b[0].flush();
        edges_b[1].flush();
        break;
      case 'V':
        if (sscanf(line + 1, "%llu %u %u %u %u %u", &t, &a, &b, &c, &d, &e) == 6)
          emit_event(rw, t, static_cast<uint8_t>(a), static_cast<uint8_t>(b), c, d, e);
        break;
      case 'T': {
        char text[400] = "";
        if (sscanf(line + 1, "%llu %399[^\n]", &t, text) >= 1)
          emit_text(rw, t, text);
        break;
      }
      case 'H': {
        HelloInfo h{};
        h.flags = HELLO_FIRST | HELLO_EDGES;
        h.t_us = 123456789ULL;
        h.tick_hz = 80000000;
        h.cpu_hz = 240000000;
        h.out_baud = 921600;
        h.tap_pin[0] = 34;
        h.tap_pin[1] = 35;
        h.uart_baud[0] = 9600;
        h.uart_baud[1] = 38400;
        h.rx_full_thr = 1;
        h.rx_tout_symbols = 2;
        h.byte_ring_items = 4096;
        h.edge_ring_items = 8192;
        h.reset_reason = 1;
        h.board = 0;
        h.test_pin[0] = 0xFF;
        h.test_pin[1] = 0xFF;
        h.fw = "vtap host test";
        emit_hello(rw, h);
        break;
      }
      case 'K': {
        HeartbeatInfo k{};
        k.t_us = 987654321ULL;
        k.records_sent = 11;
        k.out_bytes = 2222;
        k.byte_ring_drops = 3;
        k.edge_ring_drops = 4;
        k.byte_ring_high = 55;
        k.edge_ring_high = 666;
        k.out_stall_ms = 7;
        k.free_heap_min = 88888;
        for (int i = 0; i < 2; i++) {
          WireStats &s = k.wire[i];
          s.uart_baud = i ? 38400 : 9600;
          s.bytes = 100 + i;
          s.frame_errs = 2 + i;
          s.breaks = 3 + i;
          s.fifo_ovf = 4 + i;
          s.edges = 500 + i;
          s.edge_missed = 6 + i;
          s.storms = 7 + i;
          s.bit_ticks = 2083 + i;
          s.sent_bytes = 90 + i;
          s.sent_edges = 400 + i;
          s.level = 1;
          s.flags = static_cast<uint8_t>(1 + i);
        }
        emit_heartbeat(rw, k);
        break;
      }
      default:
        break;
    }
  }
  bytes_b[0].flush();
  bytes_b[1].flush();
  edges_b[0].flush();
  edges_b[1].flush();
  return 0;
}

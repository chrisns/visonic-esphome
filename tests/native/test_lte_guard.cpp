// What may cross the LTE link (vc_lte_guard.h): the control centre's traffic and nothing else.
#include <cstring>

#include "vc_lte_guard.h"
#include "vt.h"
#include "vt_stubs.h"

namespace {

using vcore::ByteView;
using vcore::LteRules;
using vcore::Status;

constexpr uint32_t kCloud = 0xC0000201;   // 192.0.2.1
constexpr uint32_t kCloud2 = 0xC0000202;
constexpr uint32_t kOther = 0xCB007105;   // 203.0.113.5
constexpr uint32_t kDns = 0xC6336401;     // 198.51.100.1
constexpr uint32_t kUs = 0x64400002;      // 100.64.0.2
constexpr uint16_t kLocalDns = 50123;
// The API, OTA, the capture endpoint, the board's own page, Apple Home.
constexpr uint16_t kListeners[] = {6053, 3232, 8080, 80, 51827};
constexpr uint8_t kTcp = 6, kUdp = 17, kIcmp = 1;
constexpr uint8_t kSyn = 2, kAck = 16, kSynAck = 18, kRst = 4;

LteRules rules() {
  LteRules r;
  r.host[0] = kCloud;
  r.host[1] = kCloud2;
  r.port[0] = 5001;
  r.port[1] = 8443;
  r.dns[0] = kDns;
  r.dns_local_port = kLocalDns;
  return r;
}

struct Packet {
  uint8_t b[60 + 20] = {};
  size_t size = 40;
  ByteView view() const { return ByteView(b, size); }
};
void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++)
    p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
Packet make(uint8_t protocol, uint32_t from, uint16_t sport, uint32_t to, uint16_t dport, uint8_t flags = kAck, size_t header = 20) {
  Packet p;
  p.b[0] = static_cast<uint8_t>(0x40 | (header / 4));
  p.b[9] = protocol;
  put32(p.b + 12, from);
  put32(p.b + 16, to);
  put16(p.b + header, sport);
  put16(p.b + header + 2, dport);
  p.b[header + 13] = flags;
  p.size = header + 20;
  return p;
}
bool out(const Packet &p) { return vcore::lte_may_send(rules(), p.view()); }
bool in(const Packet &p) { return vcore::lte_may_receive(rules(), p.view()); }

}  // namespace

VT_TEST(lte_out_only_to_the_control_centre) {
  VT_CHECK(out(make(kTcp, kUs, 50000, kCloud, 5001, kSyn)));
  VT_CHECK(out(make(kTcp, kUs, 50000, kCloud, 8443, kAck)));
  VT_CHECK(out(make(kTcp, kUs, 50000, kCloud2, 5001, kSyn)));
  VT_CHECK(out(make(kTcp, kUs, 50000, kCloud, 5001, kSyn, 24)));  // with IP options
  // Any other host or port: Home Assistant, the web, an update server.
  VT_CHECK(!out(make(kTcp, kUs, 50000, kOther, 5001, kSyn)));
  VT_CHECK(!out(make(kTcp, kUs, 50000, kOther, 443, kSyn)));
  VT_CHECK(!out(make(kTcp, kUs, 50000, kCloud, 443, kSyn)));
  VT_CHECK(!out(make(kTcp, kUs, 50000, kCloud, 0, kSyn)));
  // An answer to a connection somebody opens to us (the API, OTA, the capture endpoint).
  for (const uint16_t port : kListeners)
    VT_CHECK(!out(make(kTcp, kUs, port, kOther, 40000, kSynAck)));
  VT_CHECK(!out(make(kTcp, kUs, 6053, kCloud, 5001, kSynAck)));
  // mDNS, time, ping, broadcast.
  VT_CHECK(!out(make(kUdp, kUs, 5353, 0xE00000FB, 5353)));
  VT_CHECK(!out(make(kUdp, kUs, 50000, kOther, 123)));
  VT_CHECK(!out(make(kIcmp, kUs, 0, kCloud, 0)));
  VT_CHECK(!out(make(kUdp, kUs, 68, 0xFFFFFFFF, 67)));
}

VT_TEST(lte_dns_only_for_our_own_query) {
  VT_CHECK(out(make(kUdp, kUs, kLocalDns, kDns, 53)));
  VT_CHECK(in(make(kUdp, kDns, 53, kUs, kLocalDns)));
  // lwIP's own resolver uses another port: a name something else in the build asks for.
  VT_CHECK(!out(make(kUdp, kUs, 50124, kDns, 53)));
  VT_CHECK(!out(make(kUdp, kUs, kLocalDns, kOther, 53)));
  VT_CHECK(!out(make(kUdp, kUs, kLocalDns, kDns, 5353)));
  VT_CHECK(!in(make(kUdp, kOther, 53, kUs, kLocalDns)));
  VT_CHECK(!in(make(kUdp, kDns, 53, kUs, 50124)));
  LteRules quiet = rules();
  quiet.dns_local_port = 0;
  VT_CHECK(!vcore::lte_may_send(quiet, make(kUdp, kUs, 0, kDns, 53).view()));
  VT_CHECK(!vcore::lte_may_receive(quiet, make(kUdp, kDns, 53, kUs, 0).view()));
}

VT_TEST(lte_in_only_answers_from_the_control_centre) {
  VT_CHECK(in(make(kTcp, kCloud, 5001, kUs, 50000, kSynAck)));
  VT_CHECK(in(make(kTcp, kCloud, 8443, kUs, 50000, kAck)));
  VT_CHECK(in(make(kTcp, kCloud, 8443, kUs, 50000, kRst)));
  for (const uint16_t port : kListeners) {
    VT_CHECK(!in(make(kTcp, kOther, 40000, kUs, port, kSyn)));
    VT_CHECK(!in(make(kTcp, kOther, 40000, kUs, port, kAck)));
    // Even the control centre may not open a connection to us, from its own port either.
    VT_CHECK(!in(make(kTcp, kCloud, 5001, kUs, port, kSyn)));
    VT_CHECK(!in(make(kTcp, kCloud, 40000, kUs, port, kSyn)));
  }
  VT_CHECK(!in(make(kUdp, kOther, 5353, kUs, 5353)));
  Packet ping = make(kIcmp, kOther, 0x0800, kUs, 0);
  VT_CHECK(!in(ping));
  Packet too_big = make(kIcmp, kOther, 0x0304, kUs, 0);
  VT_CHECK(!in(too_big) && !out(too_big));
}

VT_TEST(lte_fragments_ipv6_and_short_packets_are_dropped) {
  Packet p = make(kTcp, kCloud, 5001, kUs, 50000);
  p.b[6] = 0x40;  // "do not fragment" alone is normal
  VT_CHECK(in(p));
  p.b[6] = 0x20;  // more fragments
  VT_CHECK(!in(p) && !out(p));
  p.b[6] = 0;
  p.b[7] = 1;  // not the first
  VT_CHECK(!in(p));
  Packet six = make(kTcp, kCloud, 5001, kUs, 50000);
  six.b[0] = 0x65;
  VT_CHECK(!in(six) && !out(six));
  const Packet whole = make(kTcp, kUs, 50000, kCloud, 5001);
  for (size_t n = 0; n < 34; n++)
    VT_CHECK(!vcore::lte_may_send(rules(), ByteView(whole.b, n)));
  VT_CHECK(!vcore::lte_may_send(rules(), ByteView()));
}

VT_TEST(lte_empty_rules_pass_nothing) {
  const LteRules none;
  vt::SeqRandom random(7);
  uint32_t passed = 0;
  for (int i = 0; i < 20000; i++) {
    Packet p;
    for (uint8_t &byte : p.b)
      byte = static_cast<uint8_t>(random.next_u32());
    p.b[0] = 0x45;
    p.b[6] = p.b[7] = 0;
    p.b[9] = i % 2 != 0 ? kTcp : kUdp;
    if (i % 4 == 0)
      std::memset(p.b + 12, 0, 12);  // address and port zero must not match an empty rule
    passed += vcore::lte_may_send(none, p.view()) || vcore::lte_may_receive(none, p.view());
  }
  VT_CHECK(passed == 0);
}

// ---------------------------------------------------------------------------- DNS

namespace {
constexpr const char *kName = "cloud.example.com";
// The answer: a CNAME and two addresses, names as pointers to the question.
size_t answer(uint8_t *m, uint16_t id) {
  size_t n = vcore::dns_build_query(id, kName, m, 512);
  m[2] = 0x81;
  m[3] = 0x80;
  m[7] = 3;
  const uint8_t cname[] = {0xC0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 4, 1, 'x', 0xC0, 18};
  std::memcpy(m + n, cname, sizeof(cname));
  n += sizeof(cname);
  for (const uint32_t a : {kCloud, kCloud2}) {
    const uint8_t head[] = {0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4};
    std::memcpy(m + n, head, sizeof(head));
    n += sizeof(head);
    put32(m + n, a);
    n += 4;
  }
  return n;
}
}  // namespace

VT_TEST(lte_dns_query_bytes) {
  uint8_t q[64];
  const size_t n = vcore::dns_build_query(0x1234, "ab.c", q, sizeof(q));
  const uint8_t want[] = {0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 2, 'a', 'b', 1, 'c', 0, 0, 1, 0, 1};
  VT_CHECK(n == sizeof(want) && std::memcmp(q, want, n) == 0);
  VT_CHECK(vcore::dns_build_query(1, "", q, sizeof(q)) == 0);
  VT_CHECK(vcore::dns_build_query(1, "a..b", q, sizeof(q)) == 0);
  VT_CHECK(vcore::dns_build_query(1, ".a", q, sizeof(q)) == 0);
  VT_CHECK(vcore::dns_build_query(1, "ab.c", q, sizeof(want) - 1) == 0);
  VT_CHECK(vcore::dns_build_query(1, "ab.c", q, sizeof(want)) == sizeof(want));
  char longest[65];
  std::memset(longest, 'a', 64);
  longest[64] = '\0';
  uint8_t big[128];
  VT_CHECK(vcore::dns_build_query(1, longest, big, sizeof(big)) == 0);
}

VT_TEST(lte_dns_answer_is_checked) {
  uint8_t m[512];
  const size_t n = answer(m, 77);
  uint32_t a[4];
  size_t count = 0;
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 77, kName, a, 4, &count) == Status::kOk);
  VT_CHECK(count == 2 && a[0] == kCloud && a[1] == kCloud2);
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 77, kName, a, 1, &count) == Status::kOk && count == 1);
  // Not our id, not our question, not an answer.
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 78, kName, a, 4, &count) == Status::kBadArgument);
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 77, "cloud.example.org", a, 4, &count) == Status::kBadArgument);
  m[2] = 0x01;
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 77, kName, a, 4, &count) == Status::kBadArgument);
  m[2] = 0x81;
  m[3] = 0x83;  // no such name
  VT_CHECK(vcore::dns_parse_answer(ByteView(m, n), 77, kName, a, 4, &count) == Status::kFailed && count == 0);
  m[3] = 0x80;
  for (size_t cut = 0; cut < n; cut++)
    VT_CHECK(vcore::dns_parse_answer(ByteView(m, cut), 77, kName, a, 4, &count) != Status::kOk);
}

// Damaged answers, in a buffer of the exact size so that the sanitizers see a read past it.
VT_TEST(lte_dns_damaged_answers_do_no_harm) {
  vt::SeqRandom random(11);
  uint8_t sound[512];
  const size_t n = answer(sound, 5);
  uint32_t a[3];
  for (int i = 0; i < 30000; i++) {
    uint8_t m[512];
    const size_t size = n - random.next_u32() % 20;
    uint8_t *at = &m[512 - size];  // ends where the array ends
    std::memcpy(at, sound, size);
    for (int k = 0; k < 3; k++)
      at[random.next_u32() % size] = static_cast<uint8_t>(random.next_u32());
    size_t count = 0;
    (void) vcore::dns_parse_answer(ByteView(at, size), 5, kName, a, 3, &count);
    VT_CHECK(count <= 3);
  }
}

VT_TEST(lte_ipv4_text) {
  uint32_t a = 0;
  VT_CHECK(vcore::parse_ipv4("192.0.2.1", &a) && a == kCloud);
  for (const char *bad : {"", "192.0.2", "192.0.2.1.", "192.0.2.256", "192.0.2.1a", "a.b.c.d", "1..2.3", "192.0.2.0001"})
    VT_CHECK(!vcore::parse_ipv4(bad, &a));
}

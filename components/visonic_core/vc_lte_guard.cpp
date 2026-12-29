#include "vc_lte_guard.h"

#include <cstring>

namespace vcore {

namespace {

constexpr uint8_t kIcmp = 1, kTcp = 6, kUdp = 17;
constexpr uint8_t kSyn = 0x02, kAck = 0x10, kRst = 0x04;

uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t be32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

struct Parts {
  uint8_t protocol = 0;
  uint32_t from = 0, to = 0;
  const uint8_t *inner = nullptr;
  size_t inner_len = 0;
};

bool take_apart(ByteView packet, Parts *out) {
  if (packet.data == nullptr || packet.size < 20 || (packet.data[0] >> 4) != 4)
    return false;
  const size_t header = static_cast<size_t>(packet.data[0] & 0x0F) * 4;
  if (header < 20 || packet.size < header)
    return false;
  if ((be16(packet.data + 6) & 0x3FFF) != 0)  // more fragments, or not the first one
    return false;
  out->protocol = packet.data[9];
  out->from = be32(packet.data + 12);
  out->to = be32(packet.data + 16);
  out->inner = packet.data + header;
  out->inner_len = packet.size - header;
  return true;
}

bool is_host(const LteRules &rules, uint32_t address) {
  if (address == 0)
    return false;
  for (const uint32_t host : rules.host)
    if (host == address)
      return true;
  return false;
}
bool is_port(const LteRules &rules, uint16_t port) {
  return port != 0 && (port == rules.port[0] || port == rules.port[1]);
}
bool is_dns(const LteRules &rules, uint32_t address) {
  return address != 0 && (address == rules.dns[0] || address == rules.dns[1]);
}

}  // namespace

bool lte_may_send(const LteRules &rules, ByteView packet) {
  Parts p;
  if (!take_apart(packet, &p))
    return false;
  if (p.protocol == kTcp)
    return p.inner_len >= 14 && is_host(rules, p.to) && is_port(rules, be16(p.inner + 2)) &&
           (p.inner[13] & (kSyn | kAck)) != (kSyn | kAck);  // we never answer a connection
  if (p.protocol == kUdp)
    return p.inner_len >= 8 && is_dns(rules, p.to) && be16(p.inner + 2) == 53 && rules.dns_local_port != 0 &&
           be16(p.inner) == rules.dns_local_port;
  return false;
}

bool lte_may_receive(const LteRules &rules, ByteView packet) {
  Parts p;
  if (!take_apart(packet, &p))
    return false;
  if (p.protocol == kTcp) {
    if (p.inner_len < 14 || !is_host(rules, p.from) || !is_port(rules, be16(p.inner)))
      return false;
    return (p.inner[13] & (kAck | kRst)) != 0;  // a bare SYN opens a connection to us
  }
  if (p.protocol == kUdp)
    return p.inner_len >= 8 && is_dns(rules, p.from) && be16(p.inner) == 53 && rules.dns_local_port != 0 &&
           be16(p.inner + 2) == rules.dns_local_port;
  // "Fragmentation needed": without it a connection over a narrow path stalls. lwIP answers it
  // with nothing.
  return p.protocol == kIcmp && p.inner_len >= 8 && p.inner[0] == 3 && p.inner[1] == 4;
}

// ---------------------------------------------------------------------------- DNS

size_t dns_build_query(uint16_t id, const char *host, uint8_t *out, size_t cap) {
  const size_t n = host == nullptr ? 0 : std::strlen(host);
  if (n == 0 || n > 253 || cap < 12 + n + 2 + 4)
    return 0;
  const uint8_t head[12] = {static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id), 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};
  std::memcpy(out, head, sizeof(head));
  size_t label = 12;  // where the length of the current label goes
  size_t at = 13;
  for (size_t i = 0; i <= n; i++) {
    if (i < n && host[i] != '.') {
      out[at++] = static_cast<uint8_t>(host[i]);
      continue;
    }
    const size_t len = at - label - 1;
    if (len == 0 || len > 63)
      return 0;
    out[label] = static_cast<uint8_t>(len);
    label = at++;
  }
  out[label] = 0;
  const uint8_t tail[4] = {0, 1, 0, 1};  // type A, class IN
  std::memcpy(out + at, tail, sizeof(tail));
  return at + sizeof(tail);
}

namespace {
char lower(uint8_t c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); }

// The offset after a name, or 0. A name ends with a zero label or with a pointer. Pointers
// are not followed: only the length matters here.
size_t skip_name(ByteView m, size_t at) {
  while (at < m.size) {
    const uint8_t len = m.data[at];
    if ((len & 0xC0) == 0xC0)
      return at + 2 <= m.size ? at + 2 : 0;
    if ((len & 0xC0) != 0)
      return 0;
    at += 1 + static_cast<size_t>(len);
    if (len == 0)
      return at <= m.size ? at : 0;
  }
  return 0;
}
}  // namespace

Status dns_parse_answer(ByteView message, uint16_t id, const char *host, uint32_t *addresses, size_t cap, size_t *count) {
  *count = 0;
  uint8_t asked[12 + 253 + 2 + 4];
  const size_t question = dns_build_query(id, host, asked, sizeof(asked));
  if (question == 0 || message.data == nullptr || message.size < question)
    return Status::kBadArgument;
  const uint8_t *m = message.data;
  if (be16(m) != id || (m[2] & 0xF8) != 0x80 || be16(m + 4) != 1)  // an answer to a plain query
    return Status::kBadArgument;
  for (size_t i = 12; i < question; i++)
    if (lower(m[i]) != lower(asked[i]))
      return Status::kBadArgument;
  if ((m[2] & 0x02) != 0 || (m[3] & 0x0F) != 0)  // cut short, or refused
    return Status::kFailed;
  size_t at = question;
  for (unsigned left = be16(m + 6); left > 0; left--) {
    at = skip_name(message, at);
    if (at == 0 || message.size - at < 10)
      return Status::kBadArgument;
    const uint16_t type = be16(m + at), cls = be16(m + at + 2), len = be16(m + at + 8);
    at += 10;
    if (message.size - at < len)
      return Status::kBadArgument;
    if (type == 1 && cls == 1 && len == 4 && *count < cap)
      addresses[(*count)++] = be32(m + at);
    at += len;
  }
  return *count > 0 ? Status::kOk : Status::kFailed;
}

bool parse_ipv4(const char *text, uint32_t *out) {
  if (text == nullptr)
    return false;
  uint32_t value = 0;
  for (int part = 0; part < 4; part++) {
    unsigned number = 0, digits = 0;
    while (*text >= '0' && *text <= '9' && digits < 4) {
      number = number * 10 + static_cast<unsigned>(*text++ - '0');
      digits++;
    }
    if (digits == 0 || digits > 3 || number > 255 || *text != (part < 3 ? '.' : '\0'))
      return false;
    if (part < 3)
      text++;
    value = (value << 8) | number;
  }
  *out = value;
  return true;
}

}  // namespace vcore

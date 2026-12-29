#pragma once
// What may cross the LTE link. The link exists for one purpose: connections this board makes
// to the control centre. Nothing else goes out and nobody can come in, whatever else the
// build listens on (the API, OTA, the capture endpoint).
//
//   out   TCP to a control centre address on one of its two ports, and the one DNS query
//         that found the address (our own resolver's port, to the carrier's servers).
//   in    TCP from those same addresses and ports that is not a new connection, the answer to
//         that query, and the ICMP that says a packet was too big.
//
// Everything else is dropped: IPv6, fragments, ping, broadcast, any other host. The rules
// start empty, so before the address is known only the query passes, and before that nothing.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_result.h"

namespace vcore {

// IPv4 addresses here are numbers: 192.0.2.1 is 0xC0000201.
struct LteRules {
  static constexpr size_t kHosts = 4;
  static constexpr size_t kDns = 2;
  uint32_t host[kHosts] = {};
  uint16_t port[2] = {};       // 0: unused
  uint32_t dns[kDns] = {};     // 0: unused
  uint16_t dns_local_port = 0;  // our resolver's own port. 0: no query is out
};

// The start of the packet, as much of it as is needed.
inline constexpr size_t kLteGuardBytes = 60 + 20;

// `packet` begins at the IPv4 header and holds its first kLteGuardBytes bytes, or all of it.
bool lte_may_send(const LteRules &rules, ByteView packet);
bool lte_may_receive(const LteRules &rules, ByteView packet);

// ---- the resolver's messages (RFC 1035): one A question and its answer
inline constexpr size_t kDnsMessageMax = 512;
// Bytes written, or 0 for a name that is not a host name or does not fit.
size_t dns_build_query(uint16_t id, const char *host, uint8_t *out, size_t cap);
// The addresses in the answer to that query: kOk with *count above 0. kFailed for a server's
// refusal or an answer with no address, kBadArgument for anything that is not the answer.
Status dns_parse_answer(ByteView message, uint16_t id, const char *host, uint32_t *addresses, size_t cap, size_t *count);
// "192.0.2.1". False for anything else, a host name included.
bool parse_ipv4(const char *text, uint32_t *out);

}  // namespace vcore

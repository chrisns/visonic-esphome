#pragma once
// Stand-in for lwIP's ip_addr.h: IPv4 only, as the adapter asks for (LWIP_DNS_ADDRTYPE_IPV4).
#include <cstdint>
struct ip_addr_t {
  uint32_t addr;  // network order, as lwIP keeps it
};
inline uint32_t ip_addr_get_ip4_u32(const ip_addr_t *address) { return address->addr; }

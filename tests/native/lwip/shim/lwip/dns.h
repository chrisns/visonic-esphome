#pragma once
// Stand-in for lwIP's dns.h: the one call the adapter makes, with lwIP's return codes. The
// model answers on its own "network thread" (fake_lwip.h, step()), as lwIP's tcpip thread does.
#include <cstdint>

#include "lwip/ip_addr.h"

// lwipopts.h of every esp32 build: the core lock is on (va_tcp.cpp refuses to build without it).
#define LWIP_TCPIP_CORE_LOCKING 1

typedef int8_t err_t;
// lwIP's err.h values.
#define ERR_OK 0
#define ERR_MEM -1
#define ERR_INPROGRESS -5
#define ERR_VAL -6
#define ERR_ARG -16
#define LWIP_DNS_ADDRTYPE_IPV4 0
typedef void (*dns_found_callback)(const char *name, const ip_addr_t *ipaddr, void *callback_arg);
err_t dns_gethostbyname_addrtype(const char *hostname, ip_addr_t *addr, dns_found_callback found, void *callback_arg,
                                 uint8_t dns_addrtype);

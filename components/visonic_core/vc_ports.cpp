#include "vc_ports.h"

namespace vcore {

bool is_loopback_ipv4(const char *address) {
  if (address == nullptr)
    return false;
  unsigned parts[4] = {0, 0, 0, 0};
  size_t part = 0;
  size_t digits = 0;
  for (const char *at = address;; at++) {
    const char c = *at;
    if (c >= '0' && c <= '9') {
      if (++digits > 3)
        return false;
      parts[part] = parts[part] * 10 + static_cast<unsigned>(c - '0');
      continue;
    }
    if (digits == 0 || parts[part] > 255)
      return false;  // an empty or oversized number
    if (c == '\0')
      break;
    if (c != '.' || ++part > 3)
      return false;
    digits = 0;
  }
  return part == 3 && parts[0] == 127;
}

}  // namespace vcore

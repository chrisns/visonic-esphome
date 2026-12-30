#pragma once
// The LTE side of the build (cloud.lte): the two networks as the core's BearerPolicy sees
// them, the guard on the PPP link, and the name lookup over it.
//
//   Route       what one connection of ours is made on: the interface to bind to and, on LTE,
//               the address. Every cloud connection of an LTE build is bound to an interface,
//               on Wi-Fi too: lwIP's default route never picks a network for it.
//   the guard   vcore::LteRules applied to every packet of the PPP interface. Out: the
//               interface's output function is replaced. In: ip4_input and ip6_input are
//               wrapped by the linker (-Wl,--wrap), because lwIP's PPP calls them itself.
//               Until the output guard is in place the backup does not count as up.
//   the lookup  one UDP socket bound to the PPP interface asks the carrier's own servers for
//               cloud.host. lwIP's resolver is not used on LTE: its queries would open the
//               guard to every name that anything in the build asks for.
//
// Loop thread, except where a function says otherwise. Nothing here waits.

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_LTE

#include <cstdint>

#include "esphome/components/visonic_core/vc_bearer.h"
#include "esphome/components/visonic_core/vc_lte_guard.h"

namespace esphome::visonic {

struct Route {
  bool lte = false;
  char interface[8] = "";  // lwIP's name of it. Empty: not up, and nothing may be dialled
  uint32_t address = 0;    // LTE only: where cloud.host is. 0: not known yet
};

class LteLink final : public vcore::BearerPort {
 public:
  struct Stats {
    uint32_t lookups = 0, lookups_failed = 0;
    uint32_t dropped_out = 0, dropped_in = 0;  // packets the guard stopped
    uint32_t passed_out = 0, passed_in = 0;
    uint32_t bytes_out = 0, bytes_in = 0;  // IP bytes since boot; in: the stopped packets too, they are paid for
  };

  void configure(const char *host, uint16_t port, uint16_t https_port) {
    this->host_ = host;
    this->ports_[0] = port;
    this->ports_[1] = https_port;
  }
  // Once per loop pass, before the core's tick.
  void poll(vcore::ms_t now, uint32_t random);

  Route route() const;
  bool on_lte() const { return this->selected_ == vcore::Bearer::kBackup; }
  bool lte_up() const { return this->up_[1]; }
  // A connection to `address` over LTE was not made: the next one tries the name's next address.
  void address_failed(uint32_t address);
  Stats stats() const;

  bool link_up(vcore::Bearer bearer) override { return this->up_[bearer == vcore::Bearer::kBackup ? 1 : 0]; }
  void select(vcore::Bearer bearer) override { this->selected_ = bearer; }
  bool probe_start() override;
  bool probe_take(bool *reached) override;

  // Any thread: ties a socket to an interface. False: it must not be used.
  static bool bind_to(int fd, const char *interface);

 private:
  void poll_links_();
  void poll_lookup_(vcore::ms_t now, uint32_t random);
  void end_lookup_();
  void ask_(vcore::ms_t now, uint32_t random);
  void poll_probe_(vcore::ms_t now);
  void end_probe_(bool reached);
  void push_rules_();

  const char *host_{nullptr};
  uint16_t ports_[2]{};
  vcore::Bearer selected_{vcore::Bearer::kPrimary};
  bool up_[2]{};
  char name_[2][8]{};
  vcore::LteRules rules_;
  // The lookup.
  uint32_t address_{0};
  static constexpr size_t FOUND = vcore::LteRules::kHosts - 1;  // one place is kept for the address in use
  uint32_t found_[FOUND]{};
  size_t found_count_{0};
  int dns_fd_{-1};
  uint16_t dns_id_{0};
  uint8_t dns_turn_{0};
  vcore::ms_t dns_until_{0}, dns_next_{0};
  // The probe of the primary.
  int probe_fd_{-1};
  vcore::ms_t probe_until_{0}, now_{0};
  bool probe_done_{false}, probe_reached_{false};
  uint32_t lookups_{0}, lookups_failed_{0};
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_LTE

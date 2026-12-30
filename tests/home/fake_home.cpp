// A home with no panel behind it, for the tests of the HomeKit server: the whole of
// components/visonic_home on a loopback port, and a line based control on stdin.
//
//   fake_home <identity file> <setup code>     prints "port N"
//   zone N open|closed|battery|tamper|known|gone    mode disarmed|stay|away|triggered
//   link 0|1    refuse 0|1    picture N <hex>|none   restart (forget nothing, close all)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include "hm_net.h"

using namespace vhome;

namespace {

uint64_t now_ms() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000 + static_cast<uint64_t>(t.tv_nsec) / 1000000;
}

struct FileStore final : IdentityStore {
  const char *path = "";
  bool load(Identity *out) override {
    std::FILE *f = std::fopen(path, "rb");
    if (f == nullptr)
      return false;
    const bool ok = std::fread(out, sizeof(*out), 1, f) == 1;
    std::fclose(f);
    return ok;
  }
  bool save(const Identity &identity) override {
    std::FILE *f = std::fopen(path, "wb");
    if (f == nullptr)
      return false;
    const bool ok = std::fwrite(&identity, sizeof(identity), 1, f) == 1;
    return std::fclose(f) == 0 && ok;
  }
};

struct SystemRandom final : Random {
  void fill(uint8_t *out, size_t length) override {
    std::FILE *f = std::fopen("/dev/urandom", "rb");
    if (f == nullptr || std::fread(out, 1, length, f) != length)
      std::abort();
    std::fclose(f);
  }
};

struct FakeHome final : HomeHost {
  HomeState state;
  HomePending pending;
  bool refuse = false;
  std::vector<uint8_t> pictures[kHomeZones];

  void snapshot(HomeState *out) override {
    *out = state;
    pending.apply(out, static_cast<uint32_t>(now_ms()));
  }
  HomeResult command(HomeCommand command, uint8_t zone) override {
    static const char *const NAMES[] = {"stay", "away", "disarm", "bypass_on", "bypass_off", "capture"};
    std::printf("command %s %u%s\n", NAMES[static_cast<int>(command)], zone, refuse ? " refused" : "");
    std::fflush(stdout);
    if (refuse)
      return HomeResult::kRefused;
    pending.taken(command, zone, static_cast<uint32_t>(now_ms()));
    return HomeResult::kOk;
  }
  bool picture(uint8_t zone, const uint8_t **data, size_t *length) override {
    const std::vector<uint8_t> &p = pictures[zone - 1];
    *data = p.data();
    *length = p.size();
    return !p.empty();
  }
  void picture_done(uint8_t) override {}
};

void order(FakeHome &home, const std::string &line) {
  char what[16] = "", a[16] = "", b[16] = "";
  std::sscanf(line.c_str(), "%15s %15s %15s", what, a, b);
  const std::string w = what, x = a, y = b;
  const int n = std::atoi(a);
  if (w == "link") {
    home.state.link = n != 0;
  } else if (w == "refuse") {
    home.refuse = n != 0;
  } else if (w == "mode") {
    home.state.mode = x == "stay" ? HomeMode::kStay : x == "away" ? HomeMode::kAway : x == "triggered" ? HomeMode::kTriggered : HomeMode::kDisarmed;
  } else if (w == "zone" && n >= 1 && n <= static_cast<int>(kHomeZones)) {
    HomeZone &z = home.state.zones[n - 1];
    if (y == "open" || y == "closed")
      z.on = y == "open";
    else if (y == "battery")
      z.battery_low = true;
    else if (y == "tamper")
      z.tamper = true;
    else if (y == "bypassed")
      z.bypassed = true;
    else if (y == "gone")
      z = HomeZone{};
  } else if (w == "picture" && n >= 1 && n <= static_cast<int>(kHomeZones)) {
    std::vector<uint8_t> &p = home.pictures[n - 1];
    p.clear();
    const size_t at = line.find(y == "none" ? "none" : y);
    for (size_t i = at; y != "none" && i + 1 < line.size(); i += 2)
      p.push_back(static_cast<uint8_t>(std::strtoul(line.substr(i, 2).c_str(), nullptr, 16)));
  }
  std::printf("done %s\n", what);
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 3 || !setup_code_ok(argv[2]))
    return 2;
  FileStore store;
  store.path = argv[1];
  SystemRandom random;
  PairingManager pairing(store, random);
  pairing.begin(argv[2]);
  FakeHome home;
  home.state.link = true;
  home.state.mode = HomeMode::kDisarmed;
  home.state.can_bypass = true;
  home.state.can_capture = true;
  const HomeSensor kinds[] = {HomeSensor::kContact, HomeSensor::kMotion, HomeSensor::kSmoke, HomeSensor::kLeak, HomeSensor::kCarbonMonoxide, HomeSensor::kMotion};
  for (size_t i = 0; i < 6; i++) {
    HomeZone &z = home.state.zones[i];
    z.sensor = kinds[i];
    z.known = true;
    z.camera = i == 5;
    std::snprintf(z.name, sizeof(z.name), "Zone \"%u\"", static_cast<unsigned>(i + 1));
  }
  static HapServer *server = new HapServer(pairing, home, AccessoryInfo{"Test bridge", "Test", "0001", "1.2.3"});
  HapNet net(*server);
  uint16_t port = 0;
  for (uint16_t p = 21000 + static_cast<uint16_t>(getpid() % 20000), end = static_cast<uint16_t>(p + 50); p != end; p++) {
    if (net.start(htonl(INADDR_LOOPBACK), p)) {
      port = p;
      break;
    }
  }
  std::printf("port %u\nid %s\n", port, pairing.device_text());
  std::fflush(stdout);
  std::string pending;
  while (port != 0) {
    net.run_once(now_ms(), 20);
    pollfd in{0, POLLIN, 0};
    if (::poll(&in, 1, 0) > 0) {
      char data[4096];
      const auto n = ::read(0, data, sizeof(data));
      if (n <= 0)
        break;
      pending.append(data, static_cast<size_t>(n));
      size_t end;
      while ((end = pending.find('\n')) != std::string::npos) {
        order(home, pending.substr(0, end));
        pending.erase(0, end + 1);
      }
    }
  }
  net.stop();
  delete server;
  return 0;
}

// A home with no panel behind it, for the tests of the HomeKit server: the whole of
// components/visonic_home on a loopback port, and a line based control on stdin.
//
//   fake_home <identity file> <setup code> <web password>     prints "port N" and "web N"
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

#include "hm_camera.h"
#include "hm_net.h"
#include "hm_server.h"
#include "hm_web.h"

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

struct FakeHome final : HomeHost, WebHost, PictureSource {
  // A pattern that the test makes for itself: every sample from 16 to 235.
  uint32_t drawing = 1;
  uint32_t version(uint8_t) override { return drawing; }
  bool draw(uint8_t zone, uint8_t *i420) override {
    for (size_t i = 0; i < kVideoBytes; i++)
      i420[i] = static_cast<uint8_t>(16 + (i * 7 + i / 320 * 13 + drawing * 31 + zone) % 220);
    return true;
  }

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

  // The page's side: "state" answers at once, "slow" never, all else echoes what was asked.
  std::string asked;
  bool start(const char *action, const char *body, size_t length) override {
    if (!asked.empty())
      return false;
    asked = std::string(action) + " " + std::string(body, length);
    std::printf("web %s\n", asked.c_str());
    std::fflush(stdout);
    return true;
  }
  int take(Buffer *answer) override {
    if (asked.empty() || asked.compare(0, 4, "slow") == 0)
      return 0;
    std::string text = "{\"ok\":true}";
    if (asked.compare(0, 5, "state") == 0) {
      text = "{\"mode\":\"disarmed\",\"target\":\"disarmed\",\"link\":true,\"version\":\"1\",\"home\":{\"paired\":0},\"allow\":{\"arm\":true,"
             "\"disarm\":true,\"bypass\":true,\"mute\":true,\"capture\":true,\"config\":true,\"config_write\":true,\"enrol\":true},\"zones\":["
             "{\"zone\":1,\"name\":\"Front door\",\"kind\":\"contact\",\"known\":true,\"on\":true},"
             "{\"zone\":6,\"name\":\"Hall camera\",\"kind\":\"motion\",\"known\":true,\"on\":false,\"camera\":true,\"picture\":true}]}";
    } else if (asked.compare(0, 12, "get_settings") == 0) {
      text = "{\"settings\":[{\"key\":\"EE_BELL_TIME\",\"name\":\"Bell time\",\"known\":true,\"value\":4,\"label\":\"4 minutes\",\"writable\":true,"
             "\"menu\":\"Outputs\",\"options\":[[3,\"3 minutes\"],[4,\"4 minutes\"]]}],\"next\":-1}";
    }
    answer->write(text.data(), text.size());
    asked.clear();
    return 200;
  }
  void cancel() override { asked.clear(); }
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
  if (argc != 4 || !setup_code_ok(argv[2]))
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
  static WebServer *web = new WebServer(home, random);
  web->begin(argv[3], pairing.device_text());
  static Camera *camera = new Camera(home, random);
  camera->set_address(htonl(INADDR_LOOPBACK));
  server->set_camera(camera);
  NetLoop net;
  // Two ports from the process number, so that tests can run side by side.
  const auto port = static_cast<uint16_t>(21000 + getpid() % 10000 * 2);
  if (!net.add(*server, port) || !net.add(*web, static_cast<uint16_t>(port + 1)) || !net.start(htonl(INADDR_LOOPBACK)))
    return 3;
  std::printf("port %u\nweb %u\nid %s\n", port, port + 1, pairing.device_text());
  std::fflush(stdout);
  std::string pending;
  while (true) {
    net.run_once(now_ms, camera->busy() ? 5 : 20);
    camera->poll(now_ms());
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
  delete web;
  delete camera;
  return 0;
}

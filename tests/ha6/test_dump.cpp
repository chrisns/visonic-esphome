// The debug dump (vh_dump.h, GET /visonic/dump): it is attached to public bug reports, so
// redaction happens on the device and fails closed. These tests seed the fixture codes, the
// panel id 1A2B3C, fixture phone numbers and zone names into the panel memory the decoder
// holds, render the dump, and scan it for every encoding of each. docs/design/ha-surface.md 9.7.

#include <cstdio>
#include <cstring>
#include <new>
#include <string>

#include "esphome/components/visonic_core/vc_aes.h"
#include "esphome/components/visonic_core/vc_cloud_side.h"
#include "esphome/components/visonic_core/vc_core.h"
#include "esphome/components/visonic_core/vc_log.h"
#include "esphome/components/visonic_core/vc_map.h"
#include "esphome/components/visonic_core/vc_panel_link.h"
#include "esphome/components/visonic_core/vc_panel_msg.h"
#include "rig.h"
#include "vh_capture.h"
#include "vh_dump.h"
#include "vt_jsonl.h"
#include "vt_stubs.h"

using namespace ha6;

namespace {

constexpr const char *kToken = "dummy-capture-token-0123456789";
// The fixture codes of the native rigs (tests/native/vt_master.h), the fixture panel id, and
// two phone numbers from Ofcom's drama ranges.
constexpr uint8_t kUserCode[2] = {0x12, 0x34};
constexpr uint8_t kDownloadCode[2] = {0x56, 0x78};
constexpr uint8_t kPanelId[3] = {0x1A, 0x2B, 0x3C};
constexpr const char *kPhones[] = {"07700900123", "02079460999"};
constexpr const char *kNames[] = {"Kitchen", "Attic"};
// The cloud's DC-09 key of the ESPHome test fixtures (tests/esphome/dummy_secrets.sh).
constexpr uint8_t kKey[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                              0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};

// Every part a real build hands the dump, each holding the build's secrets as the adapter
// gives them: the master its codes, the config engine the download code and the map, the
// cloud side the panel id, the key and the download code. A dump that read any of them
// would show it, and the scan would see it.
struct DumpRig {
  vt::VirtualClock clock;
  vt::SeqRandom random;
  vt::MemStore store;
  vt::RecordingLog log;
  vt::ScriptedSerial serial{clock};
  vt::ScriptedHttps https{clock};
  vt::ScriptedTcp tcp{clock};
  vcore::Core core{vcore::Ports{clock, random, store, log, serial, https, tcp}};
  vcore::PanelLink &link = core.link();
  vcore::SoftAesCbc aes;
  vcore::CloudSide side{core};
  vcore::CommandFlags flags{};
  SurfaceOptions options{};
  DumpParts parts{};
  CaptureEndpoint endpoint;
  vcore::ms_t now = 1000;

  DumpRig() {
    clock.now = now;
    vcore::MasterConfig master;
    master.have_download_code = true;
    std::memcpy(master.download_code, kDownloadCode, 2);
    master.have_user_code = true;
    std::memcpy(master.user_code, kUserCode, 2);
    master.panel_type = 8;
    link.master.configure(master);
    const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(8, 63);
    VT_CHECK(map.ok());
    vcore::CfgOptions cfg;
    cfg.map = map.value;
    cfg.download_code = kDownloadCode;
    cfg.allow_write = true;
    core.cfg().configure(cfg);
    VT_CHECK(aes.set_key(vcore::ByteView(kKey, sizeof(kKey))) == vcore::Status::kOk);
    vcore::CloudUplinkConfig cloud;
    cloud.host = "cloud.invalid";
    cloud.port = 5001;
    cloud.https_port = 8443;
    cloud.panel_id = "1A2B3C";
    cloud.cipher = &aes;
    cloud.flags.download_code = kDownloadCode;
    VT_CHECK(side.start(cloud, true, now) == vcore::Status::kOk);
    VT_CHECK(side.cloud_on());
    parts.version = "v1.2.3-4-gabcdef0";
    parts.esphome_version = "2026.10.2";
    parts.summary = "mode=master zones=36 maps=pmax_8_63 secrets=download_code+user_code+panel_id+capture_token";
    parts.cloud = kDumpCloudOn | kDumpCloudDc09;
    flags.home.arm = flags.home.bypass = true;
    parts.flags = &flags;
    parts.options = &options;
    parts.platform = &platform;
    parts.model = &link.model;
    parts.link = &link;
    parts.cfg = &core.cfg();
    parts.side = &side;
    endpoint.configure(kToken, nullptr);
    endpoint.configure_dump(&parts);
  }
  // Fixed numbers, so that no code turns up in them by chance.
  static void platform(DumpPlatform *out) {
    out->heap_free = 100000;
    out->heap_min = 90000;
    out->heap_largest = 80000;
    out->uptime_ms = 3600000;
    out->reset_reason = "software";
  }
  void frame(uint8_t type, const uint8_t *body, size_t len) {
    uint8_t buf[200];
    size_t n = 0;
    buf[n++] = 0x0D;
    buf[n++] = type;
    std::memcpy(buf + n, body, len);
    n += len;
    buf[n++] = 0x00;  // the reader has checked the checksum
    buf[n++] = 0x0A;
    link.decoder.on_panel_frame(vcore::ByteView(buf, n), now);
  }
  // The panel's 3C: FD 0A 00 00 <revision> <type> 01 00 00 00 (tests/native/vt_panel_sim.cpp).
  void details(uint8_t type, uint8_t revision) {
    const uint8_t body[] = {0xFD, 0x0A, 0x00, 0x00, revision, type, 0x01, 0x00, 0x00, 0x00};
    frame(0x3C, body, sizeof(body));
  }
  void block(uint16_t addr, const uint8_t *data, size_t len) {
    uint8_t body[3 + 160];
    body[0] = static_cast<uint8_t>(addr & 0xFF);
    body[1] = static_cast<uint8_t>(addr >> 8);
    body[2] = static_cast<uint8_t>(len);
    std::memcpy(body + 3, data, len);
    frame(0x3F, body, 3 + len);
  }
};

alignas(DumpRig) unsigned char g_rig_mem[sizeof(DumpRig)];
DumpRig *g_rig = nullptr;

DumpRig &fresh() {
  if (g_rig != nullptr)
    g_rig->~DumpRig();
  g_rig = new (g_rig_mem) DumpRig();
  return *g_rig;
}

// The secret bytes that are planted at every address the map's gate hides: both codes, the
// panel id and the first phone number as the panel stores it (BCD, F filled).
constexpr uint8_t kPlant[] = {0x12, 0x34, 0x56, 0x78, 0x1A, 0x2B, 0x3C, 0x07, 0x70, 0x09, 0x00, 0x12, 0x3F};

void put_ascii(uint8_t *out, size_t cap, const char *text) {
  for (size_t i = 0; i < cap && text[i] != '\0'; i++)
    out[i] = static_cast<uint8_t>(text[i]);
}

// The memory image of the first pyvisonic vector, with secrets planted: the fixture user
// codes in the user table (the vector already holds 1234 there), the download code, names,
// phone numbers and the panel id in the zone strings and the device records, and the plant
// at every byte the exact map's gate hides. Then the download ends.
bool seed(DumpRig &rig, uint8_t type, uint8_t revision, bool finish = true) {
  rig.link.state.set_up(true);
  rig.link.state.set_mode(vcore::MasterMode::kDownload);
  rig.details(type, revision);
  rig.link.decoder.begin_download();
  rig.link.decoder.set_download_mode(true);
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(8, 63);
  vt::JsonFile file("tests/eprom/eprom_decode.jsonl");
  vt::JsonLine line;
  if (!file.is_open() || !file.next(&line) || !file.next(&line) || !map.ok())
    return false;
  static char list[16384];
  if (!line.get_str("blocks", list, sizeof(list)))
    return false;
  size_t plant = 0;
  for (char *p = list; *p != '\0';) {
    char *end = nullptr;
    const unsigned long addr = std::strtoul(p, &end, 10);
    if (end == p || *end != '=')
      return false;
    p = end + 1;
    uint8_t data[160];
    size_t len = 0;
    while (p[0] != '\0' && p[0] != ';' && len < sizeof(data)) {
      const char pair[3] = {p[0], p[1], '\0'};
      data[len++] = static_cast<uint8_t>(std::strtoul(pair, nullptr, 16));
      p += 2;
    }
    if (addr == 2712) {  // the user table: both fixture codes
      data[0] = kUserCode[0];
      data[1] = kUserCode[1];
      data[2] = kDownloadCode[0];
      data[3] = kDownloadCode[1];
    }
    if (addr >= 6400 && addr < 6896) {  // the zone strings: names, a code and a phone number
      put_ascii(data, len, addr == 6400 ? "Kitchen 1234 Attic 07700900123 02079460999 1A2B3C 5678" : "Attic");
    }
    if (addr >= 46338) {  // the device records
      for (size_t i = 0; i + 2 < len; i += 3) {
        data[i] = kPanelId[0];
        data[i + 1] = kPanelId[1];
        data[i + 2] = kPanelId[2];
      }
    }
    for (size_t i = 0; i < len; i++) {
      if (map.value.is_secret_address(static_cast<uint32_t>(addr + i), 1))
        data[i] = kPlant[plant++ % sizeof(kPlant)];
    }
    rig.block(static_cast<uint16_t>(addr), data, len);
    if (*p == ';')
      p++;
  }
  return !finish || rig.link.decoder.finish_download(rig.now);
}

// The whole dump, through the endpoint as the servers drive it, in chunks of `cap`.
std::string fetch(DumpRig &rig, size_t cap, size_t *chunks = nullptr) {
  std::string out;
  VT_CHECK(rig.endpoint.accept(rig.now));
  const CaptureEndpoint::Reply reply = rig.endpoint.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), rig.now);
  VT_CHECK(reply.status == 200 && reply.dump);
  char buf[2048];
  bool cut = false;
  size_t n = 0, count = 0;
  while ((n = rig.endpoint.next_dump(buf, cap, rig.now, &cut)) > 0) {
    VT_CHECK(n <= cap);
    out.append(buf, n);
    count++;
  }
  VT_CHECK(!cut);
  rig.endpoint.end(rig.now);
  if (chunks != nullptr)
    *chunks = count;
  return out;
}

std::string lower(const std::string &s) {
  std::string out = s;
  for (char &c : out)
    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return out;
}

void add_hex(std::string &out, const uint8_t *bytes, size_t n, const char *sep) {
  char two[3];
  for (size_t i = 0; i < n; i++) {
    std::snprintf(two, sizeof(two), "%02x", bytes[i]);
    if (i > 0)
      out += sep;
    out += two;
  }
}

// Every encoding of `bytes` the scan looks for: spaced and plain hex (BCD is the same), the
// bytes reversed, each byte's nibbles swapped, the bytes as decimal numbers, the whole as a
// big-endian number in decimal.
void encodings(const uint8_t *bytes, size_t n, std::vector<std::string> &out) {
  uint8_t rev[16], swap[16];
  for (size_t i = 0; i < n; i++) {
    rev[i] = bytes[n - 1 - i];
    swap[i] = static_cast<uint8_t>((bytes[i] << 4) | (bytes[i] >> 4));
  }
  for (const uint8_t *b : {bytes, static_cast<const uint8_t *>(rev), static_cast<const uint8_t *>(swap)}) {
    std::string spaced, plain, colon;
    add_hex(spaced, b, n, " ");
    add_hex(plain, b, n, "");
    add_hex(colon, b, n, ":");
    out.push_back(spaced);
    out.push_back(plain);
    out.push_back(colon);
  }
  uint64_t whole = 0;
  std::string dec;
  for (size_t i = 0; i < n; i++) {
    whole = whole << 8 | bytes[i];
    dec += (i > 0 ? " " : "") + std::to_string(bytes[i]);
  }
  out.push_back(std::to_string(whole));
  out.push_back(dec);
}

// A text as ASCII: the text itself (any case), and its bytes in hex.
void text_encodings(const char *text, std::vector<std::string> &out) {
  out.push_back(lower(text));
  encodings(reinterpret_cast<const uint8_t *>(text), std::strlen(text) < 16 ? std::strlen(text) : 16, out);
}

// A phone number: its digits, and as the panel keeps it (BCD, two digits a byte, and the
// nibbles the other way round), the first five bytes.
void phone_encodings(const char *digits, std::vector<std::string> &out) {
  out.push_back(digits);
  uint8_t bcd[8] = {};
  for (size_t i = 0; i < 10; i++)
    bcd[i / 2] = static_cast<uint8_t>(bcd[i / 2] | ((digits[i] - '0') << (i % 2 == 0 ? 4 : 0)));
  encodings(bcd, 5, out);
  text_encodings(digits, out);
}

struct Needles {
  std::vector<std::string> user, download, id, phone, name, key;
  Needles() {
    encodings(kUserCode, 2, user);
    text_encodings("1234", user);
    encodings(kDownloadCode, 2, download);
    text_encodings("5678", download);
    encodings(kPanelId, 3, id);
    text_encodings("1A2B3C", id);
    text_encodings("1a2b3c", id);
    for (const char *p : kPhones)
      phone_encodings(p, phone);
    for (const char *n : kNames)
      text_encodings(n, name);
    encodings(kKey, sizeof(kKey), key);
    encodings(kKey, 8, key);  // half the key is a leak too
    encodings(kKey + 8, 8, key);
  }
};

// The first needle of `family` found in `text`, or null.
const char *found(const std::string &text, const std::vector<std::string> &family) {
  const std::string hay = lower(text);
  for (const std::string &needle : family) {
    if (hay.find(lower(needle)) != std::string::npos)
      return needle.c_str();
  }
  return nullptr;
}

bool clean(const std::string &dump, bool report = true) {
  static const Needles needles;
  bool ok = true;
  const std::pair<const char *, const std::vector<std::string> *> families[] = {
      {"user code", &needles.user}, {"download code", &needles.download}, {"panel id", &needles.id},
      {"phone", &needles.phone},    {"name", &needles.name},        {"cloud key", &needles.key}};
  for (const auto &family : families) {
    if (const char *needle = found(dump, *family.second)) {
      if (report)
        std::printf("dump holds the %s as \"%s\"\n", family.first, needle);
      ok = false;
    }
  }
  return ok;
}

// The block of the seeded image that holds `addr`, unredacted, as a log would show it with
// no rule at all: the positive control of the scan.
std::string unredacted(DumpRig &rig, uint16_t addr, size_t len) {
  (void) rig;
  std::string out;
  // Re-plant the same bytes the seed writes there, independent of the decoder.
  uint8_t data[64] = {};
  if (addr == 2712) {
    data[0] = kUserCode[0];
    data[1] = kUserCode[1];
    data[2] = kDownloadCode[0];
    data[3] = kDownloadCode[1];
  } else if (addr == 6400) {
    put_ascii(data, sizeof(data), "Kitchen 1234 Attic 07700900123 02079460999 1A2B3C 5678");
  } else {
    for (size_t i = 0; i + 2 < sizeof(data); i += 3)
      std::memcpy(data + i, kPanelId, 3);
  }
  uint8_t body[3 + 16], frame[3 + 16 + 4];
  for (size_t off = 0; off < len; off += 16) {
    body[0] = static_cast<uint8_t>((addr + off) & 0xFF);
    body[1] = static_cast<uint8_t>((addr + off) >> 8);
    body[2] = 16;
    std::memcpy(body + 3, data + off, 16);
    const vcore::Result<size_t> built = vcore::msg_build(0x3F, vcore::ByteView(body, sizeof(body)), frame, sizeof(frame));
    VT_CHECK(built.ok());
    const vcore::RedactedFrame shown = vcore::Redactor::settings_frame(vcore::ByteView(frame, built.value), nullptr, 0, true);
    char text[vcore::RedactedFrame::kMaxText];
    shown.render(text, sizeof(text));
    out += text;
    out += "\n";
  }
  return out;
}

}  // namespace

// The scan finds what it looks for: each family in the bytes as a log with no rule shows them.
VT_TEST(dump_scan_positive_control) {
  DumpRig &rig = fresh();
  const Needles needles;
  const std::string users = unredacted(rig, 2712, 16);
  VT_CHECK(found(users, needles.user) != nullptr);
  VT_CHECK(found(users, needles.download) != nullptr);
  const std::string strings = unredacted(rig, 6400, 64);
  VT_CHECK(found(strings, needles.name) != nullptr);
  VT_CHECK(found(strings, needles.phone) != nullptr);
  VT_CHECK(found(unredacted(rig, 47218, 16), needles.id) != nullptr);
  VT_CHECK(!clean(users + strings, false));
  // The key, whole or as either half, in hex as a log would print it.
  std::string key;
  add_hex(key, kKey, sizeof(kKey), " ");
  VT_CHECK(found(key, needles.key) != nullptr);
  VT_CHECK(found(key.substr(24), needles.key) != nullptr);
  VT_CHECK(!clean("cloud key: " + key, false));
}

// The dump of a panel whose exact map is baked: no encoding of any planted secret, the panel
// id as the word REDACTED, and the harmless bytes the gate lets through still shown (a dump
// that hid everything would pass the scan too).
VT_TEST(dump_holds_no_code_id_phone_or_name) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 63));
  VT_CHECK(rig.link.decoder.eprom_done());
  VT_CHECK(rig.link.decoder.panel_revision() == 63);
  const std::string dump = fetch(rig, 1024);
  VT_CHECK(clean(dump));
  // Every part that holds a secret was read: a section left out would scan clean for nothing.
  VT_CHECK(dump.find("not in this build") == std::string::npos);
  VT_CHECK(dump.find("\non: true\n") != std::string::npos);        // the cloud side, started
  VT_CHECK(dump.find("map_known: true") != std::string::npos);      // the config engine, with its map
  VT_CHECK(dump.find("master_step: ") != std::string::npos);
  VT_CHECK(rig.link.master.config().have_download_code && rig.core.cfg().options().download_code != nullptr);
  VT_CHECK(dump.find("panel_id: REDACTED") != std::string::npos);
  VT_CHECK(dump.find("map_name: pmax_8_63") != std::string::npos);
  VT_CHECK(dump.find("map_baked: true") != std::string::npos);
  VT_CHECK(dump.find("eprom: the bytes this firmware holds") != std::string::npos);
  // 260 = 04 (the bell time) is no secret: shown, as a 3F of one byte at 0x0104.
  VT_CHECK(dump.find("0d 3f 04 01 01 04") != std::string::npos);
  // The zone records (2304, 0x0900) are there; the user table (2712, 0x0a98), the zone
  // strings (6400, 0x1900) and the device records (47218, 0xb872) never are, not even masked.
  VT_CHECK(dump.find("0d 3f 00 09 10") != std::string::npos);
  VT_CHECK(dump.find("0d 3f 98 0a") == std::string::npos);
  VT_CHECK(dump.find("0d 3f 00 19") == std::string::npos);
  VT_CHECK(dump.find("0d 3f 72 b8") == std::string::npos);
  VT_CHECK(dump.find(kToken) == std::string::npos);
  VT_CHECK(dump.find("version: v1.2.3-4-gabcdef0") != std::string::npos);
  VT_CHECK(dump.find("reset_reason: software") != std::string::npos);
  VT_CHECK(dump.rfind("# end\n") == dump.size() - 6);
  if (!clean(dump, false) || std::getenv("VT_PRINT_DUMP") != nullptr)
    std::printf("%s", dump.c_str());
}

// The map's gate is asked byte by byte: a byte it hides inside a range the dump shows makes
// the Redactor hide that line's data. Every 3F line of the dump either shows no planted byte
// sequence or is masked.
VT_TEST(dump_eprom_lines_pass_the_gate) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 63));
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(8, 63);
  VT_CHECK(map.ok());
  const std::string dump = fetch(rig, 2048);
  size_t lines = 0;
  for (size_t at = dump.find("0d 3f "); at != std::string::npos; at = dump.find("0d 3f ", at + 1)) {
    unsigned lo = 0, hi = 0, len = 0;
    VT_CHECK(std::sscanf(dump.c_str() + at, "0d 3f %2x %2x %2x", &lo, &hi, &len) == 3);
    const uint32_t addr = lo | hi << 8;
    bool secret = false;
    for (uint32_t i = 0; i < len; i++)
      secret = secret || map.value.is_secret_address(addr + i, 1);
    const size_t eol = dump.find('\n', at);
    const std::string line = dump.substr(at, eol - at);
    // A line that touches a hidden byte shows none of its data and not its checksum.
    if (secret)
      VT_CHECK(line.find("**") != std::string::npos);
    VT_CHECK((addr >= 257 && addr + len <= 261) || addr == 284 || (addr >= 2304 && addr + len <= 2368));
    lines++;
  }
  VT_CHECK(lines == 3 + 4);  // 257-259, 260, 284 and four lines of zone records
}

// No exact map for this type and revision (pmax_8_62 is not baked in the native build): the
// EPROM section is left out, and the dump says why.
VT_TEST(dump_without_exact_map_omits_eprom) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 62));
  VT_CHECK(!dump_map_for(8, 62, true));
  VT_CHECK(dump_map_for(8, 63, true));
  VT_CHECK(!dump_map_for(8, 63, false));
  const std::string dump = fetch(rig, 1024);
  VT_CHECK(dump.find("eprom: omitted, this build has no map for this exact panel type and revision") != std::string::npos);
  VT_CHECK(dump.find("0d 3f") == std::string::npos);
  VT_CHECK(dump.find("map_baked: false") != std::string::npos);
  VT_CHECK(clean(dump));
}

// Before the panel's 3C, and before the download ends, nothing of the memory is shown.
VT_TEST(dump_before_details_or_download_omits_eprom) {
  DumpRig &rig = fresh();
  std::string dump = fetch(rig, 1024);
  VT_CHECK(dump.find("eprom: omitted, the panel has not said its type and revision yet") != std::string::npos);
  VT_CHECK(dump.find("0d 3f") == std::string::npos);
  DumpRig &rig2 = fresh();
  VT_CHECK(seed(rig2, 8, 63, false));
  dump = fetch(rig2, 1024);
  VT_CHECK(dump.find("eprom: omitted, the start-up download has not finished") != std::string::npos);
  VT_CHECK(dump.find("0d 3f") == std::string::npos);
  VT_CHECK(clean(dump));
}

// G-N15 for the dump: no token, a wrong one or an empty configured one is 401 before
// anything else; without dump parts the path is a 404 like any other.
VT_TEST(dump_needs_the_token) {
  DumpRig &rig = fresh();
  CaptureEndpoint &e = rig.endpoint;
  const auto status = [&](const char *method, const char *token) {
    VT_CHECK(e.accept(rig.now));
    const CaptureEndpoint::Reply r = e.decide(method, "/visonic/dump", token, token != nullptr ? std::strlen(token) : 0, rig.now);
    char buf[256];
    bool cut = false;
    // A refused request gets no line of the dump.
    if (r.status != 200)
      VT_CHECK(e.next_dump(buf, sizeof(buf), rig.now, &cut) == 0);
    e.end(rig.now);
    return r.status;
  };
  VT_CHECK(status("GET", nullptr) == 401);
  VT_CHECK(status("GET", "") == 401);
  VT_CHECK(status("GET", "dummy-capture-token-012345678X") == 401);
  VT_CHECK(status("POST", nullptr) == 401);
  VT_CHECK(status("POST", kToken) == 405);
  VT_CHECK(status("GET", kToken) == 200);
  VT_CHECK(e.stats().refused_token == 4);
  CaptureEndpoint bare;
  bare.configure(kToken, nullptr);
  VT_CHECK(bare.accept(rig.now));
  VT_CHECK(bare.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), rig.now).status == 404);
  bare.end(rig.now);
  CaptureEndpoint empty;
  empty.configure("", nullptr);
  empty.configure_dump(&rig.parts);
  VT_CHECK(empty.accept(rig.now));
  VT_CHECK(empty.decide("GET", "/visonic/dump", "", 0, rig.now).status == 401);
  empty.end(rig.now);
}

// Streaming: a tiny cursor, whole lines into the caller's buffer, the same text whatever the
// chunk size, and a buffer smaller than one line gets nothing (fails closed).
VT_TEST(dump_streams_in_small_chunks) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 63));
  size_t small_chunks = 0, big_chunks = 0;
  const std::string small = fetch(rig, kDumpLineMax, &small_chunks);
  const std::string big = fetch(rig, 1024, &big_chunks);
  // The same text, but for the endpoint's own count of dumps sent, which the first fetch moved.
  const auto without_count = [](std::string text) {
    const size_t at = text.find("dumps: ");
    return at == std::string::npos ? text : text.erase(at, text.find('\n', at) - at);
  };
  VT_CHECK(without_count(small) == without_count(big));
  VT_CHECK(small != big);
  VT_CHECK(small.size() > 2048);  // far more than any one buffer the servers use
  VT_CHECK(small_chunks > big_chunks && big_chunks > 2);
  VT_CHECK(sizeof(DumpWriter) <= 8);
  VT_CHECK(rig.endpoint.stats().dumps == 2);
  // Every line ends with a newline and is shorter than kDumpLineMax.
  size_t start = 0;
  for (size_t nl = small.find('\n'); nl != std::string::npos; nl = small.find('\n', start)) {
    VT_CHECK(nl - start < kDumpLineMax);
    start = nl + 1;
  }
  VT_CHECK(start == small.size());
  // A buffer that cannot hold a line: nothing, and the dump is over.
  VT_CHECK(rig.endpoint.accept(rig.now));
  VT_CHECK(rig.endpoint.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), rig.now).status == 200);
  char tiny[kDumpLineMax - 1];
  bool cut = false;
  VT_CHECK(rig.endpoint.next_dump(tiny, sizeof(tiny), rig.now, &cut) == 0);
  rig.endpoint.end(rig.now);
  VT_CHECK(rig.endpoint.stats().dumps == 2);
}

// A slow client: past kDumpServeMs the response is cut and the endpoint is free again.
VT_TEST(dump_is_cut_after_its_time) {
  DumpRig &rig = fresh();
  CaptureEndpoint &e = rig.endpoint;
  VT_CHECK(e.accept(rig.now));
  VT_CHECK(e.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), rig.now).status == 200);
  char buf[kDumpLineMax];
  bool cut = false;
  VT_CHECK(e.next_dump(buf, sizeof(buf), rig.now, &cut) > 0 && !cut);
  VT_CHECK(e.next_dump(buf, sizeof(buf), rig.now + kDumpServeMs, &cut) == 0 && cut);
  // A lost end does not wedge the endpoint.
  VT_CHECK(!e.accept(rig.now + kDumpServeMs));
  VT_CHECK(e.accept(rig.now + kDumpServeMs + kCaptureEndSlackMs));
  e.end(rig.now + kDumpServeMs + kCaptureEndSlackMs);
  VT_CHECK(e.stats().dumps == 0);
}

// The gate inside one EPROM line: the user table (2712) and the download code are hidden by
// the exact map, so a line over them shows no data byte and no checksum; a map that is not
// valid hides every line; a line of no secret is shown whole.
VT_TEST(dump_eprom_line_hides_what_the_map_gates) {
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(8, 63);
  VT_CHECK(map.ok());
  VT_CHECK(map.value.is_secret_address(2712, 2));
  const uint8_t codes[16] = {0x12, 0x34, 0x56, 0x78, 0x12, 0x34, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x12, 0x34, 0x56, 0x78};
  const auto text = [](const vcore::RedactedFrame &f) {
    char buf[vcore::RedactedFrame::kMaxText];
    f.render(buf, sizeof(buf));
    return std::string(buf);
  };
  const std::string users = text(dump_eprom_frame(map.value, 2712, codes, 16));
  VT_CHECK(users.find("0d 3f 98 0a 10 ** **") == 0);
  VT_CHECK(clean(users));
  VT_CHECK(clean(text(dump_eprom_frame(vcore::PanelMap{}, 260, codes, 16))));
  VT_CHECK(text(dump_eprom_frame(vcore::PanelMap{}, 260, codes, 1)).find("**") != std::string::npos);
  const std::string bell = text(dump_eprom_frame(map.value, 260, codes + 6, 1));
  VT_CHECK(bell.find("0d 3f 04 01 01 00 ") == 0 && bell.find("**") == std::string::npos);
  // Too long for one line: only its length.
  VT_CHECK(text(dump_eprom_frame(map.value, 260, codes, 17)) == "<17 bytes>");
}

namespace {

// The longest zone line there can be: every zone enrolled with the longest shape and sensor
// words, every flag set. A model of its own, since the decoded one names no shape or sensor.
class WorstZones final : public vcore::PanelModel {
 public:
  WorstZones() {
    view_.zone_list_read = true;
    for (unsigned z = 1; z <= vcore::kZoneSlots; z++)
      list_.set(z, vcore::ZoneShape::kContactTrigger);
  }
  const vcore::PanelView &view() const override { return view_; }
  vcore::ZoneView zone(unsigned) const override {
    vcore::ZoneView z;
    z.known = z.open = z.bypassed = z.tamper = z.battery_low = z.missing = z.inactive = z.one_way = z.trouble = true;
    z.sensor = vcore::SensorKind::kShockContact;
    return z;
  }
  const vcore::ZoneTableRecord &zone_list() const override { return list_; }
  bool next_event(vcore::PanelEvent &) override { return false; }
  vcore::Ticket submit(const vcore::CommandRequest &, vcore::CommandDone, vcore::Outcome *refused) override {
    *refused = vcore::Outcome::kNotReady;
    return 0;
  }
  vcore::CaptureQueued capture_queued(vcore::Ticket) const override { return vcore::CaptureQueued::kIgnoredFull; }

 private:
  vcore::PanelView view_{};
  vcore::ZoneTableRecord list_ = vcore::ZoneTableRecord::fallback(vcore::Status::kBlank);
};

size_t count_of(const std::string &text, const char *what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
    n++;
  return n;
}

}  // namespace

// Zones as a real panel shows them: the decoded model refreshed after the download, a few
// zones with a state. Each enrolled zone gets its line; none is left out as too long (a line
// of every flag's name and value ran to 132 to 138 characters, past kDumpLineMax).
VT_TEST(dump_zone_lines_are_shown) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 63));
  for (unsigned zone : {3u, 9u, 40u}) {
    vcore::ZoneState *z = rig.link.state.zone_rw(zone);
    VT_CHECK(z != nullptr);
    z->present = true;
    z->enrolled = true;
    z->open = zone == 9 ? vcore::Tri::kTrue : vcore::Tri::kFalse;
    z->bypass = zone == 40;
    z->low_battery = zone == 40;
    z->missing = zone == 3 ? vcore::Tri::kTrue : vcore::Tri::kFalse;
    z->device_type = zone == 3 ? 0x2A : zone == 9 ? 0x01 : 0x14;  // a contact, a motion sensor, a type nobody knows
  }
  rig.link.model.refresh(rig.now);
  VT_CHECK(rig.link.model.view().zone_list_read);
  const std::string dump = fetch(rig, 1024);
  VT_CHECK(dump.find("<line too long") == std::string::npos);
  VT_CHECK(dump.find("\nzone 3: shape=unknown sensor=magnet flags=known,missing,trouble\n") != std::string::npos);
  VT_CHECK(dump.find("\napple_home.allow: arm bypass\n") != std::string::npos);
  VT_CHECK(dump.find("\nweb.allow: nothing\n") != std::string::npos);
  VT_CHECK(dump.find("\nzone 9: shape=unknown sensor=motion flags=known,open\n") != std::string::npos);
  VT_CHECK(dump.find("\nzone 40: shape=unknown sensor=unknown flags=known,bypassed,battery_low\n") != std::string::npos);
  VT_CHECK(clean(dump));
}

// The worst case fits: 64 zones, the longest words, every flag. None is left out.
VT_TEST(dump_longest_zone_line_fits) {
  DumpRig &rig = fresh();
  WorstZones worst;
  rig.parts.model = &worst;
  const std::string dump = fetch(rig, 1024);
  VT_CHECK(dump.find("<line too long") == std::string::npos);
  VT_CHECK(count_of(dump, "\nzone ") == vcore::kZoneSlots);
  VT_CHECK(dump.find("\nzone 64: shape=contact_trigger sensor=shock_contact "
                     "flags=known,open,bypassed,tamper,battery_low,missing,trouble\n") != std::string::npos);
  rig.parts.model = &rig.link.model;
}

// A slow client on the host server (va_ha_http_host.cpp): every chunk takes a second to
// send. The serve loop reads the clock before each chunk, so the dump is cut at
// kDumpServeMs. Before, the whole dump ran in one loop pass with that pass's time, and the
// limit never applied.
VT_TEST(dump_serve_loop_reads_the_clock_per_chunk) {
  DumpRig &rig = fresh();
  VT_CHECK(seed(rig, 8, 63));
  VT_CHECK(rig.endpoint.accept(rig.now));
  VT_CHECK(rig.endpoint.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), rig.now).status == 200);
  vcore::ms_t clock = rig.now;
  size_t chunks = 0;
  char buf[kDumpLineMax];
  const bool complete = serve_dump(rig.endpoint, buf, sizeof(buf), [&] { return clock; },
                                   [&](const char *, size_t) {
                                     clock += 1000;
                                     chunks++;
                                     return true;
                                   });
  VT_CHECK(!complete);
  VT_CHECK(chunks == kDumpServeMs / 1000);
  VT_CHECK(rig.endpoint.stats().cut == 1);
  rig.endpoint.end(clock);
  // A client that goes away: the loop stops at the first failed send.
  VT_CHECK(rig.endpoint.accept(clock));
  VT_CHECK(rig.endpoint.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), clock).status == 200);
  chunks = 0;
  VT_CHECK(!serve_dump(rig.endpoint, buf, sizeof(buf), [&] { return clock; }, [&](const char *, size_t) {
    chunks++;
    return false;
  }));
  VT_CHECK(chunks == 1);
  rig.endpoint.end(clock);
  // A fast client gets all of it.
  VT_CHECK(rig.endpoint.accept(clock));
  VT_CHECK(rig.endpoint.decide("GET", "/visonic/dump", kToken, std::strlen(kToken), clock).status == 200);
  std::string body;
  VT_CHECK(serve_dump(rig.endpoint, buf, sizeof(buf), [&] { return clock; }, [&](const char *data, size_t n) {
    body.append(data, n);
    return true;
  }));
  VT_CHECK(body.rfind("# end\n") == body.size() - 6);
  rig.endpoint.end(clock);
}

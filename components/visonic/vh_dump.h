#pragma once
// The debug dump: a text file a user downloads from the capture endpoint (GET /visonic/dump,
// same token) and attaches to a public bug report. Redaction happens here, on the device, and
// fails closed. Design: docs/design/ha-surface.md section 9.7.
//
// What the writer can put in a line, and nothing else:
//   * fixed words of this file and of vh_text.h, numbers and booleans;
//   * a build-time string (version, build summary) through a filter that keeps only
//     [A-Za-z0-9._+=x-] and spaces;
//   * a RedactedFrame (vc_log.h), the type the core's Log takes: panel memory reaches the
//     dump only from the decoder's fixed allow list (PanelDecoder::dump_range), then through
//     the Redactor's settings rule with the exact map's gate. The allow list is what keeps
//     phone numbers, e-mail addresses, the APN and receiver addresses out: the maps do not
//     mark those sensitive, and the gate covers the codes only.
// It never reads the build secrets (visonic_secrets.h), never asks for a SecretPass, never
// reads a zone label or a string table of the panel. The panel id is the word REDACTED.
//
// Streaming: the writer keeps a cursor of four bytes and renders whole lines into the
// caller's buffer, one chunk at a time. No buffer of the dump's size exists anywhere. Each
// chunk reads the state as it is then: the dump is a series of snapshots, not one.
//
// Portable: no ESPHome include.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_command_desk.h"
#include "esphome/components/visonic_core/vc_log.h"
#include "esphome/components/visonic_core/vc_map.h"

namespace vcore {
class PanelModel;
class PanelLink;
class CfgEngine;
class CloudSide;
}  // namespace vcore

namespace esphome::visonic {

class CaptureEndpoint;
class Surface;
struct SurfaceOptions;

// The longest line. A chunk buffer must hold at least one: a smaller one gets nothing.
inline constexpr size_t kDumpLineMax = 128;
inline constexpr const char *kDumpPath = "/visonic/dump";

// What only the platform knows, read at each chunk.
struct DumpPlatform {
  uint32_t heap_free = 0;
  uint32_t heap_min = 0;
  uint32_t heap_largest = 0;
  uint64_t uptime_ms = 0;
  const char *reset_reason = "unknown";  // a fixed word
};

// Cloud flags, booleans only (vcore::CloudFlags also holds the download code: not here).
inline constexpr uint16_t kDumpCloudOn = 1u << 0;
inline constexpr uint16_t kDumpCloudDc09 = 1u << 1;
inline constexpr uint16_t kDumpCloudArm = 1u << 2;
inline constexpr uint16_t kDumpCloudWrite = 1u << 3;
inline constexpr uint16_t kDumpCloudDownload = 1u << 4;
inline constexpr uint16_t kDumpCloudImages = 1u << 5;
inline constexpr uint16_t kDumpCloudCodeReads = 1u << 6;
inline constexpr uint16_t kDumpCloudMute = 1u << 7;
inline constexpr uint16_t kDumpCloudDryRun = 1u << 8;

// Everything the dump reads. Any pointer may be null: its section then says so.
struct DumpParts {
  const char *version = nullptr;        // git describe of the component, at build time
  const char *esphome_version = nullptr;
  const char *summary = nullptr;        // visonic_generated::BUILD_SUMMARY: options, secrets as "set"
  uint16_t cloud = 0;                   // kDumpCloud* bits
  const vcore::CommandFlags *flags = nullptr;
  const SurfaceOptions *options = nullptr;
  void (*platform)(DumpPlatform *out) = nullptr;
  const vcore::PanelModel *model = nullptr;
  const vcore::PanelLink *link = nullptr;
  const vcore::CfgEngine *cfg = nullptr;
  const vcore::CloudSide *side = nullptr;
  const Surface *surface = nullptr;
  const CaptureEndpoint *endpoint = nullptr;
};

class DumpWriter {
 public:
  void start() {
    section_ = 0;
    item_ = 0;
    open_ = true;
  }
  // Whole lines into `out`, at most `cap` bytes, no closing NUL. 0 at the end, and 0 for a
  // buffer that cannot hold the longest line (the dump then ends: it fails closed).
  size_t next(const DumpParts &parts, char *out, size_t cap);
  bool open() const { return open_; }
  void stop() { open_ = false; }

 private:
  uint8_t section_ = 0;
  uint16_t item_ = 0;
  bool open_ = false;
};
static_assert(sizeof(DumpWriter) <= 8, "the dump's cursor stays tiny: it is static RAM");

// The EPROM section's decision, exposed for the tests: the map that the dump may filter
// panel memory with. True only for a map of this exact type and revision.
bool dump_map_for(uint8_t panel_type, uint8_t revision, bool details_known);
// One EPROM line: `count` (at most 16) bytes of panel memory from `addr`, as a 3F frame
// through the Redactor's settings rule, with every byte `map`'s gate hides given as a
// sensitive range. A line that touches one shows none of its data.
vcore::RedactedFrame dump_eprom_frame(const vcore::PanelMap &map, uint32_t addr, const uint8_t *data, uint16_t count);

}  // namespace esphome::visonic

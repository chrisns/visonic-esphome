#pragma once
// Mirrors the reference tree's panel_config/engine.py: the read
// planner of the config engine (`PanelConfigEngine._plan`, eng:909-930).
//
// It turns the memory spans of some settings into as few raw reads as it can: spans are
// sorted, the same span is read once, and two neighbours share one read when the bytes
// between them number at most `merge_gap`, the read stays inside one block (0xB0 bytes) and
// no byte between them is secret (gate G-K03). So a read holds a secret only when one of
// the spans asked for is itself one.
//
// The planner takes spans, never settings. A span comes from map_access(), which is where
// the gate stands: without a SecretPass a secret setting has no span to give, so the
// engine, which never holds a pass, cannot plan a read of one (core-contracts.md section
// 13). The gap test asks the total gate (PanelMap::is_secret_address), which is stricter
// than the reference's own map ranges: it also knows the download code on every panel.
//
// Pure: no state, no allocation. The caller owns every buffer.

#include <cstddef>
#include <cstdint>

#include "vc_map.h"
#include "vc_result.h"

namespace vcore {

// T-E14 (timing-contract.md).
inline constexpr uint16_t kReadMergeGap = 16;      // a person's read: bytes two spans may be apart
inline constexpr uint16_t kSessionMergeGap = 176;  // an automatic refresh reads through wider gaps
inline constexpr uint16_t kMaxBlock = 176;         // the most bytes one read or write carries

struct CfgSpan {
  uint16_t addr = 0;
  uint16_t nbytes = 0;
  uint32_t end() const { return static_cast<uint32_t>(addr) + nbytes; }
};

// The spans to read, merged. `spans` is sorted in place (that is the only change made to
// it). Writes at most `cap` reads to `out` and returns their number. kOverflow when more are
// needed, kBadArgument for an empty span or one past the top of panel memory.
Result<size_t> cfg_plan_reads(const PanelMap &map, CfgSpan *spans, size_t count, uint16_t merge_gap, CfgSpan *out,
                              size_t cap);

}  // namespace vcore

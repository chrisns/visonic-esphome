// Mirrors the reference tree's panel_config/engine.py.
#include "vc_cfg_plan.h"

namespace vcore {

namespace {

bool before(const CfgSpan &a, const CfgSpan &b) { return a.addr < b.addr || (a.addr == b.addr && a.nbytes < b.nbytes); }

// Insertion sort: the lists are short (a job reads at most a batch of settings) and this
// needs no room of its own.
void sort_spans(CfgSpan *spans, size_t count) {
  for (size_t i = 1; i < count; i++) {
    const CfgSpan item = spans[i];
    size_t j = i;
    while (j > 0 && before(item, spans[j - 1])) {
      spans[j] = spans[j - 1];
      j--;
    }
    spans[j] = item;
  }
}

}  // namespace

Result<size_t> cfg_plan_reads(const PanelMap &map, CfgSpan *spans, size_t count, uint16_t merge_gap, CfgSpan *out,
                              size_t cap) {
  for (size_t i = 0; i < count; i++) {
    if (spans[i].nbytes == 0 || spans[i].end() > kMapAddressSpace)
      return Status::kBadArgument;
  }
  sort_spans(spans, count);
  size_t used = 0;
  uint32_t start = 0, stop = 0;
  for (size_t i = 0; i < count; i++) {
    const uint32_t addr = spans[i].addr;
    const uint32_t end = spans[i].end();
    if (used != 0) {
      // The reference compares the gap as a signed number: an overlap is a gap of zero or less.
      const bool overlaps = addr <= stop;
      const uint32_t gap = overlaps ? 0 : addr - stop;
      const uint32_t new_stop = end > stop ? end : stop;
      if (gap <= merge_gap && new_stop - start <= kMaxBlock && (overlaps || !map.is_secret_address(stop, gap))) {
        stop = new_stop;
        out[used - 1].nbytes = static_cast<uint16_t>(stop - start);
        continue;
      }
    }
    if (used == cap)
      return Status::kOverflow;
    start = addr;
    stop = end;
    out[used].addr = static_cast<uint16_t>(start);
    out[used].nbytes = static_cast<uint16_t>(stop - start);
    used++;
  }
  return used;
}

}  // namespace vcore

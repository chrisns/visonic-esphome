// The Home Assistant side of the capture arena (vc_capture_shelf.h). New design.
#include "vc_capture_shelf.h"

namespace vcore {

uint8_t CaptureShelf::offered(uint32_t capture_id, uint8_t image_id, uint8_t zone, CaptureOrigin origin, CaptureFileType type,
                              uint8_t slot, ms_t now) {
  now_ = now;
  uint8_t highest = 0;
  Entry *same = nullptr;
  for (Entry &e : entries_) {
    if (!e.used || e.capture_id != capture_id)
      continue;
    if (e.index > highest)
      highest = e.index;
    if (e.image_id == image_id)
      same = &e;
  }
  Entry *e = same;
  if (e == nullptr) {
    // A free entry, else the oldest one that has left the arena.
    for (Entry &x : entries_) {
      if (!x.used) {
        e = &x;
        break;
      }
    }
    if (e == nullptr) {
      for (Entry &x : entries_) {
        if (!x.in_arena && !x.pinned && (e == nullptr || x.offered_at < e->offered_at))
          e = &x;
      }
    }
    if (e == nullptr)
      return 0;
    *e = Entry();
    e->used = true;
    e->capture_id = capture_id;
    e->image_id = image_id;
    e->index = static_cast<uint8_t>(highest + 1);
  }
  e->in_arena = true;
  e->zone = zone;
  e->origin = origin;
  e->type = type;
  e->slot = slot;
  e->offered_at = now;
  return e->index;
}

void CaptureShelf::released(uint8_t slot) {
  for (Entry &e : entries_) {
    if (e.used && e.in_arena && e.slot == slot) {
      e.in_arena = false;
      e.pinned = false;
    }
  }
}

bool CaptureShelf::held(uint8_t slot, ms_t now) const {
  for (const Entry &e : entries_) {
    if (!e.used || !e.in_arena || e.slot != slot)
      continue;
    if (pin_live(e, now))
      return true;
    if (!e.fetched && now - e.offered_at < kCaptureFetchHoldMs)
      return true;
  }
  return false;
}

bool CaptureShelf::pinned(uint8_t slot, ms_t now) const {
  for (const Entry &e : entries_)
    if (e.used && e.in_arena && e.slot == slot && pin_live(e, now))
      return true;
  return false;
}

bool CaptureShelf::fetched(uint32_t capture_id, uint8_t image_id) const {
  for (const Entry &e : entries_) {
    if (e.used && e.capture_id == capture_id && e.image_id == image_id)
      return e.fetched;
  }
  return false;
}

CaptureShelf::Entry *CaptureShelf::find(uint32_t capture_id, uint8_t index) {
  for (Entry &e : entries_) {
    if (e.used && e.capture_id == capture_id && e.index == index)
      return &e;
  }
  return nullptr;
}

size_t CaptureShelf::list(CaptureFile *out, size_t cap) const {
  // Oldest first.
  size_t n = 0;
  const Entry *done[kCaptureShelfCap] = {};
  while (n < cap) {
    const Entry *next = nullptr;
    for (const Entry &e : entries_) {
      bool taken = false;
      for (size_t i = 0; i < n; i++)
        taken = taken || done[i] == &e;
      if (taken || !listable(e, now_))
        continue;
      if (next == nullptr || e.offered_at < next->offered_at)
        next = &e;
    }
    if (next == nullptr)
      break;
    done[n] = next;
    CaptureFile &f = out[n++];
    f.capture_id = next->capture_id;
    f.index = next->index;
    f.zone = next->zone;
    f.origin = next->origin;
    f.type = next->type;
    f.size = static_cast<uint32_t>(arena_.slot_bytes(next->slot).size);
    f.data = nullptr;  // only a pin gives the bytes
  }
  return n;
}

bool CaptureShelf::pin(uint32_t capture_id, uint8_t index, ms_t until, CaptureFile *out) {
  Entry *e = find(capture_id, index);
  if (e == nullptr || !listable(*e, now_))
    return false;
  const ms_t cap = now_ + kShelfPinMaxMs;
  e->pinned = true;
  e->pinned_until = until < cap ? until : cap;
  const ByteView bytes = arena_.slot_bytes(e->slot);
  out->capture_id = e->capture_id;
  out->index = e->index;
  out->zone = e->zone;
  out->origin = e->origin;
  out->type = e->type;
  out->size = static_cast<uint32_t>(bytes.size);
  out->data = bytes.data;
  return true;
}

bool CaptureShelf::peek(uint32_t capture_id, uint8_t index, CaptureFile *out) const {
  for (const Entry &e : entries_) {
    if (!e.used || e.capture_id != capture_id || e.index != index || !listable(e, now_))
      continue;
    const ByteView bytes = arena_.slot_bytes(e.slot);
    *out = CaptureFile{e.capture_id, e.index, e.zone, e.origin, e.type, static_cast<uint32_t>(bytes.size), bytes.data};
    return true;
  }
  return false;
}

void CaptureShelf::unpin(uint32_t capture_id, uint8_t index, bool complete) {
  Entry *e = find(capture_id, index);
  if (e == nullptr)
    return;
  e->pinned = false;
  if (complete)
    e->fetched = true;
}

}  // namespace vcore

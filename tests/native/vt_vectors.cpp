#include "vt_vectors.h"

#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <new>

#include "vc_codec.h"

namespace vt {

namespace {

// Families of tests/vectors that no C++ test reads yet, and why. A reason names the row of
// the design's triage that rules on it. Anything else in MANIFEST.jsonl must be read.
struct NotPorted {
  const char *family;
  const char *reason;
};
const NotPorted kNotPorted[] = {
    {"film_upload",
     "arbiter-manager-triage.md FI-09: FilmUploader.upload is SUCCESSOR, redesigned as one file at a time with the count "
     "from the second header (film-streaming.md section 5); its counters are not carried over"},
};

struct Seen {
  char family[48];
  int vectors;
  int failures;
};
Seen g_seen[128];
size_t g_seen_count = 0;

const Seen *find_seen(const char *family) {
  for (size_t i = 0; i < g_seen_count; i++) {
    if (std::strcmp(g_seen[i].family, family) == 0)
      return &g_seen[i];
  }
  return nullptr;
}

const NotPorted *find_not_ported(const char *family) {
  for (const NotPorted &row : kNotPorted) {
    if (std::strcmp(row.family, family) == 0)
      return &row;
  }
  return nullptr;
}

alignas(JsonFile) char g_storage[sizeof(JsonFile)];
bool g_storage_used = false;

}  // namespace

VectorFile::VectorFile(const char *family) : family_(family) {
  std::snprintf(path_, sizeof(path_), "tests/vectors/%s.jsonl", family);
  VT_CHECK(!g_storage_used);  // one file at a time
  g_storage_used = true;
  reader_ = new (g_storage) JsonFile(path_);
  opened_ = reader_->is_open();
  if (!opened_) {
    std::printf("FAIL cannot open %s\n", path_);
    VT_CHECK(false);
    return;
  }
  JsonLine head;
  opened_ = reader_->next(&head) && check_.header(head) && head.str_equals("fn", family);
  VT_CHECK(opened_);
  failures_before_ = g_failures;
}

VectorFile::~VectorFile() {
  reader_->~JsonFile();
  g_storage_used = false;
  g_where = "";
}

bool VectorFile::next(JsonLine *line) {
  if (!opened_ || !reader_->next(line))
    return false;
  if (!check_.body(*line)) {
    std::printf("FAIL %s:%d: %s\n", path_, reader_->line_number(), check_.error());
    VT_CHECK(false);
    return false;
  }
  line->get_str("id", id_, sizeof(id_));
  g_where = id_;
  return true;
}

void VectorFile::finish() {
  g_where = "";
  const bool clean = opened_ && !reader_->failed() && check_.finish();
  VT_CHECK(clean);
  if (reader_->failed())
    std::printf("FAIL %s:%d: %s\n", path_, reader_->line_number(), reader_->error());
  if (clean)
    vector_family_consumed(family_, check_.body_lines(), g_failures - failures_before_);
}

void vector_family_consumed(const char *family, int vectors, int failed_checks) {
  for (size_t i = 0; i < g_seen_count; i++) {
    if (std::strcmp(g_seen[i].family, family) == 0) {
      g_seen[i].failures += failed_checks;
      if (vectors > g_seen[i].vectors)
        g_seen[i].vectors = vectors;
      return;
    }
  }
  if (g_seen_count < sizeof(g_seen) / sizeof(g_seen[0])) {
    Seen &s = g_seen[g_seen_count++];
    std::snprintf(s.family, sizeof(s.family), "%s", family);
    s.vectors = vectors;
    s.failures = failed_checks;
  }
}

int vector_inventory() {
  int problems = 0;
  int families = 0, consumed = 0, not_ported = 0;
  int64_t total = 0, passed = 0, skipped = 0;
  {
    JsonFile *manifest = new (g_storage) JsonFile("tests/vectors/MANIFEST.jsonl");
    JsonLine line;
    int64_t want_total = -1, want_families = -1;
    if (!manifest->is_open() || !manifest->next(&line) || !is_fixture_header(line, "manifest")) {
      std::printf("FAIL vector inventory: tests/vectors/MANIFEST.jsonl does not open as a manifest\n");
      manifest->~JsonFile();
      return 1;
    }
    line.get_int("count", &want_total);
    line.get_int("families", &want_families);
    while (manifest->next(&line)) {
      char fn[48];
      int64_t count = -1;
      if (!line.get_str("fn", fn, sizeof(fn)) || !line.get_int("count", &count)) {
        std::printf("FAIL vector inventory: a manifest line without fn or count\n");
        problems++;
        continue;
      }
      families++;
      total += count;
      const Seen *seen = find_seen(fn);
      const NotPorted *np = find_not_ported(fn);
      if (seen != nullptr && np != nullptr) {
        std::printf("FAIL vector inventory: %s is read by a test and also listed as not ported\n", fn);
        problems++;
      } else if (seen != nullptr) {
        consumed++;
        if (seen->vectors != count) {
          std::printf("FAIL vector inventory: %s: %d vectors read, the manifest says %lld\n", fn, seen->vectors,
                      static_cast<long long>(count));
          problems++;
        } else if (seen->failures != 0) {
          std::printf("FAIL vector inventory: %s: %d failed checks\n", fn, seen->failures);
          problems++;
        } else {
          passed += count;
        }
      } else if (np != nullptr) {
        not_ported++;
        skipped += count;
        std::printf("vectors not ported  %-22s %4lld  %s\n", fn, static_cast<long long>(count), np->reason);
      } else {
        std::printf("FAIL vector inventory: no test reads the family %s (%lld vectors)\n", fn, static_cast<long long>(count));
        problems++;
      }
    }
    const bool manifest_ok = !manifest->failed();
    manifest->~JsonFile();
    if (!manifest_ok || families != want_families || total != want_total) {
      std::printf("FAIL vector inventory: the manifest's header does not match its lines\n");
      problems++;
    }
  }
  // Every file of the directory is the manifest, the scrub report or a family of the manifest.
  DIR *dir = opendir("tests/vectors");
  int files = 0;
  if (dir == nullptr) {
    std::printf("FAIL vector inventory: cannot list tests/vectors\n");
    return problems + 1;
  }
  for (dirent *entry = readdir(dir); entry != nullptr; entry = readdir(dir)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 7 || std::strcmp(entry->d_name + len - 6, ".jsonl") != 0)
      continue;
    files++;
    char family[64];
    std::snprintf(family, sizeof(family), "%.*s", static_cast<int>(len - 6), entry->d_name);
    if (std::strcmp(family, "MANIFEST") == 0 || std::strcmp(family, "SCRUB-REPORT") == 0)
      continue;
    if (find_seen(family) == nullptr && find_not_ported(family) == nullptr) {
      std::printf("FAIL vector inventory: tests/vectors/%s is read by no test and is not listed as not ported\n", entry->d_name);
      problems++;
    }
  }
  closedir(dir);
  // A family listed as not ported that the manifest does not have is a stale list.
  for (const NotPorted &row : kNotPorted) {
    bool listed = false;
    char path[160];
    std::snprintf(path, sizeof(path), "tests/vectors/%s.jsonl", row.family);
    FILE *f = std::fopen(path, "r");
    listed = f != nullptr;
    if (f != nullptr)
      std::fclose(f);
    if (!listed) {
      std::printf("FAIL vector inventory: %s is listed as not ported and has no file\n", row.family);
      problems++;
    }
  }
  std::printf("vector inventory: %d files, %d families, %d read by tests, %d not ported; %lld of %lld vectors passed, "
              "%lld not ported, %d problems\n",
              files, families, consumed, not_ported, static_cast<long long>(passed), static_cast<long long>(total),
              static_cast<long long>(skipped), problems);
  return problems;
}

int64_t vec_int(const JsonLine &line, const char *key, int64_t fallback) {
  int64_t value = fallback;
  line.get_int(key, &value);
  return value;
}

bool vec_bool(const JsonLine &line, const char *key) {
  bool value = false;
  VT_CHECK(line.get_bool(key, &value));
  return value;
}

bool hex_of(const JsonLine &line, const char *key, uint8_t *out, size_t cap, size_t *len) {
  *len = 0;
  if (!line.has(key))
    return false;
  const bool ok = line.get_hex(key, out, cap, len);
  VT_CHECK(ok);
  return ok;
}

vcore::ByteView hex_view(const JsonLine &line, const char *key, uint8_t *out, size_t cap) {
  size_t len = 0;
  hex_of(line, key, out, cap, &len);
  return vcore::ByteView(out, len);
}

const char *str_of(const JsonLine &line, const char *key, char *out, size_t cap) {
  out[0] = '\0';
  if (line.has(key))
    VT_CHECK(line.get_str(key, out, cap));
  return out;
}

bool hex_equals(const JsonLine &line, const char *key, vcore::ByteView bytes) {
  static uint8_t want[70000];
  size_t len = 0;
  if (!line.get_hex(key, want, sizeof(want), &len))
    return false;
  return vcore::ByteView(want, len).equals(bytes);
}

bool text_equals(const JsonLine &line, const char *key, const char *text, size_t len) {
  static char want[140000];
  if (!line.get_str(key, want, sizeof(want)))
    return false;
  return std::strlen(want) == len && std::memcmp(want, text, len) == 0;
}

bool ListWalk::next(const char **item, size_t *len) {
  // An empty text is no item; an empty text after a separator is one empty item.
  if (done_ || at_ == nullptr || (*at_ == '\0' && !after_sep_))
    return false;
  const char *end = std::strchr(at_, sep_);
  *item = at_;
  if (end == nullptr) {
    *len = std::strlen(at_);
    done_ = true;
  } else {
    *len = static_cast<size_t>(end - at_);
    at_ = end + 1;
    after_sep_ = true;
  }
  return true;
}

bool decode_hex(const char *text, size_t len, uint8_t *out, size_t cap, size_t *size) {
  *size = 0;
  if (len % 2 != 0 || len / 2 > cap)
    return false;
  for (size_t i = 0; i < len; i += 2) {
    const int high = vcore::hex_value(static_cast<uint8_t>(text[i]));
    const int low = vcore::hex_value(static_cast<uint8_t>(text[i + 1]));
    if (high < 0 || low < 0)
      return false;
    out[(*size)++] = static_cast<uint8_t>(high << 4 | low);
  }
  return true;
}

}  // namespace vt

#endif  // !VT_BAREMETAL

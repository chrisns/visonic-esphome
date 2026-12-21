// The HTTP requests and replies, and the camera file rebuild, against their vector families.
// The requests are compared byte for byte with what the reference wrote to its socket.
#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstring>

#include "vc_film.h"
#include "vc_http.h"
#include "vt.h"
#include "vt_vectors.h"

using namespace vcore;
using vt::hex_equals;
using vt::hex_view;
using vt::vec_bool;
using vt::vec_int;

namespace {
uint8_t g_a[70000];
uint8_t g_b[70000];
uint8_t g_c[70000];
uint8_t g_work[70000];
char g_s1[4096], g_s2[4096], g_s3[4096];

void check_url(const vt::JsonLine &line, const HttpUrl &url) {
  VT_CHECK(vt::text_equals(line, "x_host", url.host, std::strlen(url.host)));
  VT_CHECK(vec_int(line, "x_port", -1) == url.port && vec_bool(line, "x_tls") == url.tls);
}
}  // namespace

VT_TEST(ka_body_vectors) {
  vt::VectorFile file("ka_body");
  vt::JsonLine line;
  while (file.next(&line)) {
    const Result<size_t> got = keepalive_body(vt::str_of(line, "panel_id", g_s1, sizeof(g_s1)), hex_view(line, "rand", g_a, sizeof(g_a)),
                                              g_b, sizeof(g_b));
    VT_CHECK(got.ok() && hex_equals(line, "x_body", ByteView(g_b, got.value)));
  }
  file.finish();
}

VT_TEST(ka_poll_vectors) {
  vt::VectorFile file("ka_poll");
  vt::JsonLine line;
  while (file.next(&line)) {
    const Result<HttpUrl> url = http_parse_url(vt::str_of(line, "url", g_s1, sizeof(g_s1)));
    VT_CHECK(url.ok());
    if (!url.ok())
      continue;
    check_url(line, url.value);
    const Result<size_t> body = keepalive_body(vt::str_of(line, "panel_id", g_s2, sizeof(g_s2)), hex_view(line, "rand", g_a, sizeof(g_a)),
                                               g_b, sizeof(g_b));
    VT_CHECK(body.ok());
    const Result<size_t> request = keepalive_request(url.value, ByteView(g_b, body.value), g_c, sizeof(g_c));
    VT_CHECK(request.ok() && hex_equals(line, "x_request", ByteView(g_c, request.value)));
    const UpdateReply got = keepalive_poll_result(hex_view(line, "reply", g_a, sizeof(g_a)), g_work, sizeof(g_work));
    VT_CHECK(got.ok == vec_bool(line, "x_ok"));
    VT_CHECK(got.interval_ms == vec_int(line, "x_interval_ms", -1) && got.connect == vec_bool(line, "x_connect"));
  }
  file.finish();
}

VT_TEST(ka_interval_vectors) {
  vt::VectorFile file("ka_interval");
  vt::JsonLine line;
  while (file.next(&line)) {
    vt::str_of(line, "body", g_s1, sizeof(g_s1));
    const UpdateReply got = keepalive_parse_reply(text_view(g_s1));
    // The reference parses the JSON before it asks; a body that is not an object gives the
    // default and no connect. Here that is ok == false with the same two answers.
    VT_CHECK(got.interval_ms == vec_int(line, "x_interval_ms", -1) && got.connect == vec_bool(line, "x_connect"));
  }
  file.finish();
}

VT_TEST(http_reply_vectors) {
  vt::VectorFile file("http_reply");
  vt::JsonLine line;
  while (file.next(&line)) {
    const Result<HttpReply> got = http_parse_reply(hex_view(line, "raw", g_a, sizeof(g_a)), g_work, sizeof(g_work));
    VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
    if (got.ok())
      VT_CHECK(vec_int(line, "x_status", -1) == got.value.status && hex_equals(line, "x_body", got.value.body));
  }
  file.finish();
}

VT_TEST(film_camera_and_body_vectors) {
  {
    vt::VectorFile file("film_camera");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<int64_t> got = film_camera_number(vec_int(line, "zone_bcd"));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vec_int(line, "x_camera", -1) == got.value);
    }
    file.finish();
  }
  {
    vt::VectorFile file("film_body");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<size_t> got = film_body(vt::str_of(line, "serial", g_s1, sizeof(g_s1)), vec_int(line, "zone_bcd"),
                                           vec_int(line, "index"), vec_int(line, "count"), hex_view(line, "data", g_a, sizeof(g_a)),
                                           vt::str_of(line, "file_type", g_s2, sizeof(g_s2)),
                                           vt::str_of(line, "film_type", g_s3, sizeof(g_s3)), g_b, sizeof(g_b));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(hex_equals(line, "x_body", ByteView(g_b, got.value)));
    }
    file.finish();
  }
}

VT_TEST(film_post_vectors) {
  vt::VectorFile file("film_post");
  vt::JsonLine line;
  while (file.next(&line)) {
    const Result<HttpUrl> url = http_parse_url(vt::str_of(line, "url", g_s1, sizeof(g_s1)));
    VT_CHECK(url.ok());
    if (!url.ok())
      continue;
    check_url(line, url.value);
    const Result<size_t> body =
        film_body(vt::str_of(line, "panel_id", g_s2, sizeof(g_s2)), vec_int(line, "zone_bcd"), vec_int(line, "index"),
                  vec_int(line, "count"), hex_view(line, "data", g_a, sizeof(g_a)), vt::str_of(line, "file_type", g_s3, sizeof(g_s3)),
                  "live", g_b, sizeof(g_b));
    VT_CHECK(body.ok());
    const Result<size_t> request = film_request(url.value, ByteView(g_b, body.value), g_c, sizeof(g_c));
    VT_CHECK(request.ok() && hex_equals(line, "x_request", ByteView(g_c, request.value)));
    const FilmReply got = film_parse_reply(hex_view(line, "reply", g_a, sizeof(g_a)), g_work, sizeof(g_work));
    VT_CHECK(got.ok == vec_bool(line, "x_ok"));
    if (got.ok) {
      VT_CHECK(vt::text_equals(line, "x_reply", reinterpret_cast<const char *>(got.text.data), got.text.size));
      VT_CHECK(got.fatal == vec_bool(line, "x_fatal") && got.stored == vec_bool(line, "x_stored"));
    }
  }
  file.finish();
}

VT_TEST(film_assembler_vectors) {
  vt::VectorFile file("film_assembler");
  vt::JsonLine line;
  static char frames[70000], at[1024], meta[4096], data[140000];
  while (file.next(&line)) {
    vt::str_of(line, "frames", frames, sizeof(frames));
    F4Assembler assembler(g_b, sizeof(g_b));
    vt::ListWalk walk(frames, ',');
    const char *item = nullptr;
    size_t len = 0;
    int n = 0, files = 0;
    size_t at_used = 0, meta_used = 0, data_used = 0;
    at[0] = meta[0] = data[0] = '\0';
    while (walk.next(&item, &len)) {
      size_t size = 0;
      VT_CHECK(vt::decode_hex(item, len, g_a, sizeof(g_a), &size));
      FilmFile done{};
      if (assembler.feed(ByteView(g_a, size), &done) == FilmStep::kDone) {
        const char *sep = files > 0 ? "," : "";
        at_used += static_cast<size_t>(std::snprintf(at + at_used, sizeof(at) - at_used, "%s%d", sep, n));
        meta_used += static_cast<size_t>(std::snprintf(meta + meta_used, sizeof(meta) - meta_used, "%s%u:%u:%u:%d:%u:%s", sep,
                                                       done.zone_bcd, done.uid, done.image_id, done.last ? 1 : 0, done.total,
                                                       done.audio ? "audio" : "image"));
        data_used += static_cast<size_t>(std::snprintf(data + data_used, sizeof(data) - data_used, "%s", sep));
        for (size_t i = 0; i < done.data.size; i++)
          data_used += static_cast<size_t>(std::snprintf(data + data_used, sizeof(data) - data_used, "%02x", done.data[i]));
        files++;
      }
      n++;
    }
    VT_CHECK(vec_int(line, "x_files", -1) == files);
    VT_CHECK(vt::text_equals(line, "x_at", at, at_used) && vt::text_equals(line, "x_meta", meta, meta_used));
    VT_CHECK(vt::text_equals(line, "x_data", data, data_used));
  }
  file.finish();
}

#endif  // !VT_BAREMETAL

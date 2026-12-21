#pragma once
// Mirrors the reference tree's pl31 keepalive and film modules.
//
// The two HTTP requests the firmware makes, built byte for byte as the reference writes them
// to its socket (plan contract 2: the core builds the HTTP/1.1 bytes itself, so they can be
// compared with the reference's golden requests), and the parsing of their replies:
//
//   keep-alive  POST update.php, a JSON body, no User-Agent (the live client is curl -A '')
//   film        POST pir_film.php, one file of a camera capture per request
//
// The reply is everything the server sent before it closed. A reply the reference fails on
// (a short read, a bad status line, a bad length) is kMalformed here.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_codec.h"
#include "vc_result.h"

namespace vcore {

inline constexpr size_t kHttpMaxReply = 65536;

// What urlsplit gives the reference: host (lower case, without brackets), port (the default of
// the scheme when none is written), TLS, the request target and the Host header's value.
struct HttpUrl {
  char host[64] = "";
  uint16_t port = 0;
  bool tls = false;
  char target[128] = "";
  char host_header[80] = "";
};
// kBadArgument for a port that is not a number from 0 to 65535, kOverflow when a part is too
// long for the fields above.
Result<HttpUrl> http_parse_url(const char *url);

// The keep-alive's JSON body: the module's fields in the live module's order, the panel id in
// upper case, and a fresh token, the base64 of 32 random bytes.
Result<size_t> keepalive_body(const char *panel_id, ByteView random32, uint8_t *out, size_t cap);
Result<size_t> keepalive_request(const HttpUrl &url, ByteView body, uint8_t *out, size_t cap);

// The camera field: the zone's BCD byte printed in decimal (zone 16 is 0x16, printed 22).
// kBadArgument when a nibble is not a decimal digit.
Result<int64_t> film_camera_number(int64_t zone_bcd);
// One pir_film.php body. kBadArgument for a zone that is not BCD or a text that is not ASCII.
Result<size_t> film_body(const char *serial, int64_t zone_bcd, int64_t index, int64_t count, ByteView data,
                         const char *file_type, const char *film_type, uint8_t *out, size_t cap);
Result<size_t> film_request(const HttpUrl &url, ByteView body, uint8_t *out, size_t cap);

// A reply: the status code and the body (a view into the reply, or into `work` for a chunked
// body, which is joined there).
struct HttpReply {
  int64_t status = 0;
  ByteView body;
};
Result<HttpReply> http_parse_reply(ByteView raw, uint8_t *work, size_t cap);

// What the keep-alive makes of update.php's JSON: ok when it is a JSON object, the wait
// before the next poll (ka_time clamped to 5 to 60 s, else 10 s), and whether a "connect"
// command asks for the cloud session. The parser keeps no tree and does not recurse: nesting
// deeper than kJsonMaxDepth is refused.
inline constexpr size_t kJsonMaxDepth = 32;
inline constexpr int64_t kKeepAliveDefaultMs = 10000;
struct UpdateReply {
  bool ok = false;
  int64_t interval_ms = kKeepAliveDefaultMs;
  bool connect = false;
};
UpdateReply keepalive_parse_reply(ByteView json);
// The same for a whole poll: the HTTP reply, status 200, then the JSON.
UpdateReply keepalive_poll_result(ByteView raw_reply, uint8_t *work, size_t cap);

// What a film post's reply means: the body as text with white space trimmed, whether it ends
// the film (a reply starting 4, 5 or 6), and whether the file was stored ("0 OK").
struct FilmReply {
  bool ok = false;  // HTTP 200 with a readable body
  ByteView text;
  bool fatal = false;
  bool stored = false;
};
FilmReply film_parse_reply(ByteView raw_reply, uint8_t *work, size_t cap);

}  // namespace vcore

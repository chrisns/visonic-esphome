#include "va_picture.h"

#ifdef USE_VISONIC_HOME

#include <cstdlib>
#include <cstring>

#include "esphome/components/visonic_home/hm_canvas.h"
#include "esphome/components/visonic_home/hm_http.h"  // g_realloc

#ifdef USE_ESP32
#include <sdkconfig.h>
#if CONFIG_IDF_TARGET_ESP32
#include <esp32/rom/tjpgd.h>
#define VISONIC_ROM_JPEG
#elif CONFIG_IDF_TARGET_ESP32S3
#include <esp32s3/rom/tjpgd.h>
#define VISONIC_ROM_JPEG
#endif
#endif

namespace esphome::visonic {

#ifdef VISONIC_ROM_JPEG

struct JpegJob {
  const uint8_t *data;
  size_t left;
  vhome::Canvas canvas;
};

static UINT jpeg_in(JDEC *decoder, BYTE *to, UINT want) {
  auto *job = static_cast<JpegJob *>(decoder->device);
  const UINT part = want < job->left ? want : static_cast<UINT>(job->left);
  if (to != nullptr)
    std::memcpy(to, job->data, part);
  job->data += part;
  job->left -= part;
  return part;
}

static UINT jpeg_out(JDEC *decoder, void *rgb, JRECT *at) {
  static_cast<JpegJob *>(decoder->device)->canvas.block(at->left, at->top, at->right, at->bottom, static_cast<const uint8_t *>(rgb));
  return 1;
}

bool draw_jpeg(const uint8_t *jpeg, size_t length, const char *caption, uint8_t *i420) {
  constexpr UINT POOL = 3500;  // what the decoder's author gives as enough for every baseline JPEG
  JpegJob job{jpeg, length, vhome::Canvas(i420)};
  auto *decoder = static_cast<JDEC *>(std::calloc(1, sizeof(JDEC)));
  void *pool = vhome::g_realloc(nullptr, POOL);  // in PSRAM: the heap is short while a picture is served
  bool good = decoder != nullptr && pool != nullptr && jd_prepare(decoder, jpeg_in, pool, POOL, &job) == JDR_OK &&
              job.canvas.begin(decoder->width, decoder->height);
  // A picture that was cut short still shows the part that came.
  if (good) {
    const JRESULT result = jd_decomp(decoder, jpeg_out, static_cast<BYTE>(job.canvas.shift()));
    good = result == JDR_OK || result == JDR_INP;
  }
  std::free(pool);
  std::free(decoder);
  if (good && caption != nullptr)
    job.canvas.caption(caption);
  return good;
}

#else

bool draw_jpeg(const uint8_t *, size_t, const char *caption, uint8_t *i420) {
  vhome::Canvas canvas(i420);
  (void) canvas.begin(0, 0);
  if (caption != nullptr)
    canvas.caption(caption);
  return true;
}

#endif

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HOME

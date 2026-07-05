#include "trofeo/jpeg_encoder.hpp"

#include <turbojpeg.h>

#include <memory>
#include <stdexcept>

namespace trofeo {

std::vector<std::uint8_t> encode_jpeg(const RgbaImage& image, int quality) {
  // This function is deliberately the only place that knows about TurboJPEG.
  // Everything else in the app deals with a simple RGBA image or a byte vector.
  // The Trofeo 9.16 profile expects JPEG frame bytes, not raw RGB565 pixels.
  // TurboJPEG is used because it is small, fast, and available on Linux.
  tjhandle handle = tjInitCompress();
  if (handle == nullptr) {
    throw std::runtime_error("tjInitCompress failed");
  }
  std::unique_ptr<void, decltype(&tjDestroy)> guard(handle, tjDestroy);

  unsigned char* jpeg_buf = nullptr;
  unsigned long jpeg_size = 0;
  // pitch = image.width * 4 because every pixel is RGBA: red, green, blue,
  // alpha. The alpha channel is ignored by JPEG but simplifies the renderer
  // output because Cairo naturally works with 4-byte pixels.
  // Input is plain RGBA, one row after another. TJSAMP_420 keeps the frame
  // small enough for frequent USB sends; raise quality or use TJSAMP_444 if
  // small text looks too soft on the real panel.
  const int rc = tjCompress2(
      handle,
      image.pixels.data(),
      image.width,
      image.width * 4,
      image.height,
      TJPF_RGBA,
      &jpeg_buf,
      &jpeg_size,
      TJSAMP_420,
      quality,
      TJFLAG_FASTDCT);
  if (rc != 0) {
    // tjGetErrorStr2(handle) gives the codec-specific reason, which is much
    // more useful than just returning false to the caller.
    throw std::runtime_error(std::string("tjCompress2 failed: ") + tjGetErrorStr2(handle));
  }

  // TurboJPEG allocates jpeg_buf; copy it into a normal vector so callers do
  // not need to know anything about TurboJPEG memory ownership.
  std::vector<std::uint8_t> out(jpeg_buf, jpeg_buf + jpeg_size);
  // TurboJPEG requires tjFree for buffers it allocates. Do it immediately after
  // copying so ownership is simple and exception-safe for callers.
  tjFree(jpeg_buf);
  return out;
}

}  // namespace trofeo

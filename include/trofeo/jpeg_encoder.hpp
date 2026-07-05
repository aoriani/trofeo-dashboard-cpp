#pragma once

#include <cstdint>
#include <vector>

#include "trofeo/dashboard.hpp"

namespace trofeo {

// Compress a native-size RGBA frame into a JPEG byte vector suitable for the LY
// USB transport. The default quality is a compromise between text readability
// and transfer size; display/probe tools can override it while tuning.
std::vector<std::uint8_t> encode_jpeg(const RgbaImage& image, int quality = 88);

}  // namespace trofeo

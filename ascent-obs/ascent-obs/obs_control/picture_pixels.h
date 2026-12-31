#pragma once

#include <cstddef>
#include <cstdint>

namespace obs_control {

// Count RGB, ignoring alpha and row padding. Width is in pixels, not bytes.
// Stop as soon as the caller has enough evidence of a picture.
inline uint32_t ColoredPixels(const uint8_t* data, uint32_t width,
                              uint32_t height, uint32_t pitch, uint32_t limit) {
  uint32_t count = 0;
  for (uint32_t y = 0; y < height; ++y) {
    const auto* pixel = data + static_cast<size_t>(pitch) * y;
    for (uint32_t x = 0; x < width; ++x, pixel += 4) {
      if ((pixel[0] | pixel[1] | pixel[2]) && ++count == limit)
        return count;
    }
  }
  return count;
}

}  // namespace obs_control

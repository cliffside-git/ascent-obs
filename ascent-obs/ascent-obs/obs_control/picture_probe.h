#pragma once

#include <graphics/graphics.h>
#include "picture_pixels.h"

namespace obs_control {

// Graphics thread only. A failed read is inconclusive, never a black frame.
inline bool ReadPicture(gs_texture_t* texture, uint32_t limit, uint32_t& count) {
  const auto width = gs_texture_get_width(texture);
  const auto height = gs_texture_get_height(texture);
  auto surface = gs_stagesurface_create(width, height, gs_texture_get_color_format(texture));
  if (!surface) return false;
  gs_stage_texture(surface, texture);
  uint8_t* data;
  uint32_t pitch;
  const bool mapped = gs_stagesurface_map(surface, &data, &pitch);
  if (mapped) {
    count = ColoredPixels(data, width, height, pitch, limit);
    gs_stagesurface_unmap(surface);
  }
  gs_stagesurface_destroy(surface);
  return mapped;
}

// An exact crop can prove there is a picture, but never prove it is black.
// Always check the whole frame for sparse content or a failed sample.
inline bool ProbePicture(gs_texture_t* texture, uint32_t limit, uint32_t& count) {
  constexpr uint32_t side = 64;
  const auto width = gs_texture_get_width(texture);
  const auto height = gs_texture_get_height(texture);
  if (width > side && height > side) {
    auto sample = gs_texture_create(side, side, gs_texture_get_color_format(texture),
                                    1, nullptr, 0);
    if (sample) {
      gs_copy_texture_region(sample, 0, 0, texture, (width - side) / 2,
                             (height - side) / 2, side, side);
      const bool enough = ReadPicture(sample, limit, count) && count >= limit;
      gs_texture_destroy(sample);
      if (enough) return true;
    }
  }
  return ReadPicture(texture, limit, count);
}

}  // namespace obs_control

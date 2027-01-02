#pragma once

#include <obs.h>

namespace obs_control {

// Point an idle encoder at the current video output, with scaling off.
// obs_reset_video frees the previous output and the encoder keeps its pointer
// to it, so set the new output first: obs_encoder_set_scaled_size reads the
// size of whichever output the encoder holds.
inline void AttachEncoderVideo(obs_encoder_t* encoder, video_t* video) {
  obs_encoder_set_video(encoder, video);
  obs_encoder_set_scaled_size(encoder, 0, 0);
}

}  // namespace obs_control

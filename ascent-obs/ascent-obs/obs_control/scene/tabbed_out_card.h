#ifndef ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_
#define ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_

// The card shown instead of the game while it is hidden (the player tabbed
// out, or the capture can't be trusted): a plain black fill, never any text
// (nocard: the "Tabbed out" text looked bad in the video). Plain black is
// what 1.3.3 and older recorded: the BRB's be-right-back.png never shipped,
// so every BRB logged "[image_source: 'BRB'] failed to load texture" and
// showed black.

#include <obs.h>
#include <cstdint>

namespace tabbed_out_card {

// the card's fill, 0xAABBGGRR: opaque black
const uint32_t kBackground = 0xFF000000;

// Draws the card over |cx| x |cy| at the current matrix. Graphics thread.
void Draw(uint32_t cx, uint32_t cy);

// The id of a private input source that draws the card at canvas size
// (registered on the first call).
const char* SourceId();

}  // namespace tabbed_out_card

#endif  // ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_

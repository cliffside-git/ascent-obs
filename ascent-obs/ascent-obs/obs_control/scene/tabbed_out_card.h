#ifndef ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_
#define ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_

// The "Tabbed out" card: a dark fill with "Tabbed out" centered, shown
// instead of the game while the player is away from it (rec135). When the
// game is hidden for another reason the same fill is drawn without text
// (cardlabel), so the video never claims a tab-out that didn't happen. The
// scene BRB always has the text: it is only up while the desktop says the
// player is not in the game. The text is
// drawn with GDI into a texture at run time, so no image file has to ship
// with the recorder (be-right-back.png never did: every BRB logged
// "[image_source: 'BRB'] failed to load texture" and showed plain black).

#include <obs.h>
#include <cstdint>

namespace tabbed_out_card {

// the card's background, 0xAABBGGRR (the old BRB fill)
const uint32_t kBackground = 0xFF0D0D0D;
// the text colour, 0xAABBGGRR
const uint32_t kText = 0xFFE6E6E6;

// One card's text texture, rebuilt when the canvas height changes. Graphics
// thread only.
class Card {
public:
  Card() = default;
  Card(const Card&) = delete;
  Card& operator=(const Card&) = delete;

  // the card over |cx| x |cy| at the current matrix; |with_text| false
  // draws the same dark fill without "Tabbed out" (cardlabel: the guard
  // hides the game for a reason other than the player leaving it)
  void Draw(uint32_t cx, uint32_t cy, bool with_text = true);
  // frees the texture; inside obs_enter_graphics, before destruction
  void Release();

private:
  gs_texture_t* text_ = nullptr;
  uint32_t for_cy_ = 0;
  uint32_t text_cx_ = 0;
  uint32_t text_cy_ = 0;
  bool failed_ = false;  // GDI failed for |for_cy_|: fill only, no retry
};

// The text's pixel size for a canvas |cy| px high.
inline int32_t FontPx(uint32_t cy) {
  const int32_t px = (int32_t)(cy / 14);
  return px < 12 ? 12 : px;
}

// The id of a private input source that draws the card at canvas size
// (registered on the first call).
const char* SourceId();

}  // namespace tabbed_out_card

#endif  // ASCENTOBS_OBS_CONTROL_SCENE_TABBED_OUT_CARD_H_

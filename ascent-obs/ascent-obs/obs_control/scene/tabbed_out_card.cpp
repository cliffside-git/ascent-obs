#include "obs_control/scene/tabbed_out_card.h"
#include <util/recorder-brand.h>

#include <mutex>

#include <graphics/vec4.h>

namespace tabbed_out_card {

namespace {

const char kSourceId[] = "ascent_tabbed_out_card";

struct CardSource {};

uint32_t CanvasWidth(void*) {
  obs_video_info ovi;
  return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t CanvasHeight(void*) {
  obs_video_info ovi;
  return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

}  // namespace

void Draw(uint32_t cx, uint32_t cy) {
  gs_effect_t* solid = obs_get_base_effect(OBS_EFFECT_SOLID);
  gs_eparam_t* color = gs_effect_get_param_by_name(solid, "color");
  struct vec4 c;
  vec4_from_rgba_srgb(&c, kBackground);
  const bool previous = gs_framebuffer_srgb_enabled();
  gs_enable_framebuffer_srgb(true);
  gs_effect_set_vec4(color, &c);
  while (gs_effect_loop(solid, "Solid")) {
    gs_draw_sprite(nullptr, 0, cx, cy);
  }
  gs_enable_framebuffer_srgb(previous);
}

const char* SourceId() {
  static std::once_flag once;
  std::call_once(once, [] {
    obs_source_info info = {};
    info.id = kSourceId;
    info.type = OBS_SOURCE_TYPE_INPUT;
    // CUSTOM_DRAW: the card runs its own effect; without it OBS would start
    // the default effect around video_render and the card's effect loop
    // would be refused (Codex)
    info.output_flags =
        OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
    info.get_name = [](void*) -> const char* { return RECORDER_NAME " tabbed out"; };
    // the card has no state, but libobs renders a source only when create
    // returned non-null
    info.create = [](obs_data_t*, obs_source_t*) -> void* {
      return new CardSource();
    };
    info.destroy = [](void* data) { delete static_cast<CardSource*>(data); };
    info.get_width = CanvasWidth;
    info.get_height = CanvasHeight;
    info.video_render = [](void*, gs_effect_t*) {
      Draw(CanvasWidth(nullptr), CanvasHeight(nullptr));
    };
    obs_register_source(&info);
  });
  return kSourceId;
}

}  // namespace tabbed_out_card

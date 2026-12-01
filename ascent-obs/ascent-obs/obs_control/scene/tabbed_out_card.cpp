#include "obs_control/scene/tabbed_out_card.h"

#include <windows.h>

#include <cstring>
#include <mutex>
#include <vector>

#include <graphics/vec4.h>

namespace tabbed_out_card {

namespace {

const wchar_t kLabel[] = L"Tabbed out";
const char kSourceId[] = "ascent_tabbed_out_card";

// |kLabel| antialiased (grayscale, no ClearType fringes) at |font_px|, baked
// onto the background as opaque BGRA rows. False when GDI fails.
bool RenderLabel(int32_t font_px, std::vector<uint8_t>* bgra, uint32_t* cx,
                 uint32_t* cy) {
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) {
    return false;
  }
  HFONT font = CreateFontW(-font_px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
                           FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
  const int len = (int)(sizeof(kLabel) / sizeof(kLabel[0])) - 1;
  SIZE size = {0, 0};
  bool ok = font && GetTextExtentPoint32W(dc, kLabel, len, &size) &&
            size.cx > 0 && size.cy > 0;
  const int32_t pad = font_px / 4 + 2;
  const int32_t w = size.cx + 2 * pad;
  const int32_t h = size.cy + 2 * pad;
  HBITMAP bitmap = nullptr;
  void* bits = nullptr;
  if (ok) {
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down rows
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ok = bitmap && bits;
  }
  if (ok) {
    HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
    memset(bits, 0, (size_t)w * (size_t)h * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    ok = TextOutW(dc, pad, pad, kLabel, len) != FALSE;
    GdiFlush();
    if (ok) {
      // white on black: any channel is the text's coverage
      const uint8_t* src = static_cast<const uint8_t*>(bits);
      bgra->resize((size_t)w * (size_t)h * 4);
      auto mix = [](uint32_t bg, uint32_t fg, uint32_t shift, uint32_t a) {
        const uint32_t b = (bg >> shift) & 0xFF;
        const uint32_t f = (fg >> shift) & 0xFF;
        return (uint8_t)((b * (255 - a) + f * a + 127) / 255);
      };
      for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        const uint32_t a = src[i * 4 + 1];  // green
        // abgr colours -> BGRA bytes
        (*bgra)[i * 4 + 0] = mix(kBackground, kText, 16, a);
        (*bgra)[i * 4 + 1] = mix(kBackground, kText, 8, a);
        (*bgra)[i * 4 + 2] = mix(kBackground, kText, 0, a);
        (*bgra)[i * 4 + 3] = 255;
      }
      *cx = (uint32_t)w;
      *cy = (uint32_t)h;
    }
    SelectObject(dc, old_bitmap);
  }
  if (bitmap) {
    DeleteObject(bitmap);
  }
  if (old_font) {
    SelectObject(dc, old_font);
  }
  if (font) {
    DeleteObject(font);
  }
  DeleteDC(dc);
  return ok;
}

void DrawFill(uint32_t cx, uint32_t cy) {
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

}  // namespace

void Card::Draw(uint32_t cx, uint32_t cy, bool with_text) {
  DrawFill(cx, cy);
  if (!with_text) {
    return;  // the text texture stays cached for the next labelled frame
  }
  if (for_cy_ != cy) {
    Release();
    for_cy_ = cy;
    std::vector<uint8_t> pixels;
    uint32_t w = 0;
    uint32_t h = 0;
    failed_ = !RenderLabel(FontPx(cy), &pixels, &w, &h) || w > cx || h > cy;
    if (!failed_) {
      const uint8_t* data = pixels.data();
      text_ = gs_texture_create(w, h, GS_BGRA, 1, &data, 0);
      failed_ = text_ == nullptr;
      text_cx_ = w;
      text_cy_ = h;
    }
    if (failed_) {
      blog(LOG_WARNING, "tabbed-out card: text could not be drawn (%ux%u); "
                        "dark fill only", cx, cy);
    }
  }
  if (!text_) {
    return;
  }
  gs_effect_t* def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
  gs_eparam_t* image = gs_effect_get_param_by_name(def, "image");
  const bool previous = gs_framebuffer_srgb_enabled();
  gs_enable_framebuffer_srgb(true);
  gs_effect_set_texture_srgb(image, text_);
  gs_matrix_push();
  gs_matrix_translate3f((float)((cx - text_cx_) / 2),
                        (float)((cy - text_cy_) / 2), 0.0f);
  while (gs_effect_loop(def, "Draw")) {
    gs_draw_sprite(text_, 0, 0, 0);
  }
  gs_matrix_pop();
  gs_enable_framebuffer_srgb(previous);
}

void Card::Release() {
  if (text_) {
    gs_texture_destroy(text_);
    text_ = nullptr;
  }
  for_cy_ = 0;
  failed_ = false;
}

namespace {

struct CardSource {
  Card card;
};

uint32_t CanvasWidth(void*) {
  obs_video_info ovi;
  return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t CanvasHeight(void*) {
  obs_video_info ovi;
  return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

}  // namespace

const char* SourceId() {
  static std::once_flag once;
  std::call_once(once, [] {
    obs_source_info info = {};
    info.id = kSourceId;
    info.type = OBS_SOURCE_TYPE_INPUT;
    // CUSTOM_DRAW: the card runs its own effects; without it OBS would
    // start the default effect around video_render and both of the card's
    // effect loops would be refused (Codex)
    info.output_flags =
        OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
    info.get_name = [](void*) -> const char* { return "Ascent tabbed out"; };
    info.create = [](obs_data_t*, obs_source_t*) -> void* {
      return new CardSource();
    };
    info.destroy = [](void* data) {
      CardSource* s = static_cast<CardSource*>(data);
      obs_enter_graphics();
      s->card.Release();
      obs_leave_graphics();
      delete s;
    };
    info.get_width = CanvasWidth;
    info.get_height = CanvasHeight;
    info.video_render = [](void* data, gs_effect_t*) {
      static_cast<CardSource*>(data)->card.Draw(CanvasWidth(nullptr),
                                                CanvasHeight(nullptr));
    };
    obs_register_source(&info);
  });
  return kSourceId;
}

}  // namespace tabbed_out_card

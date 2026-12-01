
#include "obs_control/scene/brb_source.h"
#include <string>
#include <util/platform.h>

#include "obs_control/scene/tabbed_out_card.h"

#define BACKGROUND_COLOR 0xCC0D0D0D //abgr

namespace {
  const char kSettingsFilePath[] = "path";
  const char kSettingsBackgroundColor[] = "color";
}

BRBSource::~BRBSource() {
  background_scene_item_ = nullptr;
}

bool BRBSource::Create(OBSData& data, obs_scene_t* scene, 
  bool visible /*= true*/) {
  // (TODO) parse montir data;
  if (scene == nullptr) {
    blog(LOG_ERROR, "Failed create BRB source : scene undefined ");
    return false;
  }
  scene_ = scene;

  // a custom image only when the desktop names one that exists (none does
  // today); else the plain black card, no text (nocard; the default
  // be-right-back.png was never shipped, so BRB was always plain black)
  std::string image_file;
  if (data != nullptr) {
    const char* file_path =
      obs_data_get_string(data, kSettingsFilePath);
    if (file_path && *file_path && os_file_exists(file_path)) {
      image_file = file_path;
    } else if (file_path && *file_path) {
      blog(LOG_WARNING, "BRB image file doesn't exists: %s", file_path);
    }
  }

  //////////////////////////////////////////////////////////////////////////
  // background color
  // todo get it from data
  CreateBeckgroundColor(BACKGROUND_COLOR);

  background_scene_item_ = obs_scene_add(scene,
     background_source_->get_source());

  //SetTransform(source_item_, OBS_BOUNDS_SCALE_INNER);

  if (image_file.empty()) {
    UseCard();
  } else {
    UpdateImage(image_file.c_str());
  }

  SetVisible(visible);
  return true;
}

// the scene item showing |source| replaces the current one, same visibility
void BRBSource::ReplaceSource(obs_source_t* source) {
  if (source == nullptr) {
    blog(LOG_ERROR, "BRB: source could not be created");
    return;
  }
  // the first item enters the scene shown, as obs_scene_add leaves it (Create
  // then sets it); a replacement keeps what the old one showed. One scene
  // lock for the remove, add and visibility, so no frame renders a hidden
  // BRB's new item, shown by obs_scene_add, over the game (Codex)
  Swap swap = {this, source, source_item_ ? IsVisible() : true};
  obs_scene_atomic_update(scene_, &BRBSource::SwapItem, &swap);
  // the old source is released after its item left the scene
  source_.reset(new SourceContext(source));
}

void BRBSource::SwapItem(void* data, obs_scene_t* scene) {
  Swap* s = static_cast<Swap*>(data);
  if (s->self->source_item_) {
    obs_sceneitem_remove(s->self->source_item_);
    s->self->source_item_ = nullptr;
  }
  s->self->source_item_ = obs_scene_add(scene, s->source);
  if (s->self->source_item_) {
    obs_sceneitem_set_visible(s->self->source_item_, s->visible);
    obs_sceneitem_set_order(s->self->source_item_,
      s->visible ? OBS_ORDER_MOVE_TOP : OBS_ORDER_MOVE_BOTTOM);
  }
}

void BRBSource::UseCard() {
  ReplaceSource(obs_source_create_private(tabbed_out_card::SourceId(), "BRB",
                                          nullptr));
  card_ = true;
  blog(LOG_INFO, "BRB: plain black card");
  UpdateImagePosition();
}

bool BRBSource::UpdateImage(const char* image_file_path) {
  if (scene_ == nullptr)
    return false;

  obs_data_t *settings_brb_image = obs_data_create();
  obs_data_set_string(settings_brb_image, "file", image_file_path);
  if (card_ || source() == nullptr) {
    ReplaceSource(obs_source_create_private("image_source", "BRB",
                                            settings_brb_image));
    card_ = false;
  } else {
    obs_source_update(source(), settings_brb_image);
  }
  obs_data_release(settings_brb_image);

  blog(LOG_INFO, "update BRB image: %s", image_file_path);

  UpdateImagePosition();

  //SetTransform(source_item_, OBS_BOUNDS_SCALE_INNER);

  return true;
}

void BRBSource::Update(OBSData& data) {
  const char* file_path =
    obs_data_get_string(data, kSettingsFilePath);

  if (file_path && *file_path) {
    if (!os_file_exists(file_path)) {
      blog(LOG_WARNING, "Update BRB Image error - file not found : %s", file_path);
    } else {
      UpdateImage(file_path);
    }
  }
  
  if (obs_data_has_user_value(data, kSettingsBackgroundColor)) {
    int color = (int)obs_data_get_int(data, kSettingsBackgroundColor);
    CreateBeckgroundColor(color);
  }

  UpdateImagePosition();
}

void BRBSource::UpdateImagePosition() {
  if (!source_item_ || source() == nullptr) {
    return;
  }
  obs_video_info ovi;
  if (!obs_get_video_info(&ovi)) {
    blog(LOG_ERROR, "Failed Update BRB position: create retrieve obs ovi setting");
    return;
  }

  // scene coordinates are the base canvas
  int cx = ovi.base_width;
  int cy = ovi.base_height;

  auto image_width =
    obs_source_get_width(source());
  auto image_height =
    obs_source_get_base_height(source());

  vec2 pos = {
    cx * 0.5f - image_width  * 0.5f,
    cy * 0.5f - image_height * 0.5f
  };

  obs_sceneitem_set_pos(source_item_, &pos);
  blog(LOG_INFO, "update BRB image position: [x:%d y:%d]", (int)pos.x, (int)pos.y);
}

void BRBSource::RemoveFromScene() {
  SetVisible(false);
  if (background_scene_item_) {
    obs_sceneitem_remove(background_scene_item_);
    background_scene_item_ = nullptr;
  }

  if (source_item_) {
    obs_sceneitem_remove(source_item_);
    source_item_ = nullptr;
  }
}

void BRBSource::SetVisible(bool visible) {
  __super::SetVisible(visible);

}

void BRBSource::OnVisiblityChanged(bool visible) {
  __super::OnVisiblityChanged(visible);

  if (background_scene_item_) {
    if (visible) {
      CreateBeckgroundColor(BACKGROUND_COLOR);
    }

    obs_sceneitem_set_order(background_scene_item_, 
      visible ? OBS_ORDER_MOVE_TOP : OBS_ORDER_MOVE_BOTTOM);
    obs_sceneitem_set_visible(background_scene_item_, visible);
  }

  if (visible) {
    UpdateImagePosition();
  } 

  obs_sceneitem_set_order(source_item_, 
    visible ? OBS_ORDER_MOVE_TOP : OBS_ORDER_MOVE_BOTTOM);
}

void BRBSource::CreateBeckgroundColor(int color) {

  obs_video_info ovi;
  if (!obs_get_video_info(&ovi)) {
    blog(LOG_ERROR, "Failed Update BRB background color: create retrieve obs ovi setting");
    return;
  }

  int cx = ovi.base_width;
  int cy = ovi.base_height;

  obs_data_t *color_settings = obs_data_create();
  obs_data_set_int(color_settings, "color", color); //abgr
  obs_data_set_int(color_settings, "width", cx);
  obs_data_set_int(color_settings, "height", cy);

  if (!background_source_.get()) {
    background_source_.reset(new SourceContext(
      obs_source_create("color_source", "BRB_BACKGROUND", color_settings, nullptr)));
  } else {
    obs_source_update(background_source_->get_source(), color_settings);
  }

  blog(LOG_INFO, "Set BRB image color 0x%x", color);
  obs_data_release(color_settings);
}

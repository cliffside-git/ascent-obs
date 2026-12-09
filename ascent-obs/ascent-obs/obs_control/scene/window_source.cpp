#include "obs_control/scene/window_source.h"
#include "obs_control/settings.h"
#include <map>
#include <windows.h>

//-----------------------------------------------------------------------------
namespace {
  const char kSettingEnabled[] = "enable";
  const char kSettingForce[] = "force";
  const char kSettingWindowHandle[] = "window_handle";
  const char kSettingCursor[] = "cursor";
}

//-----------------------------------------------------------------------------
bool WindowSource::IsEnabled(OBSData& window_settings) {
  if (window_settings == nullptr) {
    return false;
  }

  bool enabled = obs_data_get_bool(window_settings, kSettingEnabled);

  return enabled;
}

//-----------------------------------------------------------------------------
bool WindowSource::Create(OBSData& data, obs_scene_t* scene,
  bool visible /*= true*/) {

  if (data == nullptr) {
    return false;
  }

  if (scene == nullptr) {
    blog(LOG_ERROR, "Failed to create window source : scene undefined ");
    return false;
  }

  if (!IsEnabled(data)) {
    blog(LOG_INFO, "window source disabled");
    return false;
  }

  cursor_ = obs_data_get_bool(data, kSettingCursor);
  window_handle_ = settings::ParseHandle(data, kSettingWindowHandle);
  {
    OBSDataAutoRelease view = obs_data_get_obj(data, settings::kSettingsWindowView);
    view_ = settings::ParseWindowView(view);
  }

  blog(LOG_INFO, "capture window handle %lld.", (long long)window_handle_);

  if (!CreateWindowSource(scene)) {
    return false;
  }

  SetVisible(visible);

  return true;
}

//-----------------------------------------------------------------------------
bool WindowSource::CreateWindowSource(obs_scene_t* scene) {
  //MessageBox(NULL, L"WindowSource", L"WindowSource", 0);

  obs_data_t *window_settings = obs_data_create();

  obs_data_set_int(window_settings, "window_handle", window_handle_);
  obs_data_set_bool(window_settings, "cursor", cursor_);

  source_.reset(new SourceContext(obs_source_create("window_capture",
                                 "window capture", window_settings, nullptr)));

  source_item_ = obs_scene_add(scene, source_->get_source());
  obs_data_release(window_settings);

  ApplyTransform();

  blog(LOG_INFO,
       "window source [handle:%lld cursor:%d crop:%d,%d,%d,%d] added",
       (long long)window_handle_,
       cursor_, view_.crop_left, view_.crop_top, view_.crop_right,
       view_.crop_bottom);

  return true;
}

//-----------------------------------------------------------------------------
void WindowSource::OnVisiblityChanged(bool visible) {
  if (!source_.get() || !source_->get_source()) {
    __super::OnVisiblityChanged(visible);
    return;
  }

  auto deskop_cursor_visible = cursor_ && visible;

  obs_data_t* window_settings = obs_data_create();

  obs_data_set_int(window_settings, "window_handle", window_handle_);
  obs_data_set_bool(window_settings, "capture_cursor", deskop_cursor_visible);
  obs_source_update(source_->get_source(), window_settings);

  blog(LOG_INFO, "update desktop cursor visibility: %d", deskop_cursor_visible);

  __super::OnVisiblityChanged(visible);
}

//-----------------------------------------------------------------------------
void WindowSource::ApplyTransform() {
  if (!source_item_) {
    return;
  }
  obs_sceneitem_crop crop = {view_.crop_left, view_.crop_top,
                             view_.crop_right, view_.crop_bottom};
  obs_sceneitem_set_crop(source_item_, &crop);
  // a cropped page keeps its shape (fit inside the canvas); the whole window
  // fills the canvas as before
  SetTransform(source_item_,
               view_.has_crop ? OBS_BOUNDS_SCALE_INNER : OBS_BOUNDS_STRETCH);
}

//-----------------------------------------------------------------------------
void WindowSource::SetCrop(const settings::WindowView& view) {
  view_.has_crop = view.has_crop;
  view_.crop_left = view.crop_left;
  view_.crop_top = view.crop_top;
  view_.crop_right = view.crop_right;
  view_.crop_bottom = view.crop_bottom;
  ApplyTransform();
  blog(LOG_INFO, "window source crop: %d,%d,%d,%d", view_.crop_left,
       view_.crop_top, view_.crop_right, view_.crop_bottom);
}

//-----------------------------------------------------------------------------
void WindowSource::OnSetVisibilty() {
  ApplyTransform();
  obs_sceneitem_set_order(source_item_, OBS_ORDER_MOVE_TOP);
}

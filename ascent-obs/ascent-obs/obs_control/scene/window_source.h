#ifndef ASCENTOBS_OBS_CONTROL_WINDOW_SOURCE_H_
#define ASCENTOBS_OBS_CONTROL_WINDOW_SOURCE_H_

//-----------------------------------------------------------------------------

#include "obs_control/scene/source.h"
#include "obs_control/settings.h"

//-----------------------------------------------------------------------------

class WindowSource : public Source {
public:
  static bool IsEnabled(OBSData& window_settings);

public:
  WindowSource(Delegate* delegate) :
    Source(delegate),
    window_handle_(0) {
  }

  virtual ~WindowSource() {};

  // sign-extended (settings::NormalizeHandle)
  int64_t window_handle() const { return window_handle_; }

  virtual bool Create(OBSData& data, obs_scene_t* scene, bool visible = true);

  // crop from the START payload's "view" or SET_WINDOW_VIEW
  void SetCrop(const settings::WindowView& view);
  const settings::WindowView& view() const { return view_; }

  virtual const char* name() override {
    return "window";
  };

protected:

  virtual void OnVisiblityChanged(bool visible);
  virtual void OnSetVisibilty();

private:

  bool CreateWindowSource(obs_scene_t* scene);
  void ApplyTransform();

private:
  bool cursor_ = false;
  int64_t window_handle_ = 0;
  settings::WindowView view_;

};

#endif // ASCENTOBS_OBS_CONTROL_WINDOW_SOURCE_H_
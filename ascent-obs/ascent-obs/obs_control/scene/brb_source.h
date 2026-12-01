
#ifndef ASCENTOBS_OBS_CONTROL_BRB_SOURCE_H_
#define ASCENTOBS_OBS_CONTROL_BRB_SOURCE_H_

#include "obs_control/scene/source.h"

class BRBSource : public Source {
public:
  BRBSource(Delegate* delegate):Source(delegate) {}
  virtual ~BRBSource();

public:
  virtual bool Create(OBSData& data, obs_scene_t* scene,
    bool visible = true);

  virtual const char* name() override {
    return "brb";
  };

  virtual void SetVisible(bool visible);

  // hides the BRB and removes its items from the scene
  void RemoveFromScene();
  virtual bool UpdateImage(const char* image_file_path);

  void Update(OBSData& data);

public:
  virtual void OnVisiblityChanged(bool visible);

private:
  void CreateBeckgroundColor(int color);

  void UpdateImagePosition();

  // the "Tabbed out" card (tabbed_out_card.h) instead of an image
  void UseCard();
  void ReplaceSource(obs_source_t* source);
  struct Swap {
    BRBSource* self;
    obs_source_t* source;
    bool visible;
  };
  // obs_scene_atomic_update callback for ReplaceSource
  static void SwapItem(void* data, obs_scene_t* scene);

private:
  std::unique_ptr<SourceContext> background_source_;
  obs_scene_item*  background_scene_item_ = nullptr;
  obs_scene_t* scene_ = nullptr;
  bool card_ = false;  // source_ is the card, not an image

};

#endif // ASCENTOBS_OBS_CONTROL_BRB_SOURCE_H_
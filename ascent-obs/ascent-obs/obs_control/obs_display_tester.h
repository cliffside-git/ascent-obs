#include <obs.h>
#include <obs.hpp>

#include <windows.h>
#include <atomic>
#include <base/macros.h>
#include "obs_control/scene/source.h"
#include "obs_control/game_picture_watch.h"

namespace obs_control {

class OBSDisplayTester {
public: 
  enum TestSouceType : uint32_t {
    TestSouceTypeNone = 0,
    TestSouceTypeGame = 1,
    TestSouceTypeMonitor = 2,
    TestSouceTypeWindow = 4
  };

  class Delegate {
    public:
      virtual void OnBlackTextureDetected(TestSouceType type) = 0;
      virtual void OnGamePictureLost(uint64_t black_ms, bool warn_only) = 0;
      virtual void OnColoredTextedDetected(TestSouceType type) = 0;
      virtual Source* GetSource(TestSouceType source_type) = 0;
      // the monitor source is visible and not in compatibility mode; read
      // under the lock that guards replacing it (the tester runs on the
      // graphics thread, replacements on the command thread)
      virtual bool IsMonitorTestable() = 0;
  };

public:
  OBSDisplayTester(Delegate* delegate);
  virtual ~OBSDisplayTester();

  void Register(TestSouceType test_type);
  void Unregister();
  void WatchWindow(HWND target) {
    target_window_ = target;
    if (target)
      Register(TestSouceTypeWindow);
  }
  void ResetTest(TestSouceType test_type);
 

private:
  static void CheckPicture(void* data);
  void OnRender();

  void Reset();
  
private:
  Delegate* delegate_;
  GamePictureWatch picture_;
  std::atomic<HWND> target_window_{nullptr};

  bool is_register_;
  std::atomic<uint32_t> test_completed_;

  bool test_black_texture_;

  uint64_t next_black_test_time_stamp;
  uint64_t black_texture_detection_counter;

  CRITICAL_SECTION display_critical_section_;
  DISALLOW_COPY_AND_ASSIGN(OBSDisplayTester);

}; // class OBSDisplayTester
}; // namespace obs_control

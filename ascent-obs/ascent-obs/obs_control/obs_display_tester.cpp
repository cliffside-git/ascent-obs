#include "obs_control/obs_display_tester.h"
#include "obs_control/picture_probe.h"
#include <algorithm>
#include <iterator>
#include "obs_control/scene/monitor_source.h"
#include "obs_control/scene/game_capture_source.h"


namespace obs_control {

  const int kMonitorTestBlackTextureIntevalMS = 250;
  const int kGameTestBlackTextureIntevalMS = 3000;

  const int kMonitorTestBlackTextureTimeout = 1000;
  const int kGameTestBlackTextureTimeout = 30000;

  const int kMonitorTestBlackTextureCount =
    kMonitorTestBlackTextureTimeout / kMonitorTestBlackTextureIntevalMS;

  const int kGameTestBlackTextureCount =
    kGameTestBlackTextureTimeout / kGameTestBlackTextureIntevalMS;

  bool IsSupportedFormat(gs_color_format format) {
    const gs_color_format kTestBlackTextureFormats[] = {
        GS_RGBA, GS_BGRA, GS_RGBA_UNORM, GS_BGRX_UNORM, GS_BGRA_UNORM};

     return std::find(std::begin(kTestBlackTextureFormats),
                     std::end(kTestBlackTextureFormats),
                     format) != std::end(kTestBlackTextureFormats);
  }

} // namespace obs_control

using namespace obs_control;

void OBSDisplayTester::CheckPicture(void* data) {
  static_cast<OBSDisplayTester*>(data)->OnRender();
}

OBSDisplayTester::OBSDisplayTester(Delegate* delegate)
 :delegate_(delegate),
  is_register_(false),
  test_completed_(TestSouceTypeNone),
  test_black_texture_(false), 
  next_black_test_time_stamp(0),
  black_texture_detection_counter(0) {
  InitializeCriticalSection(&display_critical_section_);
}

OBSDisplayTester::~OBSDisplayTester() {
  Unregister();
  DeleteCriticalSection(&display_critical_section_);
}

void OBSDisplayTester::Unregister() {
  EnterCriticalSection(&display_critical_section_);
  if (!is_register_) {
    LeaveCriticalSection(&display_critical_section_);
    return;
  }

  obs_remove_main_rendered_callback(CheckPicture, this);
  is_register_ = false;
  LeaveCriticalSection(&display_critical_section_);
}

void OBSDisplayTester::ResetTest(TestSouceType test_type) {
  test_completed_ &= ~(test_type);
}

void OBSDisplayTester::Reset() {
  picture_ = GamePictureWatch{};
  test_black_texture_ = false;
  black_texture_detection_counter = 0;
  next_black_test_time_stamp = 0;
}

void OBSDisplayTester::Register(TestSouceType test_type) {
  if ((test_type & test_completed_) == test_type) {
    blog(LOG_DEBUG, "skip test [%d]: already tested", test_type);
    return;
  }

  EnterCriticalSection(&display_critical_section_);
  blog(LOG_INFO, "Starting texture test [type:%d]", test_type);

  if (!is_register_) {
    Reset();
    test_black_texture_ = true;
    is_register_ = true;
    // Inspect the completed scene without running a hidden display at game FPS.
    obs_add_main_rendered_callback(CheckPicture, this);
  }
  LeaveCriticalSection(&display_critical_section_);
}

void OBSDisplayTester::OnRender() {
  if (!test_black_texture_)
    return;

  auto game_source = static_cast<GameCaptureSource*>
    (delegate_->GetSource(OBSDisplayTester::TestSouceTypeGame));

  const bool verify = game_source && game_source->verify_picture();
  bool has_game_source = game_source != nullptr &&
      (verify || !game_source->compatibility_mode()) &&
       game_source->IsVisible();

  if (has_game_source && 
     (!game_source->did_start_capture() ||
     !game_source->foreground())) {
    picture_.Interrupt();
    return;
  }

  bool has_monitor = delegate_->IsMonitorTestable();

  // Never interpret the privacy card, a minimized game or another
  // foreground process as a black recording. The game source may remain
  // visible while tabbed out (keep_game_recording).
  const bool probe_game = verify && has_game_source && !has_monitor;
  const auto target = target_window_.load();
  const bool probe_window = target && !game_source && !has_monitor;
  const auto now = GetTickCount64();
  if (probe_game || probe_window) {
    if (!picture_.Due(now))
      return;
    DWORD foreground_pid = 0;
    const auto window = GetForegroundWindow();
    if (window)
      GetWindowThreadProcessId(window, &foreground_pid);
    if (!window || !IsWindowVisible(window) || IsIconic(window) ||
        (probe_window && target != window) ||
        (probe_game && foreground_pid != static_cast<DWORD>(game_source->game_process_id()))) {
      picture_.Interrupt();
      return;
    }
  } else {
    picture_.Interrupt();
    if (!has_game_source && !has_monitor)
      return;
  }

  auto texture = obs_get_main_texture();
  if (texture == NULL) {
    picture_.Interrupt();
    return;
  }

  uint32_t colored_pixel = 0;
  auto format = gs_texture_get_color_format(texture);

  if (!IsSupportedFormat(format)) {
    blog(LOG_WARNING, "stop display color test, format is not supported [%d]",
         format);
    test_black_texture_ = false;
    return;
  }

  auto tx_width = gs_texture_get_width(texture);
  auto tx_height = gs_texture_get_height(texture);

  if (probe_game || probe_window) {
    if (!ProbePicture(texture, 1, colored_pixel)) {
      picture_.Interrupt();
      return;
    }
    const bool black = colored_pixel == 0;
    const bool shared_memory = probe_game &&
        (game_source->shared_memory() || game_source->compatibility_mode());
    const auto action = picture_.Observe(now, black, shared_memory, probe_window);
    if (action == GamePictureWatch::Action::TryCompatibility) {
      blog(LOG_WARNING, "Game picture black, trying compatibility capture once");
      delegate_->OnBlackTextureDetected(TestSouceTypeGame);
    } else if (action == GamePictureWatch::Action::Lost ||
               action == GamePictureWatch::Action::Warn) {
      delegate_->OnGamePictureLost(picture_.black_ms(), action == GamePictureWatch::Action::Warn);
    }
    return;
  }

  if (next_black_test_time_stamp == 0) {
    next_black_test_time_stamp = GetTickCount64() +
      (has_game_source ? 2000 : 1000);
  }

  // Never transfer full frames to the CPU during the startup grace period.
  if (GetTickCount64() < next_black_test_time_stamp)
    return;

  constexpr uint32_t kMinColoredPixelCount = 500;
  if (!ProbePicture(texture, kMinColoredPixelCount, colored_pixel)) {
    next_black_test_time_stamp = GetTickCount64() + kMonitorTestBlackTextureIntevalMS;
    return;
  }
  const auto black_pixel = tx_width * tx_height - colored_pixel;
  if (colored_pixel >= kMinColoredPixelCount) {
    blog(LOG_INFO, "found colored texture [%d]", colored_pixel);

    if (has_monitor) {
      test_completed_ |= OBSDisplayTester::TestSouceTypeMonitor;
    } else {
      test_completed_ |= OBSDisplayTester::TestSouceTypeGame;
    }
   
    Reset();

    delegate_->OnColoredTextedDetected(
      has_monitor ? 
        OBSDisplayTester::TestSouceTypeMonitor :
        OBSDisplayTester::TestSouceTypeGame);

    return;
  }

  const uint32_t max_tests_counter =
    has_monitor ? kMonitorTestBlackTextureCount : kGameTestBlackTextureCount;

  black_texture_detection_counter++;
  blog(LOG_WARNING,
    "black texture detected [colored:%d black:%d ratio:%f] (total: %d)",
    colored_pixel,
    black_pixel,
    (float)black_pixel / (float)(black_pixel + colored_pixel),
    black_texture_detection_counter);

  if (black_texture_detection_counter > max_tests_counter) {
    blog(LOG_ERROR, "black texture: shared texture [%d]?", black_texture_detection_counter);

    Reset();

    delegate_->OnBlackTextureDetected(
      has_monitor ?
      OBSDisplayTester::TestSouceTypeMonitor :
      OBSDisplayTester::TestSouceTypeGame);

    return;
  }

  next_black_test_time_stamp = (GetTickCount64() +
    (has_monitor ? kMonitorTestBlackTextureIntevalMS : kGameTestBlackTextureIntevalMS));
  
}

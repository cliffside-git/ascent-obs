// Portable replay of the game picture test. No game, GPU or OBS runtime required.
#include "obs_control/game_picture_watch.h"

#include <cstdio>
#include <cstdlib>

namespace {
using obs_control::ColoredPixels;
using obs_control::GamePictureWatch;
using Action = GamePictureWatch::Action;

void Check(bool ok, int line) {
  if (!ok) {
    std::fprintf(stderr, "Game picture test failed at line %d\n", line);
    std::exit(1);
  }
}
#define CHECK(ok) Check((ok), __LINE__)

void CheckPixels() {
  // RGB is black. Both the alpha channel and padding contain nonzero bytes.
  uint8_t image[2][24] = {};
  image[0][3] = 255;
  image[0][20] = 255;
  CHECK(ColoredPixels(image[0], 5, 2, 24, 1) == 0);
  // One faintly lit pixel, at the far right of the second row.
  image[1][18] = 1;
  CHECK(ColoredPixels(image[0], 5, 2, 24, 1) == 1);
  image[0][0] = 5;
  CHECK(ColoredPixels(image[0], 5, 2, 24, 500) == 2);
}

// The #0258 sequence. An automatic shared-memory hook already reported
// success before recording began. A fresh hook must not reset the timer.
void AlreadyShared() {
  GamePictureWatch watch;
  for (uint64_t t = 0; t < 45000; t += 3000) {
    CHECK(watch.Due(t));
    CHECK(!watch.Due(t + 2500));
    CHECK(watch.Observe(t, true, true) == Action::Continue);
  }
  CHECK(watch.Due(45000));
  CHECK(watch.Observe(45000, true, true) == Action::Lost);
  CHECK(watch.black_ms() == 45000);
  CHECK(!watch.Due(51000));
  CHECK(watch.Observe(51000, true, true) == Action::Continue);
}

void AfterRetry(bool picture_returns) {
  GamePictureWatch watch;
  for (uint64_t t = 0; t < 30000; t += 3000)
    CHECK(watch.Observe(t, true, false) == Action::Continue);
  CHECK(watch.Observe(30000, true, false) == Action::TryCompatibility);
  for (uint64_t t = 33000; t < 45000; t += 3000)
    CHECK(watch.Observe(t, !picture_returns, true) == Action::Continue);
  const auto verdict = watch.Observe(45000, !picture_returns, true);
  CHECK(verdict == (picture_returns ? Action::Continue : Action::Lost));
}

void SplashAndFocus() {
  GamePictureWatch watch;
  CHECK(watch.Observe(0, false, true) == Action::Continue);
  for (uint64_t t = 3000; t <= 42000; t += 3000)
    CHECK(watch.Observe(t, true, true) == Action::Continue);
  watch.Interrupt();  // privacy card, minimized, tabbed away or failed read
  CHECK(watch.Observe(45000, true, true) == Action::Continue);
  CHECK(watch.black_ms() == 0);
  CHECK(watch.Observe(90000, true, true) == Action::Continue);  // render stall
  CHECK(watch.black_ms() == 0);
  for (uint64_t t = 93000; t < 135000; t += 3000)
    CHECK(watch.Observe(t, true, true) == Action::Continue);
  CHECK(watch.Observe(135000, true, true) == Action::Lost);
}

void ProtectFootage(bool window, int colored_samples, Action expected) {
  GamePictureWatch watch;
  uint64_t t = 0;
  for (int i = 0; i < colored_samples; ++i, t += 3000)
    CHECK(watch.Observe(t, false, false, window) == Action::Continue);
  const auto end = t + 45000;
  const bool already_shared = expected == Action::Lost;
  for (; t < end; t += 3000)
    CHECK(watch.Observe(t, true, already_shared, window) == Action::Continue);
  CHECK(watch.Observe(t, true, already_shared, window) == expected);
  CHECK(!watch.Due(t + 3000));
}

void DarkScene() {
  GamePictureWatch watch;
  for (uint64_t t = 0; t <= 120000; t += 3000) {
    // A black transition can be genuine. Visible frames clear its history.
    CHECK(watch.Observe(t, (t % 30000) != 0, false) == Action::Continue);
  }
}
}  // namespace

int main() {
  CheckPixels();
  AlreadyShared();
  AfterRetry(true);
  AfterRetry(false);
  SplashAndFocus();
  ProtectFootage(false, 3, Action::Lost);  // startup splash
  ProtectFootage(false, 12, Action::Warn); // gameplay is already in the file
  ProtectFootage(true, 0, Action::Warn);   // failed window fallback
  ProtectFootage(true, 12, Action::Warn);
  DarkScene();
  std::puts("Game picture tests passed");
  return 0;
}

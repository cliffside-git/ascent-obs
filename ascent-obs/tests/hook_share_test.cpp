// OBS hook sharing: Ascent's recorder and a streamer's real OBS (or
// Streamlabs) capture one game through one OBS hook. Before this, the second
// app to arrive lost: OBS started after us couldn't create the hook's pipe and
// its game capture stayed black; we started after OBS gave up with
// hook_busy_other_app. These pin the rules that let both record.
// Built and run by scripts/run_tests.ps1.
#include <cstdio>

#include "hook-share.h"

namespace {
int failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (cond) {                                              \
      printf("  ok: %s\n", #cond);                           \
    } else {                                                 \
      printf("FAIL: %s (line %d)\n", #cond, __LINE__);       \
      failures++;                                            \
    }                                                        \
  } while (0)

void TestFirstCaptureOpensOnTheNextTick() {
  printf("first capture\n");
  hook_share_switch s{};
  CHECK(!hook_share_open_capture(&s, 0, 0, false, 1000));
  // the hook writes the id before the size and type: not on first sight
  CHECK(!hook_share_open_capture(&s, 3, 0, false, 1000));
  CHECK(hook_share_open_capture(&s, 3, 0, false, 1016));
}

void TestSameCaptureNeverReopens() {
  printf("same capture\n");
  hook_share_switch s{};
  CHECK(!hook_share_open_capture(&s, 3, 3, true, 1000));
  CHECK(!hook_share_open_capture(&s, 3, 3, false, 1000));
}

void TestNewCaptureWaitsWhileOldShows() {
  printf("new capture while capturing\n");
  hook_share_switch s{};
  CHECK(!hook_share_open_capture(&s, 4, 3, true, 1000));
  CHECK(!hook_share_open_capture(&s, 4, 3, true, 1099));
  CHECK(hook_share_open_capture(&s, 4, 3, true, 1100));
  // a newer one during the wait starts its own wait
  hook_share_switch t{};
  CHECK(!hook_share_open_capture(&t, 4, 3, true, 1000));
  CHECK(!hook_share_open_capture(&t, 5, 3, true, 1090));
  CHECK(!hook_share_open_capture(&t, 5, 3, true, 1150));
  CHECK(hook_share_open_capture(&t, 5, 3, true, 1190));
}

void TestLostCaptureTakesOverAfterGrace() {
  printf("lost capture\n");
  uint64_t lost = 0;
  CHECK(hook_share_check_lost(&lost, true, 0, 5000) == HOOK_SHARE_FINE);
  CHECK(lost == 0);
  CHECK(hook_share_check_lost(&lost, false, 0, 5000) == HOOK_SHARE_LOST_NOTED);
  CHECK(lost == 5000);
  CHECK(hook_share_check_lost(&lost, false, 0, 5499) == HOOK_SHARE_WAIT);
  CHECK(hook_share_check_lost(&lost, false, 0, 5500) == HOOK_SHARE_TAKE_OVER);
  // back before the grace ran out: nothing to do, and the clock restarts
  uint64_t back = 0;
  CHECK(hook_share_check_lost(&back, false, 0, 5000) == HOOK_SHARE_LOST_NOTED);
  CHECK(hook_share_check_lost(&back, true, 0, 5200) == HOOK_SHARE_FINE);
  CHECK(back == 0);
}

void TestTakeOversAreSpaced() {
  printf("takeovers spaced\n");
  uint64_t lost = 0;
  CHECK(hook_share_check_lost(&lost, false, 9000, 10000) == HOOK_SHARE_LOST_NOTED);
  CHECK(hook_share_check_lost(&lost, false, 9000, 11000) == HOOK_SHARE_WAIT);
  CHECK(hook_share_check_lost(&lost, false, 9000, 12000) == HOOK_SHARE_TAKE_OVER);
}

void TestFrameIntervalOnlyShortens() {
  printf("frame interval\n");
  // OBS at 30 fps asked for 33 ms frames; we record at 60: ask for 16 ms
  CHECK(hook_share_frame_interval(33333333, 16666666) == 16666666);
  // OBS already asks for more frames than we need: leave it
  CHECK(hook_share_frame_interval(8333333, 16666666) == 0);
  CHECK(hook_share_frame_interval(16666666, 16666666) == 0);
  // none set yet (upstream OBS always writes one): ours
  CHECK(hook_share_frame_interval(0, 16666666) == 16666666);
  // we were first at 30 fps and OBS later asked for 60: never slow it down
  CHECK(hook_share_frame_interval(16666666, 33333333) == 0);
  // we have no interval of our own yet
  CHECK(hook_share_frame_interval(33333333, 0) == 0);
}

void TestStopNeverSignalsAnotherAppsHook() {
  printf("stop\n");
  // OBS's hook may be serving a real OBS too: its stop event would end that
  // app's capture
  CHECK(!hook_share_signals_stop(true));
  // Ascent's own hook (Ascent_ names) is only ever ours: unchanged
  CHECK(!hook_share_signals_stop(false));
}
}  // namespace

int main() {
  TestFirstCaptureOpensOnTheNextTick();
  TestSameCaptureNeverReopens();
  TestNewCaptureWaitsWhileOldShows();
  TestLostCaptureTakesOverAfterGrace();
  TestTakeOversAreSpaced();
  TestFrameIntervalOnlyShortens();
  TestStopNeverSignalsAnotherAppsHook();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("hook_share_test: all passed\n");
  return 0;
}

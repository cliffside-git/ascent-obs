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

// for checks inside loops: only failures print
#define CHECK_QUIET(cond)                                    \
  do {                                                       \
    if (!(cond)) {                                           \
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

// ASCENT_EDIT_START: OBS hook sharing (interval every tick)
// A real OBS recording at 30 fps with "limit capture framerate" writes 33 ms
// into the shared hook about every 2 s; the hook then copies only 30 game
// pictures a second, and our 60 fps recording repeats pictures until we put
// our interval back. game-capture.c's check_shared_capture runs
// hook_share_tick every video tick: the correction (hook_share_interval_apply,
// the same call lower_shared_frame_interval makes) ahead of its 250 ms health
// checks. The model below drives those two production helpers; only the
// shared memory and the compare-exchange are stand-ins.
constexpr uint64_t kOurs = 8333333;     // 60 fps recording, limit off
constexpr uint64_t kObs30 = 33333333;   // OBS 30 fps, limit on
constexpr uint64_t kObs30NoLimit = 16666666;

// InterlockedCompareExchange64's contract, with an optional other writer that
// gets in between our read and our swap
uint64_t race_value = 0;
uint64_t TestSwap(volatile uint64_t* slot, uint64_t wanted,
                  uint64_t expected) {
  if (race_value) {
    *slot = race_value;
    race_value = 0;
  }
  uint64_t was = *slot;
  if (was == expected) *slot = wanted;
  return was;
}

struct TickModel {
  volatile uint64_t slot = 0;  // hook_info->frame_interval
  uint64_t own = kOurs;
  uint64_t written = 0;
  uint64_t last_check_ts = 0;
  bool paused = false;
  int health_checks = 0;
  int firsts = 0;
  int first_corrections = 0;
  uint64_t now = 0;
  hook_share_interval_stats stats{};

  static void Correct(void* ctx) {
    TickModel* m = static_cast<TickModel*>(ctx);
    uint64_t found;
    bool first;
    if (hook_share_interval_apply(&m->slot, m->own, &m->written, &m->stats,
                                  m->now, m->paused, TestSwap, &found,
                                  &first) ==
        HOOK_SHARE_INTERVAL_FIRST)
      m->firsts++;
    if (first) m->first_corrections++;
  }
  void Tick(uint64_t t) {
    now = t;
    if (hook_share_tick(&last_check_ts, now, Correct, this))
      health_checks++;
  }
  // reset_frame_interval (init, takeover, every ~2 s) calls
  // lower_shared_frame_interval directly, outside the tick
  void Reset(uint64_t t) {
    now = t;
    Correct(this);
  }
};

void TestIntervalDecisions() {
  printf("interval decisions\n");
  // none set: ours, and not a correction
  CHECK(hook_share_interval_decide(0, kOurs, 0) == HOOK_SHARE_INTERVAL_FIRST);
  // no interval of our own yet: write nothing, even into an empty hook
  CHECK(hook_share_interval_decide(0, 0, 0) == HOOK_SHARE_INTERVAL_KEEP);
  CHECK(hook_share_interval_decide(kObs30, 0, 0) == HOOK_SHARE_INTERVAL_KEEP);
  // faster or equal: never slowed down
  CHECK(hook_share_interval_decide(4166666, kOurs, kOurs) ==
        HOOK_SHARE_INTERVAL_KEEP);
  CHECK(hook_share_interval_decide(kOurs, kOurs, kOurs) ==
        HOOK_SHARE_INTERVAL_KEEP);
  // someone else's slower one: a correction, whether or not we wrote before
  // (OBS first: we find its value on our first look)
  CHECK(hook_share_interval_decide(kObs30, kOurs, kOurs) ==
        HOOK_SHARE_INTERVAL_CORRECT);
  CHECK(hook_share_interval_decide(kObs30, kOurs, 0) ==
        HOOK_SHARE_INTERVAL_CORRECT);
  CHECK(hook_share_interval_decide(kObs30NoLimit, kOurs, kOurs) ==
        HOOK_SHARE_INTERVAL_CORRECT);
  // still ours, and we went from 30 to 60 fps: our own change
  CHECK(hook_share_interval_decide(16666666, kOurs, 16666666) ==
        HOOK_SHARE_INTERVAL_OWN_CHANGE);
}

void TestSlowIntervalFixedOnTheNextTick() {
  printf("slow interval, next tick\n");
  // owned (we hooked first: the hook starts with none) and shared (OBS hooked
  // first: its 33 ms is there) take the same path
  const uint64_t starts[] = {0, kObs30};
  for (uint64_t start : starts) {
    TickModel m;
    m.slot = start;
    m.Tick(1000);  // first tick: health check runs, interval set
    CHECK(m.slot == kOurs);
    CHECK(m.health_checks == 1);
    CHECK(m.firsts == (start ? 0 : 1));
    CHECK(m.stats.total == (start ? 1u : 0u));
    // OBS writes its interval 1 ms after the health check
    m.slot = kObs30;
    m.Tick(1016);  // the next video tick puts ours back...
    CHECK(m.slot == kOurs);
    CHECK(m.health_checks == 1);  // ...without waiting for the health check
    CHECK(m.stats.total == (start ? 2u : 1u));
  }
}

void TestHealthChecksStayFourASecond() {
  printf("health checks 4/s\n");
  TickModel m;
  m.slot = kObs30;
  // 60 ticks a second for 10 s, with OBS rewriting every 30th tick
  int ticks = 0;
  for (uint64_t t = 1000; t < 11000; t += 16, ticks++) {
    if (ticks % 30 == 0) m.slot = kObs30;
    m.Tick(t);
    CHECK_QUIET(m.slot == kOurs);
  }
  CHECK(m.health_checks == 40);
}

void TestRewritesEvery2sCorrectedWithinOneTick() {
  printf("OBS rewrites every 2.03 s\n");
  int failures_before = failures;
  // 16 alignments of OBS's 2.03 s clock against our 60 fps ticks
  // (microseconds; ticks every 16667 us)
  for (uint64_t offset_us = 0; offset_us < 16667; offset_us += 1111) {
    TickModel m;
    uint64_t next_write_us = 500000 + offset_us;
    uint64_t slow_since_us = 0;
    uint64_t longest_slow_us = 0;
    uint32_t writes = 0;
    for (uint64_t t_us = 0; t_us < 90000000; t_us += 16667) {
      // OBS's writes between the last tick and this one
      while (next_write_us <= t_us) {
        m.slot = kObs30;
        if (!slow_since_us) slow_since_us = next_write_us;
        writes++;
        next_write_us += 2030000;
      }
      m.Tick(t_us / 1000);
      if (slow_since_us && m.slot == kOurs) {
        if (t_us - slow_since_us > longest_slow_us)
          longest_slow_us = t_us - slow_since_us;
        slow_since_us = 0;
      }
    }
    CHECK_QUIET(longest_slow_us < 16667);
    CHECK_QUIET(m.stats.total == writes);
    CHECK_QUIET(writes == 45);
  }
  CHECK(failures == failures_before);
}

void TestTakeoverKeepsCorrecting() {
  printf("takeover\n");
  // shared, then a takeover re-inits the hook with our options: the slot is
  // ours already, so nothing to count; OBS's next write is still corrected
  TickModel m;
  m.slot = kObs30;
  m.Tick(1000);
  CHECK(m.stats.total == 1);
  m.Tick(1016);  // the takeover's reset_frame_interval: ours is there
  CHECK(m.stats.total == 1);
  m.slot = kObs30;
  m.Tick(1033);
  CHECK(m.slot == kOurs);
  CHECK(m.stats.total == 2);
}

void TestSwapLostToAFasterWriter() {
  printf("swap lost\n");
  TickModel m;
  m.slot = kOurs;
  m.written = kOurs;
  m.Tick(1000);
  // OBS writes 33 ms; between our read and our swap another app asks for
  // 4 ms: its faster value stays, and nothing is counted
  m.slot = kObs30;
  race_value = 4166666;
  m.Tick(1016);
  CHECK(m.slot == 4166666);
  CHECK(m.stats.total == 0);
  CHECK(m.written == kOurs);
  // and the next tick leaves the faster one alone
  m.Tick(1033);
  CHECK(m.slot == 4166666);
  CHECK(m.stats.total == 0);
  // a swap that loses to a slower writer: that one is corrected next tick
  m.slot = kOurs;
  m.Tick(1050);
  m.slot = kObs30;
  race_value = kObs30NoLimit;
  m.Tick(1066);
  CHECK(m.slot == kObs30NoLimit);
  CHECK(m.stats.total == 0);
  m.Tick(1083);
  CHECK(m.slot == kOurs);
  CHECK(m.stats.total == 1);
}

void TestPausedLeavesTheIntervalAlone() {
  printf("paused\n");
  TickModel m;
  m.slot = kOurs;
  m.written = kOurs;
  m.Tick(1000);
  CHECK(m.health_checks == 1);
  // tabbed out: we take no pictures, so OBS keeps the rate it asked for...
  m.paused = true;
  m.slot = kObs30;
  for (uint64_t t = 1016; t < 2000; t += 16) m.Tick(t);
  CHECK(m.slot == kObs30);
  CHECK(m.stats.total == 0);
  // ...while the health checks go on
  CHECK(m.health_checks == 4);
  // the first tick after resuming corrects it
  m.paused = false;
  m.Tick(2000);
  CHECK(m.slot == kOurs);
  CHECK(m.stats.total == 1);
  CHECK(m.first_corrections == 1);
}

void TestPausedInitAndTakeover() {
  printf("paused init and takeover\n");
  // shared: we hook while tabbed out, OBS's 33 ms is there; init's
  // reset_frame_interval leaves it, and the first tick after resuming fixes it
  TickModel shared;
  shared.paused = true;
  shared.slot = kObs30;
  shared.Reset(1000);
  CHECK(shared.slot == kObs30);
  CHECK(shared.stats.total == 0);
  shared.Tick(1016);
  CHECK(shared.slot == kObs30);
  shared.paused = false;
  shared.Tick(1033);
  CHECK(shared.slot == kOurs);
  CHECK(shared.stats.total == 1);
  // owned: an empty hook still gets ours while paused (at 0 it would copy
  // every frame the game draws), and that is no correction
  TickModel owned;
  owned.paused = true;
  owned.Reset(1000);
  CHECK(owned.slot == kOurs);
  CHECK(owned.firsts == 1);
  CHECK(owned.stats.total == 0);
  // a takeover while paused: OBS's slower value stays until we resume
  owned.slot = kObs30;
  owned.Reset(2000);
  CHECK(owned.slot == kObs30);
  CHECK(owned.stats.total == 0);
  owned.paused = false;
  owned.Reset(2016);
  CHECK(owned.slot == kOurs);
  CHECK(owned.stats.total == 1);
}

void TestCorrectionLogIsRateLimited() {
  printf("correction log\n");
  hook_share_interval_stats s{};
  CHECK(!hook_share_interval_report_due(&s, 1000, false));
  CHECK(!hook_share_interval_report_due(&s, 1000, true));  // nothing to flush
  // the first one is logged at once by the caller
  CHECK(hook_share_interval_note(&s, kObs30, 1000));
  CHECK(!hook_share_interval_report_due(&s, 1000, true));  // already logged
  CHECK(!hook_share_interval_note(&s, kObs30NoLimit, 3000));
  CHECK(!hook_share_interval_note(&s, kObs30, 5000));
  CHECK(s.slowest == kObs30);
  CHECK(!hook_share_interval_report_due(&s, 30999, false));
  CHECK(hook_share_interval_report_due(&s, 31000, false));
  hook_share_interval_reported(&s, 31000);
  CHECK(s.reported == 3 && s.total == 3 && s.slowest == 0);
  // no new corrections: no line, however long
  CHECK(!hook_share_interval_report_due(&s, 120000, false));
  CHECK(!hook_share_interval_report_due(&s, 120000, true));
  // a new one inside the window waits for it, or for the stop
  CHECK(!hook_share_interval_note(&s, kObs30, 40000));
  CHECK(!hook_share_interval_report_due(&s, 45000, false));
  CHECK(hook_share_interval_report_due(&s, 45000, true));
  // a new capture starts from zero, and its first one is logged again
  s = hook_share_interval_stats{};
  CHECK(hook_share_interval_note(&s, kObs30, 50000));
}
// ASCENT_EDIT_END: OBS hook sharing (interval every tick)
}  // namespace

int main() {
  TestFirstCaptureOpensOnTheNextTick();
  TestSameCaptureNeverReopens();
  TestNewCaptureWaitsWhileOldShows();
  TestLostCaptureTakesOverAfterGrace();
  TestTakeOversAreSpaced();
  TestFrameIntervalOnlyShortens();
  TestStopNeverSignalsAnotherAppsHook();
  TestIntervalDecisions();
  TestSlowIntervalFixedOnTheNextTick();
  TestHealthChecksStayFourASecond();
  TestRewritesEvery2sCorrectedWithinOneTick();
  TestTakeoverKeepsCorrecting();
  TestSwapLostToAFasterWriter();
  TestPausedLeavesTheIntervalAlone();
  TestPausedInitAndTakeover();
  TestCorrectionLogIsRateLimited();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("hook_share_test: all passed\n");
  return 0;
}

// SWAP_TO_FOLLOW_WINDOW (keepgame part 4): when a running window capture may
// move to a follow-window monitor source in the same output, the answer's
// payload, and the protocol numbers the desktop sends and hears.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <obs.hpp>
#include <cstdio>
#include <cstring>

#include "communications/protocol.h"
#include "obs_control/settings.h"

namespace protocol = libascentobs::protocol;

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

using settings::SourceSwap;
using settings::SourceSwapFacts;

settings::MonitorConfig Requested(const char* json) {
  OBSDataAutoRelease monitor = obs_data_create_from_json(json);
  return settings::ParseMonitorConfig(monitor);
}

const char kFollow[] =
    R"({"enable":true,"force":true,"method":1,"brb_when_unfocused":true,)"
    R"("follow_window":777,"cursor":true})";

SourceSwapFacts Recording() {
  SourceSwapFacts facts;
  facts.output_active = true;
  facts.has_window = true;
  return facts;
}

void TestProtocolNumbers() {
  printf("the desktop's numbers: command 13, event 23\n");
  CHECK(protocol::commands::SWAP_TO_FOLLOW_WINDOW == 13);
  CHECK(protocol::events::SOURCE_SWAPPED == 23);
  // the numbers before it are unchanged
  CHECK(protocol::commands::SPLIT_VIDEO == 12);
  CHECK(protocol::events::WGC_BORDERLESS_ACCESS == 22);
}

void TestDecision() {
  const settings::MonitorConfig follow = Requested(kFollow);
  printf("a recording window capture with a guarded payload swaps\n");
  CHECK(settings::DecideSourceSwap(Recording(), follow) == SourceSwap::kProceed);

  printf("refusals: nothing changes, window capture records on\n");
  SourceSwapFacts idle = Recording();
  idle.output_active = false;
  CHECK(settings::DecideSourceSwap(idle, follow) == SourceSwap::kNotActive);
  SourceSwapFacts pending = Recording();
  pending.pending = true;
  CHECK(settings::DecideSourceSwap(pending, follow) == SourceSwap::kPending);
  SourceSwapFacts monitor = Recording();
  monitor.has_monitor = true;
  CHECK(settings::DecideSourceSwap(monitor, follow) ==
        SourceSwap::kHasMonitorSource);
  SourceSwapFacts game = Recording();
  game.has_game = true;
  CHECK(settings::DecideSourceSwap(game, follow) == SourceSwap::kHasGameSource);
  SourceSwapFacts no_window = Recording();
  no_window.has_window = false;
  CHECK(settings::DecideSourceSwap(no_window, follow) ==
        SourceSwap::kNoWindowSource);

  printf("only a guarded monitor payload: never an unguarded monitor\n");
  CHECK(settings::DecideSourceSwap(
            Recording(),
            Requested(R"({"enable":true,"method":1,"brb_when_unfocused":true})")) ==
        SourceSwap::kNotFollowWindow);
  CHECK(settings::DecideSourceSwap(
            Recording(),
            Requested(R"({"enable":true,"method":1,"follow_window":777})")) ==
        SourceSwap::kNotFollowWindow);
  CHECK(settings::DecideSourceSwap(
            Recording(),
            Requested(R"({"enable":true,"method":2,"brb_when_unfocused":true,)"
                      R"("follow_window":777})")) ==
        SourceSwap::kNotFollowWindow);
  CHECK(settings::DecideSourceSwap(Recording(), settings::MonitorConfig()) ==
        SourceSwap::kNotFollowWindow);

  printf("each refusal names itself\n");
  CHECK(strcmp(settings::SourceSwapReason(SourceSwap::kPending), "pending") == 0);
  CHECK(strcmp(settings::SourceSwapReason(SourceSwap::kNotFollowWindow),
               "not_follow_window") == 0);
  CHECK(strcmp(settings::SourceSwapReason(SourceSwap::kNotActive),
               "not_active") == 0);
}

void TestGuardedRetry() {
  const auto follow = Requested(kFollow);
  settings::GuardedSwapRetry retry;
  CHECK(!retry.Take(follow, 123, 0));
  // #1053: ordinary DXGI starts but the guard sees no matching frame
  // for 15 s. Only the next swap gets a new reader under the guard.
  retry.TimedOut(follow, 123, "capture_mismatch", false, 15000);
  CHECK(retry.Take(follow, 123, 27000));
  CHECK(!retry.Take(follow, 123, 27001));
  retry.TimedOut(follow, 123, "capture_mismatch", true, 42000);
  CHECK(!retry.Take(follow, 123, 74000));
  CHECK(settings::FollowWindowActive(follow));
  CHECK(follow.method == 1);

  for (const char* reason : {"settling", "window_gone", "covered",
                             "unfocused", "unknown", ""}) {
    retry.TimedOut(follow, 123, reason, false, 0);
    CHECK(!retry.Take(follow, 123, 12000));
  }
  auto arm = [&]() {
    retry.TimedOut(follow, 123, "capture_mismatch", false, 0);
  };
  arm();
  CHECK(!retry.Take(follow, 124, 12000));
  CHECK(!retry.Take(follow, 123, 12001));
  arm();
  CHECK(!retry.Take(follow, 123, 45001));
  arm();
  CHECK(retry.Take(follow, 123, 32000));
  arm();
  retry = {};  // output stopped
  CHECK(!retry.Take(follow, 123, 12000));
  retry.TimedOut(follow, 0, "capture_mismatch", false, 0);
  CHECK(!retry.Take(follow, 0, 12000));
  for (int i = 0; i < 4; ++i) {
    auto other = follow;
    if (i == 0) other.follow_window = 778;
    if (i == 1) other.follow_window = 0;
    if (i == 2) other.method = 2;
    if (i == 3) other.brb_when_unfocused = false;
    arm();
    CHECK(!retry.Take(other, 123, 12000));
    CHECK(!retry.Take(follow, 123, 12001));
    retry.TimedOut(other, 123, "capture_mismatch", false, 0);
    CHECK(!retry.Take(follow, 123, 12000));
  }
}

void TestEvent() {
  printf("SOURCE_SWAPPED payload\n");
  OBSDataAutoRelease ok = obs_data_create();
  settings::FillSourceSwappedEvent(ok, true, "game");
  CHECK(obs_data_get_bool(ok, "ok"));
  CHECK(strcmp(obs_data_get_string(ok, "reason"), "game") == 0);
  OBSDataAutoRelease no = obs_data_create();
  settings::FillSourceSwappedEvent(no, false, nullptr);
  CHECK(!obs_data_get_bool(no, "ok"));
  CHECK(strcmp(obs_data_get_string(no, "reason"), "") == 0);
  CHECK(settings::kSourceSwapTimeoutMs == 15000);
}
}  // namespace

int main(int, char**) {
  TestProtocolNumbers();
  TestDecision();
  TestGuardedRetry();
  TestEvent();

  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

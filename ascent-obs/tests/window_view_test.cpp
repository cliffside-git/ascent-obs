// SET_WINDOW_VIEW / window_capture "view" payload parsing (browser games:
// crop to the page, BRB while the game tab is hidden, silence meanwhile).
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <obs.hpp>
#include <cstdio>
#include <cstring>
#include <string>

#include "obs_control/settings.h"
#include "communications/protocol.h"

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

settings::WindowView View(const char* json) {
  OBSDataAutoRelease data = obs_data_create_from_json(json);
  return settings::ParseWindowView(data);
}

void TestCommandNumber() {
  printf("SET_WINDOW_VIEW follows SWAP_TO_FOLLOW_WINDOW\n");
  CHECK(libascentobs::protocol::commands::SET_WINDOW_VIEW == 14);
  CHECK(strcmp(settings::kSettingsWindowView, "view") == 0);
}

void TestDefaults() {
  printf("absent view: shown, sound on, no crop\n");
  settings::WindowView none = settings::ParseWindowView(nullptr);
  CHECK(!none.hidden && !none.mute_game_audio && !none.has_crop);
  settings::WindowView empty = View("{}");
  CHECK(!empty.hidden && !empty.mute_game_audio && !empty.has_crop);
}

void TestFields() {
  printf("hidden and muted pass through\n");
  settings::WindowView v = View(R"({"hidden":true,"mute_game_audio":true})");
  CHECK(v.hidden && v.mute_game_audio && !v.has_crop);
  CHECK(v.game_process.empty());

  printf("the game process names whose sound is silenced\n");
  v = View(R"({"mute_game_audio":true,"game_process":"chrome.exe"})");
  CHECK(v.game_process == "chrome.exe");

  printf("a crop is window pixels off each edge\n");
  v = View(R"({"crop":{"left":8,"top":121,"right":8,"bottom":8}})");
  CHECK(v.has_crop);
  CHECK(v.crop_left == 8 && v.crop_top == 121 && v.crop_right == 8 &&
        v.crop_bottom == 8);

  printf("missing edges are 0\n");
  v = View(R"({"crop":{"top":90}})");
  CHECK(v.has_crop && v.crop_top == 90 && v.crop_left == 0 &&
        v.crop_right == 0 && v.crop_bottom == 0);
}

void TestBadCrops() {
  printf("negative or huge edges are 0, never a wrap\n");
  settings::WindowView v =
      View(R"({"crop":{"left":-5,"top":4294967297,"right":20000,"bottom":3}})");
  CHECK(v.has_crop);
  CHECK(v.crop_left == 0 && v.crop_top == 0 && v.crop_right == 0 &&
        v.crop_bottom == 3);

  printf("an all-zero crop is no crop\n");
  CHECK(!View(R"({"crop":{"left":0,"top":0}})").has_crop);
  CHECK(!View(R"({"crop":"top"})").has_crop);
}
}  // namespace

int main() {
  TestCommandNumber();
  TestDefaults();
  TestFields();
  TestBadCrops();
  printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
  return failures ? 1 : 0;
}

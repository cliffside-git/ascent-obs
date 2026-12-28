// Offscreen regression checks. No desktop, microphone or hardware encoder needed.
#include <windows.h>
#include <obs.hpp>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "obs_control/settings.h"
#include "cursor-capture.h"
#include "../../obs-studio/plugins/obs-ffmpeg/replay-tail.h"

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { \
  printf("FAIL line %d: %s\n", __LINE__, #expr); ++failures; \
} } while (0)

void TestPreset() {
  OBSDataAutoRelease start = obs_data_create_from_json(
      R"({"recorder_type":2,"sources":{"monitor":{"enable":true,"force":true,"cursor":true}}})");
  OBSDataAutoRelease scene = obs_data_get_obj(start, "sources");
  OBSDataAutoRelease monitor = obs_data_get_obj(scene, "monitor");
  bool desktop = true;
  const auto check = [&](const char* id, const char* expected, const char* preset = nullptr) {
    OBSDataAutoRelease encoder = obs_data_create();
    obs_data_set_string(encoder, "id", id);
    if (preset) obs_data_set_string(encoder, "preset", preset);
    if (!desktop) obs_data_set_bool(encoder, "desktop_replay", true);
    settings::ApplyDesktopReplayPreset(start, encoder);
    CHECK(obs_data_get_bool(encoder, "desktop_replay") == desktop);
    CHECK(strcmp(obs_data_get_string(encoder, "preset"), expected) == 0);
  };
  check("av1_texture_amf", "balanced");
  check("h264_texture_amf", "balanced");
  check("av1_texture_amf", "quality", "quality");
  check("h264_texture_amf", "speed", "speed");
  check("jim_av1_nvenc", "");
  check("obs_qsv11_av1", "");
  check("obs_x264", "");
  desktop = false;
  obs_data_set_int(start, "recorder_type", 1);
  check("av1_texture_amf", "");
  obs_data_set_int(start, "recorder_type", 2);
  obs_data_set_bool(monitor, "brb_when_unfocused", true);
  check("av1_texture_amf", "");
  obs_data_set_bool(monitor, "brb_when_unfocused", false);
  obs_data_set_int(monitor, "follow_window", 42);
  check("av1_texture_amf", "");
  obs_data_unset_user_value(monitor, "follow_window");
  obs_data_set_obj(scene, "game", monitor);
  check("av1_texture_amf", "");
  obs_data_unset_user_value(scene, "game");
  obs_data_set_obj(scene, "window_capture", monitor);
  check("av1_texture_amf", "");
  obs_data_unset_user_value(scene, "window_capture");
  for (auto key : {"auxSources", "tobii", "brb"}) {
    obs_data_set_obj(scene, key, monitor);
    check("av1_texture_amf", "");
    obs_data_unset_user_value(scene, key);
  }
  obs_data_set_bool(monitor, "force", false);
  check("av1_texture_amf", "");
  obs_data_unset_user_value(scene, "monitor");
  check("av1_texture_amf", "");
}

void TestReplayTail() {
  replay_tail tail = {};
  replay_tail_video(&tail, 0, 1, true);
  CHECK(!replay_tail_ready(&tail, 100, 99, 1));
  CHECK(replay_tail_ready(&tail, 100, 100, 2));
  replay_tail_video(&tail, 4, 1, false);
  CHECK(!replay_tail_ready(&tail, 104, 104, 3));
  for (int i = 1; i <= 3; ++i) {
    replay_tail_video(&tail, i, 1, false);
    CHECK(replay_tail_ready(&tail, 104, 100 + i, 4 + i) == (i == 3));
  }
  replay_tail_video(&tail, 8, 1, false);
  CHECK(!replay_tail_ready(&tail, 108, 108, 8));
  CHECK(replay_tail_ready(&tail, 1, 108, 9));
  CHECK(!replay_tail_ready(&tail, 108, 108, 10));
  CHECK(replay_tail_ready(&tail, 108, 109, 200000010));
  replay_tail_video(&tail, 1001, 1001, true);
  CHECK(replay_tail_ready(&tail, 111, 111, 200000011));
}

void TestCursor() {
  cursor_data data = {};
  CURSORINFO info = {};
  info.flags = CURSOR_SHOWING;
  info.hCursor = reinterpret_cast<HCURSOR>(1);
  CHECK(cursor_needs_icon(&data, &info));
  data.current_cursor = info.hCursor;
  CHECK(cursor_needs_icon(&data, &info));  // no texture yet
  data.texture = reinterpret_cast<gs_texture_t*>(&data);
  CHECK(!cursor_needs_icon(&data, &info) && data.visible);
  info.flags = 0;
  CHECK(!cursor_needs_icon(&data, &info) && !data.visible);
  info.flags = CURSOR_SHOWING;
  CHECK(!cursor_needs_icon(&data, &info) && data.visible);
  CHECK(!cursor_needs_icon(&data, nullptr) && !data.visible);
  info.ptScreenPos = {-50, 81};
  CHECK(!cursor_needs_icon(&data, &info) && data.visible);
  CHECK(data.cursor_pos.x == -50 && data.cursor_pos.y == 81);
  info.hCursor = reinterpret_cast<HCURSOR>(2);
  CHECK(cursor_needs_icon(&data, &info));
}

struct Frames {
  uint32_t width;
  uint64_t last = 0;
  std::atomic<int> good{0};
  std::atomic<int> bad{0};
};

void RawFrame(void* param, video_data* frame) {
  auto& frames = *static_cast<Frames*>(param);
  if (!frame->data[0] || !frame->data[1] ||
      frame->linesize[0] < frames.width || frame->linesize[1] < frames.width ||
      frame->timestamp <= frames.last || frame->data[0][0] < 220 ||
      frame->data[1][0] < 120 || frame->data[1][0] > 136) {
    ++frames.bad;
  } else {
    ++frames.good;
  }
  frames.last = frame->timestamp;
}

void White(void*, uint32_t, uint32_t) {
  vec4 color;
  vec4_set(&color, 1, 1, 1, 1);
  gs_clear(GS_CLEAR_COLOR, &color, 1, 0);
}

void TestRaw(uint32_t size) {
  obs_video_info v = {};
  v.graphics_module = "libobs-d3d11";
  v.fps_num = 30;
  v.fps_den = 1;
  v.base_width = v.base_height = 256;
  v.output_width = v.output_height = size;
  v.output_format = VIDEO_FORMAT_NV12;
  v.colorspace = VIDEO_CS_709;
  v.range = VIDEO_RANGE_PARTIAL;
  v.gpu_conversion = true;
  v.scale_type = OBS_SCALE_BICUBIC;
  const bool ready = obs_reset_video(&v) == OBS_VIDEO_SUCCESS;
  CHECK(ready);
  if (!ready) return;

  obs_add_main_render_callback(White, nullptr);
  for (int i = 0; i < 2; ++i) {
    Frames frames{size};
    obs_add_raw_video_callback(nullptr, RawFrame, &frames);
    for (int wait = 0; wait < 200 && frames.good < 12; ++wait) Sleep(10);
    obs_remove_raw_video_callback(RawFrame, &frames);
    CHECK(frames.good >= 12);
    CHECK(frames.bad == 0);
    Sleep(100);
  }
  obs_remove_main_render_callback(White, nullptr);
}
}  // namespace

int main() {
  if (!obs_startup("en-US", nullptr, nullptr)) return 1;
  TestPreset();
  TestCursor();
  TestReplayTail();
  TestRaw(256);
  TestRaw(128);
  obs_shutdown();
  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

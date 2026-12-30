// Offscreen regression checks. No desktop, microphone or hardware encoder needed.
#include <windows.h>
#include <obs.hpp>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "obs_control/settings.h"
#include "obs_control/picture_probe.h"
#include <vector>
#include "cursor-capture.h"
#include "../../obs-studio/libobs/util/windows/game-frame-timer.h"
#include "../../obs-studio/plugins/obs-ffmpeg/replay-tail.h"
#include "../../obs-studio/plugins/obs-ffmpeg/replay-packet.h"
#include "../../obs-studio/plugins/obs-x264/capture-threads.h"

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { \
  printf("FAIL line %d: %s\n", __LINE__, #expr); ++failures; \
} } while (0)

void TestGameFrameTimer() {
  const uint64_t tick = 1000000000ULL / 60;
  CHECK(game_frame_timer_needed(true, false, tick));
  CHECK(game_frame_timer_needed(true, false, 1001000000000ULL / 60000));
  CHECK(!game_frame_timer_needed(false, false, tick));
  CHECK(!game_frame_timer_needed(true, true, tick));
  CHECK(!game_frame_timer_needed(true, false, tick * 2));
  CHECK(!game_frame_timer_needed(true, false, tick / 2));

  game_frame_timer timer = {};
  CHECK(!game_frame_wait(&timer, 0));
  const uint64_t fallback = os_gettime_ns() + 2000000;
  game_frame_wait(&timer, fallback);
  CHECK(os_gettime_ns() >= fallback);
  for (int i = 0; i < 3; ++i) {
    game_frame_timer_update(&timer, true);
    const HANDLE handle = timer.handle;
    win_version_info version = {};
    get_win_ver(&version);
    if (version.build < 22000) CHECK(handle == nullptr);
    game_frame_timer_update(&timer, true);
    CHECK(timer.requested && timer.handle == handle);
    CHECK(!game_frame_wait(&timer, 0));
    const uint64_t target = os_gettime_ns() + 5000000;
    game_frame_wait(&timer, target);
    CHECK(os_gettime_ns() >= target);
    game_frame_timer_update(&timer, false);
    CHECK(!timer.requested && timer.handle == nullptr);
  }

  // A timer without modify rights exercises the SetWaitableTimer failure
  // path without changing process policy or leaking a handle.
  HANDLE denied = CreateWaitableTimerExW(nullptr, nullptr, 0, SYNCHRONIZE);
  CHECK(denied != nullptr);
  if (denied) {
    timer = {denied, true};
    const uint64_t deadline = os_gettime_ns() + 10000000;
    game_frame_wait(&timer, deadline);
    CHECK(os_gettime_ns() >= deadline);
    CHECK(timer.requested && timer.handle == nullptr);
    game_frame_timer_update(&timer, true);
    CHECK(timer.handle == nullptr);
    game_frame_timer_update(&timer, false);
  }
}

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
    settings::ApplyCaptureOptimizations(start, encoder);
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

void TestGameRecording() {
  OBSDataAutoRelease start = obs_data_create_from_json(
      R"({"sources":{"game":{"process_id":99},"monitor":{"enable":true}}})");
  OBSDataAutoRelease scene = obs_data_get_obj(start, "sources");
  OBSDataAutoRelease game = obs_data_get_obj(scene, "game");
  OBSDataAutoRelease monitor = obs_data_get_obj(scene, "monitor");
  OBSDataAutoRelease encoder = obs_data_create();
  obs_data_set_string(encoder, "id", "av1_texture_amf");
  const auto check = [&](int type, bool expected) {
    obs_data_unset_user_value(encoder, "preset");
    obs_data_set_int(start, "recorder_type", type);
    obs_data_set_bool(encoder, "desktop_replay", true);
    obs_data_set_bool(encoder, "game_recording", true);
    settings::ApplyCaptureOptimizations(start, encoder);
    CHECK(obs_data_get_bool(encoder, "game_recording") == expected);
    CHECK(!obs_data_get_bool(encoder, "desktop_replay"));
    CHECK(strcmp(obs_data_get_string(encoder, "preset"), expected ? "balanced" : "") == 0);
  };
  check(1, true);
  obs_data_set_string(game, "hook_flavor", "obs");
  check(1, true);
  check(2, true);
  CHECK(strcmp(obs_data_get_string(game, "hook_flavor"), "obs") == 0);
  check(3, false);
  obs_data_set_bool(monitor, "force", true);
  check(2, false);
  obs_data_set_bool(monitor, "force", false);
  obs_data_set_int(game, "process_id", 0);
  check(1, false);
  obs_data_set_int(game, "process_id", 99);
  for (auto id : {"h264_texture_amf", "jim_av1_nvenc", "obs_qsv11_av1", "obs_x264"}) {
    obs_data_set_string(encoder, "id", id);
    settings::ApplyCaptureOptimizations(start, encoder);
    CHECK(!obs_data_has_user_value(encoder, "preset"));
  }
  obs_data_set_string(encoder, "id", "av1_texture_amf");
  obs_data_set_string(encoder, "preset", "quality");
  settings::ApplyCaptureOptimizations(start, encoder);
  CHECK(strcmp(obs_data_get_string(encoder, "preset"), "quality") == 0);
}

void TestStartupSettings() {
  OBSDataAutoRelease encoder = obs_data_create();
  const auto check = [&](const char* json, bool expected) {
    OBSDataAutoRelease start = obs_data_create_from_json(json);
    for (auto id : {"obs_x264", "jim_av1_nvenc", "h264_texture_amf"}) {
      obs_data_set_string(encoder, "id", id);
      obs_data_set_bool(encoder, "wait_for_capture", true);
      settings::ApplyCaptureOptimizations(start, encoder);
      CHECK(obs_data_get_bool(encoder, "wait_for_capture") ==
            (expected && !strcmp(id, "obs_x264")));
    }
  };
  check(R"({"recorder_type":1,"sources":{"game":{"process_id":7}}})", true);
  check(R"({"recorder_type":2,"sources":{"monitor":{"enable":true}}})", true);
  check(R"({"recorder_type":1,"sources":{"window_capture":{"handle":7}}})", true);
  check(R"({"recorder_type":1,"sources":{"monitor":{"enable":true,"follow_window":7}}})", true);
  check(R"({"recorder_type":3,"sources":{"game":{"process_id":7}}})", false);
  check(R"({"recorder_type":1,"sources":{"game":{"process_id":0}}})", false);
  check(R"({"recorder_type":1,"sources":{"game":{"process_id":7},"monitor":{"enable":true}}})", false);
  check(R"({"recorder_type":2,"sources":{"monitor":{"enable":true},"auxSources":{}}})", false);
  check(R"({"recorder_type":1,"sources":{"window_capture":{},"tobii":{}}})", false);
  check(R"({"recorder_type":1,"sources":{"game":{"process_id":7},"brb":{}}})", false);
}


void TestPicture() {
  obs_enter_graphics();
  constexpr uint32_t side = 256;
  std::vector<uint32_t> pixels(side * side, 0xff000000);
  const auto check = [&](uint32_t limit, uint32_t expected) {
    const auto* data = reinterpret_cast<const uint8_t*>(pixels.data());
    auto texture = gs_texture_create(side, side, GS_RGBA, 1, &data, 0);
    CHECK(texture != nullptr);
    if (!texture) return;
    uint32_t count = 9999;
    CHECK(obs_control::ProbePicture(texture, limit, count));
    CHECK(count == expected);
    gs_texture_destroy(texture);
  };
  check(1, 0);
  check(500, 0);
  // Only the last column or right edge contains color.
  pixels.back() |= 1;
  check(1, 1);
  check(500, 1);
  for (uint32_t i = 0; i < 500; ++i)
    pixels[(i / 2) * side + side - 1 - (i % 2)] |= 1;
  check(500, 500);
  for (uint32_t i = 0; i < 500; ++i)
    pixels[(110 + i / 32) * side + 110 + (i % 32)] |= 1;
  check(1, 1);
  check(500, 500);
  obs_leave_graphics();
}

void TestSoftwareThreads() {
  const auto threads = [](int cores, int height, int num, int den = 1,
                          const char* preset = "veryfast", const char* tune = "",
                          const char* opts = "", bool capture = true) {
    return capture_thread_limits_for(capture ? CAPTURE_THREADS_GAME : CAPTURE_THREADS_OFF,
                                     cores, 1920, height, num, den, preset, tune, opts).frames;
  };
  const auto compact = [](int cores, int width, int height, int fps, const char* opts = "") {
    return capture_thread_limits_for(CAPTURE_THREADS_DESKTOP, cores, width, height, fps, 1, "veryfast", "", opts).short_queue;
  };
  CHECK(compact(2, 1280, 720, 30));
  CHECK(compact(4, 854, 480, 24));
  CHECK(!compact(1, 1280, 720, 30));
  CHECK(!compact(4, 1280, 720, 60));
  CHECK(!compact(4, 1920, 1080, 30));
  CHECK(!compact(4, 1280, 720, 30, "sync-lookahead=4"));
  CHECK(!capture_thread_limits_for(CAPTURE_THREADS_OFF, 8, 1280, 720, 30, 1, "veryfast", "", "").short_queue);
  CHECK(threads(32, 1080, 60) == 8);
  CHECK(threads(32, 1080, 60000, 1001) == 8);
  CHECK(threads(16, 720, 60) == 6);
  CHECK(threads(16, 1080, 30000, 1001) == 6);
  CHECK(threads(8, 720, 60) == 0);
  CHECK(threads(6, 1080, 60) == 0);
  CHECK(threads(8, 1080, 60) == 0);
  CHECK(threads(5, 1080, 60) == 0);
  CHECK(threads(4, 1080, 60) == 0);
  CHECK(threads(4, 1080, 30000, 1001) == 0);
  CHECK(threads(4, 1080, 31) == 0);
  const auto desktop720 = [](int cores, int fps) {
    return capture_thread_limits_for(CAPTURE_THREADS_DESKTOP, cores, 1280, 720, fps, 1, "veryfast", "", "").frames;
  };
  for (int count : {0, 1, 2, 3}) {
    CHECK(desktop720(count, 30) == 0);
    CHECK(desktop720(count, 60) == 0);
  }
  const auto game = [](int cores, int fps) {
    return capture_thread_limits_for(CAPTURE_THREADS_GAME, cores, 1280, 720, fps, 1, "veryfast", "", "").frames;
  };
  CHECK(game(2, 30) == 0);
  CHECK(game(4, 30) == 0);
  CHECK(game(4, 31) == 0);
  CHECK(game(4, 60) == 0);
  CHECK(game(5, 60) == 0);
  CHECK(game(6, 60) == 0);
  CHECK(game(8, 60) == 0);
  CHECK(game(8, 30) == 0);
  CHECK(game(9, 60) == 6);
  CHECK(game(16, 30) == 6);
  CHECK(capture_thread_limits_for(CAPTURE_THREADS_DESKTOP, 4, 1920, 1080,
                                  30000, 1001, "veryfast", "", "").frames == 4);
  CHECK(capture_thread_limits_for(CAPTURE_THREADS_DESKTOP, 8, 1920, 1080,
                                  60, 1, "veryfast", "", "").frames == 8);
  CHECK(desktop720(4, 60) == 4);
  CHECK(desktop720(5, 60) == 4);
  CHECK(desktop720(6, 60) == 6);
  CHECK(desktop720(8, 60) == 6);
  CHECK(desktop720(8, 30) == 4);
  CHECK(desktop720(32, 30) == 4);
  CHECK(desktop720(32, 60) == 6);
  CHECK(desktop720(4, 61) == 0);
  CHECK(!capture_thread_limits_for(CAPTURE_THREADS_DESKTOP, 4, 1280, 720, 60, 1, "veryfast", "", "threads=3").frames);
  CHECK(!capture_thread_limits_for(CAPTURE_THREADS_OFF, 4, 1280, 720, 60, 1, "veryfast", "", "").frames);
  CHECK(threads(32, 1080, 120) == 0);
  CHECK(threads(32, 1440, 60) == 0);
  CHECK(threads(32, 1080, 60, 0) == 0);
  CHECK(threads(32, 1080, 60, 1, "fast") == 0);
  CHECK(threads(32, 1080, 60, 1, "veryfast", "zerolatency") == 0);
  CHECK(threads(32, 1080, 60, 1, "veryfast", "", "threads=15") == 0);
  CHECK(threads(32, 1080, 60, 1, "veryfast", "", "", false) == 0);
}

void TestReplayPadding() {
  CHECK(replay_prefix_size(nullptr, 2048) == 2048);
  for (size_t prefix : {1u, 64u, 4096u, 4097u}) {
    for (size_t run : {0u, 1023u, 1024u, 65536u}) {
      const size_t size = prefix + run + 1;
      std::vector<uint8_t> bytes(size, 0xff);
      bytes[0] = 1;
      bytes.back() = 0x80;
      CHECK(replay_prefix_size(bytes.data(), size) == size);
      bytes[prefix - 1] = 0x0c;
      const size_t saved = replay_prefix_size(bytes.data(), size);
      CHECK(saved == ((prefix <= 4096 && run >= 1024) ? prefix : size));
      if (saved == size) continue;
      encoder_packet source = {};
      source.type = OBS_ENCODER_VIDEO;
      source.pts = 25;
      source.size = size;
      source.data = bytes.data();
      replay_packet history{}, snapshot{};
      replay_packet_copy(&history, &source, saved, size);
      replay_packet_copy(&snapshot, &history.packet, history.packet.size, history.full_size);
      replay_packet_release(&history);
      CHECK(source.size == size && source.data == bytes.data());
      std::vector<uint8_t> scratch(size);
      encoder_packet output{};
      replay_restore_packet(&snapshot, &output, scratch.data());
      CHECK(output.size == size && output.pts == 25 && scratch == bytes);
      replay_packet_release(&snapshot);
      bytes.back() = 0;
      CHECK(replay_prefix_size(bytes.data(), size) == size);
    }
  }
}

void TestReplayTail() {
  // x264 with B-pyramid can emit the middle B picture before the first.
  replay_tail cpu = {};
  replay_tail_video(&cpu, 60, 1, true);
  replay_tail_video(&cpu, 64, 1, false);
  CHECK(!replay_tail_ready(&cpu, 164, 164, 1));
  replay_tail_video(&cpu, 62, 1, false);
  CHECK(!replay_tail_ready(&cpu, 164, 162, 2));
  replay_tail_video(&cpu, 61, 1, false);
  CHECK(!replay_tail_ready(&cpu, 164, 161, 3));
  replay_tail_video(&cpu, 63, 1, false);
  CHECK(replay_tail_ready(&cpu, 164, 163, 4));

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
  // A normal file stop checks the previous packets before writing the next.
  replay_tail_video(&tail, 0, 1, true);
  replay_tail_video(&tail, 4, 1, false);
  for (int i = 1; i <= 3; ++i) {
    CHECK(!replay_tail_ready(&tail, 105, 105 + i, 12 + i));
    replay_tail_video(&tail, i, 1, false);
  }
  CHECK(replay_tail_ready(&tail, 105, 109, 16));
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
  video_format format;
  uint64_t last = 0;
  std::atomic<int> good{0};
  std::atomic<int> bad{0};
};

void RawFrame(void* param, video_data* frame) {
  auto& frames = *static_cast<Frames*>(param);
  const bool planar = frames.format == VIDEO_FORMAT_I420;
  const auto neutral = [](uint8_t value) { return value >= 120 && value <= 136; };
  if (!frame->data[0] || !frame->data[1] ||
      frame->linesize[0] < frames.width ||
      frame->linesize[1] < (planar ? frames.width / 2 : frames.width) ||
      frame->timestamp <= frames.last || frame->data[0][0] < 220 ||
      !neutral(frame->data[1][0]) ||
      (planar ? (!frame->data[2] || frame->linesize[2] < frames.width / 2 ||
                 !neutral(frame->data[2][0]))
              : !neutral(frame->data[1][1]))) {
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

void CheckRenderedScene(void* data) {
  auto& frames = *static_cast<std::atomic<int>*>(data);
  if (frames.load() != 0) return;
  auto texture = obs_get_main_texture();
  uint32_t count = 0;
  if (texture && obs_control::ProbePicture(texture, 500, count) && count == 500)
    ++frames;
}

// Reproduce the recorder's startup order. The audio thread continues
// enumerating the video mixes while a new resolution replaces the view.
void TestVideoResetWithAudio() {
  obs_audio_info audio = {};
  audio.samples_per_sec = 48000;
  audio.speakers = SPEAKERS_STEREO;
  CHECK(obs_reset_audio(&audio));
  obs_video_info v = {};
  const bool ready = obs_get_video_info(&v);
  CHECK(ready);
  if (ready) {
    v.output_format = VIDEO_FORMAT_NV12;
    for (int i = 0; i < 24; ++i) {
      v.output_width = v.output_height = i % 2 ? 128 : 256;
      CHECK(obs_reset_video(&v) == OBS_VIDEO_SUCCESS);
      CHECK(obs_get_audio() != nullptr && obs_get_video() != nullptr);
    }
  }
}

void TestRaw(uint32_t size, video_format format) {
  obs_video_info v = {};
  v.graphics_module = "libobs-d3d11";
  v.fps_num = 30;
  v.fps_den = 1;
  v.base_width = v.base_height = 256;
  v.output_width = v.output_height = size;
  v.output_format = format;
  v.colorspace = VIDEO_CS_709;
  v.range = VIDEO_RANGE_PARTIAL;
  v.gpu_conversion = true;
  v.scale_type = OBS_SCALE_BICUBIC;
  const bool ready = obs_reset_video(&v) == OBS_VIDEO_SUCCESS;
  CHECK(ready);
  if (!ready) return;
  TestPicture();

  std::atomic<int> checked{0};
  obs_add_main_render_callback(White, nullptr);
  obs_add_main_rendered_callback(CheckRenderedScene, &checked);
  for (int i = 0; i < 2; ++i) {
    Frames frames{size, format};
    obs_add_raw_video_callback(nullptr, RawFrame, &frames);
    for (int wait = 0; wait < 200 && frames.good < 12; ++wait) Sleep(10);
    obs_remove_raw_video_callback(RawFrame, &frames);
    CHECK(frames.good >= 12);
    CHECK(frames.bad == 0);
    Sleep(100);
  }
  obs_remove_main_rendered_callback(CheckRenderedScene, &checked);
  obs_remove_main_render_callback(White, nullptr);
  CHECK(checked == 1);
}
}  // namespace

int main() {
  if (!obs_startup("en-US", nullptr, nullptr)) return 1;
  TestGameFrameTimer();
  TestPreset();
  TestGameRecording();
  TestStartupSettings();
  TestCursor();
  TestSoftwareThreads();
  TestReplayPadding();
  TestReplayTail();
  TestRaw(256, VIDEO_FORMAT_NV12);
  TestRaw(128, VIDEO_FORMAT_NV12);
  // I420 exercises eager readback even on drivers with native NV12 textures.
  TestRaw(128, VIDEO_FORMAT_I420);
  TestVideoResetWithAudio();
  obs_shutdown();
  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

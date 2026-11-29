// When Windows refuses desktop duplication of the recorded monitor on the
// render device with DXGI_ERROR_UNSUPPORTED (887A0004), libobs-d3d11
// duplicates it on a second device and copies the frames to the render
// device, so capture stays on DXGI (WGC would hide the pointer in fullscreen
// games). Only when no device may duplicate it does OBS's monitor_capture
// capture that monitor with WGC, and the follow-window guard gets real frames
// either way (ticket 1284: a Windows 10 PC with the Intel iGPU enabled next to
// an RTX, where every DuplicateOutput1 failed with 887A0004, every 3 s for
// whole matches, and every recording was BRB for "capture_mismatch").
// This PC's DXGI duplicates fine, so the test makes the DXGI output's
// DuplicateOutput1 and DuplicateOutput jump to stubs that refuse the render
// device, or every device, the way Windows does on a hybrid PC (Microsoft
// KB 3019314: both calls fail there).
// Loads the built win-capture plugin (with libobs-d3d11 and libobs-winrt) and
// creates monitor_capture with the recorder's follow-window settings.
// Captures this PC's first monitor through DXGI and WGC for a few seconds.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <obs.hpp>
#include <graphics/vec4.h>
#include <util/platform.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "obs_control/settings.h"
#include "obs_control/scene/follow_window_guard.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

using follow_window::Decide;
using follow_window::FrameFacts;
using follow_window::GuardInputs;
using follow_window::Reason;
using follow_window::ReasonName;
using follow_window::Rect;
using follow_window::SettleState;
using follow_window::Snapshot;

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

// --- DXGI seam: the output's duplication calls ------------------------------

// vtable slots: IUnknown 3 + IDXGIObject 4 + IDXGIOutput 12 = 19, then
// IDXGIOutput1 GetDisplayModeList1, FindClosestMatchingMode1,
// GetDisplaySurfaceData1, DuplicateOutput (22); IDXGIOutput2..4 add one each;
// IDXGIOutput5 DuplicateOutput1 (26). PatchDxgi checks both by calling them.
const int kDuplicateOutputSlot = 22;
const int kDuplicateOutput1Slot = 26;

std::atomic<int> duplicate_output1_calls{0};
std::atomic<int> duplicate_output_calls{0};
// calls from a device that isn't refused, which reach the real method
std::atomic<int> duplicate_output1_passed{0};

// Windows refusing every device (the hybrid PC as #12 saw it), or only
// libobs's render device (a hybrid PC where a second device on the GPU that
// drives the monitor may duplicate)
enum class Refuse { kNone, kAll, kRenderDevice };
Refuse refuse = Refuse::kNone;
IUnknown* render_device = nullptr;

struct CodePatch;
void SetPatch(CodePatch& p, bool on);
extern CodePatch patch_duplicate_output1;
extern CodePatch patch_duplicate_output;

bool Refused(IUnknown* device) {
  return refuse == Refuse::kAll ||
         (refuse == Refuse::kRenderDevice && device == render_device);
}

HRESULT STDMETHODCALLTYPE StubDuplicateOutput1(IDXGIOutput5* self,
                                               IUnknown* device, UINT flags,
                                               UINT count,
                                               const DXGI_FORMAT* formats,
                                               IDXGIOutputDuplication** out) {
  duplicate_output1_calls++;
  if (!Refused(device)) {
    // the real method, with its own code back for the call (duplication
    // runs on the graphics thread only)
    duplicate_output1_passed++;
    SetPatch(patch_duplicate_output1, false);
    HRESULT hr = self->DuplicateOutput1(device, flags, count, formats, out);
    SetPatch(patch_duplicate_output1, true);
    return hr;
  }
  if (out) *out = nullptr;
  return DXGI_ERROR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE StubDuplicateOutput(IDXGIOutput1* self,
                                              IUnknown* device,
                                              IDXGIOutputDuplication** out) {
  duplicate_output_calls++;
  if (!Refused(device)) {
    SetPatch(patch_duplicate_output, false);
    HRESULT hr = self->DuplicateOutput(device, out);
    SetPatch(patch_duplicate_output, true);
    return hr;
  }
  if (out) *out = nullptr;
  return DXGI_ERROR_UNSUPPORTED;
}

// DXGI gives output objects their own vtables, so a vtable patch doesn't
// reach libobs-d3d11's outputs. Instead the method's code starts with
// "mov rax, stub; jmp rax" while refusing, and gets its bytes back after.
// A call the stub lets through puts the bytes back for that call, so no
// trampoline is needed.
struct CodePatch {
  BYTE* target = nullptr;
  void* stub = nullptr;
  BYTE saved[12] = {};
  bool on = false;
};
CodePatch patch_duplicate_output1;
CodePatch patch_duplicate_output;

// follows jump thunks (jmp rel32, jmp [rip+x]) to the method's code, so the
// 12 bytes written are its own
BYTE* FollowJumps(BYTE* code) {
  for (int i = 0; i < 8; i++) {
    if (code[0] == 0xE9) {
      code = code + 5 + *(int32_t*)(code + 1);
    } else if (code[0] == 0xFF && code[1] == 0x25) {
      code = *(BYTE**)(code + 6 + *(int32_t*)(code + 2));
    } else if (code[0] == 0x48 && code[1] == 0xFF && code[2] == 0x25) {
      code = *(BYTE**)(code + 7 + *(int32_t*)(code + 3));
    } else {
      break;
    }
  }
  return code;
}

void SetPatch(CodePatch& p, bool on) {
  if (!p.target || p.on == on) return;
  DWORD old;
  VirtualProtect(p.target, sizeof(p.saved), PAGE_EXECUTE_READWRITE, &old);
  if (on) {
    memcpy(p.saved, p.target, sizeof(p.saved));
    BYTE jump[12] = {0x48, 0xB8};  // mov rax, imm64
    memcpy(jump + 2, &p.stub, sizeof(void*));
    jump[10] = 0xFF;  // jmp rax
    jump[11] = 0xE0;
    memcpy(p.target, jump, sizeof(jump));
  } else {
    memcpy(p.target, p.saved, sizeof(p.saved));
  }
  VirtualProtect(p.target, sizeof(p.saved), old, &old);
  FlushInstructionCache(GetCurrentProcess(), p.target, sizeof(p.saved));
  p.on = on;
}

// Windows refusing desktop duplication on this PC, or not
void SetRefuse(Refuse how) {
  refuse = how;
  SetPatch(patch_duplicate_output1, how != Refuse::kNone);
  SetPatch(patch_duplicate_output, how != Refuse::kNone);
}

// Finds the two methods through libobs-d3d11's own adapter's first output and
// checks the patch answers for them. Returns that output's monitor, or NULL.
HMONITOR PatchDxgi() {
  IDXGIDevice* dxgi_device = nullptr;
  IDXGIAdapter* adapter = nullptr;
  IDXGIOutput* output = nullptr;
  IDXGIOutput1* output1 = nullptr;
  IDXGIOutput5* output5 = nullptr;
  HMONITOR monitor = NULL;
  obs_enter_graphics();
  ID3D11Device* device = (ID3D11Device*)gs_get_device_obj();
  obs_leave_graphics();
  if (device &&
      SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) &&
      SUCCEEDED(dxgi_device->GetAdapter(&adapter)) &&
      SUCCEEDED(adapter->EnumOutputs(0, &output)) &&
      SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output1))) &&
      SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output5)))) {
    DXGI_OUTPUT_DESC desc;
    output->GetDesc(&desc);
    monitor = desc.Monitor;

    patch_duplicate_output1.target =
        FollowJumps((BYTE*)(*(void***)output5)[kDuplicateOutput1Slot]);
    patch_duplicate_output1.stub = (void*)StubDuplicateOutput1;
    patch_duplicate_output.target =
        FollowJumps((BYTE*)(*(void***)output1)[kDuplicateOutputSlot]);
    patch_duplicate_output.stub = (void*)StubDuplicateOutput;
    CHECK(patch_duplicate_output1.target != patch_duplicate_output.target);

    // the slots are the right ones: the stubs answer while patched, and the
    // real methods work again after
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
    IDXGIOutputDuplication* dup = nullptr;
    render_device = device;
    obs_enter_graphics();
    SetRefuse(Refuse::kAll);
    HRESULT hr1 = output5->DuplicateOutput1(device, 0, 1, formats, &dup);
    HRESULT hr = output1->DuplicateOutput(device, &dup);
    SetRefuse(Refuse::kNone);
    HRESULT real1 = output5->DuplicateOutput1(device, 0, 1, formats, &dup);
    if (dup) dup->Release();
    dup = nullptr;
    obs_leave_graphics();
    CHECK(hr1 == DXGI_ERROR_UNSUPPORTED && duplicate_output1_calls == 1);
    CHECK(hr == DXGI_ERROR_UNSUPPORTED && duplicate_output_calls == 1);
    CHECK(SUCCEEDED(real1) && duplicate_output1_calls == 1);

    // refusing only the render device: another device on the same GPU
    // still duplicates, through the real method, and the patch stays on
    ID3D11Device* other = nullptr;
    HRESULT other_hr = D3D11CreateDevice(
        adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &other, nullptr, nullptr);
    CHECK(SUCCEEDED(other_hr));
    if (other) {
      obs_enter_graphics();
      SetRefuse(Refuse::kRenderDevice);
      HRESULT render1 = output5->DuplicateOutput1(device, 0, 1, formats, &dup);
      HRESULT other1 = output5->DuplicateOutput1(other, 0, 1, formats, &dup);
      if (dup) dup->Release();
      dup = nullptr;
      HRESULT render2 = output5->DuplicateOutput1(device, 0, 1, formats, &dup);
      SetRefuse(Refuse::kNone);
      obs_leave_graphics();
      other->Release();
      CHECK(render1 == DXGI_ERROR_UNSUPPORTED);
      CHECK(SUCCEEDED(other1) && duplicate_output1_passed == 1);
      CHECK(render2 == DXGI_ERROR_UNSUPPORTED);
    }
    duplicate_output1_calls = 0;
    duplicate_output_calls = 0;
    duplicate_output1_passed = 0;
  }
  if (output5) output5->Release();
  if (output1) output1->Release();
  if (output) output->Release();
  if (adapter) adapter->Release();
  if (dxgi_device) dxgi_device->Release();
  return monitor;
}

// --- OBS ---------------------------------------------------------------------

std::mutex log_mutex;
std::vector<std::string> log_lines;

void CaptureLog(int, const char* format, va_list args, void*) {
  char buffer[4096];
  vsnprintf(buffer, sizeof(buffer), format, args);
  std::lock_guard<std::mutex> lock(log_mutex);
  std::string text = buffer;
  size_t start = 0;
  for (size_t end; (end = text.find('\n', start)) != std::string::npos;
       start = end + 1) {
    log_lines.push_back(text.substr(start, end - start));
  }
  log_lines.push_back(text.substr(start));
}

int CountLines(const char* needle) {
  std::lock_guard<std::mutex> lock(log_mutex);
  int count = 0;
  for (const std::string& line : log_lines) {
    if (line.find(needle) != std::string::npos) count++;
  }
  return count;
}

void PrintLines(const char* needle) {
  std::lock_guard<std::mutex> lock(log_mutex);
  for (const std::string& line : log_lines) {
    if (line.find(needle) != std::string::npos) {
      printf("    log: %s\n", line.c_str());
    }
  }
}

bool StartVideo() {
  obs_video_info ovi = {};
  ovi.graphics_module = "libobs-d3d11";
  ovi.fps_num = 30;
  ovi.fps_den = 1;
  ovi.base_width = ovi.output_width = 64;
  ovi.base_height = ovi.output_height = 64;
  ovi.output_format = VIDEO_FORMAT_NV12;
  ovi.colorspace = VIDEO_CS_709;
  ovi.range = VIDEO_RANGE_PARTIAL;
  ovi.adapter = 0;
  ovi.gpu_conversion = true;
  ovi.scale_type = OBS_SCALE_BICUBIC;
  return obs_reset_video(&ovi) == OBS_VIDEO_SUCCESS;
}

bool LoadModule(const char* rundir, const char* name) {
  char bin_path[512];
  char data_path[512];
  snprintf(bin_path, sizeof(bin_path), "%s/obs-plugins/64bit/%s.dll", rundir,
           name);
  snprintf(data_path, sizeof(data_path), "%s/data/obs-plugins/%s", rundir,
           name);
  obs_module_t* module = nullptr;
  if (obs_open_module(&module, bin_path, data_path) != MODULE_SUCCESS) {
    return false;
  }
  return obs_init_module(module);
}

// what the follow-window filter asks the capture (follow_window_filter.cpp
// QueryFrame), on the graphics thread like the filter's render
FrameFacts QueryFrame(obs_source_t* source) {
  FrameFacts frame;
  uint8_t stack[512];
  calldata_t cd;
  calldata_init_fixed(&cd, stack, sizeof(stack));
  obs_enter_graphics();
  bool called = proc_handler_call(obs_source_get_proc_handler(source),
                                  "ascent_frame_info", &cd);
  obs_leave_graphics();
  if (!called) return frame;
  frame.valid = calldata_bool(&cd, "valid");
  frame.present_ns = (uint64_t)calldata_int(&cd, "present_ns");
  int32_t x = (int32_t)calldata_int(&cd, "x");
  int32_t y = (int32_t)calldata_int(&cd, "y");
  frame.area.left = x;
  frame.area.top = y;
  frame.area.right = x + (int32_t)calldata_int(&cd, "width");
  frame.area.bottom = y + (int32_t)calldata_int(&cd, "height");
  return frame;
}

// whether the source draws a picture (not one flat colour): renders it
// through libobs at 256x256 and reads it back
bool DrawsPicture(obs_source_t* source) {
  const uint32_t width = obs_source_get_width(source);
  const uint32_t height = obs_source_get_height(source);
  if (!width || !height) return false;
  bool picture = false;
  obs_enter_graphics();
  gs_texrender_t* render = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
  gs_stagesurf_t* stage = gs_stagesurface_create(256, 256, GS_BGRA);
  if (gs_texrender_begin(render, 256, 256)) {
    vec4 clear;
    vec4_zero(&clear);
    gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
    gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
    obs_source_video_render(source);
    gs_texrender_end(render);
    gs_stage_texture(stage, gs_texrender_get_texture(render));
    uint8_t* data = nullptr;
    uint32_t linesize = 0;
    if (gs_stagesurface_map(stage, &data, &linesize)) {
      const uint32_t first = *(uint32_t*)data;
      for (uint32_t y = 0; y < 256 && !picture; y++) {
        for (uint32_t x = 0; x < 256 && !picture; x++) {
          picture = *(uint32_t*)(data + y * linesize + x * 4) != first;
        }
      }
      gs_stagesurface_unmap(stage);
    }
  }
  gs_stagesurface_destroy(stage);
  gs_texrender_destroy(render);
  obs_leave_graphics();
  return picture;
}

struct Run {
  Reason first = Reason::kUnknown;
  Reason last = Reason::kUnknown;
  bool picture = false;
  bool frame_valid = false;
  bool area_is_monitor = false;
  bool present_in_run = false;
  int game_decisions = 0;
  double first_frame_s = -1.;  // from the source's creation
};

// One follow-window pass on |monitor| for up to |seconds|: the recorder's
// monitor_capture settings, and the guard deciding about a game window that
// covers most of the monitor, in front, unchanged since the pass started (so
// any image composed after that start shows it).
Run CapturePass(HMONITOR monitor, double seconds) {
  MONITORINFO mi = {sizeof(mi)};
  GetMonitorInfo(monitor, &mi);
  Rect monitor_rect;
  monitor_rect.left = mi.rcMonitor.left;
  monitor_rect.top = mi.rcMonitor.top;
  monitor_rect.right = mi.rcMonitor.right;
  monitor_rect.bottom = mi.rcMonitor.bottom;

  Snapshot game;
  game.complete = true;
  game.target = 1;
  game.window_alive = true;
  game.foreground_is_game = true;
  game.client = monitor_rect;
  game.client.left += 16;
  game.client.top += 16;
  game.client.right -= 16;
  game.client.bottom -= 16;
  game.monitor = monitor_rect;

  SettleState settle;
  GuardInputs in;
  in.pre = in.render = game;
  in.desktop_front = true;
  const uint64_t start_ns = os_gettime_ns();
  in.pre_ns = start_ns;
  in.now_ns = start_ns;

  Run run;
  run.first = Decide(in, settle).reason;

  OBSDataAutoRelease settings = obs_data_create();
  settings::FillMonitorCaptureSettings(
      settings, settings::NormalizeHandle((long long)(intptr_t)monitor), 0,
      false, 1);
  OBSSourceAutoRelease source =
      obs_source_create_private("monitor_capture", "monitor capture", settings);
  obs_source_inc_showing(source);

  const uint64_t end_ns = start_ns + (uint64_t)(seconds * 1e9);
  while (os_gettime_ns() < end_ns) {
    os_sleep_ms(100);
    in.frame = QueryFrame(source);
    in.now_ns = os_gettime_ns();
    run.last = Decide(in, settle).reason;
    if (in.frame.valid) {
      if (!run.frame_valid) {
        run.first_frame_s = (os_gettime_ns() - start_ns) / 1e9;
      }
      run.frame_valid = true;
      run.area_is_monitor = in.frame.area == monitor_rect;
      run.present_in_run = in.frame.present_ns > start_ns &&
                           in.frame.present_ns <= in.now_ns;
    }
    if (run.last == Reason::kGame && ++run.game_decisions >= 5) break;
  }
  run.picture = DrawsPicture(source);
  // hidden, the capture frees its duplicator on the next tick (libobs shares
  // one duplicator per monitor, so the next pass would reuse a live one)
  obs_source_dec_showing(source);
  os_sleep_ms(500);
  printf("  guard: first %s, last %s; frame valid %d, area is the monitor %d, "
         "composed during the pass %d, first frame after %.1f s, draws a "
         "picture %d\n",
         ReasonName(run.first), ReasonName(run.last), run.frame_valid,
         run.area_is_monitor, run.present_in_run, run.first_frame_s,
         run.picture);
  return run;
}

void ClearLog() {
  std::lock_guard<std::mutex> lock(log_mutex);
  log_lines.clear();
}

void TestRefusedMonitor(HMONITOR monitor) {
  printf("DXGI duplicates: the DXGI path, as before\n");
  SetRefuse(Refuse::kNone);
  ClearLog();
  Run works = CapturePass(monitor, 6.0);
  CHECK(works.last == Reason::kGame);
  CHECK(works.area_is_monitor);
  CHECK(works.picture);
  CHECK(CountLines("Failed to DuplicateOutput") == 0);
  CHECK(CountLines("DXGI duplication refused") == 0);
  CHECK(CountLines("on a second device") == 0);
  CHECK(CountLines("\tmethod: DXGI") > 0);
  CHECK(CountLines("\tmethod: WGC") == 0);

  printf("DXGI refuses the render device only (a hybrid PC where the GPU "
         "driving the monitor may duplicate): DXGI on a second device\n");
  SetRefuse(Refuse::kRenderDevice);
  ClearLog();
  duplicate_output1_calls = 0;
  duplicate_output1_passed = 0;
  Run second = CapturePass(monitor, 7.0);
  PrintLines("Duplicat");
  PrintLines("second device");
  CHECK(duplicate_output1_calls >= 2);
  CHECK(duplicate_output1_passed >= 1);
  CHECK(CountLines("on a second device") == 1);
  CHECK(CountLines("copy: shared texture") == 1);
  CHECK(CountLines("Failed to DuplicateOutput") == 0);
  CHECK(CountLines("DXGI duplication refused") == 0);
  // still DXGI, so no WGC session hides the pointer, and the capture draws
  // it with its own cursor capture as before
  CHECK(CountLines("\tmethod: DXGI") > 0);
  CHECK(CountLines("\tmethod: WGC") == 0);
  CHECK(second.frame_valid);
  CHECK(second.area_is_monitor);
  CHECK(second.present_in_run);
  CHECK(second.first_frame_s >= 0. && second.first_frame_s < 1.5);
  CHECK(second.picture);
  CHECK(second.last == Reason::kGame);

  printf("the same with the CPU copy, the mode a second device on another "
         "GPU gets (forced: this PC has one GPU with monitors)\n");
  SetEnvironmentVariableA("ASCENT_DUPLICATOR_COPY", "cpu");
  ClearLog();
  duplicate_output1_passed = 0;
  Run cpu = CapturePass(monitor, 7.0);
  SetEnvironmentVariableA("ASCENT_DUPLICATOR_COPY", nullptr);
  PrintLines("second device");
  PrintLines("copy from the second device");
  CHECK(duplicate_output1_passed >= 1);
  CHECK(CountLines("copy: CPU copy") == 1);
  CHECK(CountLines("copy from the second device failed") == 0);
  CHECK(CountLines("DXGI duplication refused") == 0);
  CHECK(CountLines("\tmethod: WGC") == 0);
  CHECK(cpu.frame_valid);
  CHECK(cpu.area_is_monitor);
  CHECK(cpu.present_in_run);
  CHECK(cpu.picture);
  CHECK(cpu.last == Reason::kGame);

  printf("DXGI refuses every device with 887A0004 (ticket 1284): the second "
         "device fails too, then WGC, once\n");
  SetRefuse(Refuse::kAll);
  ClearLog();
  duplicate_output1_calls = 0;
  duplicate_output1_passed = 0;
  // long enough for the old code's 3 s retries to show
  Run refused = CapturePass(monitor, 7.0);
  PrintLines("Duplicat");
  PrintLines("duplication refused");
  PrintLines("second device");
  CHECK(duplicate_output1_calls >= 2);
  CHECK(duplicate_output1_passed == 0);
  CHECK(CountLines("second device couldn't duplicate") == 1);
  CHECK(CountLines("Failed to DuplicateOutput1 (887A0004)") == 1);
  CHECK(CountLines("DXGI duplication refused") == 1);
  CHECK(refused.picture);
  CHECK(refused.first == Reason::kCaptureMismatch);
  CHECK(refused.frame_valid);
  CHECK(refused.area_is_monitor);
  CHECK(refused.present_in_run);
  // WGC starts on the tick after the refusal, not after another 3 s retry
  CHECK(refused.first_frame_s >= 0. && refused.first_frame_s < 1.5);
  CHECK(refused.last == Reason::kGame);

  printf("the next pass on that monitor goes straight to WGC\n");
  ClearLog();
  duplicate_output1_calls = 0;
  Run again = CapturePass(monitor, 6.0);
  PrintLines("\tmethod: ");
  CHECK(duplicate_output1_calls == 0);
  CHECK(CountLines("Failed to DuplicateOutput") == 0);
  CHECK(CountLines("DXGI duplication refused") == 0);
  CHECK(CountLines("\tmethod: WGC") > 0);
  CHECK(again.area_is_monitor);
  CHECK(again.last == Reason::kGame);
  SetRefuse(Refuse::kNone);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: %s <obs rundir>\n", argv[0]);
    return 2;
  }
  // the recorder's DPI awareness (main.cpp): rects in physical px
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  base_set_log_handler(CaptureLog, nullptr);
  if (!obs_startup("en-US", nullptr, nullptr)) {
    printf("FAIL: obs_startup\n");
    return 1;
  }
  CHECK(StartVideo());
  CHECK(LoadModule(argv[1], "win-capture"));

  HMONITOR monitor = PatchDxgi();
  CHECK(monitor != NULL);
  if (monitor) {
    printf("monitor 0x%llx\n", (unsigned long long)(uintptr_t)monitor);
    TestRefusedMonitor(monitor);
  }

  obs_shutdown();
  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

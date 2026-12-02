// The "obs" hook flavour talks to OBS Studio's own, unmodified, OBS-signed
// graphics hook (OBS 33.0.3, hook 1.8.8). That only works if every name and
// every byte offset we use matches upstream's exactly: a wrong offset means
// OBS's hook reads its function addresses from the wrong place inside the
// game. These checks pin our side to upstream's literal values
// (shared/obs-hook-config/graphics-hook-info.h at tag 33.0.3) and keep our
// own flavour exactly as it was.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <atomic>

#include "hook-profile.h"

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

bool Same(const wchar_t* a, const wchar_t* b) { return wcscmp(a, b) == 0; }

std::wstring ObjectName(const wchar_t* base, DWORD id) {
  wchar_t name[64];
  if (!hook_profile_object_name(base, id, name, 64))
    return L"<overflow>";
  return name;
}

void TestLayout() {
  printf("layout\n");
  // upstream: static_assert(sizeof(struct hook_info) == 648)
  CHECK(sizeof(obs_hook_info) == 648);
  CHECK(hook_profile_obs.hook_info_size == 648);
  CHECK(hook_profile_ascent.hook_info_size == sizeof(hook_info));
  // ours inserts one bool, which pushes the offsets block (4-byte aligned)
  // and everything after it
  CHECK(sizeof(hook_info) != 648);
  // offsets of upstream's fields, computed from upstream's struct under
  // #pragma pack(8) on x64 and x86 alike
  CHECK(offsetof(obs_hook_info, window) == 12);
  CHECK(offsetof(obs_hook_info, map_id) == 40);
  CHECK(offsetof(obs_hook_info, flip) == 48);
  CHECK(offsetof(obs_hook_info, frame_interval) == 56);
  CHECK(offsetof(obs_hook_info, capture_overlay) == 66);
  CHECK(offsetof(obs_hook_info, allow_srgb_alias) == 67);
  CHECK(offsetof(obs_hook_info, offsets) == 68);
  CHECK(offsetof(obs_hook_info, reserved) == 648 - 126 * 4);
  // ours really differs where write_hook_options() says it does
  CHECK(offsetof(hook_info, ready_to_capture) == 67);
  CHECK(offsetof(hook_info, allow_srgb_alias) == 68);
  CHECK(offsetof(hook_info, offsets) == 72);
}

void TestObsNames() {
  printf("obs flavour names (upstream literals)\n");
  const hook_profile* p = &hook_profile_obs;
  CHECK(ObjectName(p->event_restart, 1234) == L"CaptureHook_Restart1234");
  CHECK(ObjectName(p->event_stop, 1234) == L"CaptureHook_Stop1234");
  CHECK(ObjectName(p->event_hook_ready, 1234) == L"CaptureHook_HookReady1234");
  CHECK(ObjectName(p->event_hook_exit, 1234) == L"CaptureHook_Exit1234");
  CHECK(ObjectName(p->event_hook_init, 1234) == L"CaptureHook_Initialize1234");
  CHECK(ObjectName(p->keepalive, 1234) == L"CaptureHook_KeepAlive1234");
  CHECK(ObjectName(p->texture_mutex1, 1234) ==
        L"CaptureHook_TextureMutex11234");
  CHECK(ObjectName(p->texture_mutex2, 1234) ==
        L"CaptureHook_TextureMutex21234");
  CHECK(ObjectName(p->shmem_hook_info, 1234) == L"CaptureHook_HookInfo1234");

  // upstream hook: SHMEM_TEXTURE "_%" PRIu64 "_%u", root window, counter
  wchar_t tex[64];
  CHECK(hook_profile_texture_map_name(p, 0x000A0B2Cull, 3, tex, 64));
  CHECK(Same(tex, L"CaptureHook_Texture_658220_3"));
  CHECK(hook_profile_texture_map_name(p, 0xFFFFFFFFull, 4294967295u, tex, 64));
  CHECK(Same(tex, L"CaptureHook_Texture_4294967295_4294967295"));

  char pipe[64];
  CHECK(hook_profile_pipe_name(p, 1234, pipe, sizeof(pipe)));
  CHECK(strcmp(pipe, "CaptureHook_Pipe1234") == 0);

  CHECK(strcmp(p->hook_dll64, "obs/graphics-hook64.dll") == 0);
  CHECK(strcmp(p->hook_dll32, "obs/graphics-hook32.dll") == 0);
  CHECK(strcmp(p->inject_helper64, "obs/inject-helper64.exe") == 0);
  CHECK(strcmp(p->inject_helper32, "obs/inject-helper32.exe") == 0);
}

void TestAscentNamesUnchanged() {
  printf("ascent flavour names (unchanged)\n");
  const hook_profile* p = &hook_profile_ascent;
  CHECK(ObjectName(p->event_restart, 7) == L"Ascent_CaptureHook_Restart7");
  CHECK(ObjectName(p->keepalive, 7) == L"Ascent_CaptureHook_KeepAlive7");
  CHECK(ObjectName(p->shmem_hook_info, 7) == L"Ascent_CaptureHook_HookInfo7");
  wchar_t tex[64];
  CHECK(hook_profile_texture_map_name(p, 658220, 1, tex, 64));
  CHECK(Same(tex, L"Ascent_CaptureHook_Texture_658220_1"));
  char pipe[64];
  CHECK(hook_profile_pipe_name(p, 7, pipe, sizeof(pipe)));
  CHECK(strcmp(pipe, "Ascent_CaptureHook_Pipe7") == 0);
  CHECK(strcmp(p->hook_dll64, "ascent-graphics-hook64.dll") == 0);
  CHECK(strcmp(p->inject_helper64, "inject-helper64.exe") == 0);
}

void TestHelperArgs() {
  printf("inject helper command lines\n");
  wchar_t cmd[512];
  // upstream's helper: argc must be 4 (exe dll anti_cheat id)
  CHECK(hook_profile_helper_args(&hook_profile_obs, L"C:\\h.exe", L"C:\\g.dll",
                                 true, 55, 99, cmd, 512));
  CHECK(Same(cmd, L"\"C:\\h.exe\" \"C:\\g.dll\" 1 55"));
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(cmd, &argc);
  CHECK(argc == 4);
  LocalFree(argv);
  CHECK(hook_profile_helper_args(&hook_profile_obs, L"C:\\h.exe", L"C:\\g.dll",
                                 false, 55, 99, cmd, 512));
  CHECK(Same(cmd, L"\"C:\\h.exe\" \"C:\\g.dll\" 0 99"));
  CHECK(hook_profile_helper_args(&hook_profile_obs, nullptr, L"C:\\g.dll",
                                 true, 55, 99, cmd, 512));
  CHECK(Same(cmd, L"\"C:\\g.dll\" 1 55"));
  // ours: today's 5-token form with the pid last
  CHECK(hook_profile_helper_args(&hook_profile_ascent, L"C:\\h.exe",
                                 L"C:\\g.dll", true, 0, 99, cmd, 512));
  CHECK(Same(cmd, L"\"C:\\h.exe\" \"C:\\g.dll\" 1 0 99"));
  CHECK(hook_profile_helper_args(&hook_profile_ascent, nullptr, L"C:\\g.dll",
                                 true, 0, 99, cmd, 512));
  CHECK(Same(cmd, L"\"C:\\g.dll\" 1 0 99"));
  // too small a buffer is refused, not truncated
  CHECK(!hook_profile_helper_args(&hook_profile_obs, L"C:\\h.exe", L"C:\\g.dll",
                                  true, 55, 99, cmd, 8));
}

void TestFlavorNames() {
  printf("flavour names\n");
  bool known = false;
  CHECK(hook_profile_from_name("obs", &known) == &hook_profile_obs && known);
  CHECK(hook_profile_from_name("ascent", &known) == &hook_profile_ascent &&
        known);
  CHECK(hook_profile_from_name("", &known) == &hook_profile_ascent && known);
  CHECK(hook_profile_from_name(nullptr, &known) == &hook_profile_ascent &&
        known);
  CHECK(hook_profile_from_name("OBS", &known) == &hook_profile_ascent &&
        !known);
}

void TestMainWindowThread() {
  printf("main window thread\n");
  DWORD self = GetCurrentProcessId();
  // our own process: no window at all
  DWORD before = hook_profile_main_window_thread(self);

  // a hidden window on this thread, a visible unowned one on another: the
  // visible one wins
  HWND hidden = CreateWindowExW(0, L"STATIC", L"hidden", WS_POPUP, 0, 0, 1, 1,
                                nullptr, nullptr, nullptr, nullptr);
  std::atomic<DWORD> other_tid{0};
  std::atomic<bool> done{false};
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::thread other([&] {
    HWND shown = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"STATIC", L"shown", WS_POPUP | WS_VISIBLE,
                                 -32000, -32000, 1, 1, nullptr, nullptr,
                                 nullptr, nullptr);
    other_tid = GetCurrentThreadId();
    SetEvent(ready);
    while (!done) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
      Sleep(5);
    }
    DestroyWindow(shown);
  });
  WaitForSingleObject(ready, 5000);

  CHECK(before == 0);
  CHECK(hidden != nullptr);
  CHECK(hook_profile_main_window_thread(self) == other_tid.load());
  CHECK(hook_profile_main_window_thread(0xFFFFFFF0u) == 0);

  done = true;
  other.join();
  DestroyWindow(hidden);
  CloseHandle(ready);

  // only the hidden window left: no visible one, so any window of the pid
  HWND hidden2 = CreateWindowExW(0, L"STATIC", L"hidden2", WS_POPUP, 0, 0, 1,
                                 1, nullptr, nullptr, nullptr, nullptr);
  CHECK(hook_profile_main_window_thread(self) == GetCurrentThreadId());
  DestroyWindow(hidden2);
}
}  // namespace

int main() {
  TestLayout();
  TestObsNames();
  TestAscentNamesUnchanged();
  TestHelperArgs();
  TestFlavorNames();
  TestMainWindowThread();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("hook_profile_test: all passed\n");
  return 0;
}

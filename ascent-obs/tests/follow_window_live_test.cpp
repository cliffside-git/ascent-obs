// Follow-window guard against real windows (s28-cheapguard): the per-frame
// read that uses the background shell-band scan (Win32Facts with the
// watcher) must see exactly what the full enumeration sees when another
// program's window covers the game, moves off and back, when the game loses
// the foreground (alt-tab) and when it is hidden. rec135: rule 1 against
// real windows: an always-on-top window over the game is an overlay, a
// normal-band one left over it is a departure cover. The covering window comes
// from a second copy of this test (its own pid), since a window of the
// game's own pid is never an occluder.
// Built and run against a local OBS build by scripts/run_tests.ps1. It opens
// small windows on the primary monitor for a few seconds.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "obs_control/scene/follow_window_win32.h"

#pragma comment(lib, "gdi32.lib")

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

using follow_window::Probe;
using follow_window::Win32Facts;

const wchar_t kGameClass[] = L"FwLiveTestGame";
const wchar_t kCoverClass[] = L"FwLiveTestCover";

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_CLOSE) {
    DestroyWindow(h);
    return 0;
  }
  if (m == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  if (m == WM_PAINT) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    FillRect(dc, &ps.rcPaint, (HBRUSH)GetStockObject(GRAY_BRUSH));
    EndPaint(h, &ps);
    return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

void Register(const wchar_t* name) {
  WNDCLASSW wc = {};
  wc.lpfnWndProc = Proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = name;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  RegisterClassW(&wc);
}

void Pump(DWORD ms) {
  DWORD end = GetTickCount() + ms;
  do {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    Sleep(5);
  } while ((int)(end - GetTickCount()) > 0);
}

// the cover process: one tool window at the given rect, always on top
// unless |normal|, for at most 30 s or until closed. A normal one is put at
// the top of the normal band without taking the foreground: a window the
// player left over the game
int RunCover(int x, int y, int w, int h, bool normal) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  Register(kCoverClass);
  HWND cover = CreateWindowExW(
      WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (normal ? 0 : WS_EX_TOPMOST),
      kCoverClass, L"cover", WS_POPUP, x, y, w, h, nullptr, nullptr,
      GetModuleHandleW(nullptr), nullptr);
  if (!cover) {
    return 2;
  }
  SetWindowPos(cover, normal ? HWND_TOP : HWND_TOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  SetTimer(cover, 1, 30000, nullptr);
  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_TIMER) {
      DestroyWindow(cover);
      continue;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}

struct Cover {
  PROCESS_INFORMATION pi = {};
  HWND hwnd = nullptr;
};

bool StartCover(int x, int y, int w, int h, Cover* c, bool normal = false) {
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  wchar_t cmd[MAX_PATH + 64];
  swprintf_s(cmd, L"\"%s\" --cover %d %d %d %d %d", exe, x, y, w, h,
             normal ? 1 : 0);
  STARTUPINFOW si = {sizeof(si)};
  if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr,
                      nullptr, &si, &c->pi)) {
    return false;
  }
  for (int i = 0; i < 200 && !c->hwnd; i++) {
    HWND found = nullptr;
    while ((found = FindWindowExW(nullptr, found, kCoverClass, nullptr))) {
      DWORD pid = 0;
      GetWindowThreadProcessId(found, &pid);
      if (pid == c->pi.dwProcessId && IsWindowVisible(found)) {
        c->hwnd = found;
        break;
      }
    }
    if (!c->hwnd) {
      Pump(10);
    }
  }
  return c->hwnd != nullptr;
}

void StopCover(Cover* c) {
  if (c->pi.hProcess) {
    if (c->hwnd) {
      PostMessageW(c->hwnd, WM_CLOSE, 0, 0);
    }
    if (WaitForSingleObject(c->pi.hProcess, 3000) != WAIT_OBJECT_0) {
      TerminateProcess(c->pi.hProcess, 1);
    }
    CloseHandle(c->pi.hProcess);
    CloseHandle(c->pi.hThread);
  }
  *c = Cover();
}

// one read through the cache and one full enumeration, right after each
// other; prints both
struct Pair {
  Probe cached;
  Probe full;
};

Pair ReadBoth(Win32Facts& cached, Win32Facts& full) {
  Pair p;
  p.cached = cached.Read(false);
  p.full = full.Read(false);
  printf("  cached: complete %d alive %d in front %d tabbed out %d (cover pid "
         "%u, overlays %u, walked %u, full_scan %d, candidates %u); full: "
         "complete %d alive %d in front %d tabbed out %d (cover pid %u, "
         "overlays %u, enumerated %u)\n",
         p.cached.snap.complete, p.cached.snap.window_alive,
         p.cached.foreground_is_game, p.cached.snap.tabbed_out,
         p.cached.cover_pid, p.cached.overlays, p.cached.walked,
         p.cached.full_scan, p.cached.candidates, p.full.snap.complete,
         p.full.snap.window_alive, p.full.foreground_is_game,
         p.full.snap.tabbed_out, p.full.cover_pid, p.full.overlays,
         p.full.enumerated);
  return p;
}

bool Same(const Pair& p) {
  return p.cached.snap.complete == p.full.snap.complete &&
         p.cached.snap.window_alive == p.full.snap.window_alive &&
         p.cached.foreground_is_game == p.full.foreground_is_game &&
         p.cached.snap.tabbed_out == p.full.snap.tabbed_out &&
         p.cached.snap.covers == p.full.snap.covers;
}

bool GameInFront() {
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

// rule 1 against Windows: in front nothing above the game is read and it is
// never tabbed out; behind, the cover |c| decides as IsDepartureCover says
void CheckRule1(const Pair& p, const Cover& c, bool cover_is_departure) {
  if (p.cached.foreground_is_game) {
    printf("  the game is in front: nothing read above it\n");
    CHECK(!p.cached.snap.tabbed_out);
    CHECK(p.cached.walked == 0);
    return;
  }
  if (cover_is_departure || GetForegroundWindow() == c.hwnd) {
    printf("  behind: the cover makes it tabbed out\n");
    CHECK(p.cached.snap.tabbed_out);
    return;
  }
  // an overlay cover: tabbed out only through whatever else is in front
  printf("  behind: the overlay cover is %s\n",
         p.cached.snap.tabbed_out && p.cached.cover_pid == c.pi.dwProcessId
             ? "WRONGLY the cover"
             : "not the cover");
  CHECK(!(p.cached.snap.tabbed_out && p.cached.cover_pid == c.pi.dwProcessId));
}

void TestLive() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  Register(kGameClass);
  POINT origin = {0, 0};
  HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi = {sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  const int gx = mi.rcMonitor.left + 200, gy = mi.rcMonitor.top + 200;
  const int gw = 480, gh = 320;
  HWND game = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kGameClass,
                              L"game", WS_POPUP | WS_VISIBLE, gx, gy, gw, gh,
                              nullptr, nullptr, GetModuleHandleW(nullptr),
                              nullptr);
  CHECK(game != nullptr);
  if (!game) {
    return;
  }
  SetForegroundWindow(game);
  Pump(200);
  const int64_t monitor = (int64_t)(intptr_t)mon;
  Win32Facts cached((uint64_t)(uintptr_t)game, monitor, true);
  Win32Facts full((uint64_t)(uintptr_t)game, monitor, false);
  printf("  the test game is %s\n",
         GameInFront() ? "in front" : "behind (Windows refused the "
                                      "foreground): checks follow what is");

  printf("the background scan runs\n");
  CHECK(cached.WaitForBandScan(3000));
  Pair p = ReadBoth(cached, full);
  CHECK(p.cached.snap.complete);
  CHECK(Same(p));

  printf("an always-on-top window of another program opens over the game "
         "(an overlay)\n");
  Cover cover;
  CHECK(StartCover(gx + 100, gy + 80, 200, 120, &cover));
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  CheckRule1(p, cover, false);

  printf("window moves: the cover moves off the game, then back\n");
  SetWindowPos(cover.hwnd, nullptr, gx + gw + 300, gy, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  SetWindowPos(cover.hwnd, nullptr, gx + 40, gy + 40, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  CheckRule1(p, cover, false);
  printf("the game moves under the cover and away again\n");
  SetWindowPos(game, nullptr, gx + gw + 600, gy, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  SetWindowPos(game, nullptr, gx, gy, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));

  printf("alt-tab: the cover's program takes the foreground\n");
  // the foreground lock may refuse a background test; the check is that
  // both reads agree with what Windows says either way
  INPUT alt[2] = {};
  alt[0].type = alt[1].type = INPUT_KEYBOARD;
  alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
  alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(1, &alt[0], sizeof(INPUT));
  SetForegroundWindow(cover.hwnd);
  SendInput(1, &alt[1], sizeof(INPUT));
  Pump(100);
  const bool fg_is_us = GameInFront();
  printf("  foreground is %s\n",
         fg_is_us ? "still the game" : "another program");
  p = ReadBoth(cached, full);
  CHECK(p.cached.foreground_is_game == fg_is_us);
  CHECK(Same(p));
  CheckRule1(p, cover, false);

  printf("the game is hidden (minimized to nothing): not drawable\n");
  ShowWindow(game, SW_HIDE);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  CHECK(!p.cached.snap.window_alive);
  ShowWindow(game, SW_SHOWNOACTIVATE);
  Pump(50);

  printf("a cover that closes: both reads agree\n");
  StopCover(&cover);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));

  printf("a window the player left over a normal (not topmost) game: a "
         "departure cover whenever the game is not in front\n");
  SetWindowPos(game, HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  Pump(50);
  Cover left;
  CHECK(StartCover(gx + 60, gy + 60, 150, 100, &left, true));
  CHECK((GetWindowLongW(left.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0);
  Pump(50);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  CheckRule1(p, left, true);
  if (!p.cached.foreground_is_game) {
    CHECK(p.cached.cover_pid == left.pi.dwProcessId);
    CHECK(!p.cached.cover_topmost && !p.cached.cover_shell_band);
  }
  StopCover(&left);

  printf("always on top: a topmost window from another program over a "
         "normal (not topmost) game\n");
  Cover top;
  CHECK(StartCover(gx + 60, gy + 60, 150, 100, &top));
  CHECK((GetWindowLongW(top.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
  p = ReadBoth(cached, full);
  CHECK(Same(p));
  CheckRule1(p, top, false);
  if (!p.cached.foreground_is_game && p.cached.snap.complete) {
    printf("  the per-probe enumeration stopped at the game: %u of %u "
           "windows\n",
           p.cached.enumerated, p.full.enumerated);
    CHECK(!p.cached.full_scan);
  }
  StopCover(&top);

  DestroyWindow(game);
  Pump(50);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 6 && strcmp(argv[1], "--cover") == 0) {
    return RunCover(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]),
                    atoi(argv[5]), argc >= 7 && atoi(argv[6]) != 0);
  }
  TestLive();
  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

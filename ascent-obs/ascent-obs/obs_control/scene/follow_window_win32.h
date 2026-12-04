#ifndef ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_WIN32_H_
#define ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_WIN32_H_

// The thin Win32 layer of follow-window mode: reads the facts the pure guard
// (follow_window_guard.h) decides on. Every read runs in the per-monitor-v2
// DPI context, so rects are physical pixels like the duplicated texture.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "obs_control/scene/follow_window_guard.h"

namespace follow_window {

// One complete read of the followed window's facts, plus what the log and
// the cost summary need.
struct Probe {
  Snapshot snap;
  bool adopted = false;  // switched to another window of the game's pid
  // rule 1, for the log: the game's pid is in front, and whether any window
  // is (Windows has none for a moment while focus moves)
  bool foreground_is_game = false;
  bool foreground_exists = false;
  // the window that made it tabbed out (snap.tabbed_out with a window)
  uint32_t cover_pid = 0;
  std::string cover_class;
  Rect cover_rect;
  bool cover_is_foreground = false;
  bool cover_topmost = false;
  bool cover_shell_band = false;
  bool cover_switcher = false;  // IsTaskSwitcherUi
  // windows over the game that did not make it tabbed out (always-on-top or
  // shell-band overlays, toasts), up to the cover
  uint32_t overlays = 0;
  const char* unknown_why = nullptr;  // set when !snap.complete
  uint32_t unknown_error = 0;         // GetLastError() for unknown_why
  uint32_t walked = 0;    // windows looked at above the game
  uint32_t listed = 0;      // windows in the normal z-order list
  uint32_t enumerated = 0;  // top-level windows from FindWindowExW
  uint32_t shell_band = 0;  // of those, outside the list (shell bands)
  uint32_t walks = 0;       // walks of the normal list (1 + retries)
  // s28-cheapguard: false when the shell bands came from the background
  // scan's cache (BandCandidates), true for a full enumeration in the probe
  bool full_scan = true;
  uint32_t candidates = 0;  // cached shell-band windows checked
  uint64_t walk_ns = 0;   // cost of the occlusion walk
  uint64_t total_ns = 0;  // cost of the whole probe
};

// Background shell-band scans and the WinEvent hooks that keep them honest
// (follow_window_win32.cpp).
class BandWatcher;

// the file name of |pid|'s image ("Discord.exe"), "?" when it can't be read;
// for the log only (it opens the process)
std::string ExeName(uint32_t pid);

class Win32Facts {
public:
  // |monitor_handle|: sign-extended (settings::NormalizeHandle).
  // |watch_bands|: start the background shell-band scans (the recorder);
  // false keeps the full enumeration in every probe.
  Win32Facts(uint64_t hwnd, int64_t monitor_handle, bool watch_bands = true);
  ~Win32Facts();
  Win32Facts(const Win32Facts&) = delete;
  Win32Facts& operator=(const Win32Facts&) = delete;

  // tests: wait until the background scan has run once (false on timeout
  // or when there is no watcher)
  bool WaitForBandScan(uint32_t timeout_ms);

  uint32_t game_pid() const { return game_pid_; }
  uint64_t target() const { return target_; }

  // rules 1, 2, 3, 7 and the client rect. |may_adopt|: the read before
  // acquire may switch to the game's foreground window when the target is
  // gone or draws nothing (rule 7); the read at render never switches, it
  // reports the target as gone instead.
  Probe Read(bool may_adopt);

  // the HMONITOR every read asks Windows about, as its 64 pointer bits
  uint64_t monitor_bits() const;

private:
  // the exe of |pid|, remembered (a CoreWindow over the game is asked for
  // every probe while it is there)
  std::string ExeOf(uint32_t pid);

  uint64_t target_;
  uint32_t game_pid_;
  int64_t monitor_handle_;
  std::unique_ptr<BandWatcher> watcher_;
  std::vector<std::pair<uint32_t, std::string>> exes_;
};

}  // namespace follow_window

#endif  // ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_WIN32_H_

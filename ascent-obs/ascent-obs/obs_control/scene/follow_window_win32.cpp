#include "obs_control/scene/follow_window_win32.h"

#include <windows.h>
#include <dwmapi.h>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>
#include <chrono>
#include <util/base.h>
#include <util/platform.h>

#pragma comment(lib, "dwmapi.lib")

namespace follow_window {

namespace {

// same cap as the desktop's walk (OCCLUSION_WALK_LIMIT)
const uint32_t kWalkLimit = 4096;
// cap on the whole top-level list and the FindWindowExW enumeration
const size_t kListLimit = 16384;
// more walks of the normal list while a window looks outside it
const int kListRetries = 2;

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

static_assert(kLwaAlpha == LWA_ALPHA, "follow_window_guard.h kLwaAlpha");

// SetThreadDpiAwarenessContext exists from Windows 10 1607; load it so the
// recorder still starts where it doesn't
typedef HANDLE(WINAPI* SetThreadDpiAwarenessContextFn)(HANDLE);

SetThreadDpiAwarenessContextFn DpiFn() {
  static SetThreadDpiAwarenessContextFn fn =
      (SetThreadDpiAwarenessContextFn)GetProcAddress(
          GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
  return fn;
}

// per-monitor-v2 for the scope, previous context restored after
class DpiScope {
public:
  DpiScope() {
    auto fn = DpiFn();
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    previous_ = fn ? fn((HANDLE)(LONG_PTR)-4) : nullptr;
  }
  ~DpiScope() {
    auto fn = DpiFn();
    if (fn && previous_) {
      fn(previous_);
    }
  }

private:
  HANDLE previous_;
};

uint32_t PidOf(HWND hwnd) {
  DWORD pid = 0;
  if (hwnd) {
    GetWindowThreadProcessId(hwnd, &pid);
  }
  return pid;
}

bool Cloaked(HWND hwnd) {
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked,
                                         sizeof(cloaked))) &&
         cloaked != 0;
}

// the window's client area shows its own pixels: visible, not minimized,
// not cloaked (a cloaked window keeps its rect but DWM draws nothing)
bool Drawable(HWND hwnd) {
  return hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd) && !Cloaked(hwnd);
}

Rect ClientRect(HWND hwnd) {
  Rect r;
  RECT client;
  POINT origin = {0, 0};
  if (!hwnd || !GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin)) {
    return r;
  }
  r.left = origin.x;
  r.top = origin.y;
  r.right = origin.x + client.right;
  r.bottom = origin.y + client.bottom;
  return r;
}

// a shell-band window's mask rect: GetWindowRect, joined with the DWM frame
// bounds when they read. A toast's DWM bounds change during its slide-in
// while GetWindowRect covered every toast pixel (w10w-toast probe)
bool ShellBandRect(HWND hwnd, Rect* r) {
  RECT wr;
  if (!GetWindowRect(hwnd, &wr)) {
    return false;
  }
  r->left = wr.left;
  r->top = wr.top;
  r->right = wr.right;
  r->bottom = wr.bottom;
  RECT bounds;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
                                      &bounds, sizeof(bounds))) &&
      bounds.right > bounds.left && bounds.bottom > bounds.top) {
    r->left = bounds.left < r->left ? bounds.left : r->left;
    r->top = bounds.top < r->top ? bounds.top : r->top;
    r->right = bounds.right > r->right ? bounds.right : r->right;
    r->bottom = bounds.bottom > r->bottom ? bounds.bottom : r->bottom;
  }
  return true;
}

// |*dwm|: the rect is DWM's extended frame bounds (else GetWindowRect's)
bool FrameRect(HWND hwnd, Rect* r, bool* dwm) {
  RECT bounds;
  *dwm = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
                                         &bounds, sizeof(bounds)));
  if (*dwm || GetWindowRect(hwnd, &bounds)) {
    r->left = bounds.left;
    r->top = bounds.top;
    r->right = bounds.right;
    r->bottom = bounds.bottom;
    return true;
  }
  return false;
}

// GetDpiForMonitor (shcore, Windows 8.1+), loaded so the recorder still
// starts where it doesn't exist
typedef HRESULT(WINAPI* GetDpiForMonitorFn)(HMONITOR, int, UINT*, UINT*);

// the monitor's effective DPI; 0 when it can't be read
uint32_t MonitorDpi(HMONITOR monitor) {
  static GetDpiForMonitorFn fn = [] {
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    return shcore ? (GetDpiForMonitorFn)GetProcAddress(shcore,
                                                        "GetDpiForMonitor")
                  : nullptr;
  }();
  UINT x = 0;
  UINT y = 0;
  // MDT_EFFECTIVE_DPI = 0
  if (!fn || FAILED(fn(monitor, 0, &x, &y))) {
    return 0;
  }
  return x;
}

enum class ReadResult { kSkip, kFacts, kFailed };

// Facts for one window above the game. Cheap facts first: a window that is
// invisible or doesn't overlap is not an occluder whatever the rest says, so
// the rest is read only for windows that could be one. A visible window
// whose rect can't be read is kFailed (unknown), unless it is gone. |area|
// is the client rect grown by the mask margin (OcclusionArea). A
// |shell_band| window (outside the normal z-order list) is masked by
// ShellBandRect.
ReadResult ReadFacts(HWND hwnd, const Rect& area, bool shell_band,
                     const Rect& monitor, int32_t margin, WindowFacts* f) {
  f->visible = IsWindowVisible(hwnd) != FALSE;
  if (!f->visible) {
    return ReadResult::kSkip;
  }
  bool rect_ok = false;
  if (shell_band) {
    rect_ok = ShellBandRect(hwnd, &f->rect);
    f->dwm_bounds = rect_ok;
    if (rect_ok) {
      f->rect = SnapToMonitorEdges(f->rect, monitor, 2 * margin);
    }
  } else {
    rect_ok = FrameRect(hwnd, &f->rect, &f->dwm_bounds);
  }
  if (!rect_ok) {
    return IsWindow(hwnd) ? ReadResult::kFailed : ReadResult::kSkip;
  }
  if (!Overlaps(f->rect, area)) {
    return ReadResult::kSkip;
  }
  f->pid = PidOf(hwnd);
  // failed reads below count as "draws" (not cloaked, not click-through,
  // not excluded, not zero alpha), so a failure can only make a window an
  // occluder
  f->cloaked = Cloaked(hwnd);
  f->minimized = IsIconic(hwnd) != FALSE;
  const LONG ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
  f->click_through = (ex_style & WS_EX_TRANSPARENT) != 0;
  f->topmost = (ex_style & WS_EX_TOPMOST) != 0;
  if ((ex_style & WS_EX_LAYERED) != 0) {
    // fails for an UpdateLayeredWindow window: opacity unknown, it draws
    BYTE alpha = 255;
    DWORD flags = 0;
    const bool read_ok =
        GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) != FALSE;
    f->zero_alpha = ZeroAlpha(read_ok, alpha, flags);
  }
  DWORD affinity = 0;
  f->excluded_from_capture = GetWindowDisplayAffinity(hwnd, &affinity) &&
                             affinity == WDA_EXCLUDEFROMCAPTURE;
  return ReadResult::kFacts;
}

// every top-level window FindWindowExW returns, in its order. Leaves
// |*complete| false with the reason when it stops short
void EnumerateTopLevel(std::vector<uint64_t>* enumerated, bool* complete,
                       const char** why, uint32_t* error_out) {
  HWND prev = nullptr;
  while (true) {
    SetLastError(ERROR_SUCCESS);
    HWND next = FindWindowExW(nullptr, prev, nullptr, nullptr);
    if (!next) {
      // the end leaves no error; a |prev| destroyed since the last call
      // gives ERROR_INVALID_WINDOW_HANDLE and stops short (Codex): the
      // windows after it were never seen, so unknown
      DWORD error = GetLastError();
      if (error != ERROR_SUCCESS) {
        *complete = false;
        *why = "top-level enumeration broke off";
        *error_out = error;
      }
      return;
    }
    if (enumerated->size() > kListLimit) {
      *complete = false;
      *why = "top-level enumeration over the limit";
      return;
    }
    enumerated->push_back((uint64_t)(uintptr_t)next);
    prev = next;
  }
}

// the normal z-order list, top to bottom; false when it didn't finish
bool WalkTopList(std::vector<uint64_t>* listed) {
  SetLastError(ERROR_SUCCESS);
  HWND w = GetTopWindow(nullptr);
  while (w) {
    if (listed->size() > kListLimit) {
      return false;
    }
    listed->push_back((uint64_t)(uintptr_t)w);
    SetLastError(ERROR_SUCCESS);
    w = GetWindow(w, GW_HWNDNEXT);
  }
  return GetLastError() == ERROR_SUCCESS;
}

std::string ClassOf(HWND hwnd) {
  char name[256] = {0};
  int n = GetClassNameA(hwnd, name, (int)sizeof(name));
  return std::string(name, n > 0 ? (size_t)n : 0);
}

}  // namespace

std::string ExeName(uint32_t pid) {
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) {
    return "?";
  }
  wchar_t path[MAX_PATH] = {0};
  DWORD size = MAX_PATH;
  const bool ok = QueryFullProcessImageNameW(process, 0, path, &size) != FALSE;
  CloseHandle(process);
  if (!ok) {
    return "?";
  }
  const wchar_t* name = path;
  for (const wchar_t* c = path; *c; c++) {
    if (*c == L'\\' || *c == L'/') {
      name = c + 1;
    }
  }
  char utf8[MAX_PATH * 3] = {0};
  int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, (int)sizeof(utf8),
                              nullptr, nullptr);
  return n > 0 ? std::string(utf8) : std::string("?");
}

namespace {
// the handle Windows gave 64-bit code: sign-extended from its 32 bits
HMONITOR ToHmonitor(int64_t monitor_handle) {
  return (HMONITOR)(intptr_t)(int32_t)monitor_handle;
}
}  // namespace

// s28-cheapguard: one background thread per followed window runs the
// shell-band scan (top-level enumeration + normal list walk) every
// kBandScanMs and pumps WinEvent hooks; each event that names a top-level
// window (created, shown, uncloaked, foreground) adds it to
// the windows the per-frame read checks until a scan that began after the
// event has run. A scan older than kBandMaxAgeNs, hooks that didn't install,
// or too many named windows make the read do the full scan itself.
// Moves and z-order changes need no event: the windows above the game are
// walked every frame, a cached shell-band window is checked (rect, shown,
// cloaked) every frame wherever it is, and the game's own rect is read per
// frame. Only a window that didn't exist at the last scan is new to the
// cache, and creating, showing or uncloaking it names it. (No
// EVENT_OBJECT_LOCATIONCHANGE hook: it fires for every cursor move.)
const UINT kBandScanMs = 250;
const uint64_t kBandMaxAgeNs = 1000ull * 1000 * 1000;

class BandWatcher {
public:
  BandWatcher() : thread_([this] { Run(); }) {
    std::unique_lock<std::mutex> lock(mutex_);
    ready_.wait(lock, [this] { return thread_id_ != 0; });
  }
  ~BandWatcher() {
    PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    thread_.join();
  }
  BandWatcher(const BandWatcher&) = delete;
  BandWatcher& operator=(const BandWatcher&) = delete;

  bool Candidates(uint64_t game, uint64_t now_ns, std::vector<uint64_t>* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    return BandCandidates(hooks_, overflow_gen_ != 0, scan_, named_, now_ns,
                          kBandMaxAgeNs, game, out);
  }

  bool WaitForScan(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    return ready_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                           [this] { return scan_.valid && hooks_; });
  }

private:
  static thread_local BandWatcher* current_;

  static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD event, HWND hwnd,
                               LONG object, LONG child, DWORD, DWORD) {
    BandWatcher* self = current_;
    if (!self || !hwnd || object != OBJID_WINDOW || child != CHILDID_SELF ||
        event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE) {
      return;
    }
    // top-level windows only (message-only windows have another parent)
    if (GetAncestor(hwnd, GA_PARENT) != GetDesktopWindow()) {
      return;
    }
    std::lock_guard<std::mutex> lock(self->mutex_);
    uint64_t gen = ++self->gen_;
    if (!NoteEventWindow(&self->named_, (uint64_t)(uintptr_t)hwnd, gen)) {
      self->overflow_gen_ = gen;
    }
  }

  void Scan() {
    BandScan scan;
    scan.started_ns = os_gettime_ns();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      scan.started_gen = gen_;
    }
    std::vector<uint64_t> listed;
    std::vector<uint64_t> enumerated;
    bool complete = WalkTopList(&listed);
    const char* why = nullptr;
    uint32_t error = 0;
    if (complete) {
      EnumerateTopLevel(&enumerated, &complete, &why, &error);
    }
    scan.valid = complete;
    if (complete) {
      scan.band = ShellBandWindows(enumerated, listed, 0);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!complete) {
      // keep the windows named since the last good scan; the stale scan
      // ages out into the full scan
      return;
    }
    scan_ = scan;
    PruneEventWindows(&named_, scan.started_gen);
    if (overflow_gen_ != 0 && overflow_gen_ <= scan.started_gen) {
      overflow_gen_ = 0;
    }
    ready_.notify_all();
  }

  void Run() {
    current_ = this;
    MSG msg;
    // the thread's message queue, before anyone posts WM_QUIT to it
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    const DWORD flags = WINEVENT_OUTOFCONTEXT;
    HWINEVENTHOOK hooks[] = {
        SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER, nullptr,
                        OnEvent, 0, 0, flags),
        SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr,
                        OnEvent, 0, 0, flags),
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                        nullptr, OnEvent, 0, 0, flags),
    };
    bool all = true;
    for (HWINEVENTHOOK h : hooks) {
      all = all && h != nullptr;
    }
    UINT_PTR timer = SetTimer(nullptr, 0, kBandScanMs, nullptr);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      hooks_ = all && timer != 0;
      thread_id_ = GetCurrentThreadId();
    }
    ready_.notify_all();
    if (!hooks_) {
      blog(LOG_WARNING,
           "follow-window: WinEvent hooks or timer failed (%lu); every probe "
           "enumerates the shell bands",
           GetLastError());
    } else {
      Scan();
    }
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      if (msg.message == WM_TIMER && msg.hwnd == nullptr) {
        if (hooks_) {
          Scan();
        }
        continue;
      }
      DispatchMessageW(&msg);
    }
    if (timer) {
      KillTimer(nullptr, timer);
    }
    for (HWINEVENTHOOK h : hooks) {
      if (h) {
        UnhookWinEvent(h);
      }
    }
    current_ = nullptr;
  }

  std::mutex mutex_;
  std::condition_variable ready_;
  DWORD thread_id_ = 0;
  bool hooks_ = false;
  uint64_t gen_ = 0;
  uint64_t overflow_gen_ = 0;
  BandScan scan_;
  std::vector<EventWindow> named_;
  std::thread thread_;
};

thread_local BandWatcher* BandWatcher::current_ = nullptr;

Win32Facts::Win32Facts(uint64_t hwnd, int64_t monitor_handle,
                       bool watch_bands)
    : target_(hwnd), game_pid_(0), monitor_handle_(monitor_handle) {
  HWND h = (HWND)(uintptr_t)hwnd;
  if (IsWindow(h)) {
    game_pid_ = PidOf(h);
  }
  if (watch_bands) {
    watcher_.reset(new BandWatcher());
  }
}

Win32Facts::~Win32Facts() = default;

bool Win32Facts::WaitForBandScan(uint32_t timeout_ms) {
  return watcher_ && watcher_->WaitForScan(timeout_ms);
}

uint64_t Win32Facts::monitor_bits() const {
  return (uint64_t)(uintptr_t)ToHmonitor(monitor_handle_);
}

std::string Win32Facts::ExeOf(uint32_t pid) {
  for (const auto& e : exes_) {
    if (e.first == pid) {
      return e.second;
    }
  }
  if (exes_.size() >= 32) {
    exes_.clear();
  }
  exes_.emplace_back(pid, ExeName(pid));
  return exes_.back().second;
}

Probe Win32Facts::Read(bool may_adopt) {
  uint64_t start = os_gettime_ns();
  DpiScope dpi;
  Probe p;
  Snapshot& s = p.snap;
  s.complete = true;

  HWND foreground = GetForegroundWindow();
  uint32_t foreground_pid = PidOf(foreground);

  // rule 7
  TargetFacts tf;
  tf.target = target_;
  HWND current = (HWND)(uintptr_t)target_;
  tf.target_alive = target_ != 0 && game_pid_ != 0 && IsWindow(current) &&
                    PidOf(current) == game_pid_;
  tf.target_drawable = tf.target_alive && Drawable(current);
  tf.game_pid = game_pid_;
  tf.foreground = (uint64_t)(uintptr_t)foreground;
  tf.foreground_pid = foreground_pid;
  tf.foreground_drawable = Drawable(foreground);
  TargetResolution res = ResolveTarget(tf);
  if (res.adopted && may_adopt) {
    target_ = res.target;
    p.adopted = true;
  }
  s.target = target_;
  s.window_alive = !res.gone && res.target == target_;
  // the card's text only (cardlabel): the window we lost is there, minimized
  s.target_minimized =
      !s.window_alive && tf.target_alive && IsIconic(current) != FALSE;

  // rule 1: whether the game's pid is in front, and whether any window is
  p.foreground_is_game = foreground && game_pid_ != 0 &&
                         foreground_pid == game_pid_;
  p.foreground_exists = foreground != nullptr;

  // rule 3: the monitor
  MONITORINFO mi;
  mi.cbSize = sizeof(mi);
  HMONITOR monitor = ToHmonitor(monitor_handle_);
  if (GetMonitorInfoW(monitor, &mi)) {
    s.monitor.left = mi.rcMonitor.left;
    s.monitor.top = mi.rcMonitor.top;
    s.monitor.right = mi.rcMonitor.right;
    s.monitor.bottom = mi.rcMonitor.bottom;
  } else {
    s.complete = false;
    p.unknown_why = "monitor read failed";
    p.unknown_error = GetLastError();
  }
  // rule 1: the cover margin for this monitor's DPI. Unknown DPI is an
  // unfinished read (BRB), like a failed monitor read
  s.margin = MarginPx(MonitorDpi(monitor));
  if (s.margin < 0 && s.complete) {
    s.complete = false;
    p.unknown_why = "monitor DPI read failed";
    p.unknown_error = GetLastError();
  }

  if (s.window_alive) {
    HWND game = (HWND)(uintptr_t)target_;
    s.client = ClientRect(game);

    // rule 1 (rec135): walk the windows above the game, nearest first,
    // until one makes it tabbed out: the task-switching UI always, and
    // while the game is not in front a departure cover (IsDepartureCover).
    // Overlays and toasts over a game in front show in the video. A walk
    // that doesn't reach the top (limit, a window gone mid-walk, a failed
    // read) is unknown, never "uncovered".
    FrontFacts front;
    front.foreground_is_game = p.foreground_is_game;
    const Rect area = OcclusionArea(s.client, s.margin, s.monitor);
    uint64_t walk_start = os_gettime_ns();
    // one window: false when the read failed (unknown) or the walk can stop
    // (a window made it tabbed out, whatever else is above)
    auto consider = [&](HWND hwnd, bool shell_band) {
      WindowFacts f;
      ReadResult r =
          ReadFacts(hwnd, area, shell_band, s.monitor, s.margin, &f);
      if (r == ReadResult::kFailed) {
        s.complete = false;
        p.unknown_why = shell_band ? "a shell-band window could not be read"
                                   : "a window above could not be read";
        p.unknown_error = GetLastError();
        return false;
      }
      if (r != ReadResult::kFacts || !IsOccluder(game_pid_, area, f)) {
        return true;
      }
      const bool is_foreground = foreground != nullptr && hwnd == foreground;
      std::string cls = ClassOf(hwnd);
      const bool switcher = IsTaskSwitcherUi(
          cls, cls == "Windows.UI.Core.CoreWindow" ? ExeOf(f.pid) : "");
      const bool departure =
          !p.foreground_is_game && IsDepartureCover(f, is_foreground, shell_band);
      if (!switcher && !departure) {
        p.overlays++;
        return true;
      }
      (switcher ? front.switcher_cover : front.departure_cover) = true;
      s.covers.push_back(f.rect);
      p.cover_pid = f.pid;
      p.cover_class = std::move(cls);
      p.cover_switcher = switcher;
      p.cover_rect = f.rect;
      p.cover_is_foreground = is_foreground;
      p.cover_topmost = f.topmost;
      p.cover_shell_band = shell_band;
      return false;
    };

    // the normal band: the windows above the game, nearest first
    SetLastError(ERROR_SUCCESS);
    HWND above = GetWindow(game, GW_HWNDPREV);
    bool stopped = false;
    while (above) {
      if (++p.walked > kWalkLimit) {
        s.complete = false;
        p.unknown_why = "z-order walk over the limit";
        break;
      }
      if (!consider(above, false)) {
        stopped = true;
        break;
      }
      SetLastError(ERROR_SUCCESS);
      above = GetWindow(above, GW_HWNDPREV);
    }
    if (!above && s.complete) {
      DWORD error = GetLastError();
      if (error != ERROR_SUCCESS) {
        s.complete = false;
        p.unknown_why = "z-order walk broke off";
        p.unknown_error = error;
      }
    }

    // rule 2, shell bands (PROTOCOL 17:10): toasts, Start and Action Center
    // are top-level windows outside the GetTopWindow/GW_HWNDNEXT list (and
    // EnumWindows), in bands above every normal window. Every top-level
    // window FindWindowExW returns that the list doesn't hold counts as
    // above the game.
    // the normal list, top to bottom; false when it didn't finish (unknown)
    auto walk_list = [&](std::vector<uint64_t>* listed) {
      SetLastError(ERROR_SUCCESS);
      HWND w = GetTopWindow(nullptr);
      while (w) {
        if (listed->size() > kListLimit) {
          s.complete = false;
          p.unknown_why = "z-order list over the limit";
          return false;
        }
        listed->push_back((uint64_t)(uintptr_t)w);
        SetLastError(ERROR_SUCCESS);
        w = GetWindow(w, GW_HWNDNEXT);
      }
      DWORD error = GetLastError();
      if (error != ERROR_SUCCESS) {
        s.complete = false;
        p.unknown_why = "z-order list broke off";
        p.unknown_error = error;
        return false;
      }
      return true;
    };
    if (s.complete && !stopped) {
      const uint64_t game_bits = (uint64_t)(uintptr_t)game;
      // a window reordered behind the game during a walk is missing from
      // that walk only. Before a window outside the list counts, walk the
      // list again (up to 2 more times) and keep only windows every walk
      // missed. Only windows that would cover the game (or can't be read)
      // need it, so most probes walk once.
      std::vector<std::vector<uint64_t>> walks;
      std::vector<uint64_t> covering;
      // the shell-band windows that would cover the game (or can't be read)
      auto check_band = [&](const std::vector<uint64_t>& band) {
        for (uint64_t b : band) {
          WindowFacts f;
          ReadResult r = ReadFacts((HWND)(uintptr_t)b, area, true, s.monitor,
                                   s.margin, &f);
          if (r == ReadResult::kFailed ||
              (r == ReadResult::kFacts && IsOccluder(game_pid_, area, f))) {
            covering.push_back(b);
          }
        }
      };
      std::vector<uint64_t> cached;
      if (watcher_ && watcher_->Candidates(game_bits, os_gettime_ns(), &cached)) {
        // s28-cheapguard: the background scan's band plus every window an
        // event named since it began; the list is walked only to confirm a
        // window that would cover the game is outside it
        p.full_scan = false;
        p.candidates = (uint32_t)cached.size();
        p.shell_band = (uint32_t)cached.size();
        // Events arrive asynchronously (Codex): a toast created after the
        // scan may not be named yet. FindWindowExW returns top-level windows
        // top to bottom across every band (shell, system tools such as an
        // always-on-top Task Manager, topmost, normal), so the windows it
        // returns before the game are everything above it. Enumerate that
        // prefix in every probe and check any window the cache doesn't hold
        // (Codex, second pass: stopping at the normal list's top missed a
        // window under a higher-band list top). Without the game in the
        // enumeration this is the whole enumeration: the full-scan cost,
        // never less safe.
        if (s.complete) {
          std::vector<uint64_t> prefix;
          HWND prev = nullptr;
          while (s.complete) {
            SetLastError(ERROR_SUCCESS);
            HWND next = FindWindowExW(nullptr, prev, nullptr, nullptr);
            if (!next) {
              DWORD error = GetLastError();
              if (error != ERROR_SUCCESS) {
                s.complete = false;
                p.unknown_why = "top-level enumeration broke off";
                p.unknown_error = error;
              }
              break;
            }
            if ((uint64_t)(uintptr_t)next == game_bits) {
              break;
            }
            if (prefix.size() > kListLimit) {
              s.complete = false;
              p.unknown_why = "top-level enumeration over the limit";
              break;
            }
            prefix.push_back((uint64_t)(uintptr_t)next);
            prev = next;
          }
          p.enumerated = (uint32_t)prefix.size();
          if (s.complete) {
            // in this probe's enumeration order, like the full scan, so a
            // cache refresh never reorders unchanged occluders (Codex)
            check_band(OrderedCandidates(prefix, game_bits, cached));
          }
        }
        if (!covering.empty()) {
          walks.emplace_back();
          if (walk_list(&walks.back())) {
            covering = ShellBandWindows(covering, walks, game_bits);
          }
          p.listed = (uint32_t)walks.back().size();
        }
      } else {
        walks.emplace_back();
        walk_list(&walks[0]);
        p.listed = (uint32_t)walks[0].size();
        std::vector<uint64_t> enumerated;
        if (s.complete) {
          EnumerateTopLevel(&enumerated, &s.complete, &p.unknown_why,
                            &p.unknown_error);
        }
        p.enumerated = (uint32_t)enumerated.size();
        if (s.complete) {
          const std::vector<uint64_t> band =
              ShellBandWindows(enumerated, walks, game_bits);
          p.shell_band = (uint32_t)band.size();
          check_band(band);
        }
      }
      for (int retry = 0;
           retry < kListRetries && s.complete && !covering.empty(); retry++) {
        walks.emplace_back();
        if (walk_list(&walks.back())) {
          covering =
              ShellBandWindows(covering, walks, (uint64_t)(uintptr_t)game);
        }
      }
      p.walks = (uint32_t)walks.size();
      if (s.complete) {
        for (uint64_t b : covering) {
          if (!consider((HWND)(uintptr_t)b, true)) {
            break;
          }
        }
      }
    }
    s.tabbed_out = TabbedOut(front);
    p.walk_ns = os_gettime_ns() - walk_start;
  }

  p.total_ns = os_gettime_ns() - start;
  return p;
}

}  // namespace follow_window

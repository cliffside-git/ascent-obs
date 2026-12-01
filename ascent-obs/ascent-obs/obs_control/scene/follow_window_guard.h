#ifndef ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_GUARD_H_
#define ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_GUARD_H_

// Follow-window mode for the monitor source (contract: w10win PROTOCOL.md).
//
// The recorder duplicates the whole monitor (DXGI) and, per rendered frame,
// either draws the part under the game window's client rect or the "Tabbed
// out" card.
// Everything here is pure: plain facts in, a decision out, so the unit tests
// reach it without OBS or Win32. follow_window_win32.* gathers the facts and
// follow_window_filter.* draws the decision.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace follow_window {

// Physical pixels, screen coordinates, right/bottom exclusive.
struct Rect {
  int32_t left = 0;
  int32_t top = 0;
  int32_t right = 0;
  int32_t bottom = 0;

  int32_t width() const { return right - left; }
  int32_t height() const { return bottom - top; }
  bool empty() const { return right <= left || bottom <= top; }
  bool operator==(const Rect& o) const {
    return left == o.left && top == o.top && right == o.right &&
           bottom == o.bottom;
  }
  bool operator!=(const Rect& o) const { return !(*this == o); }
};

// Whether two rects share at least one pixel. Touching edges don't; an empty
// rect never does.
inline bool Overlaps(const Rect& a, const Rect& b) {
  if (a.empty() || b.empty()) {
    return false;
  }
  int32_t l = a.left > b.left ? a.left : b.left;
  int32_t r = a.right < b.right ? a.right : b.right;
  int32_t t = a.top > b.top ? a.top : b.top;
  int32_t btm = a.bottom < b.bottom ? a.bottom : b.bottom;
  return l < r && t < btm;
}

// |inner| is non-empty and lies fully inside |outer|.
inline bool Inside(const Rect& inner, const Rect& outer) {
  return !inner.empty() && inner.left >= outer.left &&
         inner.top >= outer.top && inner.right <= outer.right &&
         inner.bottom <= outer.bottom;
}

// ---------------------------------------------------------------------------
// Rule 2: occlusion. Same rules as the desktop's `first_occluder`
// (recorder/occlusion.rs on kyle/win10-no-border).

// What Windows says about one top-level window above the game in z-order.
struct WindowFacts {
  uint32_t pid = 0;
  Rect rect;  // DWM extended frame bounds, physical px
  bool visible = false;
  bool cloaked = false;
  bool minimized = false;
  bool click_through = false;          // WS_EX_TRANSPARENT
  bool excluded_from_capture = false;  // WDA_EXCLUDEFROMCAPTURE
  // A layered window that GetLayeredWindowAttributes positively reports as
  // LWA_ALPHA with alpha 0. False when the call fails (an
  // UpdateLayeredWindow window): its opacity is unknown, so it may draw.
  bool zero_alpha = false;
  // |rect| holds everything the window draws, so it can be its mask: the
  // DWM extended frame bounds for a normal window, GetWindowRect joined
  // with them for a shell-band window (a toast). False when a normal window
  // gave only GetWindowRect: good enough to say it overlaps, not to mask it
  bool dwm_bounds = false;
  // WS_EX_TOPMOST: an always-on-top window (overlays, Task Manager on top,
  // the taskbar) that stays above a game the player is still in
  bool topmost = false;
  std::string class_name;
};

// LWA_ALPHA from winuser.h (follow_window_win32.cpp checks they agree).
const uint32_t kLwaAlpha = 0x2;

// zero_alpha from one GetLayeredWindowAttributes call: |read_ok| is its
// result, |alpha| and |flags| what it wrote. Only a successful read that
// says LWA_ALPHA with alpha 0 counts; a failed read, a nonzero alpha or a
// colour key alone leave the window drawing.
inline bool ZeroAlpha(bool read_ok, uint8_t alpha, uint32_t flags) {
  return read_ok && (flags & kLwaAlpha) != 0 && alpha == 0;
}

// A window above the game puts another program's pixels over the game's
// client rect. Not occluders: the game's own pid, windows that draw nothing
// (invisible, cloaked, minimized, zero area, layered with alpha 0),
// click-through overlays, windows excluded from capture, windows that don't
// overlap (touching an edge included). The taskbar is an ordinary window
// here: it counts.
inline bool IsOccluder(uint32_t game_pid, const Rect& game_client,
                       const WindowFacts& w) {
  return w.pid != game_pid && w.visible && !w.cloaked && !w.minimized &&
         !w.zero_alpha && !w.click_through && !w.excluded_from_capture &&
         Overlaps(w.rect, game_client);
}

// Index of the first occluder in |above| (nearest the game first or top
// first, the caller's order), or -1.
inline int FirstOccluder(uint32_t game_pid, const Rect& game_client,
                         const std::vector<WindowFacts>& above) {
  for (size_t i = 0; i < above.size(); i++) {
    if (IsOccluder(game_pid, game_client, above[i])) {
      return (int)i;
    }
  }
  return -1;
}

// ---------------------------------------------------------------------------
// Rule 1 (rec135, Kyle 2026-12-01): "tabbed out" is decided by what covers
// the game, not by keyboard focus alone.
//
// - The game in front: tabbed out only when Windows' task-switching UI
//   covers it (IsTaskSwitcherUi). Toasts and overlays (Discord, Epic Pen,
//   Porofessor) simply show in the video; no box is drawn over them.
// - The game not in front: tabbed out when the foreground window covers the
//   game (alt-tab to a window on the game's monitor, Start, the alt-tab
//   view), when a normal-band window (neither always-on-top nor a shell band)
//   covers it (one the player brought over the game and left there), or the
//   task-switching UI does. A window on another monitor in front, with only
//   overlays over the game, keeps the game recording (second monitor). So
//   does the moment Windows has no window in front while focus moves.

// |w| covers the game (IsOccluder) while the game is not in front: does it
// mean the player left the game? The foreground window always does; else a
// window in the normal band does, and an always-on-top or shell-band window
// (an overlay, a toast) doesn't: it shows over a game in front too.
inline bool IsDepartureCover(const WindowFacts& w, bool is_foreground,
                             bool shell_band) {
  return is_foreground || (!w.topmost && !shell_band);
}

inline bool EqualsNoCase(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i]; i++) {
    char x = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] - 'A' + 'a') : a[i];
    char y = b[i] >= 'A' && b[i] <= 'Z' ? (char)(b[i] - 'A' + 'a') : b[i];
    if (x != y) {
      return false;
    }
  }
  return i == a.size() && b[i] == 0;
}

// Windows' own screens for leaving a window, which show other windows'
// contents or the player's recent files: alt-tab and Task View
// (XamlExplorerHostIslandWindow on Windows 11, MultitaskingViewFrame on
// Windows 10, TaskSwitcherWnd for the classic alt-tab), the taskbar's window
// previews, and Start and Search (a CoreWindow of their hosts). Over the
// game they mean the player is leaving it, also in the moment before Windows
// moves the foreground to them (rec135 live: the alt-tab view, thumbnails
// and all, was drawn over a game still in front). |exe| is only needed for
// a Windows.UI.Core.CoreWindow (toasts are CoreWindows too).
inline bool IsTaskSwitcherUi(const std::string& cls, const std::string& exe) {
  if (cls == "XamlExplorerHostIslandWindow" || cls == "MultitaskingViewFrame" ||
      cls == "TaskSwitcherWnd" || cls == "TaskListThumbnailWnd") {
    return true;
  }
  return cls == "Windows.UI.Core.CoreWindow" &&
         (EqualsNoCase(exe, "StartMenuExperienceHost.exe") ||
          EqualsNoCase(exe, "SearchHost.exe") ||
          EqualsNoCase(exe, "SearchApp.exe"));
}

// What rule 1 reads about the front.
struct FrontFacts {
  bool foreground_is_game = false;  // the foreground window is the game's pid
  // a window IsDepartureCover over the game (looked for only when the game
  // is not in front)
  bool departure_cover = false;
  bool switcher_cover = false;  // IsTaskSwitcherUi over the game
};

inline bool TabbedOut(const FrontFacts& f) {
  return f.switcher_cover || (!f.foreground_is_game && f.departure_cover);
}

// Rule 2, shell bands (PROTOCOL 17:10): toasts, Start and Action Center are
// top-level windows that the GetTopWindow/GW_HWNDNEXT list (and EnumWindows)
// never returns; FindWindowExW(NULL, ...) does. Those of |enumerated| (in its
// order) that |listed| (the normal z-order list) doesn't hold, except the
// game itself, count as above the game.
inline std::vector<uint64_t> ShellBandWindows(
    const std::vector<uint64_t>& enumerated,
    const std::vector<uint64_t>& listed, uint64_t game) {
  std::vector<uint64_t> sorted(listed);
  std::sort(sorted.begin(), sorted.end());
  std::vector<uint64_t> out;
  for (uint64_t w : enumerated) {
    if (w != game && !std::binary_search(sorted.begin(), sorted.end(), w)) {
      out.push_back(w);
    }
  }
  return out;
}

// The same over several walks of the normal list (orchestrator, from Codex's
// desktop review): a window reordered behind the game while one walk ran can
// be missing from that walk only. It counts as outside the list only when
// every walk misses it.
inline std::vector<uint64_t> ShellBandWindows(
    const std::vector<uint64_t>& enumerated,
    const std::vector<std::vector<uint64_t>>& walks, uint64_t game) {
  std::vector<uint64_t> out = enumerated;
  out.erase(std::remove(out.begin(), out.end(), game), out.end());
  for (const std::vector<uint64_t>& walk : walks) {
    out = ShellBandWindows(out, walk, game);
  }
  return out;
}

// ---------------------------------------------------------------------------
// Rule 2, cheaper (s28-cheapguard): the full top-level enumeration and list
// walk that find shell-band windows cost about 1 ms a probe at 2 probes a
// frame. A background thread now runs them a few times a second and the
// per-frame read checks the cached band plus every top-level window a
// WinEvent (shown, created, uncloaked, reordered, moved, foreground) named
// since that scan began. The walk of the windows above the game stays per
// frame. Anything the cache can't vouch for falls back to the full scan.

// One background scan of the shell bands.
struct BandScan {
  bool valid = false;
  std::vector<uint64_t> band;  // ShellBandWindows of that scan
  uint64_t started_gen = 0;    // event generation when the scan began
  uint64_t started_ns = 0;     // clock when the scan began
};

// A top-level window a WinEvent named, and the generation of that event.
struct EventWindow {
  uint64_t hwnd = 0;
  uint64_t gen = 0;
};

// Cap on windows named since the last scan; past it the cache is not
// trusted (full scan) until the next scan.
const size_t kMaxEventWindows = 512;

// Adds |hwnd| (named by the event of generation |gen|) to |named|, or moves
// its generation up. False when the list is over kMaxEventWindows.
inline bool NoteEventWindow(std::vector<EventWindow>* named, uint64_t hwnd,
                            uint64_t gen) {
  for (EventWindow& e : *named) {
    if (e.hwnd == hwnd) {
      e.gen = gen > e.gen ? gen : e.gen;
      return true;
    }
  }
  if (named->size() >= kMaxEventWindows) {
    return false;
  }
  named->push_back(EventWindow{hwnd, gen});
  return true;
}

// Drops the windows a scan that began after generation |scan_gen| already
// saw: an event at or before the scan began is in it.
inline void PruneEventWindows(std::vector<EventWindow>* named,
                              uint64_t scan_gen) {
  named->erase(std::remove_if(named->begin(), named->end(),
                              [scan_gen](const EventWindow& e) {
                                return e.gen <= scan_gen;
                              }),
               named->end());
}

// The windows of |above| (FindWindowExW's order up to the game: everything
// above it, in any band) that |known| (the cached candidates) doesn't hold,
// without the game. A new window above the game whose event hasn't arrived
// yet is one of these (s28-cheapguard, Codex).
inline std::vector<uint64_t> AboveGameUnknown(
    const std::vector<uint64_t>& above, uint64_t game,
    const std::vector<uint64_t>& known) {
  std::vector<uint64_t> out;
  for (uint64_t w : above) {
    if (w != game && std::find(known.begin(), known.end(), w) == known.end() &&
        std::find(out.begin(), out.end(), w) == out.end()) {
      out.push_back(w);
    }
  }
  return out;
}

// Everything a cached probe checks, in a stable order: the windows above
// the game in this probe's FindWindowExW order (cached or not), then the
// cached ones it didn't return (enumerated after the game), in cache order;
// never the game, never twice. The full scan checks in enumeration order
// too, so a cache refresh that reorders |cached| never reorders occluders
// (Codex: an order change restarts the settle).
inline std::vector<uint64_t> OrderedCandidates(
    const std::vector<uint64_t>& above, uint64_t game,
    const std::vector<uint64_t>& cached) {
  std::vector<uint64_t> out;
  for (uint64_t w : above) {
    if (w != game && std::find(out.begin(), out.end(), w) == out.end()) {
      out.push_back(w);
    }
  }
  for (uint64_t w : cached) {
    if (w != game && std::find(out.begin(), out.end(), w) == out.end()) {
      out.push_back(w);
    }
  }
  return out;
}

// The windows the per-frame read checks as possibly in a shell band: the
// scan's band, then every window named since it began, without |game| and
// without repeats. False (do the full scan now) when the hooks aren't
// running, the scan is missing or older than |max_age_ns|, or too many
// windows were named since.
inline bool BandCandidates(bool hooks_running, bool overflow,
                           const BandScan& scan,
                           const std::vector<EventWindow>& named,
                           uint64_t now_ns, uint64_t max_age_ns,
                           uint64_t game, std::vector<uint64_t>* out) {
  out->clear();
  if (!hooks_running || overflow || !scan.valid || now_ns < scan.started_ns ||
      now_ns - scan.started_ns > max_age_ns) {
    return false;
  }
  for (uint64_t w : scan.band) {
    if (w != game) {
      out->push_back(w);
    }
  }
  for (const EventWindow& e : named) {
    if (e.gen > scan.started_gen && e.hwnd != game &&
        std::find(out->begin(), out->end(), e.hwnd) == out->end()) {
      out->push_back(e.hwnd);
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Rule 1 geometry: a window counts as over the game when its bounds reach
// the game's client rect grown by a margin that covers its shadow and any
// animation drift, cut to the recorded monitor (nothing outside it is
// recorded, and a window maximized on the monitor next door must not reach
// the game through the margin). rec135 removed the masks (boxes) that used
// to paint over windows covering a game in front.

// margin at 100% (96 DPI); scaled by the monitor's DPI, rounded up
const int32_t kCoverMarginDip = 32;

// |r| grown by |m| px on every side
inline Rect Grow(const Rect& r, int32_t m) {
  Rect g;
  g.left = r.left - m;
  g.top = r.top - m;
  g.right = r.right + m;
  g.bottom = r.bottom + m;
  return g;
}

// the pixels both rects share; empty when none
inline Rect Intersect(const Rect& a, const Rect& b) {
  Rect i;
  i.left = a.left > b.left ? a.left : b.left;
  i.top = a.top > b.top ? a.top : b.top;
  i.right = a.right < b.right ? a.right : b.right;
  i.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
  if (i.empty()) {
    return Rect();
  }
  return i;
}

// the margin in physical px for a monitor at |dpi|; -1 when the DPI is
// unknown (0)
inline int32_t MarginPx(uint32_t dpi) {
  if (dpi == 0) {
    return -1;
  }
  return (int32_t)(((uint64_t)kCoverMarginDip * dpi + 95) / 96);
}

// a window above the game is checked for overlap against this: the client
// rect grown by the margin, cut to the recorded monitor
inline Rect OcclusionArea(const Rect& client, int32_t margin,
                          const Rect& monitor) {
  return Intersect(Grow(client, margin > 0 ? margin : 0), monitor);
}

// The share of |client| that |cover| hides, in whole percent (for the log).
inline uint32_t CoveredPercent(const Rect& cover, const Rect& client) {
  const Rect i = Intersect(cover, client);
  if (i.empty() || client.empty()) {
    return 0;
  }
  const uint64_t a = (uint64_t)i.width() * (uint64_t)i.height();
  const uint64_t c = (uint64_t)client.width() * (uint64_t)client.height();
  return (uint32_t)((a * 100 + c - 1) / c);
}

// A shell-band window's region reaches the monitor's edge on every side
// where the gap to it is under |reach| px: a toast sits in a corner and
// slides in from the nearest edges, and over a borderless game its card
// was drawn up to 40 px below its window rect while it slid up from the
// bottom edge (VM r2).
inline Rect SnapToMonitorEdges(const Rect& r, const Rect& monitor,
                               int32_t reach) {
  Rect s = r;
  if (r.left - monitor.left < reach) {
    s.left = monitor.left < r.left ? monitor.left : r.left;
  }
  if (r.top - monitor.top < reach) {
    s.top = monitor.top < r.top ? monitor.top : r.top;
  }
  if (monitor.right - r.right < reach) {
    s.right = monitor.right > r.right ? monitor.right : r.right;
  }
  if (monitor.bottom - r.bottom < reach) {
    s.bottom = monitor.bottom > r.bottom ? monitor.bottom : r.bottom;
  }
  return s;
}

// ---------------------------------------------------------------------------
// Rule 7: the followed window is gone or draws nothing.

struct TargetFacts {
  uint64_t target = 0;          // the HWND we follow now
  bool target_alive = false;    // IsWindow(target) and its pid is game_pid
  // visible, not cloaked, not minimized: its client rect shows its pixels
  bool target_drawable = false;
  uint32_t game_pid = 0;        // pid of the HWND the START named
  uint64_t foreground = 0;      // GetForegroundWindow()
  uint32_t foreground_pid = 0;
  bool foreground_drawable = false;
};

struct TargetResolution {
  uint64_t target = 0;  // what to follow from now on (0: nothing)
  bool adopted = false; // switched to the foreground window of the game pid
  bool gone = false;    // nothing to follow: BRB
};

// Keep a live, drawable target. Otherwise (destroyed, hidden, cloaked,
// minimized) adopt the foreground window when it is a drawable window of the
// game's pid; else nothing to follow.
inline TargetResolution ResolveTarget(const TargetFacts& f) {
  TargetResolution r;
  if (f.target != 0 && f.target_alive && f.target_drawable) {
    r.target = f.target;
    return r;
  }
  if (f.game_pid != 0 && f.foreground != 0 &&
      f.foreground_pid == f.game_pid && f.foreground_drawable &&
      f.foreground != f.target) {
    r.target = f.foreground;
    r.adopted = true;
    return r;
  }
  r.gone = true;
  return r;
}

// ---------------------------------------------------------------------------
// The per-frame decision.

// Everything the guard reads about the followed window at one moment. It is
// read twice per frame: before the duplicator acquires and again at render.
struct Snapshot {
  // every read finished; false (a z-order walk cut short, a window that
  // vanished mid-read) means unknown, which is BRB
  bool complete = false;
  uint64_t target = 0;              // the window followed
  bool window_alive = false;        // rule 7, after ResolveTarget
  // rule 1 (TabbedOut). Whether the game is in front is not part of the
  // snapshot: a click on another monitor changes nothing the video shows,
  // so it must not restart the settle (rec135, second monitor)
  bool tabbed_out = false;
  // the bounds of the window that made it tabbed out (screen px; empty when
  // none or no window is in front); a change of it is animated (rule 5)
  std::vector<Rect> covers;
  int32_t margin = 0;               // rule 1 margin, px (-1 unknown)
  Rect client;                      // the target's client rect, screen px
  Rect monitor;                     // the recorded monitor, screen px
  // the followed window still exists but is minimized (the player left it;
  // an exclusive-fullscreen game minimizes on alt-tab). It only picks what
  // the card says (cardlabel), so it is not compared: whether and when the
  // game shows is exactly as before
  bool target_minimized = false;

  bool operator==(const Snapshot& o) const {
    return complete == o.complete && target == o.target &&
           window_alive == o.window_alive && tabbed_out == o.tabbed_out &&
           covers == o.covers && margin == o.margin && client == o.client &&
           monitor == o.monitor;
  }
  bool operator!=(const Snapshot& o) const { return !(*this == o); }
};

// What the capture holds right now (rule 8: frame provenance).
struct FrameFacts {
  bool valid = false;       // the capture holds an image
  // when the desktop image it holds was updated, os_gettime_ns clock; a
  // pointer-only update doesn't count. 0: never
  uint64_t present_ns = 0;
  Rect area;                // what the image covers, screen px
};

enum class Reason {
  kGame = 0,
  kUnknown,              // rule 8: a read didn't finish
  kWindowGone,           // rule 7 (also: the game is minimized)
  kDesktopUnfocused,     // rule 6 (CMD_GAME_FOCUS_CHANGED)
  kTabbedOut,            // rule 1 (TabbedOut)
  kOffMonitor,           // rule 3
  kChangedSinceAcquire,  // rules 4 and 9
  kCaptureMismatch,      // rule 8: the image isn't the monitor
  kSettling,             // rule 5
  kStaleFrame,           // rule 8: no new desktop image since the change
};

inline const char* ReasonName(Reason r) {
  switch (r) {
    case Reason::kGame: return "game";
    case Reason::kUnknown: return "unknown (a window read did not finish)";
    case Reason::kWindowGone: return "window gone, minimized or not drawable";
    case Reason::kDesktopUnfocused: return "desktop says unfocused";
    case Reason::kTabbedOut: return "tabbed out";
    case Reason::kOffMonitor: return "not fully on the monitor";
    case Reason::kChangedSinceAcquire: return "changed since acquire";
    case Reason::kSettling: return "settling";
    case Reason::kCaptureMismatch: return "capture does not match the monitor";
    case Reason::kStaleFrame: return "no new desktop frame since the change";
  }
  return "?";
}

// The reason as sent to the desktop in EVT_DISPLAY_SOURCE_CHANGED: a stable
// key, unlike ReasonName (log text). Tabbed out keeps the key desktops since
// 1.0.6 know ("not_foreground": the player is not in the game); "occluded"
// and "masked" are no longer sent (rec135).
inline const char* ReasonKey(Reason r) {
  switch (r) {
    case Reason::kGame: return "game";
    case Reason::kUnknown: return "unknown";
    case Reason::kWindowGone: return "window_gone";
    case Reason::kDesktopUnfocused: return "desktop_unfocused";
    case Reason::kTabbedOut: return "not_foreground";
    case Reason::kOffMonitor: return "off_monitor";
    case Reason::kChangedSinceAcquire: return "changed_since_acquire";
    case Reason::kSettling: return "settling";
    case Reason::kCaptureMismatch: return "capture_mismatch";
    case Reason::kStaleFrame: return "stale_frame";
  }
  return "unknown";
}

// Once per change, never per frame: Changed() is true for the first decision
// and whenever the reason differs from the last one.
class ReasonNotifier {
public:
  bool Changed(Reason r) {
    if (primed_ && r == last_) {
      return false;
    }
    primed_ = true;
    last_ = r;
    return true;
  }

private:
  bool primed_ = false;
  Reason last_ = Reason::kGame;
};

struct GuardInputs {
  Snapshot pre;     // read before the duplicator acquires this frame
  Snapshot render;  // read again at render
  bool desktop_front = false;  // rule 6
  // rule 5: the source was hidden (not showing) at some tick since the last
  // decision, e.g. the desktop's focus BRB was up: the duplicator restarted
  // and its first frames may be stale
  bool reshown = false;
  FrameFacts frame;  // rule 8
  uint64_t pre_ns = 0;  // when |pre| was read (before the acquire)
  uint64_t now_ns = 0;  // when |render| was read
};

struct GuardDecision {
  bool show_game = false;
  Rect crop;  // monitor-relative physical px, valid when show_game
  Reason reason = Reason::kSettling;
  // the card is up because the player left the game (cardlabel): tabbed
  // out, the desktop says the game isn't in front, or the game is minimized.
  // It only picks the decision log's wording ("tabbed out card" vs "blank
  // card"); the card itself is the same plain black for every reason, with
  // no text (nocard)
  bool player_away = false;
  // draw the last game frame instead of the card (HoldLastGame); set by the
  // filter, not by Decide
  bool hold_last_game = false;
};

// What one frame of the follow-window source shows: the game, the last game
// frame held (HoldLastGame), or the plain black card. There is no card with
// text, for any reason (nocard).
enum class Shown {
  kGame,
  kHeldGame,  // the last game frame drawn, again
  kCard,      // plain black (tabbed_out_card.h)
};

// |game_drawn|: the game's pixels could be drawn for a game decision (the
// texture held the crop); a game decision that could not be is the card.
// |held_drawn|: the held frame could be drawn for a hold decision
inline Shown ShownFor(const GuardDecision& d, bool game_drawn,
                      bool held_drawn = false) {
  if (d.show_game && game_drawn) {
    return Shown::kGame;
  }
  return d.hold_last_game && held_drawn ? Shown::kHeldGame : Shown::kCard;
}

// ---------------------------------------------------------------------------
// Hold the last game frame after a return (nocard, altblack fix 1).
//
// Coming back to the game starts the 400 ms animated settle (rule 5), then
// waits for a fresh image (rule 8). The player is already back in the game,
// so the video must not be black: instead of the card the filter draws the
// last game frame it drew before the player left, until the live game passes
// the settle. That frame passed every rule when it was drawn live, so holding
// it shows nothing new: never the departing window, never the switcher.
//
// Hold only straight after the player was away (player_away) and only for
// the reasons the return itself causes (settling, stale frame, changed since
// acquire). Anything else in between (a capture mismatch, the window
// destroyed, an unfinished read, a retarget) drops the hold: the card.

// Also hold the frame while the player is away, so the video reads as paused
// instead of black (altblack fix 2). Off: Kyle's call.
const bool kHoldWhileAway = false;

struct HoldState {
  bool have_frame = false;  // a game frame was drawn (GameDrawn)
  uint64_t target = 0;      // the window that frame shows
  bool armed = false;       // the player left after that frame was drawn
};

// The filter drew a game frame of |target|: that frame is the one held.
inline void GameDrawn(uint64_t target, HoldState& h) {
  h.have_frame = true;
  h.target = target;
}

// Whether to draw the held frame for |d| (the render read followed
// |target|). Call once per decision, after Decide. Updates |h|.
inline bool HoldLastGame(const GuardDecision& d, uint64_t target,
                         HoldState& h) {
  if (d.show_game) {
    // the live game is shown; one that can't be drawn is the card, and
    // nothing is held again until the player leaves again
    h.armed = false;
    return false;
  }
  if (h.have_frame && target != h.target) {
    // another window now (adopted, or back to an old one): its frame is
    // gone for good, even if the target changes back (Codex)
    h = HoldState();
  }
  if (d.player_away) {
    h.armed = h.have_frame;
    return kHoldWhileAway && h.have_frame;
  }
  const bool returning = d.reason == Reason::kSettling ||
                         d.reason == Reason::kStaleFrame ||
                         d.reason == Reason::kChangedSinceAcquire;
  if (!returning) {
    h.armed = false;
    return false;
  }
  return h.armed && h.have_frame;
}

// rule 5: the card for this long after any input changes
const uint64_t kSettleNs = 100000000ull;  // 100 ms
// rule 5, animated transitions: DWM animates a window that opens, closes,
// hides, minimizes or restores for ~200-300 ms, blending it with what lies
// under it (VM r1: an adopted window faded in over the desktop 116 ms after
// adoption; a closing cover leaves a fading ghost after it is gone). After
// the player comes back (a cover goes away), the target (re)appears or
// changes, or the source is shown again, the card holds this long
const uint64_t kAnimatedSettleNs = 400000000ull;  // 400 ms
// no decision for this long counts as a change. A hidden source is caught
// by GuardInputs::reshown; this only backs it up, so it sits well above
// render lag (VM r1 at 150% had 57% lagged frames, gaps of 66-133 ms, and a
// 50 ms limit kept moves on BRB for 11 s)
const uint64_t kRenderGapNs = 1000000000ull;  // 1 s

struct SettleState {
  bool primed = false;
  Snapshot last;  // the render snapshot of the last decision
  bool desktop_front = false;
  bool frame_valid = false;
  Rect frame_area;
  uint64_t last_change_ns = 0;
  uint64_t quiet_until_ns = 0;  // card (settling) until then
  // rule 8: an image must be presented after this (the first read that saw
  // the current state: the pre-acquire read when it already saw it, else
  // the render read)
  uint64_t fresh_after_ns = 0;
  uint64_t last_seen_ns = 0;
};

// The card when any rule holds, else the monitor cropped to the client rect
// (with whatever overlays lie over the game: rec135 draws no boxes).
// Updates |settle| (call once per rendered frame).
inline GuardDecision Decide(const GuardInputs& in, SettleState& settle) {
  const Snapshot& pre = in.pre;
  const Snapshot& now = in.render;
  const bool on_monitor =
      Inside(pre.client, pre.monitor) && Inside(now.client, now.monitor);

  // rule 9: a difference between the two reads of this frame is a change
  // too, so A at acquire, B at render, then A again settles (A->B->A)
  const bool changed =
      !settle.primed || pre != now || settle.last != pre ||
      settle.last != now || settle.desktop_front != in.desktop_front ||
      settle.frame_valid != in.frame.valid ||
      settle.frame_area != in.frame.area || in.reshown ||
      in.now_ns < settle.last_seen_ns ||
      in.now_ns - settle.last_seen_ns > kRenderGapNs;
  if (changed) {
    const Snapshot& was = settle.last;
    // leaving or coming back to the game is animated: the window the player
    // switched to fades or slides in and out, and its bounds don't follow.
    // So is any change of that window (it moves, another takes its place).
    // The first decision (start, retarget) can't know whether a window it
    // already sees is still animating: the same 400 ms (Codex)
    const bool animated =
        (!settle.primed && (pre.tabbed_out || now.tabbed_out)) ||
        (settle.primed &&
         (was.tabbed_out != pre.tabbed_out || was.tabbed_out != now.tabbed_out ||
          was.covers != pre.covers || was.covers != now.covers ||
          (!was.window_alive && (pre.window_alive || now.window_alive)) ||
          was.target != pre.target || was.target != now.target ||
          in.reshown));
    const uint64_t until =
        in.now_ns + (animated ? kAnimatedSettleNs : kSettleNs);
    const bool clock_back = in.now_ns < settle.last_seen_ns;
    if (clock_back || until > settle.quiet_until_ns) {
      settle.quiet_until_ns = until;
    }
    settle.last_change_ns = in.now_ns;
    // when both reads of this frame agree, the window state was already
    // what it is now at the pre-acquire read, so an image presented after
    // that read shows it (also on the first frame and after a re-show, when
    // the capture restarts). A change seen only at render counts from there.
    const bool seen_before_acquire =
        pre == now && in.pre_ns != 0 && in.pre_ns <= in.now_ns;
    settle.fresh_after_ns = seen_before_acquire ? in.pre_ns : in.now_ns;
  }
  settle.primed = true;
  settle.last = now;
  settle.desktop_front = in.desktop_front;
  settle.frame_valid = in.frame.valid;
  settle.frame_area = in.frame.area;
  settle.last_seen_ns = in.now_ns;

  GuardDecision d;
  if (!pre.complete || !now.complete) {
    d.reason = Reason::kUnknown;
  } else if (!pre.window_alive || !now.window_alive) {
    d.reason = Reason::kWindowGone;
    // away only when every read that lost the window saw it minimized, not
    // destroyed or hidden (a game closing or loading isn't tabbed out)
    d.player_away = (pre.window_alive || pre.target_minimized) &&
                    (now.window_alive || now.target_minimized);
  } else if (!in.desktop_front) {
    d.reason = Reason::kDesktopUnfocused;
    d.player_away = true;
  } else if (pre.tabbed_out || now.tabbed_out) {
    d.reason = Reason::kTabbedOut;
    d.player_away = true;
  } else if (!on_monitor) {
    d.reason = Reason::kOffMonitor;
  } else if (pre != now) {
    d.reason = Reason::kChangedSinceAcquire;
  } else if (!in.frame.valid || in.frame.area != now.monitor) {
    d.reason = Reason::kCaptureMismatch;
  } else if (in.now_ns < settle.quiet_until_ns) {
    d.reason = Reason::kSettling;
  } else if (in.frame.present_ns <= settle.fresh_after_ns) {
    d.reason = Reason::kStaleFrame;
  } else {
    d.show_game = true;
    d.crop.left = now.client.left - now.monitor.left;
    d.crop.top = now.client.top - now.monitor.top;
    d.crop.right = now.client.right - now.monitor.left;
    d.crop.bottom = now.client.bottom - now.monitor.top;
    d.reason = Reason::kGame;
  }
  return d;
}

// Where the crop lands in the canvas: its top-left corner and its scale on
// each axis.
struct Placement {
  float x = 0.f;
  float y = 0.f;
  float scale_x = 1.f;
  float scale_y = 1.f;
};

// scaled to fit inside, centered, aspect kept (what OBS_BOUNDS_SCALE_INNER
// does for the whole monitor)
inline Placement FitInside(int32_t src_w, int32_t src_h, uint32_t canvas_w,
                           uint32_t canvas_h) {
  Placement p;
  if (src_w <= 0 || src_h <= 0) {
    return p;
  }
  float sx = (float)canvas_w / (float)src_w;
  float sy = (float)canvas_h / (float)src_h;
  p.scale_x = p.scale_y = sx < sy ? sx : sy;
  p.x = ((float)canvas_w - (float)src_w * p.scale_x) / 2.f;
  p.y = ((float)canvas_h - (float)src_h * p.scale_y) / 2.f;
  return p;
}

// Ticket 1293: with |stretch| (the monitor payload's
// "stretch", sent for a stretched-res mode such as 1280x960 on a 16:9 panel),
// a crop that is the whole monitor fills the canvas, the way the panel
// stretches that mode to fill the screen and window capture
// (OBS_BOUNDS_STRETCH) recorded it. Any smaller crop keeps its aspect.
inline Placement PlaceCrop(int32_t crop_w, int32_t crop_h, uint32_t monitor_w,
                           uint32_t monitor_h, uint32_t canvas_w,
                           uint32_t canvas_h, bool stretch) {
  const bool whole_monitor = crop_w > 0 && crop_h > 0 &&
                             (uint32_t)crop_w == monitor_w &&
                             (uint32_t)crop_h == monitor_h;
  if (!stretch || !whole_monitor) {
    return FitInside(crop_w, crop_h, canvas_w, canvas_h);
  }
  Placement p;
  p.scale_x = (float)canvas_w / (float)crop_w;
  p.scale_y = (float)canvas_h / (float)crop_h;
  return p;
}

}  // namespace follow_window

#endif  // ASCENTOBS_OBS_CONTROL_SCENE_FOLLOW_WINDOW_GUARD_H_

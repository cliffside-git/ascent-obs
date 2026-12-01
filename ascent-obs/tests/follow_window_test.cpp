// Follow-window mode: the 'follow_window' payload key, the later-START
// reconcile and the per-frame guard (w10win PROTOCOL.md rules 1-9 and the
// settle), without OBS or Win32.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <obs.hpp>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "obs_control/settings.h"
#include "obs_control/scene/follow_window_guard.h"
#include "obs_control/scene/tabbed_out_card.h"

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

using follow_window::Decide;
using follow_window::FrameFacts;
using follow_window::GuardDecision;
using follow_window::GuardInputs;
using follow_window::Reason;
using follow_window::Rect;
using follow_window::SettleState;
using follow_window::Snapshot;
using follow_window::WindowFacts;

const uint64_t kMs = 1000000ull;

uint64_t Follow(const char* monitor_json) {
  OBSDataAutoRelease monitor = obs_data_create_from_json(monitor_json);
  return settings::ParseMonitorFollowWindow(monitor);
}

Rect R(int32_t l, int32_t t, int32_t r, int32_t b) {
  Rect x;
  x.left = l;
  x.top = t;
  x.right = r;
  x.bottom = b;
  return x;
}

// ---------------------------------------------------------------------------
// payload

void TestProtocolKey() {
  printf("protocol key\n");
  CHECK(strcmp(settings::kSettingsMonitorFollowWindow, "follow_window") == 0);
}

void TestParse() {
  printf("follow_window absent -> 0 (off)\n");
  CHECK(Follow(R"({"enable":true,"method":1,"brb_when_unfocused":true})") ==
        0);
  CHECK(settings::ParseMonitorFollowWindow(nullptr) == 0);

  printf("valid HWND integers pass through\n");
  CHECK(Follow(R"({"follow_window":133090})") == 133090);
  printf("32-bit HWNDs keep Windows' sign extension\n");
  CHECK(Follow(R"({"follow_window":4294967295})") == 0xFFFFFFFFFFFFFFFFull);
  CHECK(Follow(R"({"follow_window":-5})") == 0xFFFFFFFFFFFFFFFBull);
  CHECK(Follow(R"({"follow_window":-2147483648})") == 0xFFFFFFFF80000000ull);

  printf("0 -> off\n");
  CHECK(Follow(R"({"follow_window":0})") == 0);

  printf("garbage -> off\n");
  CHECK(Follow(R"({"follow_window":"133090"})") == 0);
  CHECK(Follow(R"({"follow_window":"abc"})") == 0);
  CHECK(Follow(R"({"follow_window":1.5})") == 0);
  CHECK(Follow(R"({"follow_window":-2147483649})") == 0);
  CHECK(Follow(R"({"follow_window":4294967296})") == 0);
  CHECK(Follow(R"({"follow_window":true})") == 0);
  CHECK(Follow(R"({"follow_window":{"hwnd":1}})") == 0);
  CHECK(Follow(R"({"follow_window":null})") == 0);
  printf("other spellings are ignored\n");
  CHECK(Follow(R"({"followWindow":133090})") == 0);
}

void TestActive() {
  printf("follow mode only with a window, DXGI (1) and brb_when_unfocused\n");
  CHECK(settings::FollowWindowActive(133090, 1, true));
  CHECK(!settings::FollowWindowActive(0, 1, true));
  CHECK(!settings::FollowWindowActive(133090, 0, true));
  CHECK(!settings::FollowWindowActive(133090, 2, true));
  CHECK(!settings::FollowWindowActive(133090, 1, false));
}

// Without follow_window the monitor source must hand OBS exactly what 1.3.1
// did: the same four keys, nothing added.
void TestNoFollowUnchanged() {
  printf("no follow_window: monitor_capture settings are 1.3.1's\n");
  const char* today =
      R"({"enable":true,"monitor_handle":65537,"method":1,)"
      R"("brb_when_unfocused":true,"cursor":false})";
  OBSDataAutoRelease monitor = obs_data_create_from_json(today);
  uint64_t follow = settings::ParseMonitorFollowWindow(monitor);
  CHECK(follow == 0);
  CHECK(!settings::FollowWindowActive(
      follow, settings::ParseMonitorCaptureMethod(monitor),
      settings::ParseMonitorBrbWhenUnfocused(monitor)));

  // what MonitorSource::CreateMonitorsSource built inline in 1.3.1
  OBSDataAutoRelease expected = obs_data_create();
  obs_data_set_int(expected, "monitor_handle", 65537);
  obs_data_set_int(expected, "monitor_index", 0);
  obs_data_set_bool(expected, "capture_cursor", false);
  obs_data_set_int(expected, "method", 1);

  OBSDataAutoRelease built = obs_data_create();
  settings::FillMonitorCaptureSettings(built, 65537, 0, false, 1);
  std::string a = obs_data_get_json(expected);
  std::string b = obs_data_get_json(built);
  printf("  expected %s\n  built    %s\n", a.c_str(), b.c_str());
  CHECK(a == b);

  printf("follow_window present: the same monitor_capture settings\n");
  OBSDataAutoRelease built_follow = obs_data_create();
  settings::FillMonitorCaptureSettings(built_follow, 65537, 0, false, 1);
  CHECK(std::string(obs_data_get_json(built_follow)) == a);
}

// ---------------------------------------------------------------------------
// the monitor config and a later START (Codex findings 1, 2, 6)

settings::MonitorConfig Config(const char* json) {
  OBSDataAutoRelease monitor = obs_data_create_from_json(json);
  return settings::ParseMonitorConfig(monitor);
}

void TestMonitorConfig() {
  printf("the config a fallback rebuilds from keeps follow, method, BRB and "
         "cursor\n");
  settings::MonitorConfig c = Config(
      R"({"enable":true,"method":1,"brb_when_unfocused":true,"cursor":true,)"
      R"("follow_window":133090})");
  CHECK(c.cursor && c.method == 1 && c.brb_when_unfocused &&
        c.follow_window == 133090);
  CHECK(settings::FollowWindowActive(c));
  settings::MonitorConfig none = settings::ParseMonitorConfig(nullptr);
  CHECK(!none.cursor && none.method == 0 && !none.brb_when_unfocused &&
        none.follow_window == 0);
}

void TestLaterStart() {
  using settings::LaterStart;
  using settings::ReconcileLaterStart;
  const settings::MonitorConfig a = Config(
      R"({"method":1,"brb_when_unfocused":true,"cursor":true,)"
      R"("follow_window":1000})");
  const settings::MonitorConfig b = Config(
      R"({"method":1,"brb_when_unfocused":true,"cursor":true,)"
      R"("follow_window":2000})");
  const settings::MonitorConfig plain =
      Config(R"({"method":1,"brb_when_unfocused":true,"cursor":true})");
  const settings::MonitorConfig gdi_b =
      Config(R"({"method":0,"brb_when_unfocused":true,"follow_window":2000})");

  printf("later START, guarded A -> B: the guard retargets in place\n");
  CHECK(ReconcileLaterStart(a, true, b) == LaterStart::kRetarget);
  printf("later START, guarded A -> A: nothing changes\n");
  CHECK(ReconcileLaterStart(a, true, a) == LaterStart::kKeep);
  printf("later START without follow_window: the guard stays on A\n");
  CHECK(ReconcileLaterStart(a, true, plain) == LaterStart::kKeep);
  printf("later START with a window but not DXGI: the guard stays on A\n");
  CHECK(ReconcileLaterStart(a, true, gdi_b) == LaterStart::kKeep);
  printf("later START asks to follow on an unguarded source: rebuild it "
         "guarded\n");
  CHECK(ReconcileLaterStart(plain, false, b) == LaterStart::kRebuildGuarded);
  printf("later START, unguarded, no usable window: nothing changes\n");
  CHECK(ReconcileLaterStart(plain, false, plain) == LaterStart::kKeep);
  CHECK(ReconcileLaterStart(plain, false, gdi_b) == LaterStart::kKeep);
}

// ---------------------------------------------------------------------------
// guard

const Rect kMonitor = R(0, 0, 1920, 1080);
const Rect kGame = R(108, 111, 1474, 879);  // 1366x768 client
const uint64_t kTarget = 0x1234;

Snapshot GoodSnap() {
  Snapshot s;
  s.complete = true;
  s.target = kTarget;
  s.window_alive = true;
  s.tabbed_out = false;
  s.client = kGame;
  s.monitor = kMonitor;
  return s;
}

GuardInputs Good(uint64_t now) {
  GuardInputs in;
  in.pre = GoodSnap();
  in.render = GoodSnap();
  in.desktop_front = true;
  in.frame.valid = true;
  in.frame.area = kMonitor;
  in.frame.present_ns = now - kMs;
  in.now_ns = now;
  return in;
}

// the same change in both reads of a frame
void Both(GuardInputs& in, void (*change)(Snapshot&)) {
  change(in.pre);
  change(in.render);
}

// the player tabbed out: a window of theirs over the game (rule 1)
void TabOut(Snapshot& x) {
  x.tabbed_out = true;
  x.covers = {R(500, 300, 900, 700)};
}

// back in the game
void TabIn(Snapshot& x) {
  x.tabbed_out = false;
  x.covers.clear();
}

// a live game: every frame holds a desktop image presented 1 ms before it.
// Turn off to freeze the image (a failed acquire, a stalled desktop).
bool live_frames = true;

GuardDecision Run(GuardInputs& in, SettleState& s) {
  if (live_frames) {
    in.frame.present_ns = in.now_ns - kMs;
  }
  return Decide(in, s);
}

// a settle state that has seen |in| steadily for a long time
SettleState Settled(const GuardInputs& in) {
  SettleState s;
  GuardInputs warm = in;
  for (uint64_t t = 0; t <= 800; t += 16) {
    warm.now_ns = in.now_ns - 800 * kMs + t * kMs;
    Run(warm, s);
  }
  return s;
}

// renders frames every 10 ms (steady inputs) up to |until|; returns the
// decision of the frame at |until|
GuardDecision StepTo(GuardInputs& in, SettleState& s, uint64_t until) {
  while (in.now_ns + 10 * kMs < until) {
    in.now_ns += 10 * kMs;
    Run(in, s);
  }
  in.now_ns = until;
  return Run(in, s);
}

void TestSteadyGame() {
  printf("steady, in front, uncovered, on monitor -> game, crop = client\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  GuardDecision d = Run(in, s);
  CHECK(d.show_game);
  CHECK(d.reason == Reason::kGame);
  CHECK(d.crop == R(108, 111, 1474, 879));

  printf("crop is monitor-relative (second monitor at x=1920)\n");
  GuardInputs in2 = Good(10000 * kMs);
  Both(in2, [](Snapshot& x) {
    x.monitor = R(1920, 0, 3840, 1080);
    x.client = R(2020, 100, 3300, 820);
  });
  in2.frame.area = R(1920, 0, 3840, 1080);
  SettleState s2 = Settled(in2);
  in2.now_ns += 16 * kMs;
  GuardDecision d2 = Run(in2, s2);
  CHECK(d2.show_game);
  CHECK(d2.crop == R(100, 100, 1380, 820));

  printf("borderless: crop == the whole monitor\n");
  GuardInputs in3 = Good(10000 * kMs);
  Both(in3, [](Snapshot& x) { x.client = kMonitor; });
  SettleState s3 = Settled(in3);
  in3.now_ns += 16 * kMs;
  GuardDecision d3 = Run(in3, s3);
  CHECK(d3.show_game);
  CHECK(d3.crop == kMonitor);
}

// one rule broken on an otherwise settled, good frame
GuardDecision Broken(void (*breakit)(GuardInputs&)) {
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  in.frame.present_ns = in.now_ns - kMs;
  breakit(in);
  return Decide(in, s);
}

void TestEachRule() {
  printf("rule 1: tabbed out (a window of the player's over the game) -> card\n");
  GuardDecision d = Broken([](GuardInputs& in) {
    Both(in, TabOut);
  });
  CHECK(!d.show_game && d.reason == Reason::kTabbedOut);

  printf("rule 1: tabbed out with no window in front -> card\n");
  d = Broken([](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.tabbed_out = true; });
  });
  CHECK(!d.show_game && d.reason == Reason::kTabbedOut);

  printf("rule 3: client rect not fully on the monitor -> BRB\n");
  d = Broken([](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.client = R(-10, 100, 1356, 868); });
  });
  CHECK(!d.show_game && d.reason == Reason::kOffMonitor);
  d = Broken([](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.client = R(600, 400, 1966, 1168); });
  });
  CHECK(!d.show_game && d.reason == Reason::kOffMonitor);
  printf("rule 3: an edge exactly on the monitor edge is on the monitor\n");
  GuardInputs edge = Good(10000 * kMs);
  Both(edge, [](Snapshot& x) { x.client = R(554, 312, 1920, 1080); });
  SettleState se = Settled(edge);
  edge.now_ns += 16 * kMs;
  CHECK(Run(edge, se).show_game);
  printf("rule 3: minimized (empty rect at -32000) -> BRB\n");
  d = Broken([](GuardInputs& in) {
    Both(in, [](Snapshot& x) {
      x.client = R(-32000, -32000, -32000, -32000);
    });
  });
  CHECK(!d.show_game && d.reason == Reason::kOffMonitor);

  printf("rule 4: rect at render != rect before acquire -> BRB\n");
  d = Broken([](GuardInputs& in) { in.render.client = R(110, 111, 1476, 879); });
  CHECK(!d.show_game && d.reason == Reason::kChangedSinceAcquire);
  d = Broken([](GuardInputs& in) { in.render.client = R(108, 111, 1475, 879); });
  CHECK(!d.show_game && d.reason == Reason::kChangedSinceAcquire);

  printf("rule 6: desktop focus says not in front -> BRB\n");
  d = Broken([](GuardInputs& in) { in.desktop_front = false; });
  CHECK(!d.show_game && d.reason == Reason::kDesktopUnfocused);

  printf("rule 7: window gone -> BRB\n");
  d = Broken([](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.window_alive = false; });
  });
  CHECK(!d.show_game && d.reason == Reason::kWindowGone);

  printf("several rules: the reason is the first in rule order 7,6,1,3,4\n");
  d = Broken([](GuardInputs& in) {
    Both(in, TabOut);
  });
  CHECK(d.reason == Reason::kTabbedOut);
  d = Broken([](GuardInputs& in) {
    Both(in, TabOut);
    in.render.client = R(0, 0, 10, 10);
  });
  CHECK(d.reason == Reason::kTabbedOut);
}

// Codex 4 / rule 9: every fact is read again at render; a change seen only
// there vetoes the frame
void TestRenderRecheck() {
  printf("rule 9: tabbed out seen only at render -> card\n");
  GuardDecision d =
      Broken([](GuardInputs& in) { TabOut(in.render); });
  CHECK(!d.show_game && d.reason == Reason::kTabbedOut);

  printf("rule 9: another pid in front only at render -> BRB\n");
  d = Broken([](GuardInputs& in) { TabOut(in.render); });
  CHECK(!d.show_game && d.reason == Reason::kTabbedOut);

  printf("rule 9: the window is gone at render -> BRB\n");
  d = Broken([](GuardInputs& in) { in.render.window_alive = false; });
  CHECK(!d.show_game && d.reason == Reason::kWindowGone);

  printf("rule 9: a different target at render (HWND adopted or reused), same "
         "rect -> BRB\n");
  d = Broken([](GuardInputs& in) { in.render.target = 0x5678; });
  CHECK(!d.show_game && d.reason == Reason::kChangedSinceAcquire);

  printf("rule 9: the monitor changes at render (mode change) -> BRB\n");
  d = Broken([](GuardInputs& in) { in.render.monitor = R(0, 0, 1600, 900); });
  CHECK(!d.show_game);

  printf("rule 8: a z-order walk that did not finish is unknown -> BRB\n");
  d = Broken([](GuardInputs& in) { in.pre.complete = false; });
  CHECK(!d.show_game && d.reason == Reason::kUnknown);
  d = Broken([](GuardInputs& in) { in.render.complete = false; });
  CHECK(!d.show_game && d.reason == Reason::kUnknown);

  printf("rule 9: tabbed out seen only at render restarts the settle\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  TabOut(in.render);
  Run(in, s);
  uint64_t seen = in.now_ns;
  TabIn(in.render);  // gone again by the next frame
  CHECK(!StepTo(in, s, seen + 16 * kMs).show_game);
  CHECK(!StepTo(in, s, seen + 99 * kMs).show_game);
  // the cover is gone from the next frame on: an animated transition
  CHECK(!StepTo(in, s, seen + 409 * kMs).show_game);
  CHECK(StepTo(in, s, seen + 420 * kMs).show_game);
}

// VM r1 (obs2): DWM animates a window that opens, closes, hides, minimizes
// or restores for ~200-300 ms, blending it with what is under it (the
// adopted window faded in over the desktop 116 ms after adoption). Those
// transitions settle 400 ms; moves and focus changes keep 100 ms.
void AnimatedSettle(const char* what, void (*before)(GuardInputs&),
                    void (*after)(GuardInputs&)) {
  printf("animated transition, 400 ms: %s\n", what);
  GuardInputs in = Good(10000 * kMs);
  before(in);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  after(in);
  uint64_t t0 = in.now_ns;
  Run(in, s);
  CHECK(!StepTo(in, s, t0 + 150 * kMs).show_game);
  CHECK(!StepTo(in, s, t0 + 399 * kMs).show_game);
  CHECK(StepTo(in, s, t0 + 400 * kMs).show_game);
}

void TestAnimatedSettle() {
  AnimatedSettle(
      "a cover closes (its fading ghost)",
      [](GuardInputs& in) { Both(in, TabOut); },
      [](GuardInputs& in) { Both(in, TabIn); });
  AnimatedSettle(
      "the target is restored from minimized (drawable again)",
      [](GuardInputs& in) { Both(in, [](Snapshot& x) { x.window_alive = false; }); },
      [](GuardInputs& in) { Both(in, [](Snapshot& x) { x.window_alive = true; }); });
  AnimatedSettle(
      "another window of the game adopted (it fades in)",
      [](GuardInputs&) {},
      [](GuardInputs& in) { Both(in, [](Snapshot& x) { x.target = 0x9999; }); });
  AnimatedSettle(
      "back from tabbed out (the window left over the game goes)",
      [](GuardInputs& in) { Both(in, TabOut); },
      [](GuardInputs& in) { Both(in, TabIn); });

  printf("animated transition, 400 ms: the source shown again (a restore "
         "may have run while it was hidden)\n");
  GuardInputs r = Good(10000 * kMs);
  SettleState sr = Settled(r);
  r.now_ns += 33 * kMs;
  r.reshown = true;
  Run(r, sr);
  r.reshown = false;
  uint64_t t1 = r.now_ns;
  CHECK(!StepTo(r, sr, t1 + 399 * kMs).show_game);
  CHECK(StepTo(r, sr, t1 + 400 * kMs).show_game);
}

// Codex 7: A at acquire, B at render, then A again
void TestRoundTrip() {
  printf("rule 9: A->B->A within two frames still settles 100 ms\n");
  const Rect a = kGame;
  const Rect b = R(140, 111, 1506, 879);
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  uint64_t t1 = in.now_ns + 33 * kMs;
  in.now_ns = t1;
  in.pre.client = a;
  in.render.client = b;
  GuardDecision d1 = Run(in, s);
  CHECK(!d1.show_game && d1.reason == Reason::kChangedSinceAcquire);
  in.render.client = a;  // back at A for both reads
  in.now_ns = t1 + 33 * kMs;
  GuardDecision d2 = Run(in, s);
  CHECK(!d2.show_game && d2.reason == Reason::kSettling);
  CHECK(!StepTo(in, s, t1 + 99 * kMs).show_game);
  CHECK(StepTo(in, s, t1 + 33 * kMs + 100 * kMs).show_game);
}

// Codex 5 / rule 8: frame provenance
void TestFrameProvenance() {
  printf("rule 8: no new desktop image since the change -> BRB past the "
         "settle\n");
  live_frames = false;
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);  // frozen image presented at 9999 ms
  in.now_ns += 16 * kMs;
  Both(in, TabOut);  // Notepad on top
  Decide(in, s);
  Both(in, TabIn);  // and gone again
  uint64_t back = in.now_ns + 16 * kMs;
  in.now_ns = back;
  Decide(in, s);
  // the acquire keeps timing out: the held image is from before the change
  GuardDecision d = StepTo(in, s, back + 500 * kMs);
  CHECK(!d.show_game && d.reason == Reason::kStaleFrame);
  printf("rule 8: a new desktop image after the change -> game\n");
  in.frame.present_ns = back + 510 * kMs;
  d = StepTo(in, s, back + 520 * kMs);
  CHECK(d.show_game);
  printf("rule 8: a still desktop keeps the approved image (no change since "
         "it)\n");
  d = StepTo(in, s, back + 2000 * kMs);
  CHECK(d.show_game);

  printf("rule 8: no desktop image at all since start -> BRB\n");
  GuardInputs f = Good(5000 * kMs);
  f.frame.present_ns = 0;
  SettleState sf;
  CHECK(!StepTo(f, sf, 5300 * kMs).show_game);
  CHECK(StepTo(f, sf, 5300 * kMs).reason == Reason::kStaleFrame);
  live_frames = true;

  // Codex review 2: the last image a window paints after a move can arrive
  // between the pre-acquire read and the render read of the change frame
  printf("rule 8: a change seen before the acquire: an image presented after "
         "that read counts\n");
  live_frames = false;
  GuardInputs a = Good(10000 * kMs);
  SettleState sa = Settled(a);
  uint64_t t = a.now_ns + 33 * kMs;
  a.pre_ns = t - 5 * kMs;
  a.now_ns = t;
  Both(a, [](Snapshot& x) { x.client = R(200, 111, 1566, 879); });
  a.frame.present_ns = t - 2 * kMs;  // after the pre read, before the render
  Decide(a, sa);
  a.pre_ns = 0;
  CHECK(StepTo(a, sa, t + 200 * kMs).show_game);
  printf("rule 8: a change seen only at render: an image from before that "
         "read stays out\n");
  GuardInputs b2 = Good(10000 * kMs);
  SettleState sb2 = Settled(b2);
  b2.now_ns += 33 * kMs;
  b2.pre_ns = b2.now_ns - 5 * kMs;
  b2.render.client = R(200, 111, 1566, 879);  // the pre read still saw A
  b2.frame.present_ns = b2.now_ns - 2 * kMs;
  Decide(b2, sb2);
  b2.pre_ns = 0;
  b2.pre.client = b2.render.client;
  GuardDecision db = StepTo(b2, sb2, b2.now_ns + 200 * kMs);
  CHECK(!db.show_game && db.reason == Reason::kStaleFrame);
  printf("rule 8: the first frame (or a re-show): an image presented after "
         "the matching pre read counts\n");
  GuardInputs st = Good(5000 * kMs);
  SettleState sst;
  st.pre_ns = st.now_ns - 5 * kMs;
  st.frame.present_ns = st.now_ns - 2 * kMs;
  Decide(st, sst);
  st.pre_ns = 0;
  CHECK(StepTo(st, sst, 5200 * kMs).show_game);
  GuardInputs rs = Good(10000 * kMs);
  SettleState srs = Settled(rs);
  rs.now_ns += 33 * kMs;
  rs.reshown = true;
  rs.pre_ns = rs.now_ns - 5 * kMs;
  rs.frame.present_ns = rs.now_ns - 2 * kMs;
  Decide(rs, srs);
  rs.reshown = false;
  rs.pre_ns = 0;
  CHECK(StepTo(rs, srs, rs.now_ns + 450 * kMs).show_game);  // re-show: 400 ms
  live_frames = true;

  printf("rule 8: the capture holds no image -> BRB\n");
  d = Broken([](GuardInputs& in2) { in2.frame.valid = false; });
  CHECK(!d.show_game && d.reason == Reason::kCaptureMismatch);
  printf("rule 8: the image is not the monitor's size -> BRB\n");
  d = Broken([](GuardInputs& in2) { in2.frame.area = R(0, 0, 1280, 720); });
  CHECK(!d.show_game && d.reason == Reason::kCaptureMismatch);
  printf("rule 8: the image is another monitor (origin differs) -> BRB\n");
  d = Broken([](GuardInputs& in2) {
    in2.frame.area = R(1920, 0, 3840, 1080);
  });
  CHECK(!d.show_game && d.reason == Reason::kCaptureMismatch);
}

// rule 5: BRB until 100 ms after the last change of any input
void SettleAfter(const char* what, void (*change)(GuardInputs&)) {
  printf("rule 5: settle after %s\n", what);
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  uint64_t t0 = in.now_ns + 16 * kMs;
  in.now_ns = t0;
  change(in);
  Run(in, s);  // the change frame (may be BRB for its own rule)
  // the change is undone or holds; either way 100 ms of BRB follows it
  bool all_brb = true;
  for (uint64_t t = 16; t < 100; t += 16) {
    in.now_ns = t0 + t * kMs;
    GuardDecision d = Run(in, s);
    if (d.show_game) {
      all_brb = false;
    }
  }
  CHECK(all_brb);
  in.now_ns = t0 + 100 * kMs;
  GuardDecision d = Run(in, s);
  CHECK(d.show_game || d.reason != Reason::kSettling);
}

void TestSettle() {
  SettleAfter("a move (rect changes and stays)", [](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.client = R(200, 111, 1566, 879); });
  });
  SettleAfter("a resize", [](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.client = R(108, 111, 1374, 829); });
  });

  printf("rule 5: back in front after alt-tab -> 400 ms of the card (P3 "
         "stale Notepad frame)\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  uint64_t t = in.now_ns;
  Both(in, TabOut);
  for (int i = 0; i < 30; i++) {
    t += 16 * kMs;
    in.now_ns = t;
    if (Run(in, s).show_game) {
      failures++;
      printf("FAIL: game shown while Notepad in front\n");
    }
  }
  Both(in, TabIn);
  uint64_t back = t + 16 * kMs;
  in.now_ns = back;
  GuardDecision d = Run(in, s);
  CHECK(!d.show_game && d.reason == Reason::kSettling);
  d = StepTo(in, s, back + 33 * kMs);  // P3 saw the stale frame 2 ticks later
  CHECK(!d.show_game && d.reason == Reason::kSettling);
  CHECK(!StepTo(in, s, back + 399 * kMs).show_game);
  CHECK(StepTo(in, s, back + 400 * kMs).show_game);

  SettleAfter("the player tabs out", [](GuardInputs& in) {
    Both(in, TabOut);
  });
  SettleAfter("back on the monitor", [](GuardInputs& in) {
    Both(in, [](Snapshot& x) { x.client = R(-10, 100, 1356, 868); });
  });
  SettleAfter("desktop focus back", [](GuardInputs& in) {
    in.desktop_front = false;
  });

  printf("rule 5: the change frame then steady inputs: the cover leaving "
         "settles 400 ms\n");
  GuardInputs m = Good(10000 * kMs);
  SettleState sm = Settled(m);
  m.now_ns += 16 * kMs;
  Both(m, TabOut);
  Run(m, sm);
  uint64_t change = m.now_ns;
  // cover leaves on the next frame: that is a change too
  Both(m, TabIn);
  m.now_ns = change + 16 * kMs;
  CHECK(!Run(m, sm).show_game);
  CHECK(!StepTo(m, sm, change + 16 * kMs + 399 * kMs).show_game);
  CHECK(StepTo(m, sm, change + 16 * kMs + 400 * kMs).show_game);

  printf("rule 5: first frame after start settles\n");
  GuardInputs f = Good(5000 * kMs);
  SettleState sf;
  GuardDecision df = Run(f, sf);
  CHECK(!df.show_game && df.reason == Reason::kSettling);
  f.now_ns += 50 * kMs;
  CHECK(!Run(f, sf).show_game);
  f.now_ns += 50 * kMs;
  CHECK(Run(f, sf).show_game);

  printf("rule 5: a long render gap (2 s) settles\n");
  GuardInputs g = Good(10000 * kMs);
  SettleState sg = Settled(g);
  g.now_ns += 2000 * kMs;  // not rendered for 2 s, inputs look the same
  GuardDecision dg = Run(g, sg);
  CHECK(!dg.show_game && dg.reason == Reason::kSettling);
  g.now_ns += 16 * kMs;
  CHECK(!Run(g, sg).show_game);
  printf("rule 5: a normal 33 ms frame gap (30 fps) does not settle\n");
  GuardInputs h = Good(10000 * kMs);
  SettleState sh = Settled(h);
  h.now_ns += 33 * kMs;
  CHECK(Run(h, sh).show_game);
  printf("rule 5: render lag (VM r1 at 150%%: 57%% lagged frames) does not "
         "settle on its own\n");
  bool lag_ok = true;
  for (int i = 0; i < 20; i++) {
    h.now_ns += (i % 2 ? 66 : 133) * kMs;  // frames 66-133 ms apart
    if (!Run(h, sh).show_game) {
      lag_ok = false;
    }
  }
  CHECK(lag_ok);
  printf("rule 5: the source was hidden since the last frame (desktop BRB "
         "shown and back) -> settle\n");
  GuardInputs r = Good(10000 * kMs);
  SettleState sr = Settled(r);
  r.now_ns += 33 * kMs;
  r.reshown = true;
  GuardDecision dr = Run(r, sr);
  CHECK(!dr.show_game && dr.reason == Reason::kSettling);
  r.reshown = false;
  uint64_t reshown_at = r.now_ns;
  CHECK(!StepTo(r, sr, reshown_at + 99 * kMs).show_game);
  CHECK(StepTo(r, sr, reshown_at + 400 * kMs).show_game);
  printf("rule 5: a clock going backwards settles\n");
  GuardInputs b = Good(10000 * kMs);
  SettleState sb = Settled(b);
  b.now_ns -= 5 * kMs;
  CHECK(!Run(b, sb).show_game);
}

// ---------------------------------------------------------------------------
// rule 2 facts: the desktop's first_occluder table

const uint32_t kGamePid = 42;

WindowFacts Window(uint32_t pid, Rect rect, const char* cls) {
  WindowFacts w;
  w.pid = pid;
  w.rect = rect;
  w.visible = true;
  w.class_name = cls;
  return w;
}

WindowFacts Pip() {
  return Window(7, R(1500, 780, 1900, 1005), "Chrome_WidgetWin_1");
}

void TestOccluder() {
  using follow_window::FirstOccluder;
  using follow_window::IsOccluder;
  const Rect game = kMonitor;

  printf("a window of another process over the game occludes it\n");
  CHECK(IsOccluder(kGamePid, game, Pip()));
  CHECK(FirstOccluder(kGamePid, game, {Pip()}) == 0);
  printf("nothing above -> none\n");
  CHECK(FirstOccluder(kGamePid, game, {}) == -1);

  printf("the first drawing window is named when several are above\n");
  WindowFacts hidden = Pip();
  hidden.visible = false;
  WindowFacts notepad = Window(9, R(100, 100, 900, 700), "Notepad");
  CHECK(FirstOccluder(kGamePid, game, {hidden, notepad, Pip()}) == 1);

  printf("windows that put no other pixels in the video are ignored\n");
  WindowFacts same_pid = Pip();
  same_pid.pid = kGamePid;
  CHECK(!IsOccluder(kGamePid, game, same_pid));
  WindowFacts overlay = Window(11, kMonitor, "CEF-OSC-WIDGET");
  overlay.click_through = true;
  CHECK(!IsOccluder(kGamePid, game, overlay));
  WindowFacts panel = Pip();
  panel.excluded_from_capture = true;
  CHECK(!IsOccluder(kGamePid, game, panel));
  WindowFacts cloaked = Window(12, kMonitor, "Windows.UI.Core.CoreWindow");
  cloaked.cloaked = true;
  CHECK(!IsOccluder(kGamePid, game, cloaked));
  WindowFacts minimized = Pip();
  minimized.minimized = true;
  CHECK(!IsOccluder(kGamePid, game, minimized));
  CHECK(!IsOccluder(kGamePid, game, hidden));
  CHECK(!IsOccluder(kGamePid, game, Window(13, R(500, 500, 500, 700), "Zero")));

  printf("a layered window read as alpha 0 is ignored; nonzero or unknown "
         "alpha still occludes\n");
  WindowFacts zero = Pip();
  zero.zero_alpha = true;
  CHECK(!IsOccluder(kGamePid, game, zero));
  CHECK(FirstOccluder(kGamePid, game, {zero, notepad}) == 1);
  WindowFacts nonzero = Pip();  // LWA_ALPHA with alpha > 0
  CHECK(IsOccluder(kGamePid, game, nonzero));
  WindowFacts unknown = Pip();  // GetLayeredWindowAttributes failed
  CHECK(IsOccluder(kGamePid, game, unknown));

  printf("zero_alpha only from a read that says LWA_ALPHA with alpha 0\n");
  using follow_window::kLwaAlpha;
  using follow_window::ZeroAlpha;
  CHECK(ZeroAlpha(true, 0, kLwaAlpha));
  CHECK(ZeroAlpha(true, 0, kLwaAlpha | 0x1));  // plus LWA_COLORKEY
  CHECK(!ZeroAlpha(true, 1, kLwaAlpha));       // nonzero
  CHECK(!ZeroAlpha(true, 255, kLwaAlpha));
  CHECK(!ZeroAlpha(false, 0, kLwaAlpha));      // unknown: the call failed
  CHECK(!ZeroAlpha(true, 0, 0x1));             // colour key only
  CHECK(!ZeroAlpha(true, 0, 0));               // no flags

  printf("a window beside the game, or touching its edge, is ignored\n");
  const Rect small_game = R(0, 0, 1280, 720);
  CHECK(!IsOccluder(kGamePid, small_game, Window(7, R(1300, 0, 1900, 500), "B")));
  CHECK(!IsOccluder(kGamePid, small_game, Window(7, R(1280, 0, 1900, 500), "B")));
  CHECK(IsOccluder(kGamePid, small_game, Window(7, R(1279, 0, 1900, 500), "B")));

  printf("the taskbar over the game's bottom edge counts\n");
  CHECK(IsOccluder(kGamePid, R(162, 92, 1698, 1031),
                   Window(3, R(0, 1020, 1920, 1080), "Shell_TrayWnd")));
}

// ---------------------------------------------------------------------------
// rule 7 facts

void TestResolveTarget() {
  using follow_window::ResolveTarget;
  using follow_window::TargetFacts;
  printf("rule 7: a live, drawable window of the game is kept\n");
  TargetFacts f;
  f.target = 0x1234;
  f.target_alive = true;
  f.target_drawable = true;
  f.game_pid = kGamePid;
  f.foreground = 0x9999;
  f.foreground_pid = 7;
  f.foreground_drawable = true;
  auto r = ResolveTarget(f);
  CHECK(r.target == 0x1234 && !r.adopted && !r.gone);

  printf("rule 7: gone, the foreground window is the game's pid -> adopt\n");
  f.target_alive = false;
  f.target_drawable = false;
  f.foreground_pid = kGamePid;
  r = ResolveTarget(f);
  CHECK(r.target == 0x9999 && r.adopted && !r.gone);

  printf("rule 7: gone, foreground is another pid -> BRB\n");
  f.foreground_pid = 7;
  r = ResolveTarget(f);
  CHECK(r.gone && r.target == 0);

  printf("rule 7: gone, no foreground window -> BRB\n");
  f.foreground = 0;
  f.foreground_pid = 0;
  r = ResolveTarget(f);
  CHECK(r.gone);

  printf("rule 7: the start HWND never was a window (pid 0) -> BRB\n");
  TargetFacts z;
  z.target = 0x1234;
  z.target_alive = false;
  z.game_pid = 0;
  z.foreground = 0x9999;
  z.foreground_pid = 0;
  z.foreground_drawable = true;
  CHECK(ResolveTarget(z).gone);

  // Codex 8: a live HWND that draws nothing is not a game picture
  printf("rule 7: alive but hidden, a drawable window of the game in front "
         "-> adopt it\n");
  TargetFacts h;
  h.target = 0x1234;
  h.target_alive = true;
  h.target_drawable = false;  // hidden, cloaked or minimized
  h.game_pid = kGamePid;
  h.foreground = 0x9999;
  h.foreground_pid = kGamePid;
  h.foreground_drawable = true;
  r = ResolveTarget(h);
  CHECK(r.target == 0x9999 && r.adopted && !r.gone);
  printf("rule 7: alive but hidden, another pid in front -> BRB\n");
  h.foreground_pid = 7;
  r = ResolveTarget(h);
  CHECK(r.gone && r.target == 0);
  printf("rule 7: alive but hidden, the game's other window in front is not "
         "drawable either -> BRB\n");
  h.foreground_pid = kGamePid;
  h.foreground_drawable = false;
  CHECK(ResolveTarget(h).gone);
  printf("rule 7: the hidden target itself is the foreground (minimized game "
         "still active) -> BRB\n");
  h.foreground = 0x1234;
  h.foreground_drawable = false;
  CHECK(ResolveTarget(h).gone);
}

// popup/RESULT.md Q3 design 3: EVT_DISPLAY_SOURCE_CHANGED per reason change
void TestSourceEvent() {
  using follow_window::ReasonKey;
  using follow_window::ReasonNotifier;
  printf("event payload: source, reason key, follow\n");
  OBSDataAutoRelease brb = obs_data_create();
  settings::FillFollowWindowSourceEvent(brb, false, ReasonKey(Reason::kTabbedOut));
  std::string jb = obs_data_get_json(brb);
  printf("  %s\n", jb.c_str());
  CHECK(std::string(obs_data_get_string(brb, "source")) == "brb");
  CHECK(std::string(obs_data_get_string(brb, "reason")) == "not_foreground");
  CHECK(obs_data_get_bool(brb, "follow"));
  OBSDataAutoRelease game = obs_data_create();
  settings::FillFollowWindowSourceEvent(game, true, ReasonKey(Reason::kGame));
  CHECK(std::string(obs_data_get_string(game, "source")) == "monitor");
  CHECK(std::string(obs_data_get_string(game, "reason")) == "game");
  CHECK(obs_data_get_bool(game, "follow"));

  printf("event: once per reason change over a run of frames, never per "
         "frame\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s;
  ReasonNotifier n;
  int sent = 0;
  std::string keys;
  auto frame = [&]() {
    GuardDecision d = Run(in, s);
    if (n.Changed(d.reason)) {
      sent++;
      keys += std::string(ReasonKey(d.reason)) + " ";
    }
  };
  for (int i = 0; i < 30; i++) {  // settling, then game
    in.now_ns += 10 * kMs;
    frame();
  }
  Both(in, TabOut);
  for (int i = 0; i < 30; i++) {  // covered for 300 ms
    in.now_ns += 10 * kMs;
    frame();
  }
  Both(in, TabIn);
  for (int i = 0; i < 50; i++) {  // settling (400 ms), then game again
    in.now_ns += 10 * kMs;
    frame();
  }
  printf("  sent %d: %s\n", sent, keys.c_str());
  CHECK(sent == 5);
  CHECK(keys == "settling game not_foreground settling game ");
}

// ---------------------------------------------------------------------------
// rule 1 (rec135): tabbed out by what covers the game, not by focus alone

void TestCoverGeometry() {
  using follow_window::CoveredPercent;
  using follow_window::Grow;
  using follow_window::Intersect;
  using follow_window::MarginPx;
  using follow_window::OcclusionArea;
  using follow_window::kCoverMarginDip;
  printf("cover geometry: grow, intersect, margin by DPI\n");
  CHECK(Grow(R(100, 100, 200, 150), 10) == R(90, 90, 210, 160));
  CHECK(Grow(R(100, 100, 200, 150), 0) == R(100, 100, 200, 150));
  CHECK(Intersect(R(0, 0, 100, 100), R(50, 60, 150, 160)) == R(50, 60, 100, 100));
  CHECK(Intersect(R(0, 0, 100, 100), R(100, 0, 200, 100)).empty());  // touching
  CHECK(Intersect(R(0, 0, 100, 100), R(300, 300, 400, 400)).empty());
  CHECK(MarginPx(96) == kCoverMarginDip);
  CHECK(MarginPx(144) == (kCoverMarginDip * 3 + 1) / 2);  // 150%, rounded up
  CHECK(MarginPx(120) == (kCoverMarginDip * 120 + 95) / 96);  // 125%
  CHECK(MarginPx(192) == kCoverMarginDip * 2);
  CHECK(MarginPx(0) == -1);
  printf("a window whose grown bounds reach the client counts as covering\n");
  const Rect area = OcclusionArea(kGame, 20, kMonitor);
  CHECK(area == Grow(kGame, 20));
  WindowFacts beside;
  beside.pid = 99;
  beside.visible = true;
  beside.rect = R(kGame.right + 10, 300, kGame.right + 300, 500);  // 10 px off
  CHECK(!follow_window::IsOccluder(7, kGame, beside));
  CHECK(follow_window::IsOccluder(7, area, beside));
  beside.rect = R(kGame.right + 20, 300, kGame.right + 300, 500);  // touching
  CHECK(!follow_window::IsOccluder(7, area, beside));

  printf("second monitor: the margin never reaches past the recorded "
         "monitor (a window maximized next door does not cover a "
         "fullscreen game)\n");
  const Rect full = OcclusionArea(kMonitor, 32, kMonitor);
  CHECK(full == kMonitor);
  WindowFacts next_door;
  next_door.pid = 99;
  next_door.visible = true;
  next_door.rect = R(1920, 0, 3840, 1040);  // maximized on the right monitor
  CHECK(follow_window::IsOccluder(7, Grow(kMonitor, 32), next_door));  // was
  CHECK(!follow_window::IsOccluder(7, full, next_door));
  next_door.rect = R(1900, 0, 3840, 1040);  // dragged 20 px onto the game
  CHECK(follow_window::IsOccluder(7, full, next_door));

  printf("covered share for the log\n");
  CHECK(CoveredPercent(R(0, 0, 960, 1080), kMonitor) == 50);
  CHECK(CoveredPercent(R(1900, 0, 3840, 1040), kMonitor) == 2);  // rounded up
  CHECK(CoveredPercent(R(1920, 0, 3840, 1040), kMonitor) == 0);
  CHECK(CoveredPercent(R(-100, -100, 4000, 4000), kMonitor) == 100);
}

void TestTabbedOut() {
  using follow_window::FrontFacts;
  using follow_window::IsDepartureCover;
  using follow_window::IsTaskSwitcherUi;
  using follow_window::TabbedOut;
  printf("rule 1: the game in front is not tabbed out by what covers it\n");
  FrontFacts f;
  f.foreground_is_game = true;
  CHECK(!TabbedOut(f));
  f.departure_cover = true;  // never looked for in front, never counts
  CHECK(!TabbedOut(f));
  printf("rule 1: ... except by the alt-tab view (drawn a moment before "
         "Windows moves the foreground to it)\n");
  f.switcher_cover = true;
  CHECK(TabbedOut(f));

  printf("rule 1: another window in front on another monitor (or none for a "
         "moment), nothing of the player's over the game -> still the game "
         "(second monitor)\n");
  f = FrontFacts();
  CHECK(!TabbedOut(f));
  printf("rule 1: ... and a window over the game that means they left -> "
         "tabbed out (alt-tab, Start, a window dragged over it)\n");
  f.departure_cover = true;
  CHECK(TabbedOut(f));
  f = FrontFacts();
  f.switcher_cover = true;
  CHECK(TabbedOut(f));

  printf("departure covers: the foreground window in any band; else only "
         "the normal band\n");
  WindowFacts normal;
  WindowFacts topmost;
  topmost.topmost = true;
  CHECK(IsDepartureCover(normal, true, false));    // alt-tab to Notepad
  CHECK(IsDepartureCover(topmost, true, false));   // Task Manager on top, in front
  CHECK(IsDepartureCover(normal, true, true));     // Start / Action Center
  CHECK(IsDepartureCover(normal, false, false));   // left over the game, then
                                                   // a click on monitor 2
  CHECK(!IsDepartureCover(topmost, false, false)); // overlay (Discord, Epic Pen)
  CHECK(!IsDepartureCover(normal, false, true));   // a toast
  CHECK(!IsDepartureCover(topmost, false, true));

  printf("the task-switching UI: alt-tab, Task View, taskbar previews, Start "
         "and Search; not toasts, overlays or the taskbar\n");
  CHECK(IsTaskSwitcherUi("XamlExplorerHostIslandWindow", ""));  // 11 alt-tab
  CHECK(IsTaskSwitcherUi("MultitaskingViewFrame", ""));         // 10 alt-tab
  CHECK(IsTaskSwitcherUi("TaskSwitcherWnd", ""));               // classic
  CHECK(IsTaskSwitcherUi("TaskListThumbnailWnd", ""));
  CHECK(IsTaskSwitcherUi("Windows.UI.Core.CoreWindow",
                         "StartMenuExperienceHost.exe"));
  CHECK(IsTaskSwitcherUi("Windows.UI.Core.CoreWindow", "searchhost.EXE"));
  CHECK(IsTaskSwitcherUi("Windows.UI.Core.CoreWindow", "SearchApp.exe"));
  CHECK(!IsTaskSwitcherUi("Windows.UI.Core.CoreWindow",
                          "ShellExperienceHost.exe"));  // a toast
  CHECK(!IsTaskSwitcherUi("Windows.UI.Core.CoreWindow", ""));
  CHECK(!IsTaskSwitcherUi("Windows.UI.Core.CoreWindow", "SearchHost.exe.bak"));
  CHECK(!IsTaskSwitcherUi("Shell_TrayWnd", "explorer.exe"));
  CHECK(!IsTaskSwitcherUi("Chrome_WidgetWin_1", "Discord.exe"));
  CHECK(!IsTaskSwitcherUi("HwndWrapper[epicpen;;1]", "EpicPen.exe"));
}

// Kyle's cases (2026-12-01) through the whole decision: what the reads
// report for each, and what the video shows
void TestKyleCases() {
  printf("game in front, a toast or overlay over it: the game, no box "
         "(overlays never make the reads tabbed out in front)\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  GuardDecision d = Run(in, s);
  CHECK(d.show_game && d.reason == Reason::kGame);

  printf("a click on the second monitor (only the front changes): no settle, "
         "not one card frame\n");
  // the reads say the same (the front is not part of the snapshot)
  bool all_game = true;
  for (int i = 0; i < 60; i++) {
    in.now_ns += 16 * kMs;
    if (!Run(in, s).show_game) {
      all_game = false;
    }
  }
  CHECK(all_game);

  printf("alt-tab to a window on the game's monitor: the card at once, "
         "and 400 ms after coming back\n");
  Both(in, TabOut);
  in.now_ns += 16 * kMs;
  const uint64_t out = in.now_ns;
  d = Run(in, s);
  CHECK(!d.show_game && d.reason == Reason::kTabbedOut);
  CHECK(StepTo(in, s, out + 5000 * kMs).reason == Reason::kTabbedOut);
  Both(in, TabIn);
  const uint64_t back = out + 5016 * kMs;
  in.now_ns = back;
  d = Run(in, s);
  CHECK(!d.show_game && d.reason == Reason::kSettling);
  CHECK(!StepTo(in, s, back + 399 * kMs).show_game);
  CHECK(StepTo(in, s, back + 400 * kMs).show_game);

  printf("the game minimized: the card (window gone)\n");
  d = Broken([](GuardInputs& x) {
    Both(x, [](Snapshot& y) { y.window_alive = false; });
  });
  CHECK(!d.show_game && d.reason == Reason::kWindowGone);

  printf("the tabbed-out key is the one desktops know (not_foreground); "
         "occluded and masked are never sent\n");
  CHECK(std::string(follow_window::ReasonKey(Reason::kTabbedOut)) ==
        "not_foreground");
}

// ---------------------------------------------------------------------------
// nocard: every hidden frame is the same plain black card with no text, for
// any reason. player_away (cardlabel) only picks the decision log wording:
// "tabbed out card" when the player left the game, else "blank card"

using follow_window::Shown;
using follow_window::ShownFor;

Shown ShownOf(const GuardDecision& d) {
  return ShownFor(d, true);
}

void Minimize(Snapshot& x) {
  x.window_alive = false;
  x.target_minimized = true;
}

void TestCardLabel() {
  printf("nocard: the card is opaque black\n");
  CHECK(tabbed_out_card::kBackground == 0xFF000000u);

  printf("cardlabel: in the game -> the game, no card\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.now_ns += 16 * kMs;
  GuardDecision d = Run(in, s);
  CHECK(d.reason == Reason::kGame && ShownOf(d) == Shown::kGame);
  printf("cardlabel: a game decision whose pixels could not be drawn -> the "
         "card\n");
  CHECK(ShownFor(d, false) == Shown::kCard);

  printf("cardlabel: tabbed out -> the card, no text\n");
  d = Broken([](GuardInputs& x) { Both(x, TabOut); });
  CHECK(d.reason == Reason::kTabbedOut && ShownOf(d) == Shown::kCard);
  CHECK(d.player_away);  // logged as "tabbed out card"
  d = Broken([](GuardInputs& x) { TabOut(x.render); });  // seen at render
  CHECK(d.reason == Reason::kTabbedOut && ShownOf(d) == Shown::kCard);

  printf("cardlabel: the desktop says unfocused -> the card, no text\n");
  d = Broken([](GuardInputs& x) { x.desktop_front = false; });
  CHECK(d.reason == Reason::kDesktopUnfocused &&
        ShownOf(d) == Shown::kCard);

  printf("cardlabel: the game minimized (window gone, still there) -> "
         "the card, no text\n");
  d = Broken([](GuardInputs& x) { Both(x, Minimize); });
  CHECK(d.reason == Reason::kWindowGone && ShownOf(d) == Shown::kCard);
  d = Broken([](GuardInputs& x) { Minimize(x.render); });  // minimized at render
  CHECK(d.reason == Reason::kWindowGone && ShownOf(d) == Shown::kCard);

  printf("cardlabel: window destroyed or hidden -> the card\n");
  d = Broken([](GuardInputs& x) {
    Both(x, [](Snapshot& y) { y.window_alive = false; });
  });
  CHECK(d.reason == Reason::kWindowGone && ShownOf(d) == Shown::kCard);
  printf("cardlabel: one read minimized, the other destroyed -> the card\n");
  d = Broken([](GuardInputs& x) {
    Minimize(x.pre);
    x.render.window_alive = false;
  });
  CHECK(d.reason == Reason::kWindowGone && ShownOf(d) == Shown::kCard);

  printf("cardlabel: unknown read -> the card\n");
  d = Broken([](GuardInputs& x) { x.pre.complete = false; });
  CHECK(d.reason == Reason::kUnknown && ShownOf(d) == Shown::kCard);

  printf("cardlabel: off the monitor -> the card\n");
  d = Broken([](GuardInputs& x) {
    Both(x, [](Snapshot& y) { y.client = R(-10, 100, 1356, 868); });
  });
  CHECK(d.reason == Reason::kOffMonitor && ShownOf(d) == Shown::kCard);

  printf("cardlabel: changed since acquire -> the card\n");
  d = Broken([](GuardInputs& x) { x.render.client = R(110, 111, 1476, 879); });
  CHECK(d.reason == Reason::kChangedSinceAcquire &&
        ShownOf(d) == Shown::kCard);

  printf("cardlabel: capture mismatch (no image, wrong size) -> the card\n");
  d = Broken([](GuardInputs& x) { x.frame.valid = false; });
  CHECK(d.reason == Reason::kCaptureMismatch && ShownOf(d) == Shown::kCard);
  CHECK(!d.player_away);  // logged as "blank card"
  d = Broken([](GuardInputs& x) { x.frame.area = R(0, 0, 1280, 720); });
  CHECK(d.reason == Reason::kCaptureMismatch && ShownOf(d) == Shown::kCard);

  printf("cardlabel: settling -> the card\n");
  GuardInputs st = Good(10000 * kMs);
  SettleState sst = Settled(st);
  st.now_ns += 16 * kMs;
  Both(st, [](Snapshot& x) { x.client = R(200, 111, 1566, 879); });  // moved
  d = Run(st, sst);
  CHECK(d.reason == Reason::kSettling && ShownOf(d) == Shown::kCard);

  printf("cardlabel: no new desktop image (stale frame, the AMD access-lost "
         "case) -> the card\n");
  live_frames = false;
  GuardInputs sf = Good(5000 * kMs);
  sf.frame.present_ns = 0;
  SettleState ssf;
  d = StepTo(sf, ssf, 5300 * kMs);
  CHECK(d.reason == Reason::kStaleFrame && ShownOf(d) == Shown::kCard);
  live_frames = true;

  printf("cardlabel: minimized only picks the log wording: it changes no decision "
         "and restarts no settle\n");
  GuardInputs m = Good(10000 * kMs);
  SettleState sm = Settled(m);
  m.now_ns += 16 * kMs;
  Both(m, [](Snapshot& x) { x.target_minimized = true; });
  d = Run(m, sm);
  CHECK(d.show_game && d.reason == Reason::kGame);
}

// The AMD case: the capture keeps failing while the player is in the game,
// then they tab out and back. Every frame is a card (never the game), and the
// log wording follows the reason on the very frame it changes; the card is
// the same plain black throughout.
void TestCardLabelSwap() {
  printf("cardlabel: in the game with a broken capture -> the card\n");
  GuardInputs in = Good(10000 * kMs);
  SettleState s = Settled(in);
  in.frame.valid = false;  // DXGI lost access: no image
  bool ok = true;
  bool any_game = false;
  for (int i = 0; i < 30; i++) {
    in.now_ns += 16 * kMs;
    GuardDecision d = Run(in, s);
    any_game |= d.show_game;
    ok &= d.reason == Reason::kCaptureMismatch &&
          ShownOf(d) == Shown::kCard;
  }
  CHECK(ok);

  printf("cardlabel: tab out with the capture still broken -> the card, no "
         "text, from the first frame\n");
  Both(in, TabOut);
  ok = true;
  for (int i = 0; i < 30; i++) {
    in.now_ns += 16 * kMs;
    GuardDecision d = Run(in, s);
    any_game |= d.show_game;
    ok &= d.reason == Reason::kTabbedOut &&
          ShownOf(d) == Shown::kCard;
  }
  CHECK(ok);

  printf("cardlabel: back in the game, capture still broken -> the card "
         "from the first frame\n");
  Both(in, TabIn);
  ok = true;
  for (int i = 0; i < 30; i++) {
    in.now_ns += 16 * kMs;
    GuardDecision d = Run(in, s);
    any_game |= d.show_game;
    ok &= d.reason == Reason::kCaptureMismatch &&
          ShownOf(d) == Shown::kCard;
  }
  CHECK(ok);

  printf("cardlabel: out again -> the card at once; no frame of game "
         "in the whole sequence\n");
  Both(in, TabOut);
  in.now_ns += 16 * kMs;
  GuardDecision d = Run(in, s);
  any_game |= d.show_game;
  CHECK(ShownOf(d) == Shown::kCard);
  CHECK(!any_game);

  printf("cardlabel: the capture recovers while out, then back in -> the "
         "card while it settles (400 ms), then the game\n");
  in.frame.valid = true;
  for (int i = 0; i < 10; i++) {
    in.now_ns += 16 * kMs;
    d = Run(in, s);
    any_game |= d.show_game;
  }
  CHECK(!any_game && ShownOf(d) == Shown::kCard);
  Both(in, TabIn);
  in.now_ns += 16 * kMs;
  const uint64_t back = in.now_ns;
  d = Run(in, s);
  CHECK(d.reason == Reason::kSettling && ShownOf(d) == Shown::kCard);
  d = StepTo(in, s, back + 399 * kMs);
  CHECK(!d.show_game && ShownOf(d) == Shown::kCard);
  d = StepTo(in, s, back + 400 * kMs);
  CHECK(ShownOf(d) == Shown::kGame);
}

// ---------------------------------------------------------------------------
// nocard: after a return the last game frame is held, never black, while the
// game is in front; while away it is the card; the held frame is always one
// drawn before the player left

using follow_window::GameDrawn;
using follow_window::HoldLastGame;
using follow_window::HoldState;

// one rendered frame the way the filter does it: decide, pick the hold, draw
struct Sim {
  SettleState settle;
  HoldState hold;
  uint64_t last_game_ns = 0;  // when the frame in the held texture was drawn
};

Shown Frame(GuardInputs& in, Sim& sim) {
  GuardDecision d = Run(in, sim.settle);
  d.hold_last_game =
      HoldLastGame(d, in.render.target, sim.hold) && sim.hold.have_frame;
  const Shown shown = ShownFor(d, true, sim.hold.have_frame);
  if (shown == Shown::kGame) {
    GameDrawn(in.render.target, sim.hold);
    sim.last_game_ns = in.now_ns;
  }
  return shown;
}

struct Tally {
  int game = 0;
  int held = 0;
  int card = 0;
  bool held_after_leaving = false;  // a held frame drawn after |left_ns|
};

// |frames| frames 16 ms apart; |left_ns|: when the player left
Tally Frames(GuardInputs& in, Sim& sim, int frames, uint64_t left_ns) {
  Tally t;
  for (int i = 0; i < frames; i++) {
    in.now_ns += 16 * kMs;
    const Shown s = Frame(in, sim);
    t.game += s == Shown::kGame;
    t.card += s == Shown::kCard;
    if (s == Shown::kHeldGame) {
      t.held++;
      t.held_after_leaving |= sim.last_game_ns >= left_ns;
    }
  }
  return t;
}

// in the game, then |leave| for 0.5 s, then |back|: returns what the 1 s
// after the return showed (|away| gets what the time away showed)
Tally LeaveAndReturn(void (*leave)(GuardInputs&), void (*back)(GuardInputs&),
                     Tally* away) {
  GuardInputs in = Good(10000 * kMs);
  Sim sim;
  sim.settle = Settled(in);
  Tally before = Frames(in, sim, 5, 0);
  CHECK(before.game == 5);
  const uint64_t left = in.now_ns + 1;  // frames after this are away
  leave(in);
  *away = Frames(in, sim, 30, left);
  back(in);
  return Frames(in, sim, 60, left);
}

void TabOutBoth(GuardInputs& in) { Both(in, TabOut); }
void TabInBoth(GuardInputs& in) { Both(in, TabIn); }
void Unfocus(GuardInputs& in) { in.desktop_front = false; }
void Refocus(GuardInputs& in) { in.desktop_front = true; }
void MinimizeBoth(GuardInputs& in) { Both(in, Minimize); }
void RestoreBoth(GuardInputs& in) {
  Both(in, [](Snapshot& x) {
    x.window_alive = true;
    x.target_minimized = false;
  });
}

void TestHoldAfterReturn() {
  printf("nocard: the held frame is off while away (Kyle's call)\n");
  CHECK(!follow_window::kHoldWhileAway);

  struct Case {
    const char* what;
    void (*leave)(GuardInputs&);
    void (*back)(GuardInputs&);
  } cases[] = {
      {"alt-tab out and back", TabOutBoth, TabInBoth},
      {"the desktop says unfocused, then focused", Unfocus, Refocus},
      {"minimized, then restored", MinimizeBoth, RestoreBoth},
  };
  for (const Case& c : cases) {
    printf("nocard: %s -> card while away; back: the held frame through the "
           "settle, then the game, zero black frames\n", c.what);
    Tally away;
    Tally back = LeaveAndReturn(c.leave, c.back, &away);
    CHECK(away.card == 30 && away.game == 0 && away.held == 0);
    CHECK(back.card == 0);
    // 400 ms (animated) or 100 ms (focus only) at 16 ms a frame
    CHECK(back.held > 0 && back.held <= 26);
    CHECK(back.game > 0);
    printf("nocard: the held frame was drawn before the player left\n");
    CHECK(!back.held_after_leaving);
  }

  printf("nocard: back with a stale image -> held until a fresh one, then "
         "the game\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    const uint64_t left = in.now_ns + 1;
    Both(in, TabOut);
    Frames(in, sim, 30, left);
    Both(in, TabIn);
    live_frames = false;
    in.frame.present_ns = in.now_ns;  // the last image is from before
    Tally t = Frames(in, sim, 60, left);
    CHECK(t.card == 0 && t.game == 0 && t.held == 60);
    live_frames = true;
    t = Frames(in, sim, 2, left);
    CHECK(t.card == 0 && t.game == 2 && !t.held_after_leaving);
  }

  printf("nocard: the return seen only at render -> card for that frame "
         "(pre still away), then held\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabOut);
    Frames(in, sim, 30, 0);
    TabIn(in.render);
    in.now_ns += 16 * kMs;
    CHECK(Frame(in, sim) == Shown::kCard);
    TabIn(in.pre);
    in.now_ns += 16 * kMs;
    CHECK(Frame(in, sim) == Shown::kHeldGame);
  }

  printf("nocard: something else after the return (capture mismatch) -> the "
         "card, and no hold until the game is drawn again\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabOut);
    Frames(in, sim, 30, 0);
    Both(in, TabIn);
    Tally t = Frames(in, sim, 3, 0);
    CHECK(t.held == 3);
    in.frame.valid = false;
    t = Frames(in, sim, 3, 0);
    CHECK(t.card == 3 && t.held == 0);
    in.frame.valid = true;
    t = Frames(in, sim, 60, 0);
    CHECK(t.held == 0 && t.game > 0);
  }

  printf("nocard: a settle with no tab-out before it (the window moved) -> "
         "the card, as before\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, [](Snapshot& x) { x.client = R(200, 111, 1566, 879); });
    Tally t = Frames(in, sim, 3, 0);
    CHECK(t.card == 3 && t.held == 0);
  }

  printf("nocard: no game frame drawn yet (started tabbed out) -> the card "
         "after the return\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Both(in, TabOut);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabIn);
    Tally t = Frames(in, sim, 60, 0);
    CHECK(t.held == 0 && t.game > 0);
  }

  printf("nocard: back to a different window -> no hold of the old one\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabOut);
    Frames(in, sim, 30, 0);
    Both(in, [](Snapshot& x) {
      TabIn(x);
      x.target = kTarget + 1;
    });
    Tally t = Frames(in, sim, 60, 0);
    CHECK(t.held == 0 && t.game > 0);
  }

  printf("nocard: the target changes and changes back (A -> B -> A) while "
         "away -> no hold of A's old frame (Codex)\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabOut);
    Frames(in, sim, 10, 0);
    Both(in, [](Snapshot& x) { x.target = kTarget + 1; });
    Frames(in, sim, 10, 0);
    Both(in, [](Snapshot& x) { x.target = kTarget; });
    Frames(in, sim, 10, 0);
    Both(in, TabIn);
    Tally t = Frames(in, sim, 60, 0);
    CHECK(t.held == 0 && t.game > 0);
  }

  printf("nocard: out again during the hold -> the card at once\n");
  {
    GuardInputs in = Good(10000 * kMs);
    Sim sim;
    sim.settle = Settled(in);
    Frames(in, sim, 5, 0);
    Both(in, TabOut);
    Frames(in, sim, 30, 0);
    Both(in, TabIn);
    CHECK(Frames(in, sim, 5, 0).held == 5);
    Both(in, TabOut);
    Tally t = Frames(in, sim, 1, 0);
    CHECK(t.card == 1);
    Both(in, TabIn);
    t = Frames(in, sim, 60, 0);
    CHECK(t.card == 0 && t.held > 0 && t.game > 0);
  }
}

void TestShellBand() {
  using follow_window::ShellBandWindows;
  printf("shell bands: top-level windows outside the z-order list count as "
         "above the game\n");
  // 0x50 is the toast: FindWindowExW returns it, the list never does
  const std::vector<uint64_t> listed = {0x10, 0x20, 0x30, 0x40};
  std::vector<uint64_t> got =
      ShellBandWindows({0x10, 0x50, 0x20, 0x30, 0x40}, listed, 0x30);
  CHECK(got.size() == 1 && got[0] == 0x50);
  printf("several, in enumeration order; the game itself never\n");
  got = ShellBandWindows({0x60, 0x10, 0x50, 0x99}, listed, 0x99);
  CHECK(got.size() == 2 && got[0] == 0x60 && got[1] == 0x50);
  printf("nothing outside the list: none\n");
  CHECK(ShellBandWindows({0x40, 0x30, 0x20, 0x10}, listed, 0x30).empty());
  printf("a window created between the two reads is outside the list: it "
         "counts (fails toward BRB or a mask)\n");
  got = ShellBandWindows({0x10, 0x20, 0x30, 0x40, 0x70}, listed, 0x30);
  CHECK(got.size() == 1 && got[0] == 0x70);

  printf("several walks: only a window every walk misses counts "
         "(orchestrator)\n");
  // 0x40 was being reordered behind the game during the first walk
  const std::vector<uint64_t> first = {0x10, 0x20, 0x30};
  const std::vector<uint64_t> again = {0x10, 0x20, 0x40, 0x30};
  got = ShellBandWindows({0x10, 0x50, 0x20, 0x30, 0x40},
                         std::vector<std::vector<uint64_t>>{first, again},
                         0x30);
  CHECK(got.size() == 1 && got[0] == 0x50);
  got = ShellBandWindows({0x10, 0x50, 0x20, 0x30, 0x40},
                         std::vector<std::vector<uint64_t>>{first, first, again},
                         0x30);
  CHECK(got.size() == 1 && got[0] == 0x50);
  got = ShellBandWindows({0x10, 0x50, 0x20, 0x30, 0x40},
                         std::vector<std::vector<uint64_t>>{first, first},
                         0x30);
  CHECK(got.size() == 2 && got[0] == 0x50 && got[1] == 0x40);
  CHECK(ShellBandWindows({0x50},
                         std::vector<std::vector<uint64_t>>{}, 0x30)
            .size() == 1);
}

void TestBandCache() {
  using follow_window::BandCandidates;
  using follow_window::BandScan;
  using follow_window::EventWindow;
  using follow_window::NoteEventWindow;
  using follow_window::PruneEventWindows;
  const uint64_t kMaxAge = 1000 * kMs;
  BandScan scan;
  scan.valid = true;
  scan.band = {0x50, 0x60, 0x30};
  scan.started_gen = 4;
  scan.started_ns = 100 * kMs;
  std::vector<EventWindow> named;
  std::vector<uint64_t> got;

  printf("band cache: a fresh scan gives its band, without the game\n");
  CHECK(BandCandidates(true, false, scan, named, 300 * kMs, kMaxAge, 0x30,
                       &got));
  CHECK(got.size() == 2 && got[0] == 0x50 && got[1] == 0x60);

  printf("a window named by an event after the scan began is checked too; "
         "one named before it is in the scan\n");
  CHECK(NoteEventWindow(&named, 0x70, 5));
  CHECK(NoteEventWindow(&named, 0x80, 3));
  CHECK(NoteEventWindow(&named, 0x50, 6));
  CHECK(BandCandidates(true, false, scan, named, 300 * kMs, kMaxAge, 0x30,
                       &got));
  CHECK(got.size() == 3 && got[2] == 0x70);
  printf("the same window named again keeps one entry with the newer "
         "generation\n");
  CHECK(NoteEventWindow(&named, 0x80, 9));
  CHECK(named.size() == 3 && named[1].gen == 9);
  CHECK(BandCandidates(true, false, scan, named, 300 * kMs, kMaxAge, 0x30,
                       &got));
  CHECK(got.size() == 4 && got[3] == 0x80);

  printf("a scan that began after generation 6 covers 0x70 and 0x50, not "
         "0x80 (named at 9)\n");
  PruneEventWindows(&named, 6);
  CHECK(named.size() == 1 && named[0].hwnd == 0x80);
  printf("the game named by an event is never a candidate\n");
  CHECK(NoteEventWindow(&named, 0x30, 10));
  CHECK(BandCandidates(true, false, scan, named, 300 * kMs, kMaxAge, 0x30,
                       &got));
  CHECK(std::find(got.begin(), got.end(), 0x30ull) == got.end());

  printf("full scan instead: hooks not running, overflow, no scan, a scan "
         "too old, a clock before the scan\n");
  CHECK(!BandCandidates(false, false, scan, named, 300 * kMs, kMaxAge, 0x30,
                        &got));
  CHECK(got.empty());
  CHECK(!BandCandidates(true, true, scan, named, 300 * kMs, kMaxAge, 0x30,
                        &got));
  BandScan none;
  CHECK(!BandCandidates(true, false, none, named, 300 * kMs, kMaxAge, 0x30,
                        &got));
  CHECK(!BandCandidates(true, false, scan, named, 1101 * kMs, kMaxAge, 0x30,
                        &got));
  CHECK(BandCandidates(true, false, scan, named, 1100 * kMs, kMaxAge, 0x30,
                       &got));
  CHECK(!BandCandidates(true, false, scan, named, 99 * kMs, kMaxAge, 0x30,
                        &got));

  printf("above the game: every window FindWindowExW returns before it, in "
         "any band, that the cache doesn't hold (Codex: an always-on-top "
         "Task Manager heads the list, a new toast sits under it)\n");
  {
    using follow_window::AboveGameUnknown;
    // 0x10 Task Manager (higher band, cached), 0x20 new toast (no event
    // yet), 0x30 a topmost window, then the game 0x40
    std::vector<uint64_t> got2 =
        AboveGameUnknown({0x10, 0x20, 0x30}, 0x40, {0x10, 0x99});
    CHECK(got2.size() == 2 && got2[0] == 0x20 && got2[1] == 0x30);
    CHECK(AboveGameUnknown({0x10, 0x20}, 0x40, {0x10, 0x20}).empty());
    CHECK(AboveGameUnknown({0x40, 0x20, 0x20}, 0x40, {}).size() == 1);
  }

  printf("stable order: a cache refresh that reorders the cached band "
         "doesn't reorder what a probe checks (Codex)\n");
  {
    using follow_window::OrderedCandidates;
    // B (0x20) appeared above cached A (0x10): before the refresh the cache
    // holds [A, B] (B from its event), after it [B, A]
    std::vector<uint64_t> before = OrderedCandidates({0x20, 0x10}, 0x40, {0x10, 0x20});
    std::vector<uint64_t> after = OrderedCandidates({0x20, 0x10}, 0x40, {0x20, 0x10});
    CHECK(before == after);
    CHECK(before.size() == 2 && before[0] == 0x20 && before[1] == 0x10);
    printf("cached windows after the game follow, in cache order; no game, no "
           "repeats\n");
    std::vector<uint64_t> got3 =
        OrderedCandidates({0x20, 0x40, 0x20}, 0x40, {0x77, 0x20, 0x40, 0x66});
    CHECK(got3.size() == 3 && got3[0] == 0x20 && got3[1] == 0x77 && got3[2] == 0x66);
  }

  printf("past kMaxEventWindows named windows the note fails (overflow)\n");
  std::vector<EventWindow> many;
  bool all = true;
  for (uint64_t i = 0; i < follow_window::kMaxEventWindows; i++) {
    all = all && NoteEventWindow(&many, 0x1000 + i, i + 1);
  }
  CHECK(all);
  CHECK(!NoteEventWindow(&many, 0x9999, 999));
  CHECK(NoteEventWindow(&many, 0x1000, 999));
}

void TestSnapToMonitorEdges() {
  using follow_window::SnapToMonitorEdges;
  printf("shell-band regions reach the near monitor edges\n");
  const Rect mon = R(0, 0, 1920, 1080);
  // the toast at 100%: right edge on the monitor's, 40 px above its bottom
  CHECK(SnapToMonitorEdges(R(1524, 647, 1920, 1040), mon, 64) ==
        R(1524, 647, 1920, 1080));
  // far from every edge: unchanged
  CHECK(SnapToMonitorEdges(R(600, 300, 900, 500), mon, 64) ==
        R(600, 300, 900, 500));
  // near the left and top
  CHECK(SnapToMonitorEdges(R(10, 63, 300, 200), mon, 64) ==
        R(0, 0, 300, 200));
  // exactly |reach| away: not snapped
  CHECK(SnapToMonitorEdges(R(64, 64, 300, 200), mon, 64) ==
        R(64, 64, 300, 200));
  // a second monitor's coordinates
  const Rect right = R(1920, 0, 3840, 1080);
  CHECK(SnapToMonitorEdges(R(3444, 647, 3840, 1040), right, 64) ==
        R(3444, 647, 3840, 1080));
}

// the event plumbing still splices a raw JSON member (unused by the filter
// since rec135, kept for the protocol)
void TestRawMember() {
  using follow_window::ReasonKey;
  printf("event payload: a raw member spliced into the JSON object\n");
  OBSDataAutoRelease ev = obs_data_create();
  settings::FillFollowWindowSourceEvent(ev, true, ReasonKey(Reason::kGame));
  obs_data_set_int(ev, "event", 7);
  const std::string base = obs_data_get_json(ev);
  const std::string with = settings::AddRawJsonMember(
      base, "masks", "[[0.1000,0.2000,0.3000,0.4000]]");
  CHECK(with.find("\"masks\": [[0.1000,0.2000,0.3000,0.4000]]") !=
        std::string::npos);
  OBSDataAutoRelease back = obs_data_create_from_json(with.c_str());
  CHECK(back.Get() != nullptr);
  CHECK(back && std::string(obs_data_get_string(back, "source")) == "monitor");
  CHECK(back && obs_data_get_int(back, "event") == 7);
  CHECK(settings::AddRawJsonMember(base, "masks", "") == base);
  CHECK(settings::AddRawJsonMember("{}", "masks", "[]") == "{\"masks\": []}");
  CHECK(settings::AddRawJsonMember("not json", "masks", "[]") == "not json");
}

void TestFitInside() {
  using follow_window::FitInside;
  printf("crop placement: fit inside the canvas, centered\n");
  auto p = FitInside(1920, 1080, 1920, 1080);
  CHECK(p.scale_x == 1.f && p.scale_y == 1.f && p.x == 0.f && p.y == 0.f);
  p = FitInside(1366, 768, 1920, 1080);  // same aspect within rounding
  CHECK(p.scale_x > 1.40f && p.scale_x < 1.41f && p.scale_y == p.scale_x);
  p = FitInside(1024, 1024, 1920, 1080);  // square: pillarbox
  CHECK(p.scale_x > 1.054f && p.scale_x < 1.055f && p.scale_y == p.scale_x &&
        p.y == 0.f && p.x > 419.f && p.x < 421.f);
  p = FitInside(1920, 600, 1920, 1080);  // wide: letterbox
  CHECK(p.scale_x == 1.f && p.scale_y == 1.f && p.x == 0.f && p.y == 240.f);
}

// ticket 1293: stretched Valorant runs the monitor at 1280x960 and the panel
// stretches it to 16:9. With "stretch" the whole-monitor crop fills the
// canvas the way window capture (OBS_BOUNDS_STRETCH) did on desktop 1.0.5
void TestStretchPlacement() {
  using follow_window::PlaceCrop;
  printf("stretched res: the whole 1280x960 monitor fills a 1920x1080 "
         "canvas, no bars\n");
  auto p = PlaceCrop(1280, 960, 1280, 960, 1920, 1080, true);
  CHECK(p.x == 0.f && p.y == 0.f && p.scale_x == 1.5f && p.scale_y == 1.125f);
  CHECK(1280.f * p.scale_x == 1920.f && 960.f * p.scale_y == 1080.f);
  printf("without stretch the same crop is pillarboxed (240 px a side)\n");
  p = PlaceCrop(1280, 960, 1280, 960, 1920, 1080, false);
  CHECK(p.x == 240.f && p.y == 0.f && p.scale_x == 1.125f &&
        p.scale_y == 1.125f);
  printf("stretch, but the window doesn't cover the monitor: aspect kept\n");
  p = PlaceCrop(800, 600, 1280, 960, 1920, 1080, true);
  CHECK(p.scale_x == p.scale_y && p.scale_x == 1.8f && p.x == 240.f &&
        p.y == 0.f);
  printf("stretch at the panel's own 16:9 mode changes nothing\n");
  p = PlaceCrop(1920, 1080, 1920, 1080, 1920, 1080, true);
  CHECK(p.scale_x == 1.f && p.scale_y == 1.f && p.x == 0.f && p.y == 0.f);
  p = PlaceCrop(2560, 1440, 2560, 1440, 1920, 1080, true);
  CHECK(p.scale_x == 0.75f && p.scale_y == 0.75f && p.x == 0.f && p.y == 0.f);
  printf("stretch with nothing to place: the identity\n");
  p = PlaceCrop(0, 0, 1280, 960, 1920, 1080, true);
  CHECK(p.scale_x == 1.f && p.scale_y == 1.f && p.x == 0.f && p.y == 0.f);
}

void TestStretchConfig() {
  printf("\"stretch\" is read from the monitor payload, off when absent\n");
  settings::MonitorConfig on = Config(
      R"({"method":1,"brb_when_unfocused":true,"cursor":true,)"
      R"("follow_window":1000,"stretch":true})");
  CHECK(on.stretch && on.follow_window == 1000);
  settings::MonitorConfig off = Config(
      R"({"method":1,"brb_when_unfocused":true,"follow_window":1000})");
  CHECK(!off.stretch);
  CHECK(!settings::ParseMonitorConfig(nullptr).stretch);
  printf("a later START that follows a window sets stretch; one that "
         "doesn't keeps it\n");
  const settings::MonitorConfig plain =
      Config(R"({"method":1,"brb_when_unfocused":true,"cursor":true})");
  CHECK(settings::StretchAfterLaterStart(off, on) == true);
  CHECK(settings::StretchAfterLaterStart(on, off) == false);
  CHECK(settings::StretchAfterLaterStart(on, plain) == true);
  CHECK(settings::StretchAfterLaterStart(off, plain) == false);
}
}  // namespace

int main(int, char**) {
  TestProtocolKey();
  TestParse();
  TestActive();
  TestNoFollowUnchanged();
  TestMonitorConfig();
  TestLaterStart();
  TestSteadyGame();
  TestEachRule();
  TestRenderRecheck();
  TestRoundTrip();
  TestAnimatedSettle();
  TestFrameProvenance();
  TestSettle();
  TestOccluder();
  TestResolveTarget();
  TestSourceEvent();
  TestShellBand();
  TestBandCache();
  TestSnapToMonitorEdges();
  TestCoverGeometry();
  TestTabbedOut();
  TestKyleCases();
  TestCardLabel();
  TestCardLabelSwap();
  TestHoldAfterReturn();
  TestRawMember();
  TestFitInside();
  TestStretchPlacement();
  TestStretchConfig();

  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

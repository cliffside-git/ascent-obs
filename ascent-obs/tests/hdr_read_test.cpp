// HDR games through the hook: which reading of a game's 10-bit frame matches
// the screen (win-capture/hdr-read.h), how many looks it takes, and the scale
// the recording is drawn at. Pictures are made here: a game's scene in nits,
// the code values the hook would hand over, and what an HDR screen shows.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <cstdio>
#include <functional>
#include <vector>

#include "hdr-read.h"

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

struct Rgb {
  float r, g, b;
};
using Scene = std::function<Rgb(float u, float v)>;  // linear Rec.709, nits
using Grid = std::vector<float>;

float LinearToSrgb(float u) {
  u = u < 0.f ? 0.f : (u > 1.f ? 1.f : u);
  return u <= 0.0031308f ? 12.92f * u : 1.055f * powf(u, 1.f / 2.4f) - 0.055f;
}

float NitsToPq(float nits) {
  const float y = powf((nits < 0.f ? 0.f : nits) / 10000.f, 0.1593017578125f);
  return powf((0.8359375f + 18.8515625f * y) / (1.f + 18.6875f * y),
              78.84375f);
}

float Quantize10(float u) { return roundf(u * 1023.f) / 1023.f; }

Rgb ToRec2020(Rgb v) {
  return {0.6274f * v.r + 0.3293f * v.g + 0.0433f * v.b,
          0.0691f * v.r + 0.9195f * v.g + 0.0114f * v.b,
          0.0164f * v.r + 0.0880f * v.g + 0.8956f * v.b};
}

Grid Make(const std::function<Rgb(uint32_t, uint32_t)>& pixel) {
  Grid grid;
  for (uint32_t y = 0; y < HDR_GRID; y++) {
    for (uint32_t x = 0; x < HDR_GRID; x++) {
      const Rgb c = pixel(x, y);
      grid.insert(grid.end(), {c.r, c.g, c.b, 1.f});
    }
  }
  return grid;
}

Rgb At(const Scene& scene, uint32_t x, uint32_t y) {
  return scene((x + 0.5f) / HDR_GRID, (y + 0.5f) / HDR_GRID);
}

// what the hook hands over
Grid GamePq(const Scene& scene) {
  return Make([&](uint32_t x, uint32_t y) {
    const Rgb c = ToRec2020(At(scene, x, y));
    return Rgb{Quantize10(NitsToPq(c.r)), Quantize10(NitsToPq(c.g)),
               Quantize10(NitsToPq(c.b))};
  });
}
Grid GameSdr(const Scene& scene, float white) {
  return Make([&](uint32_t x, uint32_t y) {
    const Rgb c = At(scene, x, y);
    return Rgb{Quantize10(LinearToSrgb(c.r / white)),
               Quantize10(LinearToSrgb(c.g / white)),
               Quantize10(LinearToSrgb(c.b / white))};
  });
}
// what the duplicated screen holds; |cap| clips at SDR white
Grid Screen(const Scene& scene, float cap = 1e9f) {
  return Make([&](uint32_t x, uint32_t y) {
    const Rgb c = At(scene, x, y);
    return Rgb{fminf(c.r, cap) / 80.f, fminf(c.g, cap) / 80.f,
               fminf(c.b, cap) / 80.f};
  });
}

// a landscape: sky to ground, coloured stripes, one bright lamp
Scene Landscape(float bright, float shift = 0.f) {
  return [=](float u, float v) {
    u += shift;
    const float base = bright * (0.05f + 0.75f * (1.f - v));
    const float wave = 0.75f + 0.25f * sinf(u * 40.f);
    Rgb c{base * wave, base * (0.6f + 0.4f * u), base * (1.f - 0.5f * u)};
    if (fabsf(u - 0.7f) < 0.04f && fabsf(v - 0.2f) < 0.04f)
      c = {bright * 4.f, bright * 3.5f, bright * 3.f};
    return c;
  };
}

hdr_reading Compare(const Grid& game, const Grid& screen, float white,
                    bool flip = false, int rotation = 0) {
  int sdr = 0, pq = 0;
  const hdr_reading got = hdr_compare(game.data(), flip, screen.data(),
                                      rotation, white, &sdr, &pq);
  printf("    %d blocks SDR, %d HDR10\n", sdr, pq);
  return got;
}

void TestCurves() {
  printf("curves\n");
  CHECK(fabsf(hdr_pq_to_nits(NitsToPq(203.f)) - 203.f) < 1.f);
  CHECK(fabsf(hdr_pq_to_nits(0.5081f) - 100.f) < 1.f);
  CHECK(fabsf(hdr_pq_to_nits(1.f) - 10000.f) < 10.f);
  CHECK(hdr_pq_to_nits(0.f) == 0.f);
  CHECK(fabsf(hdr_srgb_to_linear(0.5f) - 0.2140f) < 0.001f);
}

void TestTellsThemApart() {
  for (float white : {80.f, 200.f, 240.f, 480.f}) {
    printf("SDR white %.0f: an HDR10 game, dim to bright\n", white);
    for (float bright : {60.f, 200.f, 600.f}) {
      const Scene scene = Landscape(bright);
      CHECK(Compare(GamePq(scene), Screen(scene), white) == HDR_READING_PQ);
    }
    printf("SDR white %.0f: a 10-bit SDR game, dim to bright\n", white);
    for (float bright : {white * 0.3f, white * 0.6f, white * 1.2f}) {
      const Scene scene = Landscape(bright);
      CHECK(Compare(GameSdr(scene, white), Screen(scene, white), white) ==
            HDR_READING_SDR);
    }
  }
}

void TestFramesApart() {
  printf("the screen is two frames behind a moving picture\n");
  const Scene now = Landscape(200.f), before = Landscape(200.f, 0.01f);
  CHECK(Compare(GamePq(now), Screen(before), 240.f) == HDR_READING_PQ);
  CHECK(Compare(GameSdr(now, 240.f), Screen(before, 240.f), 240.f) ==
        HDR_READING_SDR);
}

void TestSaysNothing() {
  printf("a black loading screen\n");
  const Scene black = [](float, float) { return Rgb{0.f, 0.f, 0.f}; };
  CHECK(Compare(GamePq(black), Screen(black), 240.f) == HDR_READING_UNKNOWN);
  printf("the screen shows something else\n");
  const Scene other = [](float u, float v) {
    const float n = (int)(u * 9) % 2 == (int)(v * 7) % 2 ? 900.f : 2.f;
    return Rgb{n, n, n};
  };
  CHECK(Compare(GamePq(Landscape(200.f)), Screen(other), 240.f) ==
        HDR_READING_UNKNOWN);
  CHECK(Compare(GameSdr(Landscape(200.f), 240.f), Screen(other), 240.f) ==
        HDR_READING_UNKNOWN);
}

void TestOverlay() {
  printf("a popup covers a sixth of the game\n");
  const Scene scene = Landscape(200.f);
  const Scene covered = [&](float u, float v) {
    return u > 0.6f && v > 0.6f ? Rgb{240.f, 240.f, 240.f} : scene(u, v);
  };
  CHECK(Compare(GamePq(scene), Screen(covered), 240.f) == HDR_READING_PQ);
  CHECK(Compare(GameSdr(scene, 240.f), Screen(covered, 240.f), 240.f) ==
        HDR_READING_SDR);
}

void TestOrientation() {
  printf("flipped frames and turned screens\n");
  const Scene scene = Landscape(200.f);
  const Grid pq = GamePq(scene), screen = Screen(scene);
  Grid flipped = pq;
  for (uint32_t y = 0; y < HDR_GRID; y++)
    for (uint32_t i = 0; i < HDR_GRID * 4; i++)
      flipped[y * HDR_GRID * 4 + i] = pq[(HDR_GRID - 1 - y) * HDR_GRID * 4 + i];
  CHECK(Compare(flipped, screen, 240.f, true) == HDR_READING_PQ);

  for (int rotation : {90, 180, 270}) {
    Grid turned(screen.size());
    for (uint32_t y = 0; y < HDR_GRID; y++)
      for (uint32_t x = 0; x < HDR_GRID; x++)
        for (uint32_t i = 0; i < 4; i++)
          turned[4 * hdr_screen_index(rotation, x, y) + i] =
              screen[4 * (y * HDR_GRID + x) + i];
    CHECK(Compare(pq, turned, 240.f, false, rotation) == HDR_READING_PQ);
  }

  // the corner pixel and the region it lies in have to name the same spot
  const hdr_region top_left = {0.f, 0.f, 0.25f, 0.5f};
  for (int rotation : {0, 90, 180, 270}) {
    const hdr_region r = hdr_screen_region(rotation, top_left);
    const uint32_t at = hdr_screen_index(rotation, 0, 0);
    const float tx = (at % HDR_GRID + 0.5f) / HDR_GRID;
    const float ty = (at / HDR_GRID + 0.5f) / HDR_GRID;
    printf("  rotation %d\n", rotation);
    CHECK(r.left < tx && tx < r.right && r.top < ty && ty < r.bottom);
  }
}

void TestVotes() {
  printf("two looks in a row decide\n");
  hdr_votes v = {};
  CHECK(hdr_vote(&v, HDR_READING_PQ) == HDR_LOOK_AGAIN_SOON);
  CHECK(hdr_vote(&v, HDR_READING_PQ) == HDR_DECIDED);
  v = {};
  CHECK(hdr_vote(&v, HDR_READING_PQ) == HDR_LOOK_AGAIN_SOON);
  CHECK(hdr_vote(&v, HDR_READING_UNKNOWN) == HDR_LOOK_LATER);
  CHECK(hdr_vote(&v, HDR_READING_PQ) == HDR_LOOK_AGAIN_SOON);
  CHECK(hdr_vote(&v, HDR_READING_SDR) == HDR_LOOK_AGAIN_SOON);
  CHECK(hdr_vote(&v, HDR_READING_SDR) == HDR_DECIDED);
  v = {};
  for (int i = 1; i < HDR_MAX_LOOKS; i++) {
    if (hdr_vote(&v, HDR_READING_UNKNOWN) != HDR_LOOK_LATER) failures++;
  }
  CHECK(hdr_vote(&v, HDR_READING_UNKNOWN) == HDR_GIVE_UP);
}

void TestScale() {
  printf("SDR white on the screen is white in the recording\n");
  for (float white : {80.f, 240.f, 480.f}) {
    const float scrgb = hdr_sdr_multiplier(false, white, false, 300.f);
    const float pq = hdr_sdr_multiplier(true, white, false, 300.f);
    CHECK(fabsf(white / 80.f * scrgb - 1.f) < 1e-4f);
    CHECK(fabsf(white / 10000.f * pq - 1.f) < 1e-4f);
    CHECK(fabsf(white / 10000.f * hdr_sdr_multiplier(true, white, true, 300.f) -
                300.f / 80.f) < 1e-3f);
  }
}
}  // namespace

int main(int, char**) {
  TestCurves();
  TestTellsThemApart();
  TestFramesApart();
  TestSaysNothing();
  TestOverlay();
  TestOrientation();
  TestVotes();
  TestScale();
  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}

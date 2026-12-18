// ASCENT_EDIT: HDR games through the hook (new file)
//
// The hook hands over a game's own frames and says only their format. An
// HDR10 game and one drawing SDR in 10 bits (most Unreal games) both say
// R10G10B10A2, and reading the first as the second records it grey.
//
// On a screen with HDR on, Windows knows the difference, so the source takes
// a short look at the screen (hdr-probe.c) and asks which reading of the
// game's frame matches it. This is that comparison, kept free of Windows and
// libobs so ascent-obs/tests/hdr_read_test.cpp can pin it.
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* both pictures are sampled on the same square grid over the game's client
 * area, then averaged in blocks: the two are a frame or two apart, and a
 * block average barely moves in that time */
#define HDR_GRID 128
#define HDR_BLOCK 8
#define HDR_BLOCKS (HDR_GRID / HDR_BLOCK)

/* stops (log2 of nits). A block says something only where the two readings
 * lie at least APART from each other. It then sides with a reading within
 * NEAR of the screen. */
#define HDR_STOPS_APART 0.7f
#define HDR_STOPS_NEAR 0.3f
/* keeps near-black blocks, where both readings are dark, from deciding */
#define HDR_FLOOR_NITS 1.f
/* blocks that must side with a reading, and their share of those that could:
 * an overlay or a popup on the screen isn't in the game's frame */
#define HDR_MIN_BLOCKS 10
#define HDR_MIN_SHARE 0.7f

enum hdr_reading {
	HDR_READING_UNKNOWN,
	HDR_READING_SDR,
	HDR_READING_PQ,
};

static inline float hdr_srgb_to_linear(float u)
{
	if (u <= 0.f)
		return 0.f;
	return u <= 0.04045f ? u / 12.92f : powf((u + 0.055f) / 1.055f, 2.4f);
}

/* SMPTE ST 2084, in nits */
static inline float hdr_pq_to_nits(float u)
{
	if (u <= 0.f)
		return 0.f;
	const float p = powf(u, 1.f / 78.84375f);
	const float n = p - 0.8359375f;
	if (n <= 0.f)
		return 0.f;
	return 10000.f * powf(n / (18.8515625f - 18.6875f * p),
			      1.f / 0.1593017578125f);
}

static inline float hdr_stops(float nits)
{
	return log2f((nits > 0.f ? nits : 0.f) + HDR_FLOOR_NITS);
}

/* Where the grid's column `x`, row `y` (upright, as on the desktop) sits in a
 * duplicated image, which Windows hands over in the panel's own orientation:
 * `rotation` is gs_monitor_info.rotation_degrees. */
static inline uint32_t hdr_screen_index(int rotation, uint32_t x, uint32_t y)
{
	const uint32_t last = HDR_GRID - 1;
	uint32_t tx = x;
	uint32_t ty = y;
	if (rotation == 90) {
		tx = y;
		ty = last - x;
	} else if (rotation == 180) {
		tx = last - x;
		ty = last - y;
	} else if (rotation == 270) {
		tx = last - y;
		ty = x;
	}
	return ty * HDR_GRID + tx;
}

struct hdr_region {
	float left, top, right, bottom;
};

/* The part of the duplicated image under `r`, both as 0..1 of the screen. */
static inline struct hdr_region hdr_screen_region(int rotation,
						  struct hdr_region r)
{
	struct hdr_region t = r;
	if (rotation == 90) {
		t.left = r.top;
		t.right = r.bottom;
		t.top = 1.f - r.right;
		t.bottom = 1.f - r.left;
	} else if (rotation == 180) {
		t.left = 1.f - r.right;
		t.right = 1.f - r.left;
		t.top = 1.f - r.bottom;
		t.bottom = 1.f - r.top;
	} else if (rotation == 270) {
		t.left = 1.f - r.bottom;
		t.right = 1.f - r.top;
		t.top = r.left;
		t.bottom = r.right;
	}
	return t;
}

/* How to read the game's 10-bit frame. `game`: HDR_GRID x HDR_GRID RGBA code
 * values (0..1), rows bottom-up when `flip`. `screen`: the same grid of the
 * screen in scRGB (1.0 is 80 nits), in the panel's orientation.
 * `sdr_white`: the nits Windows shows SDR white at on this screen.
 * Unknown when too little of the picture tells the readings apart. */
static inline enum hdr_reading
hdr_compare(const float *game, bool flip, const float *screen, int rotation,
	    float sdr_white, int *sdr_blocks, int *pq_blocks)
{
	int tell = 0;
	int sdr = 0;
	int pq = 0;

	for (uint32_t by = 0; by < HDR_BLOCKS; by++) {
		for (uint32_t bx = 0; bx < HDR_BLOCKS; bx++) {
			float as_sdr = 0.f;
			float as_pq = 0.f;
			float shown = 0.f;
			for (uint32_t i = 0; i < HDR_BLOCK * HDR_BLOCK; i++) {
				const uint32_t x =
					bx * HDR_BLOCK + i % HDR_BLOCK;
				const uint32_t y =
					by * HDR_BLOCK + i / HDR_BLOCK;
				const uint32_t gy = flip ? HDR_GRID - 1 - y : y;
				const float *g =
					game + 4 * (gy * HDR_GRID + x);
				const float *s =
					screen +
					4 * hdr_screen_index(rotation, x, y);
				/* luminance: each reading by its own
				 * primaries */
				as_sdr += 0.2126f * hdr_srgb_to_linear(g[0]) +
					  0.7152f * hdr_srgb_to_linear(g[1]) +
					  0.0722f * hdr_srgb_to_linear(g[2]);
				as_pq += 0.2627f * hdr_pq_to_nits(g[0]) +
					 0.6780f * hdr_pq_to_nits(g[1]) +
					 0.0593f * hdr_pq_to_nits(g[2]);
				shown += 0.2126f * s[0] + 0.7152f * s[1] +
					 0.0722f * s[2];
			}
			const float n = (float)(HDR_BLOCK * HDR_BLOCK);
			const float sdr_stops =
				hdr_stops(as_sdr * sdr_white / n);
			const float pq_stops = hdr_stops(as_pq / n);
			const float shown_stops = hdr_stops(shown * 80.f / n);

			if (fabsf(pq_stops - sdr_stops) < HDR_STOPS_APART)
				continue;
			tell++;
			if (fabsf(shown_stops - sdr_stops) <= HDR_STOPS_NEAR)
				sdr++;
			else if (fabsf(shown_stops - pq_stops) <=
				 HDR_STOPS_NEAR)
				pq++;
		}
	}

	if (sdr_blocks)
		*sdr_blocks = sdr;
	if (pq_blocks)
		*pq_blocks = pq;
	if (sdr >= HDR_MIN_BLOCKS && (float)sdr >= HDR_MIN_SHARE * (float)tell)
		return HDR_READING_SDR;
	if (pq >= HDR_MIN_BLOCKS && (float)pq >= HDR_MIN_SHARE * (float)tell)
		return HDR_READING_PQ;
	return HDR_READING_UNKNOWN;
}

/* Two looks in a row have to agree: one can land on a scene cut. */
#define HDR_LOOKS_AGREE 2
/* Looks (and failed tries to look) before the frames keep the reading they
 * have: about four minutes of loading screens. */
#define HDR_MAX_LOOKS 60

struct hdr_votes {
	enum hdr_reading last;
	int in_a_row;
	int looks;
};

enum hdr_next {
	HDR_LOOK_AGAIN_SOON, /* it said something: confirm it */
	HDR_LOOK_LATER,      /* it said nothing */
	HDR_DECIDED,
	HDR_GIVE_UP,
};

static inline enum hdr_next hdr_vote(struct hdr_votes *v,
				     enum hdr_reading seen)
{
	v->looks++;
	if (seen != HDR_READING_UNKNOWN && seen == v->last)
		v->in_a_row++;
	else
		v->in_a_row = seen != HDR_READING_UNKNOWN ? 1 : 0;
	v->last = seen;

	if (v->in_a_row >= HDR_LOOKS_AGREE)
		return HDR_DECIDED;
	if (v->looks >= HDR_MAX_LOOKS)
		return HDR_GIVE_UP;
	return v->in_a_row ? HDR_LOOK_AGAIN_SOON : HDR_LOOK_LATER;
}

/* seconds to the next look after one that said nothing: quick at first, the
 * recording is already running */
static inline float hdr_look_gap(int looks)
{
	return looks < 10 ? 0.5f : 5.f;
}

/* How the hook's HDR frames are drawn into an SDR recording on a screen whose
 * SDR white is `sdr_white`: scaled by it, like window and screen capture
 * (graphics/scrgb-draw.h), so the recording shows what the player sees and
 * only what is brighter than SDR white is cut off. The multiplier for an
 * scRGB output puts SDR white back at the video's own. */
static inline float hdr_sdr_multiplier(bool pq, float sdr_white,
				       bool to_scrgb, float video_white)
{
	const float unit = pq ? 10000.f : 80.f;
	return unit / sdr_white * (to_scrgb ? video_white / 80.f : 1.f);
}

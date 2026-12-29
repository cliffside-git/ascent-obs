#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum capture_thread_source {
	CAPTURE_THREADS_OFF,
	CAPTURE_THREADS_DESKTOP,
	CAPTURE_THREADS_GAME,
};

struct capture_thread_limits {
	int frames; /* zero preserves automatic frame threading */
	bool short_queue;
};

static inline struct capture_thread_limits capture_thread_limits_for(
	enum capture_thread_source source, int cores, int width, int height,
	uint32_t num, uint32_t den, const char *preset, const char *tune,
	const char *options)
{
	struct capture_thread_limits limits = {0, false};
	if (source == CAPTURE_THREADS_OFF || width <= 0 || height <= 0 ||
	    width > 1920 || height > 1080 || !num || !den ||
	    num > 60ULL * den || !preset ||
	    strcmp(preset, "veryfast") || (tune && *tune) || (options && *options))
		return limits;

	const bool small_frame = width <= 1280 && height <= 720;
	const bool low_rate = num <= 30ULL * den;

	/* Size the analysis pool for desktop clipping. In live Game Capture
	 * fewer workers reduced cycles but cost more scheduled CPU time. */
	const bool desktop = source == CAPTURE_THREADS_DESKTOP;
	const bool use_four = (small_frame && low_rate) ||
			      (cores <= 5 && (small_frame || low_rate));
	if (desktop && cores >= 4 && use_four) {
		limits.frames = 4;
	} else if (cores > 8 || (desktop && cores >= 6)) {
		limits.frames = (height <= 720 || low_rate) ? 6 : 8;
	}

	limits.short_queue = cores >= 2 && small_frame && low_rate;
	return limits;
}

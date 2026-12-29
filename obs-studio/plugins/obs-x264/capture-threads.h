#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct capture_thread_limits {
	int frames; /* zero preserves automatic frame threading */
	bool short_queue;
};

static inline struct capture_thread_limits capture_thread_limits_for(
	bool capture, int cores, int width, int height, uint32_t num, uint32_t den,
	const char *preset, const char *tune, const char *options)
{
	struct capture_thread_limits limits = {0, false};
	if (!capture || width <= 0 || height <= 0 || width > 1920 ||
	    height > 1080 || !num || !den || num > 60ULL * den || !preset ||
	    strcmp(preset, "veryfast") || (tune && *tune) || (options && *options))
		return limits;

	if (cores > 8)
		limits.frames = (height <= 720 || num <= 30ULL * den) ? 6 : 8;

	/* Leave the normal scheduling margin on heavier workloads. */
	limits.short_queue = cores >= 2 && width <= 1280 && height <= 720 &&
			     num <= 30ULL * den;
	return limits;
}

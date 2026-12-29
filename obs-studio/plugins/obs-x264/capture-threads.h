#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Returning zero preserves x264's automatic thread selection. */
static inline int capture_frame_threads(bool capture, int cores, int width,
					int height, uint32_t num, uint32_t den,
					const char *preset, const char *tune,
					const char *options)
{
	if (!capture || cores <= 8 || width <= 0 || height <= 0 || width > 1920 ||
	    height > 1080 || !num || !den || num > 60ULL * den || !preset ||
	    strcmp(preset, "veryfast") || (tune && *tune) || (options && *options))
		return 0;

	return (height <= 720 || num <= 30ULL * den) ? 6 : 8;
}

// ASCENT_EDIT: HDR games through the hook (new file)
#pragma once

#include <graphics/graphics.h>
#include <windows.h>
#include "hdr-read.h"

/* Finds out how to read a hooked game's 10-bit frames by looking at the
 * screen for a moment. Everything runs on the graphics thread, inside
 * obs_enter_graphics. */
struct hdr_probe {
	/* the answer, kept over a resize until the new frames have their own */
	enum hdr_reading reading;
	bool done;

	struct hdr_votes votes;
	float wait;
	float open_for;
	bool staged;
	int rotation;
	gs_duplicator_t *duplicator;
	gs_texrender_t *game_grid;
	gs_texrender_t *screen_grid;
	gs_stagesurf_t *game_stage;
	gs_stagesurf_t *screen_stage;
};

/* new frames: look again */
void hdr_probe_restart(struct hdr_probe *probe);
/* drops everything, the answer too */
void hdr_probe_free(struct hdr_probe *probe);
/* `texture`: the game's R10G10B10A2 frame. True when the looking ended, with
 * the answer in `reading` (unchanged if the screen never told). */
bool hdr_probe_tick(struct hdr_probe *probe, gs_texture_t *texture, bool flip,
		    HWND window, DWORD process_id, float sdr_white,
		    float seconds);

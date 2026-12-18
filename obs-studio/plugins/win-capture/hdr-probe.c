// ASCENT_EDIT: HDR games through the hook (new file)
#include <obs-module.h>
#include "hdr-probe.h"

#define LOOK_AGAIN_SEC 0.2f
#define NOT_IN_FRONT_SEC 0.25f
#define NO_IMAGE_SEC 1.f

#define hdr_log(level, format, ...) \
	blog(level, "[game-capture] [hdr] " format, ##__VA_ARGS__)

static void stop_looking(struct hdr_probe *probe)
{
	if (probe->duplicator) {
		gs_duplicator_destroy(probe->duplicator);
		probe->duplicator = NULL;
	}
	gs_texrender_destroy(probe->game_grid);
	gs_texrender_destroy(probe->screen_grid);
	gs_stagesurface_destroy(probe->game_stage);
	gs_stagesurface_destroy(probe->screen_stage);
	probe->game_grid = NULL;
	probe->screen_grid = NULL;
	probe->game_stage = NULL;
	probe->screen_stage = NULL;
	probe->staged = false;
	probe->open_for = 0.f;
}

void hdr_probe_restart(struct hdr_probe *probe)
{
	stop_looking(probe);
	probe->done = false;
	probe->wait = 0.f;
	memset(&probe->votes, 0, sizeof(probe->votes));
}

void hdr_probe_free(struct hdr_probe *probe)
{
	stop_looking(probe);
	memset(probe, 0, sizeof(*probe));
}

static bool in_front(DWORD process_id)
{
	DWORD front = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &front);
	return front && front == process_id;
}

/* The window's client area as 0..1 of its monitor; false when it hangs over
 * the edge, where the duplicated image has only part of it. */
static bool client_region(HWND window, HMONITOR monitor, struct hdr_region *out)
{
	MONITORINFO mi = {sizeof(mi)};
	RECT client;
	POINT origin = {0, 0};
	if (!GetMonitorInfoW(monitor, &mi) || !GetClientRect(window, &client) ||
	    !ClientToScreen(window, &origin))
		return false;

	const RECT *m = &mi.rcMonitor;
	const LONG right = origin.x + client.right;
	const LONG bottom = origin.y + client.bottom;
	if (client.right <= 0 || client.bottom <= 0 || origin.x < m->left ||
	    origin.y < m->top || right > m->right || bottom > m->bottom)
		return false;

	const float cx = (float)(m->right - m->left);
	const float cy = (float)(m->bottom - m->top);
	out->left = (float)(origin.x - m->left) / cx;
	out->top = (float)(origin.y - m->top) / cy;
	out->right = (float)(right - m->left) / cx;
	out->bottom = (float)(bottom - m->top) / cy;
	return true;
}

/* `region` of the texture onto the grid, values untouched */
static bool draw_grid(gs_texrender_t *grid, gs_texture_t *texture,
		      struct hdr_region region)
{
	gs_texrender_reset(grid);
	if (!gs_texrender_begin(grid, HDR_GRID, HDR_GRID))
		return false;

	const float cx = (float)gs_texture_get_width(texture);
	const float cy = (float)gs_texture_get_height(texture);
	gs_effect_t *const effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_enable_blending(false);
	gs_ortho(region.left * cx, region.right * cx, region.top * cy,
		 region.bottom * cy, -100.f, 100.f);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"),
			      texture);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(texture, 0, 0, 0);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
	gs_texrender_end(grid);
	return true;
}

static bool read_grid(gs_stagesurf_t *stage, float *out)
{
	uint8_t *data;
	uint32_t linesize;
	if (!gs_stagesurface_map(stage, &data, &linesize))
		return false;
	const size_t row = HDR_GRID * 4 * sizeof(float);
	for (uint32_t y = 0; y < HDR_GRID; y++)
		memcpy(out + (size_t)y * HDR_GRID * 4, data + y * linesize, row);
	gs_stagesurface_unmap(stage);
	return true;
}

static enum hdr_reading read_look(struct hdr_probe *probe, bool flip,
				  float sdr_white)
{
	enum hdr_reading seen = HDR_READING_UNKNOWN;
	const size_t size = HDR_GRID * HDR_GRID * 4 * sizeof(float);
	float *const game = bmalloc(size);
	float *const screen = bmalloc(size);
	int sdr = 0;
	int pq = 0;
	if (read_grid(probe->game_stage, game) &&
	    read_grid(probe->screen_stage, screen))
		seen = hdr_compare(game, flip, screen, probe->rotation,
				   sdr_white, &sdr, &pq);
	bfree(game);
	bfree(screen);
	hdr_log(LOG_DEBUG, "look %d: %d blocks say SDR, %d say HDR10",
		probe->votes.looks + 1, sdr, pq);
	return seen;
}

/* counts the look and says what is next; true when the looking ended */
static bool count_look(struct hdr_probe *probe, enum hdr_reading seen)
{
	switch (hdr_vote(&probe->votes, seen)) {
	case HDR_DECIDED:
		probe->reading = seen;
		hdr_log(LOG_INFO,
			"the screen shows this game's 10-bit frames as %s "
			"(%d looks)",
			seen == HDR_READING_PQ ? "HDR10" : "SDR",
			probe->votes.looks);
		probe->done = true;
		break;
	case HDR_GIVE_UP:
		hdr_log(LOG_WARNING,
			"no answer after %d looks at the screen: 10-bit "
			"frames stay read as %s",
			probe->votes.looks,
			probe->reading == HDR_READING_PQ ? "HDR10" : "SDR");
		probe->done = true;
		break;
	case HDR_LOOK_AGAIN_SOON:
		probe->wait = LOOK_AGAIN_SEC;
		return false;
	case HDR_LOOK_LATER:
		probe->wait = hdr_look_gap(probe->votes.looks);
		break;
	}
	/* a duplication left running costs the game frames */
	stop_looking(probe);
	return probe->done;
}

static bool start_looking(struct hdr_probe *probe, HMONITOR monitor)
{
	const int index = gs_duplicator_get_monitor_index(monitor);
	struct gs_monitor_info info;
	if (index < 0 || !gs_get_duplicator_monitor_info(index, &info))
		return false;
	probe->rotation = info.rotation_degrees;
	probe->duplicator = gs_duplicator_create(index);
	if (!probe->duplicator)
		return false;
	probe->game_grid = gs_texrender_create(GS_RGBA32F, GS_ZS_NONE);
	probe->screen_grid = gs_texrender_create(GS_RGBA32F, GS_ZS_NONE);
	probe->game_stage =
		gs_stagesurface_create(HDR_GRID, HDR_GRID, GS_RGBA32F);
	probe->screen_stage =
		gs_stagesurface_create(HDR_GRID, HDR_GRID, GS_RGBA32F);
	return probe->game_grid && probe->screen_grid && probe->game_stage &&
	       probe->screen_stage;
}

bool hdr_probe_tick(struct hdr_probe *probe, gs_texture_t *texture, bool flip,
		    HWND window, DWORD process_id, float sdr_white,
		    float seconds)
{
	if (probe->done)
		return false;
	probe->wait -= seconds;
	if (probe->wait > 0.f)
		return false;

	if (probe->staged) {
		probe->staged = false;
		return count_look(probe, read_look(probe, flip, sdr_white));
	}

	const HMONITOR monitor =
		MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
	struct hdr_region region;
	if (!in_front(process_id) || !client_region(window, monitor, &region)) {
		stop_looking(probe);
		probe->wait = NOT_IN_FRONT_SEC;
		return false;
	}

	if (!probe->duplicator && !start_looking(probe, monitor))
		return count_look(probe, HDR_READING_UNKNOWN);

	/* a new duplication first hands over a blank image, with no present
	 * behind it (generation 0): wait for a real one */
	gs_texture_t *screen = NULL;
	uint64_t generation = 0;
	int64_t presented = 0;
	if (gs_duplicator_update_frame(probe->duplicator)) {
		if (gs_duplicator_get_frame_info(probe->duplicator, &generation,
						 &presented) &&
		    generation)
			screen = gs_duplicator_get_texture(probe->duplicator);
	} else {
		probe->open_for = NO_IMAGE_SEC;
	}
	if (!screen || gs_duplicator_get_color_space(probe->duplicator) !=
			       GS_CS_709_SCRGB) {
		probe->open_for += seconds;
		if (probe->open_for < NO_IMAGE_SEC)
			return false;
		return count_look(probe, HDR_READING_UNKNOWN);
	}

	const struct hdr_region whole = {0.f, 0.f, 1.f, 1.f};
	if (!draw_grid(probe->game_grid, texture, whole) ||
	    !draw_grid(probe->screen_grid, screen,
		       hdr_screen_region(probe->rotation, region)))
		return count_look(probe, HDR_READING_UNKNOWN);
	gs_stage_texture(probe->game_stage,
			 gs_texrender_get_texture(probe->game_grid));
	gs_stage_texture(probe->screen_stage,
			 gs_texrender_get_texture(probe->screen_grid));
	/* read on a later tick, when the copies are done */
	probe->staged = true;
	return false;
}

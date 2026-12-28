#pragma once

#include <stdint.h>

struct cached_cursor {
	gs_texture_t *texture;
	uint32_t cx;
	uint32_t cy;
};

struct cursor_data {
	gs_texture_t *texture;
	HCURSOR current_cursor;
	POINT cursor_pos;
	long x_hotspot;
	long y_hotspot;
	bool visible;
	bool monochrome;

	uint32_t last_cx;
	uint32_t last_cy;

	DARRAY(struct cached_cursor) cached_textures;
};

/* A hidden cursor or a failed read can be followed by the exact same
 * handle. Always refresh visibility and position, even on cache hits. */
static inline bool cursor_needs_icon(struct cursor_data *data,
				     const CURSORINFO *ci)
{
	data->visible = false;
	if (!ci || !(ci->flags & CURSOR_SHOWING) || !ci->hCursor)
		return false;

	data->cursor_pos = ci->ptScreenPos;
	if (ci->hCursor != data->current_cursor || !data->texture)
		return true;

	data->visible = true;
	return false;
}

extern void cursor_capture(struct cursor_data *data);
extern void cursor_draw(struct cursor_data *data, long x_offset, long y_offset,
			long width, long height);
extern void cursor_data_free(struct cursor_data *data);

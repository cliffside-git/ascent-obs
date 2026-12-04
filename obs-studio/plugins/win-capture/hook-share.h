// ASCENT_EDIT: OBS hook sharing (new file)
//
// One OBS hook in a game can serve two apps at once: a streamer's real OBS
// (or Streamlabs) and Ascent's recorder. These are the decisions the game
// capture source makes about that, kept free of Windows and libobs so
// ascent-obs/tests/hook_share_test.cpp can pin them.
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* How long a new capture waits while the old one still shows a frame: the
 * hook publishes a capture before it has copied a frame into it. */
#define HOOK_SHARE_SWITCH_DELAY_MS 100
/* How long the capture we read may be gone before we restart the hook. */
#define HOOK_SHARE_LOST_GRACE_MS 500
/* The least time between two restarts we ask for. */
#define HOOK_SHARE_TAKEOVER_GAP_MS 3000

struct hook_share_switch {
	uint32_t pending_map_id;
	uint64_t pending_ts;
};

/* Whether to open the hook's current capture `map_id` now. `seen_map_id`:
 * the capture we last opened. `capturing`: we show a frame from it.
 * A new id is opened no sooner than the tick after it was first seen: the
 * hook writes the id before the capture's size and type. */
static inline bool hook_share_open_capture(struct hook_share_switch *s,
					   uint32_t map_id,
					   uint32_t seen_map_id,
					   bool capturing, uint64_t now)
{
	if (!map_id || map_id == seen_map_id)
		return false;
	if (s->pending_map_id != map_id) {
		s->pending_map_id = map_id;
		s->pending_ts = now;
		return false;
	}
	if (!capturing)
		return true;
	return now - s->pending_ts >= HOOK_SHARE_SWITCH_DELAY_MS;
}

enum hook_share_lost {
	HOOK_SHARE_FINE,
	/* the section is gone: note when */
	HOOK_SHARE_LOST_NOTED,
	HOOK_SHARE_WAIT,
	/* keep the hook alive ourselves and signal its restart */
	HOOK_SHARE_TAKE_OVER,
};

/* The capture we read still has its texture section (`section_exists`)?
 * `lost_ts`: when it was first seen gone (0: not gone). */
static inline enum hook_share_lost
hook_share_check_lost(uint64_t *lost_ts, bool section_exists,
		      uint64_t last_takeover_ts, uint64_t now)
{
	if (section_exists) {
		*lost_ts = 0;
		return HOOK_SHARE_FINE;
	}
	if (!*lost_ts) {
		*lost_ts = now;
		return HOOK_SHARE_LOST_NOTED;
	}
	if (now - *lost_ts >= HOOK_SHARE_LOST_GRACE_MS &&
	    (!last_takeover_ts ||
	     now - last_takeover_ts >= HOOK_SHARE_TAKEOVER_GAP_MS))
		return HOOK_SHARE_TAKE_OVER;
	return HOOK_SHARE_WAIT;
}

/* The frame interval to write into hook_info, or 0 to leave it: ours when
 * none is set yet (0: upstream OBS always writes one), otherwise only a
 * shorter one than `current`, so neither app ever gets fewer frames than
 * it asked for. */
static inline uint64_t hook_share_frame_interval(uint64_t current,
						 uint64_t own)
{
	return own && (!current || current > own) ? own : 0;
}

/* Whether stopping our capture signals the hook's stop event. */
static inline bool hook_share_signals_stop(bool obs_flavor)
{
	/* OBS's hook may serve a real OBS as well, and its stop would end that
	 * app's capture. Ascent's own hook never had the stop signalled. */
	(void)obs_flavor;
	return false;
}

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

// ASCENT_EDIT_START: OBS hook sharing (interval every tick)
/* The hook keeps one interval for every app reading it, and the last writer
 * wins: upstream OBS writes its own about every 2 s, a slower one when it
 * records at a lower rate or limits its capture rate. Each video tick we put
 * ours back (game-capture.c lower_shared_frame_interval); these say what a
 * write was, for the log. */
enum hook_share_interval_write {
	/* as fast as ours or faster, or we have none yet: leave it */
	HOOK_SHARE_INTERVAL_KEEP,
	/* none set yet: ours, not a correction */
	HOOK_SHARE_INTERVAL_FIRST,
	/* still the one we wrote, and our own got shorter: not a correction */
	HOOK_SHARE_INTERVAL_OWN_CHANGE,
	/* someone else wrote a slower one: ours again, counted */
	HOOK_SHARE_INTERVAL_CORRECT,
};

/* `current`: hook_info's interval now. `own`: ours. `last_written`: what we
 * last wrote there (0: nothing yet). */
static inline enum hook_share_interval_write
hook_share_interval_decide(uint64_t current, uint64_t own,
			   uint64_t last_written)
{
	if (!hook_share_frame_interval(current, own))
		return HOOK_SHARE_INTERVAL_KEEP;
	if (!current)
		return HOOK_SHARE_INTERVAL_FIRST;
	if (current == last_written)
		return HOOK_SHARE_INTERVAL_OWN_CHANGE;
	return HOOK_SHARE_INTERVAL_CORRECT;
}

/* The capture-health checks (capture lost, takeover) run this often; the
 * interval correction runs every tick, ahead of this gate (hook_share_tick). */
#define HOOK_SHARE_CHECK_MS 250

/* Whether the health checks run this tick; notes `now` when they do. */
static inline bool hook_share_check_due(uint64_t *last_check_ts, uint64_t now)
{
	if (now - *last_check_ts < HOOK_SHARE_CHECK_MS)
		return false;
	*last_check_ts = now;
	return true;
}

/* How often the log sums up the corrections, while there are new ones. */
#define HOOK_SHARE_INTERVAL_REPORT_MS 30000

/* Corrections in one capture (zeroed when the capture stops). */
struct hook_share_interval_stats {
	uint32_t total;
	/* `total` when the last line was logged */
	uint32_t reported;
	/* when that line was logged */
	uint64_t reported_ts;
	/* the slowest interval replaced since that line */
	uint64_t slowest;
};

/* Count one correction of `found`. True for the capture's first one, which
 * the caller logs at once (and that counts as reported). */
static inline bool
hook_share_interval_note(struct hook_share_interval_stats *s, uint64_t found,
			 uint64_t now)
{
	s->total++;
	if (s->total == 1) {
		s->reported = 1;
		s->reported_ts = now;
		s->slowest = 0;
		return true;
	}
	if (found > s->slowest)
		s->slowest = found;
	return false;
}

/* Whether to log a summary now: corrections since the last line, and
 * HOOK_SHARE_INTERVAL_REPORT_MS since it, or `flush` (the capture stops). */
static inline bool
hook_share_interval_report_due(const struct hook_share_interval_stats *s,
			       uint64_t now, bool flush)
{
	if (s->total <= s->reported)
		return false;
	return flush || now - s->reported_ts >= HOOK_SHARE_INTERVAL_REPORT_MS;
}

/* After logging a summary. */
static inline void
hook_share_interval_reported(struct hook_share_interval_stats *s, uint64_t now)
{
	s->reported = s->total;
	s->reported_ts = now;
	s->slowest = 0;
}

/* Swaps *slot from `expected` to `wanted` only if it still holds `expected`;
 * returns what it held. game-capture.c passes InterlockedCompareExchange64. */
typedef uint64_t (*hook_share_swap_fn)(volatile uint64_t *slot,
				       uint64_t wanted, uint64_t expected);

/* One interval correction: read hook_info's interval at `slot`, write `own`
 * if it is unset or slower, and count it. The other app may write between
 * our read and our swap: then its value stays (the next tick decides again)
 * and this returns KEEP. `*found`: the interval we replaced. `*first`: this
 * was the capture's first correction, for the caller to log.
 * `paused` (tabbed out): we take no pictures, so the other app keeps the rate
 * it asked for, and the first call after resuming corrects. Every caller
 * (each tick, and reset_frame_interval at init, takeover and every ~2 s)
 * comes through here. Only an empty hook is still given ours: at 0 the hook
 * copies every frame the game draws. */
static inline enum hook_share_interval_write
hook_share_interval_apply(volatile uint64_t *slot, uint64_t own,
			  uint64_t *written,
			  struct hook_share_interval_stats *stats, uint64_t now,
			  bool paused, hook_share_swap_fn swap, uint64_t *found,
			  bool *first)
{
	uint64_t current = *slot;
	enum hook_share_interval_write write =
		hook_share_interval_decide(current, own, *written);
	*found = current;
	*first = false;
	if (write == HOOK_SHARE_INTERVAL_KEEP)
		return write;
	if (paused && write != HOOK_SHARE_INTERVAL_FIRST)
		return HOOK_SHARE_INTERVAL_KEEP;
	if (swap(slot, own, current) != current)
		return HOOK_SHARE_INTERVAL_KEEP;
	*written = own;
	if (write == HOOK_SHARE_INTERVAL_CORRECT)
		*first = hook_share_interval_note(stats, current, now);
	return write;
}

/* One video tick of check_shared_capture, in its order: the interval
 * correction (`correct`, which skips while paused: hook_share_interval_apply)
 * every tick, then the 250 ms gate. Returns whether the capture-health checks
 * run this tick. */
static inline bool hook_share_tick(uint64_t *last_check_ts, uint64_t now,
				   void (*correct)(void *ctx), void *ctx)
{
	correct(ctx);
	return hook_share_check_due(last_check_ts, now);
}
// ASCENT_EDIT_END: OBS hook sharing (interval every tick)

/* Whether stopping our capture signals the hook's stop event. */
static inline bool hook_share_signals_stop(bool obs_flavor)
{
	/* OBS's hook may serve a real OBS as well, and its stop would end that
	 * app's capture. Ascent's own hook never had the stop signalled. */
	(void)obs_flavor;
	return false;
}

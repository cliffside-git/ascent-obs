#pragma once

#include <stdbool.h>
#include <stdint.h>

/* An H.264 reference can arrive before the B pictures that precede it
 * on screen. Compare the largest presentation time with the next slot
 * implied by the packet count since the keyframe. */
struct replay_tail {
	int64_t next_pts;
	int64_t highest_pts;
	uint64_t wait_until_ns;
	bool started;
};

static inline void replay_tail_video(struct replay_tail *tail, int64_t pts,
				     uint32_t step, bool keyframe)
{
	if (keyframe || !tail->started) {
		tail->started = true;
		tail->next_pts = pts;
		tail->highest_pts = pts;
	}
	if (pts > tail->highest_pts)
		tail->highest_pts = pts;
	tail->next_pts += step;
}

static inline bool replay_tail_ready(struct replay_tail *tail, int64_t target,
				     int64_t packet_pts, uint64_t now_ns)
{
	if (target <= 1) {
		tail->wait_until_ns = 0;
		return target == 1; /* forced stop */
	}
	if (!tail->wait_until_ns && packet_pts < target)
		return false;
	if (tail->started && tail->highest_pts >= tail->next_pts) {
		/* Bound the extra wait if the encoder really lost a frame. */
		if (!tail->wait_until_ns)
			tail->wait_until_ns = now_ns + 200000000ULL;
		if (now_ns < tail->wait_until_ns)
			return false;
	}
	tail->wait_until_ns = 0;
	return true;
}

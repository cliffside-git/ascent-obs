#pragma once

#include "../platform.h"
#include "win-version.h"
#include <windows.h>

/* One timer per graphics thread. A failed attempt stays on the regular
 * OBS wait until the next recording, even if timer creation is denied. */
struct game_frame_timer {
	HANDLE handle;
	bool requested;
};

static inline bool game_frame_timer_needed(bool single_game, bool gpu,
					    uint64_t interval_ns)
{
	/* Include 60000/1001. Other frame rates retain normal OBS pacing. */
	return single_game && !gpu && interval_ns >= 1000000000ULL / 60 &&
	       interval_ns <= (1001000000000ULL + 59999) / 60000;
}

static inline void game_frame_timer_update(struct game_frame_timer *timer,
					   bool needed)
{
	if (timer->requested == needed)
		return;
	timer->requested = needed;

	if (needed) {
		/* Windows 11 can coarsen Sleep for an invisible recorder. */
		struct win_version_info version = {0};
		get_win_ver(&version);
		if (version.build < 22000)
			return;
		timer->handle = CreateWaitableTimerExW(
			NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
			TIMER_MODIFY_STATE | SYNCHRONIZE);
	} else if (timer->handle) {
		CloseHandle(timer->handle);
		timer->handle = NULL;
	}
}

static inline bool game_frame_wait(struct game_frame_timer *timer,
				   uint64_t deadline)
{
	if (!timer->handle)
		return os_sleepto_ns(deadline);

	uint64_t now = os_gettime_ns();
	if (now >= deadline)
		return false;

	/* Leave only the last 300 us for the usual OBS deadline check. The
	 * kernel timer takes a negative relative time in 100 ns units. */
	uint64_t remaining = deadline - now;
	if (remaining > 300000) {
		LARGE_INTEGER due;
		due.QuadPart = -(LONGLONG)((remaining - 300000 + 99) / 100);
		if (!SetWaitableTimer(timer->handle, &due, 0, NULL, NULL, FALSE) ||
		    WaitForSingleObject(timer->handle, 20) != WAIT_OBJECT_0) {
			CloseHandle(timer->handle);
			timer->handle = NULL;
		}
	}

	/* Like os_sleepto_ns, report whether we reached the wait before
	 * the deadline. Oversleep is accounted on the next graphics tick. */
	os_sleepto_ns(deadline);
	return true;
}

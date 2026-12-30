#pragma once

/* Which graphics hook game capture talks to.
 *
 * "ascent" is our own fork's hook (ascent-graphics-hook32/64.dll, Ascent_*
 * object names, hook_info with ready_to_capture). "obs" is upstream OBS
 * Studio's unmodified, OBS-signed hook (graphics-hook32/64.dll, CaptureHook_*
 * names, the 648-byte hook_info), shipped in data/obs-plugins/win-capture/obs/.
 *
 * Everything here is plain C with no libobs dependency, so the tests can
 * check the names and layouts on their own. */

#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>
#include <inttypes.h>

#include "graphics-hook-info.h"
#include "obs-hook-info.h"

#define HOOK_FLAVOR_ASCENT_NAME "ascent"
#define HOOK_FLAVOR_OBS_NAME "obs"

/* OBS's files, relative to the win-capture data folder. */
#define OBS_HOOK_DIR "obs/"

enum hook_flavor {
	HOOK_FLAVOR_ASCENT,
	HOOK_FLAVOR_OBS,
};

struct hook_profile {
	enum hook_flavor flavor;
	const char *name;

	const wchar_t *event_restart;
	const wchar_t *event_stop;
	const wchar_t *event_hook_ready;
	const wchar_t *event_hook_exit;
	const wchar_t *event_hook_init;
	const wchar_t *keepalive;
	const wchar_t *texture_mutex1;
	const wchar_t *texture_mutex2;
	const wchar_t *shmem_hook_info;
	const wchar_t *shmem_texture;
	const char *pipe;

	/* the hook creates its hook_info section with exactly this size; a
	 * larger view of it fails */
	size_t hook_info_size;

	/* data files, relative to the win-capture data folder */
	const char *hook_dll32;
	const char *hook_dll64;
	const char *inject_helper32;
	const char *inject_helper64;

	/* our helper takes the pid as a 4th argument and finds the thread
	 * itself; upstream's takes exactly 3 and refuses thread id 0 */
	bool helper_takes_pid;
};

/* Compile-time check that works in C and C++ alike. */
#define HOOK_PROFILE_ASSERT(cond, name) \
	typedef char hook_profile_assert_##name[(cond) ? 1 : -1]

HOOK_PROFILE_ASSERT(sizeof(struct obs_hook_info) == OBS_HOOK_INFO_SIZE,
		    obs_hook_info_is_648_bytes);

/* Every field the plugin reads or writes outside write_hook_options() must sit
 * at the same offset in both layouts. Ours only differs after
 * capture_overlay, where it inserts ready_to_capture. */
#define HOOK_PROFILE_SAME_OFFSET(field)                                        \
	HOOK_PROFILE_ASSERT(offsetof(struct hook_info, field) ==               \
				    offsetof(struct obs_hook_info, field),     \
			    same_offset_##field)
HOOK_PROFILE_SAME_OFFSET(hook_ver_major);
HOOK_PROFILE_SAME_OFFSET(hook_ver_minor);
HOOK_PROFILE_SAME_OFFSET(type);
HOOK_PROFILE_SAME_OFFSET(window);
HOOK_PROFILE_SAME_OFFSET(format);
HOOK_PROFILE_SAME_OFFSET(cx);
HOOK_PROFILE_SAME_OFFSET(cy);
HOOK_PROFILE_SAME_OFFSET(pitch);
HOOK_PROFILE_SAME_OFFSET(map_id);
HOOK_PROFILE_SAME_OFFSET(map_size);
HOOK_PROFILE_SAME_OFFSET(flip);
HOOK_PROFILE_SAME_OFFSET(frame_interval);
HOOK_PROFILE_SAME_OFFSET(UNUSED_use_scale);
HOOK_PROFILE_SAME_OFFSET(force_shmem);
HOOK_PROFILE_SAME_OFFSET(capture_overlay);
#undef HOOK_PROFILE_SAME_OFFSET
// ASCENT_EDIT_START: OBS hook sharing (interval every tick)
/* The plugin swaps frame_interval with InterlockedCompareExchange64, which
 * needs it 8-byte aligned; the section's view starts on a page. */
HOOK_PROFILE_ASSERT(offsetof(struct obs_hook_info, frame_interval) % 8 == 0,
		    frame_interval_is_8_byte_aligned);
// ASCENT_EDIT_END: OBS hook sharing (interval every tick)

static const struct hook_profile hook_profile_ascent = {
	HOOK_FLAVOR_ASCENT,
	HOOK_FLAVOR_ASCENT_NAME,
	EVENT_CAPTURE_RESTART,
	EVENT_CAPTURE_STOP,
	EVENT_HOOK_READY,
	EVENT_HOOK_EXIT,
	EVENT_HOOK_INIT,
	WINDOW_HOOK_KEEPALIVE,
	MUTEX_TEXTURE1,
	MUTEX_TEXTURE2,
	SHMEM_HOOK_INFO,
	SHMEM_TEXTURE,
	PIPE_NAME,
	sizeof(struct hook_info),
	"ascent-graphics-hook32.dll",
	"ascent-graphics-hook64.dll",
	"inject-helper32.exe",
	"inject-helper64.exe",
	true,
};

static const struct hook_profile hook_profile_obs = {
	HOOK_FLAVOR_OBS,
	HOOK_FLAVOR_OBS_NAME,
	OBS_EVENT_CAPTURE_RESTART,
	OBS_EVENT_CAPTURE_STOP,
	OBS_EVENT_HOOK_READY,
	OBS_EVENT_HOOK_EXIT,
	OBS_EVENT_HOOK_INIT,
	OBS_WINDOW_HOOK_KEEPALIVE,
	OBS_MUTEX_TEXTURE1,
	OBS_MUTEX_TEXTURE2,
	OBS_SHMEM_HOOK_INFO,
	OBS_SHMEM_TEXTURE,
	OBS_PIPE_NAME,
	sizeof(struct obs_hook_info),
	OBS_HOOK_DIR "graphics-hook32.dll",
	OBS_HOOK_DIR "graphics-hook64.dll",
	OBS_HOOK_DIR "inject-helper32.exe",
	OBS_HOOK_DIR "inject-helper64.exe",
	false,
};

/* An unknown or empty flavour is ours: an app that doesn't know about
 * flavours keeps today's behaviour. */
static inline const struct hook_profile *hook_profile_from_name(const char *name,
							       bool *known)
{
	bool is_obs = name && strcmp(name, HOOK_FLAVOR_OBS_NAME) == 0;
	bool is_ascent = !name || !*name ||
			 strcmp(name, HOOK_FLAVOR_ASCENT_NAME) == 0;
	if (known)
		*known = is_obs || is_ascent;
	return is_obs ? &hook_profile_obs : &hook_profile_ascent;
}

/* "<base><id>", the name of every per-process event, mutex, section and the
 * keep-alive mutex. Returns false if it didn't fit. */
static inline bool hook_profile_object_name(const wchar_t *base, DWORD id,
					    wchar_t *out, size_t out_len)
{
	int len = _snwprintf(out, out_len, L"%s%lu", base, id);
	return len > 0 && (size_t)len < out_len;
}

/* "<texture base>_<window>_<map id>": the section the hook copies frames
 * into. Both hooks format the window handle as a 32-bit value. */
static inline bool hook_profile_texture_map_name(const struct hook_profile *p,
						 uint64_t window,
						 uint32_t map_id, wchar_t *out,
						 size_t out_len)
{
	int len = _snwprintf(out, out_len, L"%s_%" PRIu64 L"_%lu",
			     p->shmem_texture, window, (unsigned long)map_id);
	return len > 0 && (size_t)len < out_len;
}

static inline bool hook_profile_pipe_name(const struct hook_profile *p,
					  DWORD id, char *out, size_t out_len)
{
	int len = snprintf(out, out_len, "%s%lu", p->pipe, id);
	return len > 0 && (size_t)len < out_len;
}

/* The inject helper's command line. Ours: "helper" "dll" anti_cheat id pid.
 * Upstream's: "helper" "dll" anti_cheat id, exactly. With anti_cheat the id
 * is the thread to hook through, otherwise the process. Pass helper NULL for
 * the ShellExecuteEx form (parameters only). */
static inline bool hook_profile_helper_args(const struct hook_profile *p,
					    const wchar_t *helper,
					    const wchar_t *dll, bool anti_cheat,
					    DWORD thread_id, DWORD process_id,
					    wchar_t *out, size_t out_len)
{
	DWORD id = anti_cheat ? thread_id : process_id;
	int len;

	if (p->helper_takes_pid) {
		len = helper ? _snwprintf(out, out_len,
					  L"\"%s\" \"%s\" %lu %lu %lu", helper,
					  dll, (unsigned long)anti_cheat, id,
					  process_id)
			     : _snwprintf(out, out_len, L"\"%s\" %lu %lu %lu",
					  dll, (unsigned long)anti_cheat, id,
					  process_id);
	} else {
		len = helper ? _snwprintf(out, out_len, L"\"%s\" \"%s\" %lu %lu",
					  helper, dll,
					  (unsigned long)anti_cheat, id)
			     : _snwprintf(out, out_len, L"\"%s\" %lu %lu", dll,
					  (unsigned long)anti_cheat, id);
	}
	return len > 0 && (size_t)len < out_len;
}

/* The thread that owns the process's main window: the first visible,
 * unowned top-level window, else any top-level window of the process. The
 * same rule as our inject helper's find_process_thread_id. 0 if the process
 * has no window yet. */
struct hook_profile_window_search {
	DWORD process_id;
	DWORD any_thread;
	DWORD main_thread;
};

static inline BOOL CALLBACK hook_profile_enum_window(HWND window, LPARAM param)
{
	struct hook_profile_window_search *s =
		(struct hook_profile_window_search *)param;
	DWORD pid = 0;
	DWORD tid = GetWindowThreadProcessId(window, &pid);

	if (pid != s->process_id || !tid)
		return TRUE;
	if (!s->any_thread)
		s->any_thread = tid;
	if (GetWindow(window, GW_OWNER) == NULL && IsWindowVisible(window)) {
		s->main_thread = tid;
		return FALSE;
	}
	return TRUE;
}

static inline DWORD hook_profile_main_window_thread(DWORD process_id)
{
	struct hook_profile_window_search s = {process_id, 0, 0};
	EnumWindows(hook_profile_enum_window, (LPARAM)&s);
	return s.main_thread ? s.main_thread : s.any_thread;
}

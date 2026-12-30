#include <inttypes.h>
#include <obs-module.h>
#include <obs-hotkey.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/windows/window-helpers.h>
#include <windows.h>
#include <dxgi.h>
#include <util/sse-intrin.h>
#include <util/util_uint64.h>
#include <ipc-util/pipe.h>
#include <util/windows/obfuscate.h>
#include "inject-library.h"
#include "compat-helpers.h"
#include "graphics-hook-info.h"
#include "graphics-hook-ver.h"
// ASCENT_EDIT_START: OBS hook flavour
#include "hook-profile.h"
#include "hook-signer.h"
// ASCENT_EDIT_END: OBS hook flavour
#include "cursor-capture.h"
#include "app-helpers.h"
#include "audio-helpers.h"
#include "nt-stuff.h"
#include "hook-share.h" // ASCENT_EDIT: OBS hook sharing
#include "hdr-probe.h" // ASCENT_EDIT: HDR games through the hook

#if defined(_WIN32) || defined(_WIN64) //WINDOWS
#include <windows.h>
#include <tlhelp32.h>
#endif
#define do_log(level, format, ...)                  \
	blog(level, "[game-capture: '%s'] " format, \
	     obs_source_get_name(gc->source), ##__VA_ARGS__)

#define warn(format, ...) do_log(LOG_WARNING, format, ##__VA_ARGS__)
#define info(format, ...) do_log(LOG_INFO, format, ##__VA_ARGS__)
#define debug(format, ...) do_log(LOG_DEBUG, format, ##__VA_ARGS__)

/* clang-format off */

#define SETTING_MODE                 "capture_mode"
#define SETTING_CAPTURE_WINDOW       "window"
#define SETTING_WINDOW_PRIORITY      "priority"
#define SETTING_COMPATIBILITY        "sli_compatibility"
#define SETTING_CURSOR               "capture_cursor"
#define SETTING_TRANSPARENCY         "allow_transparency"
#define SETTING_PREMULTIPLIED_ALPHA  "premultiplied_alpha"
#define SETTING_LIMIT_FRAMERATE      "limit_framerate"
#define SETTING_CAPTURE_OVERLAYS     "capture_overlays"
#define SETTING_ANTI_CHEAT_HOOK      "anti_cheat_hook"
#define SETTING_HOOK_RATE            "hook_rate"
#define SETTING_RGBA10A2_SPACE       "rgb10a2_space"
#define SETTINGS_COMPAT_INFO         "compat_info"
#define SETTING_PROCESS_ID            "process_id"
#define SETTING_GAME_IN_FOREGROUND    "in_foreground"
// ASCENT_EDIT_START: OBS hook flavour
/* "ascent" (default) or "obs": see hook-profile.h */
#define SETTING_HOOK_FLAVOR           "hook_flavor"
/* obs flavour: give up when the hook hasn't loaded this long after the first
 * successful injection */
#define SETTING_HOOK_LOAD_TIMEOUT_MS  "hook_load_timeout_ms"
#define DEFAULT_HOOK_LOAD_TIMEOUT_MS  10000
// ASCENT_EDIT_END: OBS hook flavour


/* deprecated */
#define SETTING_ANY_FULLSCREEN   "capture_any_fullscreen"

#define SETTING_MODE_ANY         "any_fullscreen"
#define SETTING_MODE_WINDOW      "window"
#define SETTING_MODE_HOTKEY      "hotkey"
#define SETTING_MODE_PROCESS     "process"

#define HOTKEY_START             "hotkey_start"
#define HOTKEY_STOP              "hotkey_stop"

#define TEXT_MODE                  obs_module_text("Mode")
#define TEXT_GAME_CAPTURE          obs_module_text("GameCapture")
#define TEXT_ANY_FULLSCREEN        obs_module_text("GameCapture.AnyFullscreen")
#define TEXT_SLI_COMPATIBILITY     obs_module_text("SLIFix")
#define TEXT_ALLOW_TRANSPARENCY    obs_module_text("AllowTransparency")
#define TEXT_PREMULTIPLIED_ALPHA   obs_module_text("PremultipliedAlpha")
#define TEXT_WINDOW                obs_module_text("WindowCapture.Window")
#define TEXT_MATCH_PRIORITY        obs_module_text("WindowCapture.Priority")
#define TEXT_MATCH_TITLE           obs_module_text("WindowCapture.Priority.Title")
#define TEXT_MATCH_CLASS           obs_module_text("WindowCapture.Priority.Class")
#define TEXT_MATCH_EXE             obs_module_text("WindowCapture.Priority.Exe")
#define TEXT_CAPTURE_CURSOR        obs_module_text("CaptureCursor")
#define TEXT_LIMIT_FRAMERATE       obs_module_text("GameCapture.LimitFramerate")
#define TEXT_CAPTURE_OVERLAYS      obs_module_text("GameCapture.CaptureOverlays")
#define TEXT_ANTI_CHEAT_HOOK       obs_module_text("GameCapture.AntiCheatHook")
#define TEXT_HOOK_RATE             obs_module_text("GameCapture.HookRate")
#define TEXT_HOOK_RATE_SLOW        obs_module_text("GameCapture.HookRate.Slow")
#define TEXT_HOOK_RATE_NORMAL      obs_module_text("GameCapture.HookRate.Normal")
#define TEXT_HOOK_RATE_FAST        obs_module_text("GameCapture.HookRate.Fast")
#define TEXT_HOOK_RATE_FASTEST     obs_module_text("GameCapture.HookRate.Fastest")
#define TEXT_RGBA10A2_SPACE        obs_module_text("GameCapture.Rgb10a2Space")
#define TEXT_RGBA10A2_SPACE_SRGB   obs_module_text("GameCapture.Rgb10a2Space.Srgb")
#define TEXT_RGBA10A2_SPACE_2100PQ obs_module_text("GameCapture.Rgb10a2Space.2100PQ")

#define TEXT_MODE_ANY            TEXT_ANY_FULLSCREEN
#define TEXT_MODE_WINDOW         obs_module_text("GameCapture.CaptureWindow")
#define TEXT_MODE_HOTKEY         obs_module_text("GameCapture.UseHotkey")

#define TEXT_HOTKEY_START        obs_module_text("GameCapture.HotkeyStart")
#define TEXT_HOTKEY_STOP         obs_module_text("GameCapture.HotkeyStop")

/* clang-format on */

#define DEFAULT_RETRY_INTERVAL 2.0f
#define ERROR_RETRY_INTERVAL 4.0f

// ASCENT_EDIT_START: Carried over (empty)
// Option C (WS5-01): the Common Files inject-helper lookup was removed; the
// helper is always loaded from the module folder. Shlobj.h stays for the
// ShellExecuteEx fallback in create_inject_process_shell.
#include <Shlobj.h>
// ASCENT_EDIT_END: Carried over (empty)

enum capture_mode {
	CAPTURE_MODE_ANY,
	CAPTURE_MODE_WINDOW,
	CAPTURE_MODE_HOTKEY,
	CAPTURE_MODE_PROCESS
};

enum hook_rate {
	HOOK_RATE_SLOW,
	HOOK_RATE_NORMAL,
	HOOK_RATE_FAST,
	HOOK_RATE_FASTEST
};

#define RGBA10A2_SPACE_SRGB "srgb"
#define RGBA10A2_SPACE_2100PQ "2100pq"

struct game_capture_config {
	char *title;
	char *class;
	char *executable;
	enum window_priority priority;
	enum capture_mode mode;
	bool cursor;
	bool force_shmem;
	bool allow_transparency;
	bool premultiplied_alpha;
	bool limit_framerate;
	bool capture_overlays;
	bool anticheat_hook;
	enum hook_rate hook_rate;
	bool is_10a2_2100pq;
	bool capture_audio;
	uint32_t process_id;
	// ASCENT_EDIT_START: OBS hook flavour
	const struct hook_profile *profile;
	uint32_t hook_load_timeout_ms;
	// ASCENT_EDIT_END: OBS hook flavour
};

typedef DPI_AWARENESS_CONTEXT(WINAPI *PFN_SetThreadDpiAwarenessContext)(
	DPI_AWARENESS_CONTEXT);
typedef DPI_AWARENESS_CONTEXT(WINAPI *PFN_GetThreadDpiAwarenessContext)(VOID);
typedef DPI_AWARENESS_CONTEXT(WINAPI *PFN_GetWindowDpiAwarenessContext)(HWND);

struct game_capture {
	obs_source_t *source;
	obs_source_t *audio_source;

	struct cursor_data cursor_data;
	HANDLE injector_process;
	uint32_t cx;
	uint32_t cy;
	uint32_t pitch;
	DWORD process_id;
	DWORD thread_id;
	HWND next_window;
	HWND window;
	// ASCENT_EDIT_START: Carried over (empty)
	int need_to_retry;
	uint64_t last_retry_ts;
	// ASCENT_EDIT_END: Carried over (empty)
	float retry_time;
	float fps_reset_time;
	float retry_interval;
	int injection_retries;
	struct dstr title;
	struct dstr class;
	struct dstr executable;
	enum window_priority priority;
	obs_hotkey_pair_id hotkey_pair;
	volatile long hotkey_window;
	volatile bool deactivate_hook;
	volatile bool activate_hook_now;
	bool wait_for_target_startup;
	bool showing;
	bool active;
	bool capturing;
	bool shmem_frame_copied;
	bool activate_hook;
	bool process_is_64bit;
	bool error_acquiring;
	bool dwm_capture;
	bool initial_config;
	bool convert_16bit;
	bool is_app;
	bool cursor_hidden;
	bool pause;
	bool force_shmem_internal;
	bool was_ever_active;
	struct game_capture_config config;

	ipc_pipe_server_t pipe;
	gs_texture_t *texture;
	gs_texture_t *extra_texture;
	gs_texrender_t *extra_texrender;
	bool is_10a2_2100pq;
	// ASCENT_EDIT_START: HDR games through the hook
	struct hdr_probe hdr_probe;
	/* SDR white in nits of the game's screen while it has HDR on, else 0 */
	float hdr_screen_white;
	float hdr_screen_check_time;
	bool hdr_output;
	// ASCENT_EDIT_END: HDR games through the hook
	bool linear_sample;
	struct hook_info *global_hook_info;
	HANDLE keepalive_mutex;
	HANDLE hook_init;
	HANDLE hook_restart;
	HANDLE hook_stop;
	HANDLE hook_ready;
	HANDLE hook_exit;
	HANDLE hook_data_map;
	HANDLE global_hook_info_map;
	HANDLE target_process;
	HANDLE texture_mutexes[2];
	wchar_t *app_sid;
	int retrying;
	float cursor_check_time;
	uint32_t open_sht_error_counter;
	// ASCENT_EDIT_START: OBS hook flavour
	/* when the first injection of this hook attempt succeeded (0: none yet) */
	uint64_t inject_started_ts;
	/* the obs-flavour hook never loaded or another app owns the game's hook:
	 * don't inject again until the flavour or the process changes */
	bool hook_gave_up;
	bool logged_waiting_for_window;
	/* the process the three fields above belong to */
	DWORD hook_state_pid;
	// ASCENT_EDIT_END: OBS hook flavour
	// ASCENT_EDIT_START: OBS hook sharing
	/* Another app (a real OBS, Streamlabs) already keeps OBS's hook alive
	 * in this game: we read its capture and never signal the hook. */
	bool hook_shared;
	/* when this process's hook was first found owned by another app */
	uint64_t share_started_ts;
	/* hook_info->map_id of the capture we opened, and its section name */
	uint32_t seen_map_id;
	wchar_t capture_map_name[64];
	/* a newer capture id, and when we first saw it */
	struct hook_share_switch share_switch;
	/* when that section was first seen gone (the hook stopped capturing) */
	uint64_t capture_lost_ts;
	uint64_t last_share_check_ts;
	uint64_t last_takeover_ts;
	/* our own frame interval: the shared hook copies at the faster rate */
	uint64_t own_frame_interval;
	// ASCENT_EDIT_START: OBS hook sharing (interval every tick)
	/* the interval we last wrote into hook_info, and how often another
	 * app's slower one had to be replaced this capture */
	uint64_t interval_written;
	struct hook_share_interval_stats interval_stats;
	// ASCENT_EDIT_END: OBS hook sharing (interval every tick)
	// ASCENT_EDIT_END: OBS hook sharing

	union {
		struct {
			struct shmem_data *shmem_data;
			uint8_t *texture_buffers[2];
		};

		struct shtex_data *shtex_data;
		void *data;
	};

	void (*copy_texture)(struct game_capture *);

	PFN_SetThreadDpiAwarenessContext set_thread_dpi_awareness_context;
	PFN_GetThreadDpiAwarenessContext get_thread_dpi_awareness_context;
	PFN_GetWindowDpiAwarenessContext get_window_dpi_awareness_context;
};

bool HasProcess(DWORD process_id)
{
#if defined(_WIN32) || defined(_WIN64) //WINDOWS
	HANDLE hProcess = OpenProcess(
		PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, process_id);
	bool result = hProcess != NULL;
	if (hProcess) {
		CloseHandle(hProcess);
	}
	if (result)
		return true;

	//for elevated process
	PROCESSENTRY32 entry;
	entry.dwSize = sizeof(PROCESSENTRY32);
	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Process32First(snapshot, &entry) == TRUE) {
		while (Process32Next(snapshot, &entry) == TRUE && !result) {
			if (entry.th32ProcessID == process_id) {
				result = true;
			}
		}
	}

	CloseHandle(snapshot);

	return result;
#else
	return false;
#endif
}

struct graphics_offsets offsets32 = {0};
struct graphics_offsets offsets64 = {0};

static inline bool use_anticheat(struct game_capture *gc)
{
	return gc->config.anticheat_hook && !gc->is_app;
}

static inline HANDLE open_mutex_plus_id(struct game_capture *gc,
					const wchar_t *name, DWORD id)
{
	wchar_t new_name[64];
	_snwprintf(new_name, 64, L"%s%lu", name, id);
	return gc->is_app ? open_app_mutex(gc->app_sid, new_name)
			  : open_mutex(new_name);
}

static inline HANDLE open_mutex_gc(struct game_capture *gc, const wchar_t *name)
{
	return open_mutex_plus_id(gc, name, gc->process_id);
}

static inline HANDLE open_event_plus_id(struct game_capture *gc,
					const wchar_t *name, DWORD id)
{
	wchar_t new_name[64];
	_snwprintf(new_name, 64, L"%s%lu", name, id);
	return gc->is_app ? open_app_event(gc->app_sid, new_name)
			  : open_event(new_name);
}

static inline HANDLE open_event_gc(struct game_capture *gc, const wchar_t *name)
{
	return open_event_plus_id(gc, name, gc->process_id);
}

static inline HANDLE open_map_plus_id(struct game_capture *gc,
				      const wchar_t *name, DWORD id)
{
	wchar_t new_name[64];
	swprintf(new_name, 64, L"%s%lu", name, id);

	debug("map id: %S", new_name);

	return gc->is_app ? open_app_map(gc->app_sid, new_name)
			  : OpenFileMappingW(GC_MAPPING_FLAGS, false, new_name);
}

static inline HANDLE open_hook_info(struct game_capture *gc)
{
	return open_map_plus_id(gc, gc->config.profile->shmem_hook_info,
				gc->process_id);
}

// ASCENT_EDIT_START: OBS hook flavour
static inline bool is_obs_flavor(struct game_capture *gc)
{
	return gc->config.profile &&
	       gc->config.profile->flavor == HOOK_FLAVOR_OBS;
}

/* The hook_info fields past capture_overlay sit at different offsets in the
 * two layouts (ours inserts ready_to_capture), so offsets and
 * allow_srgb_alias are written here and ready_to_capture only for our hook.
 * Every other field has the same offset in both (hook-profile.h asserts it)
 * and is used through struct hook_info. */
static void write_hook_options(struct game_capture *gc)
{
	const struct graphics_offsets *offsets = gc->process_is_64bit
							 ? &offsets64
							 : &offsets32;

	if (is_obs_flavor(gc)) {
		struct obs_hook_info *obs_info =
			(struct obs_hook_info *)gc->global_hook_info;
		obs_info->offsets = *offsets;
		obs_info->allow_srgb_alias = true;
	} else {
		gc->global_hook_info->offsets = *offsets;
		gc->global_hook_info->allow_srgb_alias = true;
	}
}
// ASCENT_EDIT_END: OBS hook flavour

static inline enum gs_color_format convert_format(uint32_t format)
{
	switch (format) {
	case DXGI_FORMAT_R8G8B8A8_UNORM:
		return GS_RGBA;
	case DXGI_FORMAT_B8G8R8X8_UNORM:
		return GS_BGRX;
	case DXGI_FORMAT_B8G8R8A8_UNORM:
		return GS_BGRA;
	case DXGI_FORMAT_R10G10B10A2_UNORM:
		return GS_R10G10B10A2;
	case DXGI_FORMAT_R16G16B16A16_UNORM:
		return GS_RGBA16;
	case DXGI_FORMAT_R16G16B16A16_FLOAT:
		return GS_RGBA16F;
	case DXGI_FORMAT_R32G32B32A32_FLOAT:
		return GS_RGBA32F;
	}

	return GS_UNKNOWN;
}

static void close_handle(HANDLE *p_handle)
{
	HANDLE handle = *p_handle;
	if (handle) {
		if (handle != INVALID_HANDLE_VALUE)
			CloseHandle(handle);
		*p_handle = NULL;
	}
}

static inline HMODULE kernel32(void)
{
	static HMODULE kernel32_handle = NULL;
	if (!kernel32_handle)
		kernel32_handle = GetModuleHandleW(L"kernel32");
	return kernel32_handle;
}

static inline HANDLE open_process(DWORD desired_access, bool inherit_handle,
				  DWORD process_id)
{
	typedef HANDLE(WINAPI * PFN_OpenProcess)(DWORD, BOOL, DWORD);
	static PFN_OpenProcess open_process_proc = NULL;
	if (!open_process_proc)
		open_process_proc = (PFN_OpenProcess)ms_get_obfuscated_func(
			kernel32(), "NuagUykjcxr", 0x1B694B59451ULL);

	return open_process_proc(desired_access, inherit_handle, process_id);
}

static inline float hook_rate_to_float(enum hook_rate rate)
{
	switch (rate) {
	case HOOK_RATE_SLOW:
		return 2.0f;
	case HOOK_RATE_FAST:
		return 0.5f;
	case HOOK_RATE_FASTEST:
		return 0.1f;
	case HOOK_RATE_NORMAL:
		/* FALLTHROUGH */
	default:
		return 1.0f;
	}
}

// ASCENT_EDIT: OBS hook sharing (interval every tick)
static void log_interval_corrections(struct game_capture *gc, bool flush);

// ASCENT_EDIT_START: Carried over (empty)
static void stop_capture_with_error(struct game_capture *gc, const char *error)
{
	if (&gc->pipe) {
		//info("closing pipe %d", gc->process_id);
		ipc_pipe_server_free2(&gc->pipe, 2000);
		//info("pipe closed", gc->process_id);
	}

	/*if (gc->hook_stop) {
		SetEvent(gc->hook_stop);
	}*/

	if (gc->data) {
		UnmapViewOfFile(gc->data);
		gc->data = NULL;
	}

	if (gc->app_sid) {
		LocalFree(gc->app_sid);
		gc->app_sid = NULL;
	}

	// TODO: do we really need this? (need to change sht->shm)
	// ASCENT_EDIT_START: OBS hook flavour
	// ASCENT_EDIT: OBS hook sharing (never, see hook_share_signals_stop)
	if (gc->hook_stop && hook_share_signals_stop(is_obs_flavor(gc)))
		SetEvent(gc->hook_stop);
	if (is_obs_flavor(gc)) {
		// ASCENT_EDIT_START: OBS hook sharing
		/* Upstream's plugin signals the hook's stop event here. A real
		 * OBS may be capturing through the same hook (it started before
		 * us, or joined while we recorded), and a stop would end its
		 * capture too: its game capture would go black until it hooks
		 * again. So we only let go of our keep-alive below: with nobody
		 * else holding one, the hook stops itself at its next 5 s
		 * keep-alive check. */
		// ASCENT_EDIT_START: OBS hook sharing (interval every tick)
		/* before hook_shared and seen_map_id go: the line names them */
		log_interval_corrections(gc, true);
		memset(&gc->interval_stats, 0, sizeof(gc->interval_stats));
		gc->interval_written = 0;
		// ASCENT_EDIT_END: OBS hook sharing (interval every tick)
		gc->hook_shared = false;
		gc->seen_map_id = 0;
		gc->capture_map_name[0] = 0;
		gc->capture_lost_ts = 0;
		gc->last_takeover_ts = 0;
		// ASCENT_EDIT_END: OBS hook sharing
	} else if (gc->config.mode == CAPTURE_MODE_PROCESS &&
		   gc->global_hook_info) {
		gc->global_hook_info->ready_to_capture = false;
	}
	/* inject_started_ts survives: every failed hook try ends here, and the
	 * load timeout counts across tries */
	// ASCENT_EDIT_END: OBS hook flavour

	close_handle(&gc->hook_restart);
	close_handle(&gc->hook_stop);
	close_handle(&gc->hook_ready);
	close_handle(&gc->hook_exit);
	close_handle(&gc->hook_init);
	close_handle(&gc->hook_data_map);
	close_handle(&gc->keepalive_mutex);
	close_handle(&gc->global_hook_info_map);
	close_handle(&gc->target_process);
	close_handle(&gc->texture_mutexes[0]);
	close_handle(&gc->texture_mutexes[1]);

	obs_enter_graphics();
	gs_texrender_destroy(gc->extra_texrender);
	gc->extra_texrender = NULL;
	gs_texture_destroy(gc->extra_texture);
	gc->extra_texture = NULL;
	gs_texture_destroy(gc->texture);
	gc->texture = NULL;
	// ASCENT_EDIT: HDR games through the hook (the answer stays: the same
	// game is hooked again after a stop)
	hdr_probe_restart(&gc->hdr_probe);
	obs_leave_graphics();

	if (gc->active)
		info("capture stopped");

	// if it was previously capturing, send an unhooked signal
	if (gc->capturing) {
		signal_handler_t *sh =
			obs_source_get_signal_handler(gc->source);
		calldata_t data = {0};
		calldata_set_ptr(&data, "source", gc->source);
		signal_handler_signal(sh, "unhooked", &data);
		calldata_free(&data);

		// Also update audio source to stop capturing
		if (gc->audio_source)
			reconfigure_audio_source(gc->audio_source, NULL);
	}

	gc->copy_texture = NULL;
	gc->wait_for_target_startup = false;
	gc->active = false;
	//gc->need_to_retry = 0;
	gc->last_retry_ts = 0;

    bool process_alive = true;
	if (gc->process_id > 0) {
		HANDLE handle = open_process(SYNCHRONIZE, false, gc->process_id);
		process_alive = handle != INVALID_HANDLE_VALUE;
		if (handle != INVALID_HANDLE_VALUE) {
			CloseHandle(handle);
		}

		if (!process_alive) {
			warn("game process (%d) is down", gc->process_id);
		}
	}

	if (gc->capturing || error || !process_alive) {
		gc->capturing = false;
		obs_source_update_capture(gc->source, false, false, error);
	}

	if (gc->global_hook_info) {
		UnmapViewOfFile(gc->global_hook_info);
		gc->global_hook_info = NULL;
	}

	if (gc->retrying)
		gc->retrying--;
}

static void stop_capture(struct game_capture *gc)
{
	stop_capture_with_error(gc, NULL);
}
// ASCENT_EDIT_END: Carried over (empty)

static inline void free_config(struct game_capture_config *config)
{
	bfree(config->title);
	bfree(config->class);
	bfree(config->executable);
	memset(config, 0, sizeof(*config));
}

static void game_capture_destroy(void *data)
{
	struct game_capture *gc = data;
	info("game_capture_destroy");
	stop_capture(gc);

	if (gc->audio_source)
		destroy_audio_source(gc->source, &gc->audio_source);

	signal_handler_t *sh = obs_source_get_signal_handler(gc->source);
	signal_handler_disconnect(sh, "rename", rename_audio_source,
				  &gc->audio_source);

	if (gc->hotkey_pair)
		obs_hotkey_pair_unregister(gc->hotkey_pair);

	obs_enter_graphics();
	cursor_data_free(&gc->cursor_data);
	hdr_probe_free(&gc->hdr_probe); // ASCENT_EDIT: HDR games
	obs_leave_graphics();

	dstr_free(&gc->title);
	dstr_free(&gc->class);
	dstr_free(&gc->executable);
	free_config(&gc->config);
	bfree(gc);
}

static inline bool using_older_non_mode_format(obs_data_t *settings)
{
	return obs_data_has_user_value(settings, SETTING_ANY_FULLSCREEN) &&
	       !obs_data_has_user_value(settings, SETTING_MODE);
}

static inline void get_config(struct game_capture_config *cfg,
			      obs_data_t *settings, const char *window)
{
	const char *mode_str = NULL;

	ms_build_window_strings(window, &cfg->class, &cfg->title,
				&cfg->executable);

	if (using_older_non_mode_format(settings)) {
		bool any = obs_data_get_bool(settings, SETTING_ANY_FULLSCREEN);
		mode_str = any ? SETTING_MODE_ANY : SETTING_MODE_WINDOW;
	} else {
		mode_str = obs_data_get_string(settings, SETTING_MODE);
	}

	if (mode_str && strcmp(mode_str, SETTING_MODE_WINDOW) == 0)
		cfg->mode = CAPTURE_MODE_WINDOW;
	else if (mode_str && strcmp(mode_str, SETTING_MODE_HOTKEY) == 0)
		cfg->mode = CAPTURE_MODE_HOTKEY;
	else if (mode_str && strcmp(mode_str, SETTING_MODE_PROCESS) == 0)
		cfg->mode = CAPTURE_MODE_PROCESS;
	else
		cfg->mode = CAPTURE_MODE_ANY;

	cfg->priority = (enum window_priority)obs_data_get_int(
		settings, SETTING_WINDOW_PRIORITY);
	cfg->force_shmem = obs_data_get_bool(settings, SETTING_COMPATIBILITY);
	cfg->cursor = obs_data_get_bool(settings, SETTING_CURSOR);
	cfg->allow_transparency =
		obs_data_get_bool(settings, SETTING_TRANSPARENCY);
	cfg->premultiplied_alpha =
		obs_data_get_bool(settings, SETTING_PREMULTIPLIED_ALPHA);
	cfg->limit_framerate =
		obs_data_get_bool(settings, SETTING_LIMIT_FRAMERATE);
	cfg->capture_overlays =
		obs_data_get_bool(settings, SETTING_CAPTURE_OVERLAYS);
	cfg->anticheat_hook =
		obs_data_get_bool(settings, SETTING_ANTI_CHEAT_HOOK);
	cfg->process_id =
		(uint32_t)obs_data_get_int(settings, SETTING_PROCESS_ID);
	cfg->hook_rate =
		(enum hook_rate)obs_data_get_int(settings, SETTING_HOOK_RATE);
	cfg->is_10a2_2100pq =
		strcmp(obs_data_get_string(settings, SETTING_RGBA10A2_SPACE),
		       "2100pq") == 0;
	cfg->capture_audio = obs_data_get_bool(settings, SETTING_CAPTURE_AUDIO);
	// ASCENT_EDIT_START: OBS hook flavour
	bool known = true;
	const char *flavor = obs_data_get_string(settings, SETTING_HOOK_FLAVOR);
	cfg->profile = hook_profile_from_name(flavor, &known);
	if (!known)
		blog(LOG_WARNING,
		     "[game-capture] unknown hook_flavor '%s', using '%s'",
		     flavor, cfg->profile->name);
	cfg->hook_load_timeout_ms = (uint32_t)obs_data_get_int(
		settings, SETTING_HOOK_LOAD_TIMEOUT_MS);
	// ASCENT_EDIT_END: OBS hook flavour
}

static inline int s_cmp(const char *str1, const char *str2)
{
	if (!str1 || !str2)
		return -1;

	return strcmp(str1, str2);
}

// ASCENT_EDIT_START: HDR games through the hook
/* what the screen said about this game's 10-bit frames */
static inline bool hdr_reads_pq(const struct game_capture *gc)
{
	return gc->hdr_screen_white > 0.f &&
	       gc->hdr_probe.reading == HDR_READING_PQ;
}

/* The hook's frames hold HDR and the recording doesn't: the source scales
 * them itself (hdr_sdr_multiplier) and passes for an SDR one. */
static inline bool hdr_into_sdr(const struct game_capture *gc,
				enum gs_color_format format)
{
	return gc->hdr_screen_white > 0.f && !gc->hdr_output &&
	       (format == GS_RGBA16F ||
		(format == GS_R10G10B10A2 && gc->is_10a2_2100pq));
}

static void hdr_tick(struct game_capture *gc, float seconds)
{
	const HWND hook_window =
		(HWND)(uintptr_t)gc->global_hook_info->window;
	const HWND window = IsWindow(hook_window) ? hook_window : gc->window;
	if (!gc->texture || !window)
		return;

	const enum gs_color_format format =
		gs_texture_get_color_format(gc->texture);
	if (format != GS_R10G10B10A2 && format != GS_RGBA16F)
		return;

	gc->hdr_screen_check_time -= seconds;
	if (gc->hdr_screen_check_time <= 0.f) {
		const HMONITOR monitor =
			MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
		const float white =
			gs_is_monitor_hdr(monitor)
				? gs_get_monitor_sdr_white_level(monitor)
				: 0.f;
		struct obs_video_info ovi;
		gc->hdr_output = obs_get_video_info(&ovi) &&
				 (ovi.colorspace == VIDEO_CS_2100_PQ ||
				  ovi.colorspace == VIDEO_CS_2100_HLG);
		if (white != gc->hdr_screen_white) {
			info("[hdr] the game's screen: HDR %s, SDR white %.0f nits",
			     white > 0.f ? "on" : "off or unknown", white);
			/* HDR switched on or off changes what the game draws */
			if (white <= 0.f || gc->hdr_screen_white <= 0.f)
				hdr_probe_restart(&gc->hdr_probe);
			gc->hdr_screen_white = white;
		}
		gc->hdr_screen_check_time = 1.f;
	}

	if (format == GS_R10G10B10A2 && gc->hdr_screen_white > 0.f &&
	    !gc->config.is_10a2_2100pq)
		hdr_probe_tick(&gc->hdr_probe, gc->texture,
			       gc->global_hook_info->flip, window,
			       gc->process_id, gc->hdr_screen_white, seconds);
	gc->is_10a2_2100pq = gc->config.is_10a2_2100pq || hdr_reads_pq(gc);
}
// ASCENT_EDIT_END: HDR games through the hook

static inline bool capture_needs_reset(struct game_capture_config *cfg1,
				       struct game_capture_config *cfg2)
{
	if (cfg1->mode != cfg2->mode) {
		return true;

	} else if (cfg1->mode == CAPTURE_MODE_WINDOW &&
		   (s_cmp(cfg1->class, cfg2->class) != 0 ||
		    s_cmp(cfg1->title, cfg2->title) != 0 ||
		    s_cmp(cfg1->executable, cfg2->executable) != 0 ||
		    cfg1->priority != cfg2->priority)) {
		return true;

	} else if (cfg1->force_shmem != cfg2->force_shmem) {
		return true;

	} else if (cfg1->limit_framerate != cfg2->limit_framerate) {
		return true;

	} else if (cfg1->capture_overlays != cfg2->capture_overlays) {
		return true;
	} else if (cfg1->process_id != cfg2->process_id) {
		return true;
	// ASCENT_EDIT_START: OBS hook flavour (never mix two protocols)
	} else if (cfg1->profile != cfg2->profile ||
		   cfg1->hook_load_timeout_ms != cfg2->hook_load_timeout_ms) {
		return true;
	// ASCENT_EDIT_END: OBS hook flavour
	}

	return false;
}

static bool hotkey_start(void *data, obs_hotkey_pair_id id,
			 obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);

	struct game_capture *gc = data;

	if (pressed && gc->config.mode == CAPTURE_MODE_HOTKEY) {
		info("Activate hotkey pressed");
		os_atomic_set_long(&gc->hotkey_window,
				   (long)(uintptr_t)GetForegroundWindow());
		os_atomic_set_bool(&gc->deactivate_hook, true);
		os_atomic_set_bool(&gc->activate_hook_now, true);
	}

	return true;
}

static bool hotkey_stop(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hotkey,
			bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);

	struct game_capture *gc = data;

	if (pressed && gc->config.mode == CAPTURE_MODE_HOTKEY) {
		info("Deactivate hotkey pressed");
		os_atomic_set_bool(&gc->deactivate_hook, true);
	}

	return true;
}

static void game_capture_get_hooked(void *data, calldata_t *cd)
{
	struct game_capture *gc = data;
	if (!gc)
		return;

	calldata_set_bool(cd, "hooked", gc->capturing);

	if (gc->capturing) {
		calldata_set_string(cd, "title", gc->title.array);
		calldata_set_string(cd, "class", gc->class.array);
		calldata_set_string(cd, "executable", gc->executable.array);
	} else {
		calldata_set_string(cd, "title", "");
		calldata_set_string(cd, "class", "");
		calldata_set_string(cd, "executable", "");
	}
}

static void game_capture_update(void *data, obs_data_t *settings)
{
	struct game_capture *gc = data;
	struct game_capture_config cfg;
	bool reset_capture = false;
	const char *window =
		obs_data_get_string(settings, SETTING_CAPTURE_WINDOW);

	get_config(&cfg, settings, window);
	cfg.force_shmem |= gc->force_shmem_internal;

	reset_capture = capture_needs_reset(&cfg, &gc->config);

	bool pause = !obs_data_get_bool(settings, SETTING_GAME_IN_FOREGROUND);

	if (gc->pause != pause) {
		warn("game capture pause state changed: %d -> %d", gc->pause,
		     pause);
	}

	gc->pause = pause;

	gc->error_acquiring = false;

	if (cfg.mode == CAPTURE_MODE_HOTKEY &&
	    gc->config.mode != CAPTURE_MODE_HOTKEY) {
		gc->activate_hook = false;
	} else {
		gc->activate_hook = !!window && !!*window;
	}

	// ASCENT_EDIT_START: OBS hook flavour
	/* tear down with the profile the hook was started with: the two
	 * flavours lay out hook_info differently and stop the hook differently */
	bool profile_changed = cfg.profile != gc->config.profile;
	if (!gc->initial_config && reset_capture) {
		info("stop_capture: game_capture_update");
		stop_capture(gc);
		gc->hook_gave_up = false;
		gc->inject_started_ts = 0;
		gc->share_started_ts = 0; // ASCENT_EDIT: OBS hook sharing
		gc->logged_waiting_for_window = false;
		/* the other hook gets its own injection tries */
		if (profile_changed)
			gc->injection_retries = 0;
	}
	// ASCENT_EDIT_END: OBS hook flavour

	bool force_shmem_internal = gc->force_shmem_internal;
	free_config(&gc->config);
	gc->config = cfg;
	gc->config.force_shmem |= force_shmem_internal;
	gc->retry_interval = DEFAULT_RETRY_INTERVAL *
			     hook_rate_to_float(gc->config.hook_rate);
	gc->wait_for_target_startup = false;
	// ASCENT_EDIT: HDR games through the hook (a focus change updates the
	// settings too; it must not drop what the screen told us)
	gc->is_10a2_2100pq = gc->config.is_10a2_2100pq || hdr_reads_pq(gc);

	dstr_free(&gc->title);
	dstr_free(&gc->class);
	dstr_free(&gc->executable);

	if (cfg.mode == CAPTURE_MODE_WINDOW) {
		dstr_copy(&gc->title, gc->config.title);
		dstr_copy(&gc->class, gc->config.class);
		dstr_copy(&gc->executable, gc->config.executable);
		gc->priority = gc->config.priority;
	}

	if (cfg.mode == CAPTURE_MODE_PROCESS && gc->process_id == 0) {
		gc->process_id = cfg.process_id;
	}

	// ASCENT_EDIT: OBS hook flavour (reset stop moved above the config swap)
	if (gc->initial_config)
		gc->initial_config = false;

	/* Linked audio capture source stuff */
	setup_audio_source(gc->source, &gc->audio_source,
			   cfg.mode == CAPTURE_MODE_WINDOW ? window : NULL,
			   cfg.capture_audio, cfg.priority);
}

extern void wait_for_hook_initialization(void);

static void *game_capture_create(obs_data_t *settings, obs_source_t *source)
{
	struct game_capture *gc = bzalloc(sizeof(*gc));

	wait_for_hook_initialization();

	gc->source = source;
	gc->initial_config = true;
	gc->retry_interval = DEFAULT_RETRY_INTERVAL *
			     hook_rate_to_float(gc->config.hook_rate);
	gc->hotkey_pair = obs_hotkey_pair_register_source(
		gc->source, HOTKEY_START, TEXT_HOTKEY_START, HOTKEY_STOP,
		TEXT_HOTKEY_STOP, hotkey_start, hotkey_stop, gc, gc);

	const HMODULE hModuleUser32 = GetModuleHandle(L"User32.dll");
	if (hModuleUser32) {
		PFN_SetThreadDpiAwarenessContext
			set_thread_dpi_awareness_context =
				(PFN_SetThreadDpiAwarenessContext)GetProcAddress(
					hModuleUser32,
					"SetThreadDpiAwarenessContext");
		PFN_GetThreadDpiAwarenessContext
			get_thread_dpi_awareness_context =
				(PFN_GetThreadDpiAwarenessContext)GetProcAddress(
					hModuleUser32,
					"GetThreadDpiAwarenessContext");
		PFN_GetWindowDpiAwarenessContext
			get_window_dpi_awareness_context =
				(PFN_GetWindowDpiAwarenessContext)GetProcAddress(
					hModuleUser32,
					"GetWindowDpiAwarenessContext");
		if (set_thread_dpi_awareness_context &&
		    get_thread_dpi_awareness_context &&
		    get_window_dpi_awareness_context) {
			gc->set_thread_dpi_awareness_context =
				set_thread_dpi_awareness_context;
			gc->get_thread_dpi_awareness_context =
				get_thread_dpi_awareness_context;
			gc->get_window_dpi_awareness_context =
				get_window_dpi_awareness_context;
		}
	}

	signal_handler_t *sh = obs_source_get_signal_handler(source);
	signal_handler_add(sh, "void unhooked(ptr source)");
	signal_handler_add(
		sh,
		"void hooked(ptr source, string title, string class, string executable)");

	proc_handler_t *ph = obs_source_get_proc_handler(source);
	proc_handler_add(
		ph,
		"void get_hooked(out bool hooked, out string title, out string class, out string executable)",
		game_capture_get_hooked, gc);

	signal_handler_connect(sh, "rename", rename_audio_source,
			       &gc->audio_source);

	gc->open_sht_error_counter = 0;
	gc->pause = false;
	gc->force_shmem_internal = false;
	gc->need_to_retry = 0;
	gc->last_retry_ts = 0;
	gc->was_ever_active = false;
	game_capture_update(gc, settings);
	// ASCENT_EDIT: OBS hook flavour
	info("game capture hook flavor: %s", gc->config.profile->name);
	return gc;
}

#define STOP_BEING_BAD                                                      \
	"  This is most likely due to security software. Please make sure " \
	"that the OBS installation folder is excluded/ignored in the "      \
	"settings of the security software you are using."

static bool check_file_integrity(struct game_capture *gc, const char *file,
				 const char *name)
{
	DWORD error;
	HANDLE handle;
	wchar_t *w_file = NULL;

	if (!file || !*file) {
		warn("Game capture %s not found." STOP_BEING_BAD, name);
		return false;
	}

	if (!os_utf8_to_wcs_ptr(file, 0, &w_file)) {
		warn("Could not convert file name to wide string");
		return false;
	}

	handle = CreateFileW(w_file, GENERIC_READ | GENERIC_EXECUTE,
			     FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);

	bfree(w_file);

	if (handle != INVALID_HANDLE_VALUE) {
		CloseHandle(handle);
		return true;
	}

	error = GetLastError();
	if (error == ERROR_FILE_NOT_FOUND) {
		warn("Game capture file '%s' not found." STOP_BEING_BAD, file);
	} else if (error == ERROR_ACCESS_DENIED) {
		warn("Game capture file '%s' could not be loaded." STOP_BEING_BAD,
		     file);
	} else {
		warn("Game capture file '%s' could not be loaded: %lu." STOP_BEING_BAD,
		     file, error);
	}

	return false;
}

static inline bool is_64bit_windows(void)
{
#ifdef _WIN64
	return true;
#else
	BOOL x86 = false;
	bool success = !!IsWow64Process(GetCurrentProcess(), &x86);
	return success && !!x86;
#endif
}

static inline bool is_64bit_process(HANDLE process)
{
	BOOL x86 = true;
	if (is_64bit_windows()) {
		// ASCENT_EDIT_START: Carried over (empty)
		if (process == NULL) {
			blog(LOG_WARNING, "[game-capture] Game handle is null. mark as 64 bit");
			return true;
			
		}
		// ASCENT_EDIT_END: Carried over (empty)
		bool success = !!IsWow64Process(process, &x86);
		if (!success) {
			return false;
		}
	}

	return !x86;
}

static inline bool open_target_process(struct game_capture *gc)
{
	//MessageBoxW(0, L"open_target_process", L"open_target_process", 0);
	gc->target_process = open_process(
		PROCESS_QUERY_INFORMATION | SYNCHRONIZE, false, gc->process_id);

	if (!gc->target_process) {
		// track elevated process for CAPTURE_MODE_PROCESS mode
		gc->target_process = open_process(
			SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, false,
			gc->process_id);

		if (!gc->target_process) {
			warn("could not open process: %s",
			     gc->config.executable);
			gc->process_is_64bit =
				is_64bit_process(gc->target_process);
			return false;
		}
	}

	gc->process_is_64bit = is_64bit_process(gc->target_process);
	gc->is_app = is_app(gc->target_process);
	if (gc->is_app) {
		gc->app_sid = get_app_sid(gc->target_process);
	}
	return true;
}

static inline bool init_keepalive(struct game_capture *gc)
{
	wchar_t new_name[64];
	swprintf(new_name, 64, L"%s%lu", gc->config.profile->keepalive,
		 gc->process_id);

	/* stop_capture closed ours, so we hold no keep-alive here */
	close_handle(&gc->keepalive_mutex);
	gc->keepalive_mutex = gc->is_app
				      ? create_app_mutex(gc->app_sid, new_name)
				      : CreateMutexW(NULL, false, new_name);
	DWORD error = GetLastError();
	// ASCENT_EDIT_START: OBS hook flavour
	/* an app-container mutex is created without "open if exists", so an
	 * existing one fails the create instead of returning it */
	bool exists = gc->keepalive_mutex && error == ERROR_ALREADY_EXISTS;
	if (!gc->keepalive_mutex && gc->is_app && is_obs_flavor(gc)) {
		HANDLE other = open_app_mutex(gc->app_sid, new_name);
		exists = !!other;
		close_handle(&other);
	}
	// ASCENT_EDIT_END: OBS hook flavour
	if (!gc->keepalive_mutex && !exists) {
		warn("Failed to create keepalive mutex: %lu", error);
		return false;
	}

	// ASCENT_EDIT_START: OBS hook sharing
	/* Someone else already keeps OBS's hook alive in this game: a real OBS
	 * (or Streamlabs, or anything on upstream's protocol) is capturing it.
	 * Share its capture read-only: hold no keep-alive, inject nothing and
	 * signal nothing, so the other app's capture is untouched. If it lets
	 * go of the hook, check_shared_capture takes the hook over. */
	gc->hook_shared = is_obs_flavor(gc) && exists;
	if (is_obs_flavor(gc) && gc->is_app && !exists) {
		/* Upstream OBS creates an app-container keep-alive without
		 * "open if exists": if we held it first, a streamer's OBS
		 * could never capture this game. Leave it to Ascent's hook. */
		warn("hook busy: OBS's hook in app-container process %lu would "
		     "lock a later OBS out of it",
		     gc->process_id);
		stop_capture_with_error(gc, "hook_busy_other_app");
		return false;
	}
	if (gc->hook_shared) {
		close_handle(&gc->keepalive_mutex);
		if (!gc->share_started_ts) {
			gc->share_started_ts = GetTickCount64();
			info("hook shared: another app is capturing process %lu "
			     "with OBS's hook (%S exists); reading its capture "
			     "without signalling the hook",
			     gc->process_id, new_name);
		}
	}
	// ASCENT_EDIT_END: OBS hook sharing

	return true;
}

static inline bool init_texture_mutexes(struct game_capture *gc)
{
	gc->texture_mutexes[0] =
		open_mutex_gc(gc, gc->config.profile->texture_mutex1);
	gc->texture_mutexes[1] =
		open_mutex_gc(gc, gc->config.profile->texture_mutex2);

	if (!gc->texture_mutexes[0] || !gc->texture_mutexes[1]) {
		DWORD error = GetLastError();
		if (error == 2) {
			if (!gc->retrying) {
				gc->retrying = 5;
				info("hook not loaded yet, retrying..");
			}
		} else {
			warn("failed to open texture mutexes: %lu",
			     GetLastError());
		}
		return false;
	}

	return true;
}

static inline bool init_hook_info(struct game_capture *gc);

/* if there's already a hook in the process, then signal and start */
static inline bool attempt_existing_hook(struct game_capture *gc)
{
	gc->hook_restart =
		open_event_gc(gc, gc->config.profile->event_restart);
	if (gc->hook_restart) {
		debug("existing hook found, signaling process: %s",
		      gc->config.executable);
		// ASCENT_EDIT_START: OBS hook flavour
		/* Our hook won't start capturing until init_hook_info sets
		 * ready_to_capture. OBS's hook has no such flag and starts as
		 * soon as it sees the restart, so give it this attempt's
		 * settings first. init_hook calls init_hook_info again; the
		 * second call only rewrites the options. */
		if (is_obs_flavor(gc) && !init_hook_info(gc)) {
			close_handle(&gc->hook_restart);
			return false;
		}
		if (gc->inject_started_ts) {
			info("hook loaded %llu ms after injection",
			     (unsigned long long)(GetTickCount64() -
						  gc->inject_started_ts));
			gc->inject_started_ts = 0;
		}
		// ASCENT_EDIT_END: OBS hook flavour
		SetEvent(gc->hook_restart);
		return true;
	}

	return false;
}

// ASCENT_EDIT_START: OBS hook sharing
// ASCENT_EDIT: OBS hook sharing (interval every tick: comment, compare-exchange, counts)
/* One hook serves both apps, and it copies a frame at most once per
 * hook_info->frame_interval. The last app to write it wins, and upstream OBS
 * writes its own about every 2 s (slower than ours when it records at a lower
 * rate or limits its capture rate), so check_shared_capture calls this every
 * video tick. Ask only for a shorter interval, never a longer one: the hook
 * then offers the other app new pictures at least as often as it asked, and
 * its output keeps its own frame rate. It does see a difference: its capture
 * copies more often than it asked (more GPU copies, a "limit capture
 * framerate" that has less effect while we both capture), which on a GPU near
 * its limit could still cost it pictures. */
static uint64_t swap_frame_interval(volatile uint64_t *slot, uint64_t wanted,
				    uint64_t expected)
{
	return (uint64_t)InterlockedCompareExchange64(
		(volatile LONG64 *)slot, (LONG64)wanted, (LONG64)expected);
}

/* hook_info->map_id for the log: none before the first capture opens */
static const char *map_text(uint32_t map_id, char buf[16])
{
	if (!map_id)
		return "none";
	snprintf(buf, 16, "%u", map_id);
	return buf;
}

static void lower_shared_frame_interval(struct game_capture *gc)
{
	if (!gc->global_hook_info)
		return;
	uint64_t own = gc->own_frame_interval;
	uint64_t found;
	bool first;
	enum hook_share_interval_write write = hook_share_interval_apply(
		&gc->global_hook_info->frame_interval, own,
		&gc->interval_written, &gc->interval_stats, GetTickCount64(),
		gc->pause, swap_frame_interval, &found, &first);
	char map[16];
	switch (write) {
	case HOOK_SHARE_INTERVAL_FIRST:
		info("hook interval: none set, ours %llu ns",
		     (unsigned long long)own);
		break;
	case HOOK_SHARE_INTERVAL_OWN_CHANGE:
		info("hook interval: ours %llu ns -> %llu ns",
		     (unsigned long long)found, (unsigned long long)own);
		break;
	case HOOK_SHARE_INTERVAL_CORRECT:
		if (first)
			info("hook interval: found %llu ns, put back ours "
			     "%llu ns (first correction this capture; "
			     "current_mode=%s current_map=%s)",
			     (unsigned long long)found,
			     (unsigned long long)own,
			     gc->hook_shared ? "shared" : "owned",
			     map_text(gc->seen_map_id, map));
		break;
	default:
		break;
	}
}

/* check_shared_capture's correction, through hook_share_tick */
static void correct_frame_interval(void *ctx)
{
	lower_shared_frame_interval(ctx);
}

/* How often another app's slower interval was replaced, at most every
 * HOOK_SHARE_INTERVAL_REPORT_MS while it goes on, and once more when the
 * capture stops (`flush`). The counts cover the whole capture, across
 * takeovers and new capture ids: current_mode and current_map are the ones
 * at the time of the line. The interval found says how often that app asked
 * the hook to copy, not what it records at. */
static void log_interval_corrections(struct game_capture *gc, bool flush)
{
	uint64_t now = GetTickCount64();
	struct hook_share_interval_stats *s = &gc->interval_stats;
	if (!hook_share_interval_report_due(s, now, flush))
		return;
	char map[16];
	info("hook interval corrections: current_mode=%s current_map=%s "
	     "own_ns=%llu slowest_ns=%llu corrections=%u total=%u "
	     "window_ms=%llu%s",
	     gc->hook_shared ? "shared" : "owned",
	     map_text(gc->seen_map_id, map),
	     (unsigned long long)gc->own_frame_interval,
	     (unsigned long long)s->slowest, s->total - s->reported, s->total,
	     (unsigned long long)(now - s->reported_ts),
	     flush ? " (capture stopped)" : "");
	hook_share_interval_reported(s, now);
}
// ASCENT_EDIT_END: OBS hook sharing

static inline void reset_frame_interval(struct game_capture *gc)
{
	struct obs_video_info ovi;
	uint64_t interval = 0;

	if (obs_get_video_info(&ovi)) {
		interval =
			util_mul_div64(ovi.fps_den, 1000000000ULL, ovi.fps_num);

		/* Always limit capture framerate to some extent.  If a game
		 * running at 900 FPS is being captured without some sort of
		 * limited capture interval, it will dramatically reduce
		 * performance. */
		if (!gc->config.limit_framerate)
			interval /= 2;
	}

	// ASCENT_EDIT_START: OBS hook sharing
	gc->own_frame_interval = interval;
	if (is_obs_flavor(gc)) {
		lower_shared_frame_interval(gc);
		return;
	}
	// ASCENT_EDIT_END: OBS hook sharing
	if (gc->global_hook_info) {
		gc->global_hook_info->frame_interval = interval;
	}
}


static inline bool init_hook_info(struct game_capture *gc)
{
	debug("init_hook_info: init");
	// ASCENT_EDIT_START: OBS hook flavour
	/* the obs flavour maps it early in attempt_existing_hook; then this
	 * only rewrites the options */
	if (!gc->global_hook_info) {
		close_handle(&gc->global_hook_info_map);
		gc->global_hook_info_map = open_hook_info(gc);
		if (!gc->global_hook_info_map) {
			warn("init_hook_info: get_hook_info failed: %lu",
			     GetLastError());
			return false;
		}

		/* exactly the hook's own size: OBS's section is 648 bytes and
		 * a larger view of it fails */
		gc->global_hook_info = MapViewOfFile(
			gc->global_hook_info_map, FILE_MAP_ALL_ACCESS, 0, 0,
			gc->config.profile->hook_info_size);
		if (!gc->global_hook_info) {
			warn("init_hook_info: failed to map data view: %lu",
			     GetLastError());
			return false;
		}
	}
	// ASCENT_EDIT_END: OBS hook flavour

	// ASCENT_EDIT_START: OBS hook sharing
	/* The other app wrote its options when it set up its capture; changing
	 * them (overlays, shared memory) would change its capture too. */
	if (gc->hook_shared) {
		reset_frame_interval(gc);
		return true;
	}
	// ASCENT_EDIT_END: OBS hook sharing

	if (gc->config.force_shmem) {
		warn("init_hook_info: user is forcing shared memory "
		     "(multi-adapter compatibility mode)");
	}

	// ASCENT_EDIT: OBS hook flavour (offsets and allow_srgb_alias move by layout)
	write_hook_options(gc);
	gc->global_hook_info->capture_overlay = gc->config.capture_overlays;
	gc->global_hook_info->force_shmem = gc->config.force_shmem;
	gc->global_hook_info->UNUSED_use_scale = false;
	reset_frame_interval(gc);

	obs_enter_graphics();
	if (!gs_shared_texture_available()) {
		warn("init_hook_info: shared texture capture unavailable");
		gc->global_hook_info->force_shmem = true;
	}

	// ASCENT_EDIT: OBS hook flavour (upstream's layout has no such field)
	if (!is_obs_flavor(gc))
		gc->global_hook_info->ready_to_capture = true;
	debug("init_hook_info: ready to capture");
	obs_leave_graphics();

	return true;
}

static void pipe_log(void *param, uint8_t *data, size_t size)
{
	struct game_capture *gc = param;
	if (data && size)
		info("[Game Log]: %s", data);
}

static inline bool init_pipe(struct game_capture *gc)
{
	// TODO (bfox): understand why calling ipc_pipe_server_free(&gc->pipe);  (on capture_stop)
	// is hang
	//if (gc->config.mode != CAPTURE_MODE_PROCESS) {
	//  return true;
	//}

	// ASCENT_EDIT_START: OBS hook sharing
	/* The pipe's name is per game process and only one app can serve it.
	 * Upstream's plugin gives up on a game whose pipe it can't create, so
	 * a real OBS started while we held it kept its game capture black.
	 * The hook only sends its log lines down the pipe, and connects to
	 * whoever serves it at its next capture start. Leave it to OBS. */
	if (is_obs_flavor(gc))
		return true;
	// ASCENT_EDIT_END: OBS hook sharing

	char name[64];
	hook_profile_pipe_name(gc->config.profile, gc->process_id, name,
			       sizeof(name));

	//if (&gc->pipe && gc->pipe.handle) {
	//  warn("init_pipe: already created");
	// return true;
	//}

	ipc_pipe_server_free(&gc->pipe);

	if (!ipc_pipe_server_start(&gc->pipe, name, pipe_log, gc)) {
		warn("init_pipe: failed to start pipe");
		//return false;
	}

	return true;
}

static inline int inject_library(HANDLE process, const wchar_t *dll)
{
	return inject_library_obf(process, dll, "D|hkqkW`kl{k\\osofj",
				  0xa178ef3655e5ade7, "[uawaRzbhh{tIdkj~~",
				  0x561478dbd824387c, "[fr}pboIe`dlN}",
				  0x395bfbc9833590fd, "\\`zs}gmOzhhBq",
				  0x12897dd89168789a, "GbfkDaezbp~X",
				  0x76aff7238788f7db);
}

static inline bool hook_direct(struct game_capture *gc,
			       const char *hook_path_rel)
{
	wchar_t hook_path_abs_w[MAX_PATH];
	wchar_t *hook_path_rel_w;
	wchar_t *path_ret;
	HANDLE process;
	int ret;

	os_utf8_to_wcs_ptr(hook_path_rel, 0, &hook_path_rel_w);
	if (!hook_path_rel_w) {
		warn("hook_direct: could not convert string");
		return false;
	}

	path_ret = _wfullpath(hook_path_abs_w, hook_path_rel_w, MAX_PATH);
	bfree(hook_path_rel_w);

	if (path_ret == NULL) {
		warn("hook_direct: could not make absolute path");
		return false;
	}

	process = open_process(PROCESS_ALL_ACCESS, false, gc->process_id);
	if (!process) {
		warn("hook_direct: could not open process: %s (%lu)",
		     gc->config.executable, GetLastError());
		return false;
	}

	ret = inject_library(process, hook_path_abs_w);
	CloseHandle(process);

	if (ret != 0) {
		warn("hook_direct: inject failed: %d", ret);
		return false;
	}

	return true;
}

// ASCENT_EDIT_START: Carried over (empty)
static inline bool create_inject_process_shell(struct game_capture *gc,
					       wchar_t *inject_path_w,
					       wchar_t *command_line_w)
{
	if (!os_file_exists_w(inject_path_w)) {
		warn("hook remote: file not found");
		return false;
	}
	SHELLEXECUTEINFO execInfo = {0};
	execInfo.cbSize = sizeof(execInfo);
	execInfo.lpFile = inject_path_w;
	execInfo.lpParameters = command_line_w;

	//execInfo.lpDirectory = cwd;
	execInfo.nShow = SW_HIDE;

	if (!ShellExecuteEx(&execInfo)) {
		return false;
	}
	return true;
}
// ASCENT_EDIT_END: Carried over (empty)

static inline bool create_inject_process(struct game_capture *gc,
					 const char *inject_path,
					 const char *hook_dll,
					 bool use_shell_execute)
{
	wchar_t *command_line_w = malloc(4096 * sizeof(wchar_t));
	wchar_t *inject_path_w;
	wchar_t *hook_dll_w;

	bool anti_cheat = use_anticheat(gc);
	PROCESS_INFORMATION pi = {0};
	STARTUPINFO si = {0};
	bool success = false;

	os_utf8_to_wcs_ptr(inject_path, 0, &inject_path_w);
	os_utf8_to_wcs_ptr(hook_dll, 0, &hook_dll_w);

	wchar_t hook_path_abs_w[MAX_PATH];
	wchar_t *path_ret = _wfullpath(hook_path_abs_w, hook_dll_w, MAX_PATH);

	wchar_t inject_path_abs_w[MAX_PATH];
	_wfullpath(inject_path_abs_w, inject_path_w, MAX_PATH);

	si.cb = sizeof(si);

	if (!use_shell_execute) {
		// ASCENT_EDIT_START: Carried over (always send the process ID)
		// ASCENT_EDIT: OBS hook flavour (OBS's helper takes exactly 3 args)
		hook_profile_helper_args(gc->config.profile, inject_path_abs_w,
					 hook_path_abs_w, anti_cheat,
					 gc->thread_id, gc->process_id,
					 command_line_w, 4096);

		success = !!CreateProcessW(inject_path_abs_w, command_line_w,
					   NULL, NULL, false, CREATE_NO_WINDOW,
					   NULL, NULL, &si, &pi);
		// ASCENT_EDIT_START: Option C (WS5-01) make the fallback visible
		if (!success)
			warn("CreateProcessW for inject helper failed: %lu, "
			     "falling back to ShellExecuteEx",
			     GetLastError());
		// ASCENT_EDIT_END: Option C (WS5-01)
	}

	if (success) {
		CloseHandle(pi.hThread);
		gc->injector_process = pi.hProcess;

	} else { // try shell execute
		hook_profile_helper_args(gc->config.profile, NULL,
					 hook_path_abs_w, anti_cheat,
					 gc->thread_id, gc->process_id,
					 command_line_w, 4096);
		success = create_inject_process_shell(
			gc,
			use_shell_execute ? inject_path_w : inject_path_abs_w,
			command_line_w);
		if (!success) {
			warn("Failed to create inject helper process: %lu",
			     GetLastError());
		} else {
			auto pid = ms_get_process_id(gc->process_is_64bit ?
				"inject-helper64.exe" : "inject-helper32.exe");
			gc->injector_process = pid
				? OpenProcess(SYNCHRONIZE, FALSE, pid) : 0;
				
		}
	}

	free(command_line_w);
	bfree(inject_path_w);
	bfree(hook_dll_w);
	return success;
}

extern char *get_hook_path(bool b64);
// ASCENT_EDIT_START: OBS hook flavour
extern char *get_profile_hook_path(const struct hook_profile *profile,
				   bool b64);

/* One line per injection try: which hook, whose signature, which helper. */
/* Logs this try. For the obs flavour returns false unless both files carry a
 * valid signature from OBS: that flavour only ever injects OBS's own code. */
static bool log_hook_try(struct game_capture *gc, const char *hook_path,
			 const char *inject_path)
{
	char hook_signer[128], helper_signer[128], version[32];
	bool hook_valid = false, helper_valid = false;

	hook_file_signer(hook_path, hook_signer, sizeof(hook_signer),
			 &hook_valid);
	hook_file_signer(inject_path, helper_signer, sizeof(helper_signer),
			 &helper_valid);
	hook_file_version(hook_path, version, sizeof(version));

	info("hook try: flavor=%s dll=%s version=%s signer=\"%s\" (%s) "
	     "helper=%s helper_signer=\"%s\" (%s) pid=%lu thread=%lu",
	     gc->config.profile->name, hook_path, version, hook_signer,
	     hook_valid ? "valid" : "NOT valid", inject_path, helper_signer,
	     helper_valid ? "valid" : "NOT valid", gc->process_id,
	     gc->thread_id);

	if (!is_obs_flavor(gc))
		return true;
	return hook_valid && helper_valid &&
	       strcmp(hook_signer, OBS_HOOK_SIGNER) == 0 &&
	       strcmp(helper_signer, OBS_HOOK_SIGNER) == 0;
}
// ASCENT_EDIT_END: OBS hook flavour

// ASCENT_EDIT_START: Option C (WS5-01) log TokenElevation per injection
/* Returns 1 if the process token is elevated, 0 if not, and -1 if it could
 * not be queried (for example an elevated target opened from a non-elevated
 * process). On -1, *error holds the Win32 error code. */
static int get_token_elevation(HANDLE process, DWORD *error)
{
	HANDLE token = NULL;
	TOKEN_ELEVATION elevation = {0};
	DWORD size = 0;
	int result = -1;

	*error = 0;
	if (!process) {
		*error = ERROR_INVALID_HANDLE;
		return -1;
	}
	if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
		*error = GetLastError();
		return -1;
	}
	if (GetTokenInformation(token, TokenElevation, &elevation,
				sizeof(elevation), &size)) {
		result = elevation.TokenIsElevated ? 1 : 0;
	} else {
		*error = GetLastError();
	}
	CloseHandle(token);
	return result;
}

static void log_injection_elevation(struct game_capture *gc)
{
	DWORD target_error = 0;
	DWORD self_error = 0;
	int target = get_token_elevation(gc->target_process, &target_error);
	int self = get_token_elevation(GetCurrentProcess(), &self_error);

	info("TokenElevation: target %d (error: %lu), self %d (error: %lu)",
	     target, target_error, self, self_error);
}
// ASCENT_EDIT_END: Option C (WS5-01)

static inline bool inject_hook(struct game_capture *gc)
{
	bool matching_architecture;
	bool success = false;
	char *inject_path;
	char *hook_path;

	//MessageBoxA(0, "inject_hook helper", "win-capture", 0);

	// ASCENT_EDIT_START: OBS hook flavour
	/* OBS's helper hooks through a window thread and refuses thread id 0,
	 * where ours finds the thread from the pid. In pid mode we never have
	 * a thread id, so find it here. No window yet: wait, without spending
	 * an injection try. */
	if (is_obs_flavor(gc) && use_anticheat(gc)) {
		gc->thread_id = hook_profile_main_window_thread(gc->process_id);
		if (!gc->thread_id) {
			if (!gc->logged_waiting_for_window) {
				info("obs hook: process %lu has no window yet, "
				     "waiting to inject",
				     gc->process_id);
				gc->logged_waiting_for_window = true;
			}
			return false;
		}
	}
	// ASCENT_EDIT_END: OBS hook flavour

	// ASCENT_EDIT_START: Carried over (empty)
	const int kMaxInjectionHooksRetries = 30;
	if (gc->injection_retries++ >= kMaxInjectionHooksRetries) {
		// log and notify error only once!
		if ((kMaxInjectionHooksRetries+1) == gc->injection_retries) {
			warn("to many injection hooks retrites, terminating capture");
			stop_capture_with_error(gc, "inject_helper_timeout_error");
		}
		return false;
	}
	// ASCENT_EDIT_END: Carried over (empty)

	// ASCENT_EDIT_START: Option C (WS5-01) always use the module-folder
	// helper; ShellExecuteEx is only a fallback if CreateProcessW fails.
	bool use_shell_execute = false;
	// ASCENT_EDIT: OBS hook flavour (file names from the profile)
	inject_path = obs_module_file(gc->process_is_64bit
					      ? gc->config.profile->inject_helper64
					      : gc->config.profile->inject_helper32);
	// ASCENT_EDIT_END: Option C (WS5-01)

	hook_path = get_profile_hook_path(gc->config.profile,
					  gc->process_is_64bit);

	if (!check_file_integrity(gc, inject_path, "inject helper")) {
		goto cleanup;
	}
	if (!check_file_integrity(gc, hook_path, "graphics hook")) {
		goto cleanup;
	}

#ifdef _WIN64
	matching_architecture = gc->process_is_64bit;
#else
	matching_architecture = !gc->process_is_64bit;
#endif

	// ASCENT_EDIT_START: Option C (WS5-01)
	log_injection_elevation(gc);
	// ASCENT_EDIT_END: Option C (WS5-01)

	// ASCENT_EDIT_START: OBS hook flavour
	if (!log_hook_try(gc, hook_path, inject_path)) {
		warn("not injecting: the obs-flavour hook or helper is not "
		     "validly signed by \"%s\"",
		     OBS_HOOK_SIGNER);
		bfree(inject_path);
		bfree(hook_path);
		gc->hook_gave_up = true;
		stop_capture_with_error(gc, "hook_signature_invalid");
		return false;
	}
	// ASCENT_EDIT_END: OBS hook flavour

	if (matching_architecture && !use_anticheat(gc)) {
		info("using direct hook");
		success = hook_direct(gc, hook_path);
	} else {
		// ASCENT_EDIT: Option C (WS5-01) '(elevated: %d)' -> '(shell: %d)'
		info("using helper (%s hook) (shell: %d): %s",
		     use_anticheat(gc) ? "compatibility" : "direct",
		     use_shell_execute ? 1 : 0, inject_path);
		success = create_inject_process(gc, inject_path, hook_path,
						use_shell_execute);
	}

cleanup:
	bfree(inject_path);
	bfree(hook_path);
	// ASCENT_EDIT_START: OBS hook flavour
	if (success && !gc->inject_started_ts)
		gc->inject_started_ts = GetTickCount64();
	// ASCENT_EDIT_END: OBS hook flavour
	// ASCENT_EDIT_START: Carried over (empty)
	if (!success && gc->config.mode == CAPTURE_MODE_PROCESS) {
		warn("can't create hook process, terminating capture");
		stop_capture_with_error(gc, "create_inject_helper_error");
	}
	// ASCENT_EDIT_END: Carried over (empty)
	return success;
}

static const char *blacklisted_exes[] = {
	"explorer",
	"steam",
	"battle.net",
	"galaxyclient",
	"skype",
	"uplay",
	"origin",
	"devenv",
	"taskmgr",
	"chrome",
	"discord",
	"firefox",
	"systemsettings",
	"applicationframehost",
	"cmd",
	"shellexperiencehost",
	"winstore.app",
	"searchui",
	"lockapp",
	"windowsinternal.composableshell.experiences.textinput.inputapp",
	NULL,
};

static bool is_blacklisted_exe(const char *exe)
{
	char cur_exe[MAX_PATH];

	if (!exe)
		return false;

	for (const char **vals = blacklisted_exes; *vals; vals++) {
		strcpy(cur_exe, *vals);
		strcat(cur_exe, ".exe");

		if (strcmpi(cur_exe, exe) == 0)
			return true;
	}

	return false;
}

static bool target_suspended(struct game_capture *gc)
{
	return thread_is_suspended(gc->process_id, gc->thread_id);
}

static bool init_events(struct game_capture *gc);

static bool init_hook(struct game_capture *gc)
{
	struct dstr exe = {0};
	bool blacklisted_process = false;

	if (gc->config.mode == CAPTURE_MODE_ANY) {
		if (ms_get_window_exe(&exe, gc->next_window)) {
			info("attempting to hook fullscreen process: %s",
			     exe.array);
		}
	} else if (gc->config.mode != CAPTURE_MODE_PROCESS) {
		if (ms_get_window_exe(&exe, gc->next_window)) {
			info("attempting to hook process: %s", exe.array);
		}
	} else if (gc->config.mode == CAPTURE_MODE_PROCESS) {
		if (!HasProcess(gc->process_id))
			return false;
	}

	blacklisted_process = is_blacklisted_exe(exe.array);
	if (blacklisted_process)
		info("cannot capture %s due to being blacklisted", exe.array);
	dstr_free(&exe);

	if (blacklisted_process) {
		return false;
	}
	if (target_suspended(gc)) {
		return false;
	}

	if (gc->config.mode != CAPTURE_MODE_PROCESS && false) {
		if (!open_target_process(gc)) {
			return false;
		}
	} else {
		if (!gc->target_process) {
			open_target_process(gc);
		}
	}
	// ASCENT_EDIT_START: OBS hook flavour
	/* window, fullscreen and hotkey modes move to another process without a
	 * settings change: that process gets a fresh hook attempt */
	if (gc->hook_state_pid != gc->process_id) {
		gc->hook_state_pid = gc->process_id;
		gc->hook_gave_up = false;
		gc->inject_started_ts = 0;
		gc->share_started_ts = 0; // ASCENT_EDIT: OBS hook sharing
		gc->logged_waiting_for_window = false;
	}
	if (gc->hook_gave_up) {
		return false;
	}
	// ASCENT_EDIT_END: OBS hook flavour
	if (!init_keepalive(gc)) {
		return false;
	}
	if (!init_pipe(gc)) {
		return false;
	}
	// ASCENT_EDIT_START: OBS hook sharing
	if (gc->hook_shared) {
		/* the other app injects and starts the hook; wait for it */
		uint32_t timeout = gc->config.hook_load_timeout_ms
					   ? gc->config.hook_load_timeout_ms
					   : DEFAULT_HOOK_LOAD_TIMEOUT_MS;
		HANDLE restart =
			open_event_gc(gc, gc->config.profile->event_restart);
		bool loaded = !!restart;
		close_handle(&restart);
		if (!loaded || !init_hook_info(gc)) {
			if (GetTickCount64() - gc->share_started_ts > timeout) {
				warn("hook never loaded: the other app's hook in "
				     "process %lu didn't come up in %u ms",
				     gc->process_id, timeout);
				gc->hook_gave_up = true;
				stop_capture_with_error(gc, "hook_never_loaded");
			}
			return false;
		}
	} else
	// ASCENT_EDIT_END: OBS hook sharing
	if (!attempt_existing_hook(gc)) {
		// ASCENT_EDIT_START: OBS hook flavour
		/* OBS's hook is signed by OBS, so an anti-cheat that refuses it
		 * refuses it silently: the helper exits 0 and the hook's
		 * objects never appear. Say so after a short wait instead of
		 * retrying for a minute. */
		uint32_t timeout = gc->config.hook_load_timeout_ms
					   ? gc->config.hook_load_timeout_ms
					   : DEFAULT_HOOK_LOAD_TIMEOUT_MS;
		if (is_obs_flavor(gc) && gc->inject_started_ts &&
		    GetTickCount64() - gc->inject_started_ts > timeout) {
			warn("hook never loaded after %llu ms (flavor %s, pid "
			     "%lu): the game or its anti-cheat refused it",
			     (unsigned long long)(GetTickCount64() -
						  gc->inject_started_ts),
			     gc->config.profile->name, gc->process_id);
			gc->hook_gave_up = true;
			stop_capture_with_error(gc, "hook_never_loaded");
			return false;
		}
		// ASCENT_EDIT_END: OBS hook flavour
		if (!inject_hook(gc)) {
			return false;
		}

		warn("attempt_existing_hook: failure");
		return false;
	}
	if (!init_texture_mutexes(gc)) {
		return false;
	}
	if (!init_hook_info(gc)) {
		return false;
	}
	if (!init_events(gc)) {
		return false;
	}

	if (!gc->was_ever_active) {
	  info("!!!! hook is ready !!!!");
	}
	// ASCENT_EDIT: OBS hook sharing (the other app started the hook)
	if (!gc->hook_shared)
		SetEvent(gc->hook_init);

	gc->window = gc->next_window;
	gc->next_window = NULL;
	gc->active = true;
	gc->was_ever_active = true;
	gc->retrying = 0;
	return true;
}

static void setup_window(struct game_capture *gc, HWND window)
{
	HANDLE hook_restart;
	HANDLE process;

	GetWindowThreadProcessId(window, &gc->process_id);
	if (gc->process_id) {
		process = open_process(PROCESS_QUERY_INFORMATION, false,
				       gc->process_id);
		if (process) {
			gc->is_app = is_app(process);
			if (gc->is_app) {
				gc->app_sid = get_app_sid(process);
			}
			CloseHandle(process);
		}
	}

	/* do not wait if we're re-hooking a process */
	hook_restart = open_event_gc(gc, gc->config.profile->event_restart);
	if (hook_restart) {
		gc->wait_for_target_startup = false;
		CloseHandle(hook_restart);
	}

	/* otherwise if it's an unhooked process, always wait a bit for the
	 * target process to start up before starting the hook process;
	 * sometimes they have important modules to load first or other hooks
	 * (such as steam) need a little bit of time to load.  ultimately this
	 * helps prevent crashes */
	if (gc->wait_for_target_startup) {
		gc->retry_interval =
			3.0f * hook_rate_to_float(gc->config.hook_rate);
		gc->wait_for_target_startup = false;
	} else {
		gc->next_window = window;
	}
}

static void get_fullscreen_window(struct game_capture *gc)
{
	HWND window = GetForegroundWindow();
	MONITORINFO mi = {0};
	HMONITOR monitor;
	DWORD styles;
	RECT rect;

	gc->next_window = NULL;

	if (!window) {
		return;
	}
	if (!GetWindowRect(window, &rect)) {
		return;
	}

	/* ignore regular maximized windows */
	styles = (DWORD)GetWindowLongPtr(window, GWL_STYLE);
	if ((styles & WS_MAXIMIZE) != 0 && (styles & WS_BORDER) != 0) {
		return;
	}

	monitor = MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
	if (!monitor) {
		return;
	}

	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfo(monitor, &mi)) {
		return;
	}

	if (rect.left == mi.rcMonitor.left &&
	    rect.right == mi.rcMonitor.right &&
	    rect.bottom == mi.rcMonitor.bottom &&
	    rect.top == mi.rcMonitor.top) {
		setup_window(gc, window);
	} else {
		gc->wait_for_target_startup = true;
	}
}

static void get_selected_window(struct game_capture *gc)
{
	HWND window;

	if (dstr_cmpi(&gc->class, "dwm") == 0) {
		wchar_t class_w[512];
		os_utf8_to_wcs(gc->class.array, 0, class_w, 512);
		window = FindWindowW(class_w, NULL);
	} else {
		window = ms_find_window(INCLUDE_MINIMIZED, gc->priority,
					gc->class.array, gc->title.array,
					gc->executable.array);
	}

	if (window) {
		setup_window(gc, window);
	} else {
		gc->wait_for_target_startup = true;
	}
}

static void try_hook(struct game_capture *gc)
{
	if (gc->config.mode == CAPTURE_MODE_ANY) {
		get_fullscreen_window(gc);
	} else if (gc->config.mode != CAPTURE_MODE_PROCESS) {
		get_selected_window(gc);
	}

	if (gc->config.mode == CAPTURE_MODE_PROCESS) {
		if (gc->process_id != 0) {
			if (!init_hook(gc)) {
				stop_capture(gc);
				gc->active = false;
			} else {
				gc->active = true;
			}
		} else {
			warn("game capture process is NULL");
			gc->active = false;
		}
		return;
	}

	if (gc->next_window) {
		gc->thread_id = GetWindowThreadProcessId(gc->next_window,
							 &gc->process_id);

		// Make sure we never try to hook ourselves (projector)
		if (gc->process_id == GetCurrentProcessId())
			return;

		if (!gc->thread_id && gc->process_id)
			return;
		if (!gc->process_id) {
			warn("error acquiring, failed to get window "
			     "thread/process ids: %lu",
			     GetLastError());
			gc->error_acquiring = true;
			return;
		}

		if (!init_hook(gc)) {
			stop_capture(gc);
		}
	} else {
		gc->active = false;
	}
}

static inline bool init_events(struct game_capture *gc)
{
	if (!gc->hook_restart) {
		gc->hook_restart = open_event_gc(gc, gc->config.profile->event_restart);
		if (!gc->hook_restart) {
			warn("init_events: failed to get hook_restart "
			     "event: %lu",
			     GetLastError());
			return false;
		}
	}

	if (!gc->hook_stop) {
		gc->hook_stop = open_event_gc(gc, gc->config.profile->event_stop);
		if (!gc->hook_stop) {
			warn("init_events: failed to get hook_stop event: %lu",
			     GetLastError());
			return false;
		}
	}

	if (!gc->hook_init) {
		gc->hook_init = open_event_gc(gc, gc->config.profile->event_hook_init);
		if (!gc->hook_init) {
			warn("init_events: failed to get hook_init event: %lu",
			     GetLastError());
			return false;
		}
	}

	if (!gc->hook_ready) {
		gc->hook_ready = open_event_gc(gc, gc->config.profile->event_hook_ready);
		if (!gc->hook_ready) {
			warn("init_events: failed to get hook_ready event: %lu",
			     GetLastError());
			return false;
		}
	}

	if (!gc->hook_exit) {
		gc->hook_exit = open_event_gc(gc, gc->config.profile->event_hook_exit);
		if (!gc->hook_exit) {
			warn("init_events: failed to get hook_exit event: %lu",
			     GetLastError());
			return false;
		}
	}

	return true;
}

enum capture_result { CAPTURE_FAIL, CAPTURE_RETRY, CAPTURE_SUCCESS };

static inline bool init_data_map(struct game_capture *gc, HWND window)
{
	// ASCENT_EDIT: OBS hook flavour (name from the profile)
	wchar_t name[64];
	if (!hook_profile_texture_map_name(gc->config.profile,
					   (uint64_t)(uintptr_t)window,
					   gc->global_hook_info->map_id, name,
					   _countof(name))) {
		SetLastError(ERROR_INVALID_NAME);
		return false;
	}

	debug("map id: %S", name);
	gc->hook_data_map =
		gc->is_app ? open_app_map(gc->app_sid, name)
			   : OpenFileMappingW(GC_MAPPING_FLAGS, false, name);
	// ASCENT_EDIT: OBS hook sharing (check_shared_capture watches it)
	if (gc->hook_data_map)
		wcscpy_s(gc->capture_map_name, _countof(gc->capture_map_name),
			 name);
	return !!gc->hook_data_map;
}

static inline enum capture_result init_capture_data(struct game_capture *gc)
{
	gc->cx = gc->global_hook_info->cx;
	gc->cy = gc->global_hook_info->cy;
	gc->pitch = gc->global_hook_info->pitch;

	if (gc->data) {
		UnmapViewOfFile(gc->data);
		gc->data = NULL;
	}

	CloseHandle(gc->hook_data_map);

	DWORD error = 0;

	
	if (!init_data_map(gc, (HWND)(uintptr_t)gc->global_hook_info->window)) {
		HWND retry_hwnd = (HWND)(uintptr_t)gc->window;
		error = GetLastError();

		/* if there's an error, just override.  some windows don't play
		 * nice. */
		if (retry_hwnd && init_data_map(gc, retry_hwnd)) {
			error = 0;
		}

		// ASCENT_EDIT_START: OBS hook flavour
		/* OBS's hook names the section after the swap chain's root
		 * window but reports the swap chain's own window. Upstream's
		 * plugin retries with the window it picked; in pid mode we
		 * never pick one (gc->window is NULL), so ask for the root. */
		HWND root = GetAncestor(
			(HWND)(uintptr_t)gc->global_hook_info->window, GA_ROOT);
		if (!gc->hook_data_map && is_obs_flavor(gc) && root &&
		    root != (HWND)(uintptr_t)gc->global_hook_info->window &&
		    init_data_map(gc, root)) {
			error = 0;
		}
		// ASCENT_EDIT_END: OBS hook flavour
	}

	if (!gc->hook_data_map) {
		if (error == 2) {
			return CAPTURE_RETRY;
		} else {
			warn("init_capture_data: failed to open file "
			     "mapping: %lu",
			     error);
		}
		return CAPTURE_FAIL;
	}

	gc->data = MapViewOfFile(gc->hook_data_map, FILE_MAP_ALL_ACCESS, 0, 0,
				 gc->global_hook_info->map_size);
	if (!gc->data) {
		warn("init_capture_data: failed to map data view: %lu",
		     GetLastError());
		return CAPTURE_FAIL;
	}

	return CAPTURE_SUCCESS;
}

static inline uint32_t convert_5_to_8bit(uint16_t val)
{
	return (uint32_t)((double)(val & 0x1F) * (255.0 / 31.0));
}

static inline uint32_t convert_6_to_8bit(uint16_t val)
{
	return (uint32_t)((double)(val & 0x3F) * (255.0 / 63.0));
}

static void copy_b5g6r5_tex(struct game_capture *gc, int cur_texture,
			    uint8_t *data, uint32_t pitch)
{
	uint8_t *input = gc->texture_buffers[cur_texture];
	uint32_t gc_cx = gc->cx;
	uint32_t gc_cy = gc->cy;
	uint32_t gc_pitch = gc->pitch;

	for (size_t y = 0; y < gc_cy; y++) {
		uint8_t *row = input + (gc_pitch * y);
		uint8_t *out = data + (pitch * y);

		for (size_t x = 0; x < gc_cx; x += 8) {
			__m128i pixels_blue, pixels_green, pixels_red;
			__m128i pixels_result;
			__m128i *pixels_dest;

			__m128i *pixels_src =
				(__m128i *)(row + x * sizeof(uint16_t));
			__m128i pixels = _mm_load_si128(pixels_src);

			__m128i zero = _mm_setzero_si128();
			__m128i pixels_low = _mm_unpacklo_epi16(pixels, zero);
			__m128i pixels_high = _mm_unpackhi_epi16(pixels, zero);

			__m128i blue_channel_mask = _mm_set1_epi32(0x0000001F);
			__m128i blue_offset = _mm_set1_epi32(0x00000003);
			__m128i green_channel_mask = _mm_set1_epi32(0x000007E0);
			__m128i green_offset = _mm_set1_epi32(0x00000008);
			__m128i red_channel_mask = _mm_set1_epi32(0x0000F800);
			__m128i red_offset = _mm_set1_epi32(0x00000300);

			pixels_blue =
				_mm_and_si128(pixels_low, blue_channel_mask);
			pixels_blue = _mm_slli_epi32(pixels_blue, 3);
			pixels_blue = _mm_add_epi32(pixels_blue, blue_offset);

			pixels_green =
				_mm_and_si128(pixels_low, green_channel_mask);
			pixels_green =
				_mm_add_epi32(pixels_green, green_offset);
			pixels_green = _mm_slli_epi32(pixels_green, 5);

			pixels_red =
				_mm_and_si128(pixels_low, red_channel_mask);
			pixels_red = _mm_add_epi32(pixels_red, red_offset);
			pixels_red = _mm_slli_epi32(pixels_red, 8);

			pixels_result = _mm_set1_epi32(0xFF000000);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_blue);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_green);
			pixels_result = _mm_or_si128(pixels_result, pixels_red);

			pixels_dest = (__m128i *)(out + x * sizeof(uint32_t));
			_mm_store_si128(pixels_dest, pixels_result);

			pixels_blue =
				_mm_and_si128(pixels_high, blue_channel_mask);
			pixels_blue = _mm_slli_epi32(pixels_blue, 3);
			pixels_blue = _mm_add_epi32(pixels_blue, blue_offset);

			pixels_green =
				_mm_and_si128(pixels_high, green_channel_mask);
			pixels_green =
				_mm_add_epi32(pixels_green, green_offset);
			pixels_green = _mm_slli_epi32(pixels_green, 5);

			pixels_red =
				_mm_and_si128(pixels_high, red_channel_mask);
			pixels_red = _mm_add_epi32(pixels_red, red_offset);
			pixels_red = _mm_slli_epi32(pixels_red, 8);

			pixels_result = _mm_set1_epi32(0xFF000000);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_blue);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_green);
			pixels_result = _mm_or_si128(pixels_result, pixels_red);

			pixels_dest =
				(__m128i *)(out + (x + 4) * sizeof(uint32_t));
			_mm_store_si128(pixels_dest, pixels_result);
		}
	}
}

static void copy_b5g5r5a1_tex(struct game_capture *gc, int cur_texture,
			      uint8_t *data, uint32_t pitch)
{
	uint8_t *input = gc->texture_buffers[cur_texture];
	uint32_t gc_cx = gc->cx;
	uint32_t gc_cy = gc->cy;
	uint32_t gc_pitch = gc->pitch;

	for (size_t y = 0; y < gc_cy; y++) {
		uint8_t *row = input + (gc_pitch * y);
		uint8_t *out = data + (pitch * y);

		for (size_t x = 0; x < gc_cx; x += 8) {
			__m128i pixels_blue, pixels_green, pixels_red,
				pixels_alpha;
			__m128i pixels_result;
			__m128i *pixels_dest;

			__m128i *pixels_src =
				(__m128i *)(row + x * sizeof(uint16_t));
			__m128i pixels = _mm_load_si128(pixels_src);

			__m128i zero = _mm_setzero_si128();
			__m128i pixels_low = _mm_unpacklo_epi16(pixels, zero);
			__m128i pixels_high = _mm_unpackhi_epi16(pixels, zero);

			__m128i blue_channel_mask = _mm_set1_epi32(0x0000001F);
			__m128i blue_offset = _mm_set1_epi32(0x00000003);
			__m128i green_channel_mask = _mm_set1_epi32(0x000003E0);
			__m128i green_offset = _mm_set1_epi32(0x000000C);
			__m128i red_channel_mask = _mm_set1_epi32(0x00007C00);
			__m128i red_offset = _mm_set1_epi32(0x00000180);
			__m128i alpha_channel_mask = _mm_set1_epi32(0x00008000);
			__m128i alpha_offset = _mm_set1_epi32(0x00000001);
			__m128i alpha_mask32 = _mm_set1_epi32(0xFF000000);

			pixels_blue =
				_mm_and_si128(pixels_low, blue_channel_mask);
			pixels_blue = _mm_slli_epi32(pixels_blue, 3);
			pixels_blue = _mm_add_epi32(pixels_blue, blue_offset);

			pixels_green =
				_mm_and_si128(pixels_low, green_channel_mask);
			pixels_green =
				_mm_add_epi32(pixels_green, green_offset);
			pixels_green = _mm_slli_epi32(pixels_green, 6);

			pixels_red =
				_mm_and_si128(pixels_low, red_channel_mask);
			pixels_red = _mm_add_epi32(pixels_red, red_offset);
			pixels_red = _mm_slli_epi32(pixels_red, 9);

			pixels_alpha =
				_mm_and_si128(pixels_low, alpha_channel_mask);
			pixels_alpha = _mm_srli_epi32(pixels_alpha, 15);
			pixels_alpha =
				_mm_sub_epi32(pixels_alpha, alpha_offset);
			pixels_alpha =
				_mm_andnot_si128(pixels_alpha, alpha_mask32);

			pixels_result = pixels_red;
			pixels_result =
				_mm_or_si128(pixels_result, pixels_alpha);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_blue);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_green);

			pixels_dest = (__m128i *)(out + x * sizeof(uint32_t));
			_mm_store_si128(pixels_dest, pixels_result);

			pixels_blue =
				_mm_and_si128(pixels_high, blue_channel_mask);
			pixels_blue = _mm_slli_epi32(pixels_blue, 3);
			pixels_blue = _mm_add_epi32(pixels_blue, blue_offset);

			pixels_green =
				_mm_and_si128(pixels_high, green_channel_mask);
			pixels_green =
				_mm_add_epi32(pixels_green, green_offset);
			pixels_green = _mm_slli_epi32(pixels_green, 6);

			pixels_red =
				_mm_and_si128(pixels_high, red_channel_mask);
			pixels_red = _mm_add_epi32(pixels_red, red_offset);
			pixels_red = _mm_slli_epi32(pixels_red, 9);

			pixels_alpha =
				_mm_and_si128(pixels_high, alpha_channel_mask);
			pixels_alpha = _mm_srli_epi32(pixels_alpha, 15);
			pixels_alpha =
				_mm_sub_epi32(pixels_alpha, alpha_offset);
			pixels_alpha =
				_mm_andnot_si128(pixels_alpha, alpha_mask32);

			pixels_result = pixels_red;
			pixels_result =
				_mm_or_si128(pixels_result, pixels_alpha);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_blue);
			pixels_result =
				_mm_or_si128(pixels_result, pixels_green);

			pixels_dest =
				(__m128i *)(out + (x + 4) * sizeof(uint32_t));
			_mm_store_si128(pixels_dest, pixels_result);
		}
	}
}

static inline void copy_16bit_tex(struct game_capture *gc, int cur_texture,
				  uint8_t *data, uint32_t pitch)
{
	if (gc->global_hook_info->format == DXGI_FORMAT_B5G5R5A1_UNORM) {
		copy_b5g5r5a1_tex(gc, cur_texture, data, pitch);

	} else if (gc->global_hook_info->format == DXGI_FORMAT_B5G6R5_UNORM) {
		copy_b5g6r5_tex(gc, cur_texture, data, pitch);
	}
}

static void copy_shmem_tex(struct game_capture *gc)
{
	int cur_texture;
	HANDLE mutex = NULL;
	uint32_t pitch;
	int next_texture;
	uint8_t *data;

	if (!gc->shmem_data)
		return;

	cur_texture = gc->shmem_data->last_tex;

	if (cur_texture < 0 || cur_texture > 1)
		return;

	next_texture = cur_texture == 1 ? 0 : 1;

	if (object_signalled(gc->texture_mutexes[cur_texture])) {
		mutex = gc->texture_mutexes[cur_texture];

	} else if (object_signalled(gc->texture_mutexes[next_texture])) {
		mutex = gc->texture_mutexes[next_texture];
		cur_texture = next_texture;

	} else {
		return;
	}

	if (gs_texture_map(gc->texture, &data, &pitch)) {
		if (gc->convert_16bit) {
			copy_16bit_tex(gc, cur_texture, data, pitch);

		} else if (pitch == gc->pitch) {
			memcpy(data, gc->texture_buffers[cur_texture],
			       (size_t)pitch * (size_t)gc->cy);
		} else {
			uint8_t *input = gc->texture_buffers[cur_texture];
			uint32_t best_pitch = pitch < gc->pitch ? pitch
								: gc->pitch;

			for (size_t y = 0; y < gc->cy; y++) {
				uint8_t *line_in = input + gc->pitch * y;
				uint8_t *line_out = data + pitch * y;
				memcpy(line_out, line_in, best_pitch);
			}
		}

		gs_texture_unmap(gc->texture);
		gc->shmem_frame_copied = true;
	}

	ReleaseMutex(mutex);
}

static inline bool is_16bit_format(uint32_t format)
{
	return format == DXGI_FORMAT_B5G5R5A1_UNORM ||
	       format == DXGI_FORMAT_B5G6R5_UNORM;
}

static inline bool init_shmem_capture(struct game_capture *gc)
{
	const uint32_t dxgi_format = gc->global_hook_info->format;
	const bool convert_16bit = is_16bit_format(dxgi_format);
	const enum gs_color_format format =
		convert_16bit ? GS_BGRA : convert_format(dxgi_format);

	obs_enter_graphics();
	gs_texrender_destroy(gc->extra_texrender);
	gc->extra_texrender = NULL;
	gs_texture_destroy(gc->extra_texture);
	gc->extra_texture = NULL;
	gs_texture_destroy(gc->texture);
	gc->texture = NULL;
	gs_texture_t *const texture =
		gs_texture_create(gc->cx, gc->cy, format, 1, NULL, GS_DYNAMIC);
	obs_leave_graphics();

	bool success = texture != NULL;
	if (success) {
		const bool linear_sample = format != GS_R10G10B10A2;

		gs_texrender_t *extra_texrender = NULL;
		if (!linear_sample) {
			extra_texrender =
				gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
			success = extra_texrender != NULL;
			if (!success)
				warn("init_shmem_capture: failed to create extra texrender");
		}

		if (success) {
			gc->texture_buffers[0] = (uint8_t *)gc->data +
						 gc->shmem_data->tex1_offset;
			gc->texture_buffers[1] = (uint8_t *)gc->data +
						 gc->shmem_data->tex2_offset;
			gc->convert_16bit = convert_16bit;

			gc->texture = texture;
			gc->extra_texture = NULL;
			gc->extra_texrender = extra_texrender;
			gc->linear_sample = linear_sample;
			gc->shmem_frame_copied = false;
			gc->copy_texture = copy_shmem_tex;
		} else {
			gs_texture_destroy(texture);
		}
	} else {
		warn("init_shmem_capture: failed to create texture");
	}

	return success;
}

static inline bool init_shtex_capture(struct game_capture *gc)
{
	obs_enter_graphics();
	gs_texrender_destroy(gc->extra_texrender);
	gc->extra_texrender = NULL;
	gs_texture_destroy(gc->extra_texture);
	gc->extra_texture = NULL;
	gs_texture_destroy(gc->texture);
	gc->texture = NULL;
	gs_texture_t *const texture =
		gs_texture_open_shared(gc->shtex_data->tex_handle);
	bool success = texture != NULL;
	if (success) {
		enum gs_color_format format =
			gs_texture_get_color_format(texture);
		const bool ten_bit_srgb = (format == GS_R10G10B10A2);
		enum gs_color_format linear_format =
			ten_bit_srgb ? GS_RGBA16F
				     : gs_generalize_format(format);
		const bool linear_sample = (linear_format == format);
		gs_texture_t *extra_texture = NULL;
		gs_texrender_t *extra_texrender = NULL;
		if (!linear_sample) {
			if (ten_bit_srgb) {
				extra_texrender = gs_texrender_create(
					linear_format, GS_ZS_NONE);
				success = extra_texrender != NULL;
				if (!success)
					warn("init_shtex_capture: failed to create extra texrender");
			} else {
				extra_texture = gs_texture_create(
					gs_texture_get_width(texture),
					gs_texture_get_height(texture),
					linear_format, 1, NULL, 0);
				success = extra_texture != NULL;
				if (!success)
					warn("init_shtex_capture: failed to create extra texture");
			}
		}

		if (success) {
			gc->texture = texture;
			gc->linear_sample = linear_sample;
			gc->extra_texture = extra_texture;
			gc->extra_texrender = extra_texrender;
		} else {
			gs_texture_destroy(texture);
		}
	} else {
		warn("init_shtex_capture: failed to open shared handle");
	}
	obs_leave_graphics();

	return success;
}

static bool start_capture(struct game_capture *gc)
{
	debug("Starting capture");

	/* prevent from using a DLL version that's higher than current */
	/*
	if (gc->global_hook_info->hook_ver_major > HOOK_VER_MAJOR) {
		warn("cannot initialize hook, DLL hook version is "
		     "%" PRIu32 ".%" PRIu32
		     ", current plugin hook major version is %d.%d",
		     gc->global_hook_info->hook_ver_major,
		     gc->global_hook_info->hook_ver_minor, HOOK_VER_MAJOR,
		     HOOK_VER_MINOR);
		return false;
	}*/

	// ASCENT_EDIT_START: OBS hook flavour
	/* as upstream's plugin: refuse a hook whose major version is newer
	 * than the protocol we speak */
	if (is_obs_flavor(gc) &&
	    gc->global_hook_info->hook_ver_major > OBS_HOOK_VER_MAJOR) {
		warn("cannot use OBS's hook %" PRIu32 ".%" PRIu32
		     ": newer than protocol %d.x",
		     gc->global_hook_info->hook_ver_major,
		     gc->global_hook_info->hook_ver_minor, OBS_HOOK_VER_MAJOR);
		gc->hook_gave_up = true;
		stop_capture_with_error(gc, "hook_version_unsupported");
		return false;
	}
	if (!gc->capturing)
		info("hook flavor %s: hook version %" PRIu32 ".%" PRIu32,
		     gc->config.profile->name,
		     gc->global_hook_info->hook_ver_major,
		     gc->global_hook_info->hook_ver_minor);
	// ASCENT_EDIT_END: OBS hook flavour

	if (gc->global_hook_info->type == CAPTURE_TYPE_MEMORY) {
		if (!init_shmem_capture(gc)) {
			return false;
		}

		info("!!!!!! memory capture successful !!!!!!");
	} else {
		if (!init_shtex_capture(gc)) {
			if (++gc->open_sht_error_counter > 1) {
				warn("Switching to force shmem capture");
				stop_capture(gc);
				gc->config.force_shmem = true;
				gc->force_shmem_internal = true;
				gc->retry_interval = ERROR_RETRY_INTERVAL;
			}
			return false;
		}
		gc->open_sht_error_counter = 0;
		info("shared texture capture successful");
	}
	return true;
}

static inline bool capture_valid(struct game_capture *gc)
{
	if (gc->config.mode != CAPTURE_MODE_PROCESS) {
		if (!gc->dwm_capture && !IsWindow(gc->window))
			return false;
	}

	return !object_signalled(gc->target_process);
}

static void check_foreground_window(struct game_capture *gc, float seconds)
{
	// Hides the cursor if the user isn't actively in the game
	gc->cursor_check_time += seconds;
	if (gc->cursor_check_time >= 0.1f) {
		DWORD foreground_process_id;
		GetWindowThreadProcessId(GetForegroundWindow(),
					 &foreground_process_id);
		if (gc->process_id != foreground_process_id)
			gc->cursor_hidden = true;
		else
			gc->cursor_hidden = false;
		gc->cursor_check_time = 0.0f;
	}
}

// ASCENT_EDIT_START: OBS hook sharing
static inline uint32_t hook_load_timeout(struct game_capture *gc)
{
	return gc->config.hook_load_timeout_ms ? gc->config.hook_load_timeout_ms
					       : DEFAULT_HOOK_LOAD_TIMEOUT_MS;
}

/* The other app let go of the hook (it closed, or its game capture stopped
 * or moved to another game), or never started a capture: keep the hook
 * alive ourselves and ask it to capture again. No injection: the hook is
 * already in the game. The other app, if it comes back, joins us the same
 * way we joined it. */
static void take_over_shared_hook(struct game_capture *gc, const char *why)
{
	wchar_t name[64];
	swprintf(name, 64, L"%s%lu", gc->config.profile->keepalive,
		 gc->process_id);
	if (!gc->keepalive_mutex) {
		gc->keepalive_mutex = gc->is_app
					      ? create_app_mutex(gc->app_sid, name)
					      : CreateMutexW(NULL, false, name);
		if (!gc->keepalive_mutex && gc->is_app)
			gc->keepalive_mutex = open_app_mutex(gc->app_sid, name);
	}
	gc->hook_shared = false;
	/* our options again: the other app's were for its capture */
	init_hook_info(gc);
	if (!gc->hook_restart)
		gc->hook_restart =
			open_event_gc(gc, gc->config.profile->event_restart);
	if (gc->hook_restart)
		SetEvent(gc->hook_restart);
	/* a hook whose first app died before signalling init still waits on
	 * it; once past it, the hook never waits on it again */
	if (!gc->hook_init)
		gc->hook_init =
			open_event_gc(gc, gc->config.profile->event_hook_init);
	if (gc->hook_init)
		SetEvent(gc->hook_init);
	info("hook shared: %s; keeping process %lu's hook alive and asking it "
	     "to capture again (keep-alive %s, restart %s, init %s)",
	     why, gc->process_id, gc->keepalive_mutex ? "held" : "FAILED",
	     gc->hook_restart ? "signalled" : "MISSING",
	     gc->hook_init ? "signalled" : "MISSING");
	gc->last_takeover_ts = GetTickCount64();
	gc->capture_lost_ts = 0;
}

// ASCENT_EDIT: OBS hook sharing (interval every tick: the interval moved
// ahead of the 250 ms gate, and the corrections summary)
/* Every video tick while OBS's hook is in use, owned or shared: keep the
 * hook copying at our rate. Another app (a real OBS at 30 fps) can slow it
 * at any time, and every tick it stays slow can cost us a game picture.
 * Not while paused (tabbed out): we take no pictures then.
 * Four times a second: notice when the capture we read has stopped. The hook
 * closes a capture's texture section when it stops it (another app's stop
 * event, a lost keep-alive); a new capture gets a new id, which the tick
 * opens. A section gone with no new id means nobody restarted the hook. */
static void check_shared_capture(struct game_capture *gc)
{
	if (!gc->global_hook_info)
		return;
	/* the correction: one read of shared memory, and a write only when it
	 * is slower; skipped while paused */
	uint64_t now = GetTickCount64();
	if (!hook_share_tick(&gc->last_share_check_ts, now,
			     correct_frame_interval, gc))
		return;
	log_interval_corrections(gc, false);

	if (!gc->capturing) {
		uint64_t since = gc->last_takeover_ts ? gc->last_takeover_ts
						      : gc->share_started_ts;
		if ((gc->hook_shared || gc->last_takeover_ts) && since &&
		    now - since > hook_load_timeout(gc))
			take_over_shared_hook(
				gc, gc->last_takeover_ts
					    ? "still no capture after taking over"
					    : "the other app started no capture");
		return;
	}
	/* both capture types: we hold no handle to the section, only (for
	 * shared memory) a view, which keeps the section but not its name */
	if (!gc->capture_map_name[0] ||
	    gc->global_hook_info->map_id != gc->seen_map_id) {
		gc->capture_lost_ts = 0;
		return;
	}
	HANDLE map = gc->is_app ? open_app_map(gc->app_sid,
					       gc->capture_map_name)
				: OpenFileMappingW(FILE_MAP_READ, false,
						   gc->capture_map_name);
	bool section_exists = !!map;
	close_handle(&map);
	switch (hook_share_check_lost(&gc->capture_lost_ts, section_exists,
				      gc->last_takeover_ts, now)) {
	case HOOK_SHARE_LOST_NOTED:
		info("hook %s: capture %u stopped",
		     gc->hook_shared ? "shared" : "owned", gc->seen_map_id);
		break;
	case HOOK_SHARE_TAKE_OVER:
		take_over_shared_hook(gc, "the hook stopped capturing");
		break;
	default:
		break;
	}
}
// ASCENT_EDIT_END: OBS hook sharing

static void game_capture_tick(void *data, float seconds)
{
	struct game_capture *gc = data;
	bool deactivate = os_atomic_set_bool(&gc->deactivate_hook, false) &&
			  gc->config.mode != CAPTURE_MODE_PROCESS;
	bool activate_now = os_atomic_set_bool(&gc->activate_hook_now, false) &&
			    gc->config.mode != CAPTURE_MODE_PROCESS;

	if (activate_now) {
		HWND hwnd = (HWND)(uintptr_t)os_atomic_load_long(
			&gc->hotkey_window);

		if (ms_is_uwp_window(hwnd))
			hwnd = ms_get_uwp_actual_window(hwnd);

		if (ms_get_window_exe(&gc->executable, hwnd)) {
			ms_get_window_title(&gc->title, hwnd);
			ms_get_window_class(&gc->class, hwnd);

			gc->priority = WINDOW_PRIORITY_CLASS;
			gc->retry_time = 10.0f * hook_rate_to_float(
							 gc->config.hook_rate);
			gc->activate_hook = true;
		} else {
			deactivate = false;
			activate_now = false;
		}
	} else if (deactivate) {
		gc->activate_hook = false;
	}

	if (!obs_source_showing(gc->source)) {
		if (gc->showing) {
			if (gc->active && !gc->pause) {
				info("stop capture not active: %d",
				     gc->process_id);
				stop_capture(gc);
			}
			gc->showing = false;
		} else if (gc->config.mode == CAPTURE_MODE_PROCESS &&
			   !gc->active &&
			   !gc->error_acquiring &&
			   !gc->was_ever_active){
			// ASCENT_EDIT_START: Carried over (lets try to hook even when game is not visible (for first injection))
			if (gc->retry_time > gc->retry_interval) {
				//MessageBox(0, L"try_hook", L"try_hook", 0);
				try_hook(gc); //l
				gc->retry_time = 0.0f;
			// ASCENT_EDIT_END: Carried over (lets try to hook even when game is not visible (for first injection))

			} else {
				gc->retry_time =
					hook_rate_to_float(
						gc->config.hook_rate);
			}
		} else if (gc->pause && gc->active &&
			   !capture_valid(gc)) {
			info("paused capture window no longer exists terminating capture");
			stop_capture(gc);
		}
		return;

	} else if (!gc->showing) {
		gc->retry_time =
			10.0f * hook_rate_to_float(gc->config.hook_rate);
	}

	// ASCENT_EDIT_START: Carried over (not controlled by OBS)
	//if (gc->hook_stop && object_signalled(gc->hook_stop)) {
	//	debug("hook stop signal received");
	//	stop_capture(gc);
	//}
	// ASCENT_EDIT_END: Carried over (not controlled by OBS)
	if (gc->active && deactivate) {
		info("stop capture deactivate: %d", gc->process_id);
		stop_capture(gc);
	}

	if (gc->active && !gc->hook_ready && gc->process_id) {
		gc->hook_ready = open_event_gc(gc, gc->config.profile->event_hook_ready);
	}

	if (gc->injector_process &&
	        object_signalled_with_timeout(gc->injector_process, 2000)) {
		DWORD exit_code = 0;

		GetExitCodeProcess(gc->injector_process, &exit_code);
		close_handle(&gc->injector_process);

		if (exit_code != 0) {
			warn("inject process failed: %ld", (long)exit_code);
			gc->error_acquiring = true;
			// ASCENT_EDIT_START: Carried over (empty)
			if (gc->config.mode == CAPTURE_MODE_PROCESS) {
				warn("fail to hook game, terminating capture");
				stop_capture_with_error(gc,
							"inject_helper_error");
			}
			// ASCENT_EDIT_END: Carried over (empty)

		} else if (!gc->capturing) {
			gc->retry_interval =
				ERROR_RETRY_INTERVAL *
				hook_rate_to_float(gc->config.hook_rate);
			info("stop capture !gc->capturing: %d", gc->process_id);
			stop_capture(gc);
		}
	}

	// ASCENT_EDIT_START: OBS hook sharing
	bool hook_ready;
	bool hook_retry;
	if (is_obs_flavor(gc)) {
		/* The hook's ready event resets for the first app that sees it,
		 * so with two apps on one hook only one would learn of a new
		 * capture. A real OBS waits on it, so we never do: the hook
		 * publishes each capture's id in hook_info before it signals,
		 * and a new id is a new capture. */
		uint32_t map_id = gc->active && gc->global_hook_info
					  ? gc->global_hook_info->map_id
					  : 0;
		/* The hook publishes a new capture before it has copied a
		 * frame into it. While the old texture still shows a frame,
		 * switch after a moment, not to a blank one. */
		hook_ready = hook_share_open_capture(&gc->share_switch, map_id,
						     gc->seen_map_id,
						     gc->capturing,
						     GetTickCount64());
		hook_retry = gc->active && gc->global_hook_info &&
			     gc->need_to_retry > 0;
		if (hook_ready)
			gc->seen_map_id = map_id;
	} else {
		hook_ready = gc->hook_ready && object_signalled(gc->hook_ready);
		hook_retry = gc->hook_ready && gc->need_to_retry > 0;
	}
	// ASCENT_EDIT_END: OBS hook sharing
	if (hook_ready || hook_retry) {
		debug("capture initializing!");
		// ASCENT_EDIT: OBS hook sharing (the id this capture opens)
		uint32_t opening_map_id =
			gc->global_hook_info ? gc->global_hook_info->map_id : 0;
		enum capture_result result = init_capture_data(gc);
		if (hook_ready && gc->need_to_retry == 0) {
			info("capture initializing result: %d", result);
		}
		if (result == CAPTURE_SUCCESS) {
			gc->capturing = start_capture(gc);
			// ASCENT_EDIT_START: HDR games through the hook
			if (gc->capturing) {
				obs_enter_graphics();
				hdr_probe_restart(&gc->hdr_probe);
				obs_leave_graphics();
				gc->hdr_screen_check_time = 0.f;
			}
			// ASCENT_EDIT_END: HDR games through the hook
			// ASCENT_EDIT_START: OBS hook sharing
			if (gc->capturing && is_obs_flavor(gc)) {
				gc->seen_map_id = opening_map_id;
				gc->capture_lost_ts = 0;
				if (gc->global_hook_info->type ==
				    CAPTURE_TYPE_TEXTURE) {
					/* the texture is open; holding the
					 * section would hide it going away */
					UnmapViewOfFile(gc->data);
					gc->data = NULL;
				}
				/* our handle would keep the section's name
				 * after the hook let go of it; a view of
				 * shared memory keeps the section, not its
				 * name */
				close_handle(&gc->hook_data_map);
				info("hook %s: capture %u open (%ux%u)",
				     gc->hook_shared ? "shared" : "owned",
				     opening_map_id, gc->cx, gc->cy);
			}
			// ASCENT_EDIT_END: OBS hook sharing
			if (gc->capturing) {
				obs_source_update_capture(
					gc->source, true,
					gc->global_hook_info->force_shmem ||
						gc->global_hook_info->type ==
							CAPTURE_TYPE_MEMORY,
					NULL);
				gc->need_to_retry = 0;
			} else {
				gc->need_to_retry++;
			}

		} else {
			// wait at least 5000 * 10 before failing the capture
			const int kRetryIntervalCount = 5000;
			if (hook_ready && gc->need_to_retry == 0) {
				warn("capture initializing failure");
			}
			debug("init_capture_data failed");
			if (result == CAPTURE_RETRY &&
			    (GetTickCount64() - gc->last_retry_ts) >
				    kRetryIntervalCount) {
				gc->need_to_retry++;
				gc->last_retry_ts = GetTickCount64();
				warn("init_capture_data failed %d",
				     gc->need_to_retry);
			}
		}

		const int kCaptureDataErrorRetries = 20;
		if (gc->capturing) {
			if (gc->config.mode == CAPTURE_MODE_ANY) {
				ms_get_window_exe(&gc->executable, gc->window);
				ms_get_window_title(&gc->title, gc->window);
				ms_get_window_class(&gc->class, gc->window);
			}
			signal_handler_t *sh =
				obs_source_get_signal_handler(gc->source);
			calldata_t data = {0};

			calldata_set_ptr(&data, "source", gc->source);
			calldata_set_string(&data, "title", gc->title.array);
			calldata_set_string(&data, "class", gc->class.array);
			calldata_set_string(&data, "executable",
					    gc->executable.array);

			signal_handler_signal(sh, "hooked", &data);
			calldata_free(&data);

			if (gc->audio_source) {
				reconfigure_audio_source(gc->audio_source,
							 gc->window);
			}
		}
		if ((result != CAPTURE_RETRY && !gc->capturing) ||
		    gc->need_to_retry > kCaptureDataErrorRetries) { // ASCENT_EDIT_START: Carried over ()
			gc->retry_interval =
				ERROR_RETRY_INTERVAL *
				hook_rate_to_float(gc->config.hook_rate);
			stop_capture(gc);
			if (gc->need_to_retry > kCaptureDataErrorRetries) {
				info("stop capture ERROR_RETRY_INTERVAL: %d",
					gc->process_id);
				stop_capture_with_error(gc, "capture_data_error");
			}
		}
	}

	gc->retry_time += seconds;

	if (!gc->active) {
		if (gc->config.mode == CAPTURE_MODE_PROCESS &&
		    !capture_valid(gc)) {
			info("capture window no longer exists, "
			     "terminating capture");
			stop_capture(gc);
		}

		if (!gc->error_acquiring &&
		    gc->retry_time > gc->retry_interval) {
			if (gc->config.mode == CAPTURE_MODE_ANY ||
			    gc->config.mode == CAPTURE_MODE_PROCESS ||
			    gc->activate_hook) {
				try_hook(gc);
				gc->retry_time = 0.0f;
			}
		}
	} else {
		// ASCENT_EDIT: OBS hook sharing
		if (is_obs_flavor(gc) && capture_valid(gc))
			check_shared_capture(gc);
		// ASCENT_EDIT_START: HDR games through the hook
		/* tabbed out in the middle of a look: let go of the screen */
		if (gc->pause && gc->hdr_probe.duplicator) {
			obs_enter_graphics();
			hdr_probe_restart(&gc->hdr_probe);
			obs_leave_graphics();
		}
		// ASCENT_EDIT_END: HDR games through the hook
		if (!capture_valid(gc)) {
			info("capture window no longer exists, "
			     "terminating capture");
			stop_capture(gc);
		} else if (!gc->pause) {
			if (gc->copy_texture) {
				obs_enter_graphics();
				gc->copy_texture(gc);
				obs_leave_graphics();
			}

			// ASCENT_EDIT_START: HDR games through the hook
			if (gc->capturing && gc->global_hook_info) {
				obs_enter_graphics();
				hdr_tick(gc, seconds);
				obs_leave_graphics();
			}
			// ASCENT_EDIT_END: HDR games through the hook

			if (gc->config.cursor) {
				DPI_AWARENESS_CONTEXT previous = NULL;
				if (gc->get_window_dpi_awareness_context !=
				    NULL) {
					const DPI_AWARENESS_CONTEXT context =
						gc->get_window_dpi_awareness_context(
							gc->window);
					previous =
						gc->set_thread_dpi_awareness_context(
							context);
				}

				check_foreground_window(gc, seconds);
				obs_enter_graphics();
				cursor_capture(&gc->cursor_data);
				obs_leave_graphics();

				if (previous) {
					gc->set_thread_dpi_awareness_context(
						previous);
				}
			}

			gc->fps_reset_time += seconds;
			if (gc->fps_reset_time >= gc->retry_interval) {
				reset_frame_interval(gc);
				gc->fps_reset_time = 0.0f;
			}
		}
	}

	if (!gc->showing)
		gc->showing = true;
}

static inline void game_capture_render_cursor(struct game_capture *gc)
{
	POINT p = {0};
	HWND window;

	if (!gc->global_hook_info->cx || !gc->global_hook_info->cy)
		return;

	window = !!gc->global_hook_info->window
			 ? (HWND)(uintptr_t)gc->global_hook_info->window
			 : gc->window;

	DPI_AWARENESS_CONTEXT previous = NULL;
	if (gc->get_window_dpi_awareness_context != NULL) {
		const DPI_AWARENESS_CONTEXT context =
			gc->get_window_dpi_awareness_context(gc->window);
		previous = gc->set_thread_dpi_awareness_context(context);
	}

	ClientToScreen(window, &p);

	if (previous)
		gc->set_thread_dpi_awareness_context(previous);

	cursor_draw(&gc->cursor_data, -p.x, -p.y, gc->global_hook_info->cx,
		    gc->global_hook_info->cy);
}

static void game_capture_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);

	struct game_capture *gc = data;
	if (!gc->texture || !gc->active)
		return;

	const bool allow_transparency = gc->config.allow_transparency;
	gs_effect_t *const effect = obs_get_base_effect(
		allow_transparency ? OBS_EFFECT_DEFAULT : OBS_EFFECT_OPAQUE);

	gs_texture_t *texture = gc->texture;
	// ASCENT_EDIT: HDR games through the hook
	const bool into_sdr =
		hdr_into_sdr(gc, gs_texture_get_color_format(texture));
	enum gs_color_space source_space = GS_CS_SRGB;
	bool is_10a2_compressed = false;
	if (gs_texture_get_color_format(texture) == GS_R10G10B10A2) {
		is_10a2_compressed = true;
		source_space = gc->is_10a2_2100pq ? GS_CS_709_EXTENDED
						  : GS_CS_SRGB_16F;
	} else if (gs_texture_get_color_format(texture) == GS_RGBA16F) {
		source_space = GS_CS_709_SCRGB;
	}

	bool linear_sample = gc->linear_sample;
	const enum gs_color_space current_space = gs_get_color_space();
	const bool texcoords_centered =
		obs_source_get_texcoords_centered(gc->source);
	if (!linear_sample && !texcoords_centered) {
		if (gs_texture_get_color_format(texture) == GS_R10G10B10A2) {
			gs_texrender_t *const texrender = gc->extra_texrender;
			gs_texrender_reset(texrender);
			const uint32_t cx = gs_texture_get_width(texture);
			const uint32_t cy = gs_texture_get_height(texture);
			if (gs_texrender_begin(texrender, cx, cy)) {
				gs_effect_t *const default_effect =
					obs_get_base_effect(OBS_EFFECT_DEFAULT);
				gs_enable_blending(false);
				gs_ortho(0.0f, (float)cx, 0.0f, (float)cy,
					 -100.0f, 100.0f);
				gs_eparam_t *const image =
					gs_effect_get_param_by_name(
						default_effect, "image");
				gs_effect_set_texture(image, texture);

				const char *tech_name = "DrawSrgbDecompress";
				if (gc->is_10a2_2100pq) {
					tech_name = "DrawPQ";

					const float multiplier =
						10000.f /
						obs_get_video_sdr_white_level();
					gs_effect_set_float(
						gs_effect_get_param_by_name(
							default_effect,
							"multiplier"),
						multiplier);
				}

				while (gs_effect_loop(default_effect,
						      tech_name)) {
					gs_draw_sprite(texture, 0, 0, 0);
				}
				gs_enable_blending(true);

				gs_texrender_end(texrender);

				texture = gs_texrender_get_texture(texrender);
			}

			is_10a2_compressed = false;
		} else {
			gs_texture_t *const extra_texture = gc->extra_texture;
			if (extra_texture) {
				gs_copy_texture(extra_texture, texture);
				texture = extra_texture;
			} else {
				gs_texrender_t *const texrender =
					gc->extra_texrender;
				gs_texrender_reset(texrender);
				const uint32_t cx =
					gs_texture_get_width(texture);
				const uint32_t cy =
					gs_texture_get_height(texture);
				if (gs_texrender_begin(texrender, cx, cy)) {
					gs_effect_t *const default_effect =
						obs_get_base_effect(
							OBS_EFFECT_DEFAULT);
					const bool previous =
						gs_framebuffer_srgb_enabled();
					gs_enable_framebuffer_srgb(false);
					gs_enable_blending(false);
					gs_ortho(0.0f, (float)cx, 0.0f,
						 (float)cy, -100.0f, 100.0f);
					gs_eparam_t *const image =
						gs_effect_get_param_by_name(
							default_effect,
							"image");
					gs_effect_set_texture(image, texture);
					while (gs_effect_loop(default_effect,
							      "Draw")) {
						gs_draw_sprite(texture, 0, 0,
							       0);
					}
					gs_enable_blending(true);
					gs_enable_framebuffer_srgb(previous);

					gs_texrender_end(texrender);

					texture = gs_texrender_get_texture(
						texrender);
				}
			}
		}

		linear_sample = true;
	}

	gs_eparam_t *const image = gs_effect_get_param_by_name(effect, "image");
	const uint32_t flip = gc->global_hook_info->flip ? GS_FLIP_V : 0;

	const char *tech_name = "Draw";
	float multiplier = 1.f;
	switch (source_space) {
	case GS_CS_SRGB:
		switch (current_space) {
		case GS_CS_SRGB:
			if (allow_transparency && !linear_sample)
				tech_name = "DrawSrgbDecompress";
			break;
		case GS_CS_SRGB_16F:
		case GS_CS_709_EXTENDED:
			if (!linear_sample)
				tech_name = "DrawSrgbDecompress";
			break;
		case GS_CS_709_SCRGB:
			if (linear_sample)
				tech_name = "DrawMultiply";
			else
				tech_name = "DrawSrgbDecompressMultiply";
			multiplier = obs_get_video_sdr_white_level() / 80.f;
		}
		break;
	case GS_CS_SRGB_16F:
		linear_sample = true;
		switch (current_space) {
		case GS_CS_SRGB:
		case GS_CS_SRGB_16F:
		case GS_CS_709_EXTENDED:
			tech_name = is_10a2_compressed ? "DrawSrgbDecompress"
						       : "Draw";
			break;
		case GS_CS_709_SCRGB:
			tech_name = is_10a2_compressed
					    ? "DrawSrgbDecompressMultiply"
					    : "DrawMultiply";
			multiplier = obs_get_video_sdr_white_level() / 80.f;
		}
		break;
	case GS_CS_709_EXTENDED:
		linear_sample = true;
		if (is_10a2_compressed) {
			switch (current_space) {
			case GS_CS_SRGB:
			case GS_CS_SRGB_16F:
				tech_name = "DrawTonemapPQ";
				multiplier = 10000.f /
					     obs_get_video_sdr_white_level();
				break;
			case GS_CS_709_EXTENDED:
				tech_name = "DrawPQ";
				multiplier = 10000.f /
					     obs_get_video_sdr_white_level();
				break;
			case GS_CS_709_SCRGB:
				tech_name = "DrawPQ";
				multiplier = 10000.f / 80.f;
			}
		} else {
			switch (current_space) {
			case GS_CS_SRGB:
			case GS_CS_SRGB_16F:
				tech_name = "DrawTonemap";
				break;
			case GS_CS_709_SCRGB:
				tech_name = "DrawMultiply";
				multiplier =
					obs_get_video_sdr_white_level() / 80.f;
			}
		}
		break;
	case GS_CS_709_SCRGB:
		linear_sample = true;
		switch (current_space) {
		case GS_CS_SRGB:
		case GS_CS_SRGB_16F:
			tech_name = "DrawMultiplyTonemap";
			multiplier = 80.f / obs_get_video_sdr_white_level();
			break;
		case GS_CS_709_EXTENDED:
			tech_name = "DrawMultiply";
			multiplier = 80.f / obs_get_video_sdr_white_level();
		}
	}

	// ASCENT_EDIT_START: HDR games through the hook
	if (into_sdr) {
		const bool to_scrgb = current_space == GS_CS_709_SCRGB;
		const float video_white = obs_get_video_sdr_white_level();
		linear_sample = true;
		tech_name = is_10a2_compressed ? "DrawPQ" : "DrawMultiply";
		if (source_space == GS_CS_709_EXTENDED && !is_10a2_compressed)
			/* the pass above took PQ to linear, 1.0 being the
			 * video's white */
			multiplier = video_white / gc->hdr_screen_white *
				     (to_scrgb ? video_white / 80.f : 1.f);
		else
			multiplier = hdr_sdr_multiplier(
				is_10a2_compressed, gc->hdr_screen_white,
				to_scrgb, video_white);
	}
	// ASCENT_EDIT_END: HDR games through the hook

	while (gs_effect_loop(effect, tech_name)) {
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(allow_transparency || linear_sample);
		gs_blend_state_push();
		gs_enable_blending(allow_transparency);
		gs_blend_function_separate(gc->config.premultiplied_alpha
						   ? GS_BLEND_ONE
						   : GS_BLEND_SRCALPHA,
					   GS_BLEND_INVSRCALPHA, GS_BLEND_ONE,
					   GS_BLEND_INVSRCALPHA);
		if (linear_sample)
			gs_effect_set_texture_srgb(image, texture);
		else
			gs_effect_set_texture(image, texture);
		gs_effect_set_float(gs_effect_get_param_by_name(effect,
								"multiplier"),
				    multiplier);
		gs_draw_sprite(texture, flip, 0, 0);
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(previous);
	}

	/* A shared memory surface exists before the hook writes frame one. */
	if (!gc->copy_texture || gc->shmem_frame_copied)
		obs_capture_frame_drawn();

	if (gc->config.cursor && !gc->cursor_hidden) {
		gs_effect_t *const default_effect =
			obs_get_base_effect(OBS_EFFECT_DEFAULT);

		const char *cursor_tech_name = "Draw";
		float cursor_multiplier = 1.f;
		if (current_space == GS_CS_709_SCRGB) {
			cursor_tech_name = "DrawMultiply";
			cursor_multiplier =
				obs_get_video_sdr_white_level() / 80.f;
		}

		const bool previous = gs_set_linear_srgb(true);

		while (gs_effect_loop(default_effect, cursor_tech_name)) {
			gs_effect_set_float(gs_effect_get_param_by_name(
						    effect, "multiplier"),
					    cursor_multiplier);
			game_capture_render_cursor(gc);
		}

		gs_set_linear_srgb(previous);
	}
}

static uint32_t game_capture_width(void *data)
{
	struct game_capture *gc = data;
	return (gc->active && gc->capturing && gc->global_hook_info) ? gc->global_hook_info->cx : 0;
}

static uint32_t game_capture_height(void *data)
{
	struct game_capture *gc = data;
	return (gc->active && gc->capturing && gc->global_hook_info) ? gc->global_hook_info->cy : 0;
}

static const char *game_capture_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return TEXT_GAME_CAPTURE;
}

static void game_capture_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, SETTING_MODE, SETTING_MODE_ANY);
	obs_data_set_default_int(settings, SETTING_WINDOW_PRIORITY,
				 (int)WINDOW_PRIORITY_EXE);
	obs_data_set_default_bool(settings, SETTING_COMPATIBILITY, false);
	obs_data_set_default_bool(settings, SETTING_CURSOR, true);
	obs_data_set_default_bool(settings, SETTING_TRANSPARENCY, false);
	obs_data_set_default_bool(settings, SETTING_PREMULTIPLIED_ALPHA, false);
	obs_data_set_default_bool(settings, SETTING_LIMIT_FRAMERATE, false);
	obs_data_set_default_bool(settings, SETTING_CAPTURE_OVERLAYS, false);
	obs_data_set_default_bool(settings, SETTING_ANTI_CHEAT_HOOK, true);
	// ASCENT_EDIT_START: OBS hook flavour
	obs_data_set_default_string(settings, SETTING_HOOK_FLAVOR,
				    HOOK_FLAVOR_ASCENT_NAME);
	obs_data_set_default_int(settings, SETTING_HOOK_LOAD_TIMEOUT_MS,
				 DEFAULT_HOOK_LOAD_TIMEOUT_MS);
	// ASCENT_EDIT_END: OBS hook flavour
	obs_data_set_default_int(settings, SETTING_HOOK_RATE,
				 (int)HOOK_RATE_NORMAL);
	obs_data_set_default_string(settings, SETTING_RGBA10A2_SPACE,
				    RGBA10A2_SPACE_SRGB);
}

static bool mode_callback(obs_properties_t *ppts, obs_property_t *p,
			  obs_data_t *settings)
{
	bool capture_window;

	if (using_older_non_mode_format(settings)) {
		capture_window =
			!obs_data_get_bool(settings, SETTING_ANY_FULLSCREEN);
	} else {
		const char *mode = obs_data_get_string(settings, SETTING_MODE);
		capture_window = strcmp(mode, SETTING_MODE_WINDOW) == 0;
	}

	p = obs_properties_get(ppts, SETTING_CAPTURE_WINDOW);
	obs_property_set_visible(p, capture_window);

	p = obs_properties_get(ppts, SETTING_WINDOW_PRIORITY);
	obs_property_set_visible(p, capture_window);

	return true;
}

static bool window_changed_callback(obs_properties_t *ppts, obs_property_t *p,
				    obs_data_t *settings)
{
	bool modified = ms_check_window_property_setting(
		ppts, p, settings, SETTING_CAPTURE_WINDOW, 1);

	bool capture_any;
	if (using_older_non_mode_format(settings)) {
		capture_any =
			obs_data_get_bool(settings, SETTING_ANY_FULLSCREEN);
	} else {
		const char *mode = obs_data_get_string(settings, SETTING_MODE);
		capture_any = strcmp(mode, SETTING_MODE_ANY) == 0 ||
			      strcmp(mode, SETTING_MODE_HOTKEY) == 0;
	}

	if (capture_any)
		return modified;

	const char *window =
		obs_data_get_string(settings, SETTING_CAPTURE_WINDOW);

	char *class;
	char *exe;
	char *title;
	ms_build_window_strings(window, &class, &title, &exe);
	struct compat_result *compat =
		check_compatibility(title, class, exe, GAME_CAPTURE);
	bfree(title);
	bfree(exe);
	bfree(class);

	obs_property_t *p_warn = obs_properties_get(ppts, SETTINGS_COMPAT_INFO);

	if (!compat) {
		modified = obs_property_visible(p_warn) || modified;
		obs_property_set_visible(p_warn, false);
		return modified;
	}

	obs_property_set_long_description(p_warn, compat->message);
	obs_property_text_set_info_type(p_warn, compat->severity);
	obs_property_set_visible(p_warn, true);

	compat_result_free(compat);

	return true;
}

static BOOL CALLBACK EnumFirstMonitor(HMONITOR monitor, HDC hdc, LPRECT rc,
				      LPARAM data)
{
	*(HMONITOR *)data = monitor;

	UNUSED_PARAMETER(hdc);
	UNUSED_PARAMETER(rc);
	return false;
}

static bool window_not_blacklisted(const char *title, const char *class,
				   const char *exe)
{
	UNUSED_PARAMETER(title);
	UNUSED_PARAMETER(class);

	return !is_blacklisted_exe(exe);
}

static obs_properties_t *game_capture_properties(void *data)
{
	HMONITOR monitor;
	uint32_t cx = 1920;
	uint32_t cy = 1080;

	/* scaling is free form, this is mostly just to provide some common
	 * values */
	bool success = !!EnumDisplayMonitors(NULL, NULL, EnumFirstMonitor,
					     (LPARAM)&monitor);
	if (success) {
		MONITORINFO mi = {0};
		mi.cbSize = sizeof(mi);

		if (!!GetMonitorInfo(monitor, &mi)) {
			cx = (uint32_t)(mi.rcMonitor.right - mi.rcMonitor.left);
			cy = (uint32_t)(mi.rcMonitor.bottom - mi.rcMonitor.top);
		}
	}

	/* update from deprecated settings */
	if (data) {
		struct game_capture *gc = data;
		obs_data_t *settings = obs_source_get_settings(gc->source);
		if (using_older_non_mode_format(settings)) {
			bool any = obs_data_get_bool(settings,
						     SETTING_ANY_FULLSCREEN);
			const char *mode = any ? SETTING_MODE_ANY
					       : SETTING_MODE_WINDOW;

			obs_data_set_string(settings, SETTING_MODE, mode);
		}
		obs_data_release(settings);
	}

	obs_properties_t *ppts = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(ppts, SETTING_MODE, TEXT_MODE,
				    OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);

	obs_property_list_add_string(p, TEXT_MODE_ANY, SETTING_MODE_ANY);
	obs_property_list_add_string(p, TEXT_MODE_WINDOW, SETTING_MODE_WINDOW);
	obs_property_list_add_string(p, TEXT_MODE_HOTKEY, SETTING_MODE_HOTKEY);

	obs_property_set_modified_callback(p, mode_callback);

	p = obs_properties_add_list(ppts, SETTING_CAPTURE_WINDOW, TEXT_WINDOW,
				    OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, "", "");
	ms_fill_window_list(p, INCLUDE_MINIMIZED, window_not_blacklisted);

	obs_property_set_modified_callback(p, window_changed_callback);

	p = obs_properties_add_list(ppts, SETTING_WINDOW_PRIORITY,
				    TEXT_MATCH_PRIORITY, OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, TEXT_MATCH_TITLE, WINDOW_PRIORITY_TITLE);
	obs_property_list_add_int(p, TEXT_MATCH_CLASS, WINDOW_PRIORITY_CLASS);
	obs_property_list_add_int(p, TEXT_MATCH_EXE, WINDOW_PRIORITY_EXE);

	p = obs_properties_add_text(ppts, SETTINGS_COMPAT_INFO, NULL,
				    OBS_TEXT_INFO);
	obs_property_set_enabled(p, false);

	if (audio_capture_available()) {
		p = obs_properties_add_bool(ppts, SETTING_CAPTURE_AUDIO,
					    TEXT_CAPTURE_AUDIO);
		obs_property_set_long_description(p, TEXT_CAPTURE_AUDIO_TT);
	}

	obs_properties_add_bool(ppts, SETTING_COMPATIBILITY,
				TEXT_SLI_COMPATIBILITY);

	obs_properties_add_bool(ppts, SETTING_TRANSPARENCY,
				TEXT_ALLOW_TRANSPARENCY);

	obs_properties_add_bool(ppts, SETTING_PREMULTIPLIED_ALPHA,
				TEXT_PREMULTIPLIED_ALPHA);

	obs_properties_add_bool(ppts, SETTING_LIMIT_FRAMERATE,
				TEXT_LIMIT_FRAMERATE);

	obs_properties_add_bool(ppts, SETTING_CURSOR, TEXT_CAPTURE_CURSOR);

	obs_properties_add_bool(ppts, SETTING_ANTI_CHEAT_HOOK,
				TEXT_ANTI_CHEAT_HOOK);

	obs_properties_add_bool(ppts, SETTING_CAPTURE_OVERLAYS,
				TEXT_CAPTURE_OVERLAYS);

	p = obs_properties_add_list(ppts, SETTING_HOOK_RATE, TEXT_HOOK_RATE,
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, TEXT_HOOK_RATE_SLOW, HOOK_RATE_SLOW);
	obs_property_list_add_int(p, TEXT_HOOK_RATE_NORMAL, HOOK_RATE_NORMAL);
	obs_property_list_add_int(p, TEXT_HOOK_RATE_FAST, HOOK_RATE_FAST);
	obs_property_list_add_int(p, TEXT_HOOK_RATE_FASTEST, HOOK_RATE_FASTEST);

	p = obs_properties_add_list(ppts, SETTING_RGBA10A2_SPACE,
				    TEXT_RGBA10A2_SPACE, OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, TEXT_RGBA10A2_SPACE_SRGB,
				     RGBA10A2_SPACE_SRGB);
	obs_property_list_add_string(p, TEXT_RGBA10A2_SPACE_2100PQ,
				     RGBA10A2_SPACE_2100PQ);

	return ppts;
}

enum gs_color_space
game_capture_get_color_space(void *data, size_t count,
			     const enum gs_color_space *preferred_spaces)
{
	enum gs_color_space capture_space = GS_CS_SRGB;

	struct game_capture *const gc = data;
	if (gc->texture) {
		const enum gs_color_format format =
			gs_texture_get_color_format(gc->texture);
		// ASCENT_EDIT: HDR games through the hook
		if (hdr_into_sdr(gc, format)) {
			capture_space = GS_CS_SRGB_16F;
		} else if (((format == GS_R10G10B10A2) && gc->is_10a2_2100pq) ||
		    (format == GS_RGBA16F)) {
			for (size_t i = 0; i < count; ++i) {
				if (preferred_spaces[i] == GS_CS_709_SCRGB)
					return GS_CS_709_SCRGB;
			}

			capture_space = GS_CS_709_EXTENDED;
		} else if (format == GS_R10G10B10A2) {
			for (size_t i = 0; i < count; ++i) {
				if (preferred_spaces[i] == GS_CS_SRGB_16F)
					return GS_CS_SRGB_16F;
			}

			capture_space = GS_CS_709_EXTENDED;
		}
	}

	enum gs_color_space space = capture_space;
	for (size_t i = 0; i < count; ++i) {
		const enum gs_color_space preferred_space = preferred_spaces[i];
		space = preferred_space;
		if (preferred_space == capture_space)
			break;
	}

	return space;
}

static void game_capture_enum(void *data, obs_source_enum_proc_t cb,
			      void *param)
{
	struct game_capture *gc = data;
	if (gc->audio_source)
		cb(gc->source, gc->audio_source, param);
}

struct obs_source_info game_capture_info = {
	.id = "game_capture",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO |
			OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE |
			OBS_SOURCE_SRGB,
	.get_name = game_capture_name,
	.create = game_capture_create,
	.destroy = game_capture_destroy,
	.get_width = game_capture_width,
	.get_height = game_capture_height,
	.get_defaults = game_capture_defaults,
	.get_properties = game_capture_properties,
	.enum_active_sources = game_capture_enum,
	.update = game_capture_update,
	.video_tick = game_capture_tick,
	.video_render = game_capture_render,
	.icon_type = OBS_ICON_TYPE_GAME_CAPTURE,
	.video_get_color_space = game_capture_get_color_space,
};

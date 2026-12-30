#include <windows.h>

#include <obs-module.h>
#include <util/dstr.h>
#include <util/threading.h>

#include "cursor-capture.h"
// ASCENT_EDIT_START: frame provenance for follow-window capture
#include <util/util_uint64.h>
// ASCENT_EDIT_END: frame provenance for follow-window capture
// ASCENT_EDIT_START: SDR output of an HDR (scRGB) desktop capture
#include <graphics/scrgb-draw.h>
// ASCENT_EDIT_END: SDR output of an HDR (scRGB) desktop capture
#ifdef OBS_LEGACY
#include "../../libobs/util/platform.h"
#include "../../libobs-winrt/winrt-capture.h"
#else
#include <util/platform.h>
#include <winrt-capture.h>
#endif

#define do_log(level, format, ...)                                \
	blog(level, "[duplicator-monitor-capture: '%s'] " format, \
	     obs_source_get_name(capture->source), ##__VA_ARGS__)

#define warn(format, ...) do_log(LOG_WARNING, format, ##__VA_ARGS__)
#define info(format, ...) do_log(LOG_INFO, format, ##__VA_ARGS__)
#define debug(format, ...) do_log(LOG_DEBUG, format, ##__VA_ARGS__)

/* clang-format off */

#define TEXT_MONITOR_CAPTURE obs_module_text("MonitorCapture")
#define TEXT_CAPTURE_CURSOR  obs_module_text("CaptureCursor")
#define TEXT_COMPATIBILITY   obs_module_text("Compatibility")
#define TEXT_MONITOR         obs_module_text("Monitor")
#define TEXT_PRIMARY_MONITOR obs_module_text("PrimaryMonitor")
#define TEXT_METHOD          obs_module_text("Method")
#define TEXT_METHOD_AUTO     obs_module_text("WindowCapture.Method.Auto")
#define TEXT_METHOD_DXGI     obs_module_text("Method.DXGI")
#define TEXT_METHOD_WGC      obs_module_text("Method.WindowsGraphicsCapture")
#define TEXT_FORCE_SDR       obs_module_text("ForceSdr")

/* clang-format on */

#define RESET_INTERVAL_SEC 3.0f

typedef BOOL (*PFN_winrt_capture_supported)();
typedef BOOL (*PFN_winrt_capture_cursor_toggle_supported)();
typedef struct winrt_capture *(*PFN_winrt_capture_init_monitor)(
	BOOL cursor, HMONITOR monitor, BOOL force_sdr);
typedef void (*PFN_winrt_capture_free)(struct winrt_capture *capture);

typedef BOOL (*PFN_winrt_capture_active)(const struct winrt_capture *capture);
typedef enum gs_color_space (*PFN_winrt_capture_get_color_space)(
	const struct winrt_capture *capture);
typedef void (*PFN_winrt_capture_render)(struct winrt_capture *capture);
typedef uint32_t (*PFN_winrt_capture_width)(const struct winrt_capture *capture);
typedef uint32_t (*PFN_winrt_capture_height)(
	const struct winrt_capture *capture);
// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
typedef BOOL (*PFN_winrt_capture_get_frame_info)(
	const struct winrt_capture *capture, uint64_t *generation,
	int64_t *last_frame_qpc);
// ASCENT_EDIT_END: WGC when DXGI refuses the monitor

struct winrt_exports {
	PFN_winrt_capture_supported winrt_capture_supported;
	PFN_winrt_capture_cursor_toggle_supported
		winrt_capture_cursor_toggle_supported;
	PFN_winrt_capture_init_monitor winrt_capture_init_monitor;
	PFN_winrt_capture_free winrt_capture_free;
	PFN_winrt_capture_active winrt_capture_active;
	PFN_winrt_capture_get_color_space winrt_capture_get_color_space;
	PFN_winrt_capture_render winrt_capture_render;
	PFN_winrt_capture_width winrt_capture_width;
	PFN_winrt_capture_height winrt_capture_height;
	// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
	PFN_winrt_capture_get_frame_info winrt_capture_get_frame_info;
	// ASCENT_EDIT_END: WGC when DXGI refuses the monitor
};

enum display_capture_method {
	METHOD_AUTO,
	METHOD_DXGI,
	METHOD_WGC,
};

struct duplicator_capture {
	obs_source_t *source;
	pthread_mutex_t update_mutex;
	char monitor_id[128];
	char id[128];
	char alt_id[128];
	char monitor_name[64];
	enum display_capture_method method;
	bool reset_wgc;
	HMONITOR handle;
	bool capture_cursor;
	bool force_sdr;
	bool showing;
	LONG logged_width;
	LONG logged_height;

	long x;
	long y;
	int rot;
	uint32_t width;
	uint32_t height;
	gs_duplicator_t *duplicator;
	float reset_timeout;
	struct cursor_data cursor_data;

	uint64_t desktop_stamp;
	uint64_t last_generation;
	POINT last_cursor_pos;
	HCURSOR last_cursor;

	void *winrt_module;
	struct winrt_exports exports;
	struct winrt_capture *capture_winrt;
};

struct duplicator_monitor_info {
	char device_id[128];
	char id[128];
	char alt_id[128];
	char name[128];
	RECT rect;
	HMONITOR handle;
	int index;
	bool valid;
};

/* ------------------------------------------------------------------------- */

static const char *get_method_name(int method)
{
	const char *method_name = "";
	switch (method) {
	case METHOD_DXGI:
		method_name = "DXGI";
		break;
	case METHOD_WGC:
		method_name = "WGC";
		break;
	}

	return method_name;
}

static bool GetMonitorTarget(LPCWSTR device,
			     DISPLAYCONFIG_TARGET_DEVICE_NAME *target)
{
	bool found = false;

	UINT32 numPath, numMode;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPath,
					&numMode) == ERROR_SUCCESS) {
		DISPLAYCONFIG_PATH_INFO *paths =
			bmalloc(numPath * sizeof(DISPLAYCONFIG_PATH_INFO));
		DISPLAYCONFIG_MODE_INFO *modes =
			bmalloc(numMode * sizeof(DISPLAYCONFIG_MODE_INFO));
		if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPath, paths,
				       &numMode, modes,
				       NULL) == ERROR_SUCCESS) {
			for (size_t i = 0; i < numPath; ++i) {
				const DISPLAYCONFIG_PATH_INFO *const path =
					&paths[i];

				DISPLAYCONFIG_SOURCE_DEVICE_NAME
				source;
				source.header.type =
					DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				source.header.size = sizeof(source);
				source.header.adapterId =
					path->sourceInfo.adapterId;
				source.header.id = path->sourceInfo.id;
				if (DisplayConfigGetDeviceInfo(
					    &source.header) == ERROR_SUCCESS &&
				    wcscmp(device, source.viewGdiDeviceName) ==
					    0) {
					target->header.type =
						DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
					target->header.size = sizeof(*target);
					target->header.adapterId =
						path->sourceInfo.adapterId;
					target->header.id = path->targetInfo.id;
					found = DisplayConfigGetDeviceInfo(
							&target->header) ==
						ERROR_SUCCESS;
					break;
				}
			}
		}

		bfree(modes);
		bfree(paths);
	}

	return found;
}

static void GetMonitorName(HMONITOR handle, char *name, size_t count)
{
	MONITORINFOEXW mi;
	DISPLAYCONFIG_TARGET_DEVICE_NAME target;

	mi.cbSize = sizeof(mi);
	if (GetMonitorInfoW(handle, (LPMONITORINFO)&mi) &&
	    GetMonitorTarget(mi.szDevice, &target)) {
		char *friendly_name;
		/* Virtual displays can provide a valid but empty friendly name. */
		const wchar_t *label = target.monitorFriendlyDeviceName[0]
					       ? target.monitorFriendlyDeviceName
					       : mi.szDevice;
		os_wcs_to_utf8_ptr(label, 0, &friendly_name);

		strcpy_s(name, count, friendly_name);
		bfree(friendly_name);
	} else {
		strcpy_s(name, count, "[OBS: Unknown]");
	}
}

static BOOL CALLBACK enum_monitor(HMONITOR handle, HDC hdc, LPRECT rect,
				  LPARAM param)
{
	UNUSED_PARAMETER(hdc);

	struct duplicator_monitor_info *monitor =
		(struct duplicator_monitor_info *)param;

	bool match = false;

	MONITORINFOEXA mi;
	mi.cbSize = sizeof(mi);
	if (GetMonitorInfoA(handle, (LPMONITORINFO)&mi)) {
		DISPLAY_DEVICEA device;
		device.cb = sizeof(device);
		if (EnumDisplayDevicesA(mi.szDevice, 0, &device,
					EDD_GET_DEVICE_INTERFACE_NAME)) {
			match = strcmp(monitor->device_id, device.DeviceID) ==
				0;
			if (match) {
				strcpy_s(monitor->id, _countof(monitor->id),
					 device.DeviceID);
				strcpy_s(monitor->alt_id,
					 _countof(monitor->alt_id),
					 mi.szDevice);
				GetMonitorName(handle, monitor->name,
					       _countof(monitor->name));
				monitor->rect = *rect;
				monitor->handle = handle;
			}
		}
	}

	return !match;
}

static BOOL CALLBACK enum_monitor_fallback(HMONITOR handle, HDC hdc,
					   LPRECT rect, LPARAM param)
{
	UNUSED_PARAMETER(hdc);

	struct duplicator_monitor_info *monitor =
		(struct duplicator_monitor_info *)param;

	bool match = false;

	MONITORINFOEXA mi;
	mi.cbSize = sizeof(mi);
	if (GetMonitorInfoA(handle, (LPMONITORINFO)&mi)) {
		match = strcmp(monitor->device_id, mi.szDevice) == 0;
		if (match) {
			strcpy_s(monitor->alt_id, _countof(monitor->alt_id),
				 mi.szDevice);
			GetMonitorName(handle, monitor->name,
				       _countof(monitor->name));
			monitor->rect = *rect;
			monitor->handle = handle;
		}
	}

	return !match;
}

static BOOL CALLBACK enum_monitor_by_handle(HMONITOR handle, HDC hdc,
					    LPRECT rect, LPARAM param)
{
	UNUSED_PARAMETER(hdc);

	struct duplicator_monitor_info *monitor =
		(struct duplicator_monitor_info *)param;

	bool match = false;
	monitor->index++;
	MONITORINFOEXA mi;
	mi.cbSize = sizeof(mi);
	if (GetMonitorInfoA(handle, (LPMONITORINFO)&mi)) {
		// ASCENT_EDIT_START: compare the 32 bits a handle has
		// (a zero-extended copy is the same monitor)
		match = monitor->handle &&
			(uint32_t)(uintptr_t)monitor->handle ==
				(uint32_t)(uintptr_t)handle;
		// ASCENT_EDIT_END: compare the 32 bits a handle has
		if (match) {
			// ASCENT_EDIT_START: a handle match needs no monitor
			// device; some displays have none (ticket 1281)
			DISPLAY_DEVICEA device;
			device.cb = sizeof(device);
			if (!EnumDisplayDevicesA(mi.szDevice, 0, &device,
						 EDD_GET_DEVICE_INTERFACE_NAME)) {
				const DWORD err = GetLastError();
				blog(LOG_WARNING,
				     "[duplicator-monitor-capture] EnumDisplayDevices failed for %s (err %lu); matching by handle",
				     mi.szDevice, err);
			}
			// ASCENT_EDIT_END: a handle match needs no monitor device
			monitor->valid = true;
			monitor->rect = *rect;
			monitor->handle = handle;
			strcpy_s(monitor->device_id,
				 _countof(monitor->device_id), mi.szDevice);
			GetMonitorName(handle, monitor->name,
				       _countof(monitor->name));
		}
	}

	return !match;
}

static void log_settings(struct duplicator_capture *capture,
			 const char *monitor, LONG width, LONG height)
{
	info("update settings:\n"
	     "\tdisplay: %s (%ldx%ld)\n"
	     "\tcursor: %s\n"
	     "\tmethod: %s\n"
	     "\tid: %s\n"
	     "\talt_id: %s\n"
	     "\tsetting_id: %s\n"
	     "\tforce SDR: %s",
	     monitor, width, height, capture->capture_cursor ? "true" : "false",
	     get_method_name(capture->method), capture->id, capture->alt_id,
	     capture->monitor_id, capture->force_sdr ? "true" : "false");
}

static enum display_capture_method
choose_method(enum display_capture_method method, bool wgc_supported,
	      HMONITOR monitor)
{
	if (!wgc_supported)
		method = METHOD_DXGI;

	if (method == METHOD_AUTO) {
		method = METHOD_DXGI;

		obs_enter_graphics();
		const int dxgi_index = gs_duplicator_get_monitor_index(monitor);
		obs_leave_graphics();

		if (dxgi_index == -1) {
			method = METHOD_WGC;
		} else {
			SYSTEM_POWER_STATUS status;
			if (GetSystemPowerStatus(&status) &&
			    status.BatteryFlag < 128) {
				obs_enter_graphics();
				const uint32_t count = gs_get_adapter_count();
				obs_leave_graphics();
				if (count >= 2)
					method = METHOD_WGC;
			}
		}
	}

	return method;
}

/* ------------------------------------------------------------------------- */
static bool get_monitor_props_by_handle(int monitor_idx, HMONITOR* out_monitor_handle) {

  struct gs_monitor_info info;

  if (out_monitor_handle == NULL)
    return false;

  if (!gs_get_duplicator_monitor_info(monitor_idx, &info))
    return false;

  (*out_monitor_handle) = (HMONITOR)(uintptr_t)info.handle;

  return true;
}

/* ------------------------------------------------------------------------- */

extern bool wgc_supported;

// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
/* Monitors whose desktop duplication Windows refused with
 * DXGI_ERROR_UNSUPPORTED (ticket 1284: a Windows 10 PC with the Intel iGPU
 * enabled next to an RTX, where Windows treats the PC as hybrid and refuses
 * duplication from the RTX device every time; Microsoft KB 3019314). It
 * doesn't go away by retrying, so for the rest of the process those monitors
 * are captured with WGC, which works across GPUs. */
#define MAX_DXGI_REFUSED 16
static SRWLOCK dxgi_refused_lock = SRWLOCK_INIT;
static HMONITOR dxgi_refused_monitors[MAX_DXGI_REFUSED];
static size_t dxgi_refused_count;

static bool dxgi_refused(HMONITOR monitor)
{
	bool found = false;
	AcquireSRWLockShared(&dxgi_refused_lock);
	for (size_t i = 0; i < dxgi_refused_count && !found; i++)
		found = dxgi_refused_monitors[i] == monitor;
	ReleaseSRWLockShared(&dxgi_refused_lock);
	return monitor && found;
}

/* true when it wasn't on the list yet */
static bool add_dxgi_refused(HMONITOR monitor)
{
	bool added = false;
	AcquireSRWLockExclusive(&dxgi_refused_lock);
	bool found = false;
	for (size_t i = 0; i < dxgi_refused_count && !found; i++)
		found = dxgi_refused_monitors[i] == monitor;
	if (!found && dxgi_refused_count < MAX_DXGI_REFUSED) {
		dxgi_refused_monitors[dxgi_refused_count++] = monitor;
		added = true;
	}
	ReleaseSRWLockExclusive(&dxgi_refused_lock);
	return added;
}

static bool wgc_usable(const struct duplicator_capture *capture)
{
	return wgc_supported && capture->exports.winrt_capture_init_monitor &&
	       capture->exports.winrt_capture_get_frame_info;
}

#ifndef DXGI_ERROR_UNSUPPORTED
#define DXGI_ERROR_UNSUPPORTED ((long)0x887A0004L)
#endif

/* after gs_duplicator_create returned NULL: on DXGI_ERROR_UNSUPPORTED switch
 * this monitor to WGC (graphics thread) */
static void check_dxgi_refused(struct duplicator_capture *capture)
{
	const long hr = gs_duplicator_get_create_error();
	if (hr != DXGI_ERROR_UNSUPPORTED || !capture->handle ||
	    !wgc_usable(capture))
		return;

	if (add_dxgi_refused(capture->handle))
		info("DXGI duplication refused for %s (%08lX), the desktop "
		     "isn't on this GPU as Windows sees it: using WGC for "
		     "this monitor",
		     capture->monitor_id, (unsigned long)hr);
	capture->method = METHOD_WGC;
}
// ASCENT_EDIT_END: WGC when DXGI refuses the monitor

static struct duplicator_monitor_info find_monitor(const char *monitor_id)
{
	struct duplicator_monitor_info monitor = {0};
        monitor.index = -1;
	strcpy_s(monitor.device_id, _countof(monitor.device_id), monitor_id);
	EnumDisplayMonitors(NULL, NULL, &enum_monitor, (LPARAM)&monitor);
	if (monitor.handle == NULL) {
                monitor.index = 0;
		EnumDisplayMonitors(NULL, NULL, &enum_monitor_fallback,
				    (LPARAM)&monitor);
	}

	return monitor;
}


static struct duplicator_monitor_info find_monitor_by_handle(HMONITOR monitor_handle)
{
	struct duplicator_monitor_info monitor = {0};
	monitor.index = -1;
	monitor.handle = monitor_handle;
	EnumDisplayMonitors(NULL, NULL, &enum_monitor_by_handle, (LPARAM)&monitor);
	if (!monitor.valid) {
		monitor.index = -1;
		EnumDisplayMonitors(NULL, NULL, &enum_monitor_fallback,
				    (LPARAM)&monitor);
	}

	return monitor;
}

static inline void update_settings(struct duplicator_capture *capture,
				   obs_data_t *settings)
{
	pthread_mutex_lock(&capture->update_mutex);

	// ASCENT_EDIT_START: a handle has 32 bits; 64-bit code sees it
	// sign-extended, whichever way the integer was sent
	HMONITOR monitor_handle = (HMONITOR)(intptr_t)(int32_t)obs_data_get_int(
		settings, "monitor_handle");
	// ASCENT_EDIT_END: a handle has 32 bits

	struct duplicator_monitor_info monitor =
		find_monitor(obs_data_get_string(settings, "monitor_id"));

	if (monitor.handle == NULL && monitor_handle != NULL) {
		struct duplicator_monitor_info monitor1 =
			find_monitor_by_handle(monitor_handle);
		if (monitor1.valid) {
			monitor = monitor1;
			capture->handle = monitor_handle;
			info("found monitor id [%d] by handle [%p] (id: %s)",
			     monitor.index, monitor_handle, monitor.device_id);
		}           
	}

	capture->method =
		choose_method((int)obs_data_get_int(settings, "method"),
			      wgc_supported, monitor.handle);
	// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
	if (capture->method == METHOD_DXGI && wgc_usable(capture) &&
	    dxgi_refused(monitor.handle))
		capture->method = METHOD_WGC;
	// ASCENT_EDIT_END: WGC when DXGI refuses the monitor

	strcpy_s(capture->monitor_id, _countof(capture->monitor_id),
		 monitor.device_id);
	strcpy_s(capture->id, _countof(capture->id), monitor.id);
	strcpy_s(capture->alt_id, _countof(capture->alt_id), monitor.alt_id);
	strcpy_s(capture->monitor_name, _countof(capture->monitor_name),
		 monitor.name);
	capture->handle = monitor.handle;
   
	capture->capture_cursor = obs_data_get_bool(settings, "capture_cursor");
	capture->force_sdr = obs_data_get_bool(settings, "force_sdr");

	capture->desktop_stamp = 0;
	capture->logged_width = monitor.rect.right - monitor.rect.left;
	capture->logged_height = monitor.rect.bottom - monitor.rect.top;

	if (capture->duplicator) {
		obs_enter_graphics();

		gs_duplicator_destroy(capture->duplicator);
		capture->duplicator = NULL;

		obs_leave_graphics();
	}

	capture->width = 0;
	capture->height = 0;
	capture->x = 0;
	capture->y = 0;
	capture->rot = 0;
	capture->reset_timeout = RESET_INTERVAL_SEC;

	pthread_mutex_unlock(&capture->update_mutex);
}

/* ------------------------------------------------------------------------- */

static const char *duplicator_capture_getname(void *unused)
{
	UNUSED_PARAMETER(unused);
	return TEXT_MONITOR_CAPTURE;
}

static void duplicator_actual_destroy(void *data)
{
	struct duplicator_capture *capture = data;

	if (capture->capture_winrt) {
		capture->exports.winrt_capture_free(capture->capture_winrt);
		capture->capture_winrt = NULL;
	}

	obs_enter_graphics();

	if (capture->duplicator) {
		gs_duplicator_destroy(capture->duplicator);
		capture->duplicator = NULL;
	}

	cursor_data_free(&capture->cursor_data);

	obs_leave_graphics();

	if (capture->winrt_module) {
		os_dlclose(capture->winrt_module);
		capture->winrt_module = NULL;
	}

	pthread_mutex_destroy(&capture->update_mutex);

	bfree(capture);
}

static void duplicator_capture_destroy(void *data)
{
	obs_queue_task(OBS_TASK_GRAPHICS, duplicator_actual_destroy, data,
		       false);
}

static void duplicator_capture_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "method", METHOD_AUTO);
	obs_data_set_default_string(settings, "monitor_id", "DUMMY");
	obs_data_set_default_int(settings, "monitor_wgc", 0);
	obs_data_set_default_bool(settings, "capture_cursor", true);
	obs_data_set_default_bool(settings, "force_sdr", false);
}

/* The graphics thread calls this after tick and before drawing. Only a
 * valid, unchanged SDR monitor with the same cursor can reuse pixels.
 * WGC needs its render callback to handle capture loss. */
static void desktop_stamp(void *data, calldata_t *cd)
{
	struct duplicator_capture *capture = data;
	uint64_t generation = 0;
	int64_t qpc = 0;
	HCURSOR cursor = NULL;
	POINT pos = {0};
	bool valid = false;

	if (capture->method != METHOD_WGC && capture->duplicator &&
	    capture->width && capture->height &&
	    gs_duplicator_get_color_space(capture->duplicator) == GS_CS_SRGB) {
		valid = gs_duplicator_get_frame_info(capture->duplicator,
						    &generation, &qpc);
		if (capture->capture_cursor && capture->cursor_data.visible) {
			cursor = capture->cursor_data.current_cursor;
			pos = capture->cursor_data.cursor_pos;
		}
	}

	if (!valid || !generation || !qpc) {
		capture->desktop_stamp = 0;
		return;
	}

	if (!capture->desktop_stamp || capture->last_generation != generation ||
	    capture->last_cursor != cursor || capture->last_cursor_pos.x != pos.x ||
	    capture->last_cursor_pos.y != pos.y) {
		capture->desktop_stamp = os_gettime_ns();
		capture->last_generation = generation;
		capture->last_cursor = cursor;
		capture->last_cursor_pos = pos;
	}
	calldata_set_int(cd, "stamp", (long long)capture->desktop_stamp);
}

// ASCENT_EDIT_START: frame provenance for follow-window capture
/* "ascent_frame_info": what image the source holds, for the recorder's
 * follow-window guard. present_ns is the os_gettime_ns time of the last new
 * desktop image (pointer-only updates don't count), 0 when none; the area is
 * the image in screen px (rotation applied). Called on the graphics thread. */
static uint32_t duplicator_capture_width(void *data);
static uint32_t duplicator_capture_height(void *data);

static void duplicator_frame_info(void *data, calldata_t *cd)
{
	struct duplicator_capture *capture = data;
	bool valid = false;
	uint64_t generation = 0;
	int64_t present_qpc = 0;

	if (capture->method != METHOD_WGC && capture->duplicator &&
	    capture->width != 0 && capture->height != 0) {
		valid = gs_duplicator_get_frame_info(
			capture->duplicator, &generation, &present_qpc);
	}
	// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
	/* a WGC frame is a whole new composition of the monitor, so each one
	 * counts; x/y are the monitor's origin, set when the capture started */
	if (capture->method == METHOD_WGC && capture->capture_winrt &&
	    capture->exports.winrt_capture_get_frame_info &&
	    duplicator_capture_width(capture) != 0 &&
	    duplicator_capture_height(capture) != 0) {
		valid = capture->exports.winrt_capture_get_frame_info(
			capture->capture_winrt, &generation, &present_qpc);
	}
	// ASCENT_EDIT_END: WGC when DXGI refuses the monitor

	uint64_t present_ns = 0;
	if (valid && present_qpc > 0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		/* the same conversion as os_gettime_ns */
		present_ns = util_mul_div64((uint64_t)present_qpc, 1000000000ULL,
					    (uint64_t)freq.QuadPart);
	}

	calldata_set_bool(cd, "valid", valid);
	calldata_set_int(cd, "present_ns", (long long)present_ns);
	calldata_set_int(cd, "generation", (long long)generation);
	calldata_set_int(cd, "x", capture->x);
	calldata_set_int(cd, "y", capture->y);
	calldata_set_int(cd, "width", valid ? duplicator_capture_width(capture)
					    : 0);
	calldata_set_int(cd, "height",
			 valid ? duplicator_capture_height(capture) : 0);
}
// ASCENT_EDIT_END: frame provenance for follow-window capture

static void duplicator_capture_update(void *data, obs_data_t *settings)
{
	struct duplicator_capture *mc = data;
	update_settings(mc, settings);
	log_settings(mc, mc->monitor_name, mc->logged_width, mc->logged_height);

	mc->reset_wgc = true;
}

#define WINRT_IMPORT(func)                                           \
	do {                                                         \
		exports->func = (PFN_##func)os_dlsym(module, #func); \
		if (!exports->func) {                                \
			success = false;                             \
			blog(LOG_ERROR,                              \
			     "Could not load function '%s' from "    \
			     "module '%s'",                          \
			     #func, module_name);                    \
		}                                                    \
	} while (false)

static bool load_winrt_imports(struct winrt_exports *exports, void *module,
			       const char *module_name)
{
	bool success = true;

	WINRT_IMPORT(winrt_capture_supported);
	WINRT_IMPORT(winrt_capture_cursor_toggle_supported);
	WINRT_IMPORT(winrt_capture_init_monitor);
	WINRT_IMPORT(winrt_capture_free);
	WINRT_IMPORT(winrt_capture_active);
	WINRT_IMPORT(winrt_capture_get_color_space);
	WINRT_IMPORT(winrt_capture_render);
	WINRT_IMPORT(winrt_capture_width);
	WINRT_IMPORT(winrt_capture_height);
	// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
	/* optional: without it the WGC fallback stays off */
	exports->winrt_capture_get_frame_info =
		(PFN_winrt_capture_get_frame_info)os_dlsym(
			module, "winrt_capture_get_frame_info");
	// ASCENT_EDIT_END: WGC when DXGI refuses the monitor

	return success;
}

extern bool graphics_uses_d3d11;

static void *duplicator_capture_create(obs_data_t *settings,
				       obs_source_t *source)
{
	struct duplicator_capture *capture;

	capture = bzalloc(sizeof(struct duplicator_capture));
	capture->source = source;

	pthread_mutex_init(&capture->update_mutex, NULL);

	if (graphics_uses_d3d11) {
		static const char *const module = "libobs-winrt";
		capture->winrt_module = os_dlopen(module);
		if (capture->winrt_module) {
			load_winrt_imports(&capture->exports,
					   capture->winrt_module, module);
		}
	}

	update_settings(capture, settings);
	log_settings(capture, capture->monitor_name, capture->logged_width,
		     capture->logged_height);

	// ASCENT_EDIT_START: frame provenance for follow-window capture
	proc_handler_add(obs_source_get_proc_handler(source),
			 "void ascent_frame_info(out bool valid, out int present_ns, "
			 "out int generation, out int x, out int y, out int width, "
			 "out int height)",
			 duplicator_frame_info, capture);
	proc_handler_add(obs_source_get_proc_handler(source),
			 "void desktop_stamp(out int stamp)", desktop_stamp, capture);
	// ASCENT_EDIT_END: frame provenance for follow-window capture

	return capture;
}

static void reset_capture_data(struct duplicator_capture *capture)
{
	struct gs_monitor_info monitor_info = {0};
	gs_texture_t *texture = gs_duplicator_get_texture(capture->duplicator);

	const int dxgi_index = gs_duplicator_get_monitor_index(capture->handle);
	gs_get_duplicator_monitor_info(dxgi_index, &monitor_info);
	if (texture) {
		capture->width = gs_texture_get_width(texture);
		capture->height = gs_texture_get_height(texture);
	} else {
		capture->width = 0;
		capture->height = 0;
	}
	capture->x = monitor_info.x;
	capture->y = monitor_info.y;
	capture->rot = monitor_info.rotation_degrees;
}

static void free_capture_data(struct duplicator_capture *capture)
{
	capture->desktop_stamp = 0;
	if (capture->capture_winrt) {
		capture->exports.winrt_capture_free(capture->capture_winrt);
		capture->capture_winrt = NULL;
	}

	if (capture->duplicator) {
		gs_duplicator_destroy(capture->duplicator);
		capture->duplicator = NULL;
	}

	cursor_data_free(&capture->cursor_data);

	capture->width = 0;
	capture->height = 0;
	capture->x = 0;
	capture->y = 0;
	capture->rot = 0;
	capture->reset_timeout = 0.0f;
}

static void update_monitor_handle(struct duplicator_capture *capture)
{
	capture->handle = find_monitor(capture->monitor_id).handle;
}

static void duplicator_capture_tick(void *data, float seconds)
{
	struct duplicator_capture *capture = data;

	/* completely shut down monitor capture if not in use, otherwise it can
	 * sometimes generate system lag when a game is in fullscreen mode */
	if (!obs_source_showing(capture->source)) {
		if (capture->showing) {
			obs_enter_graphics();
			free_capture_data(capture);
			obs_leave_graphics();

			capture->showing = false;
		}
		return;
	}

	/* always try to load the capture immediately when the source is first
	 * shown */
	if (!capture->showing) {
		capture->reset_timeout = RESET_INTERVAL_SEC;
	}

	obs_enter_graphics();

	if (capture->method == METHOD_WGC) {
		// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
		/* a session that stopped (closed, a format change) restarts here:
		 * the follow-window guard shows BRB without rendering the source,
		 * so the render's own cleanup may never run */
		if (capture->capture_winrt &&
		    !capture->exports.winrt_capture_active(
			    capture->capture_winrt)) {
			capture->exports.winrt_capture_free(
				capture->capture_winrt);
			capture->capture_winrt = NULL;
		}
		/* the image's origin on the desktop, for the frame info (the DXGI
		 * path gets it from the output, which restarts on layout changes;
		 * a WGC session doesn't) */
		if (capture->capture_winrt) {
			MONITORINFO mi = {sizeof(mi)};
			if (GetMonitorInfo(capture->handle, &mi)) {
				capture->x = mi.rcMonitor.left;
				capture->y = mi.rcMonitor.top;
			}
		}
		// ASCENT_EDIT_END: WGC when DXGI refuses the monitor
		if (capture->reset_wgc && capture->capture_winrt) {
			capture->exports.winrt_capture_free(
				capture->capture_winrt);
			capture->capture_winrt = NULL;
			capture->reset_wgc = false;
			capture->reset_timeout = RESET_INTERVAL_SEC;
		}

		if (!capture->capture_winrt) {
			capture->reset_timeout += seconds;

			if (capture->reset_timeout >= RESET_INTERVAL_SEC) {
				if (!capture->handle)
					update_monitor_handle(capture);

				if (capture->handle) {
					capture->capture_winrt =
						capture->exports.winrt_capture_init_monitor(
							capture->capture_cursor,
							capture->handle,
							capture->force_sdr);
					if (!capture->capture_winrt) {
						update_monitor_handle(capture);

						if (capture->handle) {
							capture->capture_winrt =
								capture->exports.winrt_capture_init_monitor(
									capture->capture_cursor,
									capture->handle,
									capture->force_sdr);
						}
					}
				}

				capture->reset_timeout = 0.0f;
			}
		}
	} else {
		if (capture->capture_winrt) {
			capture->exports.winrt_capture_free(
				capture->capture_winrt);
			capture->capture_winrt = NULL;
		}

		if (!capture->duplicator) {
			capture->reset_timeout += seconds;

			if (capture->reset_timeout >= RESET_INTERVAL_SEC) {
				if (!capture->handle)
					update_monitor_handle(capture);

				if (capture->handle) {
					int dxgi_index =
						gs_duplicator_get_monitor_index(
							capture->handle);

					if (dxgi_index == -1) {
						update_monitor_handle(capture);

						if (capture->handle) {
							dxgi_index = gs_duplicator_get_monitor_index(
								capture->handle);
						}
					}

					if (dxgi_index != -1) {
						capture->duplicator =
							gs_duplicator_create(
								dxgi_index);
						// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
						if (!capture->duplicator)
							check_dxgi_refused(
								capture);
						// ASCENT_EDIT_END: WGC when DXGI refuses the monitor
					}
				}

				capture->reset_timeout = 0.0f;
				// ASCENT_EDIT_START: WGC when DXGI refuses the monitor
				/* switched to WGC: start it on the next tick */
				if (capture->method == METHOD_WGC)
					capture->reset_timeout =
						RESET_INTERVAL_SEC;
				// ASCENT_EDIT_END: WGC when DXGI refuses the monitor
			}
		}

		if (capture->duplicator) {
			if (capture->capture_cursor)
				cursor_capture(&capture->cursor_data);

			if (!gs_duplicator_update_frame(capture->duplicator)) {
				free_capture_data(capture);

			} else if (capture->width == 0) {
				reset_capture_data(capture);
			}
		}
	}

	obs_leave_graphics();

	if (!capture->showing)
		capture->showing = true;
}

static uint32_t duplicator_capture_width(void *data)
{
	struct duplicator_capture *capture = data;
	return (capture->method == METHOD_WGC)
		       ? capture->exports.winrt_capture_width(
				 capture->capture_winrt)
		       : (capture->rot % 180 == 0 ? capture->width
						  : capture->height);
}

static uint32_t duplicator_capture_height(void *data)
{
	struct duplicator_capture *capture = data;
	return (capture->method == METHOD_WGC)
		       ? capture->exports.winrt_capture_height(
				 capture->capture_winrt)
		       : (capture->rot % 180 == 0 ? capture->height
						  : capture->width);
}

static void draw_cursor(struct duplicator_capture *capture)
{
	cursor_draw(&capture->cursor_data, -capture->x, -capture->y,
		    capture->rot % 180 == 0 ? capture->width : capture->height,
		    capture->rot % 180 == 0 ? capture->height : capture->width);
}

static void duplicator_capture_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);

	struct duplicator_capture *capture = data;

	if (capture->method == METHOD_WGC) {
		if (capture->capture_winrt) {
			if (capture->exports.winrt_capture_active(
				    capture->capture_winrt)) {
				capture->exports.winrt_capture_render(
					capture->capture_winrt);
			} else {
				capture->exports.winrt_capture_free(
					capture->capture_winrt);
				capture->capture_winrt = NULL;
			}
		}
	} else {
		if (!capture->duplicator)
			return;

		gs_texture_t *const texture =
			gs_duplicator_get_texture(capture->duplicator);
		if (!texture)
			return;

		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_enable_blending(false);

		const int rot = capture->rot;
		if (rot != 0) {
			float x = 0.0f;
			float y = 0.0f;

			switch (rot) {
			case 90:
				x = (float)capture->height;
				break;
			case 180:
				x = (float)capture->width;
				y = (float)capture->height;
				break;
			case 270:
				y = (float)capture->width;
				break;
			}

			gs_matrix_push();
			gs_matrix_translate3f(x, y, 0.0f);
			gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, RAD((float)rot));
		}

		const char *tech_name = "Draw";
		float multiplier = 1.f;
		const enum gs_color_space current_space = gs_get_color_space();
		if (gs_duplicator_get_color_space(capture->duplicator) ==
		    GS_CS_709_SCRGB) {
			if (capture->force_sdr) {
				tech_name = "DrawMultiply";
				const float target_nits =
					(current_space == GS_CS_709_SCRGB)
						? obs_get_video_sdr_white_level()
						: 80.f;
				multiplier = target_nits /
					     gs_duplicator_get_sdr_white_level(
						     capture->duplicator);
			} else {
				// ASCENT_EDIT_START: SDR output of an HDR (scRGB) desktop capture
				const struct gs_scrgb_draw draw =
					gs_scrgb_capture_draw(
						current_space,
						gs_get_monitor_sdr_white_level(
							capture->handle),
						obs_get_video_sdr_white_level());
				tech_name = draw.tech;
				multiplier = draw.multiplier;
				// ASCENT_EDIT_END: SDR output of an HDR (scRGB) desktop capture
			}
		} else if (current_space == GS_CS_709_SCRGB) {
			tech_name = "DrawMultiply";
			multiplier = obs_get_video_sdr_white_level() / 80.f;
		}

		gs_effect_t *const opaque_effect =
			obs_get_base_effect(OBS_EFFECT_OPAQUE);
		gs_eparam_t *multiplier_param = gs_effect_get_param_by_name(
			opaque_effect, "multiplier");
		gs_effect_set_float(multiplier_param, multiplier);
		gs_eparam_t *image_param =
			gs_effect_get_param_by_name(opaque_effect, "image");
		gs_effect_set_texture_srgb(image_param, texture);

		while (gs_effect_loop(opaque_effect, tech_name)) {
			gs_draw_sprite(texture, 0, 0, 0);
			obs_capture_frame_drawn();
		}

		if (rot != 0)
			gs_matrix_pop();

		gs_enable_blending(true);
		gs_enable_framebuffer_srgb(previous);

		if (capture->capture_cursor) {
			gs_effect_t *const default_effect =
				obs_get_base_effect(OBS_EFFECT_DEFAULT);

			while (gs_effect_loop(default_effect, "Draw")) {
				draw_cursor(capture);
			}
		}
	}
}

static BOOL CALLBACK enum_monitor_props(HMONITOR handle, HDC hdc, LPRECT rect,
					LPARAM param)
{
	UNUSED_PARAMETER(hdc);
	UNUSED_PARAMETER(rect);

	char monitor_name[64];
	GetMonitorName(handle, monitor_name, sizeof(monitor_name));

	MONITORINFOEXA mi;
	mi.cbSize = sizeof(mi);
	if (GetMonitorInfoA(handle, (LPMONITORINFO)&mi)) {
		obs_property_t *monitor_list = (obs_property_t *)param;
		struct dstr monitor_desc = {0};
		dstr_printf(&monitor_desc, "%s: %dx%d @ %d,%d", monitor_name,
			    mi.rcMonitor.right - mi.rcMonitor.left,
			    mi.rcMonitor.bottom - mi.rcMonitor.top,
			    mi.rcMonitor.left, mi.rcMonitor.top);
		if (mi.dwFlags == MONITORINFOF_PRIMARY)
			dstr_catf(&monitor_desc, " (%s)", TEXT_PRIMARY_MONITOR);

		DISPLAY_DEVICEA device;
		device.cb = sizeof(device);
		if (EnumDisplayDevicesA(mi.szDevice, 0, &device,
					EDD_GET_DEVICE_INTERFACE_NAME)) {
			obs_property_list_add_string(monitor_list,
						     monitor_desc.array,
						     device.DeviceID);
		} else {
			blog(LOG_WARNING,
			     "[duplicator-monitor-capture] EnumDisplayDevices failed for monitor (%s), falling back to szDevice",
			     monitor_name);
			obs_property_list_add_string(
				monitor_list, monitor_desc.array, mi.szDevice);
		}

		dstr_free(&monitor_desc);
	} else {
		blog(LOG_WARNING,
		     "[duplicator-monitor-capture] GetMonitorInfo failed for monitor: %s",
		     monitor_name);
	}

	return TRUE;
}

static void update_settings_visibility(obs_properties_t *props,
				       struct duplicator_capture *capture)
{
	pthread_mutex_lock(&capture->update_mutex);

	const enum display_capture_method method = capture->method;
	const bool dxgi_options = method == METHOD_DXGI;
	const bool wgc_options = method == METHOD_WGC;

	const bool wgc_cursor_toggle =
		wgc_options &&
		capture->exports.winrt_capture_cursor_toggle_supported();

	obs_property_t *p = obs_properties_get(props, "cursor");
	obs_property_set_visible(p, dxgi_options || wgc_cursor_toggle);

	pthread_mutex_unlock(&capture->update_mutex);
}

static bool display_capture_method_changed(obs_properties_t *props,
					   obs_property_t *p,
					   obs_data_t *settings)
{
	UNUSED_PARAMETER(p);

	struct duplicator_capture *capture = obs_properties_get_param(props);
	if (!capture)
		return false;

	update_settings(capture, settings);

	update_settings_visibility(props, capture);

	return true;
}

static obs_properties_t *duplicator_capture_properties(void *data)
{
	struct duplicator_capture *capture = data;

	obs_properties_t *props = obs_properties_create();
	obs_properties_set_param(props, capture, NULL);

	obs_property_t *p = obs_properties_add_list(props, "method",
						    TEXT_METHOD,
						    OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, TEXT_METHOD_AUTO, METHOD_AUTO);
	obs_property_list_add_int(p, TEXT_METHOD_DXGI, METHOD_DXGI);
	obs_property_list_add_int(p, TEXT_METHOD_WGC, METHOD_WGC);
	obs_property_list_item_disable(p, 2, !wgc_supported);
	obs_property_set_modified_callback(p, display_capture_method_changed);

	obs_property_t *monitors = obs_properties_add_list(
		props, "monitor_id", TEXT_MONITOR, OBS_COMBO_TYPE_LIST,
		OBS_COMBO_FORMAT_STRING);

	obs_properties_add_bool(props, "capture_cursor", TEXT_CAPTURE_CURSOR);
	obs_properties_add_bool(props, "force_sdr", TEXT_FORCE_SDR);

	EnumDisplayMonitors(NULL, NULL, enum_monitor_props, (LPARAM)monitors);

	return props;
}

enum gs_color_space
duplicator_capture_get_color_space(void *data, size_t count,
				   const enum gs_color_space *preferred_spaces)
{
	enum gs_color_space capture_space = GS_CS_SRGB;

	struct duplicator_capture *capture = data;
	if (capture->method == METHOD_WGC) {
		if (capture->capture_winrt) {
			capture_space =
				capture->exports.winrt_capture_get_color_space(
					capture->capture_winrt);
		}
	} else if (capture->duplicator && !capture->force_sdr) {
		capture_space =
			gs_duplicator_get_color_space(capture->duplicator);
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

struct obs_source_info duplicator_capture_info = {
	.id = "monitor_capture",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW |
			OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_SRGB,
	.get_name = duplicator_capture_getname,
	.create = duplicator_capture_create,
	.destroy = duplicator_capture_destroy,
	.video_render = duplicator_capture_render,
	.video_tick = duplicator_capture_tick,
	.update = duplicator_capture_update,
	.get_width = duplicator_capture_width,
	.get_height = duplicator_capture_height,
	.get_defaults = duplicator_capture_defaults,
	.get_properties = duplicator_capture_properties,
	.icon_type = OBS_ICON_TYPE_DESKTOP_CAPTURE,
	.video_get_color_space = duplicator_capture_get_color_space,
};

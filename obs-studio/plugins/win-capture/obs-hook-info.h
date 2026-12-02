#pragma once

/* The shared-memory protocol of upstream OBS Studio's graphics hook, as of
 * OBS 33.0.3 (hook 1.8.8; unchanged since 30.1.2). Copied from upstream
 * shared/obs-hook-config/graphics-hook-info.h with the names prefixed OBS_
 * and the struct renamed obs_hook_info, so it can sit beside our own
 * graphics-hook-info.h. Only the plugin uses it: the "obs" hook flavour talks
 * to OBS's unmodified, OBS-signed graphics-hook32/64.dll.
 *
 * Do not edit the layout. It must stay byte-identical to upstream's, or OBS's
 * hook reads its function offsets from the wrong place inside the game. */

#include <stdint.h>
#include <stdbool.h>

#include "graphics-hook-info.h"

#define OBS_EVENT_CAPTURE_RESTART L"CaptureHook_Restart"
#define OBS_EVENT_CAPTURE_STOP L"CaptureHook_Stop"

#define OBS_EVENT_HOOK_READY L"CaptureHook_HookReady"
#define OBS_EVENT_HOOK_EXIT L"CaptureHook_Exit"

#define OBS_EVENT_HOOK_INIT L"CaptureHook_Initialize"

#define OBS_WINDOW_HOOK_KEEPALIVE L"CaptureHook_KeepAlive"

#define OBS_MUTEX_TEXTURE1 L"CaptureHook_TextureMutex1"
#define OBS_MUTEX_TEXTURE2 L"CaptureHook_TextureMutex2"

#define OBS_SHMEM_HOOK_INFO L"CaptureHook_HookInfo"
#define OBS_SHMEM_TEXTURE L"CaptureHook_Texture"

#define OBS_PIPE_NAME "CaptureHook_Pipe"

/* The newest hook major version this plugin speaks. Upstream's plugin refuses
 * a hook whose major version is higher than its own; so do we. */
#define OBS_HOOK_VER_MAJOR 1

#pragma pack(push, 8)

struct obs_hook_info {
	/* hook version */
	uint32_t hook_ver_major;
	uint32_t hook_ver_minor;

	/* capture info */
	enum capture_type type;
	uint32_t window;
	uint32_t format;
	uint32_t cx;
	uint32_t cy;
	uint32_t UNUSED_base_cx;
	uint32_t UNUSED_base_cy;
	uint32_t pitch;
	uint32_t map_id;
	uint32_t map_size;
	bool flip;

	/* additional options */
	uint64_t frame_interval;
	bool UNUSED_use_scale;
	bool force_shmem;
	bool capture_overlay;
	bool allow_srgb_alias;

	/* hook addresses */
	struct graphics_offsets offsets;

	uint32_t reserved[126];
};

#pragma pack(pop)

#define OBS_HOOK_INFO_SIZE 648

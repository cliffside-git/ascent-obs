#pragma once

#include <util/platform.h>
#include <util/recorder-brand.h>

/* Compiled shader cache folder; the caller frees it. Upstream's is shared by
 * every OBS on the PC. CatchThat keeps its own, with the rest of its data. */
static inline char *shader_cache_path()
{
#ifdef RECORDER_BRAND_CATCHTHAT
	return os_get_local_config_path_ptr(RECORDER_DATA_DIR "/shader-cache");
#else
	return os_get_program_data_path_ptr("obs-studio/shader-cache");
#endif
}

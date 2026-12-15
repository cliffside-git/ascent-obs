#pragma once

/* Which product this recorder is built for.
 *
 * The default is Ascent, and a default build has the same names it always
 * had. -DRECORDER_BRAND=CatchThat (CMake) and -p:RecorderBrand=CatchThat
 * (MSBuild) define RECORDER_BRAND_CATCHTHAT, which gives the recorder its own
 * file names, folders and system-wide object names, so both products can be
 * installed and recording on one PC.
 *
 * OBS's own signed hook (win-capture/obs/) and its CaptureHook_* names are
 * never branded. The names our own hook shares with the recorder are switched
 * in plugins/win-capture/graphics-hook-info.h. */

#ifdef RECORDER_BRAND_CATCHTHAT

#define RECORDER_NAME "CatchThat"
#define RECORDER_FILE_PREFIX "catchthat"
#define RECORDER_CRASH_TITLE "CATCHTHAT-OBS"
/* Under %LOCALAPPDATA% */
#define RECORDER_DATA_DIR "CatchThatApp"
#define RECORDER_MUX "catchthat-ffmpeg-mux"
#define RECORDER_QA_KEY "SOFTWARE\\CatchThatQA\\OBS"
#define RECORDER_QA_KEY_W L"SOFTWARE\\CatchThatQA\\OBS"
#define RECORDER_DISPLAY_CLASS "CATCHTHAT-OBS-DISPLAY"

#else

#define RECORDER_NAME "Ascent"
#define RECORDER_FILE_PREFIX "ascent"
#define RECORDER_CRASH_TITLE "ASCENT-OBS"
#define RECORDER_DATA_DIR "Ascent"
#define RECORDER_MUX "ascentobs-ffmpeg-mux"
#define RECORDER_QA_KEY "SOFTWARE\\AscentQA\\OBS"
#define RECORDER_QA_KEY_W L"SOFTWARE\\AscentQA\\OBS"
#define RECORDER_DISPLAY_CLASS "ASCENT-OBS-DISPLAY"

#endif

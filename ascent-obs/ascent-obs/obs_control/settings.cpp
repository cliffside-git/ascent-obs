#include "obs_control/settings.h"
#include "obs_utils.h"
#include <communications/protocol.h>

namespace settings {

const char kSettingsAudioSampleRate[] = "sample_rate";
const int kSettingsAudioSampleRateDefault = 44100;

const char kSettingsAudioMono[] = "mono";
const bool kSettingsAudioMonoDefault = false;


const char kSettingsVideo[] = "video_settings";
const char kSettingsVideoEncoder[] = "video_encoder";
const char kSettingsFileoutput[] = "file_output";
const char kSettingsScene[] = "sources";
const char kSettingsReplay[] = "replay";
const char kSettingsStreaming[] = "streaming";
const char kSettingsSourceMonitor[] = "monitor";
const char kSettingsSourceWindowCapture[] = "window_capture"; 
const char kSettingsSourceGame[] = "game";
const char kSettingsSourceBRB[] = "brb";
const char kSettingsMonitorMethod[] = "method";
const char kSettingsMonitorBrbWhenUnfocused[] = "brb_when_unfocused";
const char kSettingsMonitorFollowWindow[] = "follow_window";
const char kSettingsSourceAux[] = "auxSources";
const char kSettingsSourceTobii[] = "tobii";
const char kSettingsForeground[] = "foreground";
const char kAllowTransparency[] = "allow_transparency";
const char kKeepRecordingOnLostForeground[] = "keep_game_recording";
const char kEncoderCustomParameters[] = "encoder_custom_parameters";
const char kCustomParameters[] = "custom_parameters";
const char kSettingsAudio[] = "audio_settings";
const char kSettingsAudioOutput[] = "output";
const char kSettingsAudioInput[] = "input";
const char kSettingsExtraOptions[] = "extra_options";
const char kSettingsTrackNames[] = "track_names";

const char kSettingsVideoFPS[] = "fps";
const int kSettingsVideoFPSDefault = 30;

const char kSettingsVideoBaseWidth[] = "base_width";
const int kSettingsVideoBaseWidthDefault = 1920;

const char kSettingsVideoBaseHeight[] = "base_height";
const int kSettingsVideoBaseHeightDefault = 1080;

const char kSettingsVideoOutputWidth[] = "output_width";
const int kSettingsVideoOutputWidthDefault = 1920;

const char kSettingsVideoOutputHeight[] = "output_height";
const int kSettingsVideoOutputHeightDefault = 1080;

const char kSettingsVideoCompatibilityMode[] = "compatibility_mode";
const char kSettingsGameCursor[] = "game_cursor";

const char kSettingsSecondaryFile[] = "secondaryFile";

};

//------------------------------------------------------------------------------
void settings::SetDefaultAudio(OBSData& audio_settings) {
  if (!obs_data_has_default_value(audio_settings, kSettingsAudioSampleRate)) {
    obs_data_set_default_int(audio_settings,
                             kSettingsAudioSampleRate,
                             kSettingsAudioSampleRateDefault);
  }

  if (!obs_data_has_default_value(audio_settings, kSettingsAudioMono)) {
    obs_data_set_default_bool(audio_settings,
                              kSettingsAudioMono,
                              kSettingsAudioMonoDefault);
  }
}

//------------------------------------------------------------------------------
void settings::SetDefaultVideo(OBSData& video_settings) {
  if (!obs_data_has_default_value(video_settings, kSettingsVideoFPS)) {
    obs_data_set_default_int(video_settings,
                             kSettingsVideoFPS,
                             kSettingsVideoFPSDefault);
  }

  if (!obs_data_has_default_value(video_settings, kSettingsVideoBaseWidth)) {
    obs_data_set_default_int(video_settings,
                             kSettingsVideoBaseWidth,
                             kSettingsVideoBaseWidthDefault);
  }

  if (!obs_data_has_default_value(video_settings, kSettingsVideoBaseHeight)) {
    obs_data_set_default_int(video_settings,
                             kSettingsVideoBaseHeight,
                             kSettingsVideoBaseHeightDefault);
  }

  if (!obs_data_has_default_value(video_settings, kSettingsVideoOutputWidth)) {
    obs_data_set_default_int(video_settings,
                             kSettingsVideoOutputWidth,
                             kSettingsVideoOutputWidthDefault);
  }

  if (!obs_data_has_default_value(video_settings, kSettingsVideoOutputHeight)) {
    obs_data_set_default_int(video_settings,
                             kSettingsVideoOutputHeight,
                             kSettingsVideoOutputHeightDefault);
  }
}

//------------------------------------------------------------------------------
void settings::ApplyCaptureOptimizations(obs_data_t* start, obs_data_t* encoder) {
  using namespace libascentobs;
  if (!encoder) return;
  obs_data_unset_user_value(encoder, "desktop_replay");
  obs_data_unset_user_value(encoder, "game_recording");
  const auto type = obs_data_get_int(start, protocol::kTypeField);
  OBSDataAutoRelease scene = obs_data_get_obj(start, kSettingsScene);
  OBSDataAutoRelease monitor = obs_data_get_obj(scene, kSettingsSourceMonitor);
  OBSDataAutoRelease game = obs_data_get_obj(scene, kSettingsSourceGame);
  // Only a single capture can vouch for the first image of the whole scene.
  // Keep overlays, streaming, and unrelated encoder clients on normal timing.
  obs_data_unset_user_value(encoder, "wait_for_capture");
  const bool recording = type == protocol::commands::recorderType::VIDEO ||
                         type == protocol::commands::recorderType::REPLAY;
  const int targets = (obs_data_get_int(game, "process_id") > 0) +
                      obs_data_get_bool(monitor, "enable") +
                      obs_data_has_user_value(scene, kSettingsSourceWindowCapture);
  if (recording && targets == 1 &&
      !strcmp(obs_data_get_string(encoder, "id"), "obs_x264") &&
      !obs_data_has_user_value(scene, kSettingsSourceTobii) &&
      !obs_data_has_user_value(scene, kSettingsSourceAux) &&
      !obs_data_has_user_value(scene, kSettingsSourceBRB))
    obs_data_set_bool(encoder, "wait_for_capture", true);

  // Game capture uses the same encoder queue for either hook flavor.
  // Game frames are always rendered, even when the scene looks static.
  if ((type == protocol::commands::recorderType::VIDEO ||
       type == protocol::commands::recorderType::REPLAY) &&
      obs_data_get_int(game, "process_id") > 0 && !obs_data_get_bool(monitor, "force")) {
    obs_data_set_bool(encoder, "game_recording", true);
    // Reduce AV1 encode time on AMD. Respect explicit quality choices.
    if (!obs_data_has_user_value(encoder, "preset") &&
        !strcmp(obs_data_get_string(encoder, "id"), "av1_texture_amf")) {
      obs_data_set_string(encoder, "preset", "balanced");
    }
    return;
  }
  if (type != protocol::commands::recorderType::REPLAY) return;
  if (!obs_data_get_bool(monitor, "enable") ||
      !obs_data_get_bool(monitor, "force") ||
      obs_data_get_bool(monitor, kSettingsMonitorBrbWhenUnfocused) ||
      obs_data_has_user_value(monitor, kSettingsMonitorFollowWindow) ||
      obs_data_has_user_value(scene, kSettingsSourceGame) ||
      obs_data_has_user_value(scene, kSettingsSourceWindowCapture) ||
      obs_data_has_user_value(scene, kSettingsSourceBRB) ||
      obs_data_has_user_value(scene, kSettingsSourceTobii) ||
      obs_data_has_user_value(scene, kSettingsSourceAux)) {
    return;
  }

  obs_data_set_bool(encoder, "desktop_replay", true);
  const char* id = obs_data_get_string(encoder, "id");
  if (obs_data_has_user_value(encoder, "preset") ||
      (strcmp(id, "av1_texture_amf") && strcmp(id, "h264_texture_amf"))) {
    return;
  }
  // Custom encoder parameters are applied afterwards and still win.
  obs_data_set_string(encoder, "preset", "balanced");
}

void settings::SetDefaultVideoEncoder(OBSData& video_encoder) {
  UNUSED_PARAMETER(video_encoder);
}

//------------------------------------------------------------------------------
void settings::SetCustomEncoderParameters(OBSData& video_settings,
                                          OBSData& custom_parameters) {
  obs_data_item_t* item = NULL;

  for (item = obs_data_first(custom_parameters); item;
       obs_data_item_next(&item)) {
    enum obs_data_type type = obs_data_item_gettype(item);
    const char* name = obs_data_item_get_name(item);

    if (type == OBS_DATA_STRING) {
      obs_data_set_string(video_settings, name, obs_data_item_get_string(item));
      blog(LOG_INFO, "custom encoder param: '%s':%s", name,
           obs_data_item_get_string(item));
    } else if (type == OBS_DATA_NUMBER) {
      obs_data_set_int(video_settings, name, obs_data_item_get_int(item));
      blog(LOG_INFO, "custom encoder param: '%s':%d", name,
           obs_data_item_get_int(item));
    } else if (type == OBS_DATA_BOOLEAN) {
      obs_data_set_bool(video_settings, name, obs_data_item_get_bool(item));
      blog(LOG_INFO, "custom encoder param: '%s':%s", name,
           obs_data_item_get_bool(item) ? "true" : "false");
    } else if (type == OBS_DATA_OBJECT) {
      obs_data_set_obj(video_settings, name, obs_data_item_get_obj(item));
      blog(LOG_INFO, "custom encoder param: '%s':'object", name);
    } else if (type == OBS_DATA_ARRAY) {
      obs_data_set_array(video_settings, name, obs_data_item_get_array(item));
      blog(LOG_INFO, "custom encoder param: '%s':'array", name);
    } else {
      continue;
    }
  }
}

//------------------------------------------------------------------------------
bool settings::GetAudioExtraParam(OBSData& audio_settings, const char *name) {
  if (!obs_data_has_user_value(audio_settings, settings::kSettingsExtraOptions)) {
    return false;
  }
  SET_OBS_DATA(audio_extra_options, obs_data_get_obj(
    audio_settings, settings::kSettingsExtraOptions));

  return obs_data_get_bool(audio_extra_options, name);
}

int settings::ParseMonitorCaptureMethod(obs_data_t* monitor_settings) {
  const long long kMethodAuto = 0;
  const long long kMethodMax = 2;  // METHOD_WGC
  long long method = obs_data_get_int(monitor_settings, kSettingsMonitorMethod);
  if (method < kMethodAuto || method > kMethodMax) {
    blog(LOG_WARNING, "invalid monitor capture method %lld, using auto (0)",
         method);
    return (int)kMethodAuto;
  }

  return (int)method;
}

bool settings::ParseMonitorBrbWhenUnfocused(obs_data_t* monitor_settings) {
  return obs_data_get_bool(monitor_settings, kSettingsMonitorBrbWhenUnfocused);
}

uint64_t settings::ParseMonitorFollowWindow(obs_data_t* monitor_settings) {
  if (!monitor_settings) {
    return 0;
  }
  obs_data_item_t* item =
      obs_data_item_byname(monitor_settings, kSettingsMonitorFollowWindow);
  if (!item) {
    return 0;
  }
  bool has_value = obs_data_item_has_user_value(item);
  bool is_int = obs_data_item_gettype(item) == OBS_DATA_NUMBER &&
                obs_data_item_numtype(item) == OBS_DATA_NUM_INT;
  long long hwnd = is_int ? obs_data_item_get_int(item) : 0;
  obs_data_item_release(&item);
  if (!has_value) {
    return 0;
  }
  // HWNDs are 32-bit values, sent signed (sign-extended) or zero-extended;
  // anything else is not a window
  const long long kMinHwnd = -0x80000000ll;
  const long long kMaxHwnd = 0xFFFFFFFFll;
  if (!is_int) {
    blog(LOG_WARNING, "invalid follow_window (not an integer), ignored");
    return 0;
  }
  if (hwnd < kMinHwnd || hwnd > kMaxHwnd) {
    blog(LOG_WARNING, "invalid follow_window %lld, ignored", hwnd);
    return 0;
  }
  return (uint64_t)NormalizeHandle(hwnd);
}

bool settings::FollowWindowActive(uint64_t follow_window, int method,
                                  bool brb_when_unfocused) {
  const int kMethodDxgi = 1;
  return follow_window != 0 && method == kMethodDxgi && brb_when_unfocused;
}

settings::MonitorConfig settings::ParseMonitorConfig(
    obs_data_t* monitor_settings) {
  MonitorConfig c;
  if (!monitor_settings) {
    return c;
  }
  c.cursor = obs_data_get_bool(monitor_settings, "cursor");
  c.method = ParseMonitorCaptureMethod(monitor_settings);
  c.brb_when_unfocused = ParseMonitorBrbWhenUnfocused(monitor_settings);
  c.follow_window = ParseMonitorFollowWindow(monitor_settings);
  c.stretch = obs_data_get_bool(monitor_settings, "stretch");
  return c;
}

bool settings::FollowWindowActive(const MonitorConfig& config) {
  return FollowWindowActive(config.follow_window, config.method,
                            config.brb_when_unfocused);
}

settings::LaterStart settings::ReconcileLaterStart(
    const MonitorConfig& running, bool guarded,
    const MonitorConfig& requested) {
  if (!FollowWindowActive(requested)) {
    // never drops a guard: a running guard keeps its window
    return LaterStart::kKeep;
  }
  if (!guarded) {
    return LaterStart::kRebuildGuarded;
  }
  return requested.follow_window == running.follow_window
             ? LaterStart::kKeep
             : LaterStart::kRetarget;
}

bool settings::StretchAfterLaterStart(const MonitorConfig& running,
                                      const MonitorConfig& requested) {
  return FollowWindowActive(requested) ? requested.stretch : running.stretch;
}

settings::SourceSwap settings::DecideSourceSwap(const SourceSwapFacts& facts,
                                               const MonitorConfig& requested) {
  if (!facts.output_active) {
    return SourceSwap::kNotActive;
  }
  if (facts.pending) {
    return SourceSwap::kPending;
  }
  if (facts.has_monitor) {
    return SourceSwap::kHasMonitorSource;
  }
  if (facts.has_game) {
    return SourceSwap::kHasGameSource;
  }
  if (!facts.has_window) {
    return SourceSwap::kNoWindowSource;
  }
  if (!FollowWindowActive(requested)) {
    return SourceSwap::kNotFollowWindow;
  }
  return SourceSwap::kProceed;
}

const char* settings::SourceSwapReason(SourceSwap swap) {
  switch (swap) {
    case SourceSwap::kProceed:
      return "proceed";
    case SourceSwap::kNotActive:
      return "not_active";
    case SourceSwap::kNoWindowSource:
      return "no_window_source";
    case SourceSwap::kHasMonitorSource:
      return "has_monitor_source";
    case SourceSwap::kHasGameSource:
      return "has_game_source";
    case SourceSwap::kPending:
      return "pending";
    case SourceSwap::kNotFollowWindow:
      return "not_follow_window";
  }
  return "unknown";
}

void settings::FillSourceSwappedEvent(obs_data_t* out, bool ok,
                                      const char* reason) {
  obs_data_set_bool(out, "ok", ok);
  obs_data_set_string(out, "reason", reason ? reason : "");
}

void settings::FillFollowWindowSourceEvent(obs_data_t* out, bool show_game,
                                           const char* reason) {
  obs_data_set_string(out, "source", show_game ? "monitor" : "brb");
  obs_data_set_string(out, "reason", reason ? reason : "unknown");
  obs_data_set_bool(out, "follow", true);
}

std::string settings::AddRawJsonMember(const std::string& json,
                                       const char* key,
                                       const std::string& raw) {
  const size_t open = json.find('{');
  const size_t close = json.rfind('}');
  if (raw.empty() || !key || open == std::string::npos ||
      close == std::string::npos || close < open) {
    return json;
  }
  // the last character of the object's last member (|open| when it has none)
  const size_t last = json.find_last_not_of(" \t\r\n", close - 1);
  const bool empty_object = last == open;
  const std::string member =
      std::string(empty_object ? "" : ", ") + "\"" + key + "\": " + raw;
  return json.substr(0, last + 1) + member + json.substr(last + 1);
}

int64_t settings::NormalizeHandle(long long value) {
  return (int64_t)(int32_t)(uint32_t)(unsigned long long)value;
}

int64_t settings::ParseHandle(obs_data_t* data, const char* key) {
  return NormalizeHandle(obs_data_get_int(data, key));
}

void settings::FillMonitorCaptureSettings(obs_data_t* out,
                                          int64_t monitor_handle,
                                          int monitor_index, bool cursor,
                                          int method) {
  obs_data_set_int(out, "monitor_handle", monitor_handle);
  obs_data_set_int(out, "monitor_index", monitor_index);
  obs_data_set_bool(out, "capture_cursor", cursor);
  // METHOD_AUTO = 0, METHOD_DXGI = 1, METHOD_WGC =2
  obs_data_set_int(out, "method", method);
}

bool settings::IsMonitorPrimaryWithBrb(bool brb_when_unfocused,
                                       bool has_monitor,
                                       bool has_game,
                                       bool has_window) {
  return brb_when_unfocused && has_monitor && !has_game && !has_window;
}

bool settings::MonitorPrimaryShowsMonitor(bool game_foreground,
                                          bool is_minimized,
                                          bool follows_window) {
  return follows_window || (game_foreground && !is_minimized);
}

bool settings::MonitorPrimaryRefusesGameSource(bool brb_when_unfocused,
                                               bool has_monitor) {
  return brb_when_unfocused && has_monitor;
}

settings::MonitorPrimaryStart settings::DecideMonitorPrimaryStart(
    bool requested,
    bool current_mode,
    bool has_retained_source,
    bool output_active) {
  if (output_active) {
    if (requested != current_mode || (requested && has_retained_source)) {
      return MonitorPrimaryStart::kRefuse;
    }
    return MonitorPrimaryStart::kProceed;
  }

  if (requested && has_retained_source) {
    return MonitorPrimaryStart::kRelease;
  }

  return MonitorPrimaryStart::kProceed;
}

std::vector<std::string> settings::ParseTrackNames(
    obs_data_t* audio_extra_options,
    size_t max_tracks) {
  std::vector<std::string> names(max_tracks);
  if (!audio_extra_options) {
    return names;
  }

  OBSDataArrayAutoRelease items =
      obs_data_get_array(audio_extra_options, kSettingsTrackNames);
  size_t count = obs_data_array_count(items);
  for (size_t i = 0; i < count && i < max_tracks; i++) {
    OBSDataAutoRelease item = obs_data_array_item(items, i);
    names[i] = settings::SanitizeTrackName(obs_data_get_string(item, "name"));
  }

  return names;
}

namespace {
// byte length of the valid UTF-8 sequence at |p|, 0 if it is not one (stops
// at the terminating NUL, which is never a continuation byte)
size_t Utf8SequenceLength(const unsigned char* p) {
  if (p[0] < 0x80) {
    return 1;
  }

  size_t len = 0;
  unsigned char min = 0x80;
  unsigned char max = 0xBF;
  if (p[0] >= 0xC2 && p[0] <= 0xDF) {
    len = 2;
  } else if (p[0] >= 0xE0 && p[0] <= 0xEF) {
    len = 3;
    min = p[0] == 0xE0 ? 0xA0 : 0x80;  // no overlong forms
    max = p[0] == 0xED ? 0x9F : 0xBF;  // no surrogates
  } else if (p[0] >= 0xF0 && p[0] <= 0xF4) {
    len = 4;
    min = p[0] == 0xF0 ? 0x90 : 0x80;  // no overlong forms
    max = p[0] == 0xF4 ? 0x8F : 0xBF;  // nothing above U+10FFFF
  } else {
    return 0;
  }

  if (p[1] < min || p[1] > max) {
    return 0;
  }
  for (size_t i = 2; i < len; i++) {
    if (p[i] < 0x80 || p[i] > 0xBF) {
      return 0;
    }
  }
  return len;
}
}  // namespace

std::string settings::SanitizeTrackName(const char* name) {
  std::string result;
  if (!name) {
    return result;
  }

  const unsigned char* p = reinterpret_cast<const unsigned char*>(name);
  while (*p) {
    size_t len = Utf8SequenceLength(p);
    if (len == 0) {
      p++;
      continue;
    }

    bool drop = (len == 1 && (*p < 0x20 || *p == 0x7F || *p == '"' ||
                              *p == '\\' || (*p == ' ' && result.empty()))) ||
                (len == 2 && p[0] == 0xC2 && p[1] < 0xA0);  // C1 controls
    if (!drop) {
      if (result.size() + len > kTrackNameMaxBytes) {
        break;
      }
      result.append(reinterpret_cast<const char*>(p), len);
    }
    p += len;
  }

  while (!result.empty() && result.back() == ' ') {
    result.pop_back();
  }
  return result;
}

int settings::GetSupportedAudioTracksCount(const uint32_t& tracks) {
  int count = 0;
  for (int i = 0; i < MAX_AUDIO_MIXES; i++) {
    if ((tracks & (1 << i)) != 0) {
      count++;
    }
  }

  return count;
}

namespace settings {

const char kBorderlessAccessSignal[] = "wgc_borderless_access";
const char kBorderlessAccessSignalDecl[] =
    "void wgc_borderless_access(int status, int hresult, string site)";
const char kBorderlessAccessSiteVideoStart[] = "video_start";

BorderlessAccessProbe ReadBorderlessAccessSignal(calldata_t* params) {
  BorderlessAccessProbe probe;
  if (!params) {
    probe.site = "unknown";
    return probe;
  }
  long long value = 0;
  if (calldata_get_int(params, "status", &value)) {
    probe.status = static_cast<int>(value);
  }
  if (calldata_get_int(params, "hresult", &value)) {
    probe.hresult = static_cast<int>(value);
  }
  const char* site = nullptr;
  probe.site = calldata_get_string(params, "site", &site) && site
                   ? site
                   : "unknown";
  return probe;
}

const char* BorderlessAccessName(int status) {
  switch (status) {
    case kBorderlessAccessNotAsked:
      return "not asked";
    case kBorderlessAccessNoAnswer:
      return "no answer";
    case kBorderlessAccessDeniedBySystem:
      return "DeniedBySystem";
    case kBorderlessAccessNotDeclaredByApp:
      return "NotDeclaredByApp";
    case kBorderlessAccessDeniedByUser:
      return "DeniedByUser";
    case kBorderlessAccessUserPromptRequired:
      return "UserPromptRequired";
    case kBorderlessAccessAllowed:
      return "Allowed";
    default:
      return "unknown";
  }
}

bool BorderlessAccessEventDue(const BorderlessAccessProbe& probe,
                              int last_sent) {
  return probe.site == kBorderlessAccessSiteVideoStart ||
         probe.status != last_sent;
}

void FillBorderlessAccessEvent(obs_data_t* out,
                               const BorderlessAccessProbe& probe) {
  obs_data_set_int(out, "access", probe.status);
  obs_data_set_string(out, "site", probe.site.c_str());
  if (probe.hresult != 0) {
    obs_data_set_int(out, "hresult", probe.hresult);
  }
}

void FillBorderlessAccessMachineInfo(obs_data_t* out, int latest) {
  if (latest >= kBorderlessAccessDeniedBySystem &&
      latest <= kBorderlessAccessAllowed) {
    obs_data_set_int(out, libascentobs::protocol::kWgcBorderlessAccess,
                     latest);
  }
}

}  // namespace settings

//------------------------------------------------------------------------------
const char settings::kSettingsWindowView[] = "view";

namespace {
// one crop edge: an integer in 0..kMaxWindowCropPixels, else 0
int ParseCropEdge(obs_data_t* crop, const char* name) {
  obs_data_item_t* item = obs_data_item_byname(crop, name);
  if (!item) {
    return 0;
  }
  int edge = 0;
  if (obs_data_item_gettype(item) == OBS_DATA_NUMBER &&
      obs_data_item_numtype(item) == OBS_DATA_NUM_INT) {
    long long value = obs_data_item_get_int(item);
    if (value >= 0 && value <= settings::kMaxWindowCropPixels) {
      edge = (int)value;
    } else {
      blog(LOG_WARNING, "window view: crop %s %lld ignored", name, value);
    }
  }
  obs_data_item_release(&item);
  return edge;
}
}  // namespace

settings::WindowView settings::ParseWindowView(obs_data_t* view) {
  WindowView v;
  if (!view) {
    return v;
  }
  v.hidden = obs_data_get_bool(view, "hidden");
  v.mute_game_audio = obs_data_get_bool(view, "mute_game_audio");
  const char* game_process = obs_data_get_string(view, "game_process");
  v.game_process = game_process ? game_process : "";
  OBSDataAutoRelease crop = obs_data_get_obj(view, "crop");
  if (crop) {
    v.crop_left = ParseCropEdge(crop, "left");
    v.crop_top = ParseCropEdge(crop, "top");
    v.crop_right = ParseCropEdge(crop, "right");
    v.crop_bottom = ParseCropEdge(crop, "bottom");
    v.has_crop = v.crop_left || v.crop_top || v.crop_right || v.crop_bottom;
  }
  return v;
}

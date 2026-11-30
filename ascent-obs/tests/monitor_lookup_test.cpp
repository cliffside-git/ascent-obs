// OBS's monitor_capture finds the monitor the recorder names by handle even
// when Windows has no monitor device for the display, the case where
// EnumDisplayDevicesA(..., EDD_GET_DEVICE_INTERFACE_NAME) fails (ticket 1281:
// a Windows 10 PC whose follow-window recordings were BRB for every match,
// with "display:  (0x0)" and "setting_id: DUMMY" in the recorder log).
// Loads the built win-capture plugin and points its EnumDisplayDevicesA import
// at a stub that can fail.
// Built and run against a local OBS build by scripts/run_tests.ps1.
#include <windows.h>
#include <obs.hpp>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "obs_control/settings.h"

namespace {
int failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (cond) {                                              \
      printf("  ok: %s\n", #cond);                           \
    } else {                                                 \
      printf("FAIL: %s (line %d)\n", #cond, __LINE__);       \
      failures++;                                            \
    }                                                        \
  } while (0)

bool fail_enum_display_devices = false;
int enum_display_devices_calls = 0;

// answers for itself either way, so the result doesn't depend on whether
// this PC's displays have monitor devices
BOOL WINAPI StubEnumDisplayDevicesA(LPCSTR, DWORD, PDISPLAY_DEVICEA out,
                                    DWORD) {
  enum_display_devices_calls++;
  if (fail_enum_display_devices) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  strcpy_s(out->DeviceName, "\\\\.\\DISPLAY1\\Monitor0");
  strcpy_s(out->DeviceString, "Generic PnP Monitor");
  strcpy_s(out->DeviceID,
           "\\\\?\\DISPLAY#TST0001#1&2&0&UID1#"
           "{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}");
  out->StateFlags = DISPLAY_DEVICE_ACTIVE | DISPLAY_DEVICE_ATTACHED;
  return TRUE;
}

int PatchImport(HMODULE module, void* real, void* stub) {
  BYTE* base = (BYTE*)module;
  IMAGE_NT_HEADERS* nt =
      (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& imports =
      nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  int patched = 0;
  for (IMAGE_IMPORT_DESCRIPTOR* desc =
           (IMAGE_IMPORT_DESCRIPTOR*)(base + imports.VirtualAddress);
       desc->Name; desc++) {
    for (IMAGE_THUNK_DATA* thunk =
             (IMAGE_THUNK_DATA*)(base + desc->FirstThunk);
         thunk->u1.Function; thunk++) {
      if ((void*)thunk->u1.Function != real) {
        continue;
      }
      DWORD old;
      VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
      thunk->u1.Function = (ULONG_PTR)stub;
      VirtualProtect(&thunk->u1.Function, sizeof(void*), old, &old);
      patched++;
    }
  }
  return patched;
}

std::mutex log_mutex;
std::vector<std::string> log_lines;

void CaptureLog(int, const char* format, va_list args, void*) {
  char buffer[4096];
  vsnprintf(buffer, sizeof(buffer), format, args);
  std::lock_guard<std::mutex> lock(log_mutex);
  std::string text = buffer;
  size_t start = 0;
  for (size_t end; (end = text.find('\n', start)) != std::string::npos;
       start = end + 1) {
    log_lines.push_back(text.substr(start, end - start));
  }
  log_lines.push_back(text.substr(start));
}

struct Monitor {
  HMONITOR handle;
  std::string device;
  std::string size;
};

BOOL CALLBACK CollectMonitor(HMONITOR handle, HDC, LPRECT, LPARAM param) {
  MONITORINFOEXA mi;
  mi.cbSize = sizeof(mi);
  if (GetMonitorInfoA(handle, (LPMONITORINFO)&mi)) {
    char size[64];
    snprintf(size, sizeof(size), "(%ldx%ld)",
             mi.rcMonitor.right - mi.rcMonitor.left,
             mi.rcMonitor.bottom - mi.rcMonitor.top);
    reinterpret_cast<std::vector<Monitor>*>(param)->push_back(
        {handle, mi.szDevice, size});
  }
  return TRUE;
}

struct Lookup {
  bool found_by_handle = false;
  bool logged_enum_failure = false;
  std::string display;
  std::string setting_id;
};

std::string After(const std::string& line, const char* prefix) {
  size_t at = line.find(prefix);
  return at == std::string::npos ? std::string()
                                 : line.substr(at + strlen(prefix));
}

// the settings the recorder's monitor source gives monitor_capture for a
// follow-window pass (monitor_source.cpp CreateCompatibility)
Lookup CreateCapture(const Monitor& monitor) {
  {
    std::lock_guard<std::mutex> lock(log_mutex);
    log_lines.clear();
  }
  OBSDataAutoRelease settings = obs_data_create();
  settings::FillMonitorCaptureSettings(
      settings, settings::NormalizeHandle((long long)(intptr_t)monitor.handle),
      0, false, 1);
  OBSSourceAutoRelease source =
      obs_source_create_private("monitor_capture", "monitor capture", settings);

  Lookup result;
  std::lock_guard<std::mutex> lock(log_mutex);
  for (const std::string& line : log_lines) {
    if (line.find("found monitor id [") != std::string::npos &&
        line.find("by handle") != std::string::npos) {
      result.found_by_handle = true;
    }
    if (line.find("EnumDisplayDevices failed for " + monitor.device) !=
        std::string::npos) {
      result.logged_enum_failure = true;
    }
    if (line.find("\tdisplay: ") == 0) {
      result.display = After(line, "\tdisplay: ");
    }
    if (line.find("\tsetting_id: ") == 0) {
      result.setting_id = After(line, "\tsetting_id: ");
    }
  }
  printf("  log: found by handle %s, display: %s, setting_id: %s\n",
         result.found_by_handle ? "yes" : "no", result.display.c_str(),
         result.setting_id.c_str());
  return result;
}

bool HasName(const Lookup& lookup, const Monitor& monitor) {
  const std::string tail = " " + monitor.size;
  return lookup.display.size() > tail.size() &&
         lookup.display.compare(lookup.display.size() - tail.size(),
                                tail.size(), tail) == 0;
}

void TestThisPcsMonitors() {
  std::vector<Monitor> monitors;
  EnumDisplayMonitors(NULL, NULL, CollectMonitor, (LPARAM)&monitors);
  CHECK(!monitors.empty());

  for (const Monitor& monitor : monitors) {
    printf("monitor 0x%llx %s %s\n",
           (unsigned long long)(uintptr_t)monitor.handle,
           monitor.device.c_str(), monitor.size.c_str());

    printf(" EnumDisplayDevicesA works: found by handle, as before\n");
    fail_enum_display_devices = false;
    Lookup works = CreateCapture(monitor);
    CHECK(works.found_by_handle);
    CHECK(works.setting_id == monitor.device);
    CHECK(HasName(works, monitor));
    CHECK(!works.logged_enum_failure);

    printf(" EnumDisplayDevicesA fails: still found by handle\n");
    fail_enum_display_devices = true;
    int calls_before = enum_display_devices_calls;
    Lookup fails = CreateCapture(monitor);
    fail_enum_display_devices = false;
    CHECK(enum_display_devices_calls > calls_before);
    CHECK(fails.found_by_handle);
    CHECK(fails.setting_id == monitor.device);
    CHECK(fails.setting_id != "DUMMY");
    CHECK(fails.display == works.display);
    CHECK(fails.logged_enum_failure);
  }
}

bool LoadModule(const char* rundir, const char* name) {
  char bin_path[512];
  char data_path[512];
  snprintf(bin_path, sizeof(bin_path), "%s/obs-plugins/64bit/%s.dll", rundir,
           name);
  snprintf(data_path, sizeof(data_path), "%s/data/obs-plugins/%s", rundir,
           name);

  obs_module_t* module = nullptr;
  if (obs_open_module(&module, bin_path, data_path) != MODULE_SUCCESS) {
    return false;
  }
  return obs_init_module(module);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: %s <obs rundir>\n", argv[0]);
    return 2;
  }

  base_set_log_handler(CaptureLog, nullptr);
  if (!obs_startup("en-US", nullptr, nullptr)) {
    printf("FAIL: obs_startup\n");
    return 1;
  }

  CHECK(LoadModule(argv[1], "win-capture"));
  CHECK(PatchImport(GetModuleHandleA("win-capture.dll"),
                    (void*)GetProcAddress(GetModuleHandleA("user32.dll"),
                                          "EnumDisplayDevicesA"),
                    (void*)StubEnumDisplayDevicesA) > 0);

  TestThisPcsMonitors();
  obs_shutdown();

  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

// The second-device duplication's copy path (libobs-d3d11
// d3d11-duplicator-xadapter.cpp), on this PC's real GPUs.
// On a hybrid-GPU PC Windows only duplicates the desktop on the GPU that
// drives the monitor, so the recorder duplicates on a device there and moves
// each frame to its render device. This PC isn't hybrid, but its Ryzen iGPU
// is enabled (no monitor on it), so the test duplicates the real desktop on
// the GPU that drives the first monitor and copies frames to a device on
// each other GPU, and to a second device on the same GPU. It checks the
// pixels arrive unchanged and times each copy mode at 1080p and 1440p.
// Doesn't need OBS. Built and run by scripts/run_tests.ps1.
#include "../../obs-studio/libobs-d3d11/d3d11-duplicator-xadapter.cpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")

using xadapter::Bridge;
using xadapter::ComPtr;
using xadapter::CopyMode;
using xadapter::CopyModeName;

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

struct Gpu {
  std::string name;
  LUID luid = {};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
};

std::string Narrow(const wchar_t* w) {
  char buf[256];
  WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
  return buf;
}

bool MakeDevice(IDXGIAdapter1* adapter, D3D_DRIVER_TYPE type, Gpu* gpu) {
  return SUCCEEDED(D3D11CreateDevice(adapter, type, nullptr,
                                     D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                     0, D3D11_SDK_VERSION, &gpu->device,
                                     nullptr, &gpu->context));
}

// the texture's pixels, row by row without padding
std::vector<uint8_t> ReadBack(Gpu& gpu, ID3D11Texture2D* texture) {
  D3D11_TEXTURE2D_DESC desc;
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  std::vector<uint8_t> pixels;
  if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)))
    return pixels;
  gpu.context->CopyResource(staging.Get(), texture);
  D3D11_MAPPED_SUBRESOURCE map;
  if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
    return pixels;
  const UINT row = desc.Width * 4;
  pixels.resize((size_t)row * desc.Height);
  for (UINT y = 0; y < desc.Height; y++)
    memcpy(&pixels[(size_t)y * row], (uint8_t*)map.pData + (size_t)y * map.RowPitch,
           row);
  gpu.context->Unmap(staging.Get(), 0);
  return pixels;
}

ComPtr<ID3D11Texture2D> MakeTexture(Gpu& gpu, UINT width, UINT height,
                                    const std::vector<uint8_t>* pixels) {
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  D3D11_SUBRESOURCE_DATA data = {};
  if (pixels) {
    data.pSysMem = pixels->data();
    data.SysMemPitch = width * 4;
  }
  ComPtr<ID3D11Texture2D> texture;
  gpu.device->CreateTexture2D(&desc, pixels ? &data : nullptr, &texture);
  return texture;
}

std::vector<uint8_t> Pattern(UINT width, UINT height, uint32_t seed) {
  std::vector<uint8_t> pixels((size_t)width * height * 4);
  uint32_t x = seed;
  for (size_t i = 0; i < pixels.size(); i += 4) {
    x = x * 1664525u + 1013904223u;
    pixels[i] = (uint8_t)(x >> 24);
    pixels[i + 1] = (uint8_t)(x >> 16);
    pixels[i + 2] = (uint8_t)(x >> 8);
    pixels[i + 3] = 255;
  }
  return pixels;
}

double Ms(LARGE_INTEGER a, LARGE_INTEGER b) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  return (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
}

// one desktop frame from the duplication, copied to a texture we keep
ComPtr<ID3D11Texture2D> GrabDesktop(Gpu& gpu, IDXGIOutputDuplication* dup) {
  for (int i = 0; i < 20; i++) {
    DXGI_OUTDUPL_FRAME_INFO info;
    ComPtr<IDXGIResource> resource;
    HRESULT hr = dup->AcquireNextFrame(500, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
    if (FAILED(hr)) return nullptr;
    ComPtr<ID3D11Texture2D> frame;
    ComPtr<ID3D11Texture2D> copy;
    if (info.LastPresentTime.QuadPart != 0 &&
        SUCCEEDED(resource.As(&frame))) {
      D3D11_TEXTURE2D_DESC desc;
      frame->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = 0;
      desc.CPUAccessFlags = 0;
      if (SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &copy)))
        gpu.context->CopyResource(copy.Get(), frame.Get());
    }
    dup->ReleaseFrame();
    if (copy) return copy;
  }
  return nullptr;
}

// copies the real desktop frame from |src| to |dst| in |mode| (or the first
// mode that works, |only| false) and compares pixels; returns the mode used
CopyMode CheckDesktopCopy(Gpu& src, Gpu& dst, ID3D11Texture2D* desktop,
                          CopyMode mode, bool only) {
  D3D11_TEXTURE2D_DESC desc;
  desktop->GetDesc(&desc);
  Bridge bridge;
  if (!bridge.Init(src.device.Get(), dst.device.Get(), desc.Width,
                   desc.Height, desc.Format, mode, only)) {
    printf("  %s -> %s, %s: not available\n", src.name.c_str(),
           dst.name.c_str(), CopyModeName(mode));
    return CopyMode::kNone;
  }
  ComPtr<ID3D11Texture2D> target = MakeTexture(dst, desc.Width, desc.Height,
                                               nullptr);
  HRESULT hr = bridge.Copy(desktop, target.Get());
  if (SUCCEEDED(hr)) hr = bridge.WaitDestination();
  const bool same = SUCCEEDED(hr) && ReadBack(src, desktop) ==
                                         ReadBack(dst, target.Get());
  printf("  %s -> %s: %s, desktop %ux%u copied %s\n", src.name.c_str(),
         dst.name.c_str(), CopyModeName(bridge.mode()), desc.Width,
         desc.Height, same ? "unchanged" : "WRONG");
  CHECK(same);
  return bridge.mode();
}

// median and 95th percentile of a copy (source copy, transfer and the
// destination's copy, done), on a |width| x |height| frame
void TimeCopies(Gpu& src, Gpu& dst, CopyMode mode, UINT width, UINT height) {
  const std::vector<uint8_t> pixels = Pattern(width, height, width + height);
  ComPtr<ID3D11Texture2D> frame = MakeTexture(src, width, height, &pixels);
  ComPtr<ID3D11Texture2D> target = MakeTexture(dst, width, height, nullptr);
  Bridge bridge;
  if (!bridge.Init(src.device.Get(), dst.device.Get(), width, height,
                   DXGI_FORMAT_B8G8R8A8_UNORM, mode, true)) {
    return;
  }
  std::vector<double> times;
  bool ok = true;
  for (int i = 0; i < 65 && ok; i++) {
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    ok = SUCCEEDED(bridge.Copy(frame.Get(), target.Get())) &&
         SUCCEEDED(bridge.WaitDestination());
    QueryPerformanceCounter(&b);
    if (i >= 5) times.push_back(Ms(a, b));  // after warm-up
  }
  CHECK(ok);
  CHECK(ReadBack(dst, target.Get()) == pixels);
  std::sort(times.begin(), times.end());
  if (times.empty()) return;
  printf("  cost %s -> %s, %-22s %ux%u: median %.2f ms, p95 %.2f ms\n",
         src.name.c_str(), dst.name.c_str(), CopyModeName(mode), width,
         height, times[times.size() / 2], times[times.size() * 95 / 100]);
}
}  // namespace

int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  ComPtr<IDXGIFactory1> factory;
  CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
  if (!factory) return 1;

  // the GPU with the first monitor duplicates; every other hardware GPU
  // (and WARP) receives
  Gpu owner;
  ComPtr<IDXGIOutput> output;
  std::vector<Gpu> others;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) ==
                   S_OK;
       i++) {
    DXGI_ADAPTER_DESC1 desc;
    adapter->GetDesc1(&desc);
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
    Gpu gpu;
    gpu.name = Narrow(desc.Description);
    gpu.luid = desc.AdapterLuid;
    if (!MakeDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, &gpu)) continue;
    if (!output && adapter->EnumOutputs(0, &output) == S_OK) {
      owner = gpu;
    } else {
      others.push_back(gpu);
    }
  }
  Gpu warp;
  warp.name = "WARP";
  CHECK(MakeDevice(nullptr, D3D_DRIVER_TYPE_WARP, &warp));
  CHECK(output != nullptr);
  if (!output) return 1;
  printf("duplicating GPU: %s; other GPUs: %zu\n", owner.name.c_str(),
         others.size());

  printf("DuplicateOnOwnDevice picks the GPU that drives the monitor\n");
  // BGRA only, so an HDR desktop arrives as 8-bit too and the test's
  // textures and read-backs (4 bytes a pixel) match it
  const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
  xadapter::Duplication dup;
  HRESULT hr = xadapter::DuplicateOnOwnDevice(output.Get(), formats, 1, &dup);
  printf("  hr %08lX on %s; attempts: %s\n", (unsigned long)hr,
         Narrow(dup.adapter_name.c_str()).c_str(),
         dup.attempts.empty() ? "-" : dup.attempts.c_str());
  CHECK(hr == S_OK);
  CHECK(dup.luid.LowPart == owner.luid.LowPart &&
        dup.luid.HighPart == owner.luid.HighPart);
  if (hr != S_OK) return 1;

  Gpu dup_gpu;
  dup_gpu.name = owner.name + " (duplication device)";
  dup_gpu.device = dup.device;
  dup_gpu.context = dup.context;
  ComPtr<ID3D11Texture2D> desktop =
      GrabDesktop(dup_gpu, dup.duplication.Get());
  CHECK(desktop != nullptr);
  if (!desktop) return 1;
  D3D11_TEXTURE2D_DESC desktop_desc;
  desktop->GetDesc(&desktop_desc);
  CHECK(desktop_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
  if (desktop_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return 1;
  dup.duplication.Reset();

  printf("same GPU, second device: the shared texture\n");
  CHECK(CheckDesktopCopy(dup_gpu, owner, desktop.Get(),
                         CopyMode::kSharedTexture, false) ==
        CopyMode::kSharedTexture);

  printf("to each other GPU: the first mode that works, then each mode\n");
  for (Gpu& other : others) {
    // a shared texture doesn't open on another GPU, so the CPU copy
    CHECK(CheckDesktopCopy(dup_gpu, other, desktop.Get(),
                           CopyMode::kSharedTexture, true) == CopyMode::kNone);
    CHECK(CheckDesktopCopy(dup_gpu, other, desktop.Get(),
                           CopyMode::kSharedTexture, false) ==
          CopyMode::kStaging);
    // and the other way, as on a hybrid PC (duplicate on the iGPU, render on
    // the dGPU)
    ComPtr<ID3D11Texture2D> on_other;
    {
      std::vector<uint8_t> pixels = ReadBack(dup_gpu, desktop.Get());
      D3D11_TEXTURE2D_DESC desc;
      desktop->GetDesc(&desc);
      if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM)
        on_other = MakeTexture(other, desc.Width, desc.Height, &pixels);
    }
    if (on_other) {
      CHECK(CheckDesktopCopy(other, owner, on_other.Get(),
                             CopyMode::kSharedTexture, false) ==
            CopyMode::kStaging);
    }
  }
  printf("to WARP (a stand-in GPU)\n");
  CopyMode to_warp = CheckDesktopCopy(dup_gpu, warp, desktop.Get(),
                                      CopyMode::kSharedTexture, false);
  CHECK(to_warp != CopyMode::kNone);

  printf("per-frame cost\n");
  const UINT sizes[][2] = {{1920, 1080}, {2560, 1440}};
  for (const auto& size : sizes) {
    TimeCopies(dup_gpu, owner, CopyMode::kSharedTexture, size[0], size[1]);
    TimeCopies(dup_gpu, owner, CopyMode::kStaging, size[0], size[1]);
    for (Gpu& other : others) {
      TimeCopies(dup_gpu, other, CopyMode::kStaging, size[0], size[1]);
      // the hybrid direction: duplicate on the iGPU, render on the dGPU
      TimeCopies(other, owner, CopyMode::kStaging, size[0], size[1]);
    }
  }

  printf(failures ? "FAILED (%d)\n" : "ALL PASSED\n", failures);
  return failures ? 1 : 0;
}

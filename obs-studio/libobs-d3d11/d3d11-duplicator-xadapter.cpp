/******************************************************************************
    Copyright (C) 2026 by Ascent

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
#include "d3d11-duplicator-xadapter.hpp"

#include <stdio.h>

#include <vector>

namespace xadapter {

const char *CopyModeName(CopyMode mode)
{
	switch (mode) {
	case CopyMode::kSharedTexture:
		return "shared texture";
	case CopyMode::kStaging:
		return "CPU copy";
	default:
		return "none";
	}
}

static bool SameLuid(const LUID &a, const LUID &b)
{
	return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

bool OwningAdapterLuid(const wchar_t *gdi_name, LUID *luid)
{
	UINT32 path_count = 0;
	UINT32 mode_count = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
					&mode_count) != ERROR_SUCCESS)
		return false;
	std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
	std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
			       &mode_count, modes.data(),
			       nullptr) != ERROR_SUCCESS)
		return false;

	for (UINT32 i = 0; i < path_count; i++) {
		DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
		source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		source.header.size = sizeof(source);
		source.header.adapterId = paths[i].sourceInfo.adapterId;
		source.header.id = paths[i].sourceInfo.id;
		if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
			continue;
		if (wcscmp(source.viewGdiDeviceName, gdi_name) == 0) {
			*luid = paths[i].sourceInfo.adapterId;
			return true;
		}
	}
	return false;
}

static HRESULT Duplicate(IDXGIOutput *output, ID3D11Device *device,
			 const DXGI_FORMAT *formats, UINT format_count,
			 IDXGIOutputDuplication **duplication)
{
	ComPtr<IDXGIOutput5> output5;
	if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output5))))
		return output5->DuplicateOutput1(device, 0, format_count,
						 formats, duplication);

	ComPtr<IDXGIOutput1> output1;
	HRESULT hr = output->QueryInterface(IID_PPV_ARGS(&output1));
	if (FAILED(hr))
		return hr;
	return output1->DuplicateOutput(device, duplication);
}

static void AppendAttempt(std::string &attempts, const wchar_t *adapter,
			  const char *what, HRESULT hr)
{
	char name[128];
	WideCharToMultiByte(CP_UTF8, 0, adapter, -1, name, sizeof(name),
			    nullptr, nullptr);
	char line[256];
	snprintf(line, sizeof(line), "%s%s %s %08lX",
		 attempts.empty() ? "" : "; ", name, what, (unsigned long)hr);
	attempts += line;
}

HRESULT DuplicateOnOwnDevice(IDXGIOutput *output, const DXGI_FORMAT *formats,
			     UINT format_count, Duplication *out)
{
	DXGI_OUTPUT_DESC output_desc;
	HRESULT hr = output->GetDesc(&output_desc);
	if (FAILED(hr))
		return hr;

	ComPtr<IDXGIFactory1> factory;
	hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
	if (FAILED(hr))
		return hr;

	/* candidates in order, once each: the adapter driving the monitor,
	 * then every other hardware adapter, power-saving first */
	std::vector<ComPtr<IDXGIAdapter1>> candidates;
	auto add = [&](ComPtr<IDXGIAdapter1> adapter) {
		DXGI_ADAPTER_DESC1 desc;
		if (!adapter || FAILED(adapter->GetDesc1(&desc)) ||
		    (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
			return;
		for (const ComPtr<IDXGIAdapter1> &c : candidates) {
			DXGI_ADAPTER_DESC1 seen;
			if (SUCCEEDED(c->GetDesc1(&seen)) &&
			    SameLuid(seen.AdapterLuid, desc.AdapterLuid))
				return;
		}
		candidates.push_back(adapter);
	};

	LUID owner;
	ComPtr<IDXGIFactory4> factory4;
	if (OwningAdapterLuid(output_desc.DeviceName, &owner) &&
	    SUCCEEDED(factory.As(&factory4))) {
		ComPtr<IDXGIAdapter1> adapter;
		if (SUCCEEDED(factory4->EnumAdapterByLuid(
			    owner, IID_PPV_ARGS(&adapter))))
			add(adapter);
	}
	ComPtr<IDXGIFactory6> factory6;
	if (SUCCEEDED(factory.As(&factory6))) {
		ComPtr<IDXGIAdapter1> adapter;
		for (UINT i = 0;
		     factory6->EnumAdapterByGpuPreference(
			     i, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
			     IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf())) ==
		     S_OK;
		     i++)
			add(adapter);
	}
	{
		ComPtr<IDXGIAdapter1> adapter;
		for (UINT i = 0;
		     factory->EnumAdapters1(
			     i, adapter.ReleaseAndGetAddressOf()) == S_OK;
		     i++)
			add(adapter);
	}

	hr = DXGI_ERROR_UNSUPPORTED;
	for (const ComPtr<IDXGIAdapter1> &adapter : candidates) {
		DXGI_ADAPTER_DESC1 desc;
		adapter->GetDesc1(&desc);

		/* the output as this adapter lists it; else the one we were
		 * given (on this PC a device on another adapter gets
		 * E_INVALIDARG for it, but Windows decides) */
		ComPtr<IDXGIOutput> own_output;
		ComPtr<IDXGIOutput> candidate_output;
		for (UINT i = 0;
		     adapter->EnumOutputs(
			     i, candidate_output.ReleaseAndGetAddressOf()) ==
		     S_OK;
		     i++) {
			DXGI_OUTPUT_DESC d;
			if (SUCCEEDED(candidate_output->GetDesc(&d)) &&
			    d.Monitor == output_desc.Monitor) {
				own_output = candidate_output;
				break;
			}
		}
		IDXGIOutput *use = own_output ? own_output.Get() : output;

		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		static const D3D_FEATURE_LEVEL levels[] = {
			D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
			D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
		HRESULT attempt = D3D11CreateDevice(
			adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
			D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
			_countof(levels), D3D11_SDK_VERSION, &device, nullptr,
			&context);
		if (FAILED(attempt)) {
			AppendAttempt(out->attempts, desc.Description, "device",
				      attempt);
			hr = attempt;
			continue;
		}

		ComPtr<IDXGIOutputDuplication> duplication;
		attempt = Duplicate(use, device.Get(), formats, format_count,
				    &duplication);
		if (FAILED(attempt)) {
			AppendAttempt(out->attempts, desc.Description,
				      own_output ? "own output"
						 : "render adapter's output",
				      attempt);
			hr = attempt;
			continue;
		}

		out->device = device;
		out->context = context;
		out->duplication = duplication;
		out->luid = desc.AdapterLuid;
		out->adapter_name = desc.Description;
		return S_OK;
	}
	return hr;
}

/* ------------------------------------------------------------------------ */

static ComPtr<ID3D11DeviceContext> ImmediateContext(ID3D11Device *device)
{
	ComPtr<ID3D11DeviceContext> context;
	device->GetImmediateContext(&context);
	return context;
}

static bool DeviceLuid(ID3D11Device *device, LUID *luid)
{
	ComPtr<IDXGIDevice> dxgi_device;
	ComPtr<IDXGIAdapter> adapter;
	DXGI_ADAPTER_DESC desc;
	if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) ||
	    FAILED(dxgi_device->GetAdapter(&adapter)) ||
	    FAILED(adapter->GetDesc(&desc)))
		return false;
	*luid = desc.AdapterLuid;
	return true;
}

bool Bridge::Init(ID3D11Device *src, ID3D11Device *dst, UINT width, UINT height,
		  DXGI_FORMAT format, CopyMode first, bool only)
{
	src_ = src;
	dst_ = dst;
	src_context_ = ImmediateContext(src);
	dst_context_ = ImmediateContext(dst);

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	/* a frame and a target like the real ones, to prove the mode end to
	 * end before relying on it */
	ComPtr<ID3D11Texture2D> frame;
	ComPtr<ID3D11Texture2D> target;
	if (FAILED(src->CreateTexture2D(&desc, nullptr, &frame)) ||
	    FAILED(dst->CreateTexture2D(&desc, nullptr, &target)))
		return false;

	for (int m = (int)first; m <= (int)CopyMode::kStaging; m++) {
		ReleaseResources();
		mode_ = (CopyMode)m;
		if (SUCCEEDED(Prepare(desc, mode_)) &&
		    SUCCEEDED(CopyOnce(frame.Get(), target.Get())) &&
		    SUCCEEDED(WaitDestination()))
			return true;
		if (only)
			break;
	}
	ReleaseResources();
	mode_ = CopyMode::kNone;
	return false;
}

void Bridge::ReleaseResources()
{
	src_shared_.Reset();
	dst_shared_.Reset();
	src_mutex_.Reset();
	dst_mutex_.Reset();
	staging_.Reset();
	dst_done_.Reset();
	dst_pending_ = false;
	width_ = height_ = 0;
	format_ = DXGI_FORMAT_UNKNOWN;
}

HRESULT Bridge::Prepare(const D3D11_TEXTURE2D_DESC &frame_desc, CopyMode mode)
{
	HRESULT hr;
	D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
	if (FAILED(hr = dst_->CreateQuery(&query, &dst_done_)))
		return hr;

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = frame_desc.Width;
	desc.Height = frame_desc.Height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = frame_desc.Format;
	desc.SampleDesc.Count = 1;

	if (mode == CopyMode::kStaging) {
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		hr = src_->CreateTexture2D(&desc, nullptr, &staging_);
	} else if (mode == CopyMode::kSharedTexture) {
		LUID a, b;
		if (!DeviceLuid(src_.Get(), &a) ||
		    !DeviceLuid(dst_.Get(), &b) || !SameLuid(a, b))
			return E_NOTIMPL;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE |
				 D3D11_BIND_RENDER_TARGET;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
				 D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
		hr = src_->CreateTexture2D(&desc, nullptr, &src_shared_);
	} else {
		return E_INVALIDARG;
	}
	if (FAILED(hr))
		return hr;

	if (src_shared_) {
		ComPtr<IDXGIResource1> resource;
		HANDLE handle = nullptr;
		if (FAILED(hr = src_shared_.As(&resource)) ||
		    FAILED(hr = resource->CreateSharedHandle(
				   nullptr,
				   DXGI_SHARED_RESOURCE_READ |
					   DXGI_SHARED_RESOURCE_WRITE,
				   nullptr, &handle)))
			return hr;
		ComPtr<ID3D11Device1> dst1;
		hr = dst_.As(&dst1);
		if (SUCCEEDED(hr))
			hr = dst1->OpenSharedResource1(
				handle, IID_PPV_ARGS(&dst_shared_));
		CloseHandle(handle);
		if (FAILED(hr))
			return hr;
		if (FAILED(hr = src_shared_.As(&src_mutex_)) ||
		    FAILED(hr = dst_shared_.As(&dst_mutex_)))
			return hr;
	}

	width_ = frame_desc.Width;
	height_ = frame_desc.Height;
	format_ = frame_desc.Format;
	return S_OK;
}

HRESULT Bridge::WaitQuery(ID3D11DeviceContext *context, ID3D11Query *query)
{
	/* a 1440p copy takes a few ms; a second means the GPU is gone */
	const ULONGLONG deadline = GetTickCount64() + 1000;
	for (;;) {
		BOOL done = FALSE;
		HRESULT hr = context->GetData(query, &done, sizeof(done), 0);
		if (hr == S_OK && done)
			return S_OK;
		if (FAILED(hr))
			return hr;
		if (GetTickCount64() > deadline)
			return DXGI_ERROR_WAIT_TIMEOUT;
		YieldProcessor();
		SwitchToThread();
	}
}

HRESULT Bridge::WaitDestination()
{
	if (!dst_pending_)
		return S_OK;
	HRESULT hr = WaitQuery(dst_context_.Get(), dst_done_.Get());
	dst_pending_ = false;
	return hr;
}

HRESULT Bridge::CopyOnce(ID3D11Texture2D *frame, ID3D11Texture2D *target)
{
	HRESULT hr;
	switch (mode_) {
	case CopyMode::kSharedTexture:
		/* key 0: the source may write; key 1: the destination may
		 * read. The mutex orders the two GPUs' work. AcquireSync's
		 * WAIT_TIMEOUT and WAIT_ABANDONED aren't FAILED() codes, so
		 * anything but S_OK is a failure, and the texture is made
		 * again on the next copy (its key may be stuck) */
		hr = src_mutex_->AcquireSync(0, 1000);
		if (hr != S_OK) {
			ReleaseResources();
			return FAILED(hr) ? hr : DXGI_ERROR_WAIT_TIMEOUT;
		}
		src_context_->CopyResource(src_shared_.Get(), frame);
		src_mutex_->ReleaseSync(1);
		hr = dst_mutex_->AcquireSync(1, 1000);
		if (hr != S_OK) {
			ReleaseResources();
			return FAILED(hr) ? hr : DXGI_ERROR_WAIT_TIMEOUT;
		}
		dst_context_->CopyResource(target, dst_shared_.Get());
		dst_mutex_->ReleaseSync(0);
		dst_context_->End(dst_done_.Get());
		dst_pending_ = true;
		return S_OK;

	case CopyMode::kStaging: {
		/* Map waits for the source's copy; UpdateSubresource takes the
		 * pixels before it returns */
		src_context_->CopyResource(staging_.Get(), frame);
		D3D11_MAPPED_SUBRESOURCE map;
		if (FAILED(hr = src_context_->Map(staging_.Get(), 0,
						  D3D11_MAP_READ, 0, &map)))
			return hr;
		dst_context_->UpdateSubresource(target, 0, nullptr, map.pData,
						map.RowPitch, 0);
		src_context_->Unmap(staging_.Get(), 0);
		dst_context_->End(dst_done_.Get());
		dst_pending_ = true;
		return S_OK;
	}

	default:
		return E_UNEXPECTED;
	}
}

HRESULT Bridge::Copy(ID3D11Texture2D *frame, ID3D11Texture2D *target)
{
	if (mode_ == CopyMode::kNone)
		return E_UNEXPECTED;

	D3D11_TEXTURE2D_DESC desc;
	frame->GetDesc(&desc);
	HRESULT hr = S_OK;
	if (desc.Width != width_ || desc.Height != height_ ||
	    desc.Format != format_) {
		/* a mode change or an HDR switch: same mode, new size; a mode
		 * that fails for it gives way to the next */
		for (;;) {
			WaitDestination();
			ReleaseResources();
			hr = Prepare(desc, mode_);
			if (SUCCEEDED(hr) || mode_ == CopyMode::kStaging)
				break;
			mode_ = (CopyMode)((int)mode_ + 1);
		}
		if (FAILED(hr))
			return hr;
	}
	return CopyOnce(frame, target);
}

} // namespace xadapter
// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs

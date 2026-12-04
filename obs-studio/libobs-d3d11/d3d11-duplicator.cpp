/******************************************************************************
    Copyright (C) 2023 by Lain Bailey <lain@obsproject.com>

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

#include "d3d11-subsystem.hpp"
#include <unordered_map>
// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
#include <util/platform.h>
#include <util/util.hpp>
// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs

static inline bool get_monitor(gs_device_t *device, int monitor_idx,
			       IDXGIOutput **dxgiOutput)
{
	HRESULT hr;

	hr = device->adapter->EnumOutputs(monitor_idx, dxgiOutput);
	if (FAILED(hr)) {
		if (hr == DXGI_ERROR_NOT_FOUND)
			return false;

		throw HRError("Failed to get output", hr);
	}

	return true;
}

void gs_duplicator::Start()
{
	ComPtr<IDXGIOutput5> output5;
	ComPtr<IDXGIOutput1> output1;
	ComPtr<IDXGIOutput> output;
	HRESULT hr;

	if (!get_monitor(device, idx, output.Assign()))
		throw "Invalid monitor index";

	// ASCENT_EDIT_START: frame provenance for follow-window capture
	/* a (re)started duplication has no new desktop image yet */
	last_present_qpc = 0;
	// ASCENT_EDIT_END: frame provenance for follow-window capture

	// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
	/* a restart starts over on the render device */
	bridge.reset();
	elsewhere.reset();
	bridge_failing = false;
	// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs

	hr = output->QueryInterface(IID_PPV_ARGS(output5.Assign()));
	hdr = false;
	sdr_white_nits = 80.f;
	if (SUCCEEDED(hr)) {
		constexpr DXGI_FORMAT supportedFormats[]{
			DXGI_FORMAT_R16G16B16A16_FLOAT,
			DXGI_FORMAT_B8G8R8A8_UNORM,
		};
		hr = output5->DuplicateOutput1(device->device, 0,
					       _countof(supportedFormats),
					       supportedFormats,
					       duplicator.Assign());
		// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
		if (hr == DXGI_ERROR_UNSUPPORTED &&
		    StartElsewhere(output, hr, supportedFormats,
				   _countof(supportedFormats)))
			hr = S_OK;
		// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
		if (FAILED(hr))
			throw HRError("Failed to DuplicateOutput1", hr);
		DXGI_OUTPUT_DESC desc;
		if (SUCCEEDED(output->GetDesc(&desc))) {
			gs_monitor_color_info info =
				device->GetMonitorColorInfo(desc.Monitor);
			hdr = info.hdr;
			// ASCENT_EDIT_START: SDR output of an HDR (scRGB) desktop capture
			if (info.sdr_white_nits)
				sdr_white_nits = (float)info.sdr_white_nits;
			// ASCENT_EDIT_END: SDR output of an HDR (scRGB) desktop capture
		}
	} else {
		hr = output->QueryInterface(IID_PPV_ARGS(output1.Assign()));
		if (FAILED(hr))
			throw HRError("Failed to query IDXGIOutput1", hr);

		hr = output1->DuplicateOutput(device->device,
					      duplicator.Assign());
		// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
		constexpr DXGI_FORMAT bgra[]{DXGI_FORMAT_B8G8R8A8_UNORM};
		if (hr == DXGI_ERROR_UNSUPPORTED &&
		    StartElsewhere(output, hr, bgra, _countof(bgra)))
			hr = S_OK;
		// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
		if (FAILED(hr))
			throw HRError("Failed to DuplicateOutput", hr);
	}
}

// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
/* Windows refused to duplicate |output| on the render device
 * (DXGI_ERROR_UNSUPPORTED): on a hybrid-GPU PC the recorder's device is on the
 * fast GPU, while the desktop belongs to the GPU driving the monitor
 * (Microsoft KB 3019314). Duplicate on a device of its own, on the GPU Windows
 * says drives the monitor, and copy each frame to the render device. Keeps
 * DXGI capture: the WGC fallback (win-capture) hides the pointer in fullscreen
 * games. False (and the refusal stands) when no device may duplicate it or
 * no copy works. */
bool gs_duplicator::StartElsewhere(IDXGIOutput *output, HRESULT refused,
				   const DXGI_FORMAT *formats,
				   UINT format_count)
{
	DXGI_OUTPUT_DESC desc = {};
	output->GetDesc(&desc);
	BPtr<char> name;
	os_wcs_to_utf8_ptr(desc.DeviceName, 0, &name);

	auto second = std::make_unique<xadapter::Duplication>();
	HRESULT hr = xadapter::DuplicateOnOwnDevice(output, formats,
						    format_count, second.get());
	if (FAILED(hr)) {
		blog(LOG_WARNING,
		     "gs_duplicator: %s refused on the render device "
		     "(%08lX), and a second device couldn't duplicate it "
		     "either (%s)",
		     name.Get(), (unsigned long)refused,
		     second->attempts.c_str());
		return false;
	}

	/* the copy: proven with one test frame the size of the monitor.
	 * ASCENT_DUPLICATOR_COPY=cpu starts at the CPU copy, the mode two GPUs
	 * get, so a test on one GPU can run it */
	char forced[8] = "";
	GetEnvironmentVariableA("ASCENT_DUPLICATOR_COPY", forced,
				sizeof(forced));
	const xadapter::CopyMode first =
		strcmp(forced, "cpu") == 0 ? xadapter::CopyMode::kStaging
					   : xadapter::CopyMode::kSharedTexture;
	auto copy = std::make_unique<xadapter::Bridge>();
	const LONG width =
		desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
	const LONG height =
		desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
	if (!copy->Init(second->device.Get(), device->device.Get(),
			(UINT)(width > 0 ? width : 1),
			(UINT)(height > 0 ? height : 1),
			DXGI_FORMAT_B8G8R8A8_UNORM, first)) {
		blog(LOG_WARNING,
		     "gs_duplicator: %s refused on the render device "
		     "(%08lX); a second device duplicates it, but no copy to "
		     "the render device works",
		     name.Get(), (unsigned long)refused);
		return false;
	}

	BPtr<char> adapter;
	os_wcs_to_utf8_ptr(second->adapter_name.c_str(), 0, &adapter);
	blog(LOG_INFO,
	     "gs_duplicator: %s refused on the render device (%08lX): "
	     "duplicating it on a second device on %s, copy: %s",
	     name.Get(), (unsigned long)refused, adapter.Get(),
	     xadapter::CopyModeName(copy->mode()));

	duplicator = second->duplication.Get();
	elsewhere = std::move(second);
	bridge = std::move(copy);
	return true;
}
// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs

gs_duplicator::gs_duplicator(gs_device_t *device_, int monitor_idx)
	: gs_obj(device_, gs_type::gs_duplicator),
	  texture(nullptr),
	  idx(monitor_idx),
	  refs(1),
	  updated(false)
{
	Start();
}

gs_duplicator::~gs_duplicator()
{
	delete texture;
}

extern "C" {

EXPORT bool device_get_duplicator_monitor_info(gs_device_t *device,
					       int monitor_idx,
					       struct gs_monitor_info *info)
{
	DXGI_OUTPUT_DESC desc;
	HRESULT hr;

	try {
		ComPtr<IDXGIOutput> output;

		if (!get_monitor(device, monitor_idx, output.Assign()))
			return false;

		hr = output->GetDesc(&desc);
		if (FAILED(hr))
			throw HRError("GetDesc failed", hr);

	} catch (const HRError &error) {
		blog(LOG_ERROR,
		     "device_get_duplicator_monitor_info: "
		     "%s (%08lX)",
		     error.str, error.hr);
		return false;
	}

	switch (desc.Rotation) {
	case DXGI_MODE_ROTATION_UNSPECIFIED:
	case DXGI_MODE_ROTATION_IDENTITY:
		info->rotation_degrees = 0;
		break;

	case DXGI_MODE_ROTATION_ROTATE90:
		info->rotation_degrees = 90;
		break;

	case DXGI_MODE_ROTATION_ROTATE180:
		info->rotation_degrees = 180;
		break;

	case DXGI_MODE_ROTATION_ROTATE270:
		info->rotation_degrees = 270;
		break;
	}

	info->x = desc.DesktopCoordinates.left;
	info->y = desc.DesktopCoordinates.top;
	info->cx = desc.DesktopCoordinates.right - info->x;
	info->cy = desc.DesktopCoordinates.bottom - info->y;
	info->handle = (uint32_t)(uintptr_t)desc.Monitor;

	return true;
}

EXPORT int device_duplicator_get_monitor_index(gs_device_t *device,
					       void *monitor)
{
	const HMONITOR handle = (HMONITOR)monitor;

	int index = -1;

	UINT output = 0;
	while (index == -1) {
		IDXGIOutput *pOutput;
		const HRESULT hr =
			device->adapter->EnumOutputs(output, &pOutput);
		if (hr == DXGI_ERROR_NOT_FOUND)
			break;

		if (SUCCEEDED(hr)) {
			DXGI_OUTPUT_DESC desc;
			if (SUCCEEDED(pOutput->GetDesc(&desc))) {
				if (desc.Monitor == handle)
					index = output;
			} else {
				blog(LOG_ERROR,
				     "device_duplicator_get_monitor_index: "
				     "Failed to get desc (%08lX)",
				     hr);
			}

			pOutput->Release();
		} else if (hr == DXGI_ERROR_NOT_FOUND) {
			blog(LOG_ERROR,
			     "device_duplicator_get_monitor_index: "
			     "Failed to get output (%08lX)",
			     hr);
		}

		++output;
	}

	return index;
}

static std::unordered_map<int, gs_duplicator *> instances;
// ASCENT_EDIT_START: DXGI refusal reported to monitor capture
/* why the last device_duplicator_create call returned NULL (S_OK when it
 * didn't); read on the graphics thread right after the call */
static HRESULT last_create_hr = S_OK;
// ASCENT_EDIT_END: DXGI refusal reported to monitor capture

void reset_duplicators(void)
{
	for (std::pair<const int, gs_duplicator *> &pair : instances) {
		pair.second->updated = false;
	}
}

EXPORT gs_duplicator_t *device_duplicator_create(gs_device_t *device,
						 int monitor_idx)
{
	gs_duplicator *duplicator = nullptr;

	// ASCENT_EDIT_START: DXGI refusal reported to monitor capture
	last_create_hr = S_OK;
	// ASCENT_EDIT_END: DXGI refusal reported to monitor capture

	const auto it = instances.find(monitor_idx);
	if (it != instances.end()) {
		duplicator = it->second;
		duplicator->refs++;
		return duplicator;
	}

	try {
		duplicator = new gs_duplicator(device, monitor_idx);
		instances[monitor_idx] = duplicator;

	} catch (const char *error) {
		blog(LOG_ERROR, "device_duplicator_create: %s", error);
		// ASCENT_EDIT_START: DXGI refusal reported to monitor capture
		last_create_hr = E_FAIL;
		// ASCENT_EDIT_END: DXGI refusal reported to monitor capture
		return nullptr;

	} catch (const HRError &error) {
		blog(LOG_ERROR, "device_duplicator_create: %s (%08lX)",
		     error.str, error.hr);
		// ASCENT_EDIT_START: DXGI refusal reported to monitor capture
		last_create_hr = error.hr;
		// ASCENT_EDIT_END: DXGI refusal reported to monitor capture
		return nullptr;
	}

	return duplicator;
}

EXPORT void gs_duplicator_destroy(gs_duplicator_t *duplicator)
{
	if (--duplicator->refs == 0) {
		instances.erase(duplicator->idx);
		delete duplicator;
	}
}

// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
/* true when |d->texture| holds the frame */
static inline bool copy_texture(gs_duplicator_t *d, ID3D11Texture2D *tex)
// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
{
	D3D11_TEXTURE2D_DESC desc;
	tex->GetDesc(&desc);
	const gs_color_format format = ConvertDXGITextureFormat(desc.Format);
	const gs_color_format general_format = gs_generalize_format(format);

	if (!d->texture || (d->texture->width != desc.Width) ||
	    (d->texture->height != desc.Height) ||
	    (d->texture->format != general_format)) {

		delete d->texture;
		d->texture = (gs_texture_2d *)gs_texture_create(
			desc.Width, desc.Height, general_format, 1, nullptr, 0);
		d->color_space = d->hdr ? GS_CS_709_SCRGB
					: ((desc.Format ==
					    DXGI_FORMAT_R16G16B16A16_FLOAT)
						   ? GS_CS_SRGB_16F
						   : GS_CS_SRGB);
	}

	// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
	if (!d->texture)
		return false;
	if (d->bridge) {
		/* the frame is on the second device: copy it across */
		const HRESULT hr =
			d->bridge->Copy(tex, d->texture->texture.Get());
		d->bridge_failing = FAILED(hr);
		if (FAILED(hr))
			blog(LOG_ERROR,
			     "gs_duplicator_update_frame: copy from the second "
			     "device failed (%08lX), restarting the duplication",
			     (unsigned long)hr);
		return SUCCEEDED(hr);
	}
	d->device->context->CopyResource(d->texture->texture, tex);
	return true;
	// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
}

EXPORT bool gs_duplicator_update_frame(gs_duplicator_t *d)
{
	DXGI_OUTDUPL_FRAME_INFO info;
	ComPtr<ID3D11Texture2D> tex;
	ComPtr<IDXGIResource> res;
	HRESULT hr;

	if (!d->duplicator) {
		return false;
	}
	if (d->updated) {
		return true;
	}

	hr = d->duplicator->AcquireNextFrame(0, &info, res.Assign());
	if (hr == DXGI_ERROR_ACCESS_LOST) {
		return false;

	} else if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
		return true;

	} else if (FAILED(hr)) {
		blog(LOG_ERROR,
		     "gs_duplicator_update_frame: Failed to update "
		     "frame (%08lX)",
		     hr);
		// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
		/* the second device may be lost (DXGI_ERROR_DEVICE_REMOVED)
		 * while the render device is fine, and OBS only rebuilds the
		 * render device: restart the duplication */
		if (d->elsewhere)
			return false;
		// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
		return true;
	}

	hr = res->QueryInterface(__uuidof(ID3D11Texture2D),
				 (void **)tex.Assign());
	if (FAILED(hr)) {
		blog(LOG_ERROR,
		     "gs_duplicator_update_frame: Failed to query "
		     "ID3D11Texture2D (%08lX)",
		     hr);
		d->duplicator->ReleaseFrame();
		return true;
	}

	// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
	/* across devices a copy costs a few ms, so a pointer-only update
	 * (same desktop image) keeps the image already copied */
	const bool pointer_only = d->bridge && d->texture &&
				  info.LastPresentTime.QuadPart == 0;
	const bool copied = !pointer_only && copy_texture(d, tex);
	d->duplicator->ReleaseFrame();
	/* a copy from the second device that failed (its device lost, a
	 * stuck mutex) restarts the duplication, like a lost one */
	if (d->bridge_failing)
		return false;
	// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs
	d->updated = true;
	// ASCENT_EDIT_START: frame provenance for follow-window capture
	/* LastPresentTime is 0 when only the pointer moved: the copied image
	 * is then the same desktop image as before, not a new one */
	if (info.LastPresentTime.QuadPart != 0 && copied) {
		d->frame_generation++;
		d->last_present_qpc = info.LastPresentTime.QuadPart;
	}
	// ASCENT_EDIT_END: frame provenance for follow-window capture
	return true;
}

// ASCENT_EDIT_START: frame provenance for follow-window capture
EXPORT bool gs_duplicator_get_frame_info(gs_duplicator_t *duplicator,
					 uint64_t *generation,
					 int64_t *last_present_qpc)
{
	*generation = duplicator->frame_generation;
	*last_present_qpc = duplicator->last_present_qpc;
	return duplicator->texture != nullptr;
}
// ASCENT_EDIT_END: frame provenance for follow-window capture

// ASCENT_EDIT_START: DXGI refusal reported to monitor capture
EXPORT long device_duplicator_get_create_error(gs_device_t *device)
{
	UNUSED_PARAMETER(device);
	return last_create_hr;
}
// ASCENT_EDIT_END: DXGI refusal reported to monitor capture

EXPORT gs_texture_t *gs_duplicator_get_texture(gs_duplicator_t *duplicator)
{
	return duplicator->texture;
}

EXPORT enum gs_color_space
gs_duplicator_get_color_space(gs_duplicator_t *duplicator)
{
	return duplicator->color_space;
}

EXPORT float gs_duplicator_get_sdr_white_level(gs_duplicator_t *duplicator)
{
	return duplicator->sdr_white_nits;
}
}

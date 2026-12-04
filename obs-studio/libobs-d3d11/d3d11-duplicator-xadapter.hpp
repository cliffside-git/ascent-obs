/******************************************************************************
    Copyright (C) 2026 by Ascent

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

// ASCENT_EDIT_START: second duplication device on hybrid-GPU PCs
/* Desktop duplication on a device of its own, for when Windows refuses to
 * duplicate an output on the render device with DXGI_ERROR_UNSUPPORTED.
 *
 * That happens on hybrid-GPU PCs (Microsoft KB 3019314): the recorder asks for
 * the fast GPU (NvOptimusEnablement / AmdPowerXpressRequestHighPerformance),
 * so DXGI lists the monitors under that GPU in this process, but the desktop
 * belongs to the other GPU and Windows only duplicates it there. Duplicating
 * on a device on the GPU that drives the monitor, and moving each frame to
 * the render device, keeps DXGI capture (and the pointer, which WGC capture
 * hides in fullscreen games).
 *
 * Plain D3D11/DXGI, no libobs types, so tests can build it on its own. */

#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <string>

namespace xadapter {

using Microsoft::WRL::ComPtr;

/* how a frame gets from the duplication device to the render device */
enum class CopyMode {
	kNone,
	/* both devices on one GPU: a shared texture (NT handle + keyed mutex) */
	kSharedTexture,
	/* any two devices, two GPUs included: read back through the CPU and
	 * upload. (A D3D11 cross-adapter row-major texture would skip the CPU,
	 * but CreateTexture2D1 refuses one with E_INVALIDARG on an RX 9070 XT
	 * and a Ryzen iGPU alike, so there is no such mode.) */
	kStaging,
};

const char *CopyModeName(CopyMode mode);

struct Duplication {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<IDXGIOutputDuplication> duplication;
	LUID luid = {};
	std::wstring adapter_name;
	/* why the attempt on each adapter failed, for the log */
	std::string attempts;
};

/* Duplicates |output| (as the render device's adapter lists it) on a new
 * device, trying first the adapter Windows says drives the monitor
 * (QueryDisplayConfig), then the others in DXGI's power-saving order. On
 * each adapter it uses that adapter's own output for the monitor if it lists
 * one, else |output|. Returns S_OK and fills |out|, or the last failure. */
HRESULT DuplicateOnOwnDevice(IDXGIOutput *output, const DXGI_FORMAT *formats,
			     UINT format_count, Duplication *out);

/* the LUID of the adapter that drives the monitor named |gdi_name|
 * (\\.\DISPLAYn), as the display configuration has it */
bool OwningAdapterLuid(const wchar_t *gdi_name, LUID *luid);

/* Copies frames from |src|'s device to |dst|'s. Not thread safe: use it on
 * the thread that owns both immediate contexts. */
class Bridge {
public:
	/* Picks the first copy mode, from |first| on, that works for a
	 * |width| x |height| |format| frame (it creates the resources and copies
	 * one frame). |only| keeps it to |first|. */
	bool Init(ID3D11Device *src, ID3D11Device *dst, UINT width, UINT height,
		  DXGI_FORMAT format, CopyMode first = CopyMode::kSharedTexture,
		  bool only = false);

	/* Copies |frame| (on the source device) into |target| (on the
	 * destination device, same size and a format CopyResource accepts).
	 * Recreates its resources when the frame's size or format changes,
	 * dropping to a later mode if the current one stops working. */
	HRESULT Copy(ID3D11Texture2D *frame, ID3D11Texture2D *target);

	/* waits until the destination device has finished the last copy */
	HRESULT WaitDestination();

	CopyMode mode() const { return mode_; }

private:
	HRESULT Prepare(const D3D11_TEXTURE2D_DESC &desc, CopyMode mode);
	HRESULT CopyOnce(ID3D11Texture2D *frame, ID3D11Texture2D *target);
	void ReleaseResources();
	HRESULT WaitQuery(ID3D11DeviceContext *context, ID3D11Query *query);

	ComPtr<ID3D11Device> src_;
	ComPtr<ID3D11DeviceContext> src_context_;
	ComPtr<ID3D11Device> dst_;
	ComPtr<ID3D11DeviceContext> dst_context_;
	CopyMode mode_ = CopyMode::kNone;

	UINT width_ = 0;
	UINT height_ = 0;
	DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;

	/* kSharedTexture */
	ComPtr<ID3D11Texture2D> src_shared_;
	ComPtr<ID3D11Texture2D> dst_shared_;
	ComPtr<IDXGIKeyedMutex> src_mutex_;
	ComPtr<IDXGIKeyedMutex> dst_mutex_;
	/* kStaging */
	ComPtr<ID3D11Texture2D> staging_;
	/* marks the destination's last copy done */
	ComPtr<ID3D11Query> dst_done_;
	bool dst_pending_ = false;
};

} // namespace xadapter
// ASCENT_EDIT_END: second duplication device on hybrid-GPU PCs

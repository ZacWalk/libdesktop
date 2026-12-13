// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Direct3D 11 rendering backend. Chooses the device and decides whether the GPU is worth
// drawing with, and implements GPU-accelerated texture rendering and texture recycling, shader
// management, and hardware video decoding support.

#include "libdesktop/render.h"

#include "libdesktop/platform/win32.h"
#include "internal.h"
#include "libdesktop/core/geometry.h"
#include "../polygon.h"

#include <versionhelpers.h>

#include <numbers>

using namespace std::literals;

extern const unsigned char libdesktop_shader_audio_vis_ps[];
extern const std::size_t libdesktop_shader_audio_vis_ps_size;
extern const unsigned char libdesktop_shader_circle_ps[];
extern const std::size_t libdesktop_shader_circle_ps_size;
extern const unsigned char libdesktop_shader_font_ps[];
extern const std::size_t libdesktop_shader_font_ps_size;
extern const unsigned char libdesktop_shader_pano_ps[];
extern const std::size_t libdesktop_shader_pano_ps_size;
extern const unsigned char libdesktop_shader_polygon_ps[];
extern const std::size_t libdesktop_shader_polygon_ps_size;
extern const unsigned char libdesktop_shader_rgb_bicubic_ps[];
extern const std::size_t libdesktop_shader_rgb_bicubic_ps_size;
extern const unsigned char libdesktop_shader_rgb_plain_ps[];
extern const std::size_t libdesktop_shader_rgb_plain_ps_size;
extern const unsigned char libdesktop_shader_rgb_ps[];
extern const std::size_t libdesktop_shader_rgb_ps_size;
extern const unsigned char libdesktop_shader_solid_ps[];
extern const std::size_t libdesktop_shader_solid_ps_size;
extern const unsigned char libdesktop_shader_vs[];
extern const std::size_t libdesktop_shader_vs_size;
extern const unsigned char libdesktop_shader_yuv_bicubic_ps[];
extern const std::size_t libdesktop_shader_yuv_bicubic_ps_size;
extern const unsigned char libdesktop_shader_yuv_ps[];
extern const std::size_t libdesktop_shader_yuv_ps_size;
extern const unsigned char libdesktop_shader_yuv_hdr_bicubic_ps[];
extern const std::size_t libdesktop_shader_yuv_hdr_bicubic_ps_size;
extern const unsigned char libdesktop_shader_yuv_hdr_ps[];
extern const std::size_t libdesktop_shader_yuv_hdr_ps_size;

namespace
{
	struct embedded_shader
	{
		const unsigned char* bytes = nullptr;
		std::size_t length = 0;

		const unsigned char* data() const { return bytes; }
		std::size_t size() const { return length; }
	};
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

static bool should_animate()
{
	BOOL result;
	if (::SystemParametersInfo(SPI_GETCLIENTAREAANIMATION, 0, &result, 0))
	{
		return !!result;
	}
	return !GetSystemMetrics(SM_REMOTESESSION);
}

// Animation is a rendering capability, which animate_alpha and the rest consult through
// render::animations_enabled(). The CPU software backend cannot afford per-frame fades.
static void set_can_animate(const bool can_animate)
{
	render::enable_animations(can_animate);
}

// Whether a decoder may produce NV12 for this backend. Three things have to agree: the CPU
// renderer presents BGRA and would convert a planar surface straight back, a device may not
// sample NV12 at all, and render::yuv_textures_allowed is the latch a driver fault clears (see
// disable_yuv_textures), which the application keeps. It is not a preference - nothing offers it
// to the user. P010 is asked of the device separately, since sampling NV12 does not imply it.
static void set_yuv_textures(const bool enabled, const bool p010 = false)
{
	render::yuv_textures_enabled = enabled;
	render::p010_textures_enabled = enabled && p010;
}

static constexpr std::string_view to_string(const D3D_FEATURE_LEVEL fl)
{
	switch (fl)
	{
	case D3D_FEATURE_LEVEL_1_0_CORE: return "1.0.CORE";
	case D3D_FEATURE_LEVEL_9_1: return "9.1";
	case D3D_FEATURE_LEVEL_9_2: return "9.2";
	case D3D_FEATURE_LEVEL_9_3: return "9.3";
	case D3D_FEATURE_LEVEL_10_0: return "10.0";
	case D3D_FEATURE_LEVEL_10_1: return "10.1";
	case D3D_FEATURE_LEVEL_11_0: return "11.0";
	case D3D_FEATURE_LEVEL_11_1: return "11.1";
	case D3D_FEATURE_LEVEL_12_0: return "12.0";
	case D3D_FEATURE_LEVEL_12_1: return "12.1";
	default: break;
	}

	return "?";
}

// Largest texture edge the runtime accepts at a feature level. Exceeding it fails CreateTexture2D
// outright, so it is a hard clamp on the decode size rather than a tuning choice.
static constexpr int texture_dimension_limit(const D3D_FEATURE_LEVEL fl)
{
	if (fl >= D3D_FEATURE_LEVEL_11_0) return D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
	if (fl >= D3D_FEATURE_LEVEL_10_0) return 8192;
	return D3D_FL9_3_REQ_TEXTURE2D_U_OR_V_DIMENSION;
}

bool is_software_adapter(const uint32_t vendor_id, const uint32_t device_id, const uint32_t flags)
{
	constexpr uint32_t microsoft = 0x1414;
	constexpr uint32_t basic_render_driver = 0x8c;
	return (flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || (vendor_id == microsoft && device_id == basic_render_driver);
}

bool can_sample_texture_format(const UINT support)
{
	constexpr UINT needed = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
	return (support & needed) == needed;
}

// The four 16-bit fields of a driver version, as Windows shows it: 20.19.15.5171.
static std::string format_driver_version(const int64_t version)
{
	const auto v = static_cast<uint64_t>(version);
	return std::format("{}.{}.{}.{}", v >> 48, (v >> 32) & 0xffff, (v >> 16) & 0xffff, v & 0xffff);
}

uint64_t gpu_texture_memory(const uint64_t dedicated, const uint64_t shared, const bool unified_memory)
{
	return unified_memory || dedicated == 0 ? dedicated + shared : dedicated;
}

// An integrated part has no memory that is not local to it, which DXGI reports as a zero budget for
// the non-local segment group. Before Windows 10 the question cannot be asked, and the answer is no.
static bool is_unified_memory(IDXGIAdapter* const adapter)
{
	ComPtr<IDXGIAdapter3> adapter3;
	DXGI_QUERY_VIDEO_MEMORY_INFO non_local = {};

	return adapter && SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&adapter3))) &&
	       SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local)) &&
	       non_local.Budget == 0;
}

// Packed so a decode worker can read it without a lock. No adapter is given the zero LUID, so zero
// stands for none.
static std::atomic<uint64_t> g_render_adapter{0};

void publish_render_adapter(const LUID luid)
{
	g_render_adapter = static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32 | luid.LowPart;
}

LUID render_adapter()
{
	const auto packed = g_render_adapter.load();
	return {static_cast<DWORD>(packed & 0xffffffffu), static_cast<LONG>(static_cast<uint32_t>(packed >> 32))};
}

// Read by the decode worker that opens a video, and written by the UI thread as the device comes and goes.
static core::mutex g_render_device_mutex;
static ComPtr<ID3D11Device> g_render_device;

void publish_render_device(const ComPtr<ID3D11Device>& device)
{
	core::exclusive_lock lock(g_render_device_mutex);
	g_render_device = device;
}

ComPtr<ID3D11Device> render_device()
{
	core::exclusive_lock lock(g_render_device_mutex);
	return g_render_device;
}

static constexpr int64_t image_budget_floor_bytes = 64ll * 1024ll * 1024ll;

// A displayed image is one of several textures live at once (the compared image, its fade-out,
// thumbnails, the glyph atlas, map tiles), so it gets a fraction of the card rather than the lot.
int64_t calc_texture_budget(const uint64_t gpu_bytes, const int64_t total_phys)
{
	constexpr int64_t texture_ceiling = 128ll * 1024ll * 1024ll; // 32 megapixels, the historical fixed cap

	auto texture_bytes = texture_ceiling;
	if (gpu_bytes > 0) texture_bytes = std::min(texture_bytes, static_cast<int64_t>(gpu_bytes / 8));
	if (total_phys > 0) texture_bytes = std::min(texture_bytes, total_phys / 16);
	return std::max(image_budget_floor_bytes, texture_bytes);
}

// Publishes what one decoded image may cost. Both budgets only ever tighten the fixed ceilings the
// app shipped with, so a large machine behaves exactly as before and a small one refuses earlier
// instead of thrashing or failing the upload.
//
// gpu_bytes is 0 when there is no GPU to ask, which leaves system memory as the only constraint.
static void publish_image_budgets(const D3D_FEATURE_LEVEL fl, const uint64_t gpu_bytes)
{
	constexpr int64_t decode_ceiling = 2048ll * 1024ll * 1024ll;

	MEMORYSTATUSEX mem = {};
	mem.dwLength = sizeof(mem);
	const auto total_phys = GlobalMemoryStatusEx(&mem) ? static_cast<int64_t>(mem.ullTotalPhys) : 0;

	// Bounds the transient full-resolution frame a codec must materialise before anything can be
	// scaled down. Total rather than available memory, so the same file behaves the same way twice.
	auto decode_bytes = decode_ceiling;
	if (total_phys > 0) decode_bytes = std::min(decode_bytes, total_phys / 8);

	render::max_texture_dimension = texture_dimension_limit(fl);
	render::max_texture_bytes = calc_texture_budget(gpu_bytes, total_phys);
	render::max_decode_bytes = std::max(image_budget_floor_bytes, decode_bytes);

	core::log(__FUNCTION__,
	          std::format("image budget: {} px edge, texture {}, decode {}", render::max_texture_dimension,
	                      platform::format_size(core::file_size(render::max_texture_bytes)),
	                      platform::format_size(core::file_size(render::max_decode_bytes))));
}

void factories::reset_fonts()
{
	font_collection.Reset();
	font_renderers.clear();
}

bool factories::init(const bool use_gpu)
{
	render::scope_rendering_func rf(__FUNCTION__);

	const auto first_init = !dwrite;
	HRESULT hr = S_OK;

	// DirectWrite is the only hard requirement here: every backend, the CPU software one included,
	// rasterises text through it, so there is no rendering path left if it is missing. DXGI and WIC
	// are not needed to put a window on screen, so each degrades on its own rather than stopping the
	// app - the whole point of this function is that it either starts something or says why.
	if (!dwrite)
	{
		hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(dwrite),
		                         std::bit_cast<IUnknown**>(dwrite.GetAddressOf()));

		if (FAILED(hr))
		{
			core::log(__FUNCTION__, std::format("Failed to create IDWriteFactory {:x}", static_cast<uint32_t>(hr)));
			return false;
		}
	}

	{
		HRESULT dxgi_hr;
#ifdef _DEBUG
		// The DXGI debug layer ships in the optional "Graphics Tools" feature. Without it the call
		// fails with DXGI_ERROR_SDK_COMPONENT_MISSING, so fall back to a plain factory instead of
		// treating a missing developer component as a fatal startup error.
		dxgi_hr = CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, __uuidof(dxgi),
		                             std::bit_cast<void**>(dxgi.GetAddressOf()));

		if (FAILED(dxgi_hr))
		{
			core::log(__FUNCTION__, "DXGI debug layer unavailable - creating factory without it");
			dxgi_hr = CreateDXGIFactory1(__uuidof(dxgi), std::bit_cast<void**>(dxgi.GetAddressOf()));
		}
#else
		dxgi_hr = CreateDXGIFactory1(__uuidof(dxgi), std::bit_cast<void**>(dxgi.GetAddressOf()));
#endif

		if (FAILED(dxgi_hr))
		{
			// No DXGI means no swap chain, so the Direct3D path is unreachable anyway; the CPU
			// backend presents through GDI and never touches it.
			core::log(__FUNCTION__, std::format("Failed to create IDXGIFactory {:x} - using CPU software rendering",
			                                    static_cast<uint32_t>(dxgi_hr)));
			dxgi.Reset();
		}
	}

	if (!wic)
	{
		const auto wic_hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		                                     __uuidof(IWICImagingFactory), std::bit_cast<void**>(wic.GetAddressOf()));

		if (FAILED(wic_hr))
		{
			// WIC decodes shell thumbnails and clipboard bitmaps. Losing it costs those, not the window, so
			// callers test factories::wic instead of the app refusing to run.
			core::log(__FUNCTION__, std::format("Failed to create IWICImagingFactory {:x} - image decoding degraded",
			                                    static_cast<uint32_t>(wic_hr)));
			wic.Reset();
		}
	}

	set_can_animate(should_animate());
	// Earned below by a device that says it can sample NV12. Nothing before that point may hand a
	// planar surface to a texture.
	set_yuv_textures(false);

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;

	{
		// Video support lets the hardware decoder decode on this device, so its pictures reach the screen in
		// one copy (publish_render_device). A driver without it still renders: the device is made again
		// without, and the decoder gets a device of its own.
		uint32_t create_device_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

#ifdef _DEBUG
		create_device_flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

		constexpr D3D_FEATURE_LEVEL feature_levels_11_1[] = {
			D3D_FEATURE_LEVEL_11_1,
			D3D_FEATURE_LEVEL_11_0,
			D3D_FEATURE_LEVEL_10_1,
			D3D_FEATURE_LEVEL_10_0,
		};

		constexpr D3D_FEATURE_LEVEL feature_levels_11[] = {
			D3D_FEATURE_LEVEL_11_0,
			D3D_FEATURE_LEVEL_10_1,
			D3D_FEATURE_LEVEL_10_0,
		};

		constexpr auto driver_type = D3D_DRIVER_TYPE_HARDWARE;

		// Every hardware window presents through a flip-model swap chain, which Windows 7 does not
		// have. A device there could never reach the screen; it would only leave the fades and the
		// YUV gates set for a GPU while every window drew on the CPU.
		const auto can_present = IsWindows8OrGreater();

		if (use_gpu && dxgi && !can_present)
		{
			core::log(__FUNCTION__, "flip-model presentation needs Windows 8 or later");
		}

		// Without a DXGI factory there is nothing to create a swap chain from, so a device would
		// have no way to reach the screen.
		if (use_gpu && dxgi && can_present)
		{
			// Mark GPU rendering as active before creating the device so a crash during
			// device creation or subsequent rendering is attributed to the GPU on the next
			// launch (apply_gpu_crash_guard). A recovery session retains the marker until
			// clean shutdown; other software fallbacks clear it immediately.
			platform::set_crash_guard(platform::crash_guard::gpu_render, true);
			core::log(__FUNCTION__, "GPU rendering enabled - creating Direct3D 11 device");

			// Use the default adapter (nullptr) with D3D_DRIVER_TYPE_HARDWARE for the broadest
			// compatibility - the runtime selects the primary hardware device.
			hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11_1,
			                       std::size(feature_levels_11_1), D3D11_SDK_VERSION, &device, &feature_level,
			                       &context);

			if (hr == E_INVALIDARG)
			{
				core::log(__FUNCTION__, "D3D11CreateDevice failed with 11_1 - trying 11");
				hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11,
				                       std::size(feature_levels_11), D3D11_SDK_VERSION, &device, &feature_level,
				                       &context);
			}

			if (FAILED(hr) && (create_device_flags & D3D11_CREATE_DEVICE_DEBUG) != 0)
			{
				// The D3D11 debug layer is part of the optional "Graphics Tools" feature; a Debug
				// build must not silently drop to software rendering just because it is absent.
				core::log(__FUNCTION__, "D3D11 debug layer unavailable - retrying without it");
				create_device_flags &= ~static_cast<uint32_t>(D3D11_CREATE_DEVICE_DEBUG);

				hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11_1,
				                       std::size(feature_levels_11_1), D3D11_SDK_VERSION, &device, &feature_level,
				                       &context);

				if (hr == E_INVALIDARG)
				{
					hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11,
					                       std::size(feature_levels_11), D3D11_SDK_VERSION, &device, &feature_level,
					                       &context);
				}
			}

			if (FAILED(hr) && (create_device_flags & D3D11_CREATE_DEVICE_VIDEO_SUPPORT) != 0)
			{
				core::log(__FUNCTION__, "D3D11 device without video support - retrying without it");
				create_device_flags &= ~static_cast<uint32_t>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT);

				hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11_1,
				                       std::size(feature_levels_11_1), D3D11_SDK_VERSION, &device, &feature_level,
				                       &context);

				if (hr == E_INVALIDARG)
				{
					hr = D3D11CreateDevice(nullptr, driver_type, nullptr, create_device_flags, feature_levels_11,
					                       std::size(feature_levels_11), D3D11_SDK_VERSION, &device, &feature_level,
					                       &context);
				}
			}
		}

		if (FAILED(hr) || !use_gpu || !device || !context)
		{
			// Hardware Direct3D 11 is unavailable (or disabled). Rather than falling back to the
			// WARP software rasterizer, run with the CPU software rendering backend. Leave the
			// D3D/DXGI device objects null and mark software_mode; frames use software_draw_context.
			if (!platform::crash_guard_suppressed(platform::crash_guard::gpu_render))
			{
				platform::set_crash_guard(platform::crash_guard::gpu_render, false);
			}
			core::log(__FUNCTION__, "D3D11 hardware unavailable - using CPU software rendering");
			software_mode = true;
			set_can_animate(false);
			set_yuv_textures(false);
			device.Reset();
			context.Reset();
			hr = S_OK;
		}
	}

	if (SUCCEEDED(hr) && device)
	{
		// A device that cannot expose IDXGIDevice cannot drive a swap chain; treat that as
		// "no usable GPU" and run on the CPU backend rather than failing to start.
		if (FAILED(device.As(&dxgi_device)))
		{
			core::log(__FUNCTION__, "IDXGIDevice unavailable - using CPU software rendering");
			platform::set_crash_guard(platform::crash_guard::gpu_render, false);
			software_mode = true;
			set_can_animate(false);
			set_yuv_textures(false);
			dxgi_device.Reset();
			device.Reset();
			context.Reset();
		}
	}

	ComPtr<IDXGIAdapter1> adapter;
	DXGI_ADAPTER_DESC1 adapter_desc = {};
	auto has_adapter_desc = false;

	if (SUCCEEDED(hr) && device)
	{
		ComPtr<IDXGIAdapter> device_adapter;

		if (SUCCEEDED(dxgi_device->GetAdapter(&device_adapter)) && SUCCEEDED(device_adapter.As(&adapter)))
		{
			has_adapter_desc = SUCCEEDED(adapter->GetDesc1(&adapter_desc));
		}

		if (has_adapter_desc && is_software_adapter(adapter_desc.VendorId, adapter_desc.DeviceId, adapter_desc.Flags))
		{
			// What Windows hands out when no GPU driver is working: a virtual machine, a remote session
			// without a GPU, a fresh install. Drawing through it redraws the whole window on the CPU every
			// frame, where the CPU backend redraws only what changed and does not pay for fades.
			core::log(__FUNCTION__, std::format("{} is not a GPU - using CPU software rendering",
			                                    core::utf16_to_utf8(adapter_desc.Description)));
			platform::set_crash_guard(platform::crash_guard::gpu_render, false);
			software_mode = true;
			set_can_animate(false);
			set_yuv_textures(false);
			adapter.Reset();
			has_adapter_desc = false;
			dxgi_device.Reset();
			device.Reset();
			context.Reset();
		}
	}

	if (SUCCEEDED(hr) && device && adapter)
	{
		// Swap chains have to come from the factory that owns the device's adapter. A device created
		// on the default adapter is given a factory of its own, and presenting it through the one made
		// above is an error the DXGI debug layer reports.
		ComPtr<IDXGIFactory1> device_factory;

		if (SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&device_factory))))
		{
			dxgi = device_factory;
		}
	}

	if (SUCCEEDED(hr) && device)
	{
		ComPtr<IDXGIDevice1> dxgi_device1;

		if (SUCCEEDED(dxgi_device.As(&dxgi_device1)))
		{
			dxgi_device1->SetMaximumFrameLatency(1);
		}
	}

	if (SUCCEEDED(hr) && device)
	{
		const auto samples = [&device](const DXGI_FORMAT format)
		{
			UINT support = 0;
			return SUCCEEDED(device->CheckFormatSupport(format, &support)) && can_sample_texture_format(support);
		};

		supports_p010 = samples(DXGI_FORMAT_P010);
		supports_nv12 = samples(DXGI_FORMAT_NV12);

		core::log(__FUNCTION__, supports_p010 ? "     p010 supported" : "     p010 not-supported");
		core::log(__FUNCTION__, supports_nv12 ? "     nv12 supported" : "     nv12 not-supported");

		// render::yuv_textures_allowed is the durable record of a driver that already faulted uploading one of
		// these, not something the user chose.
		if (!render::yuv_textures_allowed)
		{
			core::log(__FUNCTION__, "     yuv textures disabled by a previous driver fault");
		}

		set_yuv_textures(supports_nv12 && render::yuv_textures_allowed, supports_p010);
	}

	if (SUCCEEDED(hr) && device)
	{
		d3d_device = device;
		d3d_context = context;
		d3d_feature_level = feature_level;
		publish_render_device(device);

		render::d3d_info = to_string(feature_level);

		uint64_t gpu_bytes = 0;

		if (has_adapter_desc)
		{
			const auto description = core::utf16_to_utf8(adapter_desc.Description);
			const auto gpu_id = std::format("{:x}|{:x}|{:x}|{:x}", adapter_desc.VendorId, adapter_desc.DeviceId,
			                                adapter_desc.SubSysId, adapter_desc.Revision);

			render::gpu_desc = description;
			render::gpu_id = gpu_id;
			publish_render_adapter(adapter_desc.AdapterLuid);

			const auto unified = is_unified_memory(adapter.Get());
			gpu_bytes = gpu_texture_memory(adapter_desc.DedicatedVideoMemory, adapter_desc.SharedSystemMemory, unified);

			core::log(__FUNCTION__, "     "s + description);
			core::log(__FUNCTION__, "     "s + gpu_id);

			// Driver bugs are keyed by driver version, as Chromium's and Firefox's lists key them, so a
			// report needs it. A WDDM 2.3 or later driver reports its package's version here; an older
			// one its Direct3D 9 user-mode driver's, which may differ.
			LARGE_INTEGER umd_version = {};
			if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd_version)))
			{
				core::log(__FUNCTION__, "     driver "s + format_driver_version(umd_version.QuadPart));
			}

			core::log(__FUNCTION__, "     DedicatedVideoMemory "s +
			                            platform::format_size(core::file_size(adapter_desc.DedicatedVideoMemory)));
			core::log(__FUNCTION__, "     DedicatedSystemMemory "s +
			                            platform::format_size(core::file_size(adapter_desc.DedicatedSystemMemory)));
			core::log(__FUNCTION__, "     SharedSystemMemory "s +
			                            platform::format_size(core::file_size(adapter_desc.SharedSystemMemory)));
			core::log(__FUNCTION__, unified ? "     unified memory" : "     memory of its own");
		}

		publish_image_budgets(feature_level, gpu_bytes);

		// An eighth of what one displayed image may cost: at the ceiling, the hundred or so thumbnails
		// a screen of the listing holds.
		texture_pool = std::make_unique<d3d11_texture_pool>(static_cast<size_t>(render::max_texture_bytes / 8));
	}

	if (SUCCEEDED(hr))
	{
		if (software_mode)
		{
			render::d3d_info = "software";
			publish_image_budgets(D3D_FEATURE_LEVEL_11_0, 0);
		}

		if (first_init) register_fonts();
	}

	return SUCCEEDED(hr);
}

bool factories::recover_gpu()
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	texture_pool.reset();
	if (d3d_context)
	{
		d3d_context->ClearState();
		d3d_context->Flush();
	}

	d3d_context.Reset();
	d3d_device.Reset();
	publish_render_device(nullptr);
	dxgi_device.Reset();
	dxgi.Reset();
	d3d_feature_level = D3D_FEATURE_LEVEL_1_0_CORE;
	software_mode = false;

	return init(true) && !software_mode && d3d_device != nullptr;
}

void factories::downgrade_to_software()
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (software_mode)
	{
		return;
	}

	core::log(__FUNCTION__, "Direct3D device lost or unable to present - switching to CPU software rendering");

	software_mode = true;
	set_can_animate(false);
	// The CPU canvas presents BGRA, so a planar surface decoded for the device that just went away
	// would only be converted straight back.
	set_yuv_textures(false);

	// Drop every reference to the lost device. Draw contexts must already have been
	// destroyed by the caller; anything still holding a device child simply keeps a dead
	// object alive until it is released. The pool's textures are children of that device.
	texture_pool.reset();

	if (d3d_context)
	{
		d3d_context->ClearState();
		d3d_context->Flush();
	}

	d3d_context.Reset();
	d3d_device.Reset();
	publish_render_device(nullptr);
	dxgi_device.Reset();
	d3d_feature_level = D3D_FEATURE_LEVEL_1_0_CORE;
	render::d3d_info = "software";
	publish_image_budgets(D3D_FEATURE_LEVEL_11_0, 0);
}

void factories::destroy()
{
	render::scope_rendering_func rf(__FUNCTION__);

	// Tear down DirectWrite in the correct order: release all font objects (faces, text
	// formats, collections) first, THEN detach the custom loaders, THEN release the factory.
	// Releasing the factory before the font objects (the previous order) relied on COM
	// reference counting to keep it alive and could leave the loaders attached while font
	// objects were still being freed.
	font_renderers.clear();
	font_collection.Reset();
	unregister_fonts();

	dxgi.Reset();
	dwrite.Reset();
	wic.Reset();
	texture_pool.reset();
	d3d_device.Reset();
	publish_render_device(nullptr);
	d3d_context.Reset();
	dxgi_device.Reset();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

struct float2
{
	float x;
	float y;
};

struct float4
{
	float x;
	float y;
	float z;
	float w;
};

struct vertex_2d
{
	float4 pos;
	float2 tex;
	float4 clr;
	float2 tex_size;
	// A gradient's end colour, for the polygon shader; zero for everything else.
	float4 clr2;

	vertex_2d() = default;

	vertex_2d(const float x, const float y, const core::color c) : tex()
	{
		pos.x = x;
		pos.y = y;
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
	}

	vertex_2d(const core::pointd loc, const core::color c) : tex()
	{
		pos.x = static_cast<float>(loc.X);
		pos.y = static_cast<float>(loc.Y);
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
	}

	vertex_2d(const float x, const float y, const float u, const float v, const float a)
	{
		pos.x = x;
		pos.y = y;
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = u;
		tex.y = v;
		clr.w = a;
		clr.x = 1.0f;
		clr.y = 1.0f;
		clr.z = 1.0f;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
	}

	vertex_2d(const core::pointd xy, const core::pointd uv, const core::color c)
	{
		pos.x = static_cast<float>(xy.X);
		pos.y = static_cast<float>(xy.Y);
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = static_cast<float>(uv.X);
		tex.y = static_cast<float>(uv.Y);
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
	}

	vertex_2d(const core::pointd xy, const core::pointd uv, const core::color c, const core::sizei tex_dims)
	{
		pos.x = static_cast<float>(xy.X);
		pos.y = static_cast<float>(xy.Y);
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = static_cast<float>(uv.X);
		tex.y = static_cast<float>(uv.Y);
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = static_cast<float>(tex_dims.cx);
		tex_size.y = static_cast<float>(tex_dims.cy);
		clr2 = {};
	}

	vertex_2d(const float x, const float y, const float u, const float v, const core::color c)
	{
		pos.x = x;
		pos.y = y;
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = u;
		tex.y = v;
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
	}

	vertex_2d(const float x, const float y, const float u, const float v, const core::color c,
	          const core::sizei tex_dims)
	{
		pos.x = x;
		pos.y = y;
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = u;
		tex.y = v;
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = static_cast<float>(tex_dims.cx);
		tex_size.y = static_cast<float>(tex_dims.cy);
		clr2 = {};
	}

	void set(const float x, const float y, const float u, const float v, const core::color c)
	{
		pos.x = x;
		pos.y = y;
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = u;
		tex.y = v;
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
	}

	void set(const core::pointd xy, const core::pointd uv, const core::color c)
	{
		pos.x = static_cast<float>(xy.X);
		pos.y = static_cast<float>(xy.Y);
		pos.z = 0.0f;
		pos.w = 0.0f;
		tex.x = static_cast<float>(uv.X);
		tex.y = static_cast<float>(uv.Y);
		clr.x = c.r;
		clr.y = c.g;
		clr.z = c.b;
		clr.w = c.a;
		tex_size.x = 0.0f;
		tex_size.y = 0.0f;
		clr2 = {};
	}
};

constexpr uint32_t vertex_stride = sizeof(vertex_2d);
constexpr uint32_t icon_texture_size = 512;

static_assert(std::is_trivial_v<vertex_2d>);

#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")

// vlc renderer
// https://github.com/videolan/vlc-unity/blob/master/Assets/PluginSource/RenderAPI_D3D11.cpp

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

class d3d11_draw_context_impl;

// A texture together with the shader-resource views it is sampled through. A view holds a
// reference to its own resource, so whatever carries a binding keeps that texture alive. That is
// what lets an atom refer to a texture without a raw pointer that could go stale, and why there
// is no separate view cache or keep-alive list anywhere in this backend. The views are shared,
// so the texture pool can see from their use count whether any scene still draws the texture.
struct texture_binding
{
	texture_views_ptr views;
	// The 3D cube an HDR picture's planes are drawn through; null for SDR. Held here, with the planes
	// it maps, so every atom drawing the picture keeps the cube alive too. Not shared with the views:
	// it describes the picture, not the texture, so a recycled texture does not carry it on.
	ComPtr<ID3D11ShaderResourceView> tone_map;

	// Identity for atom merging and redundant-bind filtering. Two textures cannot share a view,
	// and the binding holds the view, so this stays meaningful for as long as it is used.
	ID3D11ShaderResourceView* id() const { return views ? views->y.Get() : nullptr; }
	// The chroma plane; null for everything but NV12/P010.
	ID3D11ShaderResourceView* chroma() const { return views ? views->uv.Get() : nullptr; }
	explicit operator bool() const { return id() != nullptr; }
};

// Answers an empty binding on failure, which leaves the caller to retry.
static texture_binding make_texture_binding(ID3D11Device* device, ID3D11Texture2D* t, const core::pixel_format fmt)
{
	if (!device || !t) return {};

	texture_views views;
	D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
	srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	// Only the planar branch below uses this desc. A packed texture takes the null-desc branch and
	// gets a view over every level, which is what a mipped panorama needs - routing one through here
	// would give it a level-zero view and a GenerateMips that silently does nothing.
	srv.Texture2D.MipLevels = 1;
	srv.Texture2D.MostDetailedMip = 0;

	if (fmt == core::pixel_format::nv12 || fmt == core::pixel_format::p010)
	{
		const auto is_p010 = fmt == core::pixel_format::p010;
		srv.Format = is_p010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;

		if (FAILED(device->CreateShaderResourceView(t, &srv, &views.y)))
		{
			return {};
		}

		// Luma without chroma would sample the wrong image with no error path, so a partial
		// failure discards both.
		srv.Format = is_p010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;

		if (FAILED(device->CreateShaderResourceView(t, &srv, &views.uv)))
		{
			return {};
		}
	}
	else if (FAILED(device->CreateShaderResourceView(t, nullptr, &views.y)))
	{
		return {};
	}

	core::bump(render::gpu_perf.views_created, views.uv ? 2 : 1);

	texture_binding result;
	result.views = std::make_shared<const texture_views>(std::move(views));
	return result;
}

size_t d3d11_texture_pool::texture_bytes(const core::sizei dims, const core::pixel_format format)
{
	if (dims.cx <= 0 || dims.cy <= 0) return 0;

	const auto pixels = static_cast<size_t>(dims.cx) * static_cast<size_t>(dims.cy);

	switch (format)
	{
	case core::pixel_format::bgrx8:
	case core::pixel_format::bgra8: return pixels * 4;
	case core::pixel_format::rgbx16:
	case core::pixel_format::rgba16: return pixels * 8;
	case core::pixel_format::nv12: return pixels * 3 / 2;
	case core::pixel_format::p010: return pixels * 3;
	case core::pixel_format::none:
	default: break;
	}

	return 0;
}

void d3d11_texture_pool::give(entry e)
{
	core::assert_true(platform::is_ui_thread());

	const auto bytes = texture_bytes(e.dims, e.format);
	if (!e.texture || bytes == 0 || bytes > _budget / 8) return;

	while (!_entries.empty() && _bytes + bytes > _budget)
	{
		_bytes -= texture_bytes(_entries.front().dims, _entries.front().format);
		_entries.erase(_entries.begin());
	}

	_bytes += bytes;
	_entries.emplace_back(std::move(e));
}

d3d11_texture_pool::entry d3d11_texture_pool::take(const core::sizei dims, const core::pixel_format format)
{
	core::assert_true(platform::is_ui_thread());

	for (auto i = _entries.begin(); i != _entries.end(); ++i)
	{
		// A view held anywhere but here belongs to a scene a redraw can replay. Overwriting the texture
		// under it would show the new picture where the old one was drawn, until the next paint.
		if (i->dims == dims && i->format == format && (!i->views || i->views.use_count() == 1))
		{
			auto result = std::move(*i);
			_entries.erase(i);
			_bytes -= texture_bytes(dims, format);
			return result;
		}
	}

	return {};
}

void d3d11_texture_pool::clear()
{
	_entries.clear();
	_bytes = 0;
}

// Shared A8_UNORM glyph atlas for a Direct3D draw context. All font faces (dialog, title, code, icons, ...)
// pack into one texture so alternating text and icons in the same clip region merge into a single draw call.
struct d3d11_glyph_atlas
{
	ComPtr<ID3D11Texture2D> texture;
	uint32_t xy_tex = 0u;
	core::pointi next_location;
	// Height of the atlas row being filled: its tallest glyph so far.
	int row_height = 0;
	// Incremented each time the atlas texture is replaced or reset so per-face glyph coordinate caches drop
	// stale coordinates pointing into a retired texture.
	uint64_t generation = 0u;
	texture_binding binding;
	ID3D11Texture2D* binding_source = nullptr;

	void reset()
	{
		texture.Reset();
		binding = {};
		binding_source = nullptr;
		xy_tex = 0u;
		next_location = {};
		row_height = 0;
		++generation;
	}

	void create_a8_texture(const factories_ptr& f, const int xy)
	{
		render::scope_rendering_func rf(__FUNCTION__);

		if (f && f->d3d_device)
		{
			ComPtr<ID3D11Texture2D> t;

			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = xy;
			desc.Height = xy;
			desc.MipLevels = desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.CPUAccessFlags = 0;
			desc.MiscFlags = 0;

			const auto hr = f->d3d_device->CreateTexture2D(&desc, nullptr, &t);

			if (SUCCEEDED(hr))
			{
				texture = t;
				xy_tex = xy;
				next_location = {};
				row_height = 0;
				++generation;
				core::bump(render::gpu_perf.textures_created);
			}
		}
	}

	const texture_binding& atlas_binding(const factories_ptr& f)
	{
		if (!binding || binding_source != texture.Get())
		{
			binding = make_texture_binding(f ? f->d3d_device.Get() : nullptr, texture.Get(), core::pixel_format::none);
			binding_source = texture.Get();
		}

		return binding;
	}
};

class d3d11_text_renderer final : core::no_copy, public IDWriteTextRenderer
{
	factories_ptr _f;
	std::shared_ptr<d3d11_draw_context_impl> _canvas;
	std::shared_ptr<d3d11_glyph_atlas> _atlas;
	render::font_face _font_type = render::font_face::dialog;

	uint32_t _spacing = 0u;
	uint32_t _line_height = 0u;
	uint32_t _base_line_height = 0u;
	int _base_font_size = 0;
	uint64_t _atlas_generation = 0u;

	struct coords
	{
		uint32_t tx1, ty1, tx2, ty2;
		int x_offset;
	};

	core::hash_map<char32_t, uint16_t> _chars_to_glyphs;
	core::hash_map<uint64_t, coords> _coords;
	glyph_face_keys _glyph_keys;
	font_renderer_ptr _font;

	core::color _clr;
	std::vector<render::text_highlight_t> _highlights;

	coords find_glyph(uint16_t c, const DWRITE_GLYPH_RUN* glyph_run);

	std::atomic<int> _ref_count = 0;

public:
	d3d11_text_renderer() = default;
	~d3d11_text_renderer() = default;

	void reset(const std::shared_ptr<d3d11_draw_context_impl>& c, const factories_ptr& f,
	           std::shared_ptr<d3d11_glyph_atlas> atlas, render::font_face font_type, int base_font_size,
	           font_renderer_ptr fr);
	void reset();
	bool ensure_font();

	[[nodiscard]] font_renderer_ptr font() const { return _font; }

	void draw_text(std::string_view text, core::recti bounds, render::text_style style, core::color c, core::color bg,
	               int pad1);

	void draw_text(std::string_view text, std::span<const render::text_highlight_t> highlights, core::recti bounds,
	               render::text_style style, core::color clr, core::color bg, int pad1);

	void draw_text(const std::shared_ptr<text_layout_impl>& text, core::recti bounds, core::color clr, core::color bg,
	               int pad1);

	core::sizei measure_text(const std::string_view text, const core::sizei avail, const render::text_style style) const
	{
		render::scope_rendering_func rf(__FUNCTION__);
		if (!_font) return {};
		return _font->measure(text, style, avail.cx, avail.cy);
	}

	int line_height() const { return _line_height; }
	int base_line_height() const { return _base_line_height; }

	// ----- IUnknown -----

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
	{
		// IDWriteTextRenderer derives from IDWritePixelSnapping derives from IUnknown, so a single
		// static_cast yields a valid pointer for all three IIDs.
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) ||
		    riid == __uuidof(IDWriteTextRenderer))
		{
			*ppvObject = static_cast<IDWriteTextRenderer*>(this);
		}
		else
		{
			*ppvObject = nullptr;
			return E_NOINTERFACE;
		}

		AddRef();
		return S_OK;
	}

	ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++_ref_count); }

	ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(--_ref_count); }

	HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void* /*clientDrawingContext*/, BOOL* isDisabled) override
	{
		*isDisabled = FALSE;
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE GetCurrentTransform(void* /*clientDrawingContext*/, DWRITE_MATRIX* transform) override
	{
		*transform = {1, 0, 0, 1, 0, 0};
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void* clientDrawingContext, FLOAT* pixelsPerDip) override;

	HRESULT STDMETHODCALLTYPE DrawGlyphRun(void* clientDrawingContext, FLOAT baselineOriginX, FLOAT baselineOriginY,
	                                       DWRITE_MEASURING_MODE measuringMode, const DWRITE_GLYPH_RUN* glyphRun,
	                                       const DWRITE_GLYPH_RUN_DESCRIPTION* glyphRunDescription,
	                                       IUnknown* clientDrawingEffect) override;

	HRESULT STDMETHODCALLTYPE DrawUnderline(void* /*clientDrawingContext*/, FLOAT /*baselineOriginX*/,
	                                        FLOAT /*baselineOriginY*/, const DWRITE_UNDERLINE* /*underline*/,
	                                        IUnknown* /*clientDrawingEffect*/) override
	{
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DrawStrikethrough(void* /*clientDrawingContext*/, FLOAT /*baselineOriginX*/,
	                                            FLOAT /*baselineOriginY*/,
	                                            const DWRITE_STRIKETHROUGH* /*strikethrough*/,
	                                            IUnknown* /*clientDrawingEffect*/) override
	{
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DrawInlineObject(void* /*clientDrawingContext*/, FLOAT /*originX*/, FLOAT /*originY*/,
	                                           IDWriteInlineObject* /*inlineObject*/, BOOL /*isSideways*/,
	                                           BOOL /*isRightToLeft*/, IUnknown* /*clientDrawingEffect*/) override
	{
		return S_OK;
	}
};

class d3d11_texture final : public render::texture
{
public:
	factories_ptr _f;
	ComPtr<ID3D11Texture2D> _texture;
	// The staging copy a planar picture is written through, kept while the texture takes picture after
	// picture of one shape - a video's frames - and let go with it.
	ComPtr<ID3D11Texture2D> _staging;

	std::unique_ptr<render::surface_scaler> _scaler;
	// Cross-device video sharing, for a decoder on a D3D11 device of its own - one decoding on the render
	// device is copied straight out of its surface. A decoded frame is bridged through a keyed-mutex shared
	// texture. The shared texture, its render-device view, and both keyed mutexes are
	// created once (per dimension/format) and reused every frame - opening a shared handle
	// per frame is a heavyweight kernel operation and must not sit in the render loop.
	ComPtr<ID3D11Texture2D> _shared_texture;        // producer copy, on the video device
	ComPtr<ID3D11Texture2D> _shared_texture_render; // same resource opened on the render device
	ComPtr<IDXGIKeyedMutex> _shared_producer_mutex; // keyed mutex viewed from the video device
	ComPtr<IDXGIKeyedMutex> _shared_consumer_mutex; // keyed mutex viewed from the render device
	ComPtr<ID3D11Device> _shared_texture_device;    // decode device the producer copy belongs to
	core::sizei _shared_texture_dimensions;
	core::pixel_format _shared_texture_format = core::pixel_format::none;
	// A driver that refuses the cross-device bridge refuses it for as long as the device, extent and
	// format are the same, so the refusal is remembered against that key. Without it the kernel calls
	// and the log line below repeat on the UI thread once per frame for the rest of the session.
	ComPtr<ID3D11Device> _shared_texture_refused_device;
	core::sizei _shared_texture_refused_dimensions;
	core::pixel_format _shared_texture_refused_format = core::pixel_format::none;

	void free_scaler() { _scaler.reset(); }

	explicit d3d11_texture(const factories_ptr& f) : render::texture(render::resource_backend::d3d11), _f(f) {}

	~d3d11_texture() override
	{
		release_texture();
		free_scaler();
	}

	// Lets go of the texture: to the pool when it is the plain kind another texture of its shape can
	// be overwritten into, otherwise to nothing. Its views go with it, so a texture taken back out
	// costs neither a CreateTexture2D nor its views. Off the UI thread - the last reference to a
	// listing can fall there - it is simply released, because the pool belongs to the UI thread.
	void release_texture()
	{
		if (_texture && _poolable && _f && _f->texture_pool && platform::is_ui_thread())
		{
			auto views = _binding_source == _texture.Get() && _binding_format == _format ? _binding.views
			                                                                             : texture_views_ptr{};

			// Dropped first: a reference kept here would read as a scene still drawing the texture.
			_binding = {};
			_f->texture_pool->give({_dimensions, _format, std::move(_texture), std::move(views)});
		}

		_texture.Reset();
		_staging.Reset();
		_binding = {};
		_binding_source = nullptr;
		_binding_format = core::pixel_format::none;
		_poolable = false;
		_mipped = false;
	}

	// Drops the texture shared with a decode device of its own, which a picture decoded on the render device
	// does not need.
	void release_shared_chain()
	{
		_shared_texture.Reset();
		_shared_texture_render.Reset();
		_shared_producer_mutex.Reset();
		_shared_consumer_mutex.Reset();
		_shared_texture_device.Reset();
		_shared_texture_format = core::pixel_format::none;
	}

	bool is_valid() const override { return _texture != nullptr; }

	// Built on demand and rebuilt when the texture behind it is replaced. The binding holds the
	// texture it was built from, so that texture cannot be released while this comparison is
	// live and its address cannot be recycled by a different one - which is what makes a raw
	// pointer safe to compare here. A failed build leaves the binding empty and is retried.
	const texture_binding& binding()
	{
		if (!_binding || _binding_source != _texture.Get() || _binding_format != _format)
		{
			_binding = make_texture_binding(_f ? _f->d3d_device.Get() : nullptr, _texture.Get(), _format);
			_binding_source = _texture.Get();
			_binding_format = _format;
			if (_binding) _binding.tone_map = _tone_map_view;
		}

		return _binding;
	}

	// Takes the cube a picture's planes are drawn through, or drops it for an SDR picture. A clip's
	// frames share one cube, so the 3D texture is made when the clip's first frame arrives and not
	// again until the mapping changes.
	void tone_map(const core::tone_map_lut_ptr& lut);

	render::texture_update_result update(const render::video_frame_ptr& frame) override;
	render::texture_update_result update(const core::const_surface_ptr& surface) override;
	render::texture_update_result update_mipped(const core::const_surface_ptr& surface) override;
	render::texture_update_result update(core::sizei dims, core::pixel_format format, core::orientation orientation,
	                                     const uint8_t* pixels, size_t stride, size_t buffer_size) override;

	bool is_mipped() const noexcept { return _mipped; }
	// Upgrades a static 8-bit texture once on GPU to a full mipmap chain when drawn minified past 2x,
	// replacing multi-tap shader minification with a single hardware trilinear sample.
	bool ensure_mipped();

	friend class av_video_frames;

private:
	// Fills target, a texture of exactly dims and format, from a buffer upload_fits has accepted.
	HRESULT upload(ID3D11Texture2D* target, core::sizei dims, core::pixel_format format, const uint8_t* pixels,
	               size_t stride, bool streaming);

	texture_binding _binding;
	ID3D11Texture2D* _binding_source = nullptr;
	core::pixel_format _binding_format = core::pixel_format::none;
	ComPtr<ID3D11ShaderResourceView> _tone_map_view;
	core::tone_map_lut_ptr _tone_map_source;
	// The texture is the plain kind - one level, sampled only, exactly _dimensions in _format - that
	// the pool can hand to another texture. Video bridge and mipped textures are made otherwise.
	bool _poolable = false;
	bool _mipped = false;
	uint32_t _update_count = 0;
};

class d3d11_vertices;

struct scene_atom
{
	texture_binding tex;
	ID3D11PixelShader* shader = nullptr;

	core::pixel_format tex_format = core::pixel_format::none;
	render::texture_sampler sampler = render::texture_sampler::point;

	uint32_t start_vertex = 0;
	uint32_t vertex_count = 0;

	uint32_t start_index = 0;
	uint32_t index_count = 0;

	std::shared_ptr<d3d11_vertices> verts;

	core::color_space cs = core::color_space::rec601_limited;
	core::chroma_siting chroma = core::chroma_siting::center;
	std::shared_ptr<const render::texture_transform> transform;
	// Set only by the panorama draw, which binds its own shader, constant buffer and sampler. A fresh
	// one per draw, so the constants are re-uploaded each frame - thirty-two bytes, against a frame
	// that has just resampled or reprojected the whole viewport.
	std::shared_ptr<const render::panorama_params> pano;
	core::recti clip_bounds;
	core::recti bounds;
	bool has_clip = false;
	// Covers what is beneath it entirely: a YUV or opaque RGB picture drawn at full opacity. Drawn
	// with blending off, so the GPU does not read the target beneath a whole frame, every frame.
	bool opaque = false;
};

core_assert_movable(scene_atom);

using texture_d3d11_ptr = std::shared_ptr<d3d11_texture>;

class d3d11_vertices final : public render::vertices
{
public:
	std::shared_ptr<d3d11_draw_context_impl> _canvas;
	std::vector<scene_atom> _scene_atoms;

	ComPtr<ID3D11Buffer> _vertex_buffer;
	ComPtr<ID3D11Buffer> _index_buffer;
	// Bytes the buffers above hold. Either kind of update can follow the other, so each upload checks
	// its geometry fits and grows the buffer when it does not.
	uint32_t _vertex_capacity = 0;
	uint32_t _index_capacity = 0;

	// Kept between updates so a rectangle update allocates nothing once it has reached its size.
	std::vector<vertex_2d> _rect_vertices;
	std::vector<WORD> _rect_indexes;
	// Screen-pixel union of the uploaded geometry (empty when unbounded), used for partial-damage culling.
	core::recti _bounds;

	explicit d3d11_vertices(std::shared_ptr<d3d11_draw_context_impl> c) :
		render::vertices(render::resource_backend::d3d11), _canvas(std::move(c))
	{
	}

	void update_bars(std::span<const render::vertex_rect> bars) override;
	void update_rects(std::span<const render::vertex_rect> rects) override;
	void update_polygons(std::span<const render::vertex_polygon> polygons) override;

private:
	bool upload(const vertex_2d* vertices, uint32_t vertex_count, const WORD* indexes, uint32_t index_count);
};

class d3d11_draw_context_impl final : public std::enable_shared_from_this<d3d11_draw_context_impl>
{
public:
	core::recti _clip_bounds;
	std::vector<core::recti> _clip_stack;
	core::sizei _client_extent;

	factories_ptr _f;

	ComPtr<IDXGISwapChain> _swap_chain;

	ComPtr<ID3D11VertexShader> _vertex_shader;
	ComPtr<ID3D11PixelShader> _pixel_shader_solid;
	ComPtr<ID3D11InputLayout> _vertex_layout;
	ComPtr<ID3D11PixelShader> _pixel_shader_rgb;
	ComPtr<ID3D11PixelShader> _pixel_shader_rgb_plain;
	ComPtr<ID3D11PixelShader> _pixel_shader_rgb_bicubic;
	ComPtr<ID3D11PixelShader> _pixel_shader_font;
	ComPtr<ID3D11PixelShader> _pixel_shader_circle;
	ComPtr<ID3D11PixelShader> _pixel_shader_audio_vis;
	ComPtr<ID3D11PixelShader> _pixel_shader_yuv;
	ComPtr<ID3D11PixelShader> _pixel_shader_yuv_bicubic;
	ComPtr<ID3D11PixelShader> _pixel_shader_yuv_hdr;
	ComPtr<ID3D11PixelShader> _pixel_shader_yuv_hdr_bicubic;
	ComPtr<ID3D11PixelShader> _pixel_shader_pano;
	ComPtr<ID3D11PixelShader> _pixel_shader_polygon;
	ComPtr<ID3D11Buffer> _yuv_cbuffer;
	ComPtr<ID3D11Buffer> _texture_transform_cbuffer;
	ComPtr<ID3D11Buffer> _pano_cbuffer;
	ComPtr<ID3D11Buffer> _vertex_buffer;
	ComPtr<ID3D11Buffer> _index_buffer;
	ComPtr<ID3D11Buffer> _clear_vertex_buffer;
	ComPtr<ID3D11Buffer> _clear_index_buffer;
	std::array<core::recti, 2> _damage_rects{};
	int _damage_count = 0;
	// Bytes currently allocated in the dynamic buffers above; they are reused across frames and only
	// reallocated when a frame needs more room.
	uint32_t _vertex_buffer_capacity = 0;
	uint32_t _index_buffer_capacity = 0;
	ComPtr<ID3D11BlendState> _blend_state;
	// Blending off, for opaque atoms. At full alpha the straight-alpha blend above writes exactly the
	// source, so the two agree on every pixel; this one just does not read the target first.
	ComPtr<ID3D11BlendState> _blend_state_opaque;
	ComPtr<ID3D11RasterizerState> _rasterizer_state;
	ComPtr<ID3D11SamplerState> _sampler_point;
	ComPtr<ID3D11SamplerState> _sampler_bilinear;
	ComPtr<ID3D11SamplerState> _sampler_pano_clamp;
	ComPtr<ID3D11SamplerState> _sampler_pano_wrap;
	// Built once per back buffer, not once per frame. Dropped by release_back_buffer_references
	// before ResizeBuffers, which is the only thing that replaces the underlying surface.
	ComPtr<ID3D11RenderTargetView> _back_buffer_rtv;
	// Only for the video-memory gauge. Resolved once because QueryInterface per sample would cost
	// more than the reading is worth.
	ComPtr<IDXGIAdapter3> _vram_adapter;
	uint32_t _frames_until_vram_sample = 0;
	// The edit preview rebuilds an identical transform every paint. Holding the last one lets the
	// atom reuse it instead of allocating a 1KB curve per frame.
	std::shared_ptr<const render::texture_transform> _last_transform;

	bool _is_valid = false;
	int _base_font_size = 0;

	std::shared_ptr<d3d11_glyph_atlas> _glyph_atlas = std::make_shared<d3d11_glyph_atlas>();
	std::map<render::font_face, d3d11_text_renderer> _font;

	std::vector<vertex_2d> _vertex_buffer_staging;
	std::vector<WORD> _index_buffer_staging;
	double time_now = 0.0;

	std::vector<scene_atom> _scene_atoms;

	d3d11_draw_context_impl() = default;

	~d3d11_draw_context_impl() { destroy(); }

	void create(const factories_ptr& f, const ComPtr<IDXGISwapChain>& swap_chain, int base_font_size);

	void resize(core::sizei extent);
	void update_font_size(int base_font_size);
	void reset_damage(core::recti region)
	{
		_damage_count = 0;
		const auto clipped = region.is_empty() ? core::recti{} : region.intersection(core::recti(_client_extent));
		if (!clipped.is_empty() && clipped != core::recti(_client_extent))
		{
			_damage_rects[0] = clipped;
			_damage_count = 1;
		}
	}

	void reset_damage_rects(const std::span<const core::recti> rects)
	{
		_damage_count = 0;
		const core::recti client(_client_extent);
		for (const auto& r : rects)
		{
			if (r.is_empty()) continue;
			const auto clipped = r.intersection(client);
			if (clipped.is_empty()) continue;
			if (clipped == client)
			{
				_damage_count = 0;
				return;
			}
			if (_damage_count < static_cast<int>(_damage_rects.size()))
			{
				_damage_rects[_damage_count++] = clipped;
			}
			else
			{
				_damage_rects[0] = _damage_rects[0].make_union(clipped);
			}
		}
	}

	void build_index_and_vertex_buffers();
	void sample_video_memory();
	HRESULT draw_scene(const ComPtr<ID3D11DeviceContext>& context);

	core::sizei measure_string(std::string_view text, core::sizei size_avail, render::font_face, render::text_style);
	int line_height(render::font_face);

	bool is_valid() const { return _is_valid && _f->d3d_device && _f->d3d_context; }

	core::sizei client_extent() const { return _client_extent; }

	ID3D11PixelShader* calc_shader(bool is_bicubic, core::pixel_format tex_fmt, bool tone_mapped = false) const;

	void add_scene_atom(const texture_binding& tex, const ComPtr<ID3D11PixelShader>& ss, core::pixel_format tex_fmt,
	                    render::texture_sampler sampler, const vertex_2d* vertices, size_t vertex_count,
	                    const WORD* indexes, size_t index_count,
	                    core::color_space cs = core::color_space::rec601_limited,
	                    core::chroma_siting chroma = core::chroma_siting::center,
	                    std::shared_ptr<const render::texture_transform> transform = nullptr,
	                    std::shared_ptr<const render::panorama_params> pano = nullptr, bool opaque = false);
	void draw_texture(const texture_d3d11_ptr& t, const core::quadd& dst, core::recti src, core::color c,
	                  render::texture_sampler sampler);
	void draw_texture(const texture_d3d11_ptr& t, core::recti dst, core::recti src, core::color c,
	                  render::texture_sampler sampler, float radius);

	void destroy();
	core::recti begin_draw(core::sizei client_extent, int base_font_size, core::recti damage = {});
	void submit(const render::draw_list& list);
	render::present_result render(const render::draw_list& list);
	void release_back_buffer_references();

	void clear(core::color c);
	void draw_rounded_rect(core::recti bounds, core::color c, int radius);
	void draw_polygon(std::span<const core::pointd> outline, const render::polygon_style& style);
	// Stages a polygon's mesh - its fill and its border - as the atoms that draw it.
	void add_polygon_mesh(const render::polygon::mesh& mesh, const render::polygon_style& style);
	void draw_rect(core::recti bounds, core::color c);
	void draw_line(core::pointd a, core::pointd b, core::color c, double width = 1.0);
	void draw_polyline(std::span<const core::pointd> points, core::color c, double width = 1.0);
	void draw_ellipse(core::recti bounds, core::color c, double width = 1.0);
	void fill_ellipse(core::recti bounds, core::color c);
	void draw_text(std::string_view text, core::recti bounds, render::font_face font, render::text_style style,
	               core::color c, core::color bg, int pad1);
	void draw_text(std::string_view text, std::span<const render::text_highlight_t> highlights, core::recti bounds,
	               render::font_face font, render::text_style style, core::color clr, core::color bg, int pad1);
	void draw_text(const render::text_layout_ptr& tl, core::recti bounds, core::color clr, core::color bg, int pad1);
	void draw_border(core::recti inside, core::recti outside, core::color c_inside, core::color c_outside);
	void draw_texture(const render::texture_ptr& t, core::recti dst, float alpha, render::texture_sampler sampler);
	void draw_texture(const render::texture_ptr& t, core::recti dst, core::recti src, float alpha,
	                  render::texture_sampler sampler, float radius);
	void draw_texture(const render::texture_ptr& t, const core::quadd& dst, core::recti src, float alpha,
	                  render::texture_sampler sampler);
	void draw_texture(const render::texture_ptr& t, const core::quadd& dst, core::recti src, float alpha,
	                  render::texture_sampler sampler, const render::texture_transform& transform);
	bool draw_panorama(const render::texture_ptr& t, core::recti dst, const render::panorama_params& params,
	                   float alpha);
	void draw_vertices(const render::vertices_ptr& v);

	render::texture_ptr create_texture();
	render::vertices_ptr create_vertices();
	font_renderer_ptr find_font(render::font_face font);
	d3d11_text_renderer& text_renderer(render::font_face font);
	render::text_layout_ptr create_text_layout(render::font_face font);

	core::sizei measure_text(std::string_view text, render::font_face font, render::text_style style, int width,
	                         int height);
	int text_line_height(render::font_face type);
	int text_baseline(render::font_face type);

	core::recti clip_bounds() const;
	void clip_bounds(core::recti);
	void restore_clip();

private:
	friend class render_font_d3d11;
};

static constexpr DXGI_FORMAT to_format(const core::pixel_format format)
{
	switch (format)
	{
	case core::pixel_format::bgra8: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case core::pixel_format::nv12: return DXGI_FORMAT_NV12;
	case core::pixel_format::p010: return DXGI_FORMAT_P010;
	// Red first in memory, as the wide formats are; an opaque one's fourth channel is 65535 by contract.
	case core::pixel_format::rgbx16:
	case core::pixel_format::rgba16: return DXGI_FORMAT_R16G16B16A16_UNORM;
	case core::pixel_format::none:
	case core::pixel_format::bgrx8:
	default: break;
	}

	return DXGI_FORMAT_B8G8R8X8_UNORM;
}

void d3d11_draw_context_impl::destroy()
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	// A destroyed context must stop reporting itself as usable, otherwise the window layer
	// keeps presenting through it instead of recreating one.
	_is_valid = false;

	_scene_atoms.clear();
	_last_transform.reset();
	_font.clear();
	if (_glyph_atlas) _glyph_atlas->reset();
	_vertex_buffer_staging.clear();
	_index_buffer_staging.clear();

	_back_buffer_rtv.Reset();
	_vram_adapter.Reset();
	_swap_chain.Reset();
	_vertex_shader.Reset();
	_pixel_shader_solid.Reset();
	_vertex_layout.Reset();
	_pixel_shader_rgb.Reset();
	_pixel_shader_rgb_plain.Reset();
	_pixel_shader_rgb_bicubic.Reset();
	_pixel_shader_font.Reset();
	_pixel_shader_circle.Reset();
	_pixel_shader_audio_vis.Reset();
	_pixel_shader_yuv.Reset();
	_pixel_shader_yuv_bicubic.Reset();
	_pixel_shader_yuv_hdr.Reset();
	_pixel_shader_yuv_hdr_bicubic.Reset();
	_pixel_shader_pano.Reset();
	_pixel_shader_polygon.Reset();
	_yuv_cbuffer.Reset();
	_texture_transform_cbuffer.Reset();
	_pano_cbuffer.Reset();
	_vertex_buffer.Reset();
	_index_buffer.Reset();
	_clear_vertex_buffer.Reset();
	_clear_index_buffer.Reset();
	_vertex_buffer_capacity = 0;
	_index_buffer_capacity = 0;
	_blend_state.Reset();
	_blend_state_opaque.Reset();
	_rasterizer_state.Reset();
	_sampler_point.Reset();
	_sampler_bilinear.Reset();
	_sampler_pano_clamp.Reset();
	_sampler_pano_wrap.Reset();
}

void d3d11_draw_context_impl::update_font_size(const int base_font_size)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (_base_font_size != base_font_size || _font.empty())
	{
		_base_font_size = base_font_size;
		if (!_glyph_atlas) _glyph_atlas = std::make_shared<d3d11_glyph_atlas>();
		_glyph_atlas->reset();

		const auto c = shared_from_this();
		_font[render::font_face::code].reset(c, _f, _glyph_atlas, render::font_face::code, base_font_size,
		                                     _f->font_face(render::font_face::code, base_font_size));
		_font[render::font_face::dialog].reset(c, _f, _glyph_atlas, render::font_face::dialog, base_font_size,
		                                       _f->font_face(render::font_face::dialog, base_font_size));
		_font[render::font_face::title].reset(c, _f, _glyph_atlas, render::font_face::title, base_font_size,
		                                      _f->font_face(render::font_face::title, base_font_size));
		_font[render::font_face::mega].reset(c, _f, _glyph_atlas, render::font_face::mega, base_font_size,
		                                     _f->font_face(render::font_face::mega, base_font_size));
		_font[render::font_face::icons].reset(c, _f, _glyph_atlas, render::font_face::icons, base_font_size,
		                                      _f->font_face(render::font_face::icons, base_font_size));
		_font[render::font_face::small_icons].reset(c, _f, _glyph_atlas, render::font_face::small_icons, base_font_size,
		                                            _f->font_face(render::font_face::small_icons, base_font_size));
	}
}

void d3d11_draw_context_impl::create(const factories_ptr& f, const ComPtr<IDXGISwapChain>& swap_chain,
                                     const int base_font_size)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	_f = f;
	_back_buffer_rtv.Reset();
	_swap_chain = swap_chain;

	// Without a swap chain the context draws into an offscreen target its owner binds - what a test reads back.
	auto hr = f && f->d3d_device ? S_OK : E_FAIL;

	if (SUCCEEDED(hr))
	{
		core::log(__FUNCTION__,
		          std::format("draw context created - feature level {}", to_string(_f->d3d_feature_level)));

		if (SUCCEEDED(hr))
		{
			// The ID3D11Device must have multithread protection
			ComPtr<ID3D10Multithread> multithread;

			if (SUCCEEDED(_f->d3d_device->QueryInterface(__uuidof(ID3D10Multithread),
			                                             std::bit_cast<void**>(multithread.GetAddressOf()))))
			{
				// SetMultithreadProtected returns the PREVIOUS protection state (a BOOL), not a
				// success/failure HRESULT, so its result must not be treated as an error indicator.
				multithread->SetMultithreadProtected(TRUE);
				multithread = nullptr;
			}
			else
			{
				core::log(__FUNCTION__, "Warning: ID3D10Multithread interface not available");
			}
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_vs, libdesktop_shader_vs_size};
			hr = _f->d3d_device->CreateVertexShader(shader.data(), shader.size(), nullptr, &_vertex_shader);

			if (SUCCEEDED(hr))
			{
				D3D11_INPUT_ELEMENT_DESC layout[] = {
					{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"EXTENT", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"COLOR", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
				};

				constexpr uint32_t num_elements = ARRAYSIZE(layout);
				hr = _f->d3d_device->CreateInputLayout(layout, num_elements, shader.data(), shader.size(),
				                                       &_vertex_layout);
			}
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_solid_ps, libdesktop_shader_solid_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_solid);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_rgb_ps, libdesktop_shader_rgb_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_rgb);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_rgb_plain_ps, libdesktop_shader_rgb_plain_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_rgb_plain);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_rgb_bicubic_ps,
			                                    libdesktop_shader_rgb_bicubic_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_rgb_bicubic);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_font_ps, libdesktop_shader_font_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_font);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_circle_ps, libdesktop_shader_circle_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_circle);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_audio_vis_ps, libdesktop_shader_audio_vis_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_audio_vis);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_yuv_ps, libdesktop_shader_yuv_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_yuv);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_yuv_bicubic_ps,
			                                    libdesktop_shader_yuv_bicubic_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_yuv_bicubic);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_yuv_hdr_ps, libdesktop_shader_yuv_hdr_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_yuv_hdr);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_yuv_hdr_bicubic_ps,
			                                    libdesktop_shader_yuv_hdr_bicubic_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr,
			                                       &_pixel_shader_yuv_hdr_bicubic);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_pano_ps, libdesktop_shader_pano_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_pano);
		}

		if (SUCCEEDED(hr))
		{
			const auto shader = embedded_shader{libdesktop_shader_polygon_ps, libdesktop_shader_polygon_ps_size};
			hr = _f->d3d_device->CreatePixelShader(shader.data(), shader.size(), nullptr, &_pixel_shader_polygon);
		}

		if (SUCCEEDED(hr))
		{
			D3D11_BLEND_DESC desc = {};
			desc.AlphaToCoverageEnable = FALSE;
			desc.IndependentBlendEnable = FALSE;
			desc.RenderTarget[0].BlendEnable = TRUE;
			desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

			// color
			desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
			desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
			desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;

			// alpha
			desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
			desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
			desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;

			hr = _f->d3d_device->CreateBlendState(&desc, &_blend_state);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__, std::format("CreateBlendState failed {:x}", static_cast<uint32_t>(hr)));
			}
			else
			{
				// Optional: without it opaque atoms draw through the blend state, as everything did before.
				desc.RenderTarget[0].BlendEnable = FALSE;

				if (FAILED(_f->d3d_device->CreateBlendState(&desc, &_blend_state_opaque)))
				{
					_blend_state_opaque.Reset();
				}
			}
		}

		if (SUCCEEDED(hr))
		{
			D3D11_RASTERIZER_DESC desc = {};
			desc.CullMode = D3D11_CULL_NONE;
			desc.FillMode = D3D11_FILL_SOLID;
			desc.ScissorEnable = true;

			hr = _f->d3d_device->CreateRasterizerState(&desc, &_rasterizer_state);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__, std::format("CreateRasterizerState failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			D3D11_SAMPLER_DESC sampler_desc = {};
			sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
			sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.MipLODBias = 0.0f;
			sampler_desc.MaxAnisotropy = 1;
			sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
			sampler_desc.MinLOD = -FLT_MAX;
			sampler_desc.MaxLOD = FLT_MAX;

			hr = _f->d3d_device->CreateSamplerState(&sampler_desc, &_sampler_point);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__, std::format("CreateSamplerState point failed {:x}", static_cast<uint32_t>(hr)));
			}

			sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;

			hr = _f->d3d_device->CreateSamplerState(&sampler_desc, &_sampler_bilinear);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__,
				          std::format("CreateSamplerState bilinear failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			// The projection is the one place in the app that minifies a long way and samples at a
			// glancing angle at the same time, which is what anisotropy is for. Latitude always clamps -
			// there is no sphere past a pole - while longitude wraps for a file that closes the circle,
			// so the blend at the join reads the far edge instead of doubling the near one.
			D3D11_SAMPLER_DESC sampler_desc = {};
			sampler_desc.Filter = D3D11_FILTER_ANISOTROPIC;
			sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampler_desc.MipLODBias = 0.0f;
			sampler_desc.MaxAnisotropy = 8;
			sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
			sampler_desc.MinLOD = -FLT_MAX;
			sampler_desc.MaxLOD = FLT_MAX;

			hr = _f->d3d_device->CreateSamplerState(&sampler_desc, &_sampler_pano_clamp);

			if (SUCCEEDED(hr))
			{
				sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
				hr = _f->d3d_device->CreateSamplerState(&sampler_desc, &_sampler_pano_wrap);
			}

			if (FAILED(hr))
			{
				core::log(__FUNCTION__,
				          std::format("CreateSamplerState panorama failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			// Constant buffer holding the YUV->RGB affine matrix (row_major float3x4 = 48 bytes) and the
			// chroma siting's shift (float4).
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(float) * 16;
			bd.Usage = D3D11_USAGE_DYNAMIC;
			bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

			hr = _f->d3d_device->CreateBuffer(&bd, nullptr, &_yuv_cbuffer);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__,
				          std::format("CreateBuffer for yuv params failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			// The panorama camera and coverage: two float4 registers, matching panorama_params in
			// pano_project.hlsli.
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(float) * 8;
			bd.Usage = D3D11_USAGE_DYNAMIC;
			bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

			hr = _f->d3d_device->CreateBuffer(&bd, nullptr, &_pano_cbuffer);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__,
				          std::format("CreateBuffer for panorama params failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = 1104;
			bd.Usage = D3D11_USAGE_DYNAMIC;
			bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			hr = _f->d3d_device->CreateBuffer(&bd, nullptr, &_texture_transform_cbuffer);

			if (FAILED(hr))
			{
				core::log(__FUNCTION__,
				          std::format("CreateBuffer for texture transform failed {:x}", static_cast<uint32_t>(hr)));
			}
		}

		if (SUCCEEDED(hr))
		{
			const core::color bg(render::scene_clear_shade, render::scene_clear_shade, render::scene_clear_shade, 1.0f);
			const vertex_2d clear_verts[] = {
				vertex_2d(0.0f, 0.0f, bg),
				vertex_2d(1.0f, 0.0f, bg),
				vertex_2d(1.0f, 1.0f, bg),
				vertex_2d(0.0f, 1.0f, bg),
			};
			const WORD clear_indices[] = {0, 1, 2, 3, 0, 2};

			D3D11_BUFFER_DESC vbd = {};
			vbd.ByteWidth = sizeof(clear_verts);
			vbd.Usage = D3D11_USAGE_IMMUTABLE;
			vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA vsd = {clear_verts, 0, 0};
			hr = _f->d3d_device->CreateBuffer(&vbd, &vsd, &_clear_vertex_buffer);

			if (SUCCEEDED(hr))
			{
				D3D11_BUFFER_DESC ibd = {};
				ibd.ByteWidth = sizeof(clear_indices);
				ibd.Usage = D3D11_USAGE_IMMUTABLE;
				ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
				D3D11_SUBRESOURCE_DATA isd = {clear_indices, 0, 0};
				hr = _f->d3d_device->CreateBuffer(&ibd, &isd, &_clear_index_buffer);
			}
		}

		update_font_size(base_font_size);
	}

	_is_valid = SUCCEEDED(hr);

	if (!_is_valid)
	{
		core::log(__FUNCTION__, std::format("draw_context_d3d11_impl::create failed {:x}", static_cast<uint32_t>(hr)));

		// Release whatever was created before the failure so the caller can fall back to the
		// CPU software backend without leaving half-built GPU state (and a swap chain the
		// window layer would otherwise keep presenting to) behind.
		destroy();
	}
}

void d3d11_draw_context_impl::resize(const core::sizei extent)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (_client_extent != extent && extent.cx > 0 && extent.cy > 0)
	{
		_client_extent = extent;
		_clip_bounds = extent;
	}
}

// The damage rect is ignored: FLIP_SEQUENTIAL rotates back buffers, so the untouched region of the
// buffer we are about to draw into holds two-frames-ago content rather than the last frame.
// Redrawing the whole client is what keeps that correct, and is cheap on the GPU.
core::recti d3d11_draw_context_impl::begin_draw(const core::sizei client_extent, int /*base_font_size*/,
                                                const core::recti damage)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	// Always reset per-frame state, even when the device is not usable: the view still issues
	// draw calls for the frame and the staging buffers would otherwise grow without bound.
	_client_extent = client_extent;
	_clip_bounds.set(0, 0, _client_extent.cx, _client_extent.cy);
	reset_damage(damage);
	_clip_stack.clear();

	_scene_atoms.clear();

	_vertex_buffer_staging.clear();
	_index_buffer_staging.clear();

	_vertex_buffer_staging.reserve(5000);
	_index_buffer_staging.reserve(8000);
	_scene_atoms.reserve(256);
	return _clip_bounds;
}

// Uploads the staged geometry into the shared vertex and index buffers. They must be replaced
// together - a frame that got one but not the other would be drawn with mismatched buffers
// (garbage geometry or a GPU fault), so this commits both or clears both. Atoms that use their
// own buffers (d3d11_vertices) are unaffected; draw_scene skips shared-buffer atoms when the
// buffers are null.
//
// When nothing is staged the existing buffers are KEPT. frame_impl::redraw re-renders the scene
// built by the last WM_PAINT without calling begin_draw, which is how a new video or visualiser
// frame is presented without rebuilding the scene; resetting the buffers here would draw it blank.
void d3d11_draw_context_impl::build_index_and_vertex_buffers()
{
	render::scope_rendering_func rf(__FUNCTION__);

	if (_vertex_buffer_staging.empty() && _index_buffer_staging.empty())
	{
		return;
	}

	if (_vertex_buffer_staging.empty() || _index_buffer_staging.empty())
	{
		// Vertices without indices (or the reverse) cannot describe a frame.
		_vertex_buffer.Reset();
		_index_buffer.Reset();
		_vertex_buffer_staging.clear();
		_index_buffer_staging.clear();
		return;
	}

	const auto vertex_bytes = sizeof(vertex_2d) * _vertex_buffer_staging.size();
	const auto index_bytes = sizeof(WORD) * _index_buffer_staging.size();

	if (vertex_bytes > UINT_MAX || index_bytes > UINT_MAX)
	{
		core::log(__FUNCTION__, "Vertex or index buffer size exceeds maximum allowed size");
		_vertex_buffer.Reset();
		_index_buffer.Reset();
		_vertex_buffer_staging.clear();
		_index_buffer_staging.clear();
		return;
	}

	const auto upload = [this, function = __FUNCTION__](ComPtr<ID3D11Buffer>& buffer, uint32_t& capacity,
	                                                    const UINT bind_flag, const void* data, const uint32_t bytes)
	{
		if (!buffer || capacity < bytes)
		{
			buffer.Reset();
			capacity = 0;

			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = std::max(bytes, 64u * 1024u);
			bd.Usage = D3D11_USAGE_DYNAMIC;
			bd.BindFlags = bind_flag;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

			const auto hr = _f->d3d_device->CreateBuffer(&bd, nullptr, &buffer);

			if (FAILED(hr))
			{
				core::log(function, std::format("CreateBuffer failed: {:x}", static_cast<uint32_t>(hr)));
				buffer.Reset();
				return false;
			}

			capacity = bd.ByteWidth;
			core::bump(render::gpu_perf.buffers_created);
		}

		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const auto hr = _f->d3d_context->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);

		if (FAILED(hr))
		{
			core::log(function, std::format("Map failed: {:x}", static_cast<uint32_t>(hr)));
			return false;
		}

		memcpy(mapped.pData, data, bytes);
		_f->d3d_context->Unmap(buffer.Get(), 0);
		core::bump(render::gpu_perf.geometry_bytes, bytes);
		return true;
	};

	const auto uploaded = upload(_vertex_buffer, _vertex_buffer_capacity, D3D11_BIND_VERTEX_BUFFER,
	                             _vertex_buffer_staging.data(), static_cast<uint32_t>(vertex_bytes)) &&
	                      upload(_index_buffer, _index_buffer_capacity, D3D11_BIND_INDEX_BUFFER,
	                             _index_buffer_staging.data(), static_cast<uint32_t>(index_bytes));

	_vertex_buffer_staging.clear();
	_index_buffer_staging.clear();

	if (!uploaded)
	{
		_vertex_buffer.Reset();
		_index_buffer.Reset();
		_vertex_buffer_capacity = 0;
		_index_buffer_capacity = 0;
	}
}

struct context_state final
{
	ID3D11PixelShader* shader = nullptr;
	ID3D11ShaderResourceView* bound_view = nullptr;
	ID3D11SamplerState* sampler = nullptr;
	ID3D11Buffer* vertex_buffer = nullptr;
	ID3D11Buffer* index_buffer = nullptr;
	ID3D11Buffer* pixel_cbuffer = nullptr;

	ID3D11Buffer* yuv_cbuffer = nullptr;
	ID3D11Buffer* texture_transform_cbuffer = nullptr;
	ID3D11Buffer* pano_cbuffer = nullptr;
	ID3D11PixelShader* rgb_plain_shader = nullptr;
	// The state an HDR picture's cube is sampled through, at s1. Bound the first time an atom needs it.
	ID3D11SamplerState* lut_sampler = nullptr;
	bool lut_sampler_bound = false;
	core::color_space uploaded_cs = core::color_space::rec601_limited;
	core::chroma_siting uploaded_chroma = core::chroma_siting::center;
	core::pixel_format uploaded_yuv_format = core::pixel_format::none;
	bool cs_uploaded = false;
	const render::texture_transform* uploaded_transform = nullptr;
	const render::panorama_params* uploaded_pano = nullptr;
	bool identity_transform_uploaded = false;

	// The blend state bound, and the two an atom chooses between. Opaque atoms use the second when the
	// device made one.
	ID3D11BlendState* bound_blend = nullptr;
	ID3D11BlendState* blend = nullptr;
	ID3D11BlendState* blend_opaque = nullptr;

	ID3D11DeviceContext* context;
	D3D11_RECT client_clip = {};
	D3D11_RECT bound_scissor = {};
	bool has_bound_scissor = false;
	core::recti damage_clip;
	bool has_damage_clip = false;
	uint32_t draws = 0;

	context_state(ID3D11DeviceContext* c, const core::sizei client_extent) : context(c)
	{
		client_clip = {0, 0, client_extent.cx, client_extent.cy};
	}

	void set_scissor(const D3D11_RECT& clip)
	{
		if (has_bound_scissor && bound_scissor.left == clip.left && bound_scissor.top == clip.top &&
		    bound_scissor.right == clip.right && bound_scissor.bottom == clip.bottom)
		{
			return;
		}
		bound_scissor = clip;
		has_bound_scissor = true;
		context->RSSetScissorRects(1, &clip);
	}

	// clip_source lets a replayed vertices atom take the clip that was active when draw_vertices
	// queued it, rather than the (unclipped) state baked in when its buffers were built.
	void draw_atom(const scene_atom& a, ID3D11Buffer* vb, ID3D11Buffer* ib, ID3D11SamplerState* ss,
	               const scene_atom* clip_source = nullptr)
	{
		render::scope_rendering_func rf(__FUNCTION__);
		const auto& clip_from = clip_source ? *clip_source : a;

		if (has_damage_clip)
		{
			const auto base = clip_from.has_clip ? clip_from.clip_bounds
			                                     : core::recti(0, 0, client_clip.right, client_clip.bottom);
			const auto effective = base.intersection(damage_clip);
			if (effective.is_empty()) return;
			const D3D11_RECT clip = {effective.left, effective.top, effective.right, effective.bottom};
			set_scissor(clip);
		}
		else if (clip_from.has_clip)
		{
			const D3D11_RECT clip = {clip_from.clip_bounds.left, clip_from.clip_bounds.top, clip_from.clip_bounds.right,
			                         clip_from.clip_bounds.bottom};
			set_scissor(clip);
		}
		else
		{
			set_scissor(client_clip);
		}

		if (auto* const wanted = a.opaque && blend_opaque ? blend_opaque : blend; wanted && wanted != bound_blend)
		{
			bound_blend = wanted;
			context->OMSetBlendState(wanted, nullptr, 0xFFFFFFFF);
		}

		auto* const s = a.shader;
		auto* const view = a.tex.id();
		const auto tx_fmt = a.tex_format;
		const auto needs_transform_cbuffer = tx_fmt != core::pixel_format::none && tx_fmt != core::pixel_format::nv12 &&
		                                     tx_fmt != core::pixel_format::p010 && !a.pano && s != rgb_plain_shader;
		auto* const required_cbuffer = a.pano ? pano_cbuffer
		                               : tx_fmt == core::pixel_format::nv12 || tx_fmt == core::pixel_format::p010
		                                   ? yuv_cbuffer
		                               : needs_transform_cbuffer ? texture_transform_cbuffer
		                                                         : nullptr;
		if (required_cbuffer != pixel_cbuffer)
		{
			pixel_cbuffer = required_cbuffer;
			ID3D11Buffer* buffers[] = {required_cbuffer};
			context->PSSetConstantBuffers(0, 1, buffers);
		}

		if (s != shader)
		{
			shader = s;
			context->PSSetShader(s, nullptr, 0);
			core::bump(render::gpu_perf.shader_binds);
		}

		// For YUV shaders, upload the colour-space/range conversion matrix and the chroma siting when they
		// change. The matrix also depends on the pixel format (P010 needs a level correction), so a
		// format switch at the same colour space must still re-upload.
		if ((tx_fmt == core::pixel_format::nv12 || tx_fmt == core::pixel_format::p010) && yuv_cbuffer &&
		    (!cs_uploaded || a.cs != uploaded_cs || a.chroma != uploaded_chroma || tx_fmt != uploaded_yuv_format))
		{
			uploaded_cs = a.cs;
			uploaded_chroma = a.chroma;
			uploaded_yuv_format = tx_fmt;
			cs_uploaded = true;

			// Packed as yuv_params in yuv_common.hlsli: the matrix's three rows, then the chroma shift.
			struct alignas(16) shader_yuv_params
			{
				core::yuv_rgb_matrix matrix;
				float chroma_shift[4];
			};

			static_assert(sizeof(shader_yuv_params) == 64);
			const shader_yuv_params params{core::compute_yuv_matrix(a.cs, tx_fmt == core::pixel_format::p010),
			                               {core::chroma_shift_x(a.chroma), core::chroma_shift_y(a.chroma), 0.0f,
			                                0.0f}};
			D3D11_MAPPED_SUBRESOURCE mapped;

			if (SUCCEEDED(context->Map(yuv_cbuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
			{
				memcpy(mapped.pData, &params, sizeof(params));
				context->Unmap(yuv_cbuffer, 0);
				core::bump(render::gpu_perf.cbuffer_uploads);
			}
		}

		if (a.pano && pano_cbuffer && a.pano.get() != uploaded_pano)
		{
			struct alignas(16) shader_panorama_params
			{
				float camera[4];
				float coverage[4];
			};

			static_assert(sizeof(shader_panorama_params) == 32);
			const shader_panorama_params params{{a.pano->yaw, a.pano->pitch, a.pano->tan_half_fov, a.pano->aspect},
			                                    {a.pano->longitude_left, a.pano->u_scale, a.pano->latitude_top,
			                                     a.pano->v_scale}};

			D3D11_MAPPED_SUBRESOURCE mapped;

			if (SUCCEEDED(context->Map(pano_cbuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
			{
				memcpy(mapped.pData, &params, sizeof(params));
				context->Unmap(pano_cbuffer, 0);
				core::bump(render::gpu_perf.cbuffer_uploads);
			}

			uploaded_pano = a.pano.get();
		}

		if (needs_transform_cbuffer && texture_transform_cbuffer &&
		    (a.transform.get() != uploaded_transform || (!a.transform && !identity_transform_uploaded)))
		{
			struct alignas(16) shader_transform_params
			{
				float curve[render::texture_transform::curve_len];
				float perspective[4];
				float color[4];
				float color2[4];
			};

			static_assert(sizeof(shader_transform_params) == 1072);
			shader_transform_params params = {};
			const render::texture_transform identity;
			const auto& transform = a.transform ? *a.transform : identity;
			std::ranges::copy(transform.curve, params.curve);
			params.perspective[0] = transform.perspective_horizontal;
			params.perspective[1] = transform.perspective_vertical;
			params.perspective[2] = transform.has_perspective ? 1.0f : 0.0f;
			params.perspective[3] = transform.has_color_changes ? 1.0f : 0.0f;
			params.color[0] = transform.saturation;
			params.color[1] = transform.vibrance;
			params.color[2] = transform.red_gain;
			params.color[3] = transform.green_gain;
			params.color2[0] = transform.blue_gain;

			D3D11_MAPPED_SUBRESOURCE mapped;
			if (SUCCEEDED(context->Map(texture_transform_cbuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
			{
				memcpy(mapped.pData, &params, sizeof(params));
				context->Unmap(texture_transform_cbuffer, 0);
				core::bump(render::gpu_perf.cbuffer_uploads);
			}
			uploaded_transform = a.transform.get();
			identity_transform_uploaded = !a.transform;
		}

		if (ss != sampler)
		{
			sampler = ss;
			ID3D11SamplerState* samplers[] = {ss};
			context->PSSetSamplers(0, 1, samplers);
			core::bump(render::gpu_perf.sampler_binds);
		}

		if (a.tex.tone_map && !lut_sampler_bound && lut_sampler)
		{
			lut_sampler_bound = true;
			ID3D11SamplerState* samplers[] = {lut_sampler};
			context->PSSetSamplers(1, 1, samplers);
			core::bump(render::gpu_perf.sampler_binds);
		}

		if (vb != vertex_buffer)
		{
			vertex_buffer = vb;
			UINT offsets[] = {0};
			ID3D11Buffer* buffers[] = {vertex_buffer};
			context->IASetVertexBuffers(0, 1, buffers, &vertex_stride, offsets);
		}

		if (ib != index_buffer)
		{
			index_buffer = ib;
			context->IASetIndexBuffer(index_buffer, DXGI_FORMAT_R16_UINT, 0);
		}

		if (view != bound_view && view != nullptr)
		{
			// All three slots are bound together so a chroma view or cube left over from a previous
			// YUV atom does not stay bound - a stale binding keeps the video texture referenced and
			// forces the runtime to unbind it on the next copy.
			bound_view = view;
			ID3D11ShaderResourceView* views_to_bind[] = {view, a.tex.chroma(), a.tex.tone_map.Get()};
			context->PSSetShaderResources(0, 3, views_to_bind);
			core::bump(render::gpu_perf.view_binds);
		}

		context->DrawIndexed(a.index_count, a.start_index, a.start_vertex);
		++draws;
	}
};

// Sampled rather than tracked: the runtime and the driver both allocate behind our back, so the
// adapter's own figure is the only one worth logging. Rate-limited because it is a driver call on
// the frame path and the value moves slowly.
void d3d11_draw_context_impl::sample_video_memory()
{
	constexpr uint32_t frames_between_samples = 256;

	if (_frames_until_vram_sample > 0)
	{
		--_frames_until_vram_sample;
		return;
	}

	_frames_until_vram_sample = frames_between_samples;

	if (!_vram_adapter)
	{
		ComPtr<IDXGIAdapter> adapter;

		if (!_f || !_f->dxgi_device || FAILED(_f->dxgi_device->GetAdapter(&adapter)) ||
		    FAILED(adapter.As(&_vram_adapter)))
		{
			return;
		}
	}

	DXGI_QUERY_VIDEO_MEMORY_INFO info = {};

	if (SUCCEEDED(_vram_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
	{
		const auto mb = static_cast<uint32_t>(info.CurrentUsage / (1024ull * 1024ull));
		render::set_gauge(render::gpu_perf.vram_mb, mb);
		core::record_peak(render::gpu_perf.vram_peak_mb, mb);
	}
}

HRESULT d3d11_draw_context_impl::draw_scene(const ComPtr<ID3D11DeviceContext>& context)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::perf_timer timer(render::gpu_perf.submit_us, &render::gpu_perf.submit_max_us,
	                       &render::gpu_perf.submit_latency);
	core::bump(render::gpu_perf.frames);
	sample_video_memory();

	// The flip model rotates the surface behind buffer 0, but the object and its view stay valid
	// until ResizeBuffers replaces them, so this is built once rather than once per frame.
	if (!_back_buffer_rtv)
	{
		ComPtr<ID3D11Texture2D> back_buffer;
		auto hr = _swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
		                                 std::bit_cast<void**>(back_buffer.GetAddressOf()));

		if (FAILED(hr))
		{
			core::log(__FUNCTION__, std::format("IDXGISwapChain::GetBuffer failed {:x}", static_cast<uint32_t>(hr)));
			return hr;
		}

		hr = _f->d3d_device->CreateRenderTargetView(back_buffer.Get(), nullptr, &_back_buffer_rtv);

		if (FAILED(hr))
		{
			core::log(__FUNCTION__, std::format("CreateRenderTargetView failed {:x}", static_cast<uint32_t>(hr)));
			_back_buffer_rtv.Reset();
			return hr;
		}

		core::bump(render::gpu_perf.targets_created);
	}

	{
		ID3D11RenderTargetView* views[] = {_back_buffer_rtv.Get()};
		context->OMSetRenderTargets(1, views, nullptr);

		const D3D11_VIEWPORT viewport =
			{0.0f, 0.0f, static_cast<float>(_client_extent.cx), static_cast<float>(_client_extent.cy), 0.0f, 1.0f};
		context->RSSetViewports(1, &viewport);
		const D3D11_RECT client_clip = {0, 0, _client_extent.cx, _client_extent.cy};
		context->RSSetScissorRects(1, &client_clip);

		if (_rasterizer_state)
		{
			context->RSSetState(_rasterizer_state.Get());
		}

		if (_vertex_layout)
		{
			context->IASetInputLayout(_vertex_layout.Get());
		}

		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		if (_vertex_shader)
		{
			context->VSSetShader(_vertex_shader.Get(), nullptr, 0);
		}

		if (_blend_state)
		{
			context->OMSetBlendState(_blend_state.Get(), nullptr, 0xFFFFFFFF);
		}

		const auto partial_damage = _damage_count > 0 && _clear_vertex_buffer && _clear_index_buffer &&
		                            _pixel_shader_solid;

		if (partial_damage)
		{
			if (_blend_state_opaque) context->OMSetBlendState(_blend_state_opaque.Get(), nullptr, 0xFFFFFFFF);
			context->PSSetShader(_pixel_shader_solid.Get(), nullptr, 0);
			UINT stride = vertex_stride;
			UINT offset = 0;
			ID3D11Buffer* clear_vb[] = {_clear_vertex_buffer.Get()};
			context->IASetVertexBuffers(0, 1, clear_vb, &stride, &offset);
			context->IASetIndexBuffer(_clear_index_buffer.Get(), DXGI_FORMAT_R16_UINT, 0);
			for (int di = 0; di < _damage_count; ++di)
			{
				const auto& d = _damage_rects[di];
				const D3D11_RECT clear_clip = {d.left, d.top, d.right, d.bottom};
				context->RSSetScissorRects(1, &clear_clip);
				context->DrawIndexed(6, 0, 0);
			}
			if (_blend_state) context->OMSetBlendState(_blend_state.Get(), nullptr, 0xFFFFFFFF);
		}
		else
		{
			constexpr float bg_color[4] = {render::scene_clear_shade, render::scene_clear_shade,
			                               render::scene_clear_shade, 1.0f};
			context->ClearRenderTargetView(_back_buffer_rtv.Get(), bg_color);
		}

		// Starts with every cached binding null, so the first atom that needs one sets it. That is
		// what makes a per-frame ClearState unnecessary: this backend owns the context outright and
		// nothing else on it touches pipeline state.
		context_state state(context.Get(), _client_extent);
		state.yuv_cbuffer = _yuv_cbuffer.Get();
		state.texture_transform_cbuffer = _texture_transform_cbuffer.Get();
		state.pano_cbuffer = _pano_cbuffer.Get();
		state.rgb_plain_shader = _pixel_shader_rgb_plain.Get();
		state.lut_sampler = _sampler_bilinear.Get();
		state.blend = _blend_state.Get();
		state.blend_opaque = _blend_state_opaque.Get();
		state.bound_blend = _blend_state.Get();
		if (!partial_damage)
		{
			state.bound_scissor = client_clip;
			state.has_bound_scissor = true;
		}

		const auto draw_pass = [&](const core::recti* const dirty)
		{
			state.has_damage_clip = dirty != nullptr;
			if (dirty) state.damage_clip = *dirty;

			for (const auto& a : _scene_atoms)
			{
				if (dirty && a.has_clip && !a.clip_bounds.intersects(*dirty)) continue;

				if (a.verts)
				{
					const auto& vb = a.verts->_vertex_buffer;
					const auto& ib = a.verts->_index_buffer;

					if (!vb || !ib) continue;
					if (dirty && !a.verts->_bounds.is_empty() && !a.verts->_bounds.intersects(*dirty)) continue;

					for (const auto& aa : a.verts->_scene_atoms)
					{
						const auto ss = aa.sampler == render::texture_sampler::point ? _sampler_point
						                                                             : _sampler_bilinear;
						state.draw_atom(aa, vb.Get(), ib.Get(), ss.Get(), &a);
					}
				}
				else if (_vertex_buffer && _index_buffer)
				{
					if (dirty && !a.bounds.is_empty() && !a.bounds.intersects(*dirty)) continue;
					const auto ss = a.pano ? (a.pano->wraps ? _sampler_pano_wrap : _sampler_pano_clamp)
					                : a.sampler == render::texture_sampler::point ? _sampler_point
					                                                              : _sampler_bilinear;
					state.draw_atom(a, _vertex_buffer.Get(), _index_buffer.Get(), ss.Get());
				}
			}
		};

		if (partial_damage)
		{
			for (int di = 0; di < _damage_count; ++di) draw_pass(&_damage_rects[di]);
		}
		else
		{
			draw_pass(nullptr);
		}

		core::bump(render::gpu_perf.draws, state.draws);
		core::record_peak(render::gpu_perf.draws_peak, state.draws);
	}

	// Unbind the back buffer before returning: the flip model requires it before Present, and
	// IDXGISwapChain::ResizeBuffers fails with DXGI_ERROR_INVALID_CALL while a render target view
	// of a back buffer is still bound, which would leave the window rendering at a stale size.
	// The sampled textures go with it so a video surface is not still bound as an input when the
	// next decoded frame is copied into it.
	ID3D11ShaderResourceView* const no_views[] = {nullptr, nullptr, nullptr};
	context->PSSetShaderResources(0, 3, no_views);
	context->OMSetRenderTargets(0, nullptr, nullptr);

	return S_OK;
}

void d3d11_draw_context_impl::release_back_buffer_references()
{
	if (_f && _f->d3d_context)
	{
		_f->d3d_context->OMSetRenderTargets(0, nullptr, nullptr);
	}

	// The cached view holds a reference of its own, so unbinding alone would not let
	// ResizeBuffers through.
	_back_buffer_rtv.Reset();
}

void d3d11_draw_context_impl::submit(const render::draw_list& list)
{
	for (const auto& cmd : list.cmds)
	{
		switch (cmd.op)
		{
		case render::draw_op::clear: clear(cmd.p.shape.color); break;
		case render::draw_op::fill_rect: draw_rect(cmd.p.shape.rect, cmd.p.shape.color); break;
		case render::draw_op::rounded_rect:
			draw_rounded_rect(cmd.p.shape.rect, cmd.p.shape.color, static_cast<int>(cmd.p.shape.extra));
			break;
		case render::draw_op::polygon:
			draw_polygon(list.points_of(cmd.p.polygon.first, cmd.p.polygon.count),
			             list.polygon_styles[cmd.p.polygon.style_index]);
			break;
		case render::draw_op::line: draw_line(cmd.p.line.a, cmd.p.line.b, cmd.p.line.color, cmd.p.line.width); break;
		case render::draw_op::polyline:
			draw_polyline(list.points_of(cmd.p.polyline.first, cmd.p.polyline.count), cmd.p.polyline.color,
			              cmd.p.polyline.width);
			break;
		case render::draw_op::ellipse: draw_ellipse(cmd.p.shape.rect, cmd.p.shape.color, cmd.p.shape.extra); break;
		case render::draw_op::fill_ellipse: fill_ellipse(cmd.p.shape.rect, cmd.p.shape.color); break;
		case render::draw_op::text:
			draw_text(list.text_of(cmd), cmd.p.text.bounds, cmd.font, static_cast<render::text_style>(cmd.aux),
			          cmd.p.text.color, cmd.p.text.bg, cmd.pad1);
			break;
		case render::draw_op::text_highlights:
			draw_text(list.text_of(cmd), list.highlights_of(cmd), cmd.p.text.bounds, cmd.font,
			          static_cast<render::text_style>(cmd.aux), cmd.p.text.color, cmd.p.text.bg, cmd.pad1);
			break;
		case render::draw_op::text_layout:
			draw_text(list.text_layouts[cmd.p.layout.layout_index], cmd.p.layout.bounds, cmd.p.layout.color,
			          cmd.p.layout.bg, cmd.pad1);
			break;
		case render::draw_op::border:
			draw_border(cmd.p.border.inside, cmd.p.border.outside, cmd.p.border.c_inside, cmd.p.border.c_outside);
			break;
		case render::draw_op::texture_rect:
			draw_texture(list.textures[cmd.p.tex.tex_index], cmd.p.tex.dst, cmd.p.tex.alpha,
			             static_cast<render::texture_sampler>(cmd.aux));
			break;
		case render::draw_op::texture_src:
			draw_texture(list.textures[cmd.p.tex.tex_index], cmd.p.tex.dst, cmd.p.tex.src, cmd.p.tex.alpha,
			             static_cast<render::texture_sampler>(cmd.aux), cmd.p.tex.radius);
			break;
		case render::draw_op::texture_quad:
			draw_texture(list.textures[cmd.p.tex_quad.tex_index], list.quads[cmd.p.tex_quad.quad_index],
			             cmd.p.tex_quad.src, cmd.p.tex_quad.alpha, static_cast<render::texture_sampler>(cmd.aux));
			break;
		case render::draw_op::texture_transform:
			draw_texture(list.textures[cmd.p.tex_quad.tex_index], list.quads[cmd.p.tex_quad.quad_index],
			             cmd.p.tex_quad.src, cmd.p.tex_quad.alpha, static_cast<render::texture_sampler>(cmd.aux),
			             list.transforms[cmd.p.tex_quad.transform_index]);
			break;
		case render::draw_op::panorama:
			draw_panorama(list.textures[cmd.p.tex.tex_index], cmd.p.tex.dst, list.panoramas[cmd.p.tex.extra_index],
			              cmd.p.tex.alpha);
			break;
		case render::draw_op::vertices: draw_vertices(list.vertices[cmd.p.index]); break;
		case render::draw_op::push_clip: clip_bounds(cmd.p.shape.rect); break;
		case render::draw_op::pop_clip: restore_clip(); break;
		}
	}
}

render::present_result d3d11_draw_context_impl::render(const render::draw_list& list)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (!_is_valid || (!_swap_chain && !_back_buffer_rtv))
	{
		return {};
	}

	if (!list.empty()) submit(list);

	// Uploads anything staged since the last render. A redraw that only updated a texture
	// stages nothing and re-draws the scene from the buffers built by the last paint.
	build_index_and_vertex_buffers();

	const auto hr = draw_scene(_f->d3d_context);
	return {FAILED(hr), hr};
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void d3d11_draw_context_impl::add_scene_atom(const texture_binding& tex, const ComPtr<ID3D11PixelShader>& shader,
                                             const core::pixel_format tex_fmt, const render::texture_sampler sampler,
                                             const vertex_2d* vertices, const size_t vertex_count, const WORD* indexes,
                                             const size_t index_count, const core::color_space cs,
                                             const core::chroma_siting chroma,
                                             std::shared_ptr<const render::texture_transform> transform,
                                             std::shared_ptr<const render::panorama_params> pano, const bool opaque)
{
	render::scope_rendering_func rf(__FUNCTION__);
	auto combine_with_last_atom = false;

	if (!_scene_atoms.empty())
	{
		// Optimise by extending the existing atom. Everything that is bound per atom must
		// match - shader, texture, sampler, pixel format, colour space and chroma siting, transform, clip and
		// blending - otherwise the merged atom would silently render with the first atom's state.
		// Indices are 16-bit and relative to the atom's base vertex, so a merged atom must
		// also stay within the 16-bit range.
		auto&& back = _scene_atoms.back();
		combine_with_last_atom = back.tex.id() == tex.id() && back.shader == shader.Get() &&
		                         back.tex_format == tex_fmt && back.sampler == sampler && back.cs == cs &&
		                         back.chroma == chroma && back.opaque == opaque && !back.transform && !transform &&
		                         !back.pano && !pano && back.has_clip == !_clip_stack.empty() &&
		                         (!back.has_clip || back.clip_bounds == _clip_bounds) &&
		                         (static_cast<size_t>(back.vertex_count) + vertex_count) <=
		                             std::numeric_limits<WORD>::max();
	}

	const auto vertex_pos = _vertex_buffer_staging.size();
	const auto index_pos = _index_buffer_staging.size();

	_vertex_buffer_staging.insert(_vertex_buffer_staging.end(), vertices, vertices + vertex_count);
	_index_buffer_staging.insert(_index_buffer_staging.end(), indexes, indexes + index_count);

	core::recti atom_bounds;
	if (vertex_count > 0 && _client_extent.cx > 0 && _client_extent.cy > 0)
	{
		float min_x = vertices[0].pos.x;
		float max_x = vertices[0].pos.x;
		float min_y = vertices[0].pos.y;
		float max_y = vertices[0].pos.y;
		for (size_t i = 1; i < vertex_count; ++i)
		{
			min_x = std::min(min_x, vertices[i].pos.x);
			max_x = std::max(max_x, vertices[i].pos.x);
			min_y = std::min(min_y, vertices[i].pos.y);
			max_y = std::max(max_y, vertices[i].pos.y);
		}
		const auto ex = static_cast<float>(_client_extent.cx);
		const auto ey = static_cast<float>(_client_extent.cy);
		atom_bounds = core::recti(static_cast<int>(std::floor(min_x * ex)) - 1,
		                          static_cast<int>(std::floor(min_y * ey)) - 1,
		                          static_cast<int>(std::ceil(max_x * ex)) + 1,
		                          static_cast<int>(std::ceil(max_y * ey)) + 1);
	}

	if (combine_with_last_atom)
	{
		const auto vc = _scene_atoms.back().vertex_count;

		core::bump(render::gpu_perf.merged);
		_scene_atoms.back().vertex_count += static_cast<uint32_t>(vertex_count);
		_scene_atoms.back().index_count += static_cast<uint32_t>(index_count);
		if (!atom_bounds.is_empty())
		{
			_scene_atoms.back().bounds = _scene_atoms.back().bounds.is_empty()
			                                 ? atom_bounds
			                                 : _scene_atoms.back().bounds.make_union(atom_bounds);
		}

		for (auto i = 0u; i < index_count; i++)
		{
			_index_buffer_staging[index_pos + i] += static_cast<WORD>(vc);
		}
	}
	else
	{
		scene_atom sa = {tex,
		                 shader.Get(),
		                 tex_fmt,
		                 sampler,
		                 static_cast<uint32_t>(vertex_pos),
		                 static_cast<uint32_t>(vertex_count),
		                 static_cast<uint32_t>(index_pos),
		                 static_cast<uint32_t>(index_count)};

		sa.cs = cs;
		sa.chroma = chroma;
		sa.transform = std::move(transform);
		sa.pano = std::move(pano);
		sa.clip_bounds = _clip_bounds;
		sa.bounds = atom_bounds;
		sa.has_clip = !_clip_stack.empty();
		sa.opaque = opaque;
		_scene_atoms.emplace_back(std::move(sa));
	}
}

ID3D11PixelShader* d3d11_draw_context_impl::calc_shader(const bool is_bicubic, const core::pixel_format tex_fmt,
                                                        const bool tone_mapped) const
{
	render::scope_rendering_func rf(__FUNCTION__);
	ID3D11PixelShader* shader = is_bicubic ? _pixel_shader_rgb_bicubic.Get() : _pixel_shader_rgb.Get();
	if (tex_fmt == core::pixel_format::nv12 || tex_fmt == core::pixel_format::p010)
	{
		if (tone_mapped) shader = is_bicubic ? _pixel_shader_yuv_hdr_bicubic.Get() : _pixel_shader_yuv_hdr.Get();
		else shader = is_bicubic ? _pixel_shader_yuv_bicubic.Get() : _pixel_shader_yuv.Get();
	}
	return shader;
}

// The quad carries 0..1 texture coordinates across the destination rather than a source rectangle:
// the shader is inverting each of them onto the sphere, so there is no source rectangle to name.
bool d3d11_draw_context_impl::draw_panorama(const render::texture_ptr& t, const core::recti dst,
                                            const render::panorama_params& params, const float alpha)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	auto* const tt = render::resource_cast<d3d11_texture, render::resource_backend::d3d11>(t.get());

	if (!tt || !_pixel_shader_pano || !_pano_cbuffer || !_sampler_pano_clamp || !_sampler_pano_wrap) return false;
	if (tt->_f->d3d_device != _f->d3d_device) return false;

	const auto binding = tt->binding();
	if (!binding) return false;

	const auto ex = static_cast<float>(_client_extent.cx);
	const auto ey = static_cast<float>(_client_extent.cy);
	const auto dl = dst.left / ex;
	const auto dt = dst.top / ey;
	const auto dr = dst.right / ex;
	const auto db = dst.bottom / ey;

	const core::color c(1.0f, 1.0f, 1.0f, alpha);

	const vertex_2d vertices[] = {
		vertex_2d(dl, dt, 0.0f, 0.0f, c, tt->dimensions()),
		vertex_2d(dr, dt, 1.0f, 0.0f, c, tt->dimensions()),
		vertex_2d(dr, db, 1.0f, 1.0f, c, tt->dimensions()),
		vertex_2d(dl, db, 0.0f, 1.0f, c, tt->dimensions()),
	};

	const WORD indexes[] = {0, 1, 2, 3, 0, 2};

	add_scene_atom(binding, _pixel_shader_pano, tt->format(), render::texture_sampler::bilinear, vertices,
	               std::size(vertices), indexes, std::size(indexes), tt->color_space(), tt->chroma(), nullptr,
	               std::make_shared<const render::panorama_params>(params));

	return true;
}

// A YUV or opaque RGB picture carries no alpha, so drawn at full opacity it covers whatever is beneath it.
static bool covers_beneath(const core::pixel_format fmt, const float alpha)
{
	return alpha >= 1.0f && (fmt == core::pixel_format::nv12 || fmt == core::pixel_format::p010 ||
	                         fmt == core::pixel_format::bgrx8 || fmt == core::pixel_format::rgbx16);
}

void d3d11_draw_context_impl::draw_texture(const texture_d3d11_ptr& t, const core::recti dst, const core::recti src,
                                           const core::color c, const render::texture_sampler sampler, float /*radius*/)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (!t) return;

	core::assert_true(t->_f->d3d_device == _f->d3d_device);

	const auto alpha = c.a;

	if (alpha >= 0.01f && t->_f->d3d_device == _f->d3d_device)
	{
		{
			const auto tex_fmt = t->format();
			const auto is_rgb = tex_fmt != core::pixel_format::none && tex_fmt != core::pixel_format::nv12 &&
			                    tex_fmt != core::pixel_format::p010;
			const auto is_bicubic = sampler == render::texture_sampler::bicubic;
			const auto minified = dst.width() > 0 && dst.height() > 0 &&
			                      (src.width() > dst.width() * 2 || src.height() > dst.height() * 2);

			if (minified && !is_bicubic && sampler != render::texture_sampler::point &&
			    (tex_fmt == core::pixel_format::bgra8 || tex_fmt == core::pixel_format::bgrx8))
			{
				t->ensure_mipped();
			}

			const auto ex = static_cast<float>(_client_extent.cx);
			const auto ey = static_cast<float>(_client_extent.cy);
			const auto dl = dst.left / ex;
			const auto dt = dst.top / ey;
			const auto dr = dst.right / ex;
			const auto db = dst.bottom / ey;

			const auto dimensions = t->dimensions();
			const float w = static_cast<float>(dimensions.cx);
			const float h = static_cast<float>(dimensions.cy);

			const vertex_2d vertices[] = {
				vertex_2d(dl, dt, src.left / w, src.top / h, c, t->dimensions()),
				vertex_2d(dr, dt, src.right / w, src.top / h, c, t->dimensions()),
				vertex_2d(dr, db, src.right / w, src.bottom / h, c, t->dimensions()),
				vertex_2d(dl, db, src.left / w, src.bottom / h, c, t->dimensions()),
			};

			const WORD indexes[] = {

				0, 1, 2, 3, 0, 2,
			};

			const auto& binding = t->binding();

			// A texture whose view could not be made has nothing to sample. Drawn anyway, its quad would
			// show whatever the previous atom left bound.
			if (!binding) return;

			const auto use_plain = is_rgb && !is_bicubic && _pixel_shader_rgb_plain && (!minified || t->is_mipped());
			const auto shader = use_plain ? _pixel_shader_rgb_plain.Get()
			                              : calc_shader(is_bicubic, tex_fmt, binding.tone_map != nullptr);
			add_scene_atom(binding, shader, tex_fmt, sampler, vertices, std::size(vertices), indexes,
			               std::size(indexes), t->color_space(), t->chroma(), nullptr, nullptr,
			               covers_beneath(tex_fmt, alpha));
		}
	}
}

void d3d11_draw_context_impl::draw_texture(const texture_d3d11_ptr& t, const core::quadd& dst, const core::recti src,
                                           const core::color c, const render::texture_sampler sampler)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (!t) return;

	core::assert_true(t->_f->d3d_device == _f->d3d_device);

	const auto alpha = c.a;

	if (alpha >= 0.01f && t->_f->d3d_device == _f->d3d_device)
	{
		{
			auto d = dst.scale(_client_extent);
			const auto dimensions = t->dimensions();
			const float w = static_cast<float>(dimensions.cx);
			const float h = static_cast<float>(dimensions.cy);

			const vertex_2d vertices[] = {
				vertex_2d(d[0], {src.left / w, src.top / h}, c, t->dimensions()),
				vertex_2d(d[1], {src.right / w, src.top / h}, c, t->dimensions()),
				vertex_2d(d[2], {src.right / w, src.bottom / h}, c, t->dimensions()),
				vertex_2d(d[3], {src.left / w, src.bottom / h}, c, t->dimensions()),
			};

			const WORD indexes[] = {

				0, 1, 2, 3, 0, 2,
			};

			const auto tex_fmt = t->format();
			const auto is_rgb = tex_fmt != core::pixel_format::none && tex_fmt != core::pixel_format::nv12 &&
			                    tex_fmt != core::pixel_format::p010;
			const auto is_bicubic = sampler == render::texture_sampler::bicubic;
			const auto dst_w = dst[0].dist(dst[1]);
			const auto dst_h = dst[0].dist(dst[3]);
			const auto minified = dst_w > 0.0 && dst_h > 0.0 &&
			                      (src.width() > dst_w * 2.0 || src.height() > dst_h * 2.0);

			if (minified && !is_bicubic && sampler != render::texture_sampler::point &&
			    (tex_fmt == core::pixel_format::bgra8 || tex_fmt == core::pixel_format::bgrx8))
			{
				t->ensure_mipped();
			}

			const auto& binding = t->binding();
			if (!binding) return;

			const auto use_plain = is_rgb && !is_bicubic && _pixel_shader_rgb_plain && (!minified || t->is_mipped());
			const auto shader = use_plain ? _pixel_shader_rgb_plain.Get()
			                              : calc_shader(is_bicubic, tex_fmt, binding.tone_map != nullptr);
			add_scene_atom(binding, shader, tex_fmt, sampler, vertices, std::size(vertices), indexes,
			               std::size(indexes), t->color_space(), t->chroma(), nullptr, nullptr,
			               covers_beneath(tex_fmt, alpha));
		}
	}
}

// Each bar is a grid of four by four vertices round it: the middle cell is the bar over its own shadow, and the
// eight round it the shadow it casts past itself, all drawn by audio_vis_ps.hlsl. uv is a vertex's place from the
// bar's centre and tex_size the bar's half size, both in pixels.
void d3d11_vertices::update_bars(const std::span<const render::vertex_rect> bars)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	// How far past a bar its shadow reaches: audio_vis_ps.hlsl's offset and fade.
	constexpr int shadow_reach = 11;
	constexpr size_t grid_vertex_count = 16;
	// A cell's two triangles, from the grid vertex at its top left.
	constexpr WORD cell[] = {0, 1, 5, 5, 4, 0};

	// The indexes are 16-bit: 1,024 bars take 16,384 vertices.
	constexpr size_t max_bars = 1024;
	const auto num_bars = std::min(bars.size(), max_bars);

	// The scene goes on drawing these buffers, so whatever the last update left must not survive one
	// that cannot be built.
	_scene_atoms.clear();
	_bounds = {};

	// The canvas is released by destroy(). The device is checked explicitly because the buffer builds below
	// dereference it directly, and after a downgrade to software the canvas can still be present with no
	// device behind it.
	if (num_bars == 0 || !_canvas || !_canvas->_pixel_shader_audio_vis || !_canvas->_f || !_canvas->_f->d3d_device ||
	    !_canvas->_f->d3d_context)
		return;

	const auto extent = core::sized(_canvas->_client_extent);
	auto& vertices = _rect_vertices;
	auto& indexes = _rect_indexes;
	vertices.clear();
	indexes.clear();

	for (size_t i = 0; i < num_bars; i++)
	{
		const auto& bar = bars[i];
		if (bar.bounds.is_empty() || bar.fill.a < 0.01f) continue;

		const auto b = bar.bounds.offset(_origin);
		const auto outer = b.inflate(shadow_reach);
		_bounds = _bounds.is_empty() ? outer : _bounds.make_union(outer);
		const int xs[] = {outer.left, b.left, b.right, outer.right};
		const int ys[] = {outer.top, b.top, b.bottom, outer.bottom};
		const auto cx = (b.left + b.right) / 2.0;
		const auto cy = (b.top + b.bottom) / 2.0;
		const float2 half{b.width() / 2.0f, b.height() / 2.0f};
		const auto first = static_cast<WORD>(vertices.size());

		for (const auto y : ys)
		{
			for (const auto x : xs)
			{
				auto& v = vertices.emplace_back(static_cast<float>(x / extent.Width),
				                                static_cast<float>(y / extent.Height), static_cast<float>(x - cx),
				                                static_cast<float>(y - cy), bar.fill);
				v.tex_size = half;
			}
		}

		// A flat bar casts no shadow.
		if (b.height() < 2) continue;

		for (WORD row = 0; row < 3; row++)
		{
			for (WORD col = 0; col < 3; col++)
			{
				if (row == 1 && col == 1) continue;
				for (const auto c : cell) indexes.push_back(static_cast<WORD>(first + row * 4 + col + c));
			}
		}
	}

	// Every bar's middle after every shadow, so each bar stands over its neighbours' shadows as well as its own:
	// triangles are drawn in the order they are listed.
	for (size_t first = 0; first < vertices.size(); first += grid_vertex_count)
	{
		for (const auto c : cell) indexes.push_back(static_cast<WORD>(first + 5 + c));
	}

	if (indexes.empty() || !upload(vertices.data(), static_cast<uint32_t>(vertices.size()), indexes.data(),
	                               static_cast<uint32_t>(indexes.size())))
	{
		return;
	}

	scene_atom atom;
	atom.shader = _canvas->_pixel_shader_audio_vis.Get();
	atom.vertex_count = static_cast<uint32_t>(vertices.size());
	atom.index_count = static_cast<uint32_t>(indexes.size());
	_scene_atoms.emplace_back(std::move(atom));
}
void d3d11_vertices::update_rects(const std::span<const render::vertex_rect> rects)
{
	core::assert_true(platform::is_ui_thread());

	// The scene goes on drawing these buffers, so whatever the last update left must not survive one
	// that cannot be uploaded.
	_scene_atoms.clear();
	_bounds = {};

	if (!_canvas || !_canvas->_f || !_canvas->_f->d3d_device || !_canvas->_f->d3d_context) return;

	// The indexes are 16-bit, which reaches 16,384 rectangles of four vertices.
	constexpr size_t max_rects = 0x10000 / 4;

	_rect_vertices.clear();
	_rect_indexes.clear();

	for (const auto& rect : rects)
	{
		if (_rect_vertices.size() >= max_rects * 4) break;
		if (rect.bounds.is_empty() || rect.fill.a < 0.01f) continue;

		const auto b = rect.bounds.offset(_origin);
		_bounds = _bounds.is_empty() ? b : _bounds.make_union(b);

		const auto r = core::rectd(b).scale(_canvas->_client_extent);
		const auto dl = static_cast<float>(r.X);
		const auto dt = static_cast<float>(r.Y);
		const auto dr = static_cast<float>(r.right());
		const auto db = static_cast<float>(r.bottom());
		const auto first = static_cast<WORD>(_rect_vertices.size());

		_rect_vertices.emplace_back(dl, dt, rect.fill);
		_rect_vertices.emplace_back(dr, dt, rect.fill);
		_rect_vertices.emplace_back(dr, db, rect.fill);
		_rect_vertices.emplace_back(dl, db, rect.fill);

		constexpr WORD quad[] = {0, 1, 2, 2, 3, 0};

		for (const auto i : quad)
		{
			_rect_indexes.emplace_back(static_cast<WORD>(first + i));
		}
	}

	if (_rect_vertices.empty()) return;

	const auto vertex_count = static_cast<uint32_t>(_rect_vertices.size());
	const auto index_count = static_cast<uint32_t>(_rect_indexes.size());

	if (!upload(_rect_vertices.data(), vertex_count, _rect_indexes.data(), index_count)) return;

	scene_atom rect_atom = {
		{},
		_canvas->_pixel_shader_solid.Get(),
		core::pixel_format::none,
		render::texture_sampler::point,
		0,
		vertex_count,
		0,
		index_count,
	};

	_scene_atoms.emplace_back(std::move(rect_atom));
}

bool d3d11_vertices::upload(const vertex_2d* vertices, const uint32_t vertex_count, const WORD* indexes,
                            const uint32_t index_count)
{
	auto* const device = _canvas->_f->d3d_device.Get();
	auto* const context = _canvas->_f->d3d_context.Get();

	const auto fill = [device, context](ComPtr<ID3D11Buffer>& buffer, uint32_t& capacity, const void* data,
	                                    const uint32_t bytes, const UINT bind)
	{
		if (!buffer || capacity < bytes)
		{
			// Half as much again, so geometry that grows a little each frame does not make a buffer each frame.
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = bytes + bytes / 2;
			bd.Usage = D3D11_USAGE_DEFAULT;
			bd.BindFlags = bind;

			ComPtr<ID3D11Buffer> grown;

			if (FAILED(device->CreateBuffer(&bd, nullptr, &grown)))
			{
				buffer.Reset();
				capacity = 0;
				return false;
			}

			buffer = grown;
			capacity = bd.ByteWidth;
		}

		const D3D11_BOX box = {0, 0, 0, bytes, 1, 1};
		context->UpdateSubresource(buffer.Get(), 0, &box, data, 0, 0);
		return true;
	};

	return fill(_vertex_buffer, _vertex_capacity, vertices, vertex_count * vertex_stride, D3D11_BIND_VERTEX_BUFFER) &&
	       fill(_index_buffer, _index_capacity, indexes, index_count * static_cast<uint32_t>(sizeof(WORD)),
	            D3D11_BIND_INDEX_BUFFER);
}

// Looked up afresh rather than held: the decode device is made when the first video opens, and by then
// the adapters may have changed - a dock, an external GPU, a driver update.
ComPtr<IDXGIAdapter1> find_adapter_by_luid(const LUID luid)
{
	ComPtr<IDXGIFactory1> factory;

	if ((luid.LowPart == 0 && luid.HighPart == 0) || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
	{
		return {};
	}

	ComPtr<IDXGIAdapter1> adapter;

	for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i)
	{
		DXGI_ADAPTER_DESC1 desc = {};

		if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == luid.LowPart &&
		    desc.AdapterLuid.HighPart == luid.HighPart)
		{
			return adapter;
		}
	}

	return {};
}

// Scoped hold of the decode device's lock. The producer-side copy must run under it, but it is
// released as early as possible (and on every error path) so decoding on the worker thread is not
// serialised behind the render-device work that follows.
class scoped_decode_lock final : core::no_copy
{
	const render::video_picture* _picture;

public:
	explicit scoped_decode_lock(const render::video_picture& picture) : _picture(&picture)
	{
		_picture->lock(_picture->lock_context);
	}

	~scoped_decode_lock() { unlock(); }

	void unlock()
	{
		if (_picture)
		{
			_picture->unlock(_picture->lock_context);
			_picture = nullptr;
		}
	}
};

// The keyed-mutex handoff below runs on the UI thread, so the wait is capped well inside a frame.
// Both keys are owned by this one function, so an uncontended acquire returns immediately.
constexpr uint32_t shared_texture_acquire_ms = 8;

// Whether two interface pointers are one COM object, which only their IUnknown can answer.
static bool same_com_object(IUnknown* const a, IUnknown* const b)
{
	if (!a || !b) return false;

	ComPtr<IUnknown> identity_a;
	ComPtr<IUnknown> identity_b;
	return SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&identity_a))) &&
	       SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&identity_b))) && identity_a == identity_b;
}

render::texture_update_result d3d11_texture::update(const render::video_frame_ptr& frame_in)
{
	render::scope_rendering_func rf(__FUNCTION__);

	// Converted on the decode thread, so presenting it is an upload and nothing more.
	if (const auto prepared = frame_in->prepared_surface())
	{
		return update(prepared);
	}

	auto result = render::texture_update_result::failed;
	const auto info = frame_in->picture();
	_cs = info.color_space;
	_chroma = info.chroma_siting;

	if (info.has_d3d11_texture())
	{
		// https://stackoverflow.com/questions/56863430/how-to-copy-texture-from-context-to-another-context-inside-gpu
		// https://github.com/videolan/vlc/blob/fd72480dfdb3eb30cddb7a06cef60d6b5c29828d/doc/libvlc/d3d11_player.cpp
		const core::sizei src_extent = {(info.width), (info.height)};
		bool shared_texture_valid = false;

		// The frame must carry its decode device's lock, and the renderer must still have a live
		// device; without either there is nothing to bridge, and the frame is refused.
		if (!info.lock || !info.unlock || !_f->d3d_device || !_f->d3d_context)
		{
			return render::texture_update_result::failed;
		}

		// Hold the decode device's lock for the producer-side work only, and release it on every exit
		// path (including the early returns below).
		scoped_decode_lock hwctx_lock(info);

		auto device = _f->d3d_device;
		auto context = _f->d3d_context;

		ComPtr<ID3D11Texture2D> video_texture = static_cast<ID3D11Texture2D*>(info.texture);
		const auto video_texture_index = info.index;

		ComPtr<ID3D11Device> video_device;
		ComPtr<ID3D11DeviceContext> video_context;

		video_texture->GetDevice(&video_device);

		if (!video_device)
		{
			return render::texture_update_result::failed;
		}

		video_device->GetImmediateContext(&video_context);

		if (!video_context)
		{
			return render::texture_update_result::failed;
		}

		D3D11_TEXTURE2D_DESC tex_desc_src = {};
		video_texture->GetDesc(&tex_desc_src);

		core::sizei texture_extent = {static_cast<int>(tex_desc_src.Width), static_cast<int>(tex_desc_src.Height)};

		auto video_tex_format = tex_desc_src.Format == DXGI_FORMAT_P010 ? core::pixel_format::p010
		                                                                : core::pixel_format::nv12;

		// The shader samples NV12 and P010 and nothing else. Every other decoder layout was being
		// claimed as NV12 and drawn with the wrong planes - and where a compatible shared texture
		// was already built, no rebuild was triggered either, so the previous stream's frame stayed
		// on screen. Refusing the bridge sends the frame down the CPU path, which converts whatever
		// the decoder actually produced.
		const auto format_supported = tex_desc_src.Format == DXGI_FORMAT_P010 ||
		                              tex_desc_src.Format == DXGI_FORMAT_NV12;

		// The same refusal where this device cannot sample the planes, or its driver has already
		// faulted on them: those close the YUV gates, and a hardware picture then has to arrive
		// packed like every other one. Sharing it anyway built a texture that drew nothing.
		const auto format_sampled = video_tex_format == core::pixel_format::p010 ? render::p010_textures_enabled
		                                                                         : render::yuv_textures_enabled;
		const auto format_bridged = format_supported && format_sampled;

		if (!format_bridged)
		{
			// Noted against the same key the build refusal uses, so it is said once per stream
			// rather than once per frame.
			if (_shared_texture_refused_device != video_device || _shared_texture_refused_dimensions != texture_extent)
			{
				core::log(__FUNCTION__, format_supported
				                            ? std::format("{} video textures are not sampled here - scaling on the CPU",
				                                          to_string(video_tex_format))
				                            : std::format("Unsupported video texture format {} - scaling on the CPU",
				                                          static_cast<uint32_t>(tex_desc_src.Format)));
			}

			_shared_texture_refused_device = video_device;
			_shared_texture_refused_dimensions = texture_extent;
			_shared_texture_refused_format = video_tex_format;
			frame_in->request_cpu_frames();
		}

		if (video_texture_index >= tex_desc_src.ArraySize)
		{
			core::log(__FUNCTION__, std::format("Video texture index {} exceeds array size {}", video_texture_index,
			                                    tex_desc_src.ArraySize));
			return render::texture_update_result::failed;
		}

		// Decoded on the render device itself: one copy, from the decoder's slice into the texture the scene
		// draws, ordered after the decode by the device's own command stream and taken under the decoder's
		// lock like any other use of its surfaces. A decoder on a device of its own needs the bridge below:
		// two copies through a texture shared between the devices, with a keyed mutex and a flush each frame.
		if (format_bridged && same_com_object(video_device.Get(), device.Get()))
		{
			release_shared_chain();

			if (!_texture || _poolable || _dimensions != texture_extent || _format != video_tex_format)
			{
				D3D11_TEXTURE2D_DESC desc = tex_desc_src;
				desc.MipLevels = 1;
				desc.ArraySize = 1;
				desc.Usage = D3D11_USAGE_DEFAULT;
				desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				desc.CPUAccessFlags = 0;
				desc.MiscFlags = 0;

				// Made in the decoder's own layout rather than as a plain texture, so never pooled.
				release_texture();
				ComPtr<ID3D11Texture2D> picture;

				if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &picture)))
				{
					_texture = picture;
					_dimensions = texture_extent;
					_format = video_tex_format;
					result = render::texture_update_result::tex_created;
				}
			}
			else
			{
				result = render::texture_update_result::tex_updated;
			}

			// Asked before the copy: a device that will not view this format refuses it on every frame, and
			// a texture with no view draws nothing.
			if (result != render::texture_update_result::failed && binding())
			{
				context->CopySubresourceRegion(_texture.Get(), 0, 0, 0, 0, video_texture.Get(),
				                               static_cast<uint32_t>(video_texture_index), nullptr);
				_src_extent = src_extent;
			}
			else
			{
				if (_shared_texture_refused_device != video_device ||
				    _shared_texture_refused_dimensions != texture_extent ||
				    _shared_texture_refused_format != video_tex_format)
				{
					core::log(__FUNCTION__,
					          std::format("{} video texture refused by the render device - scaling on the CPU",
					                      to_string(video_tex_format)));
				}

				_shared_texture_refused_device = video_device;
				_shared_texture_refused_dimensions = texture_extent;
				_shared_texture_refused_format = video_tex_format;
				release_texture();
				result = render::texture_update_result::failed;
				frame_in->request_cpu_frames();
			}

			hwctx_lock.unlock();
		}
		else
		{
			// The decode device is part of the key: a second video decodes on its own FFmpeg device,
			// and reusing a producer copy owned by the previous device makes CopySubresourceRegion a
			// cross-device call that the runtime rejects, leaving stale frames on screen.
			const auto build_already_refused = !format_bridged ||
			                                   (_shared_texture_refused_device == video_device &&
			                                    _shared_texture_refused_dimensions == texture_extent &&
			                                    _shared_texture_refused_format == video_tex_format);

			if (!build_already_refused &&
			    (!_shared_texture || !_shared_texture_render || _shared_texture_device != video_device ||
			     _shared_texture_dimensions != texture_extent || _shared_texture_format != video_tex_format))
			{
				_shared_texture.Reset();
				_shared_texture_render.Reset();
				_shared_producer_mutex.Reset();
				_shared_consumer_mutex.Reset();
				_shared_texture_device.Reset();

				D3D11_TEXTURE2D_DESC texDesc = tex_desc_src;
				texDesc.BindFlags = D3D11_BIND_DECODER;
				texDesc.Usage = D3D11_USAGE_DEFAULT;
				texDesc.ArraySize = 1;
				texDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

				ComPtr<ID3D11Texture2D> shared_texture;
				auto hr = video_device->CreateTexture2D(&texDesc, nullptr, &shared_texture);

				// Open the shared texture on the render device once and cache the opened
				// resource plus both keyed mutexes. CreateSharedHandle / OpenSharedResource1
				// are expensive kernel operations - doing them here (only on resize/format
				// change) instead of per frame is the key win over the original code.
				ComPtr<IDXGIResource1> shared_resource;
				HANDLE shared_handle = nullptr;

				if (SUCCEEDED(hr)) hr = shared_texture.As(&shared_resource);
				if (SUCCEEDED(hr))
					hr = shared_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr,
					                                         &shared_handle);

				ComPtr<ID3D11Device1> device1;
				if (SUCCEEDED(hr))
					hr = device->QueryInterface(__uuidof(ID3D11Device1),
					                            std::bit_cast<LPVOID*>(device1.GetAddressOf()));

				ComPtr<ID3D11Texture2D> render_texture;
				if (SUCCEEDED(hr))
					hr = device1->OpenSharedResource1(shared_handle, __uuidof(ID3D11Texture2D),
					                                  std::bit_cast<void**>(render_texture.GetAddressOf()));

				if (shared_handle) CloseHandle(shared_handle);

				ComPtr<IDXGIKeyedMutex> producer_mutex;
				ComPtr<IDXGIKeyedMutex> consumer_mutex;
				if (SUCCEEDED(hr)) hr = shared_texture.As(&producer_mutex);
				if (SUCCEEDED(hr)) hr = render_texture.As(&consumer_mutex);

				if (SUCCEEDED(hr))
				{
					_shared_texture = shared_texture;
					_shared_texture_render = render_texture;
					_shared_producer_mutex = producer_mutex;
					_shared_consumer_mutex = consumer_mutex;
					_shared_texture_dimensions = texture_extent;
					_shared_texture_format = video_tex_format;
					_shared_texture_device = video_device;
					_shared_texture_refused_format = core::pixel_format::none;
					_shared_texture_refused_device.Reset();
					release_texture(); // force the render-side SRV texture to be recreated below

					// The decoder's surface pool is one texture array allocated in full when the stream
					// opens, and it is the largest single allocation playback makes. Reported here
					// because this is the only point that can see how many surfaces it really has.
					const int64_t bytes_per_sample = video_tex_format == core::pixel_format::p010 ? 2 : 1;
					const auto surface_bytes = static_cast<int64_t>(tex_desc_src.Width) * tex_desc_src.Height * 3 *
					                           bytes_per_sample / 2;

					core::log(__FUNCTION__, std::format("Video decode pool {} x {} x {} surfaces = {}",
					                                    tex_desc_src.Width, tex_desc_src.Height, tex_desc_src.ArraySize,
					                                    platform::format_size(
															core::file_size(surface_bytes * tex_desc_src.ArraySize))));
				}
				else
				{
					// The cross-device bridge this whole path exists for is unavailable. Say so once: without
					// a line here the picture simply stops, with nothing to attribute it to. The refusal is
					// remembered against this key so the attempt is not repeated per frame, and the CPU
					// fallback below is what keeps video on screen - until the decode thread, asked here,
					// starts downloading the frames itself and this thread only uploads them.
					_shared_texture_refused_device = video_device;
					_shared_texture_refused_dimensions = texture_extent;
					_shared_texture_refused_format = video_tex_format;
					frame_in->request_cpu_frames();

					core::log(__FUNCTION__,
					          std::format("Video shared texture unavailable (0x{:08x}) - scaling on the CPU",
					                      static_cast<uint32_t>(hr)));
				}
			}

			if (format_bridged && _shared_texture && _shared_producer_mutex)
			{
				// IDXGIKeyedMutex::AcquireSync returns WAIT_TIMEOUT (0x102) and WAIT_ABANDONED
				// (0x80) as *success* HRESULTs, so it must be tested against S_OK - anything else
				// means the mutex is not held and the copy below must not run.
				//
				// This runs on the UI thread, so the wait must stay well inside a frame. The producer
				// and consumer keys are handed back and forth by this one function, so an uncontended
				// acquire completes immediately; anything longer means the chain is wedged and the
				// recovery path below is the right answer, not a stall.
				if (_shared_producer_mutex->AcquireSync(0, shared_texture_acquire_ms) == S_OK)
				{
					video_context->CopySubresourceRegion(_shared_texture.Get(), 0, 0, 0, 0, video_texture.Get(),
					                                     static_cast<uint32_t>(video_texture_index), nullptr);
					video_context->Flush();
					shared_texture_valid = _shared_producer_mutex->ReleaseSync(1) == S_OK;

					if (!shared_texture_valid)
					{
						// The mutex is still held at key 0, so every later frame would block for the
						// full acquire timeout on the UI thread. Drop the chain and rebuild it.
						core::log(__FUNCTION__, "Video shared texture release failed - recreating");
						_shared_texture.Reset();
						_shared_texture_render.Reset();
						_shared_producer_mutex.Reset();
						_shared_consumer_mutex.Reset();
						_shared_texture_device.Reset();
						_shared_texture_format = core::pixel_format::none;
					}
				}
				else
				{
					// The mutex was left in an unexpected state (timeout or abandoned). Drop the
					// shared chain so the next frame rebuilds it instead of stalling video forever.
					core::log(__FUNCTION__, "Video shared texture mutex unavailable - recreating");
					_shared_texture.Reset();
					_shared_texture_render.Reset();
					_shared_producer_mutex.Reset();
					_shared_consumer_mutex.Reset();
					_shared_texture_device.Reset();
					_shared_texture_format = core::pixel_format::none;
				}
			}

			hwctx_lock.unlock();

			if (shared_texture_valid && _shared_texture_render && _shared_consumer_mutex)
			{
				// The producer released to key 1, so a failure here leaves the mutex held at a key nobody
				// waits on. Drop the chain rather than stalling the UI thread on every later frame.
				if (_shared_consumer_mutex->AcquireSync(1, shared_texture_acquire_ms) != S_OK)
				{
					core::log(__FUNCTION__, "Video shared texture consumer mutex unavailable - recreating");
					_shared_texture.Reset();
					_shared_texture_render.Reset();
					_shared_producer_mutex.Reset();
					_shared_consumer_mutex.Reset();
					_shared_texture_device.Reset();
					_shared_texture_format = core::pixel_format::none;
				}
				else
				{
					// The key the chain was built for, held here because a failed release below drops it.
					const auto bridge_device = _shared_texture_device;
					const auto bridge_dimensions = _shared_texture_dimensions;
					const auto bridge_format = _shared_texture_format;
					auto bridge_refused = false;

					if (!_texture || _dimensions != _shared_texture_dimensions || _format != _shared_texture_format)
					{
						D3D11_TEXTURE2D_DESC tex_desc_render = {};
						_shared_texture_render->GetDesc(&tex_desc_render);

						D3D11_TEXTURE2D_DESC texDesc2 = tex_desc_render;
						texDesc2.BindFlags = D3D11_BIND_SHADER_RESOURCE;
						texDesc2.ArraySize = 1;
						texDesc2.MiscFlags = 0;

						ComPtr<ID3D11Texture2D> texture2;
						if (SUCCEEDED(device->CreateTexture2D(&texDesc2, nullptr, &texture2)))
						{
							context->CopyResource(texture2.Get(), _shared_texture_render.Get());

							// Made from the decoder's surface rather than as a plain texture, so never pooled.
							release_texture();
							_texture = texture2;
							_dimensions = _shared_texture_dimensions;
							_src_extent = src_extent;
							_format = _shared_texture_format;
							_orientation = info.orientation;
							result = render::texture_update_result::tex_created;
						}

						// Asked now rather than at the first draw. A render device that will not hold or view
						// this format refuses it on every frame, and a texture with no view draws nothing.
						if (result == render::texture_update_result::failed || !binding())
						{
							release_texture();
							result = render::texture_update_result::failed;
							bridge_refused = true;
						}
					}
					else
					{
						context->CopyResource(_texture.Get(), _shared_texture_render.Get());
						_src_extent = src_extent;
						result = render::texture_update_result::tex_updated;
					}

					// Symmetrical with the producer release above: a failed release leaves the mutex held
					// at key 1, which the producer never waits on, so every later frame would time out.
					if (_shared_consumer_mutex->ReleaseSync(0) != S_OK)
					{
						core::log(__FUNCTION__, "Video shared texture consumer release failed - recreating");
						_shared_texture.Reset();
						_shared_texture_render.Reset();
						_shared_producer_mutex.Reset();
						_shared_consumer_mutex.Reset();
						_shared_texture_device.Reset();
						_shared_texture_format = core::pixel_format::none;
					}

					if (bridge_refused)
					{
						// Remembered like a refused build, and the chain dropped with it, so the decode device
						// stops copying into a texture nothing presents. The decode thread prepares the
						// pictures from here on.
						core::log(__FUNCTION__,
						          std::format("{} video texture refused by the render device - scaling on the CPU",
						                      to_string(bridge_format)));
						_shared_texture_refused_device = bridge_device;
						_shared_texture_refused_dimensions = bridge_dimensions;
						_shared_texture_refused_format = bridge_format;
						_shared_texture.Reset();
						_shared_texture_render.Reset();
						_shared_producer_mutex.Reset();
						_shared_consumer_mutex.Reset();
						_shared_texture_device.Reset();
						_shared_texture_format = core::pixel_format::none;
						frame_in->request_cpu_frames();
					}
				}
			}
		}
	}

	if (result != render::texture_update_result::failed)
	{
		// The planes were shared as decoded, so an HDR picture still needs its cube.
		tone_map(info.tone_map);
	}
	else
	{
		// Either a software-decoded frame, or a hardware frame whose shared-texture chain the driver
		// refused. The scaler downloads a hardware frame itself, so both reach a picture here - this
		// is the last fallback, and drawing nothing is never the better answer.
		if (!_scaler && render::make_surface_scaler) _scaler = render::make_surface_scaler();

		auto surface = std::make_shared<core::surface>();
		if (_scaler && _scaler->scale_surface(*frame_in, surface))
		{
			result = update(surface);
		}
	}

	if (result != render::texture_update_result::failed && _orientation != info.orientation)
	{
		_orientation = info.orientation;
	}

	return result;
}

core::sizei d3d11_draw_context_impl::measure_string(const std::string_view text, const core::sizei s,
                                                    const render::font_face font, const render::text_style style)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	return text_renderer(font).measure_text(text, s, style);
}

int d3d11_draw_context_impl::line_height(const render::font_face font)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	return text_renderer(font).line_height();
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

static bool is_planar_format(const core::pixel_format fmt)
{
	return fmt == core::pixel_format::nv12 || fmt == core::pixel_format::p010;
}

// Whether a caller's buffer holds every byte an upload reads: rows of cx samples at its stride, a planar
// picture's half-height chroma rows following its luma rows. The driver would read past a shorter one, where
// the fault looks like the driver's own - and for a planar picture would close the YUV gate for good.
static bool upload_fits(const core::sizei dims, const core::pixel_format fmt, const size_t stride,
                        const size_t buffer_size)
{
	if (dims.cx < 1 || dims.cy < 1) return false;

	const auto row = static_cast<size_t>(dims.cx) * static_cast<size_t>(core::bytes_per_pixel(fmt));
	const auto luma_rows = static_cast<size_t>(dims.cy);
	const auto rows = is_planar_format(fmt) ? luma_rows + luma_rows / 2 : luma_rows;

	if (stride < row || stride > std::numeric_limits<UINT>::max()) return false;
	if (rows - 1 > (std::numeric_limits<size_t>::max() - row) / stride) return false;
	return buffer_size >= stride * (rows - 1) + row;
}

static void log_planar_upload_crash(const core::pixel_format fmt)
{
	core::log(__FUNCTION__, std::format("{} staging upload ****** crashed ******", to_string(fmt)));
}

// Only swallow access violations from the YUV texture driver paths (try_create_tex and
// try_upload_planar, after the Chromium and Firefox workarounds they cite); let every other exception
// code - and all non-YUV faults - propagate to the global crash handler so real bugs are not hidden.
static int yuv_upload_seh_filter(const bool is_yuv, const unsigned int code)
{
	return (is_yuv && code == EXCEPTION_ACCESS_VIOLATION) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

// Fall back to RGB video/JPEG rendering after a YUV texture driver fault. The application keeps the
// choice at once, through render::on_yuv_fault, so the fallback survives even if the app later crashes
// before a clean shutdown - mirroring the graphics crash-guard durability. There is no option
// offering the latch to the user.
static void disable_yuv_textures()
{
	render::yuv_textures_allowed = false;
	if (render::on_yuv_fault) render::on_yuv_fault();
	render::yuv_textures_enabled = false;
	render::p010_textures_enabled = false;
}

// Every texture is made empty and filled afterwards. Given its pixels, CreateTexture2D crashed on older
// Intel drivers (Firefox bug 1221348) and is unreliable on Intel's D3D11 drivers to Gen12 (Chromium's
// dont_use_d3d11_initial_data); SDL never passes them.
static HRESULT try_create_tex(ID3D11Device* pDevice, const D3D11_TEXTURE2D_DESC& desc, ID3D11Texture2D** t)
{
	__try
	{
		return pDevice->CreateTexture2D(&desc, nullptr, t);
	}
	__except (
		yuv_upload_seh_filter(desc.Format == DXGI_FORMAT_NV12 || desc.Format == DXGI_FORMAT_P010, GetExceptionCode()))
	{
		// Ensure we don't return a partially initialized texture on exception
		if (t && *t)
		{
			(*t)->Release();
			*t = nullptr;
		}
		disable_yuv_textures();
		core::log(__FUNCTION__, "Exception caught in CreateTexture2D, YUV disabled");
	}

	return E_FAIL;
}

// Writes a planar picture into a mapped staging texture at the driver's own row pitch - chroma rows after
// luma rows, as Direct3D lays NV12 and P010 out - then copies it into target on the GPU. SDL fills every
// texture this way, and Chromium fills planar ones this way on the old Intel drivers whose UpdateSubresource
// faults on them (crbug.com/344109884), so no driver reads the caller's buffer. A fault closes the YUV gate.
static HRESULT try_upload_planar(ID3D11DeviceContext* context, ID3D11Texture2D* target, ID3D11Texture2D* staging,
                                 const core::pixel_format fmt, const size_t row_bytes, const size_t rows,
                                 const uint8_t* pixels, const size_t stride)
{
	__try
	{
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const auto hr = context->Map(staging, 0, D3D11_MAP_WRITE, 0, &mapped);
		if (FAILED(hr)) return hr;

		if (!mapped.pData || mapped.RowPitch < row_bytes)
		{
			context->Unmap(staging, 0);
			return E_UNEXPECTED;
		}

		auto* const dst = static_cast<uint8_t*>(mapped.pData);
		for (size_t y = 0; y < rows; ++y) std::memcpy(dst + y * mapped.RowPitch, pixels + y * stride, row_bytes);

		context->Unmap(staging, 0);
		context->CopyResource(target, staging);
		return S_OK;
	}
	__except (yuv_upload_seh_filter(true, GetExceptionCode()))
	{
		log_planar_upload_crash(fmt);
		disable_yuv_textures();
	}

	return E_FAIL;
}

HRESULT d3d11_texture::upload(ID3D11Texture2D* const target, const core::sizei dims, const core::pixel_format format,
                              const uint8_t* const pixels, const size_t stride, const bool streaming)
{
	auto* const context = _f->d3d_context.Get();

	if (!is_planar_format(format))
	{
		// The upload Chromium and Firefox make into a texture made empty.
		context->UpdateSubresource(target, 0, nullptr, pixels, static_cast<UINT>(stride), 0);
		return S_OK;
	}

	auto staging = streaming ? _staging : ComPtr<ID3D11Texture2D>{};

	if (!staging)
	{
		D3D11_TEXTURE2D_DESC desc = {};
		target->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		desc.MiscFlags = 0;

		const auto hr = try_create_tex(_f->d3d_device.Get(), desc, &staging);
		if (FAILED(hr)) return hr;
	}

	const auto row_bytes = static_cast<size_t>(dims.cx) * static_cast<size_t>(core::bytes_per_pixel(format));
	const auto luma_rows = static_cast<size_t>(dims.cy);
	const auto hr = try_upload_planar(context, target, staging.Get(), format, row_bytes, luma_rows + luma_rows / 2,
	                                  pixels, stride);

	// Kept for the next frame of a stream; a single picture's copy goes, so a still does not hold two.
	_staging = SUCCEEDED(hr) && streaming ? staging : nullptr;
	return hr;
}

render::texture_update_result d3d11_texture::update(const core::sizei dims, const core::pixel_format fmt,
                                                    const core::orientation orientation, const uint8_t* pixels,
                                                    const size_t stride, const size_t buffer_size)
{
	render::scope_rendering_func rf(__FUNCTION__);
	auto result = render::texture_update_result::failed;

	core::assert_true(platform::is_ui_thread());

	const auto cx = dims.cx;
	const auto cy = dims.cy;
	const auto is_yuv = is_planar_format(fmt);

	// A driver that faulted on a planar upload, in this run or an earlier one, is not asked again.
	if (is_yuv && !render::yuv_textures_allowed) return result;

	if (is_yuv)
	{
		const auto has_valid_dims = cx == (cx & ~1) && cy == (cy & ~1) && cx >= 2 && cy >= 2;

		core::assert_true(has_valid_dims);

		if (!has_valid_dims)
		{
			return result;
		}
	}

	auto* const device = _f->d3d_device.Get();
	auto* const context = _f->d3d_context.Get();

	if (!device || !context)
	{
		// downgrade_to_software() releases the device, so this can be reached with a null
		// device while textures are still being updated. The access violation would be raised
		// inside try_create_tex, where yuv_upload_seh_filter would misread it as a driver
		// fault and durably clear the YUV latch.
		return result;
	}

	const auto has_pixels = pixels && stride;

	if (has_pixels && !upload_fits(dims, fmt, stride, buffer_size))
	{
		core::log(__FUNCTION__, std::format("{} ({} x {}) upload refused: {} bytes at stride {} are too few",
		                                    to_string(fmt), cx, cy, buffer_size, stride));
		return result;
	}

	if (!_texture || _format != fmt || dims != _dimensions || _mipped)
	{
		// The texture of the old shape is of no more use here, but may be to another texture.
		release_texture();

		// Overwriting a released texture of this shape costs a fraction of making one. Only with
		// pixels to overwrite it with: a texture made without them would show the last picture.
		if (has_pixels && _f->texture_pool)
		{
			auto reused = _f->texture_pool->take(dims, fmt);

			if (reused.texture && SUCCEEDED(upload(reused.texture.Get(), dims, fmt, pixels, stride, false)))
			{
				_texture = std::move(reused.texture);
				_dimensions = dims;
				_format = fmt;
				_poolable = true;

				if (reused.views)
				{
					_binding.views = std::move(reused.views);
					_binding.tone_map = _tone_map_view;
					_binding_source = _texture.Get();
					_binding_format = fmt;
				}

				core::bump(render::gpu_perf.textures_reused);
				// Created as far as the caller can tell: a scene drawn before this holds the old binding.
				result = render::texture_update_result::tex_created;
			}
		}

		if (!_texture && !(is_yuv && !render::yuv_textures_allowed))
		{
			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = cx;
			desc.Height = cy;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = to_format(fmt);
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

			ComPtr<ID3D11Texture2D> t;
			auto hr = try_create_tex(device, desc, &t);
			const auto made = SUCCEEDED(hr);
			if (made && has_pixels) hr = upload(t.Get(), dims, fmt, pixels, stride, false);

			if (SUCCEEDED(hr))
			{
				_texture = t;
				_dimensions = {cx, cy};
				_format = fmt;
				_poolable = true;
				core::bump(render::gpu_perf.textures_created);
				result = render::texture_update_result::tex_created;
			}
			else
			{
				const auto step = made ? "Filling" : "CreateTexture2D";

				if (hr == E_FAIL)
				{
					core::log(__FUNCTION__,
					          std::format("{} {} ({} x {}) ****** crashed ******", step, to_string(fmt), cx, cy));
				}
				else
				{
					core::log(__FUNCTION__, std::format("{} {} ({} x {}) failed: {:x}", step, to_string(fmt), cx, cy,
					                                    static_cast<uint32_t>(hr)));
				}
			}
		}
	}
	else if (has_pixels)
	{
		const auto hr = upload(_texture.Get(), _dimensions, _format, pixels, stride, true);
		result = SUCCEEDED(hr) ? render::texture_update_result::tex_updated : render::texture_update_result::failed;

		if (FAILED(hr) && hr != E_FAIL)
		{
			core::log(__FUNCTION__, std::format("Updating {} ({} x {}) failed: {:x}", to_string(fmt), cx, cy,
			                                    static_cast<uint32_t>(hr)));
		}
	}

	if (result != render::texture_update_result::failed)
	{
		++_update_count;
		if (_orientation != orientation) _orientation = orientation;
	}

	return result;
}

bool d3d11_texture::ensure_mipped()
{
	if (_mipped) return true;
	if (_update_count != 1 || !_texture || _dimensions.cx < 4 || _dimensions.cy < 4) return false;
	if (_format != core::pixel_format::bgra8 && _format != core::pixel_format::bgrx8) return false;

	auto* const device = _f ? _f->d3d_device.Get() : nullptr;
	auto* const context = _f ? _f->d3d_context.Get() : nullptr;
	if (!device || !context) return false;

	// CopySubresourceRegion requires source and destination formats in the same DXGI format family;
	// B8G8R8X8_UNORM and B8G8R8A8_UNORM are not compatible, so keep the texture's exact format and
	// verify the device supports render-target mip autogen for it.
	const auto dxgi_fmt = to_format(_format);
	UINT support = 0;
	constexpr UINT needed = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
	                        D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_MIP_AUTOGEN;
	if (FAILED(device->CheckFormatSupport(dxgi_fmt, &support)) || (support & needed) != needed) return false;

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = static_cast<UINT>(_dimensions.cx);
	desc.Height = static_cast<UINT>(_dimensions.cy);
	desc.MipLevels = 0;
	desc.ArraySize = 1;
	desc.Format = dxgi_fmt;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

	ComPtr<ID3D11Texture2D> mipped;
	if (FAILED(try_create_tex(device, desc, &mipped)) || !mipped) return false;

	context->CopySubresourceRegion(mipped.Get(), 0, 0, 0, 0, _texture.Get(), 0, nullptr);

	auto next_binding = make_texture_binding(device, mipped.Get(), _format);
	if (!next_binding) return false;

	context->GenerateMips(next_binding.id());

	// Return the original single-mip texture to the pool before swapping in the mipped copy.
	release_texture();
	_texture = std::move(mipped);
	_binding = std::move(next_binding);
	_binding.tone_map = _tone_map_view;
	_binding_source = _texture.Get();
	_binding_format = _format;
	_poolable = false;
	_mipped = true;
	core::bump(render::gpu_perf.textures_created);
	return true;
}

void d3d11_texture::tone_map(const core::tone_map_lut_ptr& lut)
{
	if (lut == _tone_map_source) return;

	_tone_map_source = lut;
	_tone_map_view.Reset();

	auto* const device = _f ? _f->d3d_device.Get() : nullptr;
	auto* const context = _f ? _f->d3d_context.Get() : nullptr;

	if (lut && device && context && lut->size > 1 &&
	    lut->rgba.size() >= static_cast<size_t>(lut->size) * lut->size * lut->size * 4)
	{
		const auto n = static_cast<UINT>(lut->size);

		D3D11_TEXTURE3D_DESC desc = {};
		desc.Width = n;
		desc.Height = n;
		desc.Depth = n;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		const UINT row_pitch = n * 4 * static_cast<UINT>(sizeof(uint16_t));

		// Made empty and filled, as every texture here is (try_create_tex says why).
		ComPtr<ID3D11Texture3D> cube;
		auto hr = device->CreateTexture3D(&desc, nullptr, &cube);
		if (SUCCEEDED(hr))
		{
			context->UpdateSubresource(cube.Get(), 0, nullptr, lut->rgba.data(), row_pitch, row_pitch * n);
			hr = device->CreateShaderResourceView(cube.Get(), nullptr, &_tone_map_view);
		}

		if (FAILED(hr))
		{
			// Drawn without its cube the picture is shown as SDR, as before tone mapping existed.
			core::log(__FUNCTION__, std::format("HDR tone map cube refused {:x}", static_cast<uint32_t>(hr)));
			_tone_map_view.Reset();
		}
	}

	if (_binding) _binding.tone_map = _tone_map_view;
}

render::texture_update_result d3d11_texture::update(const core::const_surface_ptr& s)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (core::is_valid(s))
	{
		const auto fmt = s->format();
		_cs = s->color_space();
		_chroma = s->chroma_siting();

		// Surfaces decoded before the gate closed are still cached, so convert them here rather than
		// ask a driver that has already faulted for another YUV texture.
		if (!render::yuv_textures_enabled && (fmt == core::pixel_format::nv12 || fmt == core::pixel_format::p010))
		{
			if (!_scaler && render::make_surface_scaler) _scaler = render::make_surface_scaler();

			const auto converted = std::make_shared<core::surface>();

			if (!_scaler || !_scaler->convert_yuv_surface(*s, converted))
			{
				return render::texture_update_result::failed;
			}

			tone_map(nullptr);
			return update(converted->dimensions(), converted->format(), converted->orientation(), converted->pixels(),
			              converted->stride(), converted->size());
		}

		tone_map(core::is_packed(fmt) ? nullptr : s->tone_map());
		return update(s->dimensions(), fmt, s->orientation(), s->pixels(), s->stride(), s->size());
	}

	return render::texture_update_result::failed;
}

// A mip chain is what lets the panorama shader minify thousands of pixels of sphere into a viewport
// without aliasing, and it is the reason the projection needs packed pixels: the planar video
// formats are neither render targets nor mipmappable, so GenerateMips has nothing to work with.
render::texture_update_result d3d11_texture::update_mipped(const core::const_surface_ptr& s)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (!core::is_valid(s) || !core::is_packed(s->format())) return render::texture_update_result::failed;

	auto* const device = _f ? _f->d3d_device.Get() : nullptr;
	auto* const context = _f ? _f->d3d_context.Get() : nullptr;

	if (!device || !context) return render::texture_update_result::failed;

	const auto dims = s->dimensions();

	if (dims.cx < 1 || dims.cy < 1) return render::texture_update_result::failed;

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = dims.cx;
	desc.Height = dims.cy;
	// Zero asks for the full chain down to 1x1, which the runtime allocates and GenerateMips fills.
	desc.MipLevels = 0;
	desc.ArraySize = 1;
	// Always the alpha format: the chain is built by rendering, and the alpha-less variant is not
	// guaranteed to be a render target. The shader ignores the sampled alpha for the same reason a
	// packed decode of an opaque photograph cannot be trusted to carry one.
	desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

	ComPtr<ID3D11Texture2D> t;

	// No initial data: a request for the full chain would need every level supplied, so level 0 is
	// written afterwards and the rest generated from it.
	if (FAILED(try_create_tex(device, desc, &t)) || !t)
	{
		return render::texture_update_result::failed;
	}

	context->UpdateSubresource(t.Get(), 0, nullptr, s->pixels(), static_cast<UINT>(s->stride()), 0);

	// A chain of levels that renders into itself is not the plain kind the pool keeps.
	release_texture();
	_texture = std::move(t);
	_format = core::pixel_format::bgra8;
	_dimensions = dims;
	_orientation = s->orientation();
	_cs = s->color_space();
	_chroma = s->chroma_siting();
	_src_extent = {};

	const auto& b = binding();

	if (!b)
	{
		// A published texture with no view is one nothing can generate mips for, and the next caller
		// would sample level zero through an anisotropic sampler and alias without saying why.
		release_texture();
		_format = core::pixel_format::none;
		_dimensions = {};
		return render::texture_update_result::failed;
	}

	context->GenerateMips(b.id());
	_mipped = true;
	++_update_count;

	return render::texture_update_result::tex_created;
}

// Cap the shared glyph atlas so a pathological font size cannot grow it without bound. Starting at 512x512
// (256 KB in A8_UNORM) holds the common ASCII + icon glyphs for all six faces without an immediate grow.
constexpr uint32_t max_atlas_xy = 4096u;
constexpr uint32_t initial_atlas_xy = 512u;

d3d11_text_renderer::coords d3d11_text_renderer::find_glyph(const uint16_t c, const DWRITE_GLYPH_RUN* glyph_run)
{
	render::scope_rendering_func rf(__FUNCTION__);
	coords result = {0, 0, 0, 0, 0};

	if (!ensure_font() || !glyph_run || !_atlas)
	{
		return result;
	}

	if (!_atlas->texture)
	{
		_atlas->create_a8_texture(_f, initial_atlas_xy);
	}

	if (!_atlas->texture)
	{
		return result;
	}

	if (_atlas_generation != _atlas->generation)
	{
		_coords.clear();
		_atlas_generation = _atlas->generation;
	}

	const auto key = _glyph_keys.key(glyph_run->fontFace, glyph_run->fontEmSize, c);
	const auto found = _coords.find(key);

	if (found != _coords.cend())
	{
		result = found->second;
	}
	else
	{
		const auto alpha_pixels = _font->render_glyph(c, _spacing, glyph_run);

		if (!alpha_pixels.is_empty())
		{
			const auto cx = alpha_pixels.cx;
			const auto cy = alpha_pixels.cy;

			// The atlas only grows on the vertical test below, so a glyph that is itself wider or
			// taller than the atlas would still be written through a D3D11_BOX outside the
			// resource. Refuse to cache it rather than issue an out-of-bounds UpdateSubresource.
			if (cx > static_cast<int>(max_atlas_xy) || cy > static_cast<int>(max_atlas_xy))
			{
				core::log(__FUNCTION__, std::format("Glyph {}x{} exceeds the font atlas - not cached", cx, cy));
				return result;
			}

			// A row is as tall as the tallest glyph placed in it. The font's line height is no bound:
			// a fallback face can draw taller than the face that asked for it, and a row stepped down
			// by line height wrote the next glyphs over the bottom of that one.
			if (_atlas->next_location.x + cx > static_cast<int>(_atlas->xy_tex))
			{
				_atlas->next_location.x = 0;
				_atlas->next_location.y += _atlas->row_height;
				_atlas->row_height = 0;
			}

			// Out of room: start again in a larger atlas or, at the cap, a fresh one of the same size.
			// Either way the cached glyphs are rasterised again as they are next drawn. Refusing them
			// instead left every glyph not yet seen undrawn for the rest of the session. Vertices
			// already staged keep the atlas they were measured against alive through their binding.
			if (cx > static_cast<int>(_atlas->xy_tex) ||
			    _atlas->next_location.y + cy > static_cast<int>(_atlas->xy_tex))
			{
				auto size = _atlas->xy_tex;

				do
				{
					size = std::min(size * 2u, max_atlas_xy);
				} while (size < max_atlas_xy && (cx > static_cast<int>(size) || cy > static_cast<int>(size)));

				if (size == _atlas->xy_tex)
				{
					core::log(__FUNCTION__, "Font texture atlas full - starting a fresh one");
				}

				_coords.clear();
				_atlas->texture.Reset();
				_atlas->create_a8_texture(_f, size);
				_atlas_generation = _atlas->generation;
			}

			if (!_atlas->texture || _atlas->next_location.x + cx > static_cast<int>(_atlas->xy_tex) ||
			    _atlas->next_location.y + cy > static_cast<int>(_atlas->xy_tex))
			{
				return result;
			}

			const auto x = static_cast<uint32_t>(_atlas->next_location.x);
			const auto y = static_cast<uint32_t>(_atlas->next_location.y);

			D3D11_BOX box = {};
			box.left = x;
			box.top = y;
			box.front = 0;
			box.right = x + alpha_pixels.cx;
			box.bottom = y + alpha_pixels.cy;
			box.back = 1;

			_f->d3d_context->UpdateSubresource(_atlas->texture.Get(), 0, &box, alpha_pixels.pixels.data(),
			                                   alpha_pixels.cx, 0);

			const coords glyph_bounds = {
				x, y, x + cx, y + cy, alpha_pixels.x,
			};

			_coords[key] = result = glyph_bounds;
			_atlas->next_location.x += cx;
			_atlas->row_height = std::max(_atlas->row_height, cy);
		}
		else
		{
			_coords[key] = result = {};
		}
	}

	return result;
}

void d3d11_text_renderer::draw_text(const std::shared_ptr<text_layout_impl>& text, const core::recti bounds,
                                    const core::color clr, const core::color bg, const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	_clr = clr;
	render::clear_text_highlights(_highlights);
	if (!text || !text->_renderer || !ensure_font()) return;
	const auto draw_bg = [this, pad1](const core::recti r, const core::color col)
	{
		_canvas->draw_rounded_rect(r, col, pad1);
	};
	font_renderer::draw(draw_bg, this, text->_layout.Get(), bounds, clr, bg);
}

void d3d11_text_renderer::reset(const std::shared_ptr<d3d11_draw_context_impl>& c, const factories_ptr& f,
                                std::shared_ptr<d3d11_glyph_atlas> atlas, const render::font_face font_type,
                                const int base_font_size, font_renderer_ptr fr)
{
	render::scope_rendering_func rf(__FUNCTION__);
	reset();

	_f = f;
	_canvas = c;
	_atlas = std::move(atlas);
	_atlas_generation = _atlas ? _atlas->generation : 0u;
	_font_type = font_type;
	_base_font_size = base_font_size;
	_font = std::move(fr);
	if (!ensure_font()) return;
	_line_height = _font->calc_line_height();
	_base_line_height = _font->calc_base_line_height();
	_spacing = 2;
}

bool d3d11_text_renderer::ensure_font()
{
	if (!_font && _f)
	{
		_font = _f->font_face(_font_type, _base_font_size);
		if (_font)
		{
			_line_height = _font->calc_line_height();
			_base_line_height = _font->calc_base_line_height();
			if (_spacing == 0) _spacing = 2;
		}
	}

	return _font != nullptr;
}

void d3d11_text_renderer::reset()
{
	render::scope_rendering_func rf(__FUNCTION__);
	_coords.clear();
	_glyph_keys.clear();
	_chars_to_glyphs.clear();
	_atlas.reset();
	_atlas_generation = 0u;
	render::clear_text_highlights(_highlights);
	_spacing = 0;
	_line_height = 0;
	_base_line_height = 0;
}

void d3d11_text_renderer::draw_text(const std::string_view text, const core::recti bounds,
                                    const render::text_style style, const core::color c, const core::color bg,
                                    const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	_clr = c;
	render::clear_text_highlights(_highlights);

	if (ensure_font())
	{
		const auto draw_bg = [this, pad1](const core::recti r, const core::color col)
		{
			_canvas->draw_rounded_rect(r, col, pad1);
		};
		_font->draw(draw_bg, this, text, bounds, style, c, bg);
	}
}

void d3d11_text_renderer::draw_text(const std::string_view text,
                                    const std::span<const render::text_highlight_t> highlights,
                                    const core::recti bounds, const render::text_style style, const core::color clr,
                                    const core::color bg, const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	_clr = clr;

	const auto converted = render::utf8_to_utf16(text, highlights);
	_highlights = converted.highlights;

	if (ensure_font())
	{
		const auto draw_bg = [this, pad1](const core::recti r, const core::color col)
		{
			_canvas->draw_rounded_rect(r, col, pad1);
		};
		_font->draw(draw_bg, this, converted.text, bounds, style, clr, bg, _highlights);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////

HRESULT d3d11_text_renderer::GetPixelsPerDip(void* /*clientDrawingContext*/, FLOAT* pixelsPerDip)
{
	*pixelsPerDip = 1.0f;
	return S_OK;
}

bool render::probe_d3d11_pixel_snapping()
{
	d3d11_text_renderer renderer;
	DWRITE_MATRIX matrix{};
	float scale = 0;
	BOOL disabled = TRUE;
	return renderer.GetCurrentTransform(nullptr, &matrix) == S_OK &&
	       renderer.GetPixelsPerDip(nullptr, &scale) == S_OK &&
	       renderer.IsPixelSnappingDisabled(nullptr, &disabled) == S_OK && matrix.m11 == 1.0f && matrix.m22 == 1.0f &&
	       matrix.m12 == 0.0f && matrix.m21 == 0.0f && matrix.dx == 0.0f && matrix.dy == 0.0f && scale == 1.0f &&
	       !disabled;
}

HRESULT d3d11_text_renderer::DrawGlyphRun(void* /*clientDrawingContext*/, const FLOAT baselineOriginX,
                                          const FLOAT baselineOriginY, DWRITE_MEASURING_MODE /*measuringMode*/,
                                          const DWRITE_GLYPH_RUN* glyphRun,
                                          const DWRITE_GLYPH_RUN_DESCRIPTION* glyphRunDescription,
                                          IUnknown* /*clientDrawingEffect*/)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (glyphRun && _canvas && _atlas)
	{
		const auto client_extent = _canvas->client_extent();
		const auto text_position = glyphRunDescription ? glyphRunDescription->textPosition : 0u;
		const auto text_length = glyphRunDescription ? glyphRunDescription->stringLength : glyphRun->glyphCount;
		const auto* const cluster_map = glyphRunDescription ? glyphRunDescription->clusterMap : nullptr;
		const auto cluster_spans = _highlights.empty()
		                               ? std::vector<render::text_cluster_span>{}
		                               : render::text_cluster_spans_for_glyph_run(glyphRun->glyphCount, cluster_map,
		                                                                          text_length, text_position);

		const core::pointd screen_scale(client_extent.cx, client_extent.cy);
		// find_glyph can grow the atlas, which replaces the texture and invalidates the scale used for
		// every vertex staged so far, so this is tracked and flushed before the change is observed.
		auto tex_scale = core::pointd(_atlas->xy_tex, _atlas->xy_tex);

		// ~136KB of the UI thread's 1MB stack (vertex_2d is 64 bytes). Safe while this stays a leaf
		// call; move to a member buffer if a deeper call chain ever lands underneath it.
		vertex_2d vertices[max_vert_count];
		WORD indexes[max_index_count];

		constexpr auto vert_limit = max_vert_count - 4;
		constexpr auto index_limit = max_index_count - 6;

		auto vertex_count = 0;
		auto index_count = 0;
		const auto ty = floor(baselineOriginY + 0.5f);
		constexpr auto limit_char = -1;
		auto tx = 0.0f; // -_spacing;
		const auto is_left_to_right = (glyphRun->bidiLevel & 0x01) == 0;

		const auto len = glyphRun->glyphCount;
		auto t = _atlas->texture;
		// Held by value for the same reason as tex_scale: growing the atlas replaces both, and the
		// vertices staged so far belong to the atlas they were measured against.
		auto tb = _atlas->atlas_binding(_f);

		for (auto i = 0u; i < len; ++i)
		{
			const auto c = glyphRun->glyphIndices[i];
			const auto ax = glyphRun->glyphAdvances[i];
			const auto coord = find_glyph(c, glyphRun);

			if (t != _atlas->texture)
			{
				if (tb && index_count > 0)
				{
					// font_ps reads only the A8 atlas with no constant buffer; pixel_format::none avoids
					// binding/uploading texture_transform_cbuffer on text draws.
					_canvas->add_scene_atom(tb, _canvas->_pixel_shader_font, core::pixel_format::none,
					                        render::texture_sampler::point, vertices, vertex_count, indexes,
					                        index_count);
				}

				vertex_count = 0;
				index_count = 0;
				t = _atlas->texture;
				tb = _atlas->atlas_binding(_f);
				tex_scale = core::pointd(_atlas->xy_tex, _atlas->xy_tex);
			}

			auto sx = tx;
			auto sy = render::glyph_top_from_baseline(static_cast<float>(ty), _base_line_height, 0.0f);

			if (glyphRun->glyphOffsets)
			{
				sx += glyphRun->glyphOffsets[i].advanceOffset;
				sy = render::glyph_top_from_baseline(static_cast<float>(ty), _base_line_height,
				                                     glyphRun->glyphOffsets[i].ascenderOffset);
			}

			if (is_left_to_right)
			{
				sx = baselineOriginX + sx - _spacing;
			}
			else
			{
				sx = baselineOriginX - sx - ax - _spacing;
			}

			const auto tx1 = coord.tx1;
			const auto ty1 = coord.ty1;
			const auto tx2 = coord.tx2;
			const auto ty2 = coord.ty2;

			const auto w = tx2 - tx1;
			const auto h = ty2 - ty1;

			if (w > 0 && h > 0)
			{
				core::pointd tl(sx, sy);
				core::pointd tr(sx + w, sy);
				core::pointd bl(sx, sy + h);
				core::pointd br(sx + w, sy + h);

				auto clr = _clr;
				if (!_highlights.empty() && i < cluster_spans.size())
				{
					clr = render::text_cluster_color(_clr, cluster_spans[i], _highlights);
				}

				const auto left_color = clr;
				const auto right_color = i == limit_char ? core::color{} : clr;
				const auto pos = vertex_count;

				vertices[vertex_count++].set(bl / screen_scale, core::pointd(tx1, ty2) / tex_scale, left_color);
				vertices[vertex_count++].set(tl / screen_scale, core::pointd(tx1, ty1) / tex_scale, left_color);
				vertices[vertex_count++].set(br / screen_scale, core::pointd(tx2, ty2) / tex_scale, right_color);
				vertices[vertex_count++].set(tr / screen_scale, core::pointd(tx2, ty1) / tex_scale, right_color);

				indexes[index_count++] = static_cast<WORD>(pos + 0);
				indexes[index_count++] = static_cast<WORD>(pos + 1);
				indexes[index_count++] = static_cast<WORD>(pos + 2);
				indexes[index_count++] = static_cast<WORD>(pos + 3);
				indexes[index_count++] = static_cast<WORD>(pos + 2);
				indexes[index_count++] = static_cast<WORD>(pos + 1);

				if (index_count > index_limit || vertex_count > vert_limit)
				{
					if (tb)
					{
						_canvas->add_scene_atom(tb, _canvas->_pixel_shader_font, core::pixel_format::none,
						                        render::texture_sampler::point, vertices, vertex_count, indexes,
						                        index_count);
					}

					vertex_count = 0;
					index_count = 0;
				}
			}

			tx += ax;
		}

		// The remainder is flushed here rather than on the last iteration: the last glyph in a
		// run may contribute no geometry, and folding the flush into that case discarded it.
		if (tb && index_count > 0)
		{
			_canvas->add_scene_atom(tb, _canvas->_pixel_shader_font, core::pixel_format::none,
			                        render::texture_sampler::point, vertices, vertex_count, indexes, index_count);
		}
	}

	return S_OK;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////

void d3d11_draw_context_impl::draw_text(const std::string_view textA, const core::recti bounds,
                                        const render::font_face font, const render::text_style style,
                                        const core::color clr, const core::color bg, const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (clr.a >= 0.01f && _clip_bounds.intersects(bounds))
	{
		text_renderer(font).draw_text(textA, bounds, style, clr, bg, pad1);
	}
}

void d3d11_draw_context_impl::draw_text(const std::string_view text,
                                        const std::span<const render::text_highlight_t> highlights,
                                        const core::recti bounds, const render::font_face font,
                                        const render::text_style style, const core::color clr, const core::color bg,
                                        const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (_clip_bounds.intersects(bounds))
	{
		text_renderer(font).draw_text(text, highlights, bounds, style, clr, bg, pad1);
	}
}

void d3d11_draw_context_impl::draw_text(const render::text_layout_ptr& tl, const core::recti bounds,
                                        const core::color clr, const core::color bg, const int pad1)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (_clip_bounds.intersects(bounds))
	{
		const auto t = render::resource_cast<text_layout_impl, render::resource_backend::dwrite>(tl);

		if (t)
		{
			text_renderer(t->_font).draw_text(t, bounds, clr, bg, pad1);
		}
	}
}

void d3d11_draw_context_impl::draw_border(const core::recti inside, const core::recti outside,
                                          const core::color c_inside, const core::color c_outside)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (c_inside.a >= 0.01f || c_outside.a >= 0.01f)
	{
		const auto ex = static_cast<float>(_client_extent.cx);
		const auto ey = static_cast<float>(_client_extent.cy);

		const auto ol = outside.left / ex;
		const auto ob = outside.bottom / ey;
		const auto ot = outside.top / ey;
		const auto il = inside.left / ex;
		const auto ib = inside.bottom / ey;
		const auto it = inside.top / ey;
		const auto or1 = outside.right / ex;
		const auto ir = inside.right / ex;

		const vertex_2d vertices[] = {

			vertex_2d(ol, ob, c_outside),  vertex_2d(ol, ot, c_outside),  vertex_2d(il, ib, c_inside),
			vertex_2d(il, it, c_inside),   vertex_2d(or1, ot, c_outside), vertex_2d(ir, it, c_inside),
			vertex_2d(or1, ob, c_outside), vertex_2d(ir, ib, c_inside),
		};

		const WORD indexes[] = {

			0, 1, 2, 2, 1, 3, 1, 4, 3, 3, 4, 5, 4, 6, 5, 5, 6, 7, 6, 0, 7, 7, 0, 2,
		};

		add_scene_atom({}, _pixel_shader_solid, core::pixel_format::none, render::texture_sampler::point, vertices,
		               std::size(vertices), indexes, std::size(indexes));
	}
}

core::recti d3d11_draw_context_impl::clip_bounds() const
{
	return _clip_bounds;
}

void d3d11_draw_context_impl::clip_bounds(const core::recti bounds)
{
	_clip_stack.emplace_back(_clip_bounds);
	_clip_bounds = _clip_bounds.intersection(bounds);
}

void d3d11_draw_context_impl::restore_clip()
{
	if (!_clip_stack.empty())
	{
		_clip_bounds = _clip_stack.back();
		_clip_stack.pop_back();
	}
}

void d3d11_draw_context_impl::clear(const core::color c)
{
	render::scope_rendering_func rf(__FUNCTION__);
	draw_rect(_client_extent, c);
}

void d3d11_draw_context_impl::draw_rounded_rect(const core::recti bounds_in, const core::color c, const int radius)
{
	render::scope_rendering_func rf(__FUNCTION__);
	const auto c_outside = c;
	const auto c_inside = c.emphasize();

	if (c_outside.a >= 0.01f || c_inside.a >= 0.01f)
	{
		const auto ex = static_cast<float>(_client_extent.cx);
		const auto ey = static_cast<float>(_client_extent.cy);

		const auto bounds = bounds_in.inflate(2);
		const auto inside = bounds_in.inflate(std::max(-bounds_in.width(), -radius));

		const auto ol = bounds.left / ex;
		const auto ob = bounds.bottom / ey;
		const auto ot = bounds.top / ey;
		const auto il = inside.left / ex;
		const auto ib = inside.bottom / ey;
		const auto it = inside.top / ey;
		const auto or1 = bounds.right / ex;
		const auto ir = inside.right / ex;

		const vertex_2d vertices[] = {

			vertex_2d(ol, ot, -1.0f, -1.0f, c_outside), vertex_2d(il, ot, 0.0f, -1.0f, c_inside),
			vertex_2d(il, it, 0.0f, 0.0f, c_inside),    vertex_2d(ol, it, -1.0f, 0.0f, c_inside),

			vertex_2d(ir, ot, 0.0f, -1.0f, c_inside),   vertex_2d(or1, ot, 1.0f, -1.0f, c_outside),
			vertex_2d(or1, it, 1.0f, 0.0f, c_inside),   vertex_2d(ir, it, 0.0f, 0.0f, c_inside),

			vertex_2d(ir, ib, 0.0f, 0.0f, c_inside),    vertex_2d(or1, ib, 1.0f, 0.0f, c_inside),
			vertex_2d(or1, ob, 1.0f, 1.0f, c_outside),  vertex_2d(ir, ob, 0.0f, 1.0f, c_inside),

			vertex_2d(ol, ib, -1.0f, 0.0f, c_inside),   vertex_2d(il, ib, 0.0f, 0.0f, c_inside),
			vertex_2d(il, ob, 0.0f, 1.0f, c_inside),    vertex_2d(ol, ob, -1.0f, 1.0f, c_outside),
		};

		constexpr WORD indexes[] = {

			0,  1,  2,  2,  3,  0,

			1,  4,  7,  7,  2,  1,

			4,  5,  6,  6,  7,  4,

			7,  6,  9,  9,  8,  7,

			8,  9,  10, 10, 11, 8,

			13, 8,  11, 11, 14, 13,

			12, 13, 14, 14, 15, 12,

			3,  2,  13, 13, 12, 3,

			2,  7,  8,  8,  13, 2,
		};

		add_scene_atom({}, _pixel_shader_circle, core::pixel_format::none, render::texture_sampler::point, vertices,
		               std::size(vertices), indexes, std::size(indexes));
	}
}

void d3d11_draw_context_impl::draw_rect(const core::recti bounds, const core::color c)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	if (c.a < 0.01f) return;

	const auto r = static_cast<core::quadd>(bounds).scale(_client_extent);

	const vertex_2d vertices[] = {

		vertex_2d(r[0], c),
		vertex_2d(r[1], c),
		vertex_2d(r[2], c),
		vertex_2d(r[3], c),
	};

	constexpr WORD indexes[] = {

		0, 1, 2, 2, 3, 0};

	add_scene_atom({}, _pixel_shader_solid, core::pixel_format::none, render::texture_sampler::point, vertices,
	               std::size(vertices), indexes, std::size(indexes));
}

static core::pointd d3d_normalised_point(const core::pointd p, const core::sizei extent)
{
	return {p.X / std::max(1, extent.cx), p.Y / std::max(1, extent.cy)};
}

static core::color d3d_alpha(const core::color c, const float factor)
{
	return {c.r, c.g, c.b, c.a * factor};
}

// A vertex of a polygon's mesh coloured by its paint: the start colour in clr and the end in clr2, each with
// the edge's coverage in its alpha, the gradient's coordinates in tex, and in tex_size.x whether they are a
// radial gradient's. polygon_ps.hlsl mixes them as render::paint::at does.
static vertex_2d polygon_vertex(const render::polygon::mesh::vertex& v, const render::paint& paint,
                                const core::sizei extent)
{
	return paint.visit([&](const render::solid_paint& s)
	{ return vertex_2d(d3d_normalised_point(v.position, extent), d3d_alpha(s.color, v.coverage)); },
	                   [&](const render::linear_gradient& g)
	{
		vertex_2d result(d3d_normalised_point(v.position, extent), d3d_alpha(g.start_color, v.coverage));
		const auto end = d3d_alpha(g.end_color, v.coverage);
		result.clr2 = {end.r, end.g, end.b, end.a};
		result.tex = {static_cast<float>(paint.position(v.position)), 0.0f};
		return result;
	}, [&](const render::radial_gradient& g)
	{
		vertex_2d result(d3d_normalised_point(v.position, extent), d3d_alpha(g.centre_color, v.coverage));
		const auto end = d3d_alpha(g.edge_color, v.coverage);
		result.clr2 = {end.r, end.g, end.b, end.a};
		if (g.radius > 1e-6)
		{
			const auto from_centre = (v.position - g.centre) / g.radius;
			result.tex = {static_cast<float>(from_centre.X), static_cast<float>(from_centre.Y)};
			result.tex_size.x = 1.0f;
		}
		else
		{
			result.tex = {1.0f, 0.0f};
		}
		return result;
	});
}

// Hands one part of a polygon's mesh - its vertices from first_vertex to last_vertex and the triangles over
// them - to stage as runs of vertices and the 16-bit indexes into them.
template <typename Stage>
static void polygon_runs(const render::polygon::mesh& mesh, const size_t first_vertex, const size_t last_vertex,
                         const size_t first_index, const size_t last_index, const render::paint& paint,
                         const core::sizei extent, Stage&& stage)
{
	if (last_vertex <= first_vertex || last_index <= first_index) return;

	thread_local std::vector<vertex_2d> vertices;
	thread_local std::vector<WORD> indexes;
	vertices.clear();
	indexes.clear();

	if (last_vertex - first_vertex <= std::numeric_limits<WORD>::max())
	{
		for (auto v = first_vertex; v < last_vertex; ++v)
			vertices.push_back(polygon_vertex(mesh.vertices[v], paint, extent));
		for (auto i = first_index; i < last_index; ++i)
			indexes.push_back(static_cast<WORD>(mesh.indices[i] - first_vertex));
		stage(vertices, indexes);
		return;
	}

	// Too many vertices for 16-bit indexes: each triangle has its own, in runs that fit.
	constexpr size_t run_indexes = std::numeric_limits<WORD>::max() / 3 * 3;

	for (auto start = first_index; start < last_index; start += run_indexes)
	{
		vertices.clear();
		indexes.clear();

		for (auto i = start; i < std::min(last_index, start + run_indexes); ++i)
		{
			indexes.push_back(static_cast<WORD>(vertices.size()));
			vertices.push_back(polygon_vertex(mesh.vertices[mesh.indices[i]], paint, extent));
		}

		stage(vertices, indexes);
	}
}

void d3d11_draw_context_impl::draw_polygon(const std::span<const core::pointd> outline,
                                           const render::polygon_style& style)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	if (_client_extent.is_empty()) return;

	thread_local render::polygon::mesh mesh;
	render::polygon::build_mesh(outline, style, mesh);
	add_polygon_mesh(mesh, style);
}

void d3d11_draw_context_impl::add_polygon_mesh(const render::polygon::mesh& mesh, const render::polygon_style& style)
{
	const auto stage = [this](const ComPtr<ID3D11PixelShader>& shader)
	{
		return [this, &shader](const std::vector<vertex_2d>& vertices, const std::vector<WORD>& indexes)
		{
			add_scene_atom({}, shader, core::pixel_format::none, render::texture_sampler::point, vertices.data(),
			               vertices.size(), indexes.data(), indexes.size());
		};
	};

	const auto& fill_shader = style.fill.is_solid() ? _pixel_shader_solid : _pixel_shader_polygon;
	polygon_runs(mesh, 0, mesh.border_vertex, 0, mesh.border_index, style.fill, _client_extent, stage(fill_shader));
	polygon_runs(mesh, mesh.border_vertex, mesh.vertices.size(), mesh.border_index, mesh.indices.size(), style.border,
	             _client_extent, stage(_pixel_shader_solid));
}

void d3d11_vertices::update_polygons(const std::span<const render::vertex_polygon> polygons)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());

	// The scene goes on drawing these buffers, so whatever the last update left must not survive one
	// that cannot be uploaded.
	_scene_atoms.clear();
	_bounds = {};

	if (!_canvas || !_canvas->_f || !_canvas->_f->d3d_device || !_canvas->_f->d3d_context) return;

	_rect_vertices.clear();
	_rect_indexes.clear();

	// Runs that share a shader join the atom before them while their vertices fit its 16-bit indexes.
	const auto stage = [this](ID3D11PixelShader* const shader)
	{
		return [this, shader](const std::vector<vertex_2d>& vertices, const std::vector<WORD>& indexes)
		{
			const auto join = !_scene_atoms.empty() && _scene_atoms.back().shader == shader &&
			                  _scene_atoms.back().vertex_count + vertices.size() <= std::numeric_limits<WORD>::max();

			if (!join)
			{
				scene_atom atom;
				atom.shader = shader;
				atom.start_vertex = static_cast<uint32_t>(_rect_vertices.size());
				atom.start_index = static_cast<uint32_t>(_rect_indexes.size());
				_scene_atoms.emplace_back(std::move(atom));
			}

			auto& atom = _scene_atoms.back();
			const auto base = atom.vertex_count;
			_rect_vertices.insert(_rect_vertices.end(), vertices.begin(), vertices.end());
			for (const auto i : indexes) _rect_indexes.push_back(static_cast<WORD>(base + i));
			atom.vertex_count += static_cast<uint32_t>(vertices.size());
			atom.index_count += static_cast<uint32_t>(indexes.size());
		};
	};

	thread_local render::polygon::mesh mesh;
	const auto extent = _canvas->_client_extent;
	const auto shifted = _origin.x != 0 || _origin.y != 0;
	std::vector<core::pointd> moved_outline;

	for (const auto& polygon : polygons)
	{
		if (shifted)
		{
			moved_outline.clear();
			moved_outline.reserve(polygon.outline.size());
			for (const auto pt : polygon.outline) moved_outline.emplace_back(pt.offset(_origin.x, _origin.y));
			auto style = polygon.style;
			style.fill = style.fill.offset(_origin.x, _origin.y);
			render::polygon::build_mesh(moved_outline, style, mesh);
			auto* const fill_shader = style.fill.is_solid() ? _canvas->_pixel_shader_solid.Get()
			                                                : _canvas->_pixel_shader_polygon.Get();
			polygon_runs(mesh, 0, mesh.border_vertex, 0, mesh.border_index, style.fill, extent, stage(fill_shader));
			polygon_runs(mesh, mesh.border_vertex, mesh.vertices.size(), mesh.border_index, mesh.indices.size(),
			             style.border, extent, stage(_canvas->_pixel_shader_solid.Get()));
		}
		else
		{
			render::polygon::build_mesh(polygon.outline, polygon.style, mesh);
			auto* const fill_shader = polygon.style.fill.is_solid() ? _canvas->_pixel_shader_solid.Get()
			                                                        : _canvas->_pixel_shader_polygon.Get();
			polygon_runs(mesh, 0, mesh.border_vertex, 0, mesh.border_index, polygon.style.fill, extent,
			             stage(fill_shader));
			polygon_runs(mesh, mesh.border_vertex, mesh.vertices.size(), mesh.border_index, mesh.indices.size(),
			             polygon.style.border, extent, stage(_canvas->_pixel_shader_solid.Get()));
		}
	}

	if (_rect_vertices.empty() || !upload(_rect_vertices.data(), static_cast<uint32_t>(_rect_vertices.size()),
	                                      _rect_indexes.data(), static_cast<uint32_t>(_rect_indexes.size())))
	{
		_scene_atoms.clear();
	}
}

static void append_d3d_line_geometry(std::vector<vertex_2d>& vertices, std::vector<WORD>& indexes, const core::pointd a,
                                     const core::pointd b, const core::color c, const double width,
                                     const core::sizei extent)
{
	const auto dx = b.X - a.X;
	const auto dy = b.Y - a.Y;
	const auto length = std::sqrt(dx * dx + dy * dy);
	const auto direction = length > 0.0001 ? core::pointd(dx / length, dy / length) : core::pointd(1.0, 0.0);
	const auto normal = core::pointd(-direction.Y, direction.X);
	const auto half = width * 0.5;
	const auto outer = half + 0.5;
	const auto inner = std::max(0.25, half - 0.5);
	const auto outer_a = a - direction * outer;
	const auto outer_b = b + direction * outer;
	const auto inner_a = a - direction * inner;
	const auto inner_b = b + direction * inner;
	const auto outer_left_a = outer_a + normal * outer;
	const auto outer_left_b = outer_b + normal * outer;
	const auto inner_left_a = inner_a + normal * inner;
	const auto inner_left_b = inner_b + normal * inner;
	const auto outer_right_a = outer_a - normal * outer;
	const auto outer_right_b = outer_b - normal * outer;
	const auto inner_right_a = inner_a - normal * inner;
	const auto inner_right_b = inner_b - normal * inner;
	const auto transparent = d3d_alpha(c, 0.0f);
	const auto base = static_cast<WORD>(vertices.size());
	const auto add = [&](const core::pointd p, const core::color color)
	{
		vertices.emplace_back(d3d_normalised_point(p, extent), color);
	};

	add(outer_left_a, transparent);
	add(outer_left_b, transparent);
	add(inner_left_a, c);
	add(inner_left_b, c);
	add(outer_right_a, transparent);
	add(outer_right_b, transparent);
	add(inner_right_a, c);
	add(inner_right_b, c);

	const WORD line_indexes[] = {
		0, 1, 3, 3, 2, 0, // left edge
		4, 6, 5, 5, 6, 7, // right edge
		2, 3, 7, 7, 6, 2, // body
		0, 2, 6, 6, 4, 0, // start cap
		1, 5, 7, 7, 3, 1, // end cap
	};
	for (const auto index : line_indexes) indexes.push_back(static_cast<WORD>(base + index));
}

void d3d11_draw_context_impl::draw_line(const core::pointd a, const core::pointd b, const core::color c,
                                        const double width)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	if (!(width > 0.0) || c.a < 0.01f || _client_extent.is_empty()) return;

	std::vector<vertex_2d> vertices;
	std::vector<WORD> indexes;
	append_d3d_line_geometry(vertices, indexes, a, b, c, width, _client_extent);
	add_scene_atom({}, _pixel_shader_solid, core::pixel_format::none, render::texture_sampler::point, vertices.data(),
	               vertices.size(), indexes.data(), indexes.size());
}

void d3d11_draw_context_impl::draw_polyline(const std::span<const core::pointd> points, const core::color c,
                                            const double width)
{
	render::scope_rendering_func rf(__FUNCTION__);
	if (points.size() < 2) return;
	for (size_t i = 1; i < points.size(); ++i) draw_line(points[i - 1], points[i], c, width);
}

static void append_d3d_ellipse_ring(std::vector<vertex_2d>& vertices, const core::pointd center, const double rx,
                                    const double ry, const core::color c, const core::sizei extent)
{
	constexpr int segments = 64;
	for (auto i = 0; i < segments; ++i)
	{
		constexpr auto pi = std::numbers::pi;
		const auto angle = 2.0 * pi * i / segments;
		vertices.emplace_back(d3d_normalised_point({center.X + std::cos(angle) * rx, center.Y + std::sin(angle) * ry},
		                                           extent),
		                      c);
	}
}

void d3d11_draw_context_impl::fill_ellipse(const core::recti bounds, const core::color c)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	if (bounds.is_empty() || c.a < 0.01f || _client_extent.is_empty()) return;

	constexpr int segments = 64;
	const auto center = core::pointd((bounds.left + bounds.right) * 0.5, (bounds.top + bounds.bottom) * 0.5);
	const auto rx = bounds.width() * 0.5;
	const auto ry = bounds.height() * 0.5;
	const auto inner_rx = std::max(0.01, rx - 0.5);
	const auto inner_ry = std::max(0.01, ry - 0.5);
	const auto outer_rx = rx + 0.5;
	const auto outer_ry = ry + 0.5;
	const auto edge = d3d_alpha(c, 0.0f);
	std::vector<vertex_2d> vertices;
	std::vector<WORD> indexes;
	vertices.emplace_back(d3d_normalised_point(center, _client_extent), c);
	append_d3d_ellipse_ring(vertices, center, inner_rx, inner_ry, c, _client_extent);
	append_d3d_ellipse_ring(vertices, center, outer_rx, outer_ry, edge, _client_extent);

	for (auto i = 0; i < segments; ++i)
	{
		const auto next = (i + 1) % segments;
		indexes.push_back(0);
		indexes.push_back(static_cast<WORD>(1 + i));
		indexes.push_back(static_cast<WORD>(1 + next));
		indexes.push_back(static_cast<WORD>(1 + i));
		indexes.push_back(static_cast<WORD>(1 + segments + i));
		indexes.push_back(static_cast<WORD>(1 + segments + next));
		indexes.push_back(static_cast<WORD>(1 + i));
		indexes.push_back(static_cast<WORD>(1 + segments + next));
		indexes.push_back(static_cast<WORD>(1 + segments + i));
	}

	add_scene_atom({}, _pixel_shader_solid, core::pixel_format::none, render::texture_sampler::point, vertices.data(),
	               vertices.size(), indexes.data(), indexes.size());
}

void d3d11_draw_context_impl::draw_ellipse(const core::recti bounds, const core::color c, const double width)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	if (bounds.is_empty() || !(width > 0.0) || c.a < 0.01f || _client_extent.is_empty()) return;

	const auto rx = bounds.width() * 0.5;
	const auto ry = bounds.height() * 0.5;
	if (width >= std::min(rx, ry))
	{
		fill_ellipse(bounds, c);
		return;
	}

	constexpr int segments = 64;
	const auto center = core::pointd((bounds.left + bounds.right) * 0.5, (bounds.top + bounds.bottom) * 0.5);
	const auto inner_rx = std::max(0.01, rx - width);
	const auto inner_ry = std::max(0.01, ry - width);
	const auto inner_edge_rx = std::max(0.005, inner_rx - 0.5);
	const auto inner_edge_ry = std::max(0.005, inner_ry - 0.5);
	const auto edge = d3d_alpha(c, 0.0f);
	std::vector<vertex_2d> vertices;
	std::vector<WORD> indexes;
	append_d3d_ellipse_ring(vertices, center, rx + 0.5, ry + 0.5, edge, _client_extent);
	append_d3d_ellipse_ring(vertices, center, rx, ry, c, _client_extent);
	append_d3d_ellipse_ring(vertices, center, inner_rx, inner_ry, c, _client_extent);
	append_d3d_ellipse_ring(vertices, center, inner_edge_rx, inner_edge_ry, edge, _client_extent);

	for (auto ring = 0; ring < 3; ++ring)
	{
		for (auto i = 0; i < segments; ++i)
		{
			const auto next = (i + 1) % segments;
			const auto first = ring * segments;
			const auto second = (ring + 1) * segments;
			indexes.push_back(static_cast<WORD>(first + i));
			indexes.push_back(static_cast<WORD>(first + next));
			indexes.push_back(static_cast<WORD>(second + next));
			indexes.push_back(static_cast<WORD>(first + i));
			indexes.push_back(static_cast<WORD>(second + next));
			indexes.push_back(static_cast<WORD>(second + i));
		}
	}

	add_scene_atom({}, _pixel_shader_solid, core::pixel_format::none, render::texture_sampler::point, vertices.data(),
	               vertices.size(), indexes.data(), indexes.size());
}

void d3d11_draw_context_impl::draw_texture(const render::texture_ptr& t, const core::recti dst, const float alpha,
                                           const render::texture_sampler sampler)
{
	if (!t) return;
	draw_texture(t, dst, core::recti(core::pointi(0, 0), t->dimensions()), alpha, sampler);
}

void d3d11_draw_context_impl::draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
                                           const float alpha, const render::texture_sampler sampler)
{
	const auto tt = render::resource_cast<d3d11_texture, render::resource_backend::d3d11>(t);
	draw_texture(tt, dst, src, core::color::from_a(alpha), sampler);
}

void d3d11_draw_context_impl::draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
                                           const float alpha, const render::texture_sampler sampler,
                                           const render::texture_transform& transform)
{
	auto* const tt = render::resource_cast<d3d11_texture, render::resource_backend::d3d11>(t.get());
	if (!tt || alpha < 0.01f) return;

	auto d = dst.scale(_client_extent);
	const auto dimensions = tt->dimensions();
	const auto width = static_cast<float>(dimensions.cx);
	const auto height = static_cast<float>(dimensions.cy);
	const auto color = core::color::from_a(alpha);
	const vertex_2d vertices[] = {
		vertex_2d(d[0], {src.left / width, src.top / height}, color, dimensions),
		vertex_2d(d[1], {src.right / width, src.top / height}, color, dimensions),
		vertex_2d(d[2], {src.right / width, src.bottom / height}, color, dimensions),
		vertex_2d(d[3], {src.left / width, src.bottom / height}, color, dimensions),
	};
	constexpr WORD indexes[] = {0, 1, 2, 3, 0, 2};
	const auto& binding = tt->binding();
	if (!binding) return;

	const auto shader = calc_shader(sampler == render::texture_sampler::bicubic, tt->format(),
	                                binding.tone_map != nullptr);

	if (!_last_transform || *_last_transform != transform)
	{
		_last_transform = std::make_shared<render::texture_transform>(transform);
	}

	add_scene_atom(binding, shader, tt->format(), sampler, vertices, std::size(vertices), indexes, std::size(indexes),
	               tt->color_space(), tt->chroma(), _last_transform);
}

void d3d11_draw_context_impl::draw_texture(const render::texture_ptr& t, const core::recti dst, const core::recti src,
                                           const float alpha, const render::texture_sampler sampler, const float radius)
{
	const auto tt = render::resource_cast<d3d11_texture, render::resource_backend::d3d11>(t);
	draw_texture(tt, dst, src, core::color::from_a(alpha), sampler, radius);
}

void d3d11_draw_context_impl::draw_vertices(const render::vertices_ptr& v)
{
	render::scope_rendering_func rf(__FUNCTION__);
	const auto vv = render::resource_cast<d3d11_vertices, render::resource_backend::d3d11>(v);

	if (vv && vv->_vertex_buffer && vv->_canvas)
	{
		core::assert_true(vv->_canvas->_f->d3d_device == _f->d3d_device);

		if (vv->_canvas->_f->d3d_device == _f->d3d_device)
		{
			scene_atom sa;
			sa.verts = vv;
			// The software backend clips the audio bars, so the GPU path must too or the two
			// backends disagree wherever the visualizer is drawn inside a clipped element.
			sa.clip_bounds = _clip_bounds;
			sa.has_clip = !_clip_stack.empty();
			_scene_atoms.emplace_back(sa);
		}
	}
}

core::sizei d3d11_draw_context_impl::measure_text(const std::string_view text, const render::font_face font,
                                                  const render::text_style style, const int width, const int height)
{
	return measure_string(text, {width, height}, font, style);
}

int d3d11_draw_context_impl::text_line_height(const render::font_face font)
{
	return line_height(font);
}

int d3d11_draw_context_impl::text_baseline(const render::font_face font)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	return text_renderer(font).base_line_height();
}

render::texture_ptr d3d11_create_texture(const factories_ptr& f)
{
	core::assert_true(platform::is_ui_thread());
	return std::make_shared<d3d11_texture>(f);
}

render::texture_ptr d3d11_draw_context_impl::create_texture()
{
	render::scope_rendering_func rf(__FUNCTION__);
	return d3d11_create_texture(_f);
}

render::vertices_ptr d3d11_draw_context_impl::create_vertices()
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	return std::make_shared<d3d11_vertices>(shared_from_this());
}

font_renderer_ptr d3d11_draw_context_impl::find_font(const render::font_face font)
{
	const auto found = _font.find(font);
	if (found != _font.end() && !should_retry_font_renderer(found->second.font())) return found->second.font();
	return _f->font_face(font, _base_font_size);
}

d3d11_text_renderer& d3d11_draw_context_impl::text_renderer(const render::font_face font)
{
	auto& renderer = _font[font];
	if (should_retry_font_renderer(renderer.font()))
	{
		if (!_glyph_atlas) _glyph_atlas = std::make_shared<d3d11_glyph_atlas>();
		renderer.reset(shared_from_this(), _f, _glyph_atlas, font, _base_font_size,
		               _f->font_face(font, _base_font_size));
	}
	return renderer;
}

render::text_layout_ptr d3d11_draw_context_impl::create_text_layout(const render::font_face font)
{
	render::scope_rendering_func rf(__FUNCTION__);
	core::assert_true(platform::is_ui_thread());
	return std::make_shared<text_layout_impl>(find_font(font), font);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////

render::draw_context_device_ptr d3d11_create_context(const factories_ptr& f, const ComPtr<IDXGISwapChain>& swap_chain,
                                                     const int base_font_size)
{
	render::scope_rendering_func rf(__FUNCTION__);

	if (!f || !f->d3d_device || !swap_chain)
	{
		return nullptr;
	}

	auto result = std::make_shared<d3d11_draw_context_impl>();
	result->create(f, swap_chain, base_font_size);
	return result->is_valid() ? render::make_draw_context_device(std::move(result), true) : nullptr;
}

core::surface_ptr render::test_redraw_d3d11(const core::sizei extent,
                                            const core::function_ref<void(draw_context&)> draw,
                                            const core::function_ref<void(draw_context_device&)> redraw)
{
	if (extent.cx < 1 || extent.cy < 1) return {};

	const auto f = std::make_shared<factories>();
	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(f->dwrite),
	                               std::bit_cast<IUnknown**>(f->dwrite.GetAddressOf()))) ||
	    FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
	                             D3D11_SDK_VERSION, &f->d3d_device, &f->d3d_feature_level, &f->d3d_context)))
	{
		return {};
	}

	f->d3d_device.As(&f->dxgi_device);

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = extent.cx;
	desc.Height = extent.cy;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = back_buffer_format;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET;

	ComPtr<ID3D11Texture2D> target;
	if (FAILED(f->d3d_device->CreateTexture2D(&desc, nullptr, &target))) return {};

	const auto impl = std::make_shared<d3d11_draw_context_impl>();
	impl->create(f, nullptr, render::default_font_size);
	if (!impl->is_valid() ||
	    FAILED(f->d3d_device->CreateRenderTargetView(target.Get(), nullptr, &impl->_back_buffer_rtv)))
	{
		return {};
	}

	const auto context = render::make_draw_context_device(impl, true);
	context->begin_draw(extent, render::default_font_size, {});
	draw(*context);
	auto presented = context->render();
	if (!presented.failed && redraw)
	{
		redraw(*context);
		presented = context->render();
	}
	context->destroy();
	if (presented.failed) return {};

	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

	ComPtr<ID3D11Texture2D> staging;
	if (FAILED(f->d3d_device->CreateTexture2D(&desc, nullptr, &staging))) return {};
	f->d3d_context->CopyResource(staging.Get(), target.Get());

	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (FAILED(f->d3d_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return {};

	auto result = std::make_shared<core::surface>();
	if (result->alloc(extent, core::pixel_format::bgra8, core::orientation::top_left))
	{
		for (auto y = 0; y < extent.cy; ++y)
		{
			memcpy(result->pixels_line(y),
			       static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * y,
			       static_cast<size_t>(extent.cx) * 4);
		}
	}
	else
	{
		result.reset();
	}

	f->d3d_context->Unmap(staging.Get(), 0);
	return result;
}

core::surface_ptr render::test_draw_d3d11(const core::sizei extent, const core::function_ref<void(draw_context&)> draw)
{
	return test_redraw_d3d11(extent, draw, {});
}

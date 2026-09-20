// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Direct3D 11 presentation of the draw list, through COM's C interfaces. One hardware device serves every
// window
// - a software adapter is refused, the CPU rasteriser being faster than WARP - and each window has a flip-model swap
// chain of two buffers, presented with the rectangles of its damage. A window's list is its composite: its ui's layers,
// whose pixels the loop keeps, as textures updated in place when they are drawn again, over the window's ground. Any
// list is drawn with today's shaders: the solid fill, the
// anti-aliased circle, the glyph atlas's coverage and the picture shaders with the grade, as triangles in the order the
// list gives them, batched by state. The projection shader draws mipmapped panoramas; the planar shader reads uploaded
// Y and CbCr planes. Lists with unsupported commands, or pictures past the device's largest texture, fall back to
// software over their damage, and what the back buffer lacks of the window's surface is copied to it. Recovery after
// device loss runs on the loop, outside the failing present.
//
// The device is made with video support where the driver has it. win_gpu_device hands it out, but the list does not yet
// accept native decoder surfaces.
// It is fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"
#include "../../draw/video.h"
#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/replay.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <math.h>
#include <string.h>

#include "pf_shader_audio_vis_ps.h"
#include "pf_shader_circle_ps.h"
#include "pf_shader_font_ps.h"
#include "pf_shader_layer_ps.h"
#include "pf_shader_pano_ps.h"
#include "pf_shader_rgb_bicubic_ps.h"
#include "pf_shader_rgb_plain_ps.h"
#include "pf_shader_rgb_ps.h"
#include "pf_shader_solid_ps.h"
#include "pf_shader_vs.h"
#include "pf_shader_yuv_bicubic_ps.h"
#include "pf_shader_yuv_ps.h"

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

enum
{
	/* The swap chain's size is a multiple of this, so a window dragged larger does not make new buffers at each
	   pixel. */
	QUANTUM = 256,
	MAX_SIDE = 16384,
	LAYER_QUANTUM = 64,
	LAYER_MAX_PIXELS = 16 * 1024 * 1024,
	LAYER_CLEAR_MODE = -1,
	SEGMENTS = 64,
	SHADOW_STEPS = 8,
	TRANSFORM_FLOATS = (64 + 3) * 4
};

/* ---- The vertex, and what a frame is made of --------------------------------------------------------------------- */

typedef struct gpu_vertex
{
	float x, y, z, w; /* client space, 0 to 1 and y down, as the vertex shader takes it; w pads the layout */
	float u, v;
	float r, g, b, a;
	float ex, ey; /* the texture's extent */
	float r2, g2, b2, a2;
} gpu_vertex;

typedef enum shader_id
{
	SH_SOLID,
	SH_CIRCLE,
	SH_FONT,
	SH_RGB,
	SH_RGB_PLAIN,
	SH_RGB_BICUBIC,
	SH_LAYER,
	SH_PANORAMA,
	SH_YUV,
	SH_YUV_BICUBIC,
	SH_GLASS,
	SH_COUNT
} shader_id;

typedef enum gpu_sampler
{
	GPU_POINT,
	GPU_LINEAR,
	GPU_WRAP_X,
	GPU_SAMPLER_COUNT
} gpu_sampler;

typedef struct gpu_batch
{
	uint8_t shader;
	uint8_t target; /* zero is the window, otherwise a layer's depth plus one */
	bool opaque;
	uint8_t sampler;
	int32_t transform; /* an index into the frame's transforms, -1 for none */
	ID3D11ShaderResourceView* srv;
	ID3D11ShaderResourceView* chroma;
	ld_rect scissor;
	uint32_t first_index;
	uint32_t index_count; /* zero clears the layer target */
} gpu_batch;

typedef struct atlas_page
{
	ID3D11Texture2D* tex;
	ID3D11ShaderResourceView* srv;
	int32_t width;
	int32_t height;
} atlas_page;

typedef struct layer_target
{
	ID3D11RenderTargetView* rtv;
	ID3D11ShaderResourceView* srv;
	ld_size extent;
} layer_target;

typedef struct tex_entry
{
	uint32_t index;
	uint32_t generation;
	uint32_t
		version; /* the table's version of the texture it was uploaded from: a replaced picture is uploaded again */
	bool mipped;
	ID3D11Texture2D* tex;
	ID3D11Texture2D* uv_tex; /* planar chroma plane texture (NV12/P010), for in-place UpdateSubresource */
	ID3D11ShaderResourceView* srv;
	ID3D11ShaderResourceView* chroma;
} tex_entry;

typedef struct gpu_device
{
	bool tried;
	bool ok;
	char adapter[128];  /* the adapter's name, UTF-8 */
	char graphics[192]; /* what the agent is told of it: "Direct3D 11.1 (name)" */
	size_t graphics_len;
	ID3D11Device* device;
	ID3D11DeviceContext* context;
	IDXGIFactory2* factory;
	ID3D11VertexShader* vs;
	ID3D11InputLayout* layout;
	ID3D11PixelShader* ps[SH_COUNT];
	ID3D11BlendState* blend;
	ID3D11BlendState* blend_opaque;
	ID3D11RasterizerState* raster;
	ID3D11SamplerState* samplers[GPU_SAMPLER_COUNT];
	ID3D11Buffer* transform_cb;
	ID3D11Buffer* vbuf;
	uint32_t vbuf_cap;
	ID3D11Buffer* ibuf;
	uint32_t ibuf_cap;
	atlas_page atlas[2][2]; /* by glyph format - coverage, colour - and page */
	layer_target layers[DRAW_LAYER_DEPTH];
	dd_arena layer_scratch;
	uint64_t atlas_epoch;
	bool atlas_known;
	/* what a frame is made of, kept from frame to frame so no frame allocates once it has warmed */
	gpu_vertex* verts;
	uint32_t vcount;
	uint32_t vcap;
	uint32_t* idx;
	uint32_t icount;
	uint32_t icap;
	gpu_batch* batches;
	uint32_t bcount;
	uint32_t bcap;
	float* transforms;
	uint32_t tcount;
	uint32_t tcap; /* in floats */
	draw_glyph_quad* quads;
	size_t quad_cap;
	bool failed; /* a buffer could not grow: the frame is not drawn */
	bool frame_failure_logged;
	bool pass_vsync_used; /* sync interval 1 used by the first visible GPU window in this pass */
	int32_t max_side;     /* the largest texture's side at the device's feature level */
} gpu_device;

static gpu_device dev;
static uint32_t device_generation; /* devices made in the run, kept through device_free */

/* What the renderer keeps comes from the run's allocator, zeroed, and goes back to it with the size it was asked
   for. */
static void* gpu_alloc(size_t size)
{
	void* p = dd_alloc(pf_core_alloc(), size);
	if (p != NULL)
	{
		memset(p, 0, size);
	}
	return p;
}

static void gpu_free(void* p, size_t size)
{
	if (p != NULL)
	{
		dd_free(pf_core_alloc(), p, size);
	}
}

enum
{
	WIN_GPU_RECOVERY_ATTEMPTS = 2
};
static const uint64_t win_gpu_recovery_gap_ns = UINT64_C(5000000000);

typedef struct win_gpu_recovery
{
	pf_native* attached;
	uint64_t last_loss_ns;
	uint32_t attempts;
	bool had_loss;
	bool pending;
	bool terminal;
} win_gpu_recovery;

static win_gpu_recovery recovery;

struct win_gpu
{
	IDXGISwapChain1* chain;
	ID3D11RenderTargetView* rtv;
	int32_t buf_width;
	int32_t buf_height;
	ld_rect previous;     /* what the frame before changed */
	uint32_t full_frames; /* frames that draw everything: the buffers hold nothing */
	bool cpu_current;     /* the last frame was drawn by frame_cpu, and the window's DIB still holds it */
	tex_entry* tex;
	uint32_t tex_count;
	uint32_t tex_cap;
	uint32_t* tex_map; /* open-addressed hash table storing (entry_index + 1), 0 = empty; power-of-two capacity */
	uint32_t tex_map_cap;
	ID3D11Texture2D* upload;
	int32_t upload_width;
	int32_t upload_height;
	/* A test's read-back of each frame while it is on: the back buffer as drawn, before it is presented. */
	bool capture_armed;
	uint32_t layers_drawn;
	uint32_t planar_draws;
	ID3D11Texture2D* staging;
	int32_t staging_width;
	int32_t staging_height;
	uint8_t* shot;
	int32_t shot_width;
	int32_t shot_height;
};

/* ---- The device -------------------------------------------------------------------------------------------------- */

static bool make_shader(const dd_view_u8 code, ID3D11PixelShader** out)
{
	return SUCCEEDED(ID3D11Device_CreatePixelShader(dev.device, code.p, code.len, NULL, out));
}

static bool make_states(void)
{
	D3D11_BLEND_DESC blend;
	memset(&blend, 0, sizeof blend);
	blend.RenderTarget[0].BlendEnable = TRUE;
	blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (FAILED(ID3D11Device_CreateBlendState(dev.device, &blend, &dev.blend)))
	{
		return false;
	}
	blend.RenderTarget[0].BlendEnable = FALSE;
	if (FAILED(ID3D11Device_CreateBlendState(dev.device, &blend, &dev.blend_opaque)))
	{
		return false;
	}

	D3D11_RASTERIZER_DESC raster;
	memset(&raster, 0, sizeof raster);
	raster.FillMode = D3D11_FILL_SOLID;
	raster.CullMode = D3D11_CULL_NONE;
	raster.ScissorEnable = TRUE;
	raster.DepthClipEnable = TRUE;
	if (FAILED(ID3D11Device_CreateRasterizerState(dev.device, &raster, &dev.raster)))
	{
		return false;
	}

	D3D11_SAMPLER_DESC sampler;
	memset(&sampler, 0, sizeof sampler);
	sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	if (FAILED(ID3D11Device_CreateSamplerState(dev.device, &sampler, &dev.samplers[GPU_POINT])))
	{
		return false;
	}
	sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	if (FAILED(ID3D11Device_CreateSamplerState(dev.device, &sampler, &dev.samplers[GPU_LINEAR])))
	{
		return false;
	}
	sampler.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
	if (FAILED(ID3D11Device_CreateSamplerState(dev.device, &sampler, &dev.samplers[GPU_WRAP_X])))
	{
		return false;
	}

	/* The grade's constants, identity until a graded picture is drawn. */
	D3D11_BUFFER_DESC cb;
	memset(&cb, 0, sizeof cb);
	cb.ByteWidth = TRANSFORM_FLOATS * sizeof(float);
	cb.Usage = D3D11_USAGE_DEFAULT;
	cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	return SUCCEEDED(ID3D11Device_CreateBuffer(dev.device, &cb, NULL, &dev.transform_cb));
}

static bool make_pipeline(void)
{
	if (FAILED(ID3D11Device_CreateVertexShader(dev.device, pf_shader_vs, sizeof pf_shader_vs, NULL, &dev.vs)))
	{
		return false;
	}
	static const D3D11_INPUT_ELEMENT_DESC elements[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
		{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
		{"EXTENT", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
		{"COLOR", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
	};
	if (FAILED(ID3D11Device_CreateInputLayout(dev.device, elements, 5, pf_shader_vs, sizeof pf_shader_vs, &dev.layout)))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_solid_ps, sizeof pf_shader_solid_ps), &dev.ps[SH_SOLID]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_circle_ps, sizeof pf_shader_circle_ps), &dev.ps[SH_CIRCLE]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_font_ps, sizeof pf_shader_font_ps), &dev.ps[SH_FONT]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_rgb_ps, sizeof pf_shader_rgb_ps), &dev.ps[SH_RGB]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_rgb_plain_ps, sizeof pf_shader_rgb_plain_ps), &dev.ps[SH_RGB_PLAIN]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_rgb_bicubic_ps, sizeof pf_shader_rgb_bicubic_ps),
	                 &dev.ps[SH_RGB_BICUBIC]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_layer_ps, sizeof pf_shader_layer_ps), &dev.ps[SH_LAYER]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_pano_ps, sizeof pf_shader_pano_ps), &dev.ps[SH_PANORAMA]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_yuv_ps, sizeof pf_shader_yuv_ps), &dev.ps[SH_YUV]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_yuv_bicubic_ps, sizeof pf_shader_yuv_bicubic_ps),
	                 &dev.ps[SH_YUV_BICUBIC]))
	{
		return false;
	}
	if (!make_shader(dd_view_u8_make(pf_shader_audio_vis_ps, sizeof pf_shader_audio_vis_ps), &dev.ps[SH_GLASS]))
	{
		return false;
	}
	win_arena(&dev.layer_scratch, 64 * 1024);
	return make_states();
}

static void release_atlas(void)
{
	for (int f = 0; f < 2; ++f)
	{
		for (int p = 0; p < 2; ++p)
		{
			com_release(dev.atlas[f][p].srv);
			dev.atlas[f][p].srv = NULL;
			com_release(dev.atlas[f][p].tex);
			dev.atlas[f][p].tex = NULL;
			dev.atlas[f][p].width = 0;
			dev.atlas[f][p].height = 0;
		}
	}
	dev.atlas_known = false;
}

static void device_free(void)
{
	win_video_pool_trim();
	for (int s = 0; s < SH_COUNT; ++s)
	{
		com_release(dev.ps[s]);
		dev.ps[s] = NULL;
	}
	com_release(dev.layout);
	dev.layout = NULL;
	com_release(dev.vs);
	dev.vs = NULL;
	com_release(dev.blend);
	dev.blend = NULL;
	com_release(dev.blend_opaque);
	dev.blend_opaque = NULL;
	com_release(dev.raster);
	dev.raster = NULL;
	for (int i = 0; i < GPU_SAMPLER_COUNT; ++i)
	{
		com_release(dev.samplers[i]);
		dev.samplers[i] = NULL;
	}
	release_atlas();
	for (int i = 0; i < DRAW_LAYER_DEPTH; ++i)
	{
		com_release(dev.layers[i].rtv);
		dev.layers[i].rtv = NULL;
		com_release(dev.layers[i].srv);
		dev.layers[i].srv = NULL;
	}
	dd_arena_free(&dev.layer_scratch);
	com_release(dev.transform_cb);
	dev.transform_cb = NULL;
	com_release(dev.vbuf);
	dev.vbuf = NULL;
	com_release(dev.ibuf);
	dev.ibuf = NULL;
	com_release(dev.factory);
	dev.factory = NULL;
	if (dev.context != NULL)
	{
		ID3D11DeviceContext_ClearState(dev.context);
	}
	com_release(dev.context);
	dev.context = NULL;
	com_release(dev.device);
	dev.device = NULL;
	gpu_free(dev.verts, (size_t)dev.vcap * sizeof(gpu_vertex));
	gpu_free(dev.idx, (size_t)dev.icap * sizeof(uint32_t));
	gpu_free(dev.batches, (size_t)dev.bcap * sizeof(gpu_batch));
	gpu_free(dev.transforms, (size_t)dev.tcap * sizeof(float));
	gpu_free(dev.quads, dev.quad_cap * sizeof(draw_glyph_quad));
	memset(&dev, 0, sizeof dev);
}

/* A hardware adapter only: Microsoft's software one is slower than the CPU rasteriser and is not the GPU. */
static bool adapter_is_hardware(ID3D11Device* device)
{
	IDXGIDevice* dxgi = NULL;
	if (FAILED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void**)&dxgi)))
	{
		return false;
	}
	IDXGIAdapter* adapter = NULL;
	bool hardware = false;
	if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)))
	{
		DXGI_ADAPTER_DESC desc;
		memset(&desc, 0, sizeof desc);
		hardware = SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc)) &&
		           !(desc.VendorId == 0x1414 && desc.DeviceId == 0x8c);
		if (hardware)
		{
			(void)WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, dev.adapter, (int)sizeof dev.adapter - 1, NULL,
			                          NULL);
		}
		IDXGIFactory2* factory = NULL;
		if (hardware && SUCCEEDED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void**)&factory)))
		{
			dev.factory = factory;
		}
		else
		{
			hardware = false;
		}
		IDXGIAdapter_Release(adapter);
	}
	IDXGIDevice1* dxgi1 = NULL;
	if (hardware && SUCCEEDED(IDXGIDevice_QueryInterface(dxgi, &IID_IDXGIDevice1, (void**)&dxgi1)))
	{
		/* One frame in flight, as today's renderer keeps it: input is never more than a frame behind what is shown. */
		const HRESULT hr = IDXGIDevice1_SetMaximumFrameLatency(dxgi1, 1);
		if (FAILED(hr))
		{
			win_log_failure("win_gpu", "SetMaximumFrameLatency", (DWORD)hr);
		}
		IDXGIDevice1_Release(dxgi1);
	}
	IDXGIDevice_Release(dxgi);
	return hardware;
}

/* What the agent is told of the graphics: the feature level the device came up at, and the adapter. */
static void describe_device(D3D_FEATURE_LEVEL level)
{
	ld_string_buf b = ld_string_buf_make(ld_slice_u8_make((uint8_t*)dev.graphics, sizeof dev.graphics));
	ld_string_buf_add(&b, dd_string_cstr("Direct3D "));
	ld_string_buf_add_u64(&b, ((uint32_t)level >> 12) & 0xfu);
	ld_string_buf_add(&b, dd_string_cstr("."));
	ld_string_buf_add_u64(&b, ((uint32_t)level >> 8) & 0xfu);
	ld_string_buf_add(&b, dd_string_cstr(" ("));
	ld_string_buf_add(&b, dd_string_cstr(dev.adapter));
	ld_string_buf_add(&b, dd_string_cstr(")"));
	dev.graphics_len = ld_string_buf_text(&b).len;
}

static bool device_make(void)
{
	static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
	                                           D3D_FEATURE_LEVEL_10_0};
	/* Video support lets a hardware decoder decode on this device, so its pictures reach a window in one copy; a driver
	   without it still renders, and the device is made again without it. */
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
	D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = E_FAIL;
	for (int attempt = 0; attempt < 4 && FAILED(hr); ++attempt)
	{
		/* 11.1 is not known to an older runtime: E_INVALIDARG says so, and the list is tried without it. */
		const D3D_FEATURE_LEVEL* list = attempt % 2 == 0 ? levels : levels + 1;
		const UINT count = attempt % 2 == 0 ? 4 : 3;
		if (attempt == 2)
		{
			flags &= ~(UINT)D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
		}
		hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, list, count, D3D11_SDK_VERSION, &dev.device,
		                       &level, &dev.context);
	}
	if (FAILED(hr) || dev.device == NULL || dev.context == NULL)
	{
		return false;
	}
	if (!adapter_is_hardware(dev.device) || !make_pipeline())
	{
		return false;
	}
	/* Direct3D 10's levels take textures and render targets to 8192 on a side, 11's to 16384. */
	dev.max_side = level >= D3D_FEATURE_LEVEL_11_0 ? D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION : 8192;
	if (dev.max_side > MAX_SIDE)
	{
		dev.max_side = MAX_SIDE;
	}
	++device_generation;
	describe_device(level);
	return true;
}

/* The application releases its device resources before the next pass tears the swapchains down. The failing call can
   still hold device resources on its stack, so it only queues the loss. */
static void device_lost(bool terminal)
{
	if (!dev.ok)
	{
		return;
	}
	dev.ok = false;
	recovery.pending = true;
	recovery.terminal = terminal;
	pf_core_gpu_arm();
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"),
	              dd_string_cstr("Direct3D device removed or reset"));
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = PF_SYS_GRAPHICS_DEVICE_LOST;
	(void)pf_core_event(NULL, &e);
	pf_native_wake();
}

bool win_gpu_loss_pending(void)
{
	return recovery.pending;
}

void win_gpu_prepare_present(uint64_t now_ns)
{
	dev.pass_vsync_used = false;
	if (!recovery.pending)
	{
		return;
	}
	const bool try_gpu = !recovery.terminal && recovery.attempts < WIN_GPU_RECOVERY_ATTEMPTS &&
	                     (!recovery.had_loss || now_ns - recovery.last_loss_ns >= win_gpu_recovery_gap_ns);
	recovery.had_loss = true;
	recovery.last_loss_ns = now_ns;
	recovery.pending = false;
	while (recovery.attached != NULL)
	{
		pf_native* n = recovery.attached;
		win_gpu_detach(n);
		pf_event exposed = {.kind = PF_EV_EXPOSE};
		(void)win_report(n, &exposed);
	}
	if (dev.context != NULL)
	{
		ID3D11DeviceContext_ClearState(dev.context);
		ID3D11DeviceContext_Flush(dev.context);
	}
	device_free();
	if (try_gpu)
	{
		++recovery.attempts;
		pf_core_gpu_arm();
		if (device_make())
		{
			dev.tried = true;
			dev.ok = true;
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"),
			              dd_string_cstr("Recovered Direct3D device"));
			return;
		}
		device_free();
	}
	dev.tried = true;
	win.gpu_allowed = false;
	pf_core_gpu_fail();
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"),
	              dd_string_cstr("The CPU rasteriser draws from now on"));
}

bool win_gpu_usable(void)
{
	if (!win.gpu_allowed)
	{
		return false;
	}
	if (!dev.tried)
	{
		/* The marker is set before the device is made and stays until a frame has presented: a driver that crashes the
		   process in either is not met again at the next start. */
		pf_core_gpu_arm();
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"),
		              dd_string_cstr("GPU rendering enabled - creating Direct3D 11 device"));
		const bool ok = device_make();
		/* The application's log says what its graphics came up as, or why the CPU draws: a report of slow drawing
		   begins there. */
		uint8_t storage[320];
		ld_string_buf b = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
		if (ok)
		{
			ld_string_buf_add(&b, dd_string_cstr("GPU rendering: "));
			ld_string_buf_add(&b, dd_string_make((const uint8_t*)dev.graphics, dev.graphics_len));
		}
		else
		{
			ld_string_buf_add(&b, dd_string_cstr("no hardware Direct3D 11 device: the CPU rasteriser draws"));
		}
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"), ld_string_buf_text(&b));
		if (!ok)
		{
			device_free();
			pf_core_gpu_release();
		}
		dev.tried = true;
		dev.ok = ok;
	}
	return dev.ok;
}

void win_gpu_end(void)
{
	device_free();
	memset(&recovery, 0, sizeof recovery);
}

/* The device the windows are drawn on, for what must share it - hardware video decoding makes its decoder on it so a
   decoded picture reaches a window without leaving the GPU. Null where there is no GPU. The caller never releases
   it. */
void* win_gpu_device(void)
{
	return dev.ok ? (void*)dev.device : NULL;
}

/* The device in words - "Direct3D 11.1 (NVIDIA ...)" - for diagnostics; empty where there is none. */
dd_string win_gpu_description(void)
{
	return dd_string_make((const uint8_t*)dev.graphics, dev.ok ? dev.graphics_len : 0);
}

/* ---- Swap chains ------------------------------------------------------------------------------------------------- */

static int32_t quantise(int32_t side)
{
	if (side > dev.max_side)
	{
		side = dev.max_side;
	}
	return (side + QUANTUM - 1) / QUANTUM * QUANTUM;
}

/* A window the device can make buffers for: no side past its largest texture. */
static bool fits_device(ld_size size)
{
	return size.width <= dev.max_side && size.height <= dev.max_side;
}

static bool make_rtv(struct win_gpu* g)
{
	ID3D11Texture2D* back = NULL;
	if (FAILED(IDXGISwapChain1_GetBuffer(g->chain, 0, &IID_ID3D11Texture2D, (void**)&back)))
	{
		return false;
	}
	const HRESULT hr = ID3D11Device_CreateRenderTargetView(dev.device, (ID3D11Resource*)back, NULL, &g->rtv);
	ID3D11Texture2D_Release(back);
	return SUCCEEDED(hr);
}

bool win_gpu_attach(pf_native* n)
{
	if (!win_gpu_usable())
	{
		return false;
	}
	RECT client;
	if (!GetClientRect(n->hwnd, &client) || client.right <= 0 || client.bottom <= 0 ||
	    !fits_device((ld_size){client.right, client.bottom}))
	{
		return false;
	}
	struct win_gpu* g = (struct win_gpu*)gpu_alloc(sizeof *g);
	if (g == NULL)
	{
		return false;
	}
	g->buf_width = quantise(client.right);
	g->buf_height = quantise(client.bottom);
	DXGI_SWAP_CHAIN_DESC1 desc;
	memset(&desc, 0, sizeof desc);
	desc.Width = (UINT)g->buf_width;
	desc.Height = (UINT)g->buf_height;
	desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = 2;
	/* Not stretched while the buffers are larger than the window: it shows their top left. */
	desc.Scaling = DXGI_SCALING_NONE;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
	desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
	if (FAILED(IDXGIFactory2_CreateSwapChainForHwnd(dev.factory, (IUnknown*)dev.device, n->hwnd, &desc, NULL, NULL,
	                                                &g->chain)))
	{
		gpu_free(g, sizeof *g);
		if (recovery.attached == NULL)
		{
			pf_core_gpu_release();
		}
		return false;
	}
	/* The window is the application's: DXGI does not watch its messages or take Alt+Enter for full screen. */
	const HRESULT associated = IDXGIFactory2_MakeWindowAssociation(dev.factory, n->hwnd,
	                                                               DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
	if (FAILED(associated))
	{
		win_log_failure("win_gpu_attach", "MakeWindowAssociation", (DWORD)associated);
	}
	if (!make_rtv(g))
	{
		com_release(g->chain);
		g->chain = NULL;
		gpu_free(g, sizeof *g);
		if (recovery.attached == NULL)
		{
			pf_core_gpu_release();
		}
		return false;
	}
	g->full_frames = 2;
	n->gpu = g;
	n->gpu_next = recovery.attached;
	recovery.attached = n;
	return true;
}

void win_gpu_detach(pf_native* n)
{
	struct win_gpu* g = n->gpu;
	if (g == NULL)
	{
		return;
	}
	pf_native** attached = &recovery.attached;
	while (*attached != n)
	{
		LD_CHECK(*attached != NULL);
		attached = &(*attached)->gpu_next;
	}
	*attached = n->gpu_next;
	n->gpu_next = NULL;
	if (dev.context != NULL)
	{
		ID3D11DeviceContext_OMSetRenderTargets(dev.context, 0, NULL, NULL);
	}
	for (uint32_t i = 0; i < g->tex_count; ++i)
	{
		com_release(g->tex[i].srv);
		g->tex[i].srv = NULL;
		com_release(g->tex[i].tex);
		g->tex[i].tex = NULL;
		com_release(g->tex[i].uv_tex);
		g->tex[i].uv_tex = NULL;
		com_release(g->tex[i].chroma);
		g->tex[i].chroma = NULL;
	}
	gpu_free(g->tex, (size_t)g->tex_cap * sizeof(tex_entry));
	gpu_free(g->tex_map, (size_t)g->tex_map_cap * sizeof(uint32_t));
	com_release(g->upload);
	g->upload = NULL;
	com_release(g->staging);
	g->staging = NULL;
	gpu_free(g->shot, (size_t)g->shot_width * (size_t)g->shot_height * 4);
	com_release(g->rtv);
	g->rtv = NULL;
	com_release(g->chain);
	g->chain = NULL;
	gpu_free(g, sizeof *g);
	n->gpu = NULL;
	n->gpu_ready = false;
}

void win_gpu_resized(pf_native* n)
{
	(void)n;
}

/* The buffers cover the client area: made again when it grows past them, or shrinks to fewer quanta. The size is kept
   only once the buffers have a target again, so a frame after a failure tries once more rather than drawing into
   none. */
static bool ensure_size(struct win_gpu* g, ld_size extent)
{
	const int32_t w = quantise(extent.width);
	const int32_t h = quantise(extent.height);
	if (w == g->buf_width && h == g->buf_height && g->rtv != NULL)
	{
		return true;
	}
	/* Nothing may hold a reference to a buffer while they are resized. */
	ID3D11DeviceContext_OMSetRenderTargets(dev.context, 0, NULL, NULL);
	com_release(g->rtv);
	g->rtv = NULL;
	g->buf_width = 0;
	g->buf_height = 0;
	g->full_frames = 2;
	if (FAILED(IDXGISwapChain1_ResizeBuffers(g->chain, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0)) || !make_rtv(g))
	{
		return false;
	}
	g->buf_width = w;
	g->buf_height = h;
	return true;
}

/* ---- Making a frame ---------------------------------------------------------------------------------------------- */

static bool grow(void** p, uint32_t* cap, uint32_t need, size_t item)
{
	if (need <= *cap)
	{
		return true;
	}
	uint32_t next = *cap == 0 ? 1024 : *cap;
	while (next < need)
	{
		if (next > UINT32_MAX / 2)
		{
			next = need;
			break;
		}
		next *= 2;
	}
	size_t bytes = 0;
	if (!dd_mul_size((size_t)next, item, &bytes))
	{
		return false;
	}
	void* made = gpu_alloc(bytes);
	if (made == NULL)
	{
		return false;
	}
	if (*cap != 0)
	{
		memcpy(made, *p, (size_t)*cap * item);
	}
	gpu_free(*p, (size_t)*cap * item);
	*p = made;
	*cap = next;
	return true;
}

typedef struct frame_state
{
	float inv_w;
	float inv_h;
	ld_point origin;
	ld_rect redraw;
	ld_rect clip;
	ld_rect clips[DRAW_CLIP_DEPTH];
	int depth;
	uint8_t target;
} frame_state;

typedef struct state
{
	shader_id shader;
	bool opaque;
	gpu_sampler sampler;
	ID3D11ShaderResourceView* srv;
	ID3D11ShaderResourceView* chroma;
	int32_t transform;
} state;

static state make_state(shader_id shader, bool opaque)
{
	state s;
	s.shader = shader;
	s.opaque = opaque;
	s.sampler = GPU_POINT;
	s.srv = NULL;
	s.chroma = NULL;
	s.transform = -1;
	return s;
}

static ld_rect scissor_of(const frame_state* fs)
{
	return ld_rect_intersect(fs->clip, fs->redraw);
}

static bool visible(const frame_state* fs, ld_rect bounds)
{
	return !ld_rect_is_empty(ld_rect_intersect(bounds, scissor_of(fs)));
}

static gpu_batch* take_batch(void)
{
	if (!grow((void**)&dev.batches, &dev.bcap, dev.bcount + 1, sizeof(gpu_batch)))
	{
		dev.failed = true;
		return NULL;
	}
	return &dev.batches[dev.bcount++];
}

/* A run of triangles in a state, joined to the run before it where the state is the same. */
static void add_triangles(const frame_state* fs, const state* s, uint32_t first_index, uint32_t index_count)
{
	ld_rect scissor = scissor_of(fs);
	if (ld_rect_is_empty(scissor))
	{
		return;
	}
	scissor.left -= fs->origin.x;
	scissor.right -= fs->origin.x;
	scissor.top -= fs->origin.y;
	scissor.bottom -= fs->origin.y;
	if (dev.bcount != 0)
	{
		gpu_batch* last = &dev.batches[dev.bcount - 1];
		if (last->index_count != 0 && last->target == fs->target && last->shader == s->shader &&
		    last->opaque == s->opaque && last->sampler == s->sampler && last->srv == s->srv &&
		    last->chroma == s->chroma && last->transform == s->transform &&
		    memcmp(&last->scissor, &scissor, sizeof scissor) == 0 &&
		    last->first_index + last->index_count == first_index)
		{
			last->index_count += index_count;
			return;
		}
	}
	gpu_batch* b = take_batch();
	if (b == NULL)
	{
		return;
	}
	b->shader = (uint8_t)s->shader;
	b->target = fs->target;
	b->opaque = s->opaque;
	b->sampler = (uint8_t)s->sampler;
	b->srv = s->srv;
	b->chroma = s->chroma;
	b->transform = s->transform;
	b->scissor = scissor;
	b->first_index = first_index;
	b->index_count = index_count;
}

static gpu_vertex* take_vertices(uint32_t count)
{
	if (!grow((void**)&dev.verts, &dev.vcap, dev.vcount + count, sizeof(gpu_vertex)))
	{
		dev.failed = true;
		return NULL;
	}
	gpu_vertex* v = &dev.verts[dev.vcount];
	memset(v, 0, count * sizeof *v);
	dev.vcount += count;
	return v;
}

static uint32_t* take_indices(uint32_t count)
{
	if (!grow((void**)&dev.idx, &dev.icap, dev.icount + count, sizeof(uint32_t)))
	{
		dev.failed = true;
		return NULL;
	}
	uint32_t* i = &dev.idx[dev.icount];
	dev.icount += count;
	return i;
}

static void set_vertex(const frame_state* fs, gpu_vertex* v, float x, float y, float u, float vv, draw_color c)
{
	v->x = (x - (float)fs->origin.x) * fs->inv_w;
	v->y = (y - (float)fs->origin.y) * fs->inv_h;
	v->u = u;
	v->v = vv;
	v->r = c.r;
	v->g = c.g;
	v->b = c.b;
	v->a = c.a;
}

static void add_quad(const frame_state* fs, const state* s, const float x[4], const float y[4], const float u[4],
                     const float v[4], draw_color c, float ex, float ey)
{
	const uint32_t base = dev.vcount;
	gpu_vertex* verts = take_vertices(4);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(6);
	if (verts == NULL || ind == NULL)
	{
		return;
	}
	for (int i = 0; i < 4; ++i)
	{
		set_vertex(fs, &verts[i], x[i], y[i], u[i], v[i], c);
		verts[i].ex = ex;
		verts[i].ey = ey;
	}
	static const uint32_t quad[6] = {0, 1, 2, 2, 3, 0};
	for (int i = 0; i < 6; ++i)
	{
		ind[i] = base + quad[i];
	}
	add_triangles(fs, s, first, 6);
}

static void add_rect(const frame_state* fs, bool opaque, ld_rect r, draw_color c)
{
	const float x[4] = {(float)r.left, (float)r.right, (float)r.right, (float)r.left};
	const float y[4] = {(float)r.top, (float)r.top, (float)r.bottom, (float)r.bottom};
	const float z[4] = {0, 0, 0, 0};
	const bool clear_layer = opaque && fs->target != 0;
	const state s = make_state(clear_layer ? SH_LAYER : SH_SOLID, opaque);
	if (clear_layer)
	{
		c.r *= c.a;
		c.g *= c.a;
		c.b *= c.a;
	}
	add_quad(fs, &s, x, y, z, z, c, clear_layer ? (float)LAYER_CLEAR_MODE : 0.0f, 0);
}

static void add_glass(const frame_state* fs, const draw_rect_op* bar, bool shadow)
{
	const ld_rect r = bar->rect;
	const ld_rect outer = shadow ? draw_bar_shadow_bounds(r, DRAW_BAR_GLASS_SHADOW) : r;
	if (bar->colour.a < 0.01f || !visible(fs, outer))
	{
		return;
	}
	const float hx = (float)(((double)r.right - r.left) * 0.5);
	const float hy = (float)(((double)r.bottom - r.top) * 0.5);
	const float cx = (float)(((double)r.right + r.left) * 0.5);
	const float cy = (float)(((double)r.bottom + r.top) * 0.5);
	const state s = make_state(SH_GLASS, false);
	const float xs[] = {(float)outer.left, (float)r.left, (float)r.right, (float)outer.right};
	const float ys[] = {(float)outer.top, (float)r.top, (float)r.bottom, (float)outer.bottom};
	const uint32_t base = dev.vcount;
	const uint32_t first = dev.icount;

	if (!shadow)
	{
		const float x[4] = {xs[1], xs[2], xs[2], xs[1]};
		const float y[4] = {ys[1], ys[1], ys[2], ys[2]};
		const float u[4] = {-hx, hx, hx, -hx};
		const float v[4] = {-hy, -hy, hy, hy};
		add_quad(fs, &s, x, y, u, v, bar->colour, hx, hy);
		return;
	}

	gpu_vertex* vertices = take_vertices(16);
	uint32_t* indices = take_indices(8 * 6);
	if (vertices == NULL || indices == NULL)
	{
		return;
	}
	for (uint32_t y = 0; y < 4; ++y)
	{
		for (uint32_t x = 0; x < 4; ++x)
		{
			gpu_vertex* vertex = &vertices[y * 4 + x];
			set_vertex(fs, vertex, xs[x], ys[y], xs[x] - cx, ys[y] - cy, bar->colour);
			vertex->ex = hx;
			vertex->ey = hy;
		}
	}
	uint32_t n = 0;
	static const uint32_t pattern[] = {0, 1, 5, 5, 4, 0};
	for (uint32_t y = 0; y < 3; ++y)
	{
		for (uint32_t x = 0; x < 3; ++x)
		{
			if (x == 1 && y == 1)
			{
				continue;
			}
			for (size_t i = 0; i < sizeof pattern / sizeof pattern[0]; ++i)
			{
				indices[n++] = base + y * 4 + x + pattern[i];
			}
		}
	}
	add_triangles(fs, &s, first, n);
}

static draw_color with_alpha(draw_color c, float alpha)
{
	c.a = alpha;
	return c;
}

/* A rounded rectangle is nine patches: its middle and sides solid, its corners circles whose edge the shader smooths.
   The corners' texture coordinates reach U at the outer rectangle, which stands two pixels beyond the edge, so that the
   circle of radius r about the inner corner is where the CPU rasteriser's corner is. */
static void fill_rounded(const frame_state* fs, ld_rect rect, int32_t radius, draw_color c)
{
	const int32_t w = rect.right - rect.left;
	const int32_t h = rect.bottom - rect.top;
	int32_t r = radius;
	if (r > w / 2)
	{
		r = w / 2;
	}
	if (r > h / 2)
	{
		r = h / 2;
	}
	if (r <= 0)
	{
		add_rect(fs, false, rect, c);
		return;
	}
	const float U = (5.0f / 6.0f) * (float)(r + 2) / (float)r;
	const float xs[4] = {(float)rect.left - 2.0f, (float)(rect.left + r), (float)(rect.right - r),
	                     (float)rect.right + 2.0f};
	const float ys[4] = {(float)rect.top - 2.0f, (float)(rect.top + r), (float)(rect.bottom - r),
	                     (float)rect.bottom + 2.0f};
	const float us[4] = {-U, 0.0f, 0.0f, U};
	const uint32_t base = dev.vcount;
	gpu_vertex* verts = take_vertices(16);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(9 * 6);
	if (verts == NULL || ind == NULL)
	{
		return;
	}
	for (int row = 0; row < 4; ++row)
	{
		for (int col = 0; col < 4; ++col)
		{
			set_vertex(fs, &verts[row * 4 + col], xs[col], ys[row], us[col], us[row], c);
		}
	}
	int k = 0;
	for (int row = 0; row < 3; ++row)
	{
		for (int col = 0; col < 3; ++col)
		{
			const uint32_t a = base + (uint32_t)(row * 4 + col);
			const uint32_t quad[6] = {a, a + 1, a + 5, a + 5, a + 4, a};
			for (int i = 0; i < 6; ++i)
			{
				ind[k++] = quad[i];
			}
		}
	}
	const state s = make_state(SH_CIRCLE, false);
	add_triangles(fs, &s, first, 54);
}

/* The ring between two rectangles, the colour mixing from one to the other across it. */
static void fill_border(const frame_state* fs, ld_rect inside, ld_rect outside, draw_color ci, draw_color co)
{
	if (ci.a < 0.01f && co.a < 0.01f)
	{
		return;
	}
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(8);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(24);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	set_vertex(fs, &v[0], (float)outside.left, (float)outside.bottom, 0, 0, co);
	set_vertex(fs, &v[1], (float)outside.left, (float)outside.top, 0, 0, co);
	set_vertex(fs, &v[2], (float)inside.left, (float)inside.bottom, 0, 0, ci);
	set_vertex(fs, &v[3], (float)inside.left, (float)inside.top, 0, 0, ci);
	set_vertex(fs, &v[4], (float)outside.right, (float)outside.top, 0, 0, co);
	set_vertex(fs, &v[5], (float)inside.right, (float)inside.top, 0, 0, ci);
	set_vertex(fs, &v[6], (float)outside.right, (float)outside.bottom, 0, 0, co);
	set_vertex(fs, &v[7], (float)inside.right, (float)inside.bottom, 0, 0, ci);
	static const uint32_t order[24] = {0, 1, 2, 2, 1, 3, 1, 4, 3, 3, 4, 5, 4, 6, 5, 5, 6, 7, 6, 0, 7, 7, 0, 2};
	for (int i = 0; i < 24; ++i)
	{
		ind[i] = base + order[i];
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, 24);
}

/* A soft shadow within a rectangle, black, as the rasteriser's: nothing inside the rectangle inset by the width, and
   outside it an alpha of (1 - d^2)^3, d being the distance from the inset rectangle in widths. A grid over the
   rectangle whose middle cell is the inset rectangle and left out, the alpha computed at each node. */
static void fill_shadow(const frame_state* fs, ld_rect r, int32_t width, float alpha)
{
	if (width <= 0 || alpha <= 0.0f || ld_rect_is_empty(r))
	{
		return;
	}
	const float w = (float)width;
	const float cx = (float)(r.left + r.right) * 0.5f;
	const float cy = (float)(r.top + r.bottom) * 0.5f;
	float hx = (float)(r.right - r.left) * 0.5f - w;
	float hy = (float)(r.bottom - r.top) * 0.5f - w;
	if (hx < 0.0f)
	{
		hx = 0.0f;
	}
	if (hy < 0.0f)
	{
		hy = 0.0f;
	}
	enum
	{
		N = 2 * SHADOW_STEPS + 2
	};
	float xs[N];
	float ys[N];
	for (int i = 0; i <= SHADOW_STEPS; ++i)
	{
		const float t = (float)i / (float)SHADOW_STEPS;
		xs[i] = (float)r.left + ((cx - hx) - (float)r.left) * t;
		xs[N - 1 - i] = (float)r.right - ((float)r.right - (cx + hx)) * t;
		ys[i] = (float)r.top + ((cy - hy) - (float)r.top) * t;
		ys[N - 1 - i] = (float)r.bottom - ((float)r.bottom - (cy + hy)) * t;
	}
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(N * N);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(((N - 1) * (N - 1) - 1) * 6);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	for (int row = 0; row < N; ++row)
	{
		float dy = fabsf(ys[row] - cy) - hy;
		dy = (dy < 0.0f ? 0.0f : dy) / w;
		for (int col = 0; col < N; ++col)
		{
			float dx = fabsf(xs[col] - cx) - hx;
			dx = (dx < 0.0f ? 0.0f : dx) / w;
			float k = 1.0f - (dx * dx + dy * dy);
			k = k > 0.0f ? k * k * k : 0.0f;
			const draw_color c = {0.0f, 0.0f, 0.0f, alpha * k};
			set_vertex(fs, &v[row * N + col], xs[col], ys[row], 0, 0, c);
		}
	}
	uint32_t k = 0;
	for (int row = 0; row < N - 1; ++row)
	{
		for (int col = 0; col < N - 1; ++col)
		{
			if (row == SHADOW_STEPS && col == SHADOW_STEPS)
			{
				continue;
			}
			const uint32_t a = base + (uint32_t)(row * N + col);
			const uint32_t quad[6] = {a, a + 1, a + N + 1, a + N + 1, a + N, a};
			for (int i = 0; i < 6; ++i)
			{
				ind[k++] = quad[i];
			}
		}
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, k);
}

/* A bar: the centre's colour at the middle, the corner's at the corners, and linear between, as four triangles. */
static void fill_gradient(const frame_state* fs, ld_rect r, draw_color centre, draw_color corner)
{
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(5);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(12);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	set_vertex(fs, &v[0], (float)r.left, (float)r.top, 0, 0, corner);
	set_vertex(fs, &v[1], (float)r.right, (float)r.top, 0, 0, corner);
	set_vertex(fs, &v[2], (float)r.right, (float)r.bottom, 0, 0, corner);
	set_vertex(fs, &v[3], (float)r.left, (float)r.bottom, 0, 0, corner);
	set_vertex(fs, &v[4], (float)(r.left + r.right) * 0.5f, (float)(r.top + r.bottom) * 0.5f, 0, 0, centre);
	static const uint32_t order[12] = {0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4};
	for (int i = 0; i < 12; ++i)
	{
		ind[i] = base + order[i];
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, 12);
}

/* A line of a width, its edges feathered by half a pixel of alpha as the rasteriser's are. */
static void fill_line(const frame_state* fs, ld_pointf a, ld_pointf b, float width, draw_color c)
{
	if (!(width > 0.0f) || c.a < 0.01f)
	{
		return;
	}
	const float dx = b.x - a.x;
	const float dy = b.y - a.y;
	const float length = sqrtf(dx * dx + dy * dy);
	const float ux = length > 0.0001f ? dx / length : 1.0f;
	const float uy = length > 0.0001f ? dy / length : 0.0f;
	const float nx = -uy;
	const float ny = ux;
	const float half = width * 0.5f;
	const float outer = half + 0.5f;
	const float inner = half - 0.5f > 0.25f ? half - 0.5f : 0.25f;
	const draw_color clear = with_alpha(c, 0.0f);
	const float oax = a.x - ux * outer;
	const float oay = a.y - uy * outer;
	const float obx = b.x + ux * outer;
	const float oby = b.y + uy * outer;
	const float iax = a.x - ux * inner;
	const float iay = a.y - uy * inner;
	const float ibx = b.x + ux * inner;
	const float iby = b.y + uy * inner;
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(8);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(30);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	set_vertex(fs, &v[0], oax + nx * outer, oay + ny * outer, 0, 0, clear);
	set_vertex(fs, &v[1], obx + nx * outer, oby + ny * outer, 0, 0, clear);
	set_vertex(fs, &v[2], iax + nx * inner, iay + ny * inner, 0, 0, c);
	set_vertex(fs, &v[3], ibx + nx * inner, iby + ny * inner, 0, 0, c);
	set_vertex(fs, &v[4], oax - nx * outer, oay - ny * outer, 0, 0, clear);
	set_vertex(fs, &v[5], obx - nx * outer, oby - ny * outer, 0, 0, clear);
	set_vertex(fs, &v[6], iax - nx * inner, iay - ny * inner, 0, 0, c);
	set_vertex(fs, &v[7], ibx - nx * inner, iby - ny * inner, 0, 0, c);
	static const uint32_t order[30] = {0, 1, 3, 3, 2, 0, 4, 6, 5, 5, 6, 7, 2, 3, 7,
	                                   7, 6, 2, 0, 2, 6, 6, 4, 0, 1, 5, 7, 7, 3, 1};
	for (int i = 0; i < 30; ++i)
	{
		ind[i] = base + order[i];
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, 30);
}

static void ring(gpu_vertex* out, const frame_state* fs, float cx, float cy, float rx, float ry, draw_color c)
{
	for (int i = 0; i < SEGMENTS; ++i)
	{
		const float angle = 6.28318530718f * (float)i / (float)SEGMENTS;
		set_vertex(fs, &out[i], cx + cosf(angle) * rx, cy + sinf(angle) * ry, 0, 0, c);
	}
}

static float at_least(float v, float least)
{
	return v > least ? v : least;
}

/* A filled ellipse: a fan to a ring half a pixel inside its edge, and a feathered ring half a pixel outside it. */
static void fill_ellipse(const frame_state* fs, ld_rect r, draw_color c)
{
	if (ld_rect_is_empty(r) || c.a < 0.01f)
	{
		return;
	}
	const float cx = (float)(r.left + r.right) * 0.5f;
	const float cy = (float)(r.top + r.bottom) * 0.5f;
	const float rx = (float)(r.right - r.left) * 0.5f;
	const float ry = (float)(r.bottom - r.top) * 0.5f;
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(1 + 2 * SEGMENTS);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(SEGMENTS * 9);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	set_vertex(fs, &v[0], cx, cy, 0, 0, c);
	ring(&v[1], fs, cx, cy, at_least(rx - 0.5f, 0.01f), at_least(ry - 0.5f, 0.01f), c);
	ring(&v[1 + SEGMENTS], fs, cx, cy, rx + 0.5f, ry + 0.5f, with_alpha(c, 0.0f));
	uint32_t k = 0;
	for (uint32_t i = 0; i < SEGMENTS; ++i)
	{
		const uint32_t next = (i + 1) % SEGMENTS;
		const uint32_t tri[9] =
			{0, 1 + i, 1 + next, 1 + i, 1 + SEGMENTS + i, 1 + SEGMENTS + next, 1 + i, 1 + SEGMENTS + next, 1 + next};
		for (int j = 0; j < 9; ++j)
		{
			ind[k++] = base + tri[j];
		}
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, k);
}

static void stroke_ellipse(const frame_state* fs, ld_rect r, float width, draw_color c)
{
	if (ld_rect_is_empty(r) || !(width > 0.0f) || c.a < 0.01f)
	{
		return;
	}
	const float rx = (float)(r.right - r.left) * 0.5f;
	const float ry = (float)(r.bottom - r.top) * 0.5f;
	if (width >= (rx < ry ? rx : ry))
	{
		fill_ellipse(fs, r, c);
		return;
	}
	const float cx = (float)(r.left + r.right) * 0.5f;
	const float cy = (float)(r.top + r.bottom) * 0.5f;
	const float irx = at_least(rx - width, 0.01f);
	const float iry = at_least(ry - width, 0.01f);
	const draw_color clear = with_alpha(c, 0.0f);
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(4 * SEGMENTS);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(3 * SEGMENTS * 6);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	ring(&v[0], fs, cx, cy, rx + 0.5f, ry + 0.5f, clear);
	ring(&v[SEGMENTS], fs, cx, cy, rx, ry, c);
	ring(&v[2 * SEGMENTS], fs, cx, cy, irx, iry, c);
	ring(&v[3 * SEGMENTS], fs, cx, cy, at_least(irx - 0.5f, 0.005f), at_least(iry - 0.5f, 0.005f), clear);
	uint32_t k = 0;
	for (uint32_t layer = 0; layer < 3; ++layer)
	{
		for (uint32_t i = 0; i < SEGMENTS; ++i)
		{
			const uint32_t next = (i + 1) % SEGMENTS;
			const uint32_t f0 = layer * SEGMENTS;
			const uint32_t f1 = (layer + 1) * SEGMENTS;
			const uint32_t tri[6] = {f0 + i, f0 + next, f1 + next, f0 + i, f1 + next, f1 + i};
			for (int j = 0; j < 6; ++j)
			{
				ind[k++] = base + tri[j];
			}
		}
	}
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, k);
}

static void fill_triangle(const frame_state* fs, ld_pointf a, ld_pointf b, ld_pointf c, draw_color colour)
{
	if (colour.a < 0.01f)
	{
		return;
	}
	const uint32_t base = dev.vcount;
	gpu_vertex* v = take_vertices(3);
	const uint32_t first = dev.icount;
	uint32_t* ind = take_indices(3);
	if (v == NULL || ind == NULL)
	{
		return;
	}
	set_vertex(fs, &v[0], a.x, a.y, 0, 0, colour);
	set_vertex(fs, &v[1], b.x, b.y, 0, 0, colour);
	set_vertex(fs, &v[2], c.x, c.y, 0, 0, colour);
	ind[0] = base;
	ind[1] = base + 1;
	ind[2] = base + 2;
	const state s = make_state(SH_SOLID, false);
	add_triangles(fs, &s, first, 3);
}

/* ---- Textures and the atlas -------------------------------------------------------------------------------------- */

static DXGI_FORMAT format_of(dd_pixel_format f)
{
	switch (f)
	{
	case DD_PIXEL_BGRA8: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DD_PIXEL_BGRX8: return DXGI_FORMAT_B8G8R8X8_UNORM;
	case DD_PIXEL_RGBA16:
	case DD_PIXEL_RGBX16: return DXGI_FORMAT_R16G16B16A16_UNORM;
	case DD_PIXEL_NV12:
	case DD_PIXEL_GRAY8:
	case DD_PIXEL_P010: break;
	}
	return DXGI_FORMAT_UNKNOWN;
}

/* Whether the GPU can draw a texture as it is: a packed, wide or grey picture, upright. */
static bool planar_texture(dd_pixel_format format)
{
	return format == DD_PIXEL_NV12 || format == DD_PIXEL_P010;
}

static bool texture_drawable(const dd_image_view* view)
{
	if (view == NULL || view->pixels == NULL)
	{
		return false;
	}
	if (planar_texture(view->format))
	{
		if (view->chroma == NULL)
		{
			return false;
		}
	}
	else if (format_of(view->format) == DXGI_FORMAT_UNKNOWN && view->format != DD_PIXEL_GRAY8)
	{
		return false;
	}
	/* Past the device's largest texture, the picture could never be made: the CPU draws that frame, at once, rather
	   than after a failed upload each frame. */
	if (view->width > dev.max_side || view->height > dev.max_side)
	{
		return false;
	}
	return view->orientation == DD_ORIENTATION_NONE || view->orientation == DD_ORIENTATION_TOP_LEFT;
}

static uint32_t tex_hash(uint32_t index, bool mipped)
{
	return ((index << 1) | (mipped ? 1u : 0u)) * UINT32_C(2654435761);
}

static void tex_map_insert_raw(struct win_gpu* g, uint32_t entry_idx)
{
	const uint32_t mask = g->tex_map_cap - 1u;
	uint32_t slot = tex_hash(g->tex[entry_idx].index, g->tex[entry_idx].mipped) & mask;
	while (g->tex_map[slot] != 0)
	{
		slot = (slot + 1u) & mask;
	}
	g->tex_map[slot] = entry_idx + 1u;
}

static void tex_map_rebuild(struct win_gpu* g, uint32_t min_cap)
{
	uint32_t cap = g->tex_map_cap;
	if (cap < min_cap)
	{
		cap = cap == 0 ? 64u : cap;
		while (cap < min_cap && cap <= UINT32_MAX / 2)
		{
			cap *= 2u;
		}
		uint32_t* grown = (uint32_t*)gpu_alloc((size_t)cap * sizeof(uint32_t));
		if (grown == NULL)
		{
			gpu_free(g->tex_map, (size_t)g->tex_map_cap * sizeof(uint32_t));
			g->tex_map = NULL;
			g->tex_map_cap = 0;
			return;
		}
		gpu_free(g->tex_map, (size_t)g->tex_map_cap * sizeof(uint32_t));
		g->tex_map = grown;
		g->tex_map_cap = cap;
	}
	else if (g->tex_map != NULL)
	{
		memset(g->tex_map, 0, (size_t)g->tex_map_cap * sizeof(uint32_t));
	}
	if (g->tex_map == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < g->tex_count; ++i)
	{
		tex_map_insert_raw(g, i);
	}
}

static tex_entry* tex_find(struct win_gpu* g, uint32_t index, bool mipped)
{
	if (g->tex_map != NULL && g->tex_map_cap != 0)
	{
		const uint32_t mask = g->tex_map_cap - 1u;
		uint32_t slot = tex_hash(index, mipped) & mask;
		for (;;)
		{
			const uint32_t v = g->tex_map[slot];
			if (v == 0)
			{
				return NULL;
			}
			tex_entry* e = &g->tex[v - 1u];
			if (e->index == index && e->mipped == mipped)
			{
				return e;
			}
			slot = (slot + 1u) & mask;
		}
	}
	for (uint32_t i = 0; i < g->tex_count; ++i)
	{
		if (g->tex[i].index == index && g->tex[i].mipped == mipped)
		{
			return &g->tex[i];
		}
	}
	return NULL;
}

static bool texture_chroma(const dd_image_view* view, D3D11_TEXTURE2D_DESC desc, ID3D11Texture2D** tex_out,
                           ID3D11ShaderResourceView** srv_out)
{
	*tex_out = NULL;
	*srv_out = NULL;
	desc.Width = (desc.Width + 1) / 2;
	desc.Height = (desc.Height + 1) / 2;
	desc.Format = view->format == DD_PIXEL_P010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
	const D3D11_SUBRESOURCE_DATA data = {view->chroma, (UINT)view->chroma_stride, 0};
	ID3D11Texture2D* tex = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(dev.device, &desc, &data, &tex)))
	{
		return false;
	}
	ID3D11ShaderResourceView* srv = NULL;
	if (FAILED(ID3D11Device_CreateShaderResourceView(dev.device, (ID3D11Resource*)tex, NULL, &srv)))
	{
		com_release(tex);
		return false;
	}
	*tex_out = tex;
	*srv_out = srv;
	return true;
}

static int32_t format_bpp(dd_pixel_format f)
{
	switch (f)
	{
	case DD_PIXEL_BGRA8:
	case DD_PIXEL_BGRX8: return 4;
	case DD_PIXEL_RGBA16:
	case DD_PIXEL_RGBX16: return 8;
	case DD_PIXEL_NV12:
	case DD_PIXEL_GRAY8:
	case DD_PIXEL_P010: break;
	}
	return 0;
}

/* Luma as grey, for the colour shaders, which read all three channels: the rectangle r of a GRAY8 view as BGRX rows of
   its own width. */
static void expand_gray(const dd_image_view* view, ld_rect r, uint8_t* out)
{
	const size_t width = (size_t)(r.right - r.left);
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* row = view->pixels + (ptrdiff_t)y * view->stride + r.left;
		uint8_t* px = out + (size_t)(y - r.top) * width * 4;
		for (size_t x = 0; x < width; ++x, px += 4)
		{
			px[0] = px[1] = px[2] = row[x];
			px[3] = 255;
		}
	}
}

/* The rectangle r of a GRAY8 view, expanded, into the texture it already has. */
static bool update_gray(ID3D11Texture2D* tex, const dd_image_view* view, ld_rect r)
{
	dd_arena temp;
	win_arena(&temp, 4096);
	const size_t width = (size_t)(r.right - r.left);
	uint8_t* expanded = (uint8_t*)dd_arena_alloc_uninit(&temp, width * (size_t)(r.bottom - r.top) * 4, 4);
	if (expanded == NULL)
	{
		dd_arena_free(&temp);
		return false;
	}
	expand_gray(view, r, expanded);
	D3D11_BOX box;
	box.left = (UINT)r.left;
	box.top = (UINT)r.top;
	box.right = (UINT)r.right;
	box.bottom = (UINT)r.bottom;
	box.front = 0;
	box.back = 1;
	ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)tex, 0, &box, expanded, (UINT)width * 4, 0);
	dd_arena_free(&temp);
	return true;
}

static ID3D11ShaderResourceView* texture_srv(struct win_gpu* g, const draw_textures* textures, draw_texture_ref ref,
                                             uint32_t version, const dd_image_view* view, bool mipped,
                                             ID3D11ShaderResourceView** chroma_out)
{
	tex_entry* existing = tex_find(g, ref.index, mipped);
	if (existing != NULL && existing->generation == ref.generation && existing->version == version)
	{
		if (chroma_out != NULL)
		{
			*chroma_out = existing->chroma;
		}
		return existing->srv;
	}
	/* A picture replaced in place - a layer drawn again, a video's next frame - of the same size and format is uploaded
	   into the texture it had, which is not made again. */
	if (existing != NULL && existing->generation == ref.generation && !mipped && existing->tex != NULL)
	{
		if (planar_texture(view->format))
		{
			if (existing->uv_tex != NULL)
			{
				D3D11_TEXTURE2D_DESC y_desc;
				D3D11_TEXTURE2D_DESC uv_desc;
				memset(&y_desc, 0, sizeof y_desc);
				memset(&uv_desc, 0, sizeof uv_desc);
				ID3D11Texture2D_GetDesc(existing->tex, &y_desc);
				ID3D11Texture2D_GetDesc(existing->uv_tex, &uv_desc);
				const DXGI_FORMAT want_y = view->format == DD_PIXEL_P010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
				const DXGI_FORMAT want_uv = view->format == DD_PIXEL_P010 ? DXGI_FORMAT_R16G16_UNORM
				                                                          : DXGI_FORMAT_R8G8_UNORM;
				if (y_desc.Width == (UINT)view->width && y_desc.Height == (UINT)view->height &&
				    y_desc.Format == want_y && uv_desc.Width == ((UINT)view->width + 1u) / 2u &&
				    uv_desc.Height == ((UINT)view->height + 1u) / 2u && uv_desc.Format == want_uv)
				{
					ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)existing->tex, 0, NULL,
					                                      view->pixels, (UINT)view->stride, 0);
					ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)existing->uv_tex, 0, NULL,
					                                      view->chroma, (UINT)view->chroma_stride, 0);
					existing->version = version;
					if (chroma_out != NULL)
					{
						*chroma_out = existing->chroma;
					}
					return existing->srv;
				}
			}
		}
		else
		{
			D3D11_TEXTURE2D_DESC held;
			memset(&held, 0, sizeof held);
			ID3D11Texture2D_GetDesc(existing->tex, &held);
			const bool gray = view->format == DD_PIXEL_GRAY8;
			const DXGI_FORMAT want = gray ? DXGI_FORMAT_B8G8R8X8_UNORM : format_of(view->format);
			if (held.Width == (UINT)view->width && held.Height == (UINT)view->height && held.Format == want)
			{
				ld_rect area = {0, 0, view->width, view->height};
				ld_rect dirty = {0, 0, 0, 0};
				const int32_t bpp = gray ? 1 : format_bpp(view->format);
				const bool partial = bpp != 0 && textures != NULL &&
				                     draw_textures_dirty(textures, ref, existing->version, &dirty) &&
				                     !ld_rect_is_empty(dirty);
				if (partial)
				{
					area = ld_rect_intersect(dirty, area);
				}
				bool updated = true;
				if (gray)
				{
					updated = ld_rect_is_empty(area) || update_gray(existing->tex, view, area);
				}
				else if (partial && !ld_rect_is_empty(area))
				{
					D3D11_BOX box;
					box.left = (UINT)area.left;
					box.top = (UINT)area.top;
					box.right = (UINT)area.right;
					box.bottom = (UINT)area.bottom;
					box.front = 0;
					box.back = 1;
					ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)existing->tex, 0, &box,
					                                      view->pixels + (ptrdiff_t)area.top * view->stride +
					                                          (ptrdiff_t)area.left * bpp,
					                                      (UINT)view->stride, 0);
				}
				else if (!partial)
				{
					ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)existing->tex, 0, NULL,
					                                      view->pixels, (UINT)view->stride, 0);
				}
				if (!updated)
				{
					return NULL;
				}
				existing->version = version;
				if (chroma_out != NULL)
				{
					*chroma_out = existing->chroma;
				}
				return existing->srv;
			}
		}
	}
	D3D11_TEXTURE2D_DESC desc;
	memset(&desc, 0, sizeof desc);
	desc.Width = (UINT)view->width;
	desc.Height = (UINT)view->height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA data;
	memset(&data, 0, sizeof data);
	dd_arena temp;
	win_arena(&temp, 4096);
	if (view->format == DD_PIXEL_GRAY8)
	{
		desc.Format = DXGI_FORMAT_B8G8R8X8_UNORM;
		uint8_t* expanded = (uint8_t*)dd_arena_alloc_uninit(&temp, (size_t)view->width * (size_t)view->height * 4, 4);
		if (expanded == NULL)
		{
			dd_arena_free(&temp);
			return NULL;
		}
		const ld_rect all = {0, 0, view->width, view->height};
		expand_gray(view, all, expanded);
		data.pSysMem = expanded;
		data.SysMemPitch = (UINT)view->width * 4;
	}
	else
	{
		desc.Format = view->format == DD_PIXEL_NV12   ? DXGI_FORMAT_R8_UNORM
		              : view->format == DD_PIXEL_P010 ? DXGI_FORMAT_R16_UNORM
		                                              : format_of(view->format);
		data.pSysMem = view->pixels;
		data.SysMemPitch = (UINT)view->stride;
	}
	if (mipped)
	{
		/* A panorama ignores alpha, but BGRA supports render targets on adapters where BGRX does not. */
		if (desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM)
		{
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		}
		UINT support = 0;
		if (FAILED(ID3D11Device_CheckFormatSupport(dev.device, desc.Format, &support)) ||
		    (support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) == 0)
		{
			dd_arena_free(&temp);
			return NULL;
		}
		desc.MipLevels = 0;
		desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
		desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	}
	ID3D11Texture2D* tex = NULL;
	ID3D11ShaderResourceView* srv = NULL;
	const HRESULT hr = ID3D11Device_CreateTexture2D(dev.device, &desc, mipped ? NULL : &data, &tex);
	if (SUCCEEDED(hr) && mipped)
	{
		ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)tex, 0, NULL, data.pSysMem,
		                                      data.SysMemPitch, 0);
	}
	dd_arena_free(&temp);
	if (FAILED(hr))
	{
		return NULL;
	}
	if (FAILED(ID3D11Device_CreateShaderResourceView(dev.device, (ID3D11Resource*)tex, NULL, &srv)))
	{
		ID3D11Texture2D_Release(tex);
		return NULL;
	}
	if (mipped)
	{
		ID3D11DeviceContext_GenerateMips(dev.context, srv);
	}
	ID3D11Texture2D* uv_tex = NULL;
	ID3D11ShaderResourceView* chroma = NULL;
	if (planar_texture(view->format))
	{
		if (!texture_chroma(view, desc, &uv_tex, &chroma))
		{
			com_release(tex);
			tex = NULL;
			com_release(srv);
			srv = NULL;
			return NULL;
		}
	}
	/* The slot's older texture, of an earlier generation, goes: its ref is stale. */
	tex_entry* slot = existing;
	bool appended = false;
	if (slot != NULL)
	{
		com_release(slot->srv);
		slot->srv = NULL;
		com_release(slot->tex);
		slot->tex = NULL;
		com_release(slot->uv_tex);
		slot->uv_tex = NULL;
		com_release(slot->chroma);
		slot->chroma = NULL;
	}
	else
	{
		if (!grow((void**)&g->tex, &g->tex_cap, g->tex_count + 1, sizeof(tex_entry)))
		{
			ID3D11ShaderResourceView_Release(srv);
			ID3D11Texture2D_Release(tex);
			com_release(uv_tex);
			uv_tex = NULL;
			com_release(chroma);
			chroma = NULL;
			return NULL;
		}
		slot = &g->tex[g->tex_count++];
		appended = true;
	}
	slot->index = ref.index;
	slot->generation = ref.generation;
	slot->version = version;
	slot->mipped = mipped;
	slot->tex = tex;
	slot->uv_tex = uv_tex;
	slot->srv = srv;
	slot->chroma = chroma;
	if (appended)
	{
		if (g->tex_map == NULL || g->tex_count * 2u >= g->tex_map_cap)
		{
			tex_map_rebuild(g, g->tex_count * 2u + 1u);
		}
		else
		{
			tex_map_insert_raw(g, g->tex_count - 1u);
		}
	}
	if (chroma_out != NULL)
	{
		*chroma_out = chroma;
	}
	return srv;
}

/* A texture the table no longer holds - removed, or the table cleared - is released at once rather than with the
   window: a picture can be large, and nothing else would drop it. */
static void sweep_textures(struct win_gpu* g, const draw_textures* textures)
{
	uint32_t kept = 0;
	for (uint32_t i = 0; i < g->tex_count; ++i)
	{
		tex_entry* e = &g->tex[i];
		draw_texture_ref ref;
		ref.index = e->index;
		ref.generation = e->generation;
		if (textures != NULL && draw_textures_info(textures, ref) != NULL)
		{
			g->tex[kept++] = *e;
			continue;
		}
		com_release(e->srv);
		e->srv = NULL;
		com_release(e->tex);
		e->tex = NULL;
		com_release(e->uv_tex);
		e->uv_tex = NULL;
		com_release(e->chroma);
		e->chroma = NULL;
	}
	if (kept != g->tex_count)
	{
		g->tex_count = kept;
		if (g->tex_map != NULL)
		{
			tex_map_rebuild(g, g->tex_map_cap);
		}
	}
}

/* One atlas page as a texture the device keeps, made again whole when its epoch changes and updated by the rectangle
   written since otherwise. The device is shared by every window, so there is one copy, and whichever window presents
   first takes the changes. */
static void sync_atlas(const pf_frame* frame)
{
	draw_atlas* atlas = frame->atlas;
	if (atlas == NULL)
	{
		return;
	}
	const uint64_t epoch = draw_atlas_epoch(atlas);
	if (!dev.atlas_known || epoch != dev.atlas_epoch)
	{
		release_atlas();
	}
	for (uint32_t f = 0; f < 2; ++f)
	{
		const draw_glyph_format format = f == 0 ? DRAW_GLYPH_COVERAGE : DRAW_GLYPH_COLOUR;
		for (uint32_t p = 0; p < 2; ++p)
		{
			dd_image_view view;
			memset(&view, 0, sizeof view);
			if (draw_atlas_page(atlas, format, p, &view) != DD_OK || view.pixels == NULL)
			{
				continue;
			}
			atlas_page* page = &dev.atlas[f][p];
			const ld_rect dirty = draw_atlas_take_dirty(atlas, format, p);
			if (page->tex == NULL)
			{
				D3D11_TEXTURE2D_DESC desc;
				memset(&desc, 0, sizeof desc);
				desc.Width = (UINT)view.width;
				desc.Height = (UINT)view.height;
				desc.MipLevels = 1;
				desc.ArraySize = 1;
				desc.Format = f == 0 ? DXGI_FORMAT_A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
				desc.SampleDesc.Count = 1;
				desc.Usage = D3D11_USAGE_DEFAULT;
				desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				D3D11_SUBRESOURCE_DATA data;
				data.pSysMem = view.pixels;
				data.SysMemPitch = (UINT)view.stride;
				data.SysMemSlicePitch = 0;
				if (FAILED(ID3D11Device_CreateTexture2D(dev.device, &desc, &data, &page->tex)))
				{
					continue;
				}
				if (FAILED(ID3D11Device_CreateShaderResourceView(dev.device, (ID3D11Resource*)page->tex, NULL,
				                                                 &page->srv)))
				{
					com_release(page->tex);
					page->tex = NULL;
					continue;
				}
				page->width = view.width;
				page->height = view.height;
			}
			else if (!ld_rect_is_empty(dirty))
			{
				const int32_t bpp = f == 0 ? 1 : 4;
				D3D11_BOX box;
				box.left = (UINT)dirty.left;
				box.top = (UINT)dirty.top;
				box.right = (UINT)dirty.right;
				box.bottom = (UINT)dirty.bottom;
				box.front = 0;
				box.back = 1;
				ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)page->tex, 0, &box,
				                                      view.pixels + (ptrdiff_t)dirty.top * view.stride +
				                                          (ptrdiff_t)dirty.left * bpp,
				                                      (UINT)view.stride, 0);
			}
		}
	}
	dev.atlas_epoch = epoch;
	dev.atlas_known = true;
}

static void add_text(const frame_state* fs, const pf_frame* frame, const draw_cmd* cmd)
{
	const draw_text_layout* layout = draw_list_layout(frame->list, cmd);
	if (layout == NULL)
	{
		return;
	}
	const draw_highlight_view highlights = draw_list_highlights(frame->list, cmd);
	size_t count = 0;
	draw_glyph_quad_slice out;
	out.p = dev.quads;
	out.len = dev.quad_cap;
	dd_status status = draw_text_glyph_quads(layout, frame->atlas, cmd->p.text.origin, cmd->p.text.colour, highlights,
	                                         out, &count);
	if (status == DD_TOO_SMALL)
	{
		draw_glyph_quad* bigger = (draw_glyph_quad*)gpu_alloc(count * sizeof *bigger);
		if (bigger == NULL)
		{
			dev.failed = true;
			return;
		}
		gpu_free(dev.quads, dev.quad_cap * sizeof(draw_glyph_quad));
		dev.quads = bigger;
		dev.quad_cap = count;
		out.p = dev.quads;
		out.len = dev.quad_cap;
		status = draw_text_glyph_quads(layout, frame->atlas, cmd->p.text.origin, cmd->p.text.colour, highlights, out,
		                               &count);
	}
	if (status != DD_OK)
	{
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const draw_glyph_quad* q = &dev.quads[i];
		const bool colour = q->format == DRAW_GLYPH_COLOUR;
		const atlas_page* page = &dev.atlas[colour ? 1 : 0][q->page & 1];
		if (page->srv == NULL || page->width <= 0 || page->height <= 0 || !visible(fs, q->dst))
		{
			continue;
		}
		state s = make_state(colour ? SH_RGB_PLAIN : SH_FONT, false);
		s.srv = page->srv;
		const float x[4] = {(float)q->dst.left, (float)q->dst.right, (float)q->dst.right, (float)q->dst.left};
		const float y[4] = {(float)q->dst.top, (float)q->dst.top, (float)q->dst.bottom, (float)q->dst.bottom};
		const float pw = (float)page->width;
		const float ph = (float)page->height;
		const float u[4] = {(float)q->src.left / pw, (float)q->src.right / pw, (float)q->src.right / pw,
		                    (float)q->src.left / pw};
		const float v[4] = {(float)q->src.top / ph, (float)q->src.top / ph, (float)q->src.bottom / ph,
		                    (float)q->src.bottom / ph};
		/* A colour glyph is drawn as it is: only its opacity is the text's. */
		draw_color c = q->colour;
		if (colour)
		{
			c.r = c.g = c.b = 1.0f;
		}
		add_quad(fs, &s, x, y, u, v, c, pw, ph);
	}
}

static int32_t add_constants(const dd_view_u8 values)
{
	LD_CHECK(values.len <= TRANSFORM_FLOATS * sizeof(float));
	if (!grow((void**)&dev.transforms, &dev.tcap, (dev.tcount + 1) * TRANSFORM_FLOATS, sizeof(float)))
	{
		dev.failed = true;
		return -1;
	}
	float* out = dev.transforms + (size_t)dev.tcount * TRANSFORM_FLOATS;
	memset(out, 0, TRANSFORM_FLOATS * sizeof *out);
	memcpy(out, values.p, values.len);
	return (int32_t)dev.tcount++;
}

static void add_image(const frame_state* fs, struct win_gpu* g, const pf_frame* frame, const draw_cmd* cmd)
{
	draw_texture_ref ref;
	ld_rect src;
	float alpha;
	float x[4];
	float y[4];
	int32_t transform = -1;
	if (cmd->op == DRAW_OP_IMAGE)
	{
		ref = cmd->p.image.texture;
		src = cmd->p.image.src;
		alpha = cmd->p.image.alpha;
		const ld_rect d = cmd->p.image.dst;
		x[0] = x[3] = (float)d.left;
		x[1] = x[2] = (float)d.right;
		y[0] = y[1] = (float)d.top;
		y[2] = y[3] = (float)d.bottom;
	}
	else
	{
		ref = cmd->p.quad.texture;
		src = cmd->p.quad.src;
		alpha = cmd->p.quad.alpha;
		const draw_quad* q = draw_list_quad(frame->list, cmd);
		x[0] = q->a.x;
		y[0] = q->a.y;
		x[1] = q->b.x;
		y[1] = q->b.y;
		x[2] = q->c.x;
		y[2] = q->c.y;
		x[3] = q->d.x;
		y[3] = q->d.y;
		const draw_transform* t = cmd->op == DRAW_OP_IMAGE_GRADED ? draw_list_transform(frame->list, cmd) : NULL;
		if (t != NULL)
		{
			if (draw_transform_has_changes(t))
			{
				if (!grow((void**)&dev.transforms, &dev.tcap, (dev.tcount + 1) * TRANSFORM_FLOATS, sizeof(float)))
				{
					dev.failed = true;
					return;
				}
				float* out = dev.transforms + (size_t)dev.tcount * TRANSFORM_FLOATS;
				memcpy(out, t->curve, sizeof t->curve);
				out[256] = t->perspective_horizontal;
				out[257] = t->perspective_vertical;
				out[258] = t->has_perspective ? 1.0f : 0.0f;
				out[259] = t->has_color_changes ? 1.0f : 0.0f;
				out[260] = t->saturation;
				out[261] = t->vibrance;
				out[262] = t->red_gain;
				out[263] = t->green_gain;
				out[264] = t->blue_gain;
				out[265] = out[266] = out[267] = 0.0f;
				transform = (int32_t)dev.tcount++;
			}
		}
	}
	void* surface = draw_textures_video(frame->textures, ref);
	win_video_binding video = {0};
	const dd_image_view* view = draw_textures_info(frame->textures, ref);
	ID3D11ShaderResourceView* srv = NULL;
	ID3D11ShaderResourceView* chroma = NULL;
	/* The YUV shaders have no grade, so a graded planar picture is drawn from its CPU pixels. */
	if (surface != NULL && win_video_bind(surface, dev.device, &video) && (transform < 0 || video.chroma == NULL))
	{
		srv = video.luma;
		chroma = video.chroma;
		view = &video.view;
	}
	if (srv == NULL)
	{
		view = draw_textures_get(frame->textures, ref);
		if (!texture_drawable(view))
		{
			dev.failed = true;
			return;
		}
		srv = texture_srv(g, frame->textures, ref, draw_textures_version(frame->textures, ref), view, false, &chroma);
	}
	if (srv == NULL)
	{
		dev.failed = true;
		return;
	}
	const float w = (float)view->width;
	const float h = (float)view->height;
	if (ld_rect_is_empty(src))
	{
		src.left = 0;
		src.top = 0;
		src.right = view->width;
		src.bottom = view->height;
	}
	const float u[4] = {(float)src.left / w, (float)src.right / w, (float)src.right / w, (float)src.left / w};
	const float v[4] = {(float)src.top / h, (float)src.top / h, (float)src.bottom / h, (float)src.bottom / h};
	const uint8_t sampler = cmd->sampler;
	state s = make_state(sampler == DRAW_SAMPLER_POINT     ? SH_RGB_PLAIN
	                     : sampler == DRAW_SAMPLER_BICUBIC ? SH_RGB_BICUBIC
	                                                       : SH_RGB,
	                     false);
	/* A graded picture is read by a shader that has the grade's constants; the plain one has none. */
	if (transform >= 0 && s.shader == SH_RGB_PLAIN)
	{
		s.shader = SH_RGB;
	}
	s.sampler = sampler == DRAW_SAMPLER_POINT ? GPU_POINT : GPU_LINEAR;
	s.srv = srv;
	s.transform = transform;
	if (chroma != NULL)
	{
		const draw_yuv_params params = draw_yuv_params_of(view);
		s.shader = sampler == DRAW_SAMPLER_BICUBIC ? SH_YUV_BICUBIC : SH_YUV;
		s.chroma = chroma;
		s.transform = add_constants(dd_view_u8_make((const uint8_t*)&params, sizeof params));
		if (dev.failed)
		{
			return;
		}
	}
	const draw_color c = {1.0f, 1.0f, 1.0f, alpha};
	add_quad(fs, &s, x, y, u, v, c, w, h);
}

static void add_panorama(const frame_state* fs, struct win_gpu* g, const pf_frame* frame, const draw_panorama_op* pano,
                         const draw_panorama_params* p)
{
	if (!(pano->alpha > 0.0f) || !isfinite(pano->alpha) || !visible(fs, pano->dst) || !draw_panorama_camera_valid(p))
	{
		return;
	}
	const dd_image_view* view = frame->textures != NULL ? draw_textures_get(frame->textures, pano->texture) : NULL;
	if (view == NULL)
	{
		return;
	}
	ID3D11ShaderResourceView* srv = texture_srv(g, frame->textures, pano->texture,
	                                            draw_textures_version(frame->textures, pano->texture), view, true,
	                                            NULL);
	if (srv == NULL)
	{
		dev.failed = true;
		return;
	}

	const float constants[] = {p->yaw,     p->pitch,        p->tan_half_fov, p->aspect, p->longitude_left,
	                           p->u_scale, p->latitude_top, p->v_scale};
	state s = make_state(SH_PANORAMA, false);
	s.sampler = p->wraps ? GPU_WRAP_X : GPU_LINEAR;
	s.srv = srv;
	s.transform = add_constants(dd_view_u8_make((const uint8_t*)constants, sizeof constants));
	if (dev.failed)
	{
		return;
	}
	const ld_rect dst = pano->dst;
	const float x[4] = {(float)dst.left, (float)dst.right, (float)dst.right, (float)dst.left};
	const float y[4] = {(float)dst.top, (float)dst.top, (float)dst.bottom, (float)dst.bottom};
	const float u[4] = {0, 1, 1, 0};
	const float v[4] = {0, 0, 1, 1};
	const draw_color tint = {1, 1, 1, pano->alpha};
	add_quad(fs, &s, x, y, u, v, tint, (float)view->width, (float)view->height);
}

/* ---- The list ---------------------------------------------------------------------------------------------------- */

/* Whether the GPU path draws every command of the list as the CPU rasteriser does; and whether it has layers, and text,
   whose glyphs the atlas's pages are brought up to date for. */
static bool list_drawable(const pf_frame* frame, bool* has_layers, bool* has_text)
{
	const draw_cmd_view cmds = draw_list_commands(frame->list);
	uint32_t depth = 0;
	*has_layers = false;
	*has_text = false;
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* c = &cmds.p[i];
		switch ((draw_op)c->op)
		{
		/* The CPU rasteriser draws a polygon's coverage and a rounded rect's ring as the GPU path's shaders do not. */
		case DRAW_OP_POLYGON:
		case DRAW_OP_STROKE_ROUNDED_RECT: return false;
		case DRAW_OP_PANORAMA:
		{
			const draw_panorama_op* p = &c->p.panorama;
			const dd_image_view* view = frame->textures != NULL ? draw_textures_get(frame->textures, p->texture) : NULL;
			if (view != NULL &&
			    (!texture_drawable(view) || (!draw_pixel_is_packed(view->format) && !draw_pixel_is_wide(view->format))))
			{
				return false;
			}
			break;
		}
		case DRAW_OP_LAYER_PUSH:
			++depth;
			*has_layers = true;
			break;
		case DRAW_OP_LAYER_POP: --depth; break;
		case DRAW_OP_CLEAR:
		{
			/* The CPU can keep hidden RGB in a transparent clear, which a premultiplied target cannot store. */
			const draw_color colour = c->p.rect.colour;
			if (depth != 0 && colour.a == 0.0f && (colour.r != 0.0f || colour.g != 0.0f || colour.b != 0.0f))
			{
				return false;
			}
			break;
		}
		case DRAW_OP_IMAGE:
		case DRAW_OP_IMAGE_QUAD:
		case DRAW_OP_IMAGE_GRADED:
		{
			const draw_texture_ref ref = c->op == DRAW_OP_IMAGE ? c->p.image.texture : c->p.quad.texture;
			if (c->op == DRAW_OP_IMAGE && c->p.image.radius > 0)
			{
				return false;
			}
			if (draw_textures_video(frame->textures, ref) != NULL)
			{
				break;
			}
			const dd_image_view* view = draw_textures_info(frame->textures, ref);
			if (!texture_drawable(view))
			{
				return false;
			}
			if (planar_texture(view->format) && c->op == DRAW_OP_IMAGE_GRADED)
			{
				const draw_transform* t = draw_list_transform(frame->list, c);
				if (t != NULL && draw_transform_has_changes(t))
				{
					return false;
				}
			}
			break;
		}
		case DRAW_OP_FILL_RECT:
		case DRAW_OP_FILL_ROUNDED_RECT:
		case DRAW_OP_FILL_RECT_GRADIENT:
		case DRAW_OP_FILL_BORDER:
		case DRAW_OP_FILL_SHADOW:
		case DRAW_OP_BAR_SHADOW:
		case DRAW_OP_BAR_FACE:
		case DRAW_OP_FILL_ELLIPSE:
		case DRAW_OP_ELLIPSE:
		case DRAW_OP_FILL_TRIANGLE:
		case DRAW_OP_LINE:
		case DRAW_OP_TEXT: *has_text = true; break;
		case DRAW_OP_POLYLINE:
		case DRAW_OP_CLIP_PUSH:
		case DRAW_OP_CLIP_POP: break;
		}
	}
	return true;
}

static bool ensure_layer_target(layer_target* target, ld_size extent)
{
	if (target->rtv != NULL && target->extent.width >= extent.width && target->extent.height >= extent.height)
	{
		return true;
	}
	extent.width = (extent.width + LAYER_QUANTUM - 1) & ~(LAYER_QUANTUM - 1);
	extent.height = (extent.height + LAYER_QUANTUM - 1) & ~(LAYER_QUANTUM - 1);
	if (extent.width > dev.max_side || extent.height > dev.max_side ||
	    (int64_t)extent.width * extent.height > LAYER_MAX_PIXELS)
	{
		return false;
	}
	D3D11_TEXTURE2D_DESC desc = {0};
	desc.Width = (UINT)extent.width;
	desc.Height = (UINT)extent.height;
	desc.ArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	ID3D11Texture2D* tex = NULL;
	layer_target made = {0};
	if (FAILED(ID3D11Device_CreateTexture2D(dev.device, &desc, NULL, &tex)))
	{
		return false;
	}
	const bool ok = SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev.device, (ID3D11Resource*)tex, NULL, &made.rtv)) &&
	                SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev.device, (ID3D11Resource*)tex, NULL, &made.srv));
	com_release(tex);
	tex = NULL;
	if (!ok)
	{
		com_release(made.rtv);
		made.rtv = NULL;
		com_release(made.srv);
		made.srv = NULL;
		return false;
	}
	com_release(target->rtv);
	target->rtv = NULL;
	com_release(target->srv);
	target->srv = NULL;
	made.extent = extent;
	*target = made;
	return true;
}

static bool prepare_layer_targets(draw_layer_placement_view plan)
{
	ld_size extents[DRAW_LAYER_DEPTH] = {0};
	for (size_t i = 0; i < plan.len; ++i)
	{
		const draw_layer_placement* layer = &plan.p[i];
		const ld_rect b = layer->buffer;
		if (ld_rect_is_empty(b))
		{
			continue;
		}
		ld_size* extent = &extents[layer->depth];
		const int32_t w = b.right - b.left;
		const int32_t h = b.bottom - b.top;
		if (w > extent->width)
		{
			extent->width = w;
		}
		if (h > extent->height)
		{
			extent->height = h;
		}
	}
	for (size_t i = 0; i < DRAW_LAYER_DEPTH && extents[i].width != 0; ++i)
	{
		if (!ensure_layer_target(&dev.layers[i], extents[i]))
		{
			return false;
		}
	}
	return true;
}

static void add_layer(const frame_state* fs, const draw_cmd* c, const draw_layer_placement* layer, ld_rect hit)
{
	const ld_rect dst = layer->dst;
	const ld_rect src = layer->src;
	const double sx = (double)(src.right - src.left) / (dst.right - dst.left);
	const double sy = (double)(src.bottom - src.top) / (dst.bottom - dst.top);
	const float left = (float)(src.left + (hit.left - dst.left) * sx);
	const float right = (float)(src.left + (hit.right - dst.left) * sx);
	const float top = (float)(src.top + (hit.top - dst.top) * sy);
	const float bottom = (float)(src.top + (hit.bottom - dst.top) * sy);
	const float x[4] = {(float)hit.left, (float)hit.right, (float)hit.right, (float)hit.left};
	const float y[4] = {(float)hit.top, (float)hit.top, (float)hit.bottom, (float)hit.bottom};
	const float u[4] = {left, right, right, left};
	const float v[4] = {top, top, bottom, bottom};
	const draw_color colour = {1.0f, 1.0f, 1.0f, c->p.layer.opacity};
	state s = make_state(SH_LAYER, false);
	s.srv = dev.layers[layer->depth].srv;
	add_quad(fs, &s, x, y, u, v, colour, (float)c->sampler, 0.0f);
}

static void build_scene(frame_state* fs, struct win_gpu* g, const pf_frame* frame, size_t begin, size_t end,
                        draw_layer_placement_view plan, size_t* next_layer)
{
	const draw_cmd_view cmds = draw_list_commands(frame->list);
	for (size_t i = begin; i < end && i < cmds.len && !dev.failed; ++i)
	{
		const draw_cmd* c = &cmds.p[i];
		switch ((draw_op)c->op)
		{
		case DRAW_OP_CLEAR:
			if (visible(fs, c->p.rect.rect))
			{
				add_rect(fs, true, c->p.rect.rect, c->p.rect.colour);
			}
			break;
		case DRAW_OP_FILL_RECT:
			if (c->p.rect.colour.a >= (fs->target == 0 ? 0.01f : 0.5f / 255.0f) && visible(fs, c->p.rect.rect))
			{
				add_rect(fs, false, c->p.rect.rect, c->p.rect.colour);
			}
			break;
		case DRAW_OP_FILL_ROUNDED_RECT:
			if (c->p.rect.colour.a >= (fs->target == 0 ? 0.01f : 0.5f / 255.0f) && visible(fs, c->p.rect.rect))
			{
				fill_rounded(fs, c->p.rect.rect, c->p.rect.radius, c->p.rect.colour);
			}
			break;
		case DRAW_OP_FILL_RECT_GRADIENT:
			if (visible(fs, c->p.gradient.rect))
			{
				fill_gradient(fs, c->p.gradient.rect, c->p.gradient.centre, c->p.gradient.corner);
			}
			break;
		case DRAW_OP_FILL_BORDER:
			if (visible(fs, c->p.border.outside))
			{
				fill_border(fs, c->p.border.inside, c->p.border.outside, c->p.border.inner, c->p.border.outer);
			}
			break;
		case DRAW_OP_FILL_SHADOW:
			if (visible(fs, c->p.shadow.rect))
			{
				fill_shadow(fs, c->p.shadow.rect, c->p.shadow.width, c->p.shadow.alpha);
			}
			break;
		case DRAW_OP_BAR_SHADOW: add_glass(fs, &c->p.rect, true); break;
		case DRAW_OP_BAR_FACE: add_glass(fs, &c->p.rect, false); break;
		case DRAW_OP_FILL_ELLIPSE:
			if (visible(fs, c->p.rect.rect))
			{
				fill_ellipse(fs, c->p.rect.rect, c->p.rect.colour);
			}
			break;
		case DRAW_OP_ELLIPSE:
			if (visible(fs, c->p.stroke.rect))
			{
				stroke_ellipse(fs, c->p.stroke.rect, c->p.stroke.width, c->p.stroke.colour);
			}
			break;
		case DRAW_OP_FILL_TRIANGLE:
			fill_triangle(fs, c->p.triangle.a, c->p.triangle.b, c->p.triangle.c, c->p.triangle.colour);
			break;
		case DRAW_OP_LINE: fill_line(fs, c->p.line.a, c->p.line.b, c->p.line.width, c->p.line.colour); break;
		case DRAW_OP_POLYLINE:
		{
			const draw_pointf_view points = draw_list_points(frame->list, c);
			for (size_t k = 1; k < points.len; ++k)
			{
				fill_line(fs, points.p[k - 1], points.p[k], c->p.polyline.width, c->p.polyline.colour);
			}
			break;
		}
		case DRAW_OP_TEXT: add_text(fs, frame, c); break;
		case DRAW_OP_IMAGE:
		case DRAW_OP_IMAGE_QUAD:
		case DRAW_OP_IMAGE_GRADED: add_image(fs, g, frame, c); break;
		case DRAW_OP_PANORAMA:
			add_panorama(fs, g, frame, &c->p.panorama, draw_list_panorama_params(frame->list, c));
			break;
		case DRAW_OP_CLIP_PUSH:
			if (fs->depth < DRAW_CLIP_DEPTH)
			{
				fs->clips[fs->depth++] = fs->clip;
				fs->clip = ld_rect_intersect(fs->clip, c->p.clip.rect);
			}
			break;
		case DRAW_OP_CLIP_POP:
			if (fs->depth > 0)
			{
				fs->clip = fs->clips[--fs->depth];
			}
			break;
		case DRAW_OP_LAYER_PUSH:
		{
			LD_CHECK(*next_layer < plan.len && plan.p[*next_layer].push == i);
			const draw_layer_placement* layer = &plan.p[(*next_layer)++];
			const ld_rect hit = ld_rect_intersect(layer->dst, scissor_of(fs));
			if (!ld_rect_is_empty(layer->buffer) && !ld_rect_is_empty(hit))
			{
				frame_state group = {0};
				const ld_size extent = dev.layers[layer->depth].extent;
				group.target = (uint8_t)(layer->depth + 1);
				group.inv_w = 1.0f / (float)extent.width;
				group.inv_h = 1.0f / (float)extent.height;
				group.origin = (ld_point){layer->buffer.left, layer->buffer.top};
				group.clip = group.redraw = layer->buffer;
				gpu_batch* clear = take_batch();
				if (clear == NULL)
				{
					return;
				}
				*clear = (gpu_batch){.target = group.target};
				/* Finish and sample this group before its sibling reuses the same target. */
				build_scene(&group, g, frame, i + 1, c->count, plan, next_layer);
				if (dev.failed)
				{
					return;
				}
				add_layer(fs, c, layer, hit);
			}
			i = c->count;
			while (*next_layer < plan.len && plan.p[*next_layer].push < i)
			{
				++*next_layer;
			}
			break;
		}
		/* A group's end is passed over with its group, and a list with these is drawn by the rasteriser. */
		case DRAW_OP_LAYER_POP:
		case DRAW_OP_POLYGON:
		case DRAW_OP_STROKE_ROUNDED_RECT: break;
		}
	}
}

static bool upload(ID3D11Buffer** buffer, uint32_t* cap, UINT bind, const dd_view_u8 data)
{
	if (data.len == 0)
	{
		return true;
	}
	if (data.len > UINT32_MAX / 2)
	{
		return false;
	}
	const uint32_t bytes = (uint32_t)data.len;
	if (*buffer == NULL || *cap < bytes)
	{
		com_release(*buffer);
		*buffer = NULL;
		uint32_t size = *cap == 0 ? 64 * 1024 : *cap;
		*cap = 0;
		while (size < bytes)
		{
			if (size > UINT32_MAX / 2)
			{
				size = bytes;
				break;
			}
			size *= 2;
		}
		D3D11_BUFFER_DESC desc;
		memset(&desc, 0, sizeof desc);
		desc.ByteWidth = size;
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = bind;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(ID3D11Device_CreateBuffer(dev.device, &desc, NULL, buffer)))
		{
			return false;
		}
		*cap = size;
	}
	D3D11_MAPPED_SUBRESOURCE mapped;
	if (FAILED(ID3D11DeviceContext_Map(dev.context, (ID3D11Resource*)*buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		return false;
	}
	memcpy(mapped.pData, data.p, bytes);
	ID3D11DeviceContext_Unmap(dev.context, (ID3D11Resource*)*buffer, 0);
	return true;
}

static void bind_target(const struct win_gpu* g, ld_size size, uint8_t target)
{
	ID3D11ShaderResourceView* none[2] = {0};
	ID3D11DeviceContext_PSSetShaderResources(dev.context, 0, 2, none);
	ID3D11RenderTargetView* rtv = g->rtv;
	if (target != 0)
	{
		rtv = dev.layers[target - 1].rtv;
		size = dev.layers[target - 1].extent;
	}
	const D3D11_VIEWPORT viewport = {0.0f, 0.0f, (float)size.width, (float)size.height, 0.0f, 1.0f};
	ID3D11DeviceContext_OMSetRenderTargets(dev.context, 1, &rtv, NULL);
	ID3D11DeviceContext_RSSetViewports(dev.context, 1, &viewport);
}

static void d3d_batches(struct win_gpu* g, ld_size size)
{
	ID3D11DeviceContext* ctx = dev.context;
	const UINT stride = sizeof(gpu_vertex);
	const UINT offset = 0;
	ID3D11DeviceContext_RSSetState(ctx, dev.raster);
	ID3D11DeviceContext_IASetInputLayout(ctx, dev.layout);
	ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &dev.vbuf, &stride, &offset);
	ID3D11DeviceContext_IASetIndexBuffer(ctx, dev.ibuf, DXGI_FORMAT_R32_UINT, 0);
	ID3D11DeviceContext_VSSetShader(ctx, dev.vs, NULL, 0);
	ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &dev.transform_cb);
	ID3D11DeviceContext_PSSetSamplers(ctx, 1, 1, &dev.samplers[GPU_LINEAR]);

	static float identity[TRANSFORM_FLOATS];
	static bool identity_made = false;
	if (!identity_made)
	{
		for (int i = 0; i < 256; ++i)
		{
			identity[i] = (float)i / 255.0f;
		}
		identity[260] = 1.0f;
		identity[262] = identity[263] = identity[264] = 1.0f;
		identity_made = true;
	}
	int32_t transform = -2;
	int shader = -1;
	bool opaque_state = false;
	bool blend_known = false;
	int sampler_state = -1;
	ID3D11ShaderResourceView* bound = NULL;
	ID3D11ShaderResourceView* bound_chroma = NULL;
	uint8_t target = UINT8_MAX;
	ld_rect scissor = {-1, -1, -1, -1};
	for (uint32_t i = 0; i < dev.bcount; ++i)
	{
		const gpu_batch* b = &dev.batches[i];
		if (target != b->target)
		{
			target = b->target;
			bind_target(g, size, target);
			bound = NULL;
			bound_chroma = NULL;
		}
		if (b->index_count == 0)
		{
			const float transparent[4] = {0};
			ID3D11DeviceContext_ClearRenderTargetView(ctx, dev.layers[target - 1].rtv, transparent);
			++g->layers_drawn;
			continue;
		}
		if (memcmp(&scissor, &b->scissor, sizeof scissor) != 0)
		{
			D3D11_RECT r;
			r.left = b->scissor.left;
			r.top = b->scissor.top;
			r.right = b->scissor.right;
			r.bottom = b->scissor.bottom;
			ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &r);
			scissor = b->scissor;
		}
		if (shader != b->shader)
		{
			ID3D11DeviceContext_PSSetShader(ctx, dev.ps[b->shader], NULL, 0);
			shader = b->shader;
		}
		if (!blend_known || opaque_state != b->opaque)
		{
			ID3D11DeviceContext_OMSetBlendState(ctx, b->opaque ? dev.blend_opaque : dev.blend, NULL, 0xffffffffu);
			opaque_state = b->opaque;
			blend_known = true;
		}
		if (sampler_state != b->sampler)
		{
			ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &dev.samplers[b->sampler]);
			sampler_state = b->sampler;
		}
		if (bound != b->srv || bound_chroma != b->chroma)
		{
			ID3D11ShaderResourceView* views[2] = {b->srv, b->chroma};
			ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 2, views);
			bound = b->srv;
			bound_chroma = b->chroma;
		}
		if (transform != b->transform)
		{
			const float* data = b->transform >= 0 ? dev.transforms + (size_t)b->transform * TRANSFORM_FLOATS : identity;
			ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)dev.transform_cb, 0, NULL, data, 0, 0);
			transform = b->transform;
		}
		ID3D11DeviceContext_DrawIndexed(ctx, b->index_count, b->first_index, 0);
		if (b->chroma != NULL)
		{
			++g->planar_draws;
		}
	}
	ID3D11ShaderResourceView* none[2] = {0};
	ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 2, none);
}

/* ---- Presenting -------------------------------------------------------------------------------------------------- */

static bool frame_gpu(struct win_gpu* g, const pf_frame* frame, ld_rect redraw, bool has_layers, bool has_text)
{
	frame_state fs = {0};
	fs.inv_w = 1.0f / (float)frame->size.width;
	fs.inv_h = 1.0f / (float)frame->size.height;
	fs.redraw = redraw;
	fs.clip.right = frame->size.width;
	fs.clip.bottom = frame->size.height;

	dev.vcount = 0;
	dev.icount = 0;
	dev.bcount = 0;
	dev.tcount = 0;
	dev.failed = false;
	(void)pf_frame_resolve(frame);
	/* The atlas's changes wait in it, unioned, for a frame that draws text. */
	if (has_text)
	{
		sync_atlas(frame);
	}

	draw_layer_placement_view plan = {0};
	bool planned = true;
	dd_arena_mark mark = {0};
	if (has_layers)
	{
		(void)dd_arena_alloc_uninit(&dev.layer_scratch, 0, 1);
		mark = dd_arena_save(&dev.layer_scratch);
		planned = draw_layers_plan(frame->list, frame->textures, frame->atlas, redraw, &dev.layer_scratch, &plan) ==
		              DD_OK &&
		          prepare_layer_targets(plan);
	}
	/* What the frame redraws starts black, as the CPU path's surface does; the list's ground goes over it. */
	if (planned)
	{
		const draw_color black = {0.0f, 0.0f, 0.0f, 1.0f};
		size_t next_layer = 0;
		add_rect(&fs, true, redraw, black);
		build_scene(&fs, g, frame, 0, draw_list_commands(frame->list).len, plan, &next_layer);
	}
	if (has_layers)
	{
		dd_arena_restore(&dev.layer_scratch, mark);
	}
	if (!planned || dev.failed)
	{
		return false;
	}
	if (!upload(&dev.vbuf, &dev.vbuf_cap, D3D11_BIND_VERTEX_BUFFER,
	            dd_view_u8_make((const uint8_t*)dev.verts, (size_t)dev.vcount * sizeof(gpu_vertex))))
	{
		return false;
	}
	if (!upload(&dev.ibuf, &dev.ibuf_cap, D3D11_BIND_INDEX_BUFFER,
	            dd_view_u8_make((const uint8_t*)dev.idx, (size_t)dev.icount * sizeof(uint32_t))))
	{
		return false;
	}
	d3d_batches(g, frame->size);
	ID3D11DeviceContext_OMSetRenderTargets(dev.context, 0, NULL, NULL);
	return true;
}

/* A frame the GPU path does not draw: the CPU rasteriser draws its damage into the window's surface, which holds the
   frame before, and what the back buffer lacks of it - the redraw, the damage of this frame and the one before - is
   uploaded and copied there. A surface that does not hold the frame before - new, or the GPU drew last - is drawn
   whole, and *whole says so. */
static bool frame_cpu(pf_native* n, struct win_gpu* g, const pf_frame* frame, ld_rect damage, ld_rect redraw,
                      bool* whole_frame)
{
	HDC screen = GetDC(NULL);
	if (screen == NULL)
	{
		return false;
	}
	const bool fresh = n->dib.bitmap == NULL || n->dib.width != frame->size.width ||
	                   n->dib.height != frame->size.height;
	const dd_status made = win_dib_ensure(&n->dib, screen, frame->size.width, frame->size.height);
	ReleaseDC(NULL, screen);
	if (made != DD_OK)
	{
		return false;
	}
	dd_image_slice target;
	memset(&target, 0, sizeof target);
	target.pixels = n->dib.bits;
	target.stride = n->dib.stride;
	target.width = frame->size.width;
	target.height = frame->size.height;
	target.format = DD_PIXEL_BGRX8;
	ld_rect whole;
	whole.left = 0;
	whole.top = 0;
	whole.right = frame->size.width;
	whole.bottom = frame->size.height;
	*whole_frame = !g->cpu_current || fresh;
	/* Whatever the surface had is not the frame before: the GPU drew since, or it is new. */
	g->cpu_current = false;
	const ld_rect paint = *whole_frame ? whole : damage;
	if (*whole_frame)
	{
		redraw = whole;
	}
	pf_frame drawn = *frame;
	drawn.damage = paint;
	if (!ld_rect_is_empty(paint) && pf_frame_raster(&drawn, target, paint) != DD_OK)
	{
		return false;
	}

	if (g->upload == NULL || g->upload_width != frame->size.width || g->upload_height != frame->size.height)
	{
		/* A new texture holds nothing yet: all of the surface goes up. */
		redraw = whole;
		com_release(g->upload);
		g->upload = NULL;
		D3D11_TEXTURE2D_DESC desc;
		memset(&desc, 0, sizeof desc);
		desc.Width = (UINT)frame->size.width;
		desc.Height = (UINT)frame->size.height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		if (FAILED(ID3D11Device_CreateTexture2D(dev.device, &desc, NULL, &g->upload)))
		{
			return false;
		}
		g->upload_width = frame->size.width;
		g->upload_height = frame->size.height;
	}
	redraw = ld_rect_intersect(redraw, whole);
	g->cpu_current = true;
	if (ld_rect_is_empty(redraw))
	{
		return true;
	}
	D3D11_BOX box;
	box.left = (UINT)redraw.left;
	box.top = (UINT)redraw.top;
	box.front = 0;
	box.right = (UINT)redraw.right;
	box.bottom = (UINT)redraw.bottom;
	box.back = 1;
	ID3D11DeviceContext_UpdateSubresource(dev.context, (ID3D11Resource*)g->upload, 0, &box,
	                                      n->dib.bits + (ptrdiff_t)redraw.top * n->dib.stride +
	                                          (ptrdiff_t)redraw.left * 4,
	                                      (UINT)n->dib.stride, 0);
	ID3D11Texture2D* back = NULL;
	if (FAILED(IDXGISwapChain1_GetBuffer(g->chain, 0, &IID_ID3D11Texture2D, (void**)&back)))
	{
		return false;
	}
	ID3D11DeviceContext_CopySubresourceRegion(dev.context, (ID3D11Resource*)back, 0, (UINT)redraw.left,
	                                          (UINT)redraw.top, 0, (ID3D11Resource*)g->upload, 0, &box);
	ID3D11Texture2D_Release(back);
	return true;
}

/* The back buffer as drawn, kept for a test to compare with the rasteriser's picture of the same list. */
static void capture_back_buffer(struct win_gpu* g, ld_size size)
{
	if (g->staging == NULL || g->staging_width != size.width || g->staging_height != size.height)
	{
		com_release(g->staging);
		g->staging = NULL;
		D3D11_TEXTURE2D_DESC desc;
		memset(&desc, 0, sizeof desc);
		desc.Width = (UINT)size.width;
		desc.Height = (UINT)size.height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(ID3D11Device_CreateTexture2D(dev.device, &desc, NULL, &g->staging)))
		{
			return;
		}
		g->staging_width = size.width;
		g->staging_height = size.height;
	}
	ID3D11Texture2D* back = NULL;
	if (FAILED(IDXGISwapChain1_GetBuffer(g->chain, 0, &IID_ID3D11Texture2D, (void**)&back)))
	{
		return;
	}
	D3D11_BOX box;
	box.left = 0;
	box.top = 0;
	box.front = 0;
	box.right = (UINT)size.width;
	box.bottom = (UINT)size.height;
	box.back = 1;
	ID3D11DeviceContext_CopySubresourceRegion(dev.context, (ID3D11Resource*)g->staging, 0, 0, 0, 0,
	                                          (ID3D11Resource*)back, 0, &box);
	ID3D11Texture2D_Release(back);
	D3D11_MAPPED_SUBRESOURCE mapped;
	if (FAILED(ID3D11DeviceContext_Map(dev.context, (ID3D11Resource*)g->staging, 0, D3D11_MAP_READ, 0, &mapped)))
	{
		return;
	}
	if (g->shot == NULL || g->shot_width != size.width || g->shot_height != size.height)
	{
		gpu_free(g->shot, (size_t)g->shot_width * (size_t)g->shot_height * 4);
		g->shot = (uint8_t*)gpu_alloc((size_t)size.width * (size_t)size.height * 4);
		g->shot_width = g->shot != NULL ? size.width : 0;
		g->shot_height = g->shot != NULL ? size.height : 0;
	}
	if (g->shot != NULL)
	{
		for (int32_t y = 0; y < size.height; ++y)
		{
			memcpy(g->shot + (size_t)y * (size_t)size.width * 4,
			       (const uint8_t*)mapped.pData + (size_t)y * mapped.RowPitch, (size_t)size.width * 4);
		}
	}
	ID3D11DeviceContext_Unmap(dev.context, (ID3D11Resource*)g->staging, 0);
}

void win_gpu_capture_arm(pf_native* n, bool on)
{
	if (n->gpu != NULL)
	{
		n->gpu->capture_armed = on;
	}
}

uint32_t win_gpu_layers_drawn(const pf_native* n)
{
	return n->gpu != NULL ? n->gpu->layers_drawn : 0;
}

uint32_t win_gpu_planar_draws(const pf_native* n)
{
	return n->gpu != NULL ? n->gpu->planar_draws : 0;
}

bool win_gpu_capture_get(const pf_native* n, dd_image_view* out)
{
	const struct win_gpu* g = n->gpu;
	if (g == NULL || g->shot == NULL)
	{
		return false;
	}
	memset(out, 0, sizeof *out);
	out->pixels = g->shot;
	out->stride = (ptrdiff_t)g->shot_width * 4;
	out->width = g->shot_width;
	out->height = g->shot_height;
	out->format = DD_PIXEL_BGRA8;
	out->orientation = DD_ORIENTATION_TOP_LEFT;
	return true;
}

void win_gpu_simulate_loss(void)
{
	device_lost(true);
}

void win_gpu_simulate_recoverable_loss(void)
{
	device_lost(false);
}

void win_gpu_sweep(pf_native* n, const draw_textures* textures)
{
	if (n->gpu != NULL && dev.ok)
	{
		sweep_textures(n->gpu, textures);
	}
}

uint32_t win_gpu_generation(void)
{
	return device_generation;
}

static dd_status report_device_failure(void)
{
	if (dev.device != NULL && FAILED(ID3D11Device_GetDeviceRemovedReason(dev.device)))
	{
		device_lost(false);
	}
	return DD_IO;
}

dd_status win_gpu_present(pf_native* n, const pf_frame* frame, bool* presented)
{
	struct win_gpu* g = n->gpu;
	*presented = false;
	if (g == NULL || !dev.ok || !fits_device(frame->size))
	{
		return DD_UNSUPPORTED;
	}
	if (!ensure_size(g, frame->size))
	{
		return report_device_failure();
	}
	ld_rect whole;
	whole.left = 0;
	whole.top = 0;
	whole.right = frame->size.width;
	whole.bottom = frame->size.height;
	const ld_rect damage = ld_rect_intersect(frame->damage, whole);
	/* A buffer holds the frame before the last: what it must redraw is what changed in both. */
	ld_rect redraw = ld_rect_union(damage, g->previous);
	const bool full = g->full_frames != 0;
	if (full)
	{
		redraw = whole;
	}
	redraw = ld_rect_intersect(redraw, whole);

	bool drawn = false;
	bool whole_frame = false;
	bool has_layers;
	bool has_text;
	g->layers_drawn = 0;
	g->planar_draws = 0;
	if (list_drawable(frame, &has_layers, &has_text))
	{
		/* The buffer holds what the CPU drew, which the GPU's drawing of the same list need not match pixel for
		   pixel: the first frame back on the GPU draws everything. */
		whole_frame = g->cpu_current;
		drawn = frame_gpu(g, frame, whole_frame ? whole : redraw, has_layers, has_text);
		g->cpu_current = false;
		if (!drawn)
		{
			if (FAILED(ID3D11Device_GetDeviceRemovedReason(dev.device)))
			{
				return report_device_failure();
			}
			if (!dev.frame_failure_logged)
			{
				sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("win_gpu"),
				              dd_string_cstr("Could not prepare the Direct3D frame; drawing it on the CPU"));
				dev.frame_failure_logged = true;
			}
		}
	}
	if (!drawn)
	{
		drawn = frame_cpu(n, g, frame, damage, redraw, &whole_frame);
	}
	sweep_textures(g, frame->textures);
	if (!drawn)
	{
		return report_device_failure();
	}
	if (g->capture_armed)
	{
		capture_back_buffer(g, frame->size);
	}

	RECT dirty = win_to_rect(damage);
	DXGI_PRESENT_PARAMETERS params;
	memset(&params, 0, sizeof params);
	if (!full && !whole_frame && !ld_rect_is_empty(damage))
	{
		params.DirtyRectsCount = 1;
		params.pDirtyRects = &dirty;
	}
	/* A window the desktop never shows has nothing to wait for, and only the first visible GPU window in a pass waits
	   for VSync so multi-window updates do not multiply VSync waits. */
	UINT sync_interval = 0;
	if (!n->offscreen && !dev.pass_vsync_used)
	{
		sync_interval = 1;
		dev.pass_vsync_used = true;
	}
	const HRESULT hr = IDXGISwapChain1_Present1(g->chain, sync_interval, 0, &params);
	if (FAILED(hr))
	{
		if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG)
		{
			device_lost(false);
			return DD_IO;
		}
		return report_device_failure();
	}
	g->previous = whole_frame ? whole : damage;
	if (g->full_frames != 0)
	{
		--g->full_frames;
	}
	n->gpu_ready = true;
	n->presented_once = true;
	*presented = true;
	/* A frame has gone through the device: the first of them clears the crash guard's marker. */
	pf_core_gpu_confirm();
	return DD_OK;
}

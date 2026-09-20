// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Convert worker planes through an RGB cube and publish immutable video frames. SDR NV12/P010 stays planar
// across a pooled device bridge; HDR and odd-sized frames use the RGB bridge.

#define COBJMACROS
#include "win_internal.h"
#include "libdesktop/draw/replay.h"
#include "libdesktop/platform/image.h"

#include <d3d11_4.h>
#include <string.h>

#include "pf_shader_tone_map_cs.h"

typedef struct tone_images
{
	int32_t width, height, side;
	bool wide, separate;
	ID3D11Texture2D* planes[3];
	ID3D11Texture3D* cube;
	ID3D11ShaderResourceView* views[4];
	ID3D11Texture2D* result;
	ID3D11UnorderedAccessView* output;
	ID3D11Texture2D* staging;
} tone_images;

typedef struct tone_pipeline
{
	ID3D11ComputeShader* shader;
	ID3D11SamplerState* sampler;
	ID3D11Buffer* params;
} tone_pipeline;

struct pf_tone_mapper
{
	const dd_allocator* alloc;
	ID3D11Device* device;
	ID3D11DeviceContext* context;
	tone_pipeline pipeline;
	tone_images images;
};

static void release_object(void* object)
{
	IUnknown* ref = object;
	if (ref != NULL)
	{
		(void)IUnknown_Release(ref);
	}
}

static void release_images(tone_images* images)
{
	for (size_t i = 0; i < 3; ++i)
	{
		release_object(images->planes[i]);
		release_object(images->views[i]);
	}
	release_object(images->views[3]);
	release_object(images->cube);
	release_object(images->output);
	release_object(images->result);
	release_object(images->staging);
	memset(images, 0, sizeof *images);
}

static void release_pipeline(tone_pipeline* pipeline)
{
	release_object(pipeline->params);
	release_object(pipeline->sampler);
	release_object(pipeline->shader);
}

void pf_tone_mapper_destroy(pf_tone_mapper* mapper)
{
	if (mapper != NULL)
	{
		release_images(&mapper->images);
		release_pipeline(&mapper->pipeline);
		release_object(mapper->context);
		release_object(mapper->device);
		dd_free(mapper->alloc, mapper, sizeof *mapper);
	}
}

static bool make_pipeline(ID3D11Device* device, tone_pipeline* pipeline)
{
	const D3D11_SAMPLER_DESC sampler = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
	                                    .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
	                                    .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
	                                    .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
	                                    .ComparisonFunc = D3D11_COMPARISON_NEVER};
	const D3D11_BUFFER_DESC buffer = {.ByteWidth = sizeof(draw_yuv_params), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
	return SUCCEEDED(ID3D11Device_CreateComputeShader(device, pf_shader_tone_map_cs, sizeof pf_shader_tone_map_cs, NULL,
	                                                  &pipeline->shader)) &&
	       SUCCEEDED(ID3D11Device_CreateSamplerState(device, &sampler, &pipeline->sampler)) &&
	       SUCCEEDED(ID3D11Device_CreateBuffer(device, &buffer, NULL, &pipeline->params));
}

dd_status pf_tone_mapper_create(const dd_allocator* alloc, pf_tone_mapper** out)
{
	pf_tone_mapper* m = dd_alloc(alloc, sizeof *m);
	if (m == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(m, 0, sizeof *m);
	m->alloc = alloc;
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &m->device,
	                             NULL, &m->context)))
	{
		pf_tone_mapper_destroy(m);
		return DD_UNSUPPORTED;
	}
	if (!make_pipeline(m->device, &m->pipeline))
	{
		pf_tone_mapper_destroy(m);
		return DD_IO;
	}
	*out = m;
	return DD_OK;
}

static bool make_cube(ID3D11Device* device, tone_images* images, UINT side)
{
	const D3D11_TEXTURE3D_DESC cube = {.Width = side,
	                                   .Height = side,
	                                   .Depth = side,
	                                   .MipLevels = 1,
	                                   .Format = DXGI_FORMAT_R16G16B16A16_UNORM,
	                                   .BindFlags = D3D11_BIND_SHADER_RESOURCE};
	return SUCCEEDED(ID3D11Device_CreateTexture3D(device, &cube, NULL, &images->cube)) &&
	       SUCCEEDED(
			   ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)images->cube, NULL, &images->views[3]));
}

static bool make_images(ID3D11Device* device, tone_images* images, UINT w, UINT h, UINT side, bool wide, bool separate)
{
	D3D11_TEXTURE2D_DESC desc = {.Width = w,
	                             .Height = h,
	                             .MipLevels = 1,
	                             .ArraySize = 1,
	                             .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
	                             .SampleDesc = {1, 0},
	                             .BindFlags = D3D11_BIND_UNORDERED_ACCESS};
	if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->result)) ||
	    FAILED(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource*)images->result, NULL, &images->output)))
	{
		return false;
	}
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->staging)))
	{
		return false;
	}
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.CPUAccessFlags = 0;
	desc.Format = wide ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
	for (size_t i = 0; i < (separate ? 3u : 2u); ++i)
	{
		if (i == 1)
		{
			desc.Width = (w + 1) / 2;
			desc.Height = (h + 1) / 2;
			if (!separate)
			{
				desc.Format = wide ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
			}
		}
		if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->planes[i])) ||
		    FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)images->planes[i], NULL,
		                                                 &images->views[i])))
		{
			return false;
		}
	}
	return make_cube(device, images, side);
}

static void convert(ID3D11DeviceContext* ctx, tone_pipeline* pipeline, tone_images* images, const dd_image_view* view,
                    const draw_tone_map* map, float layout)
{
	const bool wide = view->format == DD_PIXEL_P010;
	draw_yuv_params params = draw_yuv_params_of(view);
	/* Centre neutral chroma exactly and scale limited ten-bit studio codes (64..940, 64..960). */
	const float scale = wide && view->limited_range ? 1023.0f / 1020.0f : 1.0f;
	const float centre = wide ? 512.0f / 1023.0f : 128.0f / 255.0f;
	const float norm = wide ? 65472.0f / 65535.0f : 1.0f;
	for (size_t i = 0; i < 3; ++i)
	{
		float* row = params.rgb[i];
		row[3] += (row[1] + row[2]) * norm * (0.5f - centre * scale);
		for (size_t j = 0; j < 3; ++j)
		{
			row[j] *= scale * (layout > 0 && wide ? 64.0f : 1.0f);
		}
	}
	params.pad[0] = layout;
	params.pad[1] = map != NULL ? (float)map->size : 0.0f;
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)pipeline->params, 0, NULL, &params, 0, 0);
	if (map != NULL)
	{
		const UINT side = (UINT)map->size;
		ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)images->cube, 0, NULL, map->samples.p, side * 8,
		                                      side * side * 8);
	}
	ID3D11DeviceContext_CSSetShader(ctx, pipeline->shader, NULL, 0);
	ID3D11DeviceContext_CSSetSamplers(ctx, 0, 1, &pipeline->sampler);
	ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &pipeline->params);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, images->views);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &images->output, NULL);
	ID3D11DeviceContext_Dispatch(ctx, ((UINT)view->width + 15) / 16, ((UINT)view->height + 15) / 16, 1);
	ID3D11ShaderResourceView* empty[4] = {NULL};
	ID3D11UnorderedAccessView* none = NULL;
	ID3D11Buffer* buffer = NULL;
	ID3D11SamplerState* sampler = NULL;
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, empty);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &none, NULL);
	ID3D11DeviceContext_CSSetShader(ctx, NULL, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &buffer);
	ID3D11DeviceContext_CSSetSamplers(ctx, 0, 1, &sampler);
}

dd_status pf_tone_mapper_apply(pf_tone_mapper* mapper, const pf_video_planes* src, const draw_tone_map* map,
                               dd_image_slice dst)
{
	if (mapper == NULL || src == NULL || map == NULL || map->size < 2 || map->size > 65 || map->samples.p == NULL ||
	    dst.pixels == NULL || (dst.format != DD_PIXEL_BGRX8 && dst.format != DD_PIXEL_BGRA8) || dst.width <= 0 ||
	    dst.height <= 0 || dst.width > 16384 || dst.height > 16384)
	{
		return DD_INVALID_ARGUMENT;
	}
	const UINT side = (UINT)map->size;
	const bool separate = src->v != NULL;
	const int32_t bytes = src->ten_bit ? 2 : 1;
	const int32_t chroma = ((dst.width + 1) / 2) * bytes;
	if (map->samples.len < side * side * side * 4 || dst.stride < dst.width * 4 || src->y == NULL || src->u == NULL ||
	    src->y_stride < dst.width * bytes || src->u_stride < chroma * (separate ? 1 : 2) ||
	    (separate && src->v_stride < chroma) || (size_t)src->y_stride > UINT32_MAX ||
	    (size_t)src->u_stride > UINT32_MAX || (separate && (size_t)src->v_stride > UINT32_MAX))
	{
		return DD_INVALID_ARGUMENT;
	}
	tone_images* images = &mapper->images;
	ID3D11DeviceContext* ctx = mapper->context;
	if (images->width != dst.width || images->height != dst.height || images->side != map->size ||
	    images->wide != src->ten_bit || images->separate != separate)
	{
		release_images(images);
		if (!make_images(mapper->device, images, (UINT)dst.width, (UINT)dst.height, side, src->ten_bit, separate))
		{
			release_images(images);
			return DD_IO;
		}
		images->width = dst.width;
		images->height = dst.height;
		images->wide = src->ten_bit;
		images->separate = separate;
		images->side = map->size;
	}
	const dd_image_view view = {.width = dst.width,
	                            .height = dst.height,
	                            .format = src->ten_bit ? DD_PIXEL_P010 : DD_PIXEL_NV12,
	                            .matrix = src->matrix,
	                            .siting = src->siting,
	                            .limited_range = src->limited_range};
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)images->planes[0], 0, NULL, src->y, (UINT)src->y_stride,
	                                      0);
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)images->planes[1], 0, NULL, src->u, (UINT)src->u_stride,
	                                      0);
	if (separate)
	{
		ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)images->planes[2], 0, NULL, src->v,
		                                      (UINT)src->v_stride, 0);
	}
	convert(ctx, &mapper->pipeline, images, &view, map, separate ? 1.0f : 0.0f);
	ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource*)images->staging, (ID3D11Resource*)images->result);
	D3D11_MAPPED_SUBRESOURCE read;
	if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)images->staging, 0, D3D11_MAP_READ, 0, &read)))
	{
		return DD_IO;
	}
	for (int32_t y = 0; y < dst.height; ++y)
	{
		memcpy(dst.pixels + dst.stride * y, (const uint8_t*)read.pData + (size_t)y * read.RowPitch,
		       (size_t)dst.width * 4);
	}
	ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)images->staging, 0);
	return DD_OK;
}

enum
{
	WIN_VIDEO_POOL_CAPACITY = 64,
	WIN_VIDEO_IDLE_MS = 2000,
	WIN_VIDEO_EMPTY = 0,
	WIN_VIDEO_FREE = 1,
	WIN_VIDEO_HELD = 2
};

/* Whoever moves state to HELD owns the rest of the entry until it moves state on. */
typedef struct win_video_pool_entry
{
	volatile LONG state;
	uint64_t freed_ms;
	bool published;
	bool rgb;
	ID3D11Device* source_device;
	ID3D11DeviceContext* source_context;
	ID3D11Multithread* source_threads;
	UINT source_width;
	UINT source_height;
	UINT width;
	UINT height;
	DXGI_FORMAT format;
	UINT cube_size;

	ID3D11Texture2D* shared;
	IDXGIKeyedMutex* source_mutex;
	HANDLE handle;
	tone_pipeline pipeline;
	tone_images images;

	ID3D11Device* render_device;
	ID3D11DeviceContext* render_context;
	ID3D11Texture2D* render_shared;
	IDXGIKeyedMutex* render_mutex;
	ID3D11Texture2D* render_copy;
	ID3D11ShaderResourceView* render_luma;
	ID3D11ShaderResourceView* render_chroma;
} win_video_pool_entry;

static win_video_pool_entry video_pool[WIN_VIDEO_POOL_CAPACITY];
static volatile LONG video_live;
/* A device could not share or sample NV12 or P010, so SDR takes the RGB bridge until the device changes. */
static volatile LONG video_yuv_refused;
static volatile LONG video_stats_wanted;
static volatile LONG video_force_rgb;
static volatile LONG video_refuse_create;
static volatile LONG video_refuse_render;
typedef struct win_video_stats_raw
{
	volatile LONG64 surfaces;
	volatile LONG64 yuv_surfaces;
	volatile LONG64 rgb_surfaces;
	volatile LONG64 pool_reuses;
	volatile LONG64 pool_creations;
	volatile LONG64 source_copies;
	volatile LONG64 compute_dispatches;
	volatile LONG64 render_copies;
	volatile LONG64 readbacks;
} win_video_stats_raw;
static win_video_stats_raw video_stats;

static void video_count(volatile LONG64* counter)
{
	if (video_stats_wanted != 0)
	{
		InterlockedIncrement64(counter);
	}
}

void win_video_stats_begin(void)
{
	memset(&video_stats, 0, sizeof video_stats);
	InterlockedExchange(&video_stats_wanted, 1);
}

win_video_stats win_video_stats_end(void)
{
	InterlockedExchange(&video_stats_wanted, 0);
	return (win_video_stats){.surfaces = (uint64_t)InterlockedAdd64(&video_stats.surfaces, 0),
	                         .yuv_surfaces = (uint64_t)InterlockedAdd64(&video_stats.yuv_surfaces, 0),
	                         .rgb_surfaces = (uint64_t)InterlockedAdd64(&video_stats.rgb_surfaces, 0),
	                         .pool_reuses = (uint64_t)InterlockedAdd64(&video_stats.pool_reuses, 0),
	                         .pool_creations = (uint64_t)InterlockedAdd64(&video_stats.pool_creations, 0),
	                         .source_copies = (uint64_t)InterlockedAdd64(&video_stats.source_copies, 0),
	                         .compute_dispatches = (uint64_t)InterlockedAdd64(&video_stats.compute_dispatches, 0),
	                         .render_copies = (uint64_t)InterlockedAdd64(&video_stats.render_copies, 0),
	                         .readbacks = (uint64_t)InterlockedAdd64(&video_stats.readbacks, 0)};
}

void win_video_force_rgb_for_test(bool force)
{
	InterlockedExchange(&video_force_rgb, force ? 1 : 0);
}

void win_video_refuse_yuv_for_test(bool create, bool render)
{
	InterlockedExchange(&video_refuse_create, create ? 1 : 0);
	InterlockedExchange(&video_refuse_render, render ? 1 : 0);
}

uint32_t win_video_pool_count(void)
{
	uint32_t count = 0;
	for (size_t i = 0; i < WIN_VIDEO_POOL_CAPACITY; ++i)
	{
		count += InterlockedOr(&video_pool[i].state, 0) != WIN_VIDEO_EMPTY ? 1 : 0;
	}
	return count;
}

struct pf_video_surface
{
	const dd_allocator* alloc;
	win_video_pool_entry* entry;
	INIT_ONCE read;
	uint8_t* pixels;
	dd_image_view image;
	dd_image_view video;
	ID3D11Device* bound_device;
};

static bool decoder_images(ID3D11Device* device, tone_images* images, const D3D11_TEXTURE2D_DESC* src,
                           const dd_image_view* view, UINT cube_size, bool shared_result)
{
	/* Decoder arrays cannot be sampled. Copy just this slice, keeping the decoder's aligned plane sizes. */
	D3D11_TEXTURE2D_DESC desc = {.Width = src->Width,
	                             .Height = src->Height,
	                             .MipLevels = 1,
	                             .ArraySize = 1,
	                             .Format = src->Format,
	                             .SampleDesc = {1, 0},
	                             .BindFlags = D3D11_BIND_SHADER_RESOURCE};
	if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->planes[0])))
	{
		return false;
	}
	const bool wide = src->Format == DXGI_FORMAT_P010;
	D3D11_SHADER_RESOURCE_VIEW_DESC plane = {.Format = wide ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
	                                         .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
	                                         .Texture2D = {.MipLevels = 1}};
	for (size_t i = 0; i < 2; ++i)
	{
		if (FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)images->planes[0], &plane,
		                                                 &images->views[i])))
		{
			return false;
		}
		plane.Format = wide ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
	}
	desc.Width = (UINT)view->width;
	desc.Height = (UINT)view->height;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
	desc.MiscFlags = shared_result ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : 0;
	return SUCCEEDED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->result)) &&
	       SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource*)images->result, NULL,
	                                                        &images->output)) &&
	       (cube_size == 0 || make_cube(device, images, cube_size));
}

static void release_render_entry(win_video_pool_entry* entry)
{
	release_object(entry->render_luma);
	release_object(entry->render_chroma);
	release_object(entry->render_copy);
	release_object(entry->render_mutex);
	release_object(entry->render_shared);
	release_object(entry->render_context);
	release_object(entry->render_device);
	entry->render_luma = NULL;
	entry->render_chroma = NULL;
	entry->render_copy = NULL;
	entry->render_mutex = NULL;
	entry->render_shared = NULL;
	entry->render_context = NULL;
	entry->render_device = NULL;
}

static void clear_video_entry(win_video_pool_entry* entry)
{
	release_render_entry(entry);
	if (entry->handle != NULL)
	{
		CloseHandle(entry->handle);
	}
	release_object(entry->source_mutex);
	release_object(entry->shared);
	release_images(&entry->images);
	release_pipeline(&entry->pipeline);
	release_object(entry->source_threads);
	release_object(entry->source_context);
	release_object(entry->source_device);
	memset(&entry->freed_ms, 0, sizeof *entry - offsetof(win_video_pool_entry, freed_ms));
}

static bool video_entry_matches(const win_video_pool_entry* entry, ID3D11Device* device,
                                const D3D11_TEXTURE2D_DESC* source, UINT width, UINT height, bool rgb, UINT cube_size)
{
	return entry->source_device == device && entry->source_width == source->Width &&
	       entry->source_height == source->Height && entry->width == width && entry->height == height &&
	       entry->format == source->Format && entry->rgb == rgb && entry->cube_size == cube_size;
}

static dd_status make_video_entry(win_video_pool_entry* entry, ID3D11Device* device, const D3D11_TEXTURE2D_DESC* source,
                                  const dd_image_view* view, bool rgb, UINT cube_size)
{
	ID3D11Device_AddRef(device);
	entry->source_device = device;
	ID3D11Device_GetImmediateContext(device, &entry->source_context);
	dd_status status = DD_UNSUPPORTED;
	if ((ID3D11Device_GetCreationFlags(device) & D3D11_CREATE_DEVICE_SINGLETHREADED) == 0 &&
	    entry->source_context != NULL &&
	    SUCCEEDED(ID3D11DeviceContext_QueryInterface(entry->source_context, &IID_ID3D11Multithread,
	                                                 (void**)&entry->source_threads)) &&
	    make_pipeline(device, &entry->pipeline))
	{
		(void)ID3D11Multithread_SetMultithreadProtected(entry->source_threads, TRUE);
		entry->source_width = source->Width;
		entry->source_height = source->Height;
		entry->width = (UINT)view->width;
		entry->height = (UINT)view->height;
		entry->format = source->Format;
		entry->rgb = rgb;
		entry->cube_size = cube_size;

		IDXGIResource* resource = NULL;
		if (rgb && decoder_images(device, &entry->images, source, view, cube_size, true))
		{
			entry->shared = entry->images.result;
			entry->images.result = NULL;
		}
		else if (!rgb && video_refuse_create == 0)
		{
			const D3D11_TEXTURE2D_DESC shared_desc = {.Width = entry->width,
			                                          .Height = entry->height,
			                                          .MipLevels = 1,
			                                          .ArraySize = 1,
			                                          .Format = source->Format,
			                                          .SampleDesc = {1, 0},
			                                          .Usage = D3D11_USAGE_DEFAULT,
			                                          .BindFlags = D3D11_BIND_SHADER_RESOURCE,
			                                          .MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX};
			(void)ID3D11Device_CreateTexture2D(device, &shared_desc, NULL, &entry->shared);
		}

		if (entry->shared != NULL &&
		    SUCCEEDED(ID3D11Texture2D_QueryInterface(entry->shared, &IID_IDXGIResource, (void**)&resource)) &&
		    SUCCEEDED(IDXGIResource_GetSharedHandle(resource, &entry->handle)) &&
		    SUCCEEDED(
				ID3D11Texture2D_QueryInterface(entry->shared, &IID_IDXGIKeyedMutex, (void**)&entry->source_mutex)))
		{
			status = DD_OK;
		}
		release_object(resource);
	}
	return status;
}

/* Clears an entry this thread holds and gives its place back. */
static void discard_video_entry(win_video_pool_entry* entry)
{
	clear_video_entry(entry);
	InterlockedExchange(&entry->state, WIN_VIDEO_EMPTY);
}

static win_video_pool_entry* acquire_video_entry(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* source,
                                                 const dd_image_view* view, bool rgb, UINT cube_size)
{
	const UINT width = (UINT)view->width;
	const UINT height = (UINT)view->height;
	const uint64_t now = GetTickCount64();
	win_video_pool_entry* held = NULL;
	for (size_t i = 0; i < WIN_VIDEO_POOL_CAPACITY && held == NULL; ++i)
	{
		win_video_pool_entry* entry = &video_pool[i];
		if (InterlockedCompareExchange(&entry->state, WIN_VIDEO_HELD, WIN_VIDEO_FREE) == WIN_VIDEO_FREE)
		{
			if (video_entry_matches(entry, device, source, width, height, rgb, cube_size))
			{
				video_count(&video_stats.pool_reuses);
				return entry;
			}
			if (now - entry->freed_ms >= WIN_VIDEO_IDLE_MS)
			{
				/* Another video's, which has closed or changed size. */
				discard_video_entry(entry);
			}
			else
			{
				InterlockedExchange(&entry->state, WIN_VIDEO_FREE);
			}
		}
	}
	for (size_t i = 0; i < WIN_VIDEO_POOL_CAPACITY && held == NULL; ++i)
	{
		if (InterlockedCompareExchange(&video_pool[i].state, WIN_VIDEO_HELD, WIN_VIDEO_EMPTY) == WIN_VIDEO_EMPTY)
		{
			held = &video_pool[i];
		}
	}
	for (size_t i = 0; i < WIN_VIDEO_POOL_CAPACITY && held == NULL; ++i)
	{
		if (InterlockedCompareExchange(&video_pool[i].state, WIN_VIDEO_HELD, WIN_VIDEO_FREE) == WIN_VIDEO_FREE)
		{
			held = &video_pool[i];
			clear_video_entry(held);
		}
	}
	if (held != NULL && make_video_entry(held, device, source, view, rgb, cube_size) != DD_OK)
	{
		discard_video_entry(held);
		return NULL;
	}
	if (held != NULL)
	{
		video_count(&video_stats.pool_creations);
	}
	return held;
}

void win_video_pool_trim(void)
{
	for (size_t i = 0; i < WIN_VIDEO_POOL_CAPACITY; ++i)
	{
		win_video_pool_entry* entry = &video_pool[i];
		if (InterlockedCompareExchange(&entry->state, WIN_VIDEO_HELD, WIN_VIDEO_FREE) == WIN_VIDEO_FREE)
		{
			discard_video_entry(entry);
		}
	}
	InterlockedExchange(&video_yuv_refused, 0);
}

/* The last picture let go ends playback, which must not keep its video memory. */
static void video_surface_ended(void)
{
	if (InterlockedDecrement(&video_live) == 0)
	{
		win_video_pool_trim();
	}
}

static dd_status publish_video_entry(win_video_pool_entry* entry, ID3D11Texture2D* texture, UINT slice,
                                     const dd_image_view* view, const draw_tone_map* map)
{
	/* Key 0 is a new texture's. Once published it stays at key 1, which every reader takes and returns. */
	if (IDXGIKeyedMutex_AcquireSync(entry->source_mutex, entry->published ? 1 : 0, 100) != S_OK)
	{
		return DD_IO;
	}
	ID3D11Multithread_Enter(entry->source_threads);
	if (entry->rgb)
	{
		ID3D11DeviceContext_CopySubresourceRegion(entry->source_context, (ID3D11Resource*)entry->images.planes[0], 0, 0,
		                                          0, 0, (ID3D11Resource*)texture, slice, NULL);
		convert(entry->source_context, &entry->pipeline, &entry->images, view, map, -1.0f);
		video_count(&video_stats.compute_dispatches);
	}
	else
	{
		const D3D11_BOX box = {0, 0, 0, (UINT)view->width, (UINT)view->height, 1};
		ID3D11DeviceContext_CopySubresourceRegion(entry->source_context, (ID3D11Resource*)entry->shared, 0, 0, 0, 0,
		                                          (ID3D11Resource*)texture, slice, &box);
	}
	ID3D11DeviceContext_Flush(entry->source_context);
	ID3D11Multithread_Leave(entry->source_threads);
	if (SUCCEEDED(IDXGIKeyedMutex_ReleaseSync(entry->source_mutex, 1)) &&
	    SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(entry->source_device)))
	{
		entry->published = true;
		video_count(&video_stats.source_copies);
		return DD_OK;
	}
	return DD_IO;
}

dd_status pf_video_surface_create(const dd_allocator* alloc, void* texture, uint32_t slice, int32_t width,
                                  int32_t height, dd_yuv_matrix matrix, dd_chroma_siting siting, bool limited_range,
                                  const draw_tone_map* map, pf_video_surface** out)
{
	if (alloc == NULL || texture == NULL || out == NULL || width <= 0 || height <= 0 ||
	    (map != NULL && (map->size < 2 || map->size > 65 || map->samples.p == NULL ||
	                     map->samples.len < (size_t)map->size * (size_t)map->size * (size_t)map->size * 4)))
	{
		return DD_INVALID_ARGUMENT;
	}
	ID3D11Texture2D* source_texture = texture;
	D3D11_TEXTURE2D_DESC source;
	ID3D11Texture2D_GetDesc(source_texture, &source);
	if (slice >= source.ArraySize || (UINT)width > source.Width || (UINT)height > source.Height)
	{
		return DD_INVALID_ARGUMENT;
	}
	if ((source.Format != DXGI_FORMAT_NV12 && source.Format != DXGI_FORMAT_P010) || source.MipLevels != 1 ||
	    source.SampleDesc.Count != 1)
	{
		return DD_UNSUPPORTED;
	}
	ID3D11Device* device = NULL;
	ID3D11Texture2D_GetDevice(source_texture, &device);
	if (device == NULL)
	{
		return DD_IO;
	}
	const bool even = width % 2 == 0 && height % 2 == 0;
	bool rgb = video_force_rgb != 0 || video_yuv_refused != 0 || map != NULL || !even;
	const UINT cube_size = map != NULL ? (UINT)map->size : 0;
	const dd_image_view source_view = {.width = width,
	                                   .height = height,
	                                   .format = source.Format == DXGI_FORMAT_P010 ? DD_PIXEL_P010 : DD_PIXEL_NV12,
	                                   .matrix = matrix,
	                                   .siting = siting,
	                                   .limited_range = limited_range};
	pf_video_surface* surface = dd_alloc(alloc, sizeof *surface);
	if (surface == NULL)
	{
		release_object(device);
		return DD_NO_MEMORY;
	}
	memset(surface, 0, sizeof *surface);
	surface->alloc = alloc;
	surface->image = (dd_image_view){.width = width, .height = height, .stride = width * 4, .format = DD_PIXEL_BGRX8};
	InitOnceInitialize(&surface->read);
	InterlockedIncrement(&video_live);
	surface->entry = acquire_video_entry(device, &source, &source_view, rgb, cube_size);
	if (surface->entry == NULL && !rgb && SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(device)))
	{
		rgb = true;
		surface->entry = acquire_video_entry(device, &source, &source_view, rgb, cube_size);
		if (surface->entry != NULL)
		{
			InterlockedExchange(&video_yuv_refused, 1);
		}
	}
	surface->video = source_view;
	if (rgb)
	{
		surface->video.format = DD_PIXEL_BGRX8;
	}
	const dd_status status = surface->entry != NULL
	                             ? publish_video_entry(surface->entry, source_texture, slice, &source_view, map)
	                             : DD_LIMIT;
	release_object(device);
	if (status != DD_OK)
	{
		if (surface->entry != NULL)
		{
			discard_video_entry(surface->entry);
		}
		video_surface_ended();
		dd_free(alloc, surface, sizeof *surface);
		return status;
	}
	video_count(&video_stats.surfaces);
	video_count(rgb ? &video_stats.rgb_surfaces : &video_stats.yuv_surfaces);
	*out = surface;
	return DD_OK;
}

void pf_video_surface_destroy(pf_video_surface* surface)
{
	if (surface != NULL)
	{
		surface->entry->freed_ms = GetTickCount64();
		InterlockedExchange(&surface->entry->state, WIN_VIDEO_FREE);
		video_surface_ended();
		const size_t size = (size_t)surface->image.stride * (size_t)surface->image.height;
		dd_free(surface->alloc, surface->pixels, size);
		dd_free(surface->alloc, surface, sizeof *surface);
	}
}

static bool ensure_render_video(win_video_pool_entry* entry, ID3D11Device* device)
{
	if (entry->render_device == device && entry->render_copy != NULL && entry->render_luma != NULL)
	{
		return true;
	}
	release_render_entry(entry);
	(void)ID3D11Device_AddRef(device);
	entry->render_device = device;
	ID3D11Device_GetImmediateContext(device, &entry->render_context);
	if (entry->render_context == NULL || (!entry->rgb && video_refuse_render != 0) ||
	    FAILED(ID3D11Device_OpenSharedResource(device, entry->handle, &IID_ID3D11Texture2D,
	                                           (void**)&entry->render_shared)))
	{
		release_render_entry(entry);
		return false;
	}
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Texture2D_GetDesc(entry->render_shared, &desc);
	if (FAILED(
			ID3D11Texture2D_QueryInterface(entry->render_shared, &IID_IDXGIKeyedMutex, (void**)&entry->render_mutex)))
	{
		release_render_entry(entry);
		return false;
	}
	desc.MiscFlags = 0;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.CPUAccessFlags = 0;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &entry->render_copy)))
	{
		release_render_entry(entry);
		return false;
	}
	if (entry->rgb)
	{
		if (FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)entry->render_copy, NULL,
		                                                 &entry->render_luma)))
		{
			release_render_entry(entry);
			return false;
		}
	}
	else
	{
		const bool wide = desc.Format == DXGI_FORMAT_P010;
		D3D11_SHADER_RESOURCE_VIEW_DESC plane = {.Format = wide ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
		                                         .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
		                                         .Texture2D = {.MipLevels = 1}};
		if (FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)entry->render_copy, &plane,
		                                                 &entry->render_luma)))
		{
			release_render_entry(entry);
			return false;
		}
		plane.Format = wide ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
		if (FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource*)entry->render_copy, &plane,
		                                                 &entry->render_chroma)))
		{
			release_render_entry(entry);
			return false;
		}
	}
	return true;
}

bool win_video_bind(pf_video_surface* surface, void* handle, win_video_binding* out)
{
	ID3D11Device* device = handle;
	if (surface == NULL || surface->entry == NULL || device == NULL || out == NULL)
	{
		return false;
	}
	win_video_pool_entry* entry = surface->entry;
	if (surface->bound_device != device)
	{
		if (!ensure_render_video(entry, device))
		{
			if (!entry->rgb && SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(device)))
			{
				InterlockedExchange(&video_yuv_refused, 1);
			}
			return false;
		}
		if (IDXGIKeyedMutex_AcquireSync(entry->render_mutex, 1, 100) != S_OK)
		{
			return false;
		}
		ID3D11DeviceContext_CopyResource(entry->render_context, (ID3D11Resource*)entry->render_copy,
		                                 (ID3D11Resource*)entry->render_shared);
		ID3D11DeviceContext_Flush(entry->render_context);
		if (IDXGIKeyedMutex_ReleaseSync(entry->render_mutex, 1) != S_OK ||
		    FAILED(ID3D11Device_GetDeviceRemovedReason(device)))
		{
			return false;
		}
		surface->bound_device = device;
		video_count(&video_stats.render_copies);
	}
	*out = (win_video_binding){.luma = entry->render_luma, .chroma = entry->render_chroma, .view = surface->video};
	return true;
}

static ID3D11Texture2D* stage_video(win_video_pool_entry* entry)
{
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Texture2D_GetDesc(entry->shared, &desc);
	desc.MiscFlags = 0;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.BindFlags = 0;
	ID3D11Texture2D* staging = NULL;
	if (SUCCEEDED(ID3D11Device_CreateTexture2D(entry->source_device, &desc, NULL, &staging)) &&
	    IDXGIKeyedMutex_AcquireSync(entry->source_mutex, 1, 100) == S_OK)
	{
		ID3D11DeviceContext_CopyResource(entry->source_context, (ID3D11Resource*)staging,
		                                 (ID3D11Resource*)entry->shared);
		ID3D11DeviceContext_Flush(entry->source_context);
		(void)IDXGIKeyedMutex_ReleaseSync(entry->source_mutex, 1);
		return staging;
	}
	release_object(staging);
	return NULL;
}

static bool copy_rgb_readback(pf_video_surface* surface, ID3D11Texture2D* staging, uint8_t* pixels)
{
	D3D11_MAPPED_SUBRESOURCE read;
	if (FAILED(ID3D11DeviceContext_Map(surface->entry->source_context, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0,
	                                   &read)))
	{
		return false;
	}
	for (int32_t y = 0; y < surface->image.height; ++y)
	{
		const uint8_t* src = (const uint8_t*)read.pData + (size_t)y * read.RowPitch;
		uint8_t* dst = pixels + y * surface->image.stride;
		for (int32_t x = 0; x < surface->image.width; ++x)
		{
			dst[4 * x] = src[4 * x + 2];
			dst[4 * x + 1] = src[4 * x + 1];
			dst[4 * x + 2] = src[4 * x];
			dst[4 * x + 3] = 255;
		}
	}
	ID3D11DeviceContext_Unmap(surface->entry->source_context, (ID3D11Resource*)staging, 0);
	return true;
}

static bool read_yuv_frame(pf_video_surface* surface, uint8_t* pixels)
{
	win_video_pool_entry* entry = surface->entry;
	D3D11_TEXTURE2D_DESC source;
	ID3D11Texture2D_GetDesc(entry->shared, &source);
	tone_images images = {0};
	ID3D11Texture2D* staging = NULL;
	bool ok = false;
	if (decoder_images(entry->source_device, &images, &source, &surface->video, 0, false))
	{
		D3D11_TEXTURE2D_DESC rgb;
		ID3D11Texture2D_GetDesc(images.result, &rgb);
		rgb.MiscFlags = 0;
		rgb.Usage = D3D11_USAGE_STAGING;
		rgb.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		rgb.BindFlags = 0;
		/* Never wait for the key with the context locked: that would hold up the decoder. */
		if (SUCCEEDED(ID3D11Device_CreateTexture2D(entry->source_device, &rgb, NULL, &staging)) &&
		    IDXGIKeyedMutex_AcquireSync(entry->source_mutex, 1, 100) == S_OK)
		{
			ID3D11Multithread_Enter(entry->source_threads);
			ID3D11DeviceContext_CopyResource(entry->source_context, (ID3D11Resource*)images.planes[0],
			                                 (ID3D11Resource*)entry->shared);
			convert(entry->source_context, &entry->pipeline, &images, &surface->video, NULL, -1.0f);
			ID3D11DeviceContext_CopyResource(entry->source_context, (ID3D11Resource*)staging,
			                                 (ID3D11Resource*)images.result);
			ID3D11DeviceContext_Flush(entry->source_context);
			ID3D11Multithread_Leave(entry->source_threads);
			ok = SUCCEEDED(IDXGIKeyedMutex_ReleaseSync(entry->source_mutex, 1)) &&
			     copy_rgb_readback(surface, staging, pixels);
		}
	}
	release_object(staging);
	release_images(&images);
	return ok;
}

static BOOL CALLBACK read_frame(PINIT_ONCE once, void* parameter, void** context)
{
	(void)once;
	(void)context;
	pf_video_surface* surface = parameter;
	const size_t size = (size_t)surface->image.stride * (size_t)surface->image.height;
	uint8_t* pixels = dd_alloc(surface->alloc, size);
	if (pixels == NULL)
	{
		return FALSE;
	}
	bool ok;
	if (surface->entry->rgb)
	{
		ID3D11Texture2D* staging = stage_video(surface->entry);
		ok = staging != NULL && copy_rgb_readback(surface, staging, pixels);
		release_object(staging);
	}
	else
	{
		ok = read_yuv_frame(surface, pixels);
	}
	if (ok)
	{
		surface->pixels = pixels;
		surface->image.pixels = pixels;
		video_count(&video_stats.readbacks);
	}
	else
	{
		dd_free(surface->alloc, pixels, size);
	}
	return ok ? TRUE : FALSE;
}

const dd_image_view* pf_video_surface_read(pf_video_surface* surface)
{
	return surface != NULL && InitOnceExecuteOnce(&surface->read, read_frame, surface, NULL) ? &surface->image : NULL;
}

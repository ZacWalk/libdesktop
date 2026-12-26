// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: convert a worker's video planes through an RGB cube without waiting for the window's present.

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

struct pf_video_surface
{
	const dd_allocator* alloc;
	ID3D11Texture2D* shared;
	HANDLE handle;                 /* DXGI legacy handle, owned by shared. */
	ID3D11ShaderResourceView* srv; /* Render thread only. */
	INIT_ONCE read;
	uint8_t* pixels;
	dd_image_view image;
};

void pf_video_surface_destroy(pf_video_surface* surface)
{
	if (surface != NULL)
	{
		release_object(surface->srv);
		release_object(surface->shared);
		dd_free(surface->alloc, surface->pixels, (size_t)surface->image.stride * (size_t)surface->image.height);
		dd_free(surface->alloc, surface, sizeof *surface);
	}
}

static bool decoder_images(ID3D11Device* device, tone_images* images, const D3D11_TEXTURE2D_DESC* src,
                           const dd_image_view* view, const draw_tone_map* map)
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
	desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
	return SUCCEEDED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &images->result)) &&
	       SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource*)images->result, NULL,
	                                                        &images->output)) &&
	       (map == NULL || make_cube(device, images, (UINT)map->size));
}

static dd_status publish_frame(pf_video_surface* surface, ID3D11Texture2D* texture, UINT slice,
                               const D3D11_TEXTURE2D_DESC* desc, const dd_image_view* view, const draw_tone_map* map)
{
	ID3D11Device* device = NULL;
	ID3D11DeviceContext* ctx = NULL;
	ID3D11Multithread* threads = NULL;
	IDXGIResource* resource = NULL;
	IDXGIKeyedMutex* mutex = NULL;
	tone_pipeline pipeline = {0};
	tone_images images = {0};
	ID3D11Texture2D_GetDevice(texture, &device);
	ID3D11Device_GetImmediateContext(device, &ctx);
	dd_status status = DD_UNSUPPORTED;
	if ((ID3D11Device_GetCreationFlags(device) & D3D11_CREATE_DEVICE_SINGLETHREADED) == 0 &&
	    SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11Multithread, (void**)&threads)) &&
	    make_pipeline(device, &pipeline) && decoder_images(device, &images, desc, view, map) &&
	    SUCCEEDED(ID3D11Texture2D_QueryInterface(images.result, &IID_IDXGIResource, (void**)&resource)) &&
	    SUCCEEDED(IDXGIResource_GetSharedHandle(resource, &surface->handle)) &&
	    SUCCEEDED(ID3D11Texture2D_QueryInterface(images.result, &IID_IDXGIKeyedMutex, (void**)&mutex)) &&
	    IDXGIKeyedMutex_AcquireSync(mutex, 0, 0) == S_OK)
	{
		(void)ID3D11Multithread_SetMultithreadProtected(threads, TRUE);
		ID3D11Multithread_Enter(threads);
		ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource*)images.planes[0], 0, 0, 0, 0,
		                                          (ID3D11Resource*)texture, slice, NULL);
		convert(ctx, &pipeline, &images, view, map, -1.0f);
		ID3D11DeviceContext_Flush(ctx);
		ID3D11Multithread_Leave(threads);
		status = DD_IO;
		if (SUCCEEDED(IDXGIKeyedMutex_ReleaseSync(mutex, 1)) && SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(device)))
		{
			surface->shared = images.result;
			images.result = NULL;
			status = DD_OK;
		}
	}
	release_object(mutex);
	release_object(resource);
	release_images(&images);
	release_pipeline(&pipeline);
	release_object(threads);
	release_object(ctx);
	release_object(device);
	return status;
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
	ID3D11Texture2D* source = texture;
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Texture2D_GetDesc(source, &desc);
	if (slice >= desc.ArraySize || (UINT)width > desc.Width || (UINT)height > desc.Height)
	{
		return DD_INVALID_ARGUMENT;
	}
	if ((desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010) || desc.MipLevels != 1 ||
	    desc.SampleDesc.Count != 1)
	{
		return DD_UNSUPPORTED;
	}
	pf_video_surface* surface = dd_alloc(alloc, sizeof *surface);
	if (surface == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(surface, 0, sizeof *surface);
	surface->alloc = alloc;
	InitOnceInitialize(&surface->read);
	surface->image = (dd_image_view){.width = width, .height = height, .stride = width * 4, .format = DD_PIXEL_BGRX8};
	const dd_image_view view = {.width = width,
	                            .height = height,
	                            .format = desc.Format == DXGI_FORMAT_P010 ? DD_PIXEL_P010 : DD_PIXEL_NV12,
	                            .matrix = matrix,
	                            .siting = siting,
	                            .limited_range = limited_range};
	const dd_status status = publish_frame(surface, source, slice, &desc, &view, map);
	if (status != DD_OK)
	{
		pf_video_surface_destroy(surface);
		return status;
	}
	*out = surface;
	return DD_OK;
}

/* Key 0 is the producer's. Both readers take and return key 1 only for the copy to their private texture.
   WAIT_TIMEOUT and WAIT_ABANDONED are not failing HRESULTs. Never wait with the context locked. */
static ID3D11Texture2D* copy_frame(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* shared,
                                   bool staging)
{
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Texture2D_GetDesc(shared, &desc);
	desc.MiscFlags = 0;
	desc.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
	desc.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
	desc.BindFlags = staging ? 0 : D3D11_BIND_SHADER_RESOURCE;
	ID3D11Texture2D* copy = NULL;
	IDXGIKeyedMutex* mutex = NULL;
	bool copied = false;
	if (SUCCEEDED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &copy)) &&
	    SUCCEEDED(ID3D11Texture2D_QueryInterface(shared, &IID_IDXGIKeyedMutex, (void**)&mutex)) &&
	    IDXGIKeyedMutex_AcquireSync(mutex, 1, 100) == S_OK)
	{
		ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource*)copy, (ID3D11Resource*)shared);
		ID3D11DeviceContext_Flush(ctx);
		copied = SUCCEEDED(IDXGIKeyedMutex_ReleaseSync(mutex, 1)) &&
		         SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(device));
	}
	release_object(mutex);
	if (!copied)
	{
		release_object(copy);
		return NULL;
	}
	return copy;
}

void* win_video_srv(pf_video_surface* surface, void* device)
{
	if (surface == NULL || device == NULL)
	{
		return NULL;
	}
	if (surface->srv != NULL)
	{
		ID3D11Device* owner = NULL;
		ID3D11ShaderResourceView_GetDevice(surface->srv, &owner);
		const bool matches = owner == device;
		release_object(owner);
		return matches ? surface->srv : NULL;
	}
	ID3D11Device* render = device;
	ID3D11Texture2D* shared = NULL;
	if (FAILED(ID3D11Device_OpenSharedResource(render, surface->handle, &IID_ID3D11Texture2D, (void**)&shared)))
	{
		return NULL;
	}
	ID3D11DeviceContext* ctx = NULL;
	ID3D11Device_GetImmediateContext(render, &ctx);
	ID3D11Texture2D* copy = copy_frame(render, ctx, shared, false);
	if (copy != NULL)
	{
		(void)ID3D11Device_CreateShaderResourceView(render, (ID3D11Resource*)copy, NULL, &surface->srv);
	}
	release_object(copy);
	release_object(ctx);
	release_object(shared);
	return surface->srv;
}

static BOOL CALLBACK read_frame(PINIT_ONCE once, void* parameter, void** context)
{
	(void)once;
	(void)context;
	pf_video_surface* surface = parameter;
	dd_image_view* image = &surface->image;
	const size_t size = (size_t)image->stride * (size_t)image->height;
	uint8_t* pixels = dd_alloc(surface->alloc, size);
	if (pixels == NULL)
	{
		return FALSE;
	}
	ID3D11Device* device = NULL;
	ID3D11DeviceContext* ctx = NULL;
	ID3D11Texture2D_GetDevice(surface->shared, &device);
	ID3D11Device_GetImmediateContext(device, &ctx);
	ID3D11Texture2D* staging = copy_frame(device, ctx, surface->shared, true);
	D3D11_MAPPED_SUBRESOURCE read;
	if (staging != NULL &&
	    SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &read)))
	{
		for (int32_t y = 0; y < image->height; ++y)
		{
			const uint8_t* src = (const uint8_t*)read.pData + (size_t)y * read.RowPitch;
			uint8_t* dst = pixels + y * image->stride;
			for (int32_t x = 0; x < image->width; ++x)
			{
				dst[4 * x] = src[4 * x + 2];
				dst[4 * x + 1] = src[4 * x + 1];
				dst[4 * x + 2] = src[4 * x];
				dst[4 * x + 3] = 255;
			}
		}
		ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)staging, 0);
		surface->pixels = pixels;
		image->pixels = pixels;
	}
	else
	{
		dd_free(surface->alloc, pixels, size);
	}
	release_object(staging);
	release_object(ctx);
	release_object(device);
	return image->pixels != NULL;
}

const dd_image_view* pf_video_surface_read(pf_video_surface* surface)
{
	return surface != NULL && InitOnceExecuteOnce(&surface->read, read_frame, surface, NULL) ? &surface->image : NULL;
}

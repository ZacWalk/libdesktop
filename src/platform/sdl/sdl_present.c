// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: showing a frame over SDL. pf_native_present sends a window to the GPU (sdl_gpu.c) where there is a device
// and the window may use it, and draws every other with the CPU rasteriser straight into the window's surface - or,
// where the surface cannot be drawn into as it is, a layered popup or another pixel format, into a canvas of its own
// that is copied across. This is the path of SDL's offscreen driver, of a run that asks for software, and of a window
// whose device is lost. A window the device failed while it was still there is offered to it again after a second,
// then after twice as long each time, and is left to the CPU after the fifth failure in a row. A window that cannot be
// seen takes no frame, and the loop offers it again when it can. It is fenced: it calls the system.

#include "sdl_internal.h"

#include <string.h>

enum
{
	GPU_RETRY_LIMIT = 5,     /* failures in a row after which the window is left to the CPU */
	SIDE_SLACK_LIMIT = 8192, /* a buffer is not grown past this side for slack alone */
};

/* The first wait before a window the device failed is offered to it again. */
static const uint64_t gpu_retry_first_ns = UINT64_C(1000000000);

int32_t sdl_grown_side(int32_t want, int32_t held)
{
	if (want <= held)
	{
		return held;
	}
	int64_t grown = (int64_t)held + held / 4;
	if (grown > SIDE_SLACK_LIMIT)
	{
		grown = SIDE_SLACK_LIMIT;
	}
	return (int64_t)want > grown ? want : (int32_t)grown;
}

/* The canvas's bytes, as it was made with. */
static size_t canvas_bytes(const pf_native* n)
{
	return (size_t)n->surface.canvas_held.width * (size_t)n->surface.canvas_held.height * 4;
}

static void canvas_free(pf_native* n)
{
	if (n->surface.canvas != NULL && pf_core_alloc() != NULL)
	{
		dd_free(pf_core_alloc(), n->surface.canvas, canvas_bytes(n));
	}
	n->surface.canvas = NULL;
	memset(&n->surface.canvas_size, 0, sizeof n->surface.canvas_size);
	memset(&n->surface.canvas_held, 0, sizeof n->surface.canvas_held);
}

void sdl_surface_free(pf_native* n)
{
	canvas_free(n);
	/* The surface itself is SDL's: it goes with the window. */
	memset(&n->surface, 0, sizeof n->surface);
}

bool pf_native_gpu(const pf_native* n)
{
	return n->gpu_ready;
}

static bool is_bgra(SDL_PixelFormat format)
{
	return format == SDL_PIXELFORMAT_ARGB8888 || format == SDL_PIXELFORMAT_XRGB8888;
}

static ld_rect whole_of(ld_size size)
{
	ld_rect r;
	r.left = 0;
	r.top = 0;
	r.right = size.width;
	r.bottom = size.height;
	return r;
}

/* A canvas the frame fits, kept from frame to frame and made again only to grow, or to shrink where a quarter of it
   would do; true where the frame's size changed, so that what it holds is drawn again. */
static bool make_canvas(pf_native* n, ld_size size, dd_status* status)
{
	*status = DD_OK;
	const ld_size held = n->surface.canvas_held;
	const bool fits = n->surface.canvas != NULL && size.width <= held.width && size.height <= held.height &&
	                  (int64_t)size.width * size.height * 4 >= (int64_t)held.width * held.height;
	if (fits)
	{
		const bool same = n->surface.canvas_size.width == size.width && n->surface.canvas_size.height == size.height;
		n->surface.canvas_size = size;
		return !same;
	}
	ld_size want;
	want.width = sdl_grown_side(size.width, n->surface.canvas != NULL ? held.width : 0);
	want.height = sdl_grown_side(size.height, n->surface.canvas != NULL ? held.height : 0);
	if ((int64_t)want.width * want.height > (int64_t)size.width * size.height * 4)
	{
		want = size;
	}
	canvas_free(n);
	size_t bytes = 0;
	if (!dd_mul_size((size_t)want.width, (size_t)want.height, &bytes) || !dd_mul_size(bytes, 4, &bytes))
	{
		*status = DD_NO_MEMORY;
		return false;
	}
	const dd_allocator* alloc = pf_core_alloc();
	n->surface.canvas = alloc != NULL ? (uint8_t*)dd_alloc(alloc, bytes) : NULL;
	if (n->surface.canvas == NULL)
	{
		*status = DD_NO_MEMORY;
		return false;
	}
	n->surface.canvas_held = want;
	n->surface.canvas_size = size;
	return true;
}

/* The straight alpha the rasteriser draws, multiplied into the colour as a window system composes it: a pixel of to for
   each four bytes of from. */
static void premultiply(const dd_view_u8 from, const dd_slice_u32 to)
{
	LD_CHECK(from.len / 4 >= to.len);
	for (size_t i = 0; i < to.len; ++i)
	{
		uint32_t px;
		memcpy(&px, from.p + i * 4, sizeof px);
		const uint32_t a = px >> 24;
		if (a == 255)
		{
			to.p[i] = px;
			continue;
		}
		const uint32_t red = (((px >> 16) & 0xffu) * a + 127) / 255;
		const uint32_t green = (((px >> 8) & 0xffu) * a + 127) / 255;
		const uint32_t blue = ((px & 0xffu) * a + 127) / 255;
		to.p[i] = (a << 24) | (red << 16) | (green << 8) | blue;
	}
}

/* Rows of the canvas into the surface: premultiplied where the window is layered, and in the surface's own format where
   that is not BGRA. */
static void copy_to_surface(const pf_native* n, SDL_Surface* surface, ld_rect r)
{
	enum
	{
		CHUNK = 512
	};
	const ptrdiff_t stride = (ptrdiff_t)n->surface.canvas_held.width * 4;
	const bool bgra = is_bgra(surface->format);
	const int32_t count = r.right - r.left;
	uint32_t row[CHUNK];
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* src = n->surface.canvas + (ptrdiff_t)y * stride + (ptrdiff_t)r.left * 4;
		uint8_t* dst = (uint8_t*)surface->pixels + (ptrdiff_t)y * surface->pitch +
		               (ptrdiff_t)r.left * SDL_BYTESPERPIXEL(surface->format);
		if (!n->layered && bgra)
		{
			memcpy(dst, src, (size_t)count * 4);
			continue;
		}
		for (int32_t x = 0; x < count; x += CHUNK)
		{
			const int32_t chunk = count - x < CHUNK ? count - x : CHUNK;
			const uint8_t* from = src + (ptrdiff_t)x * 4;
			uint8_t* to = dst + (ptrdiff_t)x * SDL_BYTESPERPIXEL(surface->format);
			if (n->layered)
			{
				premultiply(dd_view_u8_make(from, (size_t)chunk * 4), dd_slice_u32_make(row, (size_t)chunk));
				from = (const uint8_t*)row;
			}
			if (bgra)
			{
				memcpy(to, from, (size_t)chunk * 4);
			}
			else
			{
				(void)SDL_ConvertPixels(chunk, 1, SDL_PIXELFORMAT_ARGB8888, from, chunk * 4, surface->format, to,
				                        surface->pitch);
			}
		}
	}
}

static dd_status present_surface(pf_native* n, const pf_frame* frame, bool* presented)
{
	SDL_Surface* surface = SDL_GetWindowSurface(n->handle);
	if (surface == NULL)
	{
		return DD_IO;
	}
	const ld_size extent = frame->size;
	/* SDL makes another surface when the window is resized, and what was drawn on the old one is not on the new. */
	bool fresh = surface != n->surface.surface || surface->w != n->surface.surface_size.width ||
	             surface->h != n->surface.surface_size.height;
	n->surface.surface = surface;
	n->surface.surface_size.width = surface->w;
	n->surface.surface_size.height = surface->h;

	/* The rasteriser draws into the surface itself where it is BGRA, needs no lock and is the frame's size; otherwise
	   into a canvas of its own, which is copied across. */
	const bool direct = !n->layered && !SDL_MUSTLOCK(surface) && is_bgra(surface->format) && surface->pixels != NULL &&
	                    surface->w == extent.width && surface->h == extent.height;
	dd_image_slice canvas;
	memset(&canvas, 0, sizeof canvas);
	if (direct)
	{
		if (n->surface.canvas != NULL)
		{
			canvas_free(n);
			fresh = true;
		}
		canvas.pixels = (uint8_t*)surface->pixels;
		canvas.stride = surface->pitch;
		canvas.format = DD_PIXEL_BGRX8;
	}
	else
	{
		dd_status status = DD_OK;
		if (make_canvas(n, extent, &status))
		{
			fresh = true;
		}
		if (status != DD_OK)
		{
			return status;
		}
		canvas.pixels = n->surface.canvas;
		canvas.stride = (ptrdiff_t)n->surface.canvas_held.width * 4;
		canvas.format = n->layered ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
	}
	canvas.width = extent.width;
	canvas.height = extent.height;
	ld_rect damage = frame->damage;
	if (fresh)
	{
		damage = whole_of(extent);
	}
	dd_status status = pf_frame_raster(frame, canvas, damage);
	if (status != DD_OK)
	{
		return status;
	}

	/* What is shown is where the surface and the frame overlap: the surface is the window's size, which can briefly
	   differ from the client's during a resize. */
	ld_size shared;
	shared.width = extent.width < surface->w ? extent.width : surface->w;
	shared.height = extent.height < surface->h ? extent.height : surface->h;
	const ld_rect shown = ld_rect_intersect(damage, whole_of(shared));
	if (!direct && !ld_rect_is_empty(shown))
	{
		const bool must_lock = SDL_MUSTLOCK(surface);
		if (must_lock && !SDL_LockSurface(surface))
		{
			return DD_IO;
		}
		copy_to_surface(n, surface, shown);
		if (must_lock)
		{
			SDL_UnlockSurface(surface);
		}
	}
	if (n->layered)
	{
		const float opacity = (float)(frame->alpha != 0 ? frame->alpha : 255) / 255.0f;
		if (opacity != n->surface.opacity)
		{
			n->surface.opacity = opacity;
			(void)SDL_SetWindowOpacity(n->handle, opacity);
		}
	}
	if (!ld_rect_is_empty(shown))
	{
		SDL_Rect rect;
		rect.x = shown.left;
		rect.y = shown.top;
		rect.w = shown.right - shown.left;
		rect.h = shown.bottom - shown.top;
		if (!SDL_UpdateWindowSurfaceRects(n->handle, &rect, 1))
		{
			return DD_IO;
		}
	}
	*presented = true;
	n->presented_once = true;
	n->gpu_ready = false;
	return DD_OK;
}

/* The device failed the window, or could not take it: the CPU draws it, and the device is offered it again after a
   wait that doubles with each failure in a row - but not after a device that is lost, nor after the fifth. */
static void gpu_failed(pf_native* n)
{
	sdl_gpu_detach(n);
	n->gpu_ready = false;
	n->path = SDL_PATH_SURFACE;
	++n->gpu_failures;
	if (n->gpu_failures >= GPU_RETRY_LIMIT || !sdl_gpu_usable())
	{
		n->gpu_refused = true;
		n->gpu_retry_ns = 0;
		return;
	}
	n->gpu_retry_ns = SDL_GetTicksNS() + (gpu_retry_first_ns << (n->gpu_failures - 1u));
}

dd_status pf_native_present(pf_native* n, const pf_frame* frame, bool* presented)
{
	*presented = false;
	if (n->handle == NULL || n->dead)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (frame->size.width <= 0 || frame->size.height <= 0)
	{
		return DD_OK;
	}
	/* Nothing could be seen - minimised, hidden, covered: the loop keeps the damage owed. */
	if (!sdl_can_be_seen(n))
	{
		return DD_OK;
	}

	/* A window the device failed is offered to it again when its wait is over: a window that has the surface cannot be
	   claimed by the device, so the surface goes first. */
	if (n->path == SDL_PATH_SURFACE && n->gpu_retry_ns != 0 && SDL_GetTicksNS() >= n->gpu_retry_ns)
	{
		n->gpu_retry_ns = 0;
		sdl_surface_free(n);
		(void)SDL_DestroyWindowSurface(n->handle);
		n->path = SDL_PATH_UNDECIDED;
	}
	/* How a window is drawn is decided at its first frame. A window the desktop never shows has no use for a swap
	   chain. */
	if (n->path == SDL_PATH_UNDECIDED)
	{
		const bool never_shown = n->offscreen && !sdl.headless;
		const bool want_gpu = !frame->software && !n->layered && !never_shown && !n->gpu_refused && sdl_gpu_usable();
		n->path = want_gpu && sdl_gpu_attach(n) ? SDL_PATH_GPU : SDL_PATH_SURFACE;
		if (want_gpu && n->path != SDL_PATH_GPU)
		{
			gpu_failed(n);
		}
	}
	if (n->path == SDL_PATH_GPU)
	{
		const dd_status status = sdl_gpu_present(n, frame, presented);
		if (status == DD_OK || status == DD_TIMEOUT)
		{
			n->gpu_ready = *presented || n->gpu_ready;
			if (*presented)
			{
				n->gpu_failures = 0;
			}
			return status;
		}
		/* The device was lost or failed the window: the surface draws it, and the whole frame. */
		gpu_failed(n);
		pf_frame whole = *frame;
		whole.damage = whole_of(frame->size);
		return present_surface(n, &whole, presented);
	}
	return present_surface(n, frame, presented);
}

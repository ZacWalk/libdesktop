// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: showing a frame on Windows. pf_native_present sends a window with a GPU to win_d3d.c and draws every other
// with the CPU rasteriser into a DIB section, which GDI copies to the window - for a layered popup through
// UpdateLayeredWindowIndirect, premultiplied. A window that cannot be seen takes no frame, and the loop offers it again
// when it can. It is fenced: it calls the system.

#include "win_internal.h"

#include <string.h>

void win_dib_free(win_dib* d)
{
	if (d->dc != NULL)
	{
		if (d->previous != NULL)
		{
			SelectObject(d->dc, d->previous);
		}
		DeleteDC(d->dc);
	}
	if (d->bitmap != NULL)
	{
		DeleteObject(d->bitmap);
	}
	memset(d, 0, sizeof *d);
}

dd_status win_dib_ensure(win_dib* d, HDC like, int32_t width, int32_t height)
{
	if (width <= 0 || height <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (d->bitmap != NULL && d->width == width && d->height == height)
	{
		return DD_OK;
	}
	win_dib_free(d);
	BITMAPINFO info;
	memset(&info, 0, sizeof info);
	info.bmiHeader.biSize = sizeof info.bmiHeader;
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height; /* top-down, as the rasteriser's canvas is */
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = NULL;
	HBITMAP bitmap = CreateDIBSection(like, &info, DIB_RGB_COLORS, &bits, NULL, 0);
	if (bitmap == NULL || bits == NULL)
	{
		return DD_NO_MEMORY;
	}
	HDC dc = CreateCompatibleDC(like);
	if (dc == NULL)
	{
		DeleteObject(bitmap);
		return DD_NO_MEMORY;
	}
	d->dc = dc;
	d->bitmap = bitmap;
	d->previous = SelectObject(dc, bitmap);
	d->bits = (uint8_t*)bits;
	d->stride = (ptrdiff_t)width * 4;
	d->width = width;
	d->height = height;
	return DD_OK;
}

void win_surface_free(pf_native* n)
{
	win_dib_free(&n->dib);
	win_dib_free(&n->display);
}

bool win_paint_from_surface(pf_native* n, HDC dc, const RECT* clip)
{
	if (n->dib.bitmap == NULL || n->layered)
	{
		return false;
	}
	RECT r = *clip;
	if (r.left < 0)
	{
		r.left = 0;
	}
	if (r.top < 0)
	{
		r.top = 0;
	}
	if (r.right > n->dib.width)
	{
		r.right = n->dib.width;
	}
	if (r.bottom > n->dib.height)
	{
		r.bottom = n->dib.height;
	}
	if (r.right <= r.left || r.bottom <= r.top)
	{
		return true;
	}
	BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, n->dib.dc, r.left, r.top, SRCCOPY);
	return true;
}

/* The straight alpha the rasteriser draws, multiplied into the colour as a layered window wants it. */
static void premultiply_rows(const win_dib* from, win_dib* to, ld_rect r)
{
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* src = from->bits + (ptrdiff_t)y * from->stride + (ptrdiff_t)r.left * 4;
		uint8_t* dst = to->bits + (ptrdiff_t)y * to->stride + (ptrdiff_t)r.left * 4;
		for (int32_t x = r.left; x < r.right; ++x, src += 4, dst += 4)
		{
			uint32_t px;
			memcpy(&px, src, sizeof px);
			const uint32_t a = px >> 24;
			if (a != 255)
			{
				const uint32_t red = (((px >> 16) & 0xffu) * a + 127) / 255;
				const uint32_t green = (((px >> 8) & 0xffu) * a + 127) / 255;
				const uint32_t blue = ((px & 0xffu) * a + 127) / 255;
				px = (a << 24) | (red << 16) | (green << 8) | blue;
			}
			memcpy(dst, &px, sizeof px);
		}
	}
}

static dd_status present_layered(pf_native* n, const pf_frame* frame, ld_rect damage, HDC screen)
{
	const bool fresh_display = n->display.bitmap == NULL || n->display.width != n->dib.width ||
	                           n->display.height != n->dib.height;
	dd_status status = win_dib_ensure(&n->display, screen, n->dib.width, n->dib.height);
	if (status != DD_OK)
	{
		return status;
	}
	if (fresh_display || !n->presented_once)
	{
		damage.left = 0;
		damage.top = 0;
		damage.right = n->dib.width;
		damage.bottom = n->dib.height;
	}
	premultiply_rows(&n->dib, &n->display, damage);
	SIZE size;
	size.cx = n->dib.width;
	size.cy = n->dib.height;
	POINT source;
	source.x = 0;
	source.y = 0;
	BLENDFUNCTION blend;
	blend.BlendOp = AC_SRC_OVER;
	blend.BlendFlags = 0;
	blend.SourceConstantAlpha = frame->alpha != 0 ? frame->alpha : 255;
	blend.AlphaFormat = AC_SRC_ALPHA;
	RECT dirty = win_to_rect(damage);
	UPDATELAYEREDWINDOWINFO info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	info.hdcDst = screen;
	info.psize = &size;
	info.hdcSrc = n->display.dc;
	info.pptSrc = &source;
	info.pblend = &blend;
	info.dwFlags = ULW_ALPHA;
	info.prcDirty = &dirty;
	return UpdateLayeredWindowIndirect(n->hwnd, &info) ? DD_OK : DD_IO;
}

static dd_status present_cpu(pf_native* n, const pf_frame* frame, bool* presented)
{
	HDC screen = GetDC(NULL);
	if (screen == NULL)
	{
		return DD_IO;
	}
	const int32_t width = frame->size.width;
	const int32_t height = frame->size.height;
	ld_rect damage = frame->damage;
	const bool fresh_dib = n->dib.bitmap == NULL || n->dib.width != width || n->dib.height != height;
	const bool fresh_display = n->layered &&
	                           (n->display.bitmap == NULL || n->display.width != width || n->display.height != height);
	dd_status status = win_dib_ensure(&n->dib, screen, width, height);
	if (status != DD_OK)
	{
		ReleaseDC(NULL, screen);
		return status;
	}
	/* A surface made new holds nothing: the whole frame is drawn into it. */
	if (fresh_dib || fresh_display || (n->layered && !n->presented_once))
	{
		damage.left = 0;
		damage.top = 0;
		damage.right = width;
		damage.bottom = height;
	}
	/* A window shown by copy is drawn as opaque pixels; a layered one keeps its alpha. */
	dd_image_slice target;
	memset(&target, 0, sizeof target);
	target.pixels = n->dib.bits;
	target.stride = n->dib.stride;
	target.width = width;
	target.height = height;
	target.format = n->layered ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
	status = pf_frame_raster(frame, target, damage);
	if (status == DD_OK)
	{
		if (n->layered)
		{
			status = present_layered(n, frame, damage, screen);
		}
		else
		{
			HDC dc = GetDC(n->hwnd);
			if (dc != NULL)
			{
				BitBlt(dc, damage.left, damage.top, damage.right - damage.left, damage.bottom - damage.top, n->dib.dc,
				       damage.left, damage.top, SRCCOPY);
				ReleaseDC(n->hwnd, dc);
				RECT done = win_to_rect(damage);
				ValidateRect(n->hwnd, &done);
			}
			else
			{
				status = DD_IO;
			}
		}
	}
	ReleaseDC(NULL, screen);
	if (status == DD_OK)
	{
		*presented = true;
		n->presented_once = true;
		n->gpu_ready = false;
	}
	return status;
}

static void refuse_gpu(pf_native* n, ld_size size)
{
	n->gpu_refused = true;
	n->gpu_refused_size = size;
	n->gpu_refused_device = win_gpu_generation();
}

dd_status pf_native_present(pf_native* n, const pf_frame* frame, bool* presented)
{
	*presented = false;
	if (n->hwnd == NULL || n->dead)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (frame->size.width <= 0 || frame->size.height <= 0)
	{
		return DD_OK;
	}
	/* Nothing could be seen - minimised, hidden, on another desktop: the loop keeps the damage owed, and the textures of
	   pictures gone are let go now rather than at the next frame shown. */
	if (!win_can_be_seen(n))
	{
		win_gpu_sweep(n, frame->textures);
		return DD_OK;
	}

	/* A refusal is tried again once the window has another size or there is another device. */
	if (n->gpu_refused &&
	    (frame->size.width != n->gpu_refused_size.width || frame->size.height != n->gpu_refused_size.height ||
	     win_gpu_generation() != n->gpu_refused_device))
	{
		n->gpu_refused = false;
	}
	const bool want_gpu = !frame->software && !n->layered && !n->gpu_refused && win.gpu_allowed;
	if (want_gpu && n->gpu == NULL && win_gpu_usable())
	{
		if (!win_gpu_attach(n))
		{
			refuse_gpu(n, frame->size);
		}
	}
	if (n->gpu != NULL)
	{
		const dd_status status = win_gpu_present(n, frame, presented);
		if (status == DD_OK)
		{
			return DD_OK;
		}
		/* The loop will recover a lost device after notifying the app. A window-specific failure lasts until the
		   window's size or the device changes. */
		if (!win_gpu_loss_pending())
		{
			refuse_gpu(n, frame->size);
			win_gpu_detach(n);
		}
		n->gpu_ready = false;
		pf_frame whole = *frame;
		whole.damage.left = 0;
		whole.damage.top = 0;
		whole.damage.right = frame->size.width;
		whole.damage.bottom = frame->size.height;
		return present_cpu(n, &whole, presented);
	}
	return present_cpu(n, frame, presented);
}

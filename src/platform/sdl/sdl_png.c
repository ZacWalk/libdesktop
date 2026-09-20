// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a picture as the bytes of a PNG file, through SDL's own writer (SDL_SavePNG_IO, which deflates its rows),
// for the agent's screenshots: without it the agent writes a PNG that is not compressed, which a client then carries
// whole - eight megabytes for a window of 1920 by 1080. A picture with alpha keeps its straight alpha; one with none is
// written opaque. It is fenced: it calls the system.

#include "sdl_internal.h"

#include <string.h>

dd_status sdl_encode_png(const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	out->p = NULL;
	out->len = 0;
	if (image == NULL || image->pixels == NULL || image->width <= 0 || image->height <= 0 || image->stride <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const bool alpha = image->format == DD_PIXEL_BGRA8;
	if (!alpha && image->format != DD_PIXEL_BGRX8)
	{
		return DD_UNSUPPORTED;
	}
	if (image->orientation != DD_ORIENTATION_NONE && image->orientation != DD_ORIENTATION_TOP_LEFT)
	{
		return DD_UNSUPPORTED;
	}
	if ((size_t)image->stride < (size_t)image->width * 4)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t row = 0;
	size_t bytes = 0;
	if (!dd_mul_size((size_t)image->width, 4, &row) || !dd_mul_size(row, (size_t)image->height, &bytes) ||
	    bytes > INT32_MAX)
	{
		return DD_LIMIT;
	}

	/* The picture as SDL holds one: blue first in memory is what SDL calls ARGB8888 on a little-endian machine, and
	   XRGB8888 where the fourth byte carries nothing. A surface's pixels are its own to write, and the caller's are
	   const, so the writer is given a copy of the rows. */
	uint8_t* pixels = (uint8_t*)dd_arena_alloc_uninit(arena, bytes, 16);
	if (pixels == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t y = 0; y < image->height; ++y)
	{
		memcpy(pixels + (size_t)y * row, image->pixels + (size_t)y * (size_t)image->stride, row);
	}
	SDL_Surface* surface = SDL_CreateSurfaceFrom(image->width, image->height,
	                                             alpha ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_XRGB8888, pixels,
	                                             (int)row);
	if (surface == NULL)
	{
		return DD_IO;
	}
	SDL_IOStream* stream = SDL_IOFromDynamicMem();
	if (stream == NULL)
	{
		SDL_DestroySurface(surface);
		return DD_NO_MEMORY;
	}
	dd_status status = DD_IO;
	if (SDL_SavePNG_IO(surface, stream, false))
	{
		const void* data = SDL_GetPointerProperty(SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER,
		                                          NULL);
		const Sint64 size = SDL_GetIOSize(stream);
		if (data != NULL && size > 0)
		{
			uint8_t* copy = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)size, 1);
			if (copy == NULL)
			{
				status = DD_NO_MEMORY;
			}
			else
			{
				memcpy(copy, data, (size_t)size);
				out->p = copy;
				out->len = (size_t)size;
				status = DD_OK;
			}
		}
	}
	(void)SDL_CloseIO(stream);
	SDL_DestroySurface(surface);
	return status;
}

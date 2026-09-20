// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a picture as the bytes of a PNG file, through WIC and COM's C interfaces, for the agent's screenshots:
// without it the agent writes a PNG that is not compressed, which a client then carries whole - eight megabytes for a
// window of 1920 by 1080. A picture with alpha keeps its straight alpha; one with none is written without. It is
// fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"

#include <oleauto.h>
#include <wincodec.h>

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

/* The filter the encoder applies to each row: none, or its own adaptive choice of one of the five for each row. */
static void set_filter(IPropertyBag2* options, WICPngFilterOption filter)
{
	PROPBAG2 name;
	memset(&name, 0, sizeof name);
	name.pstrName = (LPOLESTR)L"FilterOption";
	VARIANT value;
	VariantInit(&value);
	value.vt = VT_UI1;
	value.bVal = (BYTE)filter;
	(void)IPropertyBag2_Write(options, 1, &name, &value);
}

/* A picture whose every pixel is opaque is written without alpha; a BGRX8 one always is. */
static bool every_pixel_opaque(const dd_image_view* image)
{
	if (image->format == DD_PIXEL_BGRX8)
	{
		return true;
	}
	for (int32_t y = 0; y < image->height; ++y)
	{
		const uint8_t* line = image->pixels + (ptrdiff_t)y * image->stride;
		for (int32_t x = 0; x < image->width; ++x)
		{
			if (line[(size_t)x * 4 + 3] != 0xff)
			{
				return false;
			}
		}
	}
	return true;
}

/* The encoder of one picture and its frame, released together. */
typedef struct png_writer
{
	IStream* stream;
	IWICBitmapEncoder* encoder;
	IWICBitmapFrameEncode* frame;
	IPropertyBag2* options;
} png_writer;

/* An encoder into a stream of its own, its frame set to the picture's size in the format wanted: false where WIC
   cannot make one, or would write another format. */
static bool writer_open(png_writer* w, IWICImagingFactory* factory, const dd_image_view* image,
                        const WICPixelFormatGUID wanted, const WICPngFilterOption filter)
{
	if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &w->stream)) ||
	    FAILED(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &w->encoder)) ||
	    FAILED(IWICBitmapEncoder_Initialize(w->encoder, w->stream, WICBitmapEncoderNoCache)) ||
	    FAILED(IWICBitmapEncoder_CreateNewFrame(w->encoder, &w->frame, &w->options)))
	{
		return false;
	}
	if (w->options != NULL)
	{
		set_filter(w->options, filter);
	}
	WICPixelFormatGUID format = wanted;
	return SUCCEEDED(IWICBitmapFrameEncode_Initialize(w->frame, w->options)) &&
	       SUCCEEDED(IWICBitmapFrameEncode_SetSize(w->frame, (UINT)image->width, (UINT)image->height)) &&
	       SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(w->frame, &format)) &&
	       memcmp(&format, &wanted, sizeof format) == 0;
}

/* The picture's rows written one at a time through row: an opaque picture's as the three bytes a PNG keeps of a
   pixel, the rest as four. */
static bool write_rows(IWICBitmapFrameEncode* frame, const dd_image_view* image, const bool opaque,
                       const dd_slice_u8 row)
{
	const size_t width = (size_t)image->width;
	const size_t row_bytes = width * (opaque ? 3 : 4);
	LD_CHECK(row.len >= row_bytes);
	for (int32_t y = 0; y < image->height; ++y)
	{
		const uint8_t* line = image->pixels + (ptrdiff_t)y * image->stride;
		if (opaque)
		{
			for (size_t x = 0; x < width; ++x)
			{
				memcpy(row.p + x * 3, line + x * 4, 3);
			}
		}
		else
		{
			memcpy(row.p, line, row_bytes);
		}
		if (FAILED(IWICBitmapFrameEncode_WritePixels(frame, 1, (UINT)row_bytes, (UINT)row_bytes, row.p)))
		{
			return false;
		}
	}
	return true;
}

/* The picture written once with the filter given, its rows through row, which holds the widest. On DD_OK, out is the
   stream the file is in, and the caller releases it. */
static dd_status encode_once(IWICImagingFactory* factory, const dd_image_view* image, const bool opaque,
                             const WICPngFilterOption filter, const dd_slice_u8 row, IStream** out)
{
	*out = NULL;
	const WICPixelFormatGUID wanted = opaque ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
	png_writer w;
	memset(&w, 0, sizeof w);
	dd_status status = DD_IO;
	if (writer_open(&w, factory, image, wanted, filter) && write_rows(w.frame, image, opaque, row) &&
	    SUCCEEDED(IWICBitmapFrameEncode_Commit(w.frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(w.encoder)))
	{
		*out = w.stream;
		w.stream = NULL;
		status = DD_OK;
	}
	com_release(w.options);
	com_release(w.frame);
	com_release(w.encoder);
	com_release(w.stream);
	return status;
}

/* The length of the file a stream holds, whatever memory the stream keeps. */
static bool stream_length(IStream* stream, ULONGLONG* length)
{
	STATSTG written;
	memset(&written, 0, sizeof written);
	if (FAILED(IStream_Stat(stream, &written, STATFLAG_NONAME)))
	{
		return false;
	}
	*length = written.cbSize.QuadPart;
	return true;
}

/* The file a stream holds, copied into arena. */
static dd_status copy_stream(IStream* stream, dd_arena* arena, dd_view_u8* out)
{
	HGLOBAL memory = NULL;
	ULONGLONG length = 0;
	if (FAILED(GetHGlobalFromStream(stream, &memory)) || memory == NULL || !stream_length(stream, &length))
	{
		return DD_IO;
	}
	const void* data = GlobalLock(memory);
	/* The stream's own length: the memory it keeps may be longer than what was written. */
	const size_t size = data != NULL && length <= (ULONGLONG)GlobalSize(memory) ? (size_t)length : 0;
	dd_status status = DD_IO;
	if (size != 0)
	{
		uint8_t* copy = (uint8_t*)dd_arena_alloc_uninit(arena, size, 1);
		if (copy == NULL)
		{
			status = DD_NO_MEMORY;
		}
		else
		{
			memcpy(copy, data, size);
			out->p = copy;
			out->len = size;
			status = DD_OK;
		}
	}
	if (data != NULL)
	{
		GlobalUnlock(memory);
	}
	return status;
}

dd_status win_encode_png(const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	out->p = NULL;
	out->len = 0;
	if (image == NULL || image->pixels == NULL || image->width <= 0 || image->height <= 0 || image->stride <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (image->format != DD_PIXEL_BGRA8 && image->format != DD_PIXEL_BGRX8)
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
	size_t row_size = 0;
	if (!dd_mul_size((size_t)image->width, 4, &row_size))
	{
		return DD_LIMIT;
	}
	uint8_t* row = (uint8_t*)dd_arena_alloc_uninit(arena, row_size, 1);
	if (row == NULL)
	{
		return DD_NO_MEMORY;
	}

	IWICImagingFactory* factory = NULL;
	if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
	                            (void**)&factory)))
	{
		return DD_UNSUPPORTED;
	}

	/* The picture is written unfiltered and with WIC's adaptive filters, and the smaller of the two is
	   kept - the unfiltered one where they are as large, as a flat window's colours are. */
	IStream* unfiltered = NULL;
	IStream* filtered = NULL;
	const bool opaque = every_pixel_opaque(image);
	const dd_slice_u8 rows = dd_slice_u8_make(row, row_size);
	const bool have_unfiltered = encode_once(factory, image, opaque, WICPngFilterNone, rows, &unfiltered) == DD_OK;
	const bool have_filtered = encode_once(factory, image, opaque, WICPngFilterAdaptive, rows, &filtered) == DD_OK;
	ULONGLONG unfiltered_length = 0;
	ULONGLONG filtered_length = 0;
	const bool has_unfiltered = have_unfiltered && stream_length(unfiltered, &unfiltered_length);
	const bool has_filtered = have_filtered && stream_length(filtered, &filtered_length);
	dd_status status = DD_IO;
	if (has_filtered && (!has_unfiltered || filtered_length < unfiltered_length))
	{
		status = copy_stream(filtered, arena, out);
	}
	else if (has_unfiltered)
	{
		status = copy_stream(unfiltered, arena, out);
	}
	com_release(filtered);
	filtered = NULL;
	com_release(unfiltered);
	unfiltered = NULL;
	com_release(factory);
	factory = NULL;
	return status;
}

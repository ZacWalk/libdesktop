// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the image service on Windows, through Windows Imaging Component and COM's C interfaces: decoding under the
// shared limits, reductions and EXIF orientation, the probes, the extensions WIC decodes, the PNG encoder's opaque
// pictures, and the OLE metafile previews of compound documents. Each call initialises COM for its own thread, so any
// thread may call it. It is fenced: it calls the system.

#define COBJMACROS
#include "pf_image_internal.h"
#include "pf_internal.h"
#include "win_internal.h"

#include <objbase.h>
#include <ole2.h>
#include <oleauto.h>
#include <propidl.h>
#include <wincodec.h>
#include <wctype.h>

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* A placeable metafile's first four bytes, little-endian. */
static const uint32_t ALDUS_SIGNATURE = 0x9ac6cdd7u;

enum
{
	EXTENSION_CAP = 256,
	COMPOUND_EXTENT = 2000,
	ALDUS_HEADER_SIZE = 22,
	PACKED_META_HEADER_SIZE = 8
};

/* COM for a call: initialised for its thread, and left again only where it was joined here. */
static HRESULT com_enter(void)
{
	return CoInitializeEx(NULL, COINIT_MULTITHREADED);
}

static bool com_ready(HRESULT hr)
{
	return hr == S_OK || hr == S_FALSE || hr == RPC_E_CHANGED_MODE;
}

static void com_leave(HRESULT hr)
{
	if (hr == S_OK || hr == S_FALSE)
	{
		CoUninitialize();
	}
}

static void release_object(void* object)
{
	if (object != NULL)
	{
		(void)IUnknown_Release((IUnknown*)object);
	}
}

static void com_failed(pf_image_load* ld, HRESULT hr)
{
	char text[128];
	(void)snprintf(text, sizeof text, "COM initialization failed (0x%08" PRIx32 ").", (uint32_t)hr);
	pf_image_load_fail(ld, PF_IMAGE_UNAVAILABLE, dd_string_cstr(text));
}

static IWICImagingFactory* make_factory(void)
{
	IWICImagingFactory* factory = NULL;
	if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
	                            (void**)&factory)))
	{
		return NULL;
	}
	return factory;
}

static bool is_separator(wchar_t c)
{
	return c == L'\\' || c == L'/';
}

static bool has_prefix(const wchar_t* text, const wchar_t* prefix)
{
	return wcsncmp(text, prefix, wcslen(prefix)) == 0;
}

static wchar_t* wide_buffer(dd_arena* arena, size_t units)
{
	return dd_arena_array(arena, units, sizeof(wchar_t), _Alignof(wchar_t));
}

/* Where each part of a name begins in its normal form, as normal_name finds them. */
typedef struct part_starts
{
	size_t* p;
	size_t len;
} part_starts;

/* The lexically normal form of an absolute name: separators made backslashes, "." and empty parts dropped, ".." taken
   against the parts before it, and no separator left at the end unless the name is a root's. room holds the name's
   units and two more, starts one more than its units; the length is returned. */
static size_t normal_name(const win_wide name, const win_wide_slice room, const part_starts starts_room)
{
	LD_CHECK(room.len >= name.len + 2 && starts_room.len >= name.len + 1);
	const wchar_t* const in = name.p;
	const size_t n = name.len;
	wchar_t* const out = room.p;
	size_t* const starts = starts_room.p;
	size_t len = 0;
	size_t i = 0;
	size_t count = 0;
	bool drive = false;
	bool unc = false;

	if (n >= 2 && is_separator(in[0]) && is_separator(in[1]))
	{
		unc = true;
		out[len++] = L'\\';
		out[len++] = L'\\';
		i = 2;
		while (i < n && !is_separator(in[i]))
		{
			out[len++] = in[i++];
		}
		if (i < n)
		{
			out[len++] = L'\\';
		}
		while (i < n && !is_separator(in[i]) && i < n)
		{
			out[len++] = in[i++];
		}
	}
	else if (n >= 2 && in[1] == L':')
	{
		drive = true;
		out[len++] = in[0];
		out[len++] = L':';
		i = 2;
	}
	else if (n >= 1 && is_separator(in[0]))
	{
		out[len++] = L'\\';
		i = 1;
	}

	while (i < n)
	{
		while (i < n && is_separator(in[i]))
		{
			++i;
		}
		const size_t begin = i;
		while (i < n && !is_separator(in[i]))
		{
			++i;
		}
		const size_t size = i - begin;
		if (size == 0 || (size == 1 && in[begin] == L'.'))
		{
			continue;
		}
		if (size == 2 && in[begin] == L'.' && in[begin + 1] == L'.')
		{
			if (count != 0)
			{
				len = starts[--count];
			}
			continue;
		}
		starts[count++] = len;
		if (len != 0 && out[len - 1] != L'\\')
		{
			out[len++] = L'\\';
		}
		for (size_t k = begin; k != i; ++k)
		{
			out[len++] = in[k];
		}
	}

	if (count == 0 && (drive || unc) && len != 0 && out[len - 1] != L'\\')
	{
		out[len++] = L'\\';
	}
	out[len] = 0;
	return len;
}

/* Whether a name is absolute, or rooted at a separator with no drive: the names that keep no folder of their own. */
static bool is_absolute_name(const win_wide name)
{
	if (name.len >= 3 && name.p[1] == L':' && is_separator(name.p[2]))
	{
		return true;
	}
	if (name.len >= 2 && is_separator(name.p[0]) && is_separator(name.p[1]))
	{
		return true;
	}
	return name.len >= 1 && is_separator(name.p[0]);
}

/* The name WIC is given for a literal file name: absolute, lexically normal and under the \\?\ prefix, so that Win32
   keeps the trailing dots and spaces a name ends with. Null where the name has no full form. */
static const wchar_t* literal_name(dd_arena* arena, const wchar_t* name)
{
	if (has_prefix(name, L"\\\\?\\") || has_prefix(name, L"\\\\.\\"))
	{
		return name;
	}

	const size_t length = wcslen(name);
	const wchar_t* absolute = NULL;
	size_t absolute_length = 0;
	wchar_t* built = NULL;

	if (is_absolute_name((win_wide){name, length}))
	{
		absolute = name;
		absolute_length = length;
	}
	else if (length >= 2 && name[1] == L':')
	{
		/* A drive's own current folder, then the rest of the name under it. */
		const wchar_t drive[4] = {name[0], L':', L'.', 0};
		const DWORD folder_units = GetFullPathNameW(drive, 0, NULL, NULL);
		if (folder_units == 0)
		{
			return NULL;
		}
		wchar_t* folder = wide_buffer(arena, folder_units + 1);
		if (folder == NULL || GetFullPathNameW(drive, folder_units + 1, folder, NULL) == 0)
		{
			return NULL;
		}
		const size_t folder_length = wcslen(folder);
		const size_t rest = length - 2;
		const bool ends = folder_length != 0 && folder[folder_length - 1] == L'\\';
		built = wide_buffer(arena, folder_length + 1 + rest + 1);
		if (built == NULL)
		{
			return NULL;
		}
		memcpy(built, folder, folder_length * sizeof(wchar_t));
		size_t at = folder_length;
		if (!ends)
		{
			built[at++] = L'\\';
		}
		memcpy(built + at, name + 2, rest * sizeof(wchar_t));
		at += rest;
		built[at] = 0;
		absolute = built;
		absolute_length = at;
	}
	else
	{
		const DWORD folder_units = GetCurrentDirectoryW(0, NULL);
		if (folder_units == 0)
		{
			return NULL;
		}
		wchar_t* folder = wide_buffer(arena, folder_units + 1);
		if (folder == NULL || GetCurrentDirectoryW(folder_units + 1, folder) == 0)
		{
			return NULL;
		}
		const size_t folder_length = wcslen(folder);
		built = wide_buffer(arena, folder_length + 1 + length + 1);
		if (built == NULL)
		{
			return NULL;
		}
		memcpy(built, folder, folder_length * sizeof(wchar_t));
		size_t at = folder_length;
		built[at++] = L'\\';
		memcpy(built + at, name, length * sizeof(wchar_t));
		at += length;
		built[at] = 0;
		absolute = built;
		absolute_length = at;
	}

	wchar_t* normal = wide_buffer(arena, absolute_length + 2);
	size_t* starts = dd_arena_array(arena, absolute_length + 1, sizeof(size_t), _Alignof(size_t));
	if (normal == NULL || starts == NULL)
	{
		return NULL;
	}
	const size_t normal_length = normal_name((win_wide){absolute, absolute_length},
	                                         win_wide_slice_make(normal, absolute_length + 2),
	                                         (part_starts){starts, absolute_length + 1});

	const bool unc = normal_length >= 2 && normal[0] == L'\\' && normal[1] == L'\\';
	const wchar_t* prefix = unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
	const size_t prefix_length = wcslen(prefix);
	const size_t skip = unc ? 2 : 0;
	wchar_t* native = wide_buffer(arena, prefix_length + normal_length - skip + 1);
	if (native == NULL)
	{
		return NULL;
	}
	memcpy(native, prefix, prefix_length * sizeof(wchar_t));
	memcpy(native + prefix_length, normal + skip, (normal_length - skip) * sizeof(wchar_t));
	native[prefix_length + normal_length - skip] = 0;
	return native;
}

static HRESULT open_file_decoder(IWICImagingFactory* factory, dd_string path, bool literal, dd_arena* arena,
                                 IWICBitmapDecoder** decoder)
{
	*decoder = NULL;
	wchar_t* name = win_widen(arena, path);
	if (name == NULL)
	{
		return E_OUTOFMEMORY;
	}
	if (literal)
	{
		const wchar_t* native = literal_name(arena, name);
		if (native == NULL)
		{
			return E_INVALIDARG;
		}
		return IWICImagingFactory_CreateDecoderFromFilename(factory, native, NULL, GENERIC_READ,
		                                                    WICDecodeMetadataCacheOnDemand, decoder);
	}
	return IWICImagingFactory_CreateDecoderFromFilename(factory, name, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
	                                                    decoder);
}

static HRESULT open_memory_decoder(IWICImagingFactory* factory, dd_view_u8 bytes, IWICBitmapDecoder** decoder)
{
	*decoder = NULL;
	if (bytes.len > UINT32_MAX)
	{
		return E_INVALIDARG;
	}
	IWICStream* stream = NULL;
	HRESULT hr = IWICImagingFactory_CreateStream(factory, &stream);
	if (SUCCEEDED(hr))
	{
		hr = IWICStream_InitializeFromMemory(stream, (BYTE*)bytes.p, (DWORD)bytes.len);
	}
	if (SUCCEEDED(hr))
	{
		hr = IWICImagingFactory_CreateDecoderFromStream(factory, (IStream*)stream, NULL, WICDecodeMetadataCacheOnLoad,
		                                                decoder);
	}
	release_object(stream);
	return hr;
}

/* The orientation the frame's metadata gives, by the canonical property first, or 1 where none gives one. */
static uint16_t frame_orientation(IWICBitmapFrameDecode* frame)
{
	static const wchar_t* const queries[] = {L"System.Photo.Orientation", L"/app1/ifd/{ushort=274}",
	                                         L"/ifd/{ushort=274}"};
	IWICMetadataQueryReader* reader = NULL;
	if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &reader)))
	{
		return 1;
	}

	uint16_t found = 1;
	for (size_t i = 0; i != sizeof queries / sizeof queries[0]; ++i)
	{
		PROPVARIANT value;
		PropVariantInit(&value);
		const HRESULT hr = IWICMetadataQueryReader_GetMetadataByName(reader, queries[i], &value);
		uint32_t result = 0;
		if (SUCCEEDED(hr))
		{
			if (value.vt == VT_UI2)
			{
				result = value.uiVal;
			}
			else if (value.vt == VT_UI4)
			{
				result = value.ulVal;
			}
		}
		PropVariantClear(&value);
		if (result >= 1 && result <= 8)
		{
			found = (uint16_t)result;
			break;
		}
	}
	release_object(reader);
	return found;
}

static WICBitmapTransformOptions transform_of(uint16_t value)
{
	switch (value)
	{
	case 2: return WICBitmapTransformFlipHorizontal;
	case 3: return WICBitmapTransformRotate180;
	case 4: return WICBitmapTransformFlipVertical;
	case 5: return (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipVertical);
	case 6: return WICBitmapTransformRotate90;
	case 7: return (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
	case 8: return WICBitmapTransformRotate270;
	default: return WICBitmapTransformRotate0;
	}
}

/* The objects a frame's decode reads it through, released together. */
typedef struct frame_chain
{
	IWICBitmapFrameDecode* frame;
	IWICImagingFactory* factory;
	IWICBitmapScaler* scaler;
	IWICBitmapFlipRotator* rotator;
	IWICFormatConverter* converter;
} frame_chain;

/* The source the frame is read through: scaled to the target, turned upright by WIC where asked and converted to
   BGRA8. False, with the load failed, where WIC cannot make it. */
static bool chain_build(pf_image_load* ld, frame_chain* c, const uint16_t raw, const ld_size target, const bool scaled)
{
	c->factory = make_factory();
	if (c->factory == NULL)
	{
		pf_image_load_fail(ld, PF_IMAGE_UNAVAILABLE, dd_string_make(NULL, 0));
		return false;
	}

	IWICBitmapSource* source = (IWICBitmapSource*)c->frame;
	if (scaled)
	{
		if (FAILED(IWICImagingFactory_CreateBitmapScaler(c->factory, &c->scaler)) ||
		    FAILED(IWICBitmapScaler_Initialize(c->scaler, source, (UINT)target.width, (UINT)target.height,
		                                       WICBitmapInterpolationModeFant)))
		{
			pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
			return false;
		}
		source = (IWICBitmapSource*)c->scaler;
	}

	if (ld->options->apply_orientation && transform_of(raw) != WICBitmapTransformRotate0)
	{
		if (FAILED(IWICImagingFactory_CreateBitmapFlipRotator(c->factory, &c->rotator)) ||
		    FAILED(IWICBitmapFlipRotator_Initialize(c->rotator, source, transform_of(raw))))
		{
			pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
			return false;
		}
		source = (IWICBitmapSource*)c->rotator;
	}

	if (FAILED(IWICImagingFactory_CreateFormatConverter(c->factory, &c->converter)) ||
	    FAILED(IWICFormatConverter_Initialize(c->converter, source, &GUID_WICPixelFormat32bppBGRA,
	                                          WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)))
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
		return false;
	}
	return true;
}

/* The converted frame copied into the block, once its size is held to the limits. */
static void chain_copy(pf_image_load* ld, IWICFormatConverter* converter, const uint64_t decoded_bytes)
{
	UINT width = 0;
	UINT height = 0;
	if (FAILED(IWICFormatConverter_GetSize(converter, &width, &height)) || width == 0 || height == 0)
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
		return;
	}
	if (width > UINT_MAX / 4 || (uint64_t)width * height * 4 > UINT_MAX)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, dd_string_make(NULL, 0));
		return;
	}
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, dd_string_make(NULL, 0));
		return;
	}
	if (pf_image_begin(ld, width, height) != DD_OK)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, dd_string_make(NULL, 0));
		return;
	}

	/* Decoded straight into the picture it is returned in, so the decode limits measure the one copy there is. */
	const HRESULT copied = IWICFormatConverter_CopyPixels(converter, NULL, ld->stride,
	                                                      (UINT)((uint64_t)ld->stride * height), ld->pixels);
	if (FAILED(copied))
	{
		pf_image_load_fail(ld, copied == E_OUTOFMEMORY ? PF_IMAGE_TOO_LARGE : PF_IMAGE_INVALID_DATA,
		                   dd_string_make(NULL, 0));
		return;
	}
	pf_image_progress(ld, (uint64_t)width * height * 4, decoded_bytes);
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, dd_string_make(NULL, 0));
	}
}

/* The frame decoded to the planned size, turned upright by WIC where asked, converted to BGRA8 and copied into the
   block. */
static void decode_frame(pf_image_load* ld, IWICBitmapDecoder* decoder)
{
	frame_chain c;
	memset(&c, 0, sizeof c);
	UINT source_width = 0;
	UINT source_height = 0;
	if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &c.frame)) && c.frame != NULL &&
	    SUCCEEDED(IWICBitmapFrameDecode_GetSize(c.frame, &source_width, &source_height)) && source_width != 0 &&
	    source_height != 0)
	{
		const uint16_t raw = frame_orientation(c.frame);
		ld_size target = {0, 0};
		uint64_t decoded_bytes = 0;
		if (pf_image_plan(ld, source_width, source_height, raw, &target, &decoded_bytes))
		{
			const bool scaled = target.width != (int32_t)source_width || target.height != (int32_t)source_height;
			if (chain_build(ld, &c, raw, target, scaled))
			{
				chain_copy(ld, c.converter, decoded_bytes);
			}
		}
	}
	release_object(c.converter);
	release_object(c.rotator);
	release_object(c.scaler);
	release_object(c.factory);
	release_object(c.frame);
}

/* The words the failures without their own text carry on Windows. */
static const pf_image_texts win_texts = {
	DD_STR("Windows Imaging Component is unavailable."),
	DD_STR("WIC could not decode the image data."),
	DD_STR("The image exceeds the configured source or decoded-memory limit."),
	DD_STR("WIC could not open the image."),
	DD_STR("Image decoding was cancelled."),
};

const pf_image_texts* pf_image_backend_texts(void)
{
	return &win_texts;
}

void pf_image_backend_decode_file(pf_image_load* ld, dd_string path)
{
	const HRESULT com = com_enter();
	if (!com_ready(com))
	{
		com_failed(ld, com);
		com_leave(com);
		return;
	}

	IWICImagingFactory* factory = make_factory();
	if (factory == NULL)
	{
		pf_image_load_fail(ld, PF_IMAGE_UNAVAILABLE, dd_string_make(NULL, 0));
		com_leave(com);
		return;
	}

	IWICBitmapDecoder* decoder = NULL;
	const HRESULT opened = open_file_decoder(factory, path, !ld->plain, ld->scratch, &decoder);
	if (FAILED(opened))
	{
		char text[128];
		(void)snprintf(text, sizeof text, "WIC could not open the image (0x%08" PRIx32 ").", (uint32_t)opened);
		pf_image_load_fail(ld, PF_IMAGE_IO_ERROR, dd_string_cstr(text));
	}
	else
	{
		decode_frame(ld, decoder);
	}

	release_object(decoder);
	release_object(factory);
	com_leave(com);
}

void pf_image_backend_decode_memory(pf_image_load* ld, dd_view_u8 data)
{
	const HRESULT com = com_enter();
	if (!com_ready(com))
	{
		com_failed(ld, com);
		com_leave(com);
		return;
	}

	if (data.len > UINT32_MAX)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, dd_string_make(NULL, 0));
	}
	else if (data.len == 0)
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
	}
	else
	{
		IWICImagingFactory* factory = make_factory();
		if (factory == NULL)
		{
			pf_image_load_fail(ld, PF_IMAGE_UNAVAILABLE, dd_string_make(NULL, 0));
		}
		else
		{
			IWICBitmapDecoder* decoder = NULL;
			if (FAILED(open_memory_decoder(factory, data, &decoder)))
			{
				pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_make(NULL, 0));
			}
			else
			{
				decode_frame(ld, decoder);
			}
			release_object(decoder);
		}
		release_object(factory);
	}
	com_leave(com);
}

static dd_status probe_decoder(IWICBitmapDecoder* decoder, pf_image_probe* out)
{
	UINT frames = 0;
	if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &frames)) || frames == 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	IWICBitmapFrameDecode* frame = NULL;
	UINT width = 0;
	UINT height = 0;
	GUID container = {0};
	if (FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) || frame == NULL ||
	    FAILED(IWICBitmapFrameDecode_GetSize(frame, &width, &height)) || width == 0 || height == 0 ||
	    width > PF_IMAGE_MAX_SIDE || height > PF_IMAGE_MAX_SIDE ||
	    FAILED(IWICBitmapDecoder_GetContainerFormat(decoder, &container)))
	{
		release_object(frame);
		return DD_INVALID_ARGUMENT;
	}

	memset(out, 0, sizeof *out);
	out->width = width;
	out->height = height;
	out->frame_count = frames;
	out->orientation = frame_orientation(frame);
	if (IsEqualGUID(&container, &GUID_ContainerFormatPng))
	{
		pf_image_probe_container(out, "png");
		out->has_alpha = true;
	}
	else if (IsEqualGUID(&container, &GUID_ContainerFormatJpeg))
	{
		pf_image_probe_container(out, "jpeg");
	}
	else if (IsEqualGUID(&container, &GUID_ContainerFormatGif))
	{
		pf_image_probe_container(out, "gif");
		out->has_alpha = true;
	}
	else if (IsEqualGUID(&container, &GUID_ContainerFormatBmp))
	{
		pf_image_probe_container(out, "bmp");
	}
	else if (IsEqualGUID(&container, &GUID_ContainerFormatTiff))
	{
		pf_image_probe_container(out, "tiff");
	}
	else if (IsEqualGUID(&container, &GUID_ContainerFormatIco))
	{
		pf_image_probe_container(out, "ico");
		out->has_alpha = true;
	}
	else
	{
		pf_image_probe_container(out, "unknown");
	}
	release_object(frame);
	return DD_OK;
}

dd_status pf_image_backend_probe_file(dd_string path, pf_image_probe* out)
{
	const HRESULT com = com_enter();
	dd_status status = DD_UNSUPPORTED;
	if (com_ready(com))
	{
		IWICImagingFactory* factory = make_factory();
		if (factory != NULL)
		{
			/* A probe may run on any thread, which never takes from the run's allocator: the path's forms are made on
			   the stack. */
			uint8_t storage[32 * 1024];
			dd_arena scratch;
			dd_arena_init(&scratch, dd_slice_u8_make(storage, sizeof storage));
			IWICBitmapDecoder* decoder = NULL;
			if (FAILED(open_file_decoder(factory, path, true, &scratch, &decoder)))
			{
				status = DD_IO;
			}
			else
			{
				status = probe_decoder(decoder, out);
			}
			release_object(decoder);
			dd_arena_free(&scratch);
		}
		release_object(factory);
	}
	com_leave(com);
	return status;
}

dd_status pf_image_backend_probe_memory(dd_view_u8 data, pf_image_probe* out)
{
	if (data.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (data.len > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	const HRESULT com = com_enter();
	dd_status status = DD_UNSUPPORTED;
	if (com_ready(com))
	{
		IWICImagingFactory* factory = make_factory();
		if (factory != NULL)
		{
			IWICBitmapDecoder* decoder = NULL;
			if (FAILED(open_memory_decoder(factory, data, &decoder)))
			{
				status = DD_INVALID_ARGUMENT;
			}
			else
			{
				status = probe_decoder(decoder, out);
			}
			release_object(decoder);
		}
		release_object(factory);
	}
	com_leave(com);
	return status;
}

static bool string_less(dd_string a, dd_string b)
{
	const size_t common = a.len < b.len ? a.len : b.len;
	const int order = common == 0 ? 0 : memcmp(a.p, b.p, common);
	return order < 0 || (order == 0 && a.len < b.len);
}

/* The extensions a codec lists, as WIC has them: separated by commas or semicolons, without wildcards, white space or
   case, and a list's end is its first NUL. */
static size_t add_extensions(dd_arena* arena, const win_wide listed, const dd_slice_string out, size_t count)
{
	const wchar_t* const list = listed.p;
	size_t limit = 0;
	while (limit < listed.len && list[limit] != 0)
	{
		++limit;
	}

	size_t start = 0;
	while (start < limit && count < out.len)
	{
		size_t end = start;
		while (end < limit && list[end] != L',' && list[end] != L';')
		{
			++end;
		}

		wchar_t token[64];
		size_t kept = 0;
		for (size_t i = start; i != end && kept + 1 < sizeof token / sizeof token[0]; ++i)
		{
			const wchar_t c = list[i];
			if (c == L'*' || iswspace(c))
			{
				continue;
			}
			token[kept++] = (wchar_t)towlower(c);
		}
		token[kept] = 0;
		if (kept != 0)
		{
			const dd_string text = win_narrow(arena, (win_wide){token, kept});
			if (text.p != NULL)
			{
				out.p[count++] = text;
			}
		}

		if (end >= limit)
		{
			break;
		}
		start = end + 1;
	}
	return count;
}

/* The extensions WIC decodes, lower case and with their dot, sorted and without repeats. */
dd_status pf_image_backend_extensions(dd_arena* arena, dd_view_string* out)
{
	out->p = NULL;
	out->len = 0;
	const HRESULT com = com_enter();
	if (!com_ready(com))
	{
		com_leave(com);
		return DD_OK;
	}

	dd_string* list = dd_arena_array(arena, EXTENSION_CAP, sizeof(dd_string), _Alignof(dd_string));
	if (list == NULL)
	{
		com_leave(com);
		return DD_NO_MEMORY;
	}

	size_t count = 0;
	IWICImagingFactory* factory = make_factory();
	IEnumUnknown* enumerator = NULL;
	if (factory != NULL &&
	    SUCCEEDED(IWICImagingFactory_CreateComponentEnumerator(factory, WICDecoder, WICComponentEnumerateDefault,
	                                                           &enumerator)))
	{
		IUnknown* component = NULL;
		while (IEnumUnknown_Next(enumerator, 1, &component, NULL) == S_OK)
		{
			IWICBitmapCodecInfo* codec = NULL;
			if (SUCCEEDED(IUnknown_QueryInterface(component, &IID_IWICBitmapCodecInfo, (void**)&codec)) &&
			    codec != NULL)
			{
				UINT length = 0;
				if (SUCCEEDED(IWICBitmapCodecInfo_GetFileExtensions(codec, 0, NULL, &length)) && length > 1)
				{
					wchar_t* extensions = wide_buffer(arena, (size_t)length + 1);
					UINT written = 0;
					if (extensions != NULL &&
					    SUCCEEDED(IWICBitmapCodecInfo_GetFileExtensions(codec, length, extensions, &written)))
					{
						count = add_extensions(arena, (win_wide){extensions, (size_t)length},
						                       dd_slice_string_make(list, EXTENSION_CAP), count);
					}
				}
			}
			release_object(codec);
			release_object(component);
			component = NULL;
		}
	}
	release_object(enumerator);
	release_object(factory);
	com_leave(com);

	for (size_t i = 1; i < count; ++i)
	{
		const dd_string item = list[i];
		size_t j = i;
		while (j > 0 && string_less(item, list[j - 1]))
		{
			list[j] = list[j - 1];
			--j;
		}
		list[j] = item;
	}
	size_t unique = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (unique == 0 || !dd_string_eq(list[unique - 1], list[i]))
		{
			list[unique++] = list[i];
		}
	}

	out->p = list;
	out->len = unique;
	return DD_OK;
}

/* The picture as the PNG encoder writes it: a picture whose every pixel is opaque is written without alpha, as the
   encoder decides. */
dd_status pf_image_backend_encode(const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	const HRESULT com = com_enter();
	if (!com_ready(com))
	{
		char text[128];
		(void)snprintf(text, sizeof text, "COM initialization failed (0x%08" PRIx32 ").", (uint32_t)com);
		pf_log_note(dd_string_cstr("encode_png"), dd_string_cstr(text));
		com_leave(com);
		return DD_UNSUPPORTED;
	}

	const dd_status status = win_encode_png(image, arena, out);
	if (status != DD_OK)
	{
		pf_log_note(dd_string_cstr("encode_png"), dd_string_cstr("WIC could not encode the PNG"));
	}
	com_leave(com);
	return status;
}

/* ---- Compound-document previews: the OLE thumbnail's metafile, rendered ------------------------------------------ */

typedef enum metafile_kind
{
	METAFILE_WMF,
	METAFILE_ALDUS,
	METAFILE_EMF
} metafile_kind;

typedef struct metafile_source
{
	metafile_kind kind;
	const uint8_t* bytes;
	size_t size;
	int32_t logical_width;
	int32_t logical_height;
	uint32_t original_width;
	uint32_t original_height;
	int32_t render_width;
	int32_t render_height;
} metafile_source;

typedef struct dib_surface
{
	int32_t width;
	int32_t height;
	HDC dc;
	HBITMAP bitmap;
	HGDIOBJ old;
	uint32_t* pixels;
} dib_surface;

static uint32_t le32(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t* p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static bool mul_div_positive(int64_t value, int64_t multiplier, int64_t divisor, int64_t* result)
{
	if (value <= 0 || multiplier <= 0 || divisor <= 0)
	{
		return false;
	}
	if (value > INT64_MAX / multiplier)
	{
		return false;
	}
	const int64_t product = value * multiplier;
	if (product <= 0)
	{
		return false;
	}
	*result = product / divisor;
	if (product % divisor >= divisor / 2 + divisor % 2)
	{
		++*result;
	}
	return *result > 0;
}

static uint32_t clamp_source_dimension(int64_t value)
{
	if (value <= 0)
	{
		return 0;
	}
	return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static int32_t extent_for_render(uint32_t value)
{
	return (int32_t)(value < COMPOUND_EXTENT ? value : COMPOUND_EXTENT);
}

static bool describe_aldus(dd_view_u8 bytes, metafile_source* result)
{
	if (bytes.len < ALDUS_HEADER_SIZE + 1 || le32(bytes.p) != ALDUS_SIGNATURE)
	{
		return false;
	}
	const uint8_t* p = bytes.p;
	const int16_t left = (int16_t)le16(p + 6);
	const int16_t top = (int16_t)le16(p + 8);
	const int16_t right = (int16_t)le16(p + 10);
	const int16_t bottom = (int16_t)le16(p + 12);
	const uint16_t inch = le16(p + 14);
	if (inch == 0)
	{
		return false;
	}

	HDC screen = GetDC(NULL);
	if (screen == NULL)
	{
		return false;
	}
	const int horz_resolution = GetDeviceCaps(screen, HORZRES);
	const int horz_size = GetDeviceCaps(screen, HORZSIZE);
	const int vert_resolution = GetDeviceCaps(screen, VERTRES);
	const int vert_size = GetDeviceCaps(screen, VERTSIZE);
	ReleaseDC(NULL, screen);
	if (horz_resolution <= 0 || horz_size <= 0 || vert_resolution <= 0 || vert_size <= 0)
	{
		return false;
	}

	const int64_t width_units = (int64_t)right - left;
	const int64_t height_units = (int64_t)bottom - top;
	int64_t x_ext = 0;
	int64_t y_ext = 0;
	int64_t width = 0;
	int64_t height = 0;
	if (!mul_div_positive(width_units, 2540, inch, &x_ext) || !mul_div_positive(height_units, 2540, inch, &y_ext) ||
	    !mul_div_positive(x_ext, horz_resolution, (int64_t)horz_size * 100, &width) ||
	    !mul_div_positive(y_ext, vert_resolution, (int64_t)vert_size * 100, &height))
	{
		return false;
	}
	if (x_ext > INT32_MAX || y_ext > INT32_MAX)
	{
		return false;
	}

	result->kind = METAFILE_ALDUS;
	result->bytes = bytes.p + ALDUS_HEADER_SIZE;
	result->size = bytes.len - ALDUS_HEADER_SIZE;
	result->logical_width = (int32_t)x_ext;
	result->logical_height = (int32_t)y_ext;
	result->original_width = clamp_source_dimension(width);
	result->original_height = clamp_source_dimension(height);
	result->render_width = extent_for_render(result->original_width);
	result->render_height = extent_for_render(result->original_height);
	return result->original_width != 0 && result->original_height != 0 && result->render_width != 0 &&
	       result->render_height != 0;
}

static bool describe_emf(dd_view_u8 bytes, metafile_source* result)
{
	if (bytes.len < sizeof(ENHMETAHEADER) || bytes.len > UINT32_MAX)
	{
		return false;
	}
	ENHMETAHEADER header;
	memcpy(&header, bytes.p, sizeof header);
	if (header.dSignature != ENHMETA_SIGNATURE)
	{
		return false;
	}

	int64_t width = 640;
	int64_t height = 480;
	const int64_t frame_width = (int64_t)header.rclFrame.right - header.rclFrame.left;
	const int64_t frame_height = (int64_t)header.rclFrame.bottom - header.rclFrame.top;
	if (frame_width > 0 && frame_height > 0 && header.szlDevice.cx > 0 && header.szlDevice.cy > 0 &&
	    header.szlMillimeters.cx > 0 && header.szlMillimeters.cy > 0)
	{
		int64_t computed_width = 0;
		int64_t computed_height = 0;
		if (mul_div_positive(frame_width, header.szlDevice.cx, (int64_t)header.szlMillimeters.cx * 100,
		                     &computed_width))
		{
			width = computed_width;
		}
		if (mul_div_positive(frame_height, header.szlDevice.cy, (int64_t)header.szlMillimeters.cy * 100,
		                     &computed_height))
		{
			height = computed_height;
		}
	}

	result->kind = METAFILE_EMF;
	result->bytes = bytes.p;
	result->size = bytes.len;
	result->original_width = clamp_source_dimension(width);
	result->original_height = clamp_source_dimension(height);
	result->logical_width = extent_for_render(result->original_width);
	result->logical_height = extent_for_render(result->original_height);
	result->render_width = extent_for_render(result->original_width);
	result->render_height = extent_for_render(result->original_height);
	return result->original_width != 0 && result->original_height != 0;
}

static bool describe_metafile(dd_view_u8 bytes, metafile_source* result)
{
	if (describe_emf(bytes, result))
	{
		return true;
	}
	if (describe_aldus(bytes, result))
	{
		return true;
	}
	if (bytes.len == 0 || bytes.len > UINT32_MAX)
	{
		return false;
	}
	result->kind = METAFILE_WMF;
	result->bytes = bytes.p;
	result->size = bytes.len;
	result->logical_width = 640;
	result->logical_height = 480;
	result->original_width = 640;
	result->original_height = 480;
	result->render_width = 640;
	result->render_height = 480;
	return true;
}

static bool target_size(const metafile_source* source, const pf_image_options* options, int32_t* width, int32_t* height)
{
	*width = source->render_width;
	*height = source->render_height;
	if (options->target_width != 0 && options->target_height != 0)
	{
		const double original_width = source->original_width;
		const double original_height = source->original_height;
		if (options->thumbnail)
		{
			double scale = (double)options->target_width / original_width;
			const double by_height = (double)options->target_height / original_height;
			if (by_height < scale)
			{
				scale = by_height;
			}
			if (scale > 1.0)
			{
				scale = 1.0;
			}
			double fitted_width = original_width * scale;
			double fitted_height = original_height * scale;
			if (fitted_width > COMPOUND_EXTENT)
			{
				fitted_width = COMPOUND_EXTENT;
			}
			if (fitted_height > COMPOUND_EXTENT)
			{
				fitted_height = COMPOUND_EXTENT;
			}
			int32_t w = (int32_t)fitted_width;
			int32_t h = (int32_t)fitted_height;
			*width = w < 1 ? 1 : w;
			*height = h < 1 ? 1 : h;
		}
		else
		{
			double fit = (double)options->target_width / original_width;
			const double by_height = (double)options->target_height / original_height;
			if (by_height < fit)
			{
				fit = by_height;
			}
			const uint32_t divisor = fit <= .25 ? 4u : fit <= .5 ? 2u : 1u;
			*width = (int32_t)(((uint32_t)source->render_width + divisor - 1) / divisor);
			*height = (int32_t)(((uint32_t)source->render_height + divisor - 1) / divisor);
		}
	}
	return *width > 0 && *height > 0 &&
	       (uint64_t)*width * (uint64_t)*height <= (uint64_t)COMPOUND_EXTENT * COMPOUND_EXTENT;
}

static void dib_destroy(dib_surface* s)
{
	if (s->old != NULL)
	{
		(void)SelectObject(s->dc, s->old);
	}
	if (s->bitmap != NULL)
	{
		(void)DeleteObject(s->bitmap);
	}
	if (s->dc != NULL)
	{
		(void)DeleteDC(s->dc);
	}
	memset(s, 0, sizeof *s);
}

static bool dib_create(dib_surface* s, int32_t width, int32_t height)
{
	memset(s, 0, sizeof *s);
	if (width <= 0 || height <= 0 || (uint64_t)width * (uint64_t)height > (uint64_t)COMPOUND_EXTENT * COMPOUND_EXTENT)
	{
		return false;
	}
	s->width = width;
	s->height = height;
	s->dc = CreateCompatibleDC(NULL);
	if (s->dc == NULL)
	{
		return false;
	}

	BITMAPINFO info;
	memset(&info, 0, sizeof info);
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = NULL;
	s->bitmap = CreateDIBSection(s->dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
	if (s->bitmap == NULL || bits == NULL)
	{
		dib_destroy(s);
		return false;
	}
	s->pixels = bits;
	s->old = SelectObject(s->dc, s->bitmap);
	if (s->old == NULL || s->old == HGDI_ERROR)
	{
		s->old = NULL;
		dib_destroy(s);
		return false;
	}
	return true;
}

static void dib_fill_white(dib_surface* s)
{
	for (size_t i = 0; i != (size_t)s->width * (size_t)s->height; ++i)
	{
		s->pixels[i] = 0xffffffffu;
	}
}

static bool dib_play_wmf(dib_surface* s, HMETAFILE source, int32_t logical_width, int32_t logical_height)
{
	if (source == NULL || logical_width <= 0 || logical_height <= 0)
	{
		return false;
	}
	dib_fill_white(s);
	if (!SetMapMode(s->dc, MM_ANISOTROPIC) || !SetWindowExtEx(s->dc, logical_width, logical_height, NULL) ||
	    !SetViewportExtEx(s->dc, s->width, s->height, NULL) || !PlayMetaFile(s->dc, source))
	{
		return false;
	}
	return GdiFlush() != FALSE;
}

static bool dib_play_emf(dib_surface* s, HENHMETAFILE source)
{
	if (source == NULL)
	{
		return false;
	}
	dib_fill_white(s);
	const RECT rectangle = {0, 0, s->width, s->height};
	if (!PlayEnhMetaFile(s->dc, source, &rectangle))
	{
		return false;
	}
	return GdiFlush() != FALSE;
}

/* The metafile drawn into a surface of width by height, its pixels straight into out with the alpha set. */
static bool render_metafile(const metafile_source* source, int32_t width, int32_t height, uint32_t* out)
{
	if (source->size > UINT32_MAX)
	{
		return false;
	}
	dib_surface surface;
	if (!dib_create(&surface, width, height))
	{
		return false;
	}

	bool played = false;
	if (source->kind == METAFILE_EMF)
	{
		HENHMETAFILE emf = SetEnhMetaFileBits((UINT)source->size, source->bytes);
		played = emf != NULL && dib_play_emf(&surface, emf);
		if (emf != NULL)
		{
			(void)DeleteEnhMetaFile(emf);
		}
	}
	else
	{
		HMETAFILE wmf = SetMetaFileBitsEx((UINT)source->size, source->bytes);
		played = wmf != NULL && dib_play_wmf(&surface, wmf, source->logical_width, source->logical_height);
		if (wmf != NULL)
		{
			(void)DeleteMetaFile(wmf);
		}
	}

	if (played)
	{
		for (size_t i = 0; i != (size_t)width * (size_t)height; ++i)
		{
			out[i] = surface.pixels[i] | 0xff000000u;
		}
	}
	dib_destroy(&surface);
	return played;
}

static void hresult_failed(const win_chars why, const char* operation, HRESULT hr)
{
	(void)snprintf(why.p, why.len, "%s failed (0x%08" PRIx32 ").", operation, (uint32_t)hr);
}

/* The summary information of the compound document on the lock bytes. False, with why, where it has none. */
static bool open_summary(ILockBytes* lock_bytes, IStorage** storage, IPropertySetStorage** property_sets,
                         IPropertyStorage** properties, const win_chars why)
{
	HRESULT hr = StgOpenStorageOnILockBytes(lock_bytes, NULL, STGM_DIRECT | STGM_READ | STGM_SHARE_EXCLUSIVE, NULL, 0,
	                                        storage);
	if (FAILED(hr))
	{
		hresult_failed(why, "StgOpenStorageOnILockBytes", hr);
		return false;
	}
	hr = IStorage_QueryInterface(*storage, &IID_IPropertySetStorage, (void**)property_sets);
	if (FAILED(hr))
	{
		hresult_failed(why, "IStorage::QueryInterface", hr);
		return false;
	}
	hr = IPropertySetStorage_Open(*property_sets, &FMTID_SummaryInformation, STGM_READ | STGM_SHARE_EXCLUSIVE,
	                              properties);
	if (FAILED(hr))
	{
		hresult_failed(why, "IPropertySetStorage::Open", hr);
		return false;
	}
	return true;
}

/* The metafile of the summary information's thumbnail, copied into scratch. False, with why, where there is none. */
static bool read_thumbnail(IPropertyStorage* properties, dd_arena* scratch, dd_view_u8* metafile, const win_chars why)
{
	PROPSPEC spec;
	memset(&spec, 0, sizeof spec);
	spec.ulKind = PRSPEC_PROPID;
	spec.propid = PIDSI_THUMBNAIL;
	PROPVARIANT value;
	PropVariantInit(&value);
	bool found = false;
	const HRESULT hr = IPropertyStorage_ReadMultiple(properties, 1, &spec, &value);
	if (FAILED(hr))
	{
		hresult_failed(why, "IPropertyStorage::ReadMultiple", hr);
	}
	else if (value.vt != VT_CF || value.pclipdata == NULL ||
	         value.pclipdata->cbSize < sizeof(value.pclipdata->ulClipFmt))
	{
		(void)snprintf(why.p, why.len, "The compound document has no metafile thumbnail.");
	}
	else
	{
		const size_t clip_size = (size_t)(value.pclipdata->cbSize - sizeof(value.pclipdata->ulClipFmt));
		const size_t offset = PACKED_META_HEADER_SIZE + sizeof(uint32_t);
		if (value.pclipdata->pClipData == NULL || clip_size <= offset)
		{
			(void)snprintf(why.p, why.len, "The compound document thumbnail is incomplete.");
		}
		else
		{
			const dd_slice_u8 copy = dd_arena_bytes(scratch, clip_size - offset);
			if (copy.p != NULL)
			{
				memcpy(copy.p, value.pclipdata->pClipData + offset, clip_size - offset);
				metafile->p = copy.p;
				metafile->len = clip_size - offset;
				found = true;
			}
			else
			{
				(void)snprintf(why.p, why.len, "The compound document thumbnail could not be copied.");
			}
		}
	}
	PropVariantClear(&value);
	return found;
}

/* The compound document's metafile thumbnail, copied into scratch. False, with why, where the document does not give
   one. */
static bool extract_metafile(dd_arena* scratch, dd_view_u8 data, dd_view_u8* metafile, const win_chars why)
{
	if (data.len > INT_MAX)
	{
		(void)snprintf(why.p, why.len, "The compound document exceeds the input limit.");
		return false;
	}

	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, data.len);
	if (memory == NULL)
	{
		(void)snprintf(why.p, why.len, "The compound document input could not be allocated.");
		return false;
	}
	uint8_t* destination = (uint8_t*)GlobalLock(memory);
	if (destination == NULL)
	{
		(void)GlobalFree(memory);
		(void)snprintf(why.p, why.len, "The compound document input could not be locked.");
		return false;
	}
	memcpy(destination, data.p, data.len);
	GlobalUnlock(memory);

	ILockBytes* lock_bytes = NULL;
	const HRESULT hr = CreateILockBytesOnHGlobal(memory, TRUE, &lock_bytes);
	if (FAILED(hr))
	{
		(void)GlobalFree(memory);
		hresult_failed(why, "CreateILockBytesOnHGlobal", hr);
		return false;
	}
	/* The lock bytes own the memory from here, and free it when they are released. */
	IStorage* storage = NULL;
	IPropertySetStorage* property_sets = NULL;
	IPropertyStorage* properties = NULL;
	const bool found = open_summary(lock_bytes, &storage, &property_sets, &properties, why) &&
	                   read_thumbnail(properties, scratch, metafile, why);
	release_object(properties);
	release_object(property_sets);
	release_object(storage);
	release_object(lock_bytes);
	return found;
}

static void compound_decode(pf_image_load* ld, dd_view_u8 data)
{
	if (data.len == 0)
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA, dd_string_cstr("The compound document is empty."));
		return;
	}
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, dd_string_cstr("Compound preview decoding was cancelled."));
		return;
	}

	char why[256];
	dd_view_u8 metafile = {NULL, 0};
	if (!extract_metafile(ld->scratch, data, &metafile, win_chars_make(why, sizeof why)))
	{
		pf_image_load_fail(ld, data.len > INT_MAX ? PF_IMAGE_TOO_LARGE : PF_IMAGE_INVALID_DATA, dd_string_cstr(why));
		return;
	}

	metafile_source source;
	memset(&source, 0, sizeof source);
	if (!describe_metafile(metafile, &source))
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA,
		                   dd_string_cstr("The compound document thumbnail is not a valid metafile."));
		return;
	}
	const pf_image_options* options = ld->options;
	if (options->max_pixels != 0 && (uint64_t)source.original_width * source.original_height > options->max_pixels)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE,
		                   dd_string_cstr("The compound preview exceeds the source pixel limit."));
		return;
	}

	int32_t width = 0;
	int32_t height = 0;
	if (!target_size(&source, options, &width, &height))
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE,
		                   dd_string_cstr("The compound preview exceeds the configured extent."));
		return;
	}
	const uint64_t decoded_bytes = (uint64_t)width * (uint64_t)height * 4;
	if (options->max_decoded_bytes != 0 && decoded_bytes > options->max_decoded_bytes)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE,
		                   dd_string_cstr("The compound preview exceeds the decoded-memory limit."));
		return;
	}
	pf_image_progress(ld, 0, decoded_bytes);
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, dd_string_cstr("Compound preview decoding was cancelled."));
		return;
	}

	uint32_t* pixels = dd_arena_array(ld->scratch, (size_t)width * (size_t)height, sizeof(uint32_t),
	                                  _Alignof(uint32_t));
	if (pixels == NULL)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE,
		                   dd_string_cstr("The compound preview exceeds the decoded-memory limit."));
		return;
	}
	if (!render_metafile(&source, width, height, pixels))
	{
		pf_image_load_fail(ld, PF_IMAGE_INVALID_DATA,
		                   dd_string_cstr("The compound document thumbnail could not be rasterised."));
		return;
	}
	pf_image_progress(ld, decoded_bytes, decoded_bytes);
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, dd_string_cstr("Compound preview decoding was cancelled."));
		return;
	}

	ld->source_width = source.original_width;
	ld->source_height = source.original_height;
	ld->stored_orientation = 1;
	if (pf_image_begin(ld, (uint32_t)width, (uint32_t)height) != DD_OK)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE,
		                   dd_string_cstr("The compound preview exceeds the decoded-memory limit."));
		return;
	}
	for (int32_t y = 0; y < height; ++y)
	{
		memcpy(ld->pixels + (size_t)y * ld->stride, (const uint8_t*)(pixels + (size_t)y * (size_t)width),
		       (size_t)width * 4);
	}
}

void pf_image_backend_compound(pf_image_load* ld, dd_view_u8 data)
{
	const HRESULT com = com_enter();
	if (!com_ready(com))
	{
		com_failed(ld, com);
		com_leave(com);
		return;
	}
	compound_decode(ld, data);
	com_leave(com);
}

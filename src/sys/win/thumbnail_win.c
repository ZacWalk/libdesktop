// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the thumbnails Windows makes without a window. A picture is decoded by WIC, turned upright, scaled to fit the
// box and written as BGRA; a compound document's own thumbnail (its OLE summary information) is rasterised by GDI; and
// the shell's image factory is asked for any other file when the caller allows it. Every thumbnail is written into the
// caller's pixels, and nothing it makes is kept.

#include "files_win.h"

#include <objbase.h>
#include <propidl.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <limits.h>
#include <math.h>
#include <string.h>

// The largest thumbnail a compound document's thumbnail is rasterised at, per side and in pixels.
enum
{
	SYS_THUMB_RASTER_SIDE = 2000
};
static const uint64_t SYS_THUMB_RASTER_PIXELS = UINT64_C(4000000);
// The property the summary information stores its thumbnail under (PIDSI_THUMBNAIL).
enum
{
	SYS_THUMB_PIDSI_THUMBNAIL = 0x11
};

// The size a source of uw by uh pixels takes in a box of bw by bh: scaled to fit, never enlarged, each side at least
// one pixel.
static void sys_thumb_fit(uint32_t uw, uint32_t uh, uint32_t bw, uint32_t bh, uint32_t* tw, uint32_t* th)
{
	const double sx = (double)bw / (double)uw;
	const double sy = (double)bh / (double)uh;
	double scale = sx < sy ? sx : sy;
	if (scale > 1.0)
	{
		scale = 1.0;
	}
	*tw = (uint32_t)((double)uw * scale);
	*th = (uint32_t)((double)uh * scale);
	if (*tw < 1)
	{
		*tw = 1;
	}
	if (*th < 1)
	{
		*th = 1;
	}
}

// The orientation WIC's transform applies to bring a stored picture upright, as file_io's table does.
static WICBitmapTransformOptions sys_thumb_transform(uint32_t orientation)
{
	switch (orientation)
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

// Whether a WIC pixel format carries an alpha channel.
static bool sys_thumb_has_alpha(const WICPixelFormatGUID* format)
{
	return IsEqualGUID(format, &GUID_WICPixelFormat32bppBGRA) || IsEqualGUID(format, &GUID_WICPixelFormat32bppPBGRA) ||
	       IsEqualGUID(format, &GUID_WICPixelFormat32bppRGBA) || IsEqualGUID(format, &GUID_WICPixelFormat32bppPRGBA) ||
	       IsEqualGUID(format, &GUID_WICPixelFormat64bppRGBA) || IsEqualGUID(format, &GUID_WICPixelFormat64bppPRGBA);
}

// The EXIF orientation a decoded frame stores, 1 where it stores none.
static uint32_t sys_thumb_orientation(IWICBitmapFrameDecode* frame)
{
	IWICMetadataQueryReader* reader = NULL;
	uint32_t orientation = 1;
	if (SUCCEEDED(frame->lpVtbl->GetMetadataQueryReader(frame, &reader)))
	{
		PROPVARIANT value;
		PropVariantInit(&value);
		if (SUCCEEDED(reader->lpVtbl->GetMetadataByName(reader, L"System.Photo.Orientation", &value)) &&
		    value.vt == VT_UI2 && value.uiVal >= 1 && value.uiVal <= 8)
		{
			orientation = value.uiVal;
		}
		PropVariantClear(&value);
		reader->lpVtbl->Release(reader);
	}
	return orientation;
}

// What a cancel leaves: nothing made, so the description is cleared.
static void sys_thumb_cancelled(sys_thumbnail_info* info)
{
	memset(info, 0, sizeof *info);
	info->cancelled = true;
}

// The WIC objects a decode holds, each released by sys_thumb_wic once the decode is done.
typedef struct sys_thumb_wic_objects
{
	IWICImagingFactory* factory;
	IWICBitmapDecoder* decoder;
	IWICBitmapFrameDecode* frame;
	IWICFormatConverter* converter;
	IWICBitmapFlipRotator* flipper;
	IWICBitmapScaler* scaler;
} sys_thumb_wic_objects;

// The decode itself, its objects kept in o for the caller to release.
static dd_status sys_thumb_wic_decode(sys_thumb_wic_objects* o, const wchar_t* wide,
                                      const sys_thumbnail_options* options, const sys_cancel* cancel,
                                      dd_slice_u8 pixels, sys_thumbnail_info* info, bool* unsupported, dd_error* error)
{
	IWICBitmapSource* source;
	WICPixelFormatGUID format;
	UINT w = 0, h = 0;
	uint32_t uw, uh, tw, th, orientation;
	*unsupported = false;
	if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
	                            (void**)&o->factory)) ||
	    FAILED(o->factory->lpVtbl->CreateDecoderFromFilename(o->factory, wide, NULL, GENERIC_READ,
	                                                         WICDecodeMetadataCacheOnDemand, &o->decoder)) ||
	    FAILED(o->decoder->lpVtbl->GetFrame(o->decoder, 0, &o->frame)) ||
	    FAILED(o->frame->lpVtbl->GetSize(o->frame, &w, &h)) || w == 0 || h == 0)
	{
		*unsupported = true;
		return DD_OK;
	}
	if (options->max_source_pixels != 0 && (uint64_t)w * (uint64_t)h > options->max_source_pixels)
	{
		return dd_fail(error, DD_LIMIT, dd_string_cstr("The picture has more pixels than the limit allows."));
	}
	if (FAILED(o->frame->lpVtbl->GetPixelFormat(o->frame, &format)))
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The picture's pixel format could not be read."));
	}
	orientation = sys_thumb_orientation(o->frame);
	uw = orientation >= 5 ? (uint32_t)h : (uint32_t)w;
	uh = orientation >= 5 ? (uint32_t)w : (uint32_t)h;
	sys_thumb_fit(uw, uh, options->max_width, options->max_height, &tw, &th);
	info->width = tw;
	info->height = th;
	info->source_width = uw;
	info->source_height = uh;
	info->orientation = orientation;
	info->source = SYS_THUMBNAIL_IMAGE;
	info->has_alpha = sys_thumb_has_alpha(&format);
	if (tw > UINT_MAX / 4u || th > UINT_MAX / (tw * 4u))
	{
		return dd_fail(error, DD_TOO_LARGE, dd_string_cstr("The thumbnail exceeds WIC's pixel buffer limit."));
	}
	const UINT stride = tw * 4u;
	const UINT bytes = stride * th;
	if (bytes > pixels.len)
	{
		return dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The thumbnail's pixels do not fit the storage."));
	}
	if (sys_cancel_requested(cancel))
	{
		sys_thumb_cancelled(info);
		return DD_OK;
	}
	if (FAILED(o->factory->lpVtbl->CreateFormatConverter(o->factory, &o->converter)) ||
	    FAILED(o->converter->lpVtbl->Initialize(o->converter, (IWICBitmapSource*)o->frame,
	                                            &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0,
	                                            WICBitmapPaletteTypeCustom)))
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The picture's pixels could not be converted."));
	}
	source = (IWICBitmapSource*)o->converter;
	if (orientation != 1)
	{
		if (FAILED(o->factory->lpVtbl->CreateBitmapFlipRotator(o->factory, &o->flipper)) ||
		    FAILED(o->flipper->lpVtbl->Initialize(o->flipper, source, sys_thumb_transform(orientation))))
		{
			return dd_fail(error, DD_IO, dd_string_cstr("The picture could not be turned upright."));
		}
		source = (IWICBitmapSource*)o->flipper;
	}
	if (tw != uw || th != uh)
	{
		if (FAILED(o->factory->lpVtbl->CreateBitmapScaler(o->factory, &o->scaler)) ||
		    FAILED(o->scaler->lpVtbl->Initialize(o->scaler, source, tw, th, WICBitmapInterpolationModeFant)))
		{
			return dd_fail(error, DD_IO, dd_string_cstr("The picture could not be scaled."));
		}
		source = (IWICBitmapSource*)o->scaler;
	}
	if (FAILED(source->lpVtbl->CopyPixels(source, NULL, stride, bytes, pixels.p)))
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The thumbnail's pixels could not be read."));
	}
	return DD_OK;
}

// Decodes the file's first frame by WIC, upright and scaled to fit. unsupported is set where WIC does not read the file.
static dd_status sys_thumb_wic(const wchar_t* wide, const sys_thumbnail_options* options, const sys_cancel* cancel,
                               dd_slice_u8 pixels, sys_thumbnail_info* info, bool* unsupported, dd_error* error)
{
	sys_thumb_wic_objects o;
	dd_status status;
	memset(&o, 0, sizeof o);
	status = sys_thumb_wic_decode(&o, wide, options, cancel, pixels, info, unsupported, error);
	if (o.scaler != NULL)
	{
		o.scaler->lpVtbl->Release(o.scaler);
	}
	if (o.flipper != NULL)
	{
		o.flipper->lpVtbl->Release(o.flipper);
	}
	if (o.converter != NULL)
	{
		o.converter->lpVtbl->Release(o.converter);
	}
	if (o.frame != NULL)
	{
		o.frame->lpVtbl->Release(o.frame);
	}
	if (o.decoder != NULL)
	{
		o.decoder->lpVtbl->Release(o.decoder);
	}
	if (o.factory != NULL)
	{
		o.factory->lpVtbl->Release(o.factory);
	}
	return status;
}

// Whether the bytes at off begin an enhanced or a standard metafile, which is the metafile the summary's thumbnail holds.
static bool sys_thumb_is_metafile_at(const uint8_t* bytes, size_t len, size_t off, bool* enhanced)
{
	if (off + 44 <= len && bytes[off] == 1 && bytes[off + 1] == 0 && bytes[off + 2] == 0 && bytes[off + 3] == 0 &&
	    memcmp(bytes + off + 40, " EMF", 4) == 0)
	{
		*enhanced = true;
		return true;
	}
	*enhanced = false;
	if (off + 4 <= len && bytes[off] == 0xd7 && bytes[off + 1] == 0xcd && bytes[off + 2] == 0xc6 &&
	    bytes[off + 3] == 0x9a)
	{
		return true;
	}
	return off + 4 <= len && (bytes[off] == 1 || bytes[off] == 2) && bytes[off + 1] == 0 && bytes[off + 2] == 9 &&
	       bytes[off + 3] == 0;
}

// Rasterises a metafile into the pixels, fitted to the box. Standard metafiles without a size are drawn at 640 by 480;
// the result is opaque.
static dd_status sys_thumb_raster(const uint8_t* bytes, size_t len, bool enhanced, const sys_thumbnail_options* options,
                                  const sys_cancel* cancel, dd_slice_u8 pixels, sys_thumbnail_info* info,
                                  bool* unsupported, dd_error* error)
{
	HENHMETAFILE metafile;
	ENHMETAHEADER header;
	int64_t sw, sh;
	uint32_t tw, th;
	double shrink = 1.0;
	HDC screen, memory;
	BITMAPINFO bmi;
	void* bits = NULL;
	HBITMAP dib;
	HGDIOBJ previous;
	RECT rect;
	dd_status status = DD_OK;
	*unsupported = false;
	if (enhanced)
	{
		metafile = SetEnhMetaFileBits((UINT)len, bytes);
	}
	else
	{
		METAFILEPICT picture;
		picture.mm = MM_ANISOTROPIC;
		picture.xExt = 16933;
		picture.yExt = 12700;
		picture.hMF = NULL;
		metafile = SetWinMetaFileBits((UINT)len, bytes, NULL, &picture);
	}
	if (metafile == NULL)
	{
		*unsupported = true;
		return DD_OK;
	}
	memset(&header, 0, sizeof header);
	if (GetEnhMetaFileHeader(metafile, sizeof header, &header) == 0)
	{
		DeleteEnhMetaFile(metafile);
		return dd_fail(error, DD_IO, dd_string_cstr("The compound document's thumbnail header could not be read."));
	}
	sw = ((int64_t)header.rclFrame.right - header.rclFrame.left) * 96 / 2540;
	sh = ((int64_t)header.rclFrame.bottom - header.rclFrame.top) * 96 / 2540;
	if (sw <= 0 || sh <= 0)
	{
		sw = 640;
		sh = 480;
	}
	if (options->max_source_pixels != 0 && (uint64_t)sw * (uint64_t)sh > options->max_source_pixels)
	{
		(void)dd_fail(error, DD_LIMIT,
		              dd_string_cstr("The compound document's thumbnail has more pixels than the limit allows."));
		DeleteEnhMetaFile(metafile);
		return DD_LIMIT;
	}
	sys_thumb_fit((uint32_t)sw, (uint32_t)sh, options->max_width, options->max_height, &tw, &th);
	if (tw > SYS_THUMB_RASTER_SIDE || th > SYS_THUMB_RASTER_SIDE)
	{
		const double by_side = (double)SYS_THUMB_RASTER_SIDE / (tw > th ? tw : th);
		shrink = by_side;
	}
	if ((double)tw * (double)th > (double)SYS_THUMB_RASTER_PIXELS)
	{
		const double by_pixels = sqrt((double)SYS_THUMB_RASTER_PIXELS / ((double)tw * (double)th));
		if (by_pixels < shrink)
		{
			shrink = by_pixels;
		}
	}
	if (shrink < 1.0)
	{
		tw = (uint32_t)((double)tw * shrink);
		th = (uint32_t)((double)th * shrink);
		if (tw < 1)
		{
			tw = 1;
		}
		if (th < 1)
		{
			th = 1;
		}
	}
	if (sys_cancel_requested(cancel))
	{
		DeleteEnhMetaFile(metafile);
		sys_thumb_cancelled(info);
		return DD_OK;
	}
	info->width = tw;
	info->height = th;
	info->source_width = (uint32_t)sw;
	info->source_height = (uint32_t)sh;
	info->orientation = 1;
	info->source = SYS_THUMBNAIL_COMPOUND;
	info->has_alpha = false;
	if ((uint64_t)tw * th * 4 > pixels.len)
	{
		(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The thumbnail's pixels do not fit the storage."));
		DeleteEnhMetaFile(metafile);
		return DD_TOO_SMALL;
	}
	memset(&bmi, 0, sizeof bmi);
	bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
	bmi.bmiHeader.biWidth = (LONG)tw;
	bmi.bmiHeader.biHeight = -(LONG)th;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;
	screen = GetDC(NULL);
	memory = screen != NULL ? CreateCompatibleDC(screen) : NULL;
	dib = memory != NULL ? CreateDIBSection(memory, &bmi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
	if (dib == NULL || bits == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The thumbnail's bitmap could not be made."));
		status = DD_NO_MEMORY;
	}
	else
	{
		memset(bits, 0, (size_t)tw * th * 4);
		previous = SelectObject(memory, dib);
		rect.left = 0;
		rect.top = 0;
		rect.right = (LONG)tw;
		rect.bottom = (LONG)th;
		if (previous == NULL || previous == HGDI_ERROR || !PlayEnhMetaFile(memory, metafile, &rect) || !GdiFlush())
		{
			status = dd_fail(error, DD_IO, dd_string_cstr("The compound document's thumbnail could not be drawn."));
		}
		else
		{
			for (size_t i = 3; i < (size_t)tw * th * 4; i += 4)
			{
				((uint8_t*)bits)[i] = 255;
			}
			memcpy(pixels.p, bits, (size_t)tw * th * 4);
		}
		if (previous != NULL && previous != HGDI_ERROR)
		{
			SelectObject(memory, previous);
		}
	}
	if (memory != NULL)
	{
		DeleteDC(memory);
	}
	if (dib != NULL)
	{
		DeleteObject(dib);
	}
	if (screen != NULL)
	{
		ReleaseDC(NULL, screen);
	}
	DeleteEnhMetaFile(metafile);
	return status;
}

// Reads the thumbnail a compound document's summary information holds, and rasterises it.
static dd_status sys_thumb_storage(IStorage* storage, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                   dd_slice_u8 pixels, sys_thumbnail_info* info, bool* unsupported, dd_error* error)
{
	IPropertySetStorage* sets = NULL;
	IPropertyStorage* props = NULL;
	PROPSPEC spec;
	PROPVARIANT value;
	dd_status status = DD_OK;
	*unsupported = true;
	if (FAILED(storage->lpVtbl->QueryInterface(storage, &IID_IPropertySetStorage, (void**)&sets)))
	{
		return DD_OK;
	}
	if (SUCCEEDED(sets->lpVtbl->Open(sets, &FMTID_SummaryInformation, STGM_READ | STGM_SHARE_EXCLUSIVE, &props)))
	{
		PropVariantInit(&value);
		spec.ulKind = PRSPEC_PROPID;
		spec.propid = SYS_THUMB_PIDSI_THUMBNAIL;
		if (SUCCEEDED(props->lpVtbl->ReadMultiple(props, 1, &spec, &value)) && value.vt == VT_CF &&
		    value.pclipdata != NULL && value.pclipdata->pClipData != NULL && value.pclipdata->cbSize > sizeof(long))
		{
			const uint8_t* data = value.pclipdata->pClipData;
			const size_t len = value.pclipdata->cbSize - sizeof(long);
			size_t offsets[4] = {12, 8, 4, 0};
			for (size_t i = 0; i < 4 && *unsupported; ++i)
			{
				bool enhanced = false;
				if (offsets[i] < len && sys_thumb_is_metafile_at(data, len, offsets[i], &enhanced))
				{
					*unsupported = false;
					status = sys_thumb_raster(data + offsets[i], len - offsets[i], enhanced, options, cancel, pixels,
					                          info, unsupported, error);
				}
			}
		}
		PropVariantClear(&value);
		props->lpVtbl->Release(props);
	}
	sets->lpVtbl->Release(sets);
	return status;
}

// The shell's thumbnail for a file, through its image factory, converted from premultiplied to straight alpha.
static dd_status sys_thumb_shell(const wchar_t* plain, const sys_thumbnail_options* options, dd_slice_u8 pixels,
                                 sys_thumbnail_info* info, bool* unsupported, dd_error* error)
{
	IShellItem* item = NULL;
	IShellItemImageFactory* factory = NULL;
	HBITMAP bitmap = NULL;
	BITMAP header;
	SIZE size;
	BITMAPINFO bmi;
	HDC screen;
	dd_status status = DD_OK;
	uint32_t w, h;
	bool alpha = false;
	*unsupported = false;
	if (options->max_width > (uint32_t)LONG_MAX || options->max_height > (uint32_t)LONG_MAX)
	{
		return dd_fail(error, DD_TOO_LARGE, dd_string_cstr("The thumbnail box exceeds the shell's size limit."));
	}
	size.cx = (LONG)options->max_width;
	size.cy = (LONG)options->max_height;
	if (FAILED(SHCreateItemFromParsingName(plain, NULL, &IID_IShellItem, (void**)&item)) ||
	    FAILED(item->lpVtbl->QueryInterface(item, &IID_IShellItemImageFactory, (void**)&factory)) ||
	    FAILED(factory->lpVtbl->GetImage(factory, size, SIIGBF_THUMBNAILONLY, &bitmap)) || bitmap == NULL)
	{
		*unsupported = true;
	}
	else if (GetObjectW(bitmap, sizeof header, &header) != (int)sizeof header || header.bmWidth <= 0 ||
	         header.bmHeight == 0 || header.bmHeight == LONG_MIN)
	{
		*unsupported = true;
	}
	else
	{
		size_t bytes;
		w = (uint32_t)header.bmWidth;
		h = (uint32_t)(header.bmHeight < 0 ? -header.bmHeight : header.bmHeight);
		info->width = w;
		info->height = h;
		info->source_width = w;
		info->source_height = h;
		info->orientation = 1;
		info->source = SYS_THUMBNAIL_SHELL;
		if (!dd_mul_size(w, 4, &bytes) || !dd_mul_size(bytes, h, &bytes) || bytes > pixels.len)
		{
			(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The thumbnail's pixels do not fit the storage."));
			status = DD_TOO_SMALL;
		}
		else
		{
			memset(&bmi, 0, sizeof bmi);
			bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
			bmi.bmiHeader.biWidth = (LONG)w;
			bmi.bmiHeader.biHeight = -(LONG)h;
			bmi.bmiHeader.biPlanes = 1;
			bmi.bmiHeader.biBitCount = 32;
			bmi.bmiHeader.biCompression = BI_RGB;
			screen = GetDC(NULL);
			if (screen == NULL || GetDIBits(screen, bitmap, 0, h, pixels.p, &bmi, DIB_RGB_COLORS) != (int)h)
			{
				(void)dd_fail(error, DD_IO, dd_string_cstr("The shell's thumbnail could not be read."));
				status = DD_IO;
			}
			if (screen != NULL)
			{
				ReleaseDC(NULL, screen);
			}
			for (size_t i = 0; status == DD_OK && i < bytes; i += 4)
			{
				uint8_t* p = pixels.p + i;
				const uint8_t a = p[3];
				if (a == 255)
				{
					continue;
				}
				alpha = true;
				if (a == 0)
				{
					p[0] = p[1] = p[2] = 0;
					continue;
				}
				for (size_t c = 0; c < 3; ++c)
				{
					const uint32_t v = (uint32_t)p[c] * 255u / a;
					p[c] = (uint8_t)(v > 255 ? 255 : v);
				}
			}
			info->has_alpha = alpha;
		}
	}
	if (bitmap != NULL)
	{
		DeleteObject(bitmap);
	}
	if (factory != NULL)
	{
		factory->lpVtbl->Release(factory);
	}
	if (item != NULL)
	{
		item->lpVtbl->Release(item);
	}
	return status;
}

static dd_status sys_thumb_unsupported(dd_error* error)
{
	(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("No thumbnail provider makes a thumbnail of this file."));
	return DD_UNSUPPORTED;
}

dd_status sys_native_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                    dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	// WIC takes the long form of the path; the compound storage and the shell take the plain one, made from it after.
	sys_win_path converted;
	wchar_t* plain = NULL;
	bool unsupported = true;
	dd_status status;
	const HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	const bool started = SUCCEEDED(com);
	status = sys_win_path_make(path, &converted, error);
	if (status == DD_OK && GetFileAttributesW(converted.text) == INVALID_FILE_ATTRIBUTES)
	{
		status = dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file is not there."));
	}
	if (status == DD_OK)
	{
		status = sys_thumb_wic(converted.text, options, cancel, pixels, info, &unsupported, error);
		plain = sys_files_win_plain_of(&converted);
	}
	if (status == DD_OK && unsupported && !sys_cancel_requested(cancel))
	{
		IStorage* storage = NULL;
		if (SUCCEEDED(StgOpenStorage(plain, NULL, STGM_READ | STGM_SHARE_DENY_WRITE, NULL, 0, &storage)))
		{
			status = sys_thumb_storage(storage, options, cancel, pixels, info, &unsupported, error);
			storage->lpVtbl->Release(storage);
		}
	}
	if (status == DD_OK && unsupported && options->shell && !sys_cancel_requested(cancel))
	{
		status = sys_thumb_shell(plain, options, pixels, info, &unsupported, error);
	}
	if (status == DD_OK && unsupported && sys_cancel_requested(cancel))
	{
		sys_thumb_cancelled(info);
	}
	else if (status == DD_OK && unsupported)
	{
		status = sys_thumb_unsupported(error);
	}
	if (started)
	{
		CoUninitialize();
	}
	return status;
}

dd_status sys_native_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                        dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	HGLOBAL global;
	ILockBytes* bytes = NULL;
	IStorage* storage = NULL;
	bool unsupported = true;
	dd_status status = DD_OK;
	const HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	const bool started = SUCCEEDED(com);
	global = GlobalAlloc(GMEM_MOVEABLE, data.len != 0 ? data.len : 1);
	if (global == NULL)
	{
		if (started)
		{
			CoUninitialize();
		}
		(void)dd_fail(error, DD_NO_MEMORY,
		              dd_string_cstr("The compound document could not be copied: memory is short."));
		return DD_NO_MEMORY;
	}
	if (data.len != 0)
	{
		void* locked = GlobalLock(global);
		if (locked == NULL)
		{
			status = dd_fail(error, DD_IO, dd_string_cstr("The compound document's copy could not be locked."));
		}
		else
		{
			memcpy(locked, data.p, data.len);
			GlobalUnlock(global);
		}
	}
	if (status == DD_OK && FAILED(CreateILockBytesOnHGlobal(global, TRUE, &bytes)))
	{
		status = dd_fail(error, DD_IO, dd_string_cstr("The compound document's copy could not be opened."));
	}
	if (bytes != NULL)
	{
		if (SUCCEEDED(StgOpenStorageOnILockBytes(bytes, NULL, STGM_READ | STGM_SHARE_DENY_WRITE, NULL, 0, &storage)))
		{
			status = sys_thumb_storage(storage, options, cancel, pixels, info, &unsupported, error);
			storage->lpVtbl->Release(storage);
		}
		bytes->lpVtbl->Release(bytes);
	}
	else
	{
		GlobalFree(global);
	}
	if (started)
	{
		CoUninitialize();
	}
	if (status == DD_OK && unsupported)
	{
		return sys_thumb_unsupported(error);
	}
	return status;
}

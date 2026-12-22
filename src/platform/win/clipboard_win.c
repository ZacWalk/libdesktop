// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the clipboard on Windows: text, files with their cut or copy effect, pictures as PNG or as pixels (DIB and
// DIBV5, with alpha), and HTML, each put on it and read back through the system's own formats, and the listener that
// says another program changed it. What is read is packed where the caller's pack says, or copied into the caller's
// pixels, and what is set is built from the caller's data, so nothing refers to the system's memory afterwards. The
// formats are built here too for a drag's data object (drag_win.c). It is fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"

#include <inttypes.h>
#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <wincodec.h>

/* The most a picture may be, in a decode or a set: its sides and its pixels. A limit of the platform's own, not of a
   format. */
enum
{
	WIN_PICTURE_SIDE = 16384,
	WIN_PICTURE_PIXELS = 1 << 26,
	/* The bytes of CF_HTML's header, whose offsets are ten digits each. */
	WIN_HTML_HEADER = 105
};

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

/* ---- The system's formats, and the memory they carry ------------------------------------------------------------- */

void win_log_failure(const char* context, const char* what, DWORD error)
{
	sys_log* log = pf_log();
	if (log == NULL)
	{
		return;
	}
	char text[160];
	if (snprintf(text, sizeof text, "%s failed (error %" PRIu32 ")", what, (uint32_t)error) < 0)
	{
		return;
	}
	sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr(context), dd_string_cstr(text));
}

/* Another program may hold the clipboard open: a few short retries, never a wait longer than that. */
static bool open_clipboard(void)
{
	for (int attempt = 0; attempt < 5; ++attempt)
	{
		if (OpenClipboard(win.sink))
		{
			return true;
		}
		if (attempt != 4)
		{
			Sleep(2u << attempt);
		}
	}
	return false;
}

/* A movable block holding a copy of the bytes, for the clipboard or a data object to take. */
static HGLOBAL global_from(const dd_view_u8 data)
{
	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, data.len);
	if (memory == NULL)
	{
		return NULL;
	}
	void* locked = GlobalLock(memory);
	if (locked == NULL)
	{
		GlobalFree(memory);
		return NULL;
	}
	if (data.len != 0)
	{
		memcpy(locked, data.p, data.len);
	}
	GlobalUnlock(memory);
	return memory;
}

static UINT registered(const wchar_t* name)
{
	return RegisterClipboardFormatW(name);
}

UINT win_clip_format_id(const win_clip_kind kind)
{
	switch (kind)
	{
	case WIN_CLIP_TEXT: return CF_UNICODETEXT;
	case WIN_CLIP_FILES: return CF_HDROP;
	case WIN_CLIP_EFFECT: return registered(L"Preferred DropEffect");
	case WIN_CLIP_PNG: return registered(L"PNG");
	case WIN_CLIP_DIB: return CF_DIB;
	case WIN_CLIP_DIBV5: return CF_DIBV5;
	case WIN_CLIP_HTML: return registered(L"HTML Format");
	}
	return 0;
}

/* ---- Building the formats ---------------------------------------------------------------------------------------- */

/* A picture the formats can carry: pixels in BGRA or BGRX, rows that hold their width, and no turn the rows do not
   take. */
static bool picture_fits(const dd_image_view* image)
{
	if (image->pixels == NULL || image->width <= 0 || image->height <= 0)
	{
		return false;
	}
	if (image->width > WIN_PICTURE_SIDE || image->height > WIN_PICTURE_SIDE)
	{
		return false;
	}
	if ((int64_t)image->width * image->height > WIN_PICTURE_PIXELS)
	{
		return false;
	}
	if (image->format != DD_PIXEL_BGRA8 && image->format != DD_PIXEL_BGRX8)
	{
		return false;
	}
	if (image->orientation != DD_ORIENTATION_NONE && image->orientation != DD_ORIENTATION_TOP_LEFT)
	{
		return false;
	}
	return image->stride >= (ptrdiff_t)image->width * 4;
}

/* The picture's rows bottom-up, as a DIB's pixels are, at four bytes a pixel into out, which holds them all. */
static void picture_rows_bottom_up(const dd_image_view* image, uint8_t* out)
{
	const size_t row = (size_t)image->width * 4;
	for (int32_t y = 0; y < image->height; ++y)
	{
		const uint8_t* source = image->pixels + (ptrdiff_t)y * image->stride;
		uint8_t* target = out + (size_t)(image->height - 1 - y) * row;
		memcpy(target, source, row);
		if (image->format == DD_PIXEL_BGRX8)
		{
			for (int32_t x = 0; x < image->width; ++x)
			{
				target[(size_t)x * 4 + 3] = 0xFF;
			}
		}
	}
}

/* The bytes of text: UTF-16 with its NUL, control characters other than tab and the line ends written as dots. */
dd_status win_encode_text(const dd_string text, dd_arena* arena, dd_view_u8* out)
{
	uint8_t* safe = (uint8_t*)dd_arena_alloc_uninit(arena, text.len, 1);
	if (safe == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		safe[i] = (c < 32 && c != '\t' && c != '\n' && c != '\r') ? '.' : c;
	}
	const wchar_t* wide = win_widen(arena, dd_string_make(safe, text.len));
	if (wide == NULL)
	{
		return DD_NO_MEMORY;
	}
	out->p = (const uint8_t*)wide;
	out->len = (wcslen(wide) + 1) * sizeof(wchar_t);
	return DD_OK;
}

/* The bytes of a file list: a DROPFILES, each path as a NUL-terminated wide string, and an empty one to end the
   list. */
dd_status win_encode_hdrop(const dd_view_string files, dd_arena* arena, dd_view_u8* out)
{
	/* The list's own terminator is the last unit: each path is a NUL-terminated wide string, and the list ends with an
	   empty one. */
	size_t units = 1;
	for (size_t i = 0; i < files.len; ++i)
	{
		const dd_string path = files.p[i];
		if (path.len == 0)
		{
			continue;
		}
		const int count = MultiByteToWideChar(CP_UTF8, 0, (const char*)path.p, (int)path.len, NULL, 0);
		if (count <= 0)
		{
			return DD_IO;
		}
		units += (size_t)count + 1;
	}
	size_t bytes = 0;
	if (!dd_mul_size(units, sizeof(wchar_t), &bytes) || !dd_add_size(bytes, sizeof(DROPFILES), &bytes))
	{
		return DD_LIMIT;
	}
	uint8_t* memory = (uint8_t*)dd_arena_alloc(arena, bytes, sizeof(DWORD));
	wchar_t* text = (wchar_t*)dd_arena_array(arena, units, sizeof(wchar_t), _Alignof(wchar_t));
	if (memory == NULL || text == NULL)
	{
		return DD_NO_MEMORY;
	}
	/* The names are made as wide text of their own, then copied in after the header: the block is bytes. */
	size_t at = 0;
	for (size_t i = 0; i < files.len; ++i)
	{
		const dd_string path = files.p[i];
		if (path.len == 0)
		{
			continue;
		}
		/* Its own terminator and the list's are kept room for. */
		const int count = MultiByteToWideChar(CP_UTF8, 0, (const char*)path.p, (int)path.len, text + at,
		                                      (int)(units - at - 2));
		if (count <= 0)
		{
			return DD_IO;
		}
		at += (size_t)count;
		text[at++] = 0;
	}
	text[at++] = 0;
	DROPFILES drop;
	memset(&drop, 0, sizeof drop);
	drop.pFiles = sizeof(DROPFILES);
	drop.fWide = TRUE;
	memset(memory, 0, bytes);
	memcpy(memory, &drop, sizeof drop);
	memcpy(memory + sizeof(DROPFILES), text, at * sizeof(wchar_t));
	out->p = memory;
	out->len = bytes;
	return DD_OK;
}

/* The bytes of a drop effect: a DWORD, which a cut sets to a move. */
dd_status win_encode_effect(const bool move, dd_arena* arena, dd_view_u8* out)
{
	DWORD* effect = (DWORD*)dd_arena_alloc(arena, sizeof(DWORD), sizeof(DWORD));
	if (effect == NULL)
	{
		return DD_NO_MEMORY;
	}
	*effect = move ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
	out->p = (const uint8_t*)effect;
	out->len = sizeof(DWORD);
	return DD_OK;
}

/* The PNG a set carries: the caller's own bytes, or the picture encoded here. */
static dd_status png_bytes(const pf_clip_data* data, dd_arena* arena, dd_view_u8* out)
{
	if (data->png.len != 0)
	{
		out->p = data->png.p;
		out->len = data->png.len;
		return DD_OK;
	}
	return win_encode_png(&data->image, arena, out);
}

/* The bytes of a DIB or a DIBV5 of a picture that fits. */
static size_t dib_size(const dd_image_view* image, const bool v5)
{
	const size_t header = v5 ? sizeof(BITMAPV5HEADER) : sizeof(BITMAPINFOHEADER);
	return header + (size_t)image->width * (size_t)image->height * 4;
}

/* A DIB (a BITMAPINFOHEADER) or a DIBV5 (a BITMAPV5HEADER with the standard BGRA masks, alpha included) written into
   memory, which holds dib_size's bytes: the header, then the rows bottom-up at four bytes a pixel. */
static void dib_write(const dd_image_view* image, const bool v5, uint8_t* memory)
{
	const size_t pixels = (size_t)image->width * (size_t)image->height * 4;
	const size_t header = v5 ? sizeof(BITMAPV5HEADER) : sizeof(BITMAPINFOHEADER);
	if (v5)
	{
		BITMAPV5HEADER info;
		memset(&info, 0, sizeof info);
		info.bV5Size = sizeof info;
		info.bV5Width = image->width;
		info.bV5Height = image->height;
		info.bV5Planes = 1;
		info.bV5BitCount = 32;
		info.bV5Compression = BI_BITFIELDS;
		info.bV5SizeImage = (DWORD)pixels;
		info.bV5RedMask = 0x00FF0000u;
		info.bV5GreenMask = 0x0000FF00u;
		info.bV5BlueMask = 0x000000FFu;
		info.bV5AlphaMask = 0xFF000000u;
		info.bV5CSType = (LONG)LCS_sRGB;
		info.bV5Intent = LCS_GM_IMAGES;
		memcpy(memory, &info, sizeof info);
	}
	else
	{
		BITMAPINFOHEADER info;
		memset(&info, 0, sizeof info);
		info.biSize = sizeof info;
		info.biWidth = image->width;
		info.biHeight = image->height;
		info.biPlanes = 1;
		info.biBitCount = 32;
		info.biCompression = BI_RGB;
		info.biSizeImage = (DWORD)pixels;
		memcpy(memory, &info, sizeof info);
	}
	picture_rows_bottom_up(image, memory + header);
}

dd_status win_encode_dib(const dd_image_view* image, const bool v5, dd_arena* arena, dd_view_u8* out)
{
	if (!picture_fits(image))
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t size = dib_size(image, v5);
	uint8_t* memory = (uint8_t*)dd_arena_alloc_uninit(arena, size, 4);
	if (memory == NULL)
	{
		return DD_NO_MEMORY;
	}
	dib_write(image, v5, memory);
	out->p = memory;
	out->len = size;
	return DD_OK;
}

/* The bytes of CF_HTML: the header with the offsets of the fragment in the whole text, the fragment between the
   markers, and a NUL. The header's ten-digit numbers make it the same length whatever the offsets are. */
dd_status win_encode_html(const dd_string fragment, dd_arena* arena, dd_view_u8* out)
{
	static const char prefix[] = "<html><body>\r\n<!--StartFragment-->";
	static const char suffix[] = "<!--EndFragment-->\r\n</body></html>";
	const size_t start = WIN_HTML_HEADER + sizeof prefix - 1;
	const size_t end = start + fragment.len;
	const size_t total = end + sizeof suffix - 1;
	uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(arena, total + 1, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	char header[WIN_HTML_HEADER + 1];
	const int length = snprintf(header, sizeof header,
	                            "Version:0.9\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\nStartFragment:%010zu\r\n"
	                            "EndFragment:%010zu\r\n",
	                            (size_t)WIN_HTML_HEADER, total, start, end);
	if (length != WIN_HTML_HEADER)
	{
		return DD_LIMIT;
	}
	memcpy(text, header, WIN_HTML_HEADER);
	memcpy(text + WIN_HTML_HEADER, prefix, sizeof prefix - 1);
	if (fragment.len != 0)
	{
		memcpy(text + start, fragment.p, fragment.len);
	}
	memcpy(text + end, suffix, sizeof suffix - 1);
	text[total] = 0;
	out->p = text;
	out->len = total + 1;
	return DD_OK;
}

bool win_clip_has(const win_clip_kind kind, const pf_clip_data* data)
{
	switch (kind)
	{
	case WIN_CLIP_TEXT: return data->text.len != 0;
	case WIN_CLIP_FILES:
	case WIN_CLIP_EFFECT: return data->files.len != 0;
	case WIN_CLIP_PNG: return data->png.len != 0 || picture_fits(&data->image);
	case WIN_CLIP_DIB:
	case WIN_CLIP_DIBV5: return picture_fits(&data->image);
	case WIN_CLIP_HTML: return data->html.len != 0;
	}
	return false;
}

/* The bytes a kind of format is set with, built in arena. */
static dd_status encode_format(const win_clip_kind kind, const pf_clip_data* data, dd_arena* arena, dd_view_u8* out)
{
	switch (kind)
	{
	case WIN_CLIP_TEXT: return win_encode_text(data->text, arena, out);
	case WIN_CLIP_FILES: return win_encode_hdrop(data->files, arena, out);
	case WIN_CLIP_EFFECT: return win_encode_effect(data->move, arena, out);
	case WIN_CLIP_PNG: return png_bytes(data, arena, out);
	case WIN_CLIP_DIB: return win_encode_dib(&data->image, false, arena, out);
	case WIN_CLIP_DIBV5: return win_encode_dib(&data->image, true, arena, out);
	case WIN_CLIP_HTML: return win_encode_html(data->html, arena, out);
	}
	return DD_INVALID_ARGUMENT;
}

HGLOBAL win_clip_make(const win_clip_kind kind, const pf_clip_data* data, dd_arena* scratch)
{
	dd_view_u8 bytes = {NULL, 0};
	if (encode_format(kind, data, scratch, &bytes) != DD_OK)
	{
		return NULL;
	}
	return global_from(bytes);
}

/* ---- Reading the formats ----------------------------------------------------------------------------------------- */

/* The unit of a path list at i: a wide character, or a byte where the list is in the system's code page. */
static uint32_t unit_at(const dd_view_u8 region, const bool wide, const size_t i)
{
	if (!wide)
	{
		return region.p[i];
	}
	return (uint32_t)region.p[2 * i] | ((uint32_t)region.p[2 * i + 1] << 8);
}

/* The names of a list that is NUL-terminated, each of them, and ended by an empty one, as UTF-8 in arena. There is no
   limit to their count but the arena's: the list is as long as the sender's bytes, as when the platform writes one. */
static dd_status read_paths(const dd_view_u8 region, const bool wide, dd_arena* arena, dd_view_string* out)
{
	const size_t width = wide ? 2 : 1;
	const size_t units = region.len / width;
	size_t count = 0;
	size_t at = 0;
	for (;;)
	{
		size_t end = at;
		while (end < units && unit_at(region, wide, end) != 0)
		{
			++end;
		}
		if (end >= units)
		{
			return DD_IO;
		}
		if (end == at)
		{
			break;
		}
		++count;
		at = end + 1;
	}
	dd_string* names = (dd_string*)dd_arena_array(arena, count, sizeof(dd_string), sizeof(dd_string));
	if (names == NULL && count != 0)
	{
		return DD_NO_MEMORY;
	}
	at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		size_t end = at;
		while (unit_at(region, wide, end) != 0)
		{
			++end;
		}
		const size_t length = end - at;
		if (wide)
		{
			/* The units are bytes of a block whose offsets the sender wrote: copied out, not read in place. */
			wchar_t* text = (wchar_t*)dd_arena_array(arena, length + 1, sizeof(wchar_t), _Alignof(wchar_t));
			if (text == NULL)
			{
				return DD_NO_MEMORY;
			}
			if (length != 0)
			{
				memcpy(text, region.p + at * 2, length * sizeof(wchar_t));
			}
			text[length] = 0;
			names[i] = win_narrow(arena, (win_wide){text, length});
		}
		else
		{
			const int wide_length = MultiByteToWideChar(CP_ACP, 0, (LPCSTR)(region.p + at), (int)length, NULL, 0);
			wchar_t* text = (wchar_t*)dd_arena_array(arena, (size_t)wide_length + 1, sizeof(wchar_t), sizeof(wchar_t));
			if (text == NULL)
			{
				return DD_NO_MEMORY;
			}
			if (wide_length > 0)
			{
				MultiByteToWideChar(CP_ACP, 0, (LPCSTR)(region.p + at), (int)length, text, wide_length);
			}
			names[i] = win_narrow(arena, (win_wide){text, (size_t)wide_length});
		}
		at = end + 1;
	}
	out->p = names;
	out->len = count;
	return DD_OK;
}

/* The paths of a file list read from its bytes: a DROPFILES, then the list where it says, copied into arena. */
dd_status win_decode_hdrop(dd_view_u8 data, dd_arena* arena, dd_view_string* out)
{
	const uint8_t* const bytes = data.p;
	const size_t size = data.len;
	if (bytes == NULL || size < sizeof(DROPFILES))
	{
		return DD_IO;
	}
	DROPFILES drop;
	memcpy(&drop, bytes, sizeof drop);
	const size_t first = drop.pFiles;
	if (first < sizeof(DROPFILES) || first > size)
	{
		return DD_IO;
	}
	return read_paths(ld_view_u8_from(data, first), drop.fWide != FALSE, arena, out);
}

dd_status win_hdrop_read(HGLOBAL memory, dd_arena* arena, dd_view_string* out)
{
	const size_t size = GlobalSize(memory);
	const uint8_t* bytes = (const uint8_t*)GlobalLock(memory);
	if (bytes == NULL)
	{
		return DD_IO;
	}
	const dd_status status = win_decode_hdrop(dd_view_u8_make(bytes, size), arena, out);
	GlobalUnlock(memory);
	return status;
}

/* The copy of the system's bytes of format into arena while the clipboard is already open. */
static dd_status clipboard_copy_open(const UINT format, dd_arena* arena, dd_view_u8* out)
{
	out->p = NULL;
	out->len = 0;
	if (format == 0)
	{
		return DD_NOT_FOUND;
	}
	dd_status status = DD_NOT_FOUND;
	HANDLE data = GetClipboardData(format);
	if (data != NULL)
	{
		const size_t size = GlobalSize(data);
		const uint8_t* bytes = (const uint8_t*)GlobalLock(data);
		if (bytes == NULL)
		{
			status = DD_IO;
		}
		else
		{
			uint8_t* copy = (uint8_t*)dd_arena_alloc_uninit(arena, size, 1);
			if (copy == NULL)
			{
				status = DD_NO_MEMORY;
			}
			else
			{
				if (size != 0)
				{
					memcpy(copy, bytes, size);
				}
				out->p = copy;
				out->len = size;
				status = DD_OK;
			}
			GlobalUnlock(data);
		}
	}
	return status;
}

/* The copy of the system's bytes of format into arena; DD_NOT_FOUND where the clipboard does not hold it. */
static dd_status clipboard_copy(const UINT format, dd_arena* arena, dd_view_u8* out)
{
	if (format == 0 || !IsClipboardFormatAvailable(format))
	{
		return DD_NOT_FOUND;
	}
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	const dd_status status = clipboard_copy_open(format, arena, out);
	CloseClipboard();
	return status;
}

/* The length of the PNG file at the start of bytes, through its IEND chunk: the clipboard's memory can run past the
   file. Zero where the bytes are not a PNG file's. */
size_t win_png_length(dd_view_u8 data)
{
	const uint8_t* const bytes = data.p;
	const size_t size = data.len;
	static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	if (size < sizeof signature || memcmp(bytes, signature, sizeof signature) != 0)
	{
		return 0;
	}
	size_t at = sizeof signature;
	while (size - at >= 12)
	{
		const size_t length = ((size_t)bytes[at] << 24) | ((size_t)bytes[at + 1] << 16) | ((size_t)bytes[at + 2] << 8) |
		                      (size_t)bytes[at + 3];
		if (length > size - at - 12)
		{
			return 0;
		}
		const bool end = memcmp(bytes + at + 4, "IEND", 4) == 0;
		at += 12 + length;
		if (end)
		{
			return at;
		}
	}
	return 0;
}

static uint32_t read_le32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const uint8_t* p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* Whether a drop effect's DWORD, at the start of bytes, is a move: a cut's files are moved where they are pasted. */
bool win_decode_effect_is_move(dd_view_u8 data)
{
	const uint8_t* const bytes = data.p;
	const size_t size = data.len;
	return bytes != NULL && size >= sizeof(DWORD) && read_le32(bytes) == DROPEFFECT_MOVE;
}

/* Top-down BGRA8 pixels of a size, in arena. */
static dd_status slice_alloc(dd_arena* arena, int32_t width, int32_t height, dd_image_slice* out)
{
	size_t stride = 0;
	size_t size = 0;
	if (!dd_image_layout(DD_PIXEL_BGRA8, width, height, &stride, &size))
	{
		return DD_LIMIT;
	}
	uint8_t* pixels = (uint8_t*)dd_arena_alloc_uninit(arena, size, 16);
	if (pixels == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(out, 0, sizeof *out);
	out->pixels = pixels;
	out->stride = (ptrdiff_t)stride;
	out->width = width;
	out->height = height;
	out->format = DD_PIXEL_BGRA8;
	return DD_OK;
}

static uint32_t read_be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool png_header_size(const dd_view_u8 data, ld_size* out)
{
	static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	if (data.p == NULL || data.len < 33 || memcmp(data.p, signature, sizeof signature) != 0)
	{
		return false;
	}
	if (read_be32(data.p + 8) != 13u || memcmp(data.p + 12, "IHDR", 4) != 0)
	{
		return false;
	}
	const uint32_t width = read_be32(data.p + 16);
	const uint32_t height = read_be32(data.p + 20);
	if (width == 0 || height == 0 || width > WIN_PICTURE_SIDE || height > WIN_PICTURE_SIDE ||
	    (uint64_t)width * height > WIN_PICTURE_PIXELS)
	{
		return false;
	}
	out->width = (int32_t)width;
	out->height = (int32_t)height;
	return true;
}

typedef struct dib_info
{
	int32_t width;
	int32_t height;
	uint16_t bits;
	size_t pixels_at;
	size_t stride;
	bool keep_alpha;
	bool bottom_up;
} dib_info;

static dd_status dib_parse_header(const dd_view_u8 data, dib_info* out)
{
	const uint8_t* const bytes = data.p;
	const size_t size = data.len;
	if (bytes == NULL || size < 40)
	{
		return DD_IO;
	}
	const uint32_t header = read_le32(bytes);
	if (header < 40 || header > size)
	{
		return DD_IO;
	}
	const int32_t width = (int32_t)read_le32(bytes + 4);
	const int32_t height_signed = (int32_t)read_le32(bytes + 8);
	const uint16_t planes = read_le16(bytes + 12);
	const uint16_t bits = read_le16(bytes + 14);
	const uint32_t compression = read_le32(bytes + 16);
	if (planes != 1 || width <= 0 || height_signed == INT32_MIN || height_signed == 0)
	{
		return DD_IO;
	}
	const int32_t height = height_signed < 0 ? -height_signed : height_signed;
	if (width > WIN_PICTURE_SIDE || height > WIN_PICTURE_SIDE || (int64_t)width * height > WIN_PICTURE_PIXELS)
	{
		return DD_LIMIT;
	}
	if (bits != 32 && bits != 24)
	{
		return DD_UNSUPPORTED;
	}
	size_t at = header;
	uint32_t alpha = 0;
	bool standard = false;
	if (compression == BI_BITFIELDS)
	{
		if (bits != 32)
		{
			return DD_UNSUPPORTED;
		}
		if (header == 40)
		{
			if (size < 52)
			{
				return DD_IO;
			}
			standard = read_le32(bytes + 40) == 0x00FF0000u && read_le32(bytes + 44) == 0x0000FF00u &&
			           read_le32(bytes + 48) == 0x000000FFu;
			at = 52;
		}
		else
		{
			if (size < 56)
			{
				return DD_IO;
			}
			alpha = read_le32(bytes + 52);
			standard = read_le32(bytes + 40) == 0x00FF0000u && read_le32(bytes + 44) == 0x0000FF00u &&
			           read_le32(bytes + 48) == 0x000000FFu && alpha == 0xFF000000u;
		}
	}
	else if (compression != BI_RGB)
	{
		return DD_UNSUPPORTED;
	}
	const size_t stride = bits == 32 ? (size_t)width * 4 : (((size_t)width * 3) + 3) & ~(size_t)3;
	size_t pixels = 0;
	if (!dd_mul_size(stride, (size_t)height, &pixels) || at > size || pixels > size - at)
	{
		return DD_IO;
	}
	out->width = width;
	out->height = height;
	out->bits = bits;
	out->pixels_at = at;
	out->stride = stride;
	out->keep_alpha = bits == 32 && standard && compression == BI_BITFIELDS;
	out->bottom_up = height_signed > 0;
	return DD_OK;
}

/* A DIB - BITMAPINFOHEADER or a later header, at 24 or 32 bits a pixel - into arena as a top-down BGRA surface. A
   32-bit one with the standard BGRA masks keeps its alpha; any other is opaque, as a bitmap is. */
dd_status win_decode_dib(dd_view_u8 data, dd_arena* arena, dd_image_slice* out)
{
	dib_info info;
	const dd_status parsed = dib_parse_header(data, &info);
	if (parsed != DD_OK)
	{
		return parsed;
	}
	const dd_status made = slice_alloc(arena, info.width, info.height, out);
	if (made != DD_OK)
	{
		return made;
	}
	const uint8_t* const bytes = data.p;
	for (int32_t y = 0; y < info.height; ++y)
	{
		const uint8_t* source = bytes + info.pixels_at +
		                        (size_t)(info.bottom_up ? info.height - 1 - y : y) * info.stride;
		uint8_t* target = out->pixels + (ptrdiff_t)y * out->stride;
		for (int32_t x = 0; x < info.width; ++x)
		{
			const uint8_t* s = info.bits == 32 ? source + (size_t)x * 4 : source + (size_t)x * 3;
			uint8_t* t = target + (size_t)x * 4;
			t[0] = s[0];
			t[1] = s[1];
			t[2] = s[2];
			t[3] = info.keep_alpha ? s[3] : 0xFF;
		}
	}
	return DD_OK;
}

/* The objects that read a PNG through WIC, released together. */
typedef struct png_reader
{
	IWICImagingFactory* factory;
	IWICStream* stream;
	IWICBitmapDecoder* decoder;
	IWICBitmapFrameDecode* frame;
	IWICBitmapSource* source;
} png_reader;

/* The PNG's first frame through WIC, as BGRA: DD_UNSUPPORTED where WIC is not to be had, DD_IO where it cannot read
   the bytes. */
static dd_status reader_open(png_reader* r, const dd_view_u8 data)
{
	/* WIC's stream only reads the memory it is given, though its signature does not say so. */
	if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
	                            (void**)&r->factory)) ||
	    FAILED(IWICImagingFactory_CreateStream(r->factory, &r->stream)) ||
	    FAILED(IWICStream_InitializeFromMemory(r->stream, (BYTE*)data.p, (DWORD)data.len)))
	{
		return DD_UNSUPPORTED;
	}
	if (FAILED(IWICImagingFactory_CreateDecoderFromStream(r->factory, (IStream*)r->stream, NULL,
	                                                      WICDecodeMetadataCacheOnDemand, &r->decoder)) ||
	    FAILED(IWICBitmapDecoder_GetFrame(r->decoder, 0, &r->frame)) ||
	    FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource*)r->frame, &r->source)))
	{
		return DD_IO;
	}
	return DD_OK;
}

/* A PNG - its bytes through IEND - decoded by WIC into a top-down BGRA surface with straight alpha. */
dd_status win_decode_png(dd_view_u8 data, dd_arena* arena, dd_image_slice* out)
{
	if (data.len > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	png_reader r;
	memset(&r, 0, sizeof r);
	UINT width = 0;
	UINT height = 0;
	dd_status status = reader_open(&r, data);
	if (status == DD_OK && (FAILED(IWICBitmapSource_GetSize(r.source, &width, &height)) || width == 0 || height == 0))
	{
		status = DD_IO;
	}
	if (status == DD_OK &&
	    (width > WIN_PICTURE_SIDE || height > WIN_PICTURE_SIDE || (uint64_t)width * height > WIN_PICTURE_PIXELS))
	{
		status = DD_LIMIT;
	}
	if (status == DD_OK)
	{
		status = slice_alloc(arena, (int32_t)width, (int32_t)height, out);
	}
	if (status == DD_OK && FAILED(IWICBitmapSource_CopyPixels(r.source, NULL, (UINT)out->stride,
	                                                          (UINT)((size_t)out->stride * height), out->pixels)))
	{
		status = DD_IO;
	}
	com_release(r.source);
	com_release(r.frame);
	com_release(r.decoder);
	com_release(r.stream);
	com_release(r.factory);
	return status;
}

/* ---- The clipboard's text, files and pictures -------------------------------------------------------------------- */

/* The PF_CLIP_* bit a format carries, for the formats the platform offers; zero for any other, and for no format at
   all. */
uint32_t win_clip_bits(const UINT format)
{
	if (format == 0)
	{
		return 0;
	}
	if (format == CF_UNICODETEXT)
	{
		return PF_CLIP_TEXT;
	}
	if (format == CF_HDROP)
	{
		return PF_CLIP_FILES;
	}
	if (format == CF_DIB || format == CF_DIBV5)
	{
		return PF_CLIP_IMAGE;
	}
	if (format == win_clip_format_id(WIN_CLIP_PNG))
	{
		return PF_CLIP_PNG;
	}
	if (format == win_clip_format_id(WIN_CLIP_HTML))
	{
		return PF_CLIP_HTML;
	}
	return 0;
}

uint32_t pf_clipboard_formats(void)
{
	const UINT offered[] = {CF_UNICODETEXT,
	                        CF_HDROP,
	                        CF_DIB,
	                        CF_DIBV5,
	                        win_clip_format_id(WIN_CLIP_PNG),
	                        win_clip_format_id(WIN_CLIP_HTML)};
	uint32_t formats = 0;
	for (size_t i = 0; i < sizeof offered / sizeof offered[0]; ++i)
	{
		if (offered[i] != 0 && IsClipboardFormatAvailable(offered[i]))
		{
			formats |= win_clip_bits(offered[i]);
		}
	}
	return formats;
}

/* The clipboard's text as UTF-8, in arena. */
static dd_status clipboard_text(dd_arena* arena, dd_string* out)
{
	if (!IsClipboardFormatAvailable(CF_UNICODETEXT))
	{
		return DD_NOT_FOUND;
	}
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	dd_status status = DD_NOT_FOUND;
	HANDLE data = GetClipboardData(CF_UNICODETEXT);
	if (data != NULL)
	{
		const wchar_t* wide = (const wchar_t*)GlobalLock(data);
		if (wide != NULL)
		{
			const size_t units = wcsnlen(wide, GlobalSize(data) / sizeof(wchar_t));
			dd_string text = win_narrow(arena, (win_wide){wide, units});
			if (text.len == 0 && units != 0)
			{
				status = DD_NO_MEMORY;
			}
			else
			{
				*out = text;
				status = DD_OK;
			}
			GlobalUnlock(data);
		}
	}
	CloseClipboard();
	return status;
}

dd_status pf_clipboard_text(dd_pack* pack, const pf_text_block** out)
{
	dd_arena scratch;
	win_arena(&scratch, 64 * 1024);
	dd_string text = {NULL, 0};
	dd_status status = clipboard_text(&scratch, &text);
	if (status == DD_OK)
	{
		status = pf_text_pack(text, pack, out);
	}
	dd_arena_free(&scratch);
	return status;
}

dd_status pf_clipboard_files(dd_pack* pack, const pf_paths_block** out)
{
	if (!IsClipboardFormatAvailable(CF_HDROP))
	{
		return DD_NOT_FOUND;
	}
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	dd_arena scratch;
	win_arena(&scratch, 64 * 1024);
	dd_status status = DD_NOT_FOUND;
	bool move = false;
	dd_view_string files = {NULL, 0};
	HANDLE data = GetClipboardData(CF_HDROP);
	if (data != NULL)
	{
		status = win_hdrop_read((HGLOBAL)data, &scratch, &files);
		if (status == DD_OK && files.len == 0)
		{
			status = DD_NOT_FOUND;
		}
		if (status == DD_OK)
		{
			/* A cut says so in the drop effect the files carry: moved where they are pasted, rather than copied. */
			HANDLE effect = GetClipboardData(win_clip_format_id(WIN_CLIP_EFFECT));
			const uint8_t* value = effect != NULL ? (const uint8_t*)GlobalLock(effect) : NULL;
			if (value != NULL)
			{
				move = win_decode_effect_is_move(dd_view_u8_make(value, GlobalSize(effect)));
				GlobalUnlock(effect);
			}
		}
	}
	CloseClipboard();
	if (status == DD_OK)
	{
		status = pf_paths_pack(files, PF_PATHS_FILES, move ? (uint32_t)PF_PATHS_MOVE : 0u, 0,
		                       move ? (uint32_t)PF_DROP_MOVE : (uint32_t)PF_DROP_COPY, pack, out);
	}
	dd_arena_free(&scratch);
	return status;
}

/* The PNG the clipboard holds, through its IEND chunk, in arena. */
static dd_status clipboard_png(dd_arena* arena, dd_view_u8* out)
{
	dd_view_u8 bytes = {NULL, 0};
	const dd_status status = clipboard_copy(win_clip_format_id(WIN_CLIP_PNG), arena, &bytes);
	if (status != DD_OK)
	{
		return status;
	}
	const size_t length = win_png_length(bytes);
	if (length == 0)
	{
		return DD_NOT_FOUND;
	}
	out->p = bytes.p;
	out->len = length;
	return DD_OK;
}

dd_status pf_clipboard_png(dd_pack* pack, const pf_bytes_block** out)
{
	dd_arena scratch;
	win_arena(&scratch, 64 * 1024);
	dd_view_u8 bytes = {NULL, 0};
	dd_status status = clipboard_png(&scratch, &bytes);
	if (status == DD_OK)
	{
		status = pf_bytes_pack(bytes, pack, out);
	}
	dd_arena_free(&scratch);
	return status;
}

/* The clipboard's picture as pixels in arena: a PNG where it decodes, else a DIBV5 with its alpha, else a DIB, which is
   opaque. Opens the clipboard once and propagates DD_ACCESS_DENIED when another process holds it. */
static dd_status clipboard_picture(dd_arena* arena, dd_image_slice* out)
{
	const UINT png_fmt = win_clip_format_id(WIN_CLIP_PNG);
	const bool has_png = png_fmt != 0 && IsClipboardFormatAvailable(png_fmt);
	const bool has_dibv5 = IsClipboardFormatAvailable(CF_DIBV5) != 0;
	const bool has_dib = IsClipboardFormatAvailable(CF_DIB) != 0;
	if (!has_png && !has_dibv5 && !has_dib)
	{
		return DD_NOT_FOUND;
	}
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	dd_view_u8 png = {NULL, 0};
	dd_view_u8 dib = {NULL, 0};
	dd_status copy_status = DD_NOT_FOUND;
	if (has_png)
	{
		const dd_arena_mark mark = dd_arena_save(arena);
		dd_view_u8 raw = {NULL, 0};
		copy_status = clipboard_copy_open(png_fmt, arena, &raw);
		if (copy_status == DD_OK)
		{
			ld_size probe = {0, 0};
			const size_t length = win_png_length(raw);
			if (length != 0 && png_header_size(dd_view_u8_make(raw.p, length), &probe))
			{
				png = dd_view_u8_make(raw.p, length);
			}
			else
			{
				dd_arena_restore(arena, mark);
			}
		}
	}
	if (png.len == 0 && copy_status != DD_NO_MEMORY && has_dibv5)
	{
		const dd_arena_mark mark = dd_arena_save(arena);
		dd_view_u8 raw = {NULL, 0};
		copy_status = clipboard_copy_open(CF_DIBV5, arena, &raw);
		dib_info info;
		if (copy_status == DD_OK && dib_parse_header(raw, &info) == DD_OK)
		{
			dib = raw;
		}
		else if (copy_status == DD_OK)
		{
			dd_arena_restore(arena, mark);
		}
	}
	if (png.len == 0 && dib.len == 0 && copy_status != DD_NO_MEMORY && has_dib)
	{
		const dd_arena_mark mark = dd_arena_save(arena);
		dd_view_u8 raw = {NULL, 0};
		copy_status = clipboard_copy_open(CF_DIB, arena, &raw);
		dib_info info;
		if (copy_status == DD_OK && dib_parse_header(raw, &info) == DD_OK)
		{
			dib = raw;
		}
		else if (copy_status == DD_OK)
		{
			dd_arena_restore(arena, mark);
		}
	}
	CloseClipboard();

	if (copy_status == DD_NO_MEMORY)
	{
		return DD_NO_MEMORY;
	}
	if (png.len != 0 && win_decode_png(png, arena, out) == DD_OK)
	{
		return DD_OK;
	}
	if (dib.len != 0 && win_decode_dib(dib, arena, out) == DD_OK)
	{
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

static bool probe_dib_handle(HANDLE data, ld_size* out)
{
	if (data == NULL)
	{
		return false;
	}
	const size_t size = GlobalSize(data);
	const uint8_t* bytes = (const uint8_t*)GlobalLock(data);
	if (bytes == NULL)
	{
		return false;
	}
	dib_info info;
	const bool ok = dib_parse_header(dd_view_u8_make(bytes, size), &info) == DD_OK;
	GlobalUnlock(data);
	if (ok)
	{
		out->width = info.width;
		out->height = info.height;
	}
	return ok;
}

dd_status pf_clipboard_image_size(ld_size* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(out, 0, sizeof *out);
	const UINT png_fmt = win_clip_format_id(WIN_CLIP_PNG);
	const bool has_png = png_fmt != 0 && IsClipboardFormatAvailable(png_fmt);
	const bool has_dibv5 = IsClipboardFormatAvailable(CF_DIBV5) != 0;
	const bool has_dib = IsClipboardFormatAvailable(CF_DIB) != 0;
	if (!has_png && !has_dibv5 && !has_dib)
	{
		return DD_NOT_FOUND;
	}
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	dd_status status = DD_NOT_FOUND;
	if (has_png)
	{
		HANDLE data = GetClipboardData(png_fmt);
		if (data != NULL)
		{
			const size_t size = GlobalSize(data);
			const uint8_t* bytes = (const uint8_t*)GlobalLock(data);
			if (bytes != NULL)
			{
				const dd_view_u8 view = dd_view_u8_make(bytes, size);
				const size_t length = win_png_length(view);
				if (length != 0 && png_header_size(dd_view_u8_make(bytes, length), out))
				{
					status = DD_OK;
				}
				GlobalUnlock(data);
			}
		}
	}
	if (status != DD_OK && has_dibv5 && probe_dib_handle(GetClipboardData(CF_DIBV5), out))
	{
		status = DD_OK;
	}
	if (status != DD_OK && has_dib && probe_dib_handle(GetClipboardData(CF_DIB), out))
	{
		status = DD_OK;
	}
	CloseClipboard();
	return status;
}

dd_status pf_clipboard_image(dd_image_slice out)
{
	if (out.format != DD_PIXEL_BGRA8 || out.pixels == NULL || out.stride < (ptrdiff_t)out.width * 4)
	{
		return DD_INVALID_ARGUMENT;
	}
	dd_arena scratch;
	win_arena(&scratch, 1024 * 1024);
	dd_image_slice picture;
	memset(&picture, 0, sizeof picture);
	dd_status status = clipboard_picture(&scratch, &picture);
	if (status == DD_OK && (picture.width != out.width || picture.height != out.height))
	{
		status = DD_CHANGED;
	}
	if (status == DD_OK)
	{
		for (int32_t y = 0; y < out.height; ++y)
		{
			memcpy(out.pixels + (ptrdiff_t)y * out.stride, picture.pixels + (ptrdiff_t)y * picture.stride,
			       (size_t)out.width * 4);
		}
	}
	dd_arena_free(&scratch);
	return status;
}
/* The number that follows key in the header of an HTML clipboard text, within its first bytes. */
static bool html_offset(const dd_view_u8 text, const char* key, size_t* value)
{
	const size_t size = text.len;
	const size_t key_length = strlen(key);
	const size_t searched = size < 512 ? size : 512;
	for (size_t i = 0; i + key_length <= searched; ++i)
	{
		if (memcmp(text.p + i, key, key_length) != 0)
		{
			continue;
		}
		size_t at = i + key_length;
		while (at < size && text.p[at] == ' ')
		{
			++at;
		}
		size_t digits = 0;
		size_t number = 0;
		while (at < size && text.p[at] >= '0' && text.p[at] <= '9' && digits < 10)
		{
			number = number * 10 + (size_t)(text.p[at] - '0');
			++at;
			++digits;
		}
		if (digits == 0)
		{
			return false;
		}
		*value = number;
		return true;
	}
	return false;
}

/* The fragment of CF_HTML read from its bytes: the text between the StartFragment and EndFragment offsets its header
   gives, which points into the bytes. DD_NOT_FOUND where the header does not give them. */
dd_status win_decode_html(dd_view_u8 data, dd_string* out)
{
	const uint8_t* const bytes = data.p;
	const size_t size = data.len;
	size_t start = 0;
	size_t end = 0;
	if (bytes == NULL || !html_offset(data, "StartFragment:", &start) || !html_offset(data, "EndFragment:", &end) ||
	    start > end || end > size)
	{
		return DD_NOT_FOUND;
	}
	out->p = bytes + start;
	out->len = end - start;
	return DD_OK;
}

dd_status pf_clipboard_html(dd_pack* pack, const pf_text_block** out)
{
	dd_arena scratch;
	win_arena(&scratch, 64 * 1024);
	dd_view_u8 text = {NULL, 0};
	dd_string fragment = {NULL, 0};
	dd_status status = clipboard_copy(win_clip_format_id(WIN_CLIP_HTML), &scratch, &text);
	if (status == DD_OK)
	{
		status = win_decode_html(text, &fragment);
	}
	if (status == DD_OK)
	{
		status = pf_text_pack(fragment, pack, out);
	}
	dd_arena_free(&scratch);
	return status;
}

/* ---- Setting the clipboard, and the listener --------------------------------------------------------------------- */

/* The picture formats are rendered when a program asks for them (WM_RENDERFORMAT), not when they are set: a picture of
   64M pixels would otherwise be encoded three times over - two DIBs of 256 MB and a PNG taking seconds - on the loop's
   thread at every copy. What they are rendered from is a copy of the caller's pixels, held from the set until each
   has been rendered, another program empties the clipboard (WM_DESTROYCLIPBOARD), or the run ends, which renders
   whatever is still owed (WM_RENDERALLFORMATS) so that the clipboard outlives the program. */
typedef struct win_clip_hold
{
	uint8_t* block;
	size_t size;
	dd_image_view image;
	uint32_t pending; /* 1 << win_clip_kind, for each format still owed */
} win_clip_hold;

static win_clip_hold held;

/* A format owed rather than built: only the sink, as the clipboard's owner, can be asked to render one. */
static bool delayed_kind(const win_clip_kind kind, const pf_clip_data* data)
{
	return win.sink != NULL && pf_core_alloc() != NULL &&
	       (kind == WIN_CLIP_DIB || kind == WIN_CLIP_DIBV5 || (kind == WIN_CLIP_PNG && data->png.len == 0));
}

static void hold_release(win_clip_hold* hold)
{
	if (hold->block != NULL)
	{
		dd_free(pf_core_alloc(), hold->block, hold->size);
	}
	memset(hold, 0, sizeof *hold);
}

/* A copy of the picture's rows, top-down and tight, in memory the platform keeps. */
static bool hold_picture(const dd_image_view* image, win_clip_hold* out)
{
	memset(out, 0, sizeof *out);
	const size_t row = (size_t)image->width * 4;
	out->size = row * (size_t)image->height;
	out->block = (uint8_t*)dd_alloc(pf_core_alloc(), out->size);
	if (out->block == NULL)
	{
		out->size = 0;
		return false;
	}
	for (int32_t y = 0; y < image->height; ++y)
	{
		memcpy(out->block + (size_t)y * row, image->pixels + (ptrdiff_t)y * image->stride, row);
	}
	out->image = *image;
	out->image.pixels = out->block;
	out->image.stride = (ptrdiff_t)row;
	out->image.orientation = DD_ORIENTATION_NONE;
	return true;
}

/* One owed format, built from the held picture into memory for the clipboard to take. */
static HGLOBAL hold_render(const win_clip_hold* hold, const win_clip_kind kind)
{
	if (kind == WIN_CLIP_DIB || kind == WIN_CLIP_DIBV5)
	{
		const bool v5 = kind == WIN_CLIP_DIBV5;
		const size_t size = dib_size(&hold->image, v5);
		HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
		uint8_t* locked = memory != NULL ? (uint8_t*)GlobalLock(memory) : NULL;
		if (locked == NULL)
		{
			if (memory != NULL)
			{
				GlobalFree(memory);
			}
			return NULL;
		}
		dib_write(&hold->image, v5, locked);
		GlobalUnlock(memory);
		return memory;
	}
	if (kind == WIN_CLIP_PNG)
	{
		dd_arena scratch;
		win_arena(&scratch, 64 * 1024);
		dd_view_u8 bytes = {NULL, 0};
		HGLOBAL memory = win_encode_png(&hold->image, &scratch, &bytes) == DD_OK ? global_from(bytes) : NULL;
		dd_arena_free(&scratch);
		return memory;
	}
	return NULL;
}

/* WM_RENDERFORMAT: the clipboard is open, by whoever asked; the format is put on it, and the picture let go once
   nothing more is owed. */
static void render_one(const UINT format)
{
	for (int kind = 0; kind < WIN_CLIP_COUNT; ++kind)
	{
		const uint32_t bit = 1u << kind;
		if ((held.pending & bit) == 0 || win_clip_format_id((win_clip_kind)kind) != format)
		{
			continue;
		}
		held.pending &= ~bit;
		HGLOBAL memory = hold_render(&held, (win_clip_kind)kind);
		if (memory == NULL)
		{
			win_log_failure("WM_RENDERFORMAT", "rendering", ERROR_NOT_ENOUGH_MEMORY);
		}
		else if (SetClipboardData(format, memory) == NULL)
		{
			win_log_failure("WM_RENDERFORMAT", "SetClipboardData", GetLastError());
			GlobalFree(memory);
		}
		break;
	}
	if (held.pending == 0)
	{
		hold_release(&held);
	}
}

/* WM_RENDERALLFORMATS, or the run's end: every owed format is put on the clipboard while this program still owns it,
   so a paste after it has gone still finds them. */
static void render_all(void)
{
	if (held.pending != 0 && open_clipboard())
	{
		if (GetClipboardOwner() == win.sink)
		{
			for (int kind = 0; kind < WIN_CLIP_COUNT && held.pending != 0; ++kind)
			{
				if ((held.pending & (1u << kind)) != 0)
				{
					render_one(win_clip_format_id((win_clip_kind)kind));
				}
			}
		}
		(void)CloseClipboard();
	}
	hold_release(&held);
}

void* win_clipboard_test_render(const pf_clip_data* data, const win_clip_kind kind)
{
	win_clip_hold hold;
	if (!win_clip_has(kind, data) || !delayed_kind(kind, data) || !hold_picture(&data->image, &hold))
	{
		return NULL;
	}
	HGLOBAL memory = hold_render(&hold, kind);
	hold_release(&hold);
	return memory;
}

dd_status pf_clipboard_set(const pf_clip_data* data)
{
	if (data == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	dd_arena scratch;
	win_arena(&scratch, 64 * 1024);
	/* Each format not owed is built before the clipboard is opened, so that it is held for as short a time as may be. */
	HGLOBAL made[WIN_CLIP_COUNT];
	bool requested = false;
	bool ready = false;
	uint32_t delayed = 0;
	for (int kind = 0; kind < WIN_CLIP_COUNT; ++kind)
	{
		made[kind] = NULL;
		if (win_clip_has((win_clip_kind)kind, data))
		{
			requested = true;
			if (delayed_kind((win_clip_kind)kind, data))
			{
				delayed |= 1u << kind;
				continue;
			}
			made[kind] = win_clip_make((win_clip_kind)kind, data, &scratch);
			ready = ready || made[kind] != NULL;
		}
	}
	dd_arena_free(&scratch);
	win_clip_hold next;
	memset(&next, 0, sizeof next);
	if (delayed != 0 && hold_picture(&data->image, &next))
	{
		next.pending = delayed;
		ready = true;
	}
	if (requested && !ready)
	{
		return DD_IO;
	}
	dd_status status = DD_OK;
	const bool opened = open_clipboard();
	if (!opened)
	{
		status = DD_ACCESS_DENIED;
	}
	else if (!EmptyClipboard())
	{
		win_log_failure("pf_clipboard_set", "EmptyClipboard", GetLastError());
		status = DD_IO;
	}
	else
	{
		/* Emptied, the clipboard owes nothing more of the picture set before. */
		hold_release(&held);
	}
	const bool publish = status == DD_OK;
	if (publish && next.pending != 0)
	{
		held = next;
		memset(&next, 0, sizeof next);
		for (int kind = 0; kind < WIN_CLIP_COUNT; ++kind)
		{
			if ((held.pending & (1u << kind)) != 0 &&
			    SetClipboardData(win_clip_format_id((win_clip_kind)kind), NULL) == NULL)
			{
				win_log_failure("pf_clipboard_set", "SetClipboardData", GetLastError());
				held.pending &= ~(1u << kind);
				status = DD_IO;
			}
		}
		if (held.pending == 0)
		{
			hold_release(&held);
		}
	}
	hold_release(&next);
	for (int kind = 0; kind < WIN_CLIP_COUNT; ++kind)
	{
		if (made[kind] == NULL)
		{
			continue;
		}
		/* The clipboard owns the memory once it has taken it; refused, the memory is still ours. */
		if (!publish)
		{
			GlobalFree(made[kind]);
		}
		else if (SetClipboardData(win_clip_format_id((win_clip_kind)kind), made[kind]) == NULL)
		{
			win_log_failure("pf_clipboard_set", "SetClipboardData", GetLastError());
			GlobalFree(made[kind]);
			status = DD_IO;
		}
	}
	if (opened && !CloseClipboard())
	{
		win_log_failure("pf_clipboard_set", "CloseClipboard", GetLastError());
		status = DD_IO;
	}
	return status;
}

dd_status pf_clipboard_clear(void)
{
	if (!open_clipboard())
	{
		return DD_ACCESS_DENIED;
	}
	const bool emptied = EmptyClipboard() != 0;
	if (!emptied)
	{
		win_log_failure("pf_clipboard_clear", "EmptyClipboard", GetLastError());
	}
	if (!CloseClipboard())
	{
		win_log_failure("pf_clipboard_clear", "CloseClipboard", GetLastError());
		return DD_IO;
	}
	return emptied ? DD_OK : DD_IO;
}

/* AddClipboardFormatListener on the sink, which reports each change as WM_CLIPBOARDUPDATE. */
void win_clipboard_attach(HWND sink)
{
	if (!AddClipboardFormatListener(sink))
	{
		win_log_failure("win_clipboard_attach", "AddClipboardFormatListener", GetLastError());
	}
}

void win_clipboard_detach(HWND sink)
{
	(void)RemoveClipboardFormatListener(sink);
	/* The picture is rendered while the run's memory is still here, before the sink goes. */
	render_all();
}

bool win_clipboard_message(const UINT message, const WPARAM wparam, const LPARAM lparam, LRESULT* result)
{
	(void)lparam;
	switch (message)
	{
	case WM_RENDERFORMAT:
		render_one((UINT)wparam);
		*result = 0;
		return true;
	case WM_RENDERALLFORMATS:
		render_all();
		*result = 0;
		return true;
	case WM_DESTROYCLIPBOARD:
		hold_release(&held);
		*result = 0;
		return true;
	default: break;
	}
	if (message != WM_CLIPBOARDUPDATE)
	{
		return false;
	}
	*result = 0;
	/* The clipboard this program set is its own change, which a paste command already knows of. */
	if (GetClipboardOwner() != win.sink)
	{
		pf_event event;
		memset(&event, 0, sizeof event);
		event.kind = PF_EV_SYSTEM;
		event.value = PF_SYS_CLIPBOARD_CHANGED;
		win_report(NULL, &event);
	}
	return true;
}

uint32_t win_clipboard_caps(void)
{
	return PF_CAP_CLIPBOARD_FILES | PF_CAP_CLIPBOARD_IMAGES | PF_CAP_CLIPBOARD_HTML;
}

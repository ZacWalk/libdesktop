// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the clipboard's formats as bytes. Each encoder builds one format's memory in an arena, byte for byte as the
// clipboard holds it, and each decoder reads one back from memory. None of them calls the system, so the formats are
// tested on memory: the clipboard (clipboard_win.c) only puts the bytes on it and takes them off. C17 and C++, so that
// a test includes this header.

#ifndef LIBDESKTOP_PLATFORM_WIN_CLIPBOARD_FORMATS_H
#define LIBDESKTOP_PLATFORM_WIN_CLIPBOARD_FORMATS_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "dd.h"
#include "libdesktop/platform/clipboard.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The bytes of each format: text as UTF-16 with its NUL; files as DROPFILES, wide paths and a final empty one; a drop
   effect as a DWORD; HTML as its header and fragment, with a NUL; a DIB or a DIBV5 as its header and rows bottom-up.
   DD_INVALID_ARGUMENT where a picture does not fit the format, DD_IO where a path is not UTF-8, DD_NO_MEMORY where the
   arena is out. */
dd_status win_encode_text(dd_string text, dd_arena* arena, dd_view_u8* out);
dd_status win_encode_hdrop(dd_view_string files, dd_arena* arena, dd_view_u8* out);
dd_status win_encode_effect(bool move, dd_arena* arena, dd_view_u8* out);
dd_status win_encode_html(dd_string fragment, dd_arena* arena, dd_view_u8* out);
dd_status win_encode_dib(const dd_image_view* image, bool v5, dd_arena* arena, dd_view_u8* out);
/* A picture as the bytes of a PNG file, through WIC (png_win.c): what the agent's screenshots and the clipboard's PNG
   are made of. */
dd_status win_encode_png(const dd_image_view* image, dd_arena* arena, dd_view_u8* out);

/* The formats read back from their bytes. Each reads what the bytes say and nothing past them; DD_IO, DD_NOT_FOUND or
   DD_UNSUPPORTED where the bytes are not the format's, as each says. A file list, HTML fragment or effect points into
   the bytes; a picture is copied into arena. */
dd_status win_decode_hdrop(dd_view_u8 bytes, dd_arena* arena, dd_view_string* out);
dd_status win_decode_html(dd_view_u8 bytes, dd_string* out);
bool win_decode_effect_is_move(dd_view_u8 bytes);
dd_status win_decode_dib(dd_view_u8 bytes, dd_arena* arena, dd_image_slice* out);
dd_status win_decode_png(dd_view_u8 bytes, dd_arena* arena, dd_image_slice* out);
/* The length of the PNG file at the start of bytes, through its IEND chunk; zero where the bytes are not a PNG
   file's. */
size_t win_png_length(dd_view_u8 bytes);

/* The PF_CLIP_* bit a clipboard format carries; zero for a format the platform does not offer, and for no format at
   all. */
uint32_t win_clip_bits(UINT format);

#ifdef __cplusplus
}
#endif

#endif

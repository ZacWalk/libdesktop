// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: thumbnails of files, made without a window: a picture decoded and scaled to fit a box, a compound document's
// own thumbnail, Windows' shell thumbnail provider, and macOS's QuickLook. A thumbnail's pixels go into the caller's
// memory, BGRA8 with straight alpha, top-left, rows of width * 4 bytes, and its description is returned by value, so a
// thumbnail allocates nothing here. Linux has no thumbnail provider in sys, and answers DD_UNSUPPORTED.

#ifndef LIBDESKTOP_SYS_THUMBNAIL_H
#define LIBDESKTOP_SYS_THUMBNAIL_H

#include "libdesktop/base.h"
#include "libdesktop/sys/transfer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_thumbnail_source
{
	SYS_THUMBNAIL_NONE,
	// Decoded here: WIC on Windows, which reads the common picture formats.
	SYS_THUMBNAIL_IMAGE,
	// A compound document's own thumbnail, read from its summary information (OLE's PIDSI_THUMBNAIL) and rasterised.
	SYS_THUMBNAIL_COMPOUND,
	// The shell's thumbnail provider for the file's type (Windows).
	SYS_THUMBNAIL_SHELL,
	// QuickLook's generator for the file (macOS).
	SYS_THUMBNAIL_QUICKLOOK,
} sys_thumbnail_source;

typedef struct sys_thumbnail_options
{
	// The box the thumbnail fits in, keeping its aspect. A thumbnail is never enlarged. Both must be at least 1.
	uint32_t max_width;
	uint32_t max_height;
	// A source with more pixels than this answers DD_LIMIT without being decoded. Zero means no limit.
	uint64_t max_source_pixels;
	// Windows: the shell's provider is asked for a file that no decoder here reads.
	bool shell;
} sys_thumbnail_options;

// What a thumbnail is. The thumbnail is upright: an orientation the file stores is applied to its pixels. Zeroed when
// nothing was made.
typedef struct sys_thumbnail_info
{
	uint32_t width;
	uint32_t height;
	// The source's size in pixels, upright; for a compound document, the logical extent of its thumbnail.
	uint32_t source_width;
	uint32_t source_height;
	// The EXIF orientation the file stores, 1 to 8; 1 where it stores none.
	uint32_t orientation;
	sys_thumbnail_source source;
	bool has_alpha;
	// A cancel stopped the work: nothing was written, and the status is DD_OK.
	bool cancelled;
} sys_thumbnail_info;

// Makes the thumbnail of the file at path into pixels, and describes it in info. pixels must hold width * height * 4
// bytes for the thumbnail, which is not known until the source is read: when it is too small the call answers
// DD_TOO_SMALL with info's size set and nothing written, so the caller may allocate that and ask again. A file no
// provider makes a thumbnail of answers DD_UNSUPPORTED. Reads path, options and cancel for the duration of the call.
dd_status sys_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                             dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error);

// Makes the thumbnail of a compound document held in data - the bytes of its OLE storage - as sys_thumbnail_file does.
dd_status sys_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                 dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

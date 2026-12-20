// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the clipboard: text, files, pictures as PNG or as pixels, and HTML, each put on it and read back. What it
// reads is a packed result (data.h) the caller's pack places - its buffer, else its allocator - or, for a picture's
// pixels, the caller's own memory, sized first, so nothing refers to the system's memory afterwards. A clipboard
// another program holds open is DD_ACCESS_DENIED after a few short retries, never a wait. Where the system has no such
// format the call says DD_UNSUPPORTED, and pf_capabilities says which. Every call is for the loop's thread. C17 that
// also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_CLIPBOARD_H
#define LIBDESKTOP_PLATFORM_CLIPBOARD_H

#include "libdesktop/base.h"
#include "libdesktop/platform/data.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* pf_clipboard_formats: what the clipboard holds now, as bits. */
enum
{
	PF_CLIP_TEXT = 1u << 0,
	PF_CLIP_FILES = 1u << 1,
	PF_CLIP_PNG = 1u << 2,   /* a PNG, which keeps a picture's alpha */
	PF_CLIP_IMAGE = 1u << 3, /* a picture as pixels: a bitmap, which a PNG is offered as as well */
	PF_CLIP_HTML = 1u << 4
};

uint32_t pf_clipboard_formats(void);

/* Text as UTF-8, with the clipboard's own line ends as they are. DD_NOT_FOUND where the clipboard holds none. */
dd_status pf_clipboard_text(dd_pack* pack, const pf_text_block** out);
/* The HTML fragment, without the clipboard format's header, as UTF-8. */
dd_status pf_clipboard_html(dd_pack* pack, const pf_text_block** out);
/* The files a copy or a cut put there, as paths: PF_PATHS_FILES, with PF_PATHS_MOVE for a cut. */
dd_status pf_clipboard_files(dd_pack* pack, const pf_paths_block** out);
/* A PNG as it came, through its IEND chunk. */
dd_status pf_clipboard_png(dd_pack* pack, const pf_bytes_block** out);
/* The size of the picture the clipboard holds as pixels - a PNG's where one is offered, else a bitmap's - for
   pf_clipboard_image's memory. DD_NOT_FOUND where it holds none. */
dd_status pf_clipboard_image_size(ld_size* out);
/* The picture as pixels into out: top-down BGRA8 with straight alpha - a PNG's alpha is kept, a bitmap's is opaque - as
   large as pf_clipboard_image_size said. DD_CHANGED where the clipboard's picture is no longer that size,
   DD_INVALID_ARGUMENT for pixels of another format; nothing is written then. */
dd_status pf_clipboard_image(dd_image_slice out);

/* What to put on the clipboard: any of the formats at once, each of which is offered to whatever pastes. Empty members
   are left out. The platform copies what it keeps, so none of it need outlast the call. */
typedef struct pf_clip_data
{
	dd_string text;
	dd_view_string files; /* paths */
	bool move;            /* the files are cut, to be moved where they are pasted, rather than copied */
	dd_view_u8 png;
	dd_image_view image; /* BGRA8 or BGRX8; no pixels: none. A bitmap is offered it, and a PNG where png is empty */
	dd_string html;
} pf_clip_data;

/* Replaces the clipboard's contents with data. */
dd_status pf_clipboard_set(const pf_clip_data* data);
dd_status pf_clipboard_clear(void);

#ifdef __cplusplus
}
#endif

#endif

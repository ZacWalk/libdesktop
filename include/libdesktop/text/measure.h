// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the measuring host the text layouts take widths from, and the views and slices of sizes the layouts keep
// (dd.h has those of the fixed-width types). The text layer never shapes or draws: a caller binds a host to its own
// text engine and font.

#ifndef LIBDESKTOP_TEXT_MEASURE_H
#define LIBDESKTOP_TEXT_MEASURE_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct txt_view_size
{
	const size_t* p;
	size_t len;
} txt_view_size;

typedef struct txt_slice_size
{
	size_t* p;
	size_t len;
} txt_slice_size;

/* The text engine a layout measures through, bound by the caller to one font. Its widths are in logical units. The
   functions are called from the layout that holds the host, on the thread that holds it, and keep nothing. */
typedef struct txt_measure
{
	void* ctx;
	/* The width of text laid out as one line with no wrap: all of it. text is read, not kept. */
	int32_t (*width)(void* ctx, dd_string text);
	/* The x of each offset in text, from its start, into xs, which has offsets.len entries. The engine answers in one
	   pass when it can; it returns false, writing nothing, when it cannot, and the layout then measures each prefix
	   with width. Null means it never can. */
	bool (*offsets)(void* ctx, dd_string text, txt_view_size offsets, dd_slice_i32 xs);
} txt_measure;

#ifdef __cplusplus
}
#endif

#endif

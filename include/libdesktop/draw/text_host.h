// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text seam: the host table a text engine fills - DirectWrite on Windows, Pango on Linux, CoreText on
// macOS, or the fixed test engine. A host opens faces, lays text out into lines and glyphs, lists line break
// opportunities, rasterises glyphs and names font families, writing every answer into storage the caller passes. It
// keeps nothing the caller may not drop: draw's text layer (text.h) caches, measures and copies what it gets. C17 that
// also compiles as C++.

#ifndef LIBDESKTOP_DRAW_TEXT_HOST_H
#define LIBDESKTOP_DRAW_TEXT_HOST_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A face a host opened: one font at one size and style, or a fallback face a glyph was drawn in. Zero is none. */
typedef uint32_t draw_face;

/* The descriptor a face opens from. Sizes are device pixels: the caller has applied the window's scale. The host reads
   it during the call and copies what it keeps. */
typedef struct draw_face_desc
{
	dd_string family; /* one family name, UTF-8. The host falls back, as it always has, where it lacks the family. */
	float size;       /* the em size in pixels, or the cell's height where cell_size is set */
	int32_t weight;   /* CSS weight, 100 to 900; 400 is regular */
	bool italic;
	bool cell_size;
	bool exact_size; /* size as asked: no whole-pixel advances for a monospaced face */
} draw_face_desc;

typedef struct draw_face_metrics
{
	int32_t line_height; /* baseline to baseline, pixels: ascent, descent and line gap, rounded as the host rounds */
	int32_t baseline;    /* from a line's top to its baseline, pixels */
} draw_face_metrics;

/* A span of text set in one face. A request's spans cover its text in order, from byte 0 to its end, with no gaps. */
typedef struct draw_text_span
{
	uint32_t begin; /* UTF-8 byte offset, inclusive */
	uint32_t end;   /* UTF-8 byte offset, exclusive */
	draw_face face;
} draw_text_span;

typedef struct draw_text_span_view
{
	const draw_text_span* p;
	size_t len;
} draw_text_span_view;

/* Where a line sits within the request's width. */
typedef enum draw_text_align
{
	DRAW_ALIGN_LEFT = 0,
	DRAW_ALIGN_CENTRE = 1,
	DRAW_ALIGN_RIGHT = 2
} draw_text_align;

enum
{
	DRAW_TEXT_ALIGN_COUNT = 3
};

/* What a layout is asked for. The host reads it during the call and keeps nothing of it.

   A width greater than zero, with wrap set, breaks lines where they would pass it; INT32_MAX is no limit. Without wrap,
   the lines do not break: a width greater than zero aligns them within it and drops what runs past its trailing edge,
   while a width of zero or less aligns to the left and drops nothing. Measurement asks for INT32_MAX, which drops
   nothing. A height above zero is the box the lines are placed in: where the lines are shorter they sit centred in it,
   and where they are taller the host's own rule for overflow applies. */
typedef struct draw_text_request
{
	dd_string text;            /* UTF-8, not terminated */
	draw_text_span_view spans; /* in order, covering the text */
	int32_t width;             /* pixels; see above */
	int32_t height;            /* pixels, 0 for none; see above */
	bool wrap;
	draw_text_align align;
} draw_text_request;

/* One glyph of a laid-out line. Glyphs are in visual order within a line; lines are in order from the top. */
typedef struct draw_glyph
{
	draw_face face;   /* the face the glyph is drawn in: a fallback face where the span's face lacks it */
	uint32_t glyph;   /* its index in that face; a glyph the face draws as nothing has an empty raster */
	uint32_t cluster; /* UTF-8 byte offset where the glyph's cluster begins */
	float x;          /* pen origin, pixels, layout coordinates, with the line's start and alignment included */
	float y;          /* baseline, pixels, layout coordinates */
	float advance;    /* the pen's advance past the glyph, pixels */
} draw_glyph;

typedef struct draw_line
{
	uint32_t glyph_first; /* index of its first glyph in the layout's glyphs */
	uint32_t glyph_count;
	uint32_t begin; /* UTF-8 bytes [begin, end) of the text it holds */
	uint32_t end;
	float top;              /* layout coordinates, pixels */
	float height;           /* pixels */
	float width;            /* the advance the host measures the line at, pixels */
	uint32_t paragraph_end; /* 1 where the line ends a paragraph or the text; 0 where it wrapped */
} draw_line;

typedef struct draw_glyph_view
{
	const draw_glyph* p;
	size_t len;
} draw_glyph_view;

typedef struct draw_glyph_slice
{
	draw_glyph* p;
	size_t len;
} draw_glyph_slice;

typedef struct draw_line_view
{
	const draw_line* p;
	size_t len;
} draw_line_view;

typedef struct draw_line_slice
{
	draw_line* p;
	size_t len;
} draw_line_slice;

/* Where a layout's results go: the caller's storage for glyphs and lines. The host writes them only when both fit,
   setting glyph_count, line_count and extent. When either is short, it sets glyph_count and line_count to what the
   layout needs, writes nothing else, and returns DD_TOO_SMALL; the caller grows its storage and asks again. */
typedef struct draw_layout_out
{
	draw_glyph_slice glyphs; /* read: the storage */
	draw_line_slice lines;   /* read: the storage */
	size_t glyph_count;      /* written */
	size_t line_count;       /* written */
	ld_size extent;          /* written: the layout's size in pixels, by the host's rule: what measurement reports */
} draw_layout_out;

/* What a glyph's raster holds. */
typedef enum draw_glyph_format
{
	DRAW_GLYPH_COVERAGE = 1, /* one byte a pixel: the glyph's coverage */
	DRAW_GLYPH_COLOUR = 2    /* BGRA8 with straight alpha: a colour glyph */
} draw_glyph_format;

/* A glyph's raster. The host fills the bearings, the box and the format, and writes the pixels only when the caller's
   storage holds width * height * (1 for coverage, 4 for colour) bytes; when it does not, it sets the box and format,
   writes nothing, and returns DD_TOO_SMALL. Rows are packed: each is width pixels long. */
typedef struct draw_glyph_raster
{
	int32_t left;  /* from the pen to the box's left edge, pixels */
	int32_t top;   /* from the baseline up to the box's top edge, pixels */
	int32_t width; /* the box, pixels: zero for a glyph that draws nothing */
	int32_t height;
	draw_glyph_format format;
	dd_slice_u8 pixels; /* read: the caller's storage */
} draw_glyph_raster;

/* The host table. Every function takes ctx first. The host reads what it is given during the call and keeps none of
   it; a face it opens lives until the host is destroyed. Calls come from one thread at a time, and none may throw. */
typedef struct draw_text_host
{
	void* ctx;

	/* The face a descriptor names, the host's own fallback applied. Zero when no face can be made. */
	draw_face (*face_open)(void* ctx, const draw_face_desc* desc);

	/* The metrics of an open face. */
	dd_status (*face_metrics)(void* ctx, draw_face face, draw_face_metrics* out);

	/* Lays out a request: breaks lines where the request says, aligns, shapes, falls back between faces and places
	   every glyph. Writes into out as draw_layout_out describes. */
	dd_status (*layout)(void* ctx, const draw_text_request* request, draw_layout_out* out);

	/* The UTF-8 byte offsets in text, ascending, where the host's line breaker allows a break; zero and the text's
	   length are not listed. Writes into out when *count fits it; otherwise sets *count to the number needed, writes
	   nothing, and returns DD_TOO_SMALL. */
	dd_status (*breaks)(void* ctx, dd_string text, dd_slice_u32 out, size_t* count);

	/* The raster of glyph in face, as draw_glyph_raster describes. */
	dd_status (*glyph)(void* ctx, draw_face face, uint32_t glyph, draw_glyph_raster* out);

	/* The family the host has installed under name, spelled as the system spells it, UTF-8: written into out, with
	   *len its length. *len is zero when the host has no such family. When out is too short, *len is the length needed
	   and the result is DD_TOO_SMALL. */
	dd_status (*installed_family)(void* ctx, dd_string name, dd_slice_u8 out, size_t* len);

	/* The family a lower-case CSS generic name stands for on this platform: serif, sans-serif, monospace, cursive,
	   fantasy, system-ui, emoji or math. The protocol is that of installed_family. */
	dd_status (*generic_family)(void* ctx, dd_string generic, dd_slice_u8 out, size_t* len);

	/* Registers the application's icon font: bytes, which must outlive the host, or, with no bytes, an installed family
	   whose code points the icon indices are. DD_UNSUPPORTED where the host has no icon font. May be null: none. */
	dd_status (*icon_font)(void* ctx, dd_view_u8 bytes, dd_string family);
} draw_text_host;

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's text, over the text seam (text_host.h). A cache - an instance in one block whose budget is fixed
// when it is made - registers fonts and keeps measured and laid-out text in two generations; a layout is copied out of
// it into the caller's arena, so it depends on nothing the cache may later drop. Layouts are measured, broken, placed,
// hit-tested and turned into glyph quads from there. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_TEXT_H
#define LIBDESKTOP_DRAW_TEXT_H

#include "libdesktop/base.h"
#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text_host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Fonts ---------------------------------------------------------------------------------------------------- */

/* A font a cache registered, named by a handle. Zero is none. The handle is the cache's: it means nothing to
   another. */
typedef uint32_t draw_font;

/* How a text block is set. The single-line styles never wrap; the centred and far ones align within the width the
   layout is given. */
typedef enum draw_text_style
{
	DRAW_TEXT_NONE = 0,
	DRAW_TEXT_SINGLE_LINE = 1,
	DRAW_TEXT_SINGLE_LINE_CENTRE = 2,
	DRAW_TEXT_SINGLE_LINE_FAR = 3,
	DRAW_TEXT_MULTILINE = 4,
	DRAW_TEXT_MULTILINE_CENTRE = 5
} draw_text_style;

enum
{
	DRAW_TEXT_STYLE_COUNT = 6
};

/* A font's description. The cache copies the family, so the caller's bytes need last only for the call. The family is
   one name, UTF-8, at most 255 bytes: a CSS list is resolved first by draw_font_family_resolve. */
typedef struct draw_font_desc
{
	dd_string family;
	float size;     /* the em size in pixels */
	int32_t weight; /* CSS weight, 100 to 900; 0 is 400 */
	bool italic;
	bool cell_size;  /* size is the cell's height rather than the em */
	bool exact_size; /* size as asked: a monospaced face is not moved to whole-pixel advances */
} draw_font_desc;

/* A font's metrics in pixels. */
typedef struct draw_font_info
{
	int32_t height;         /* the line height */
	int32_t ascent;         /* from the top of a line to its baseline, held to [0, height] */
	int32_t descent;        /* height - ascent */
	int32_t x_height;       /* the line height, which stands in for an x-height */
	int32_t avg_char_width; /* the width of "0" as a single line measures it */
} draw_font_info;

/* ---- The cache ------------------------------------------------------------------------------------------------ */

typedef struct draw_text_cache draw_text_cache;

typedef struct draw_text_cache_config
{
	uint32_t fonts;          /* fonts the cache registers: 1 to 4096 */
	uint32_t entries;        /* layout entries per generation: a power of two from 16 to 1048576 */
	size_t arena_bytes;      /* layout storage per generation: 1 KiB to 1 GiB */
	uint32_t scratch_glyphs; /* the most glyphs one layout may hold: the storage the host writes into */
	uint32_t scratch_lines;  /* the most lines one layout may hold */
} draw_text_cache_config;

/* The cache's block in bytes; zero for a configuration it refuses. */
size_t draw_text_cache_size(const draw_text_cache_config* config);

/* A cache in block, which the caller owns and which must outlive it; the host must outlive it too. DD_INVALID_ARGUMENT
   for a refused configuration or a short block. */
dd_status draw_text_cache_init(dd_slice_u8 block, const draw_text_host* host, const draw_text_cache_config* config,
                               draw_text_cache** out);

/* A cache in one block from alloc. */
dd_status draw_text_cache_create(const draw_text_host* host, const draw_text_cache_config* config,
                                 const dd_allocator* alloc, draw_text_cache** out);

/* Gives back the block of a cache draw_text_cache_create made, to alloc, the allocator it was given. Null is
   ignored. */
void draw_text_cache_destroy(draw_text_cache* cache, const dd_allocator* alloc);

/* Registers a font. The same description gives the same handle. DD_LIMIT when the cache holds as many fonts as its
   budget; DD_INVALID_ARGUMENT for a family past 255 bytes or a size that is not above zero. */
dd_status draw_font_make(draw_text_cache* cache, const draw_font_desc* desc, draw_font* out);

/* The metrics of a registered font; its face is opened on first use. DD_UNSUPPORTED where the host can open no face. */
dd_status draw_font_metrics(draw_text_cache* cache, draw_font font, draw_font_info* out);

/* Whether the host has installed a family of this name, compared without regard to case. A generic name answers for
   the platform's face of its kind. */
dd_status draw_font_family_installed(draw_text_cache* cache, dd_string family, bool* out);

/* The family a comma-separated CSS list resolves to: the first the host has, else the sans-serif face. Names may be
   quoted; unquoted, the generic families stand for the platform's face of each kind. Writes the result into out and
   sets *len to its length; DD_TOO_SMALL with *len set, writing nothing, when out is short. */
dd_status draw_font_family_resolve(draw_text_cache* cache, dd_string families, dd_slice_u8 out, size_t* len);

/* Registers the application's icon font with the host: its bytes, which must outlive the host, or with no bytes an
   installed family whose code points the icon indices are. The cache's fonts reopen on their next use and its layouts
   and measurements are forgotten. Call it between frames, and then draw_atlas_forget. DD_UNSUPPORTED where the host has
   none. */
dd_status draw_text_icon_font(draw_text_cache* cache, dd_view_u8 bytes, dd_string family);

/* ---- Measuring ------------------------------------------------------------------------------------------------ */

/* The size of text in font, set in style within width (pixels) and, where height is above zero, height. Width is the
   wrap limit, and INT32_MAX is no limit: the natural width of a single line. The result is the widest line, which is no
   wider than the limit unless one unbreakable word is; its height is the lines' heights summed. The single-line styles
   ignore width for wrapping. No allocation; the answer is cached. DD_LIMIT where the text has more glyphs or lines than
   the cache's scratch holds. */
dd_status draw_text_measure(draw_text_cache* cache, draw_font font, draw_text_style style, dd_string text,
                            int32_t width, int32_t height, ld_size* out);

/* The minimum-content width of text in font, set in style: the widest run between break opportunities, with the
   trailing space that ends it left out; no emergency breaks inside a word. For a single-line style, the natural width.
   Cached with the measurement. */
dd_status draw_text_min_width(draw_text_cache* cache, draw_font font, draw_text_style style, dd_string text,
                              int32_t* out);

/* ---- Layouts -------------------------------------------------------------------------------------------------- */

/* A run of text set in one font: bytes [begin, end) of the text. Runs cover the text in order. */
typedef struct draw_text_run
{
	uint32_t begin;
	uint32_t end;
	draw_font font;
} draw_text_run;

typedef struct draw_text_run_view
{
	const draw_text_run* p;
	size_t len;
} draw_text_run_view;

/* A laid-out text: the glyphs and lines a request produced, copied into the caller's arena. It refers to nothing else
   and lives as long as its arena. Its hash is the hash of its content, so equal layouts hash alike. */
typedef struct draw_text_layout
{
	uint64_t hash;
	ld_size extent; /* what draw_text_measure reports for the same request */
	draw_glyph_view glyphs;
	draw_line_view lines;
} draw_text_layout;

/* The layout of text in one font, copied into arena. Wrap, alignment and the box follow style, width and height as
   draw_text_measure reads them. DD_NO_MEMORY when arena refuses it; on any failure *out is null and what arena handed
   out stays handed out, as the caller's restore gives back. */
dd_status draw_text_layout_build(draw_text_cache* cache, dd_arena* arena, draw_font font, draw_text_style style,
                                 dd_string text, int32_t width, int32_t height, const draw_text_layout** out);

/* The same, with the text set in runs. The runs cover text in order; the font of each is a handle from this cache. */
dd_status draw_text_layout_build_runs(draw_text_cache* cache, dd_arena* arena, draw_text_run_view runs,
                                      draw_text_style style, dd_string text, int32_t width, int32_t height,
                                      const draw_text_layout** out);

/* The x of each UTF-8 offset in offsets, pixels from the start of the line that holds it (a line holds offsets up to
   its end, the last line takes the rest). An offset inside a cluster is placed at the cluster's end. out has the same
   length as offsets. */
dd_status draw_text_caret_xs(const draw_text_layout* layout, dd_view_u32 offsets, dd_slice_i32 out);

/* The UTF-8 offset nearest to point: the line at its height (the nearest line when it lies between two), then the
   caret position on that line nearest its x, the earlier on a tie. */
dd_status draw_text_hit(const draw_text_layout* layout, ld_pointf point, uint32_t* offset);

/* ---- The layouts table a draw list holds ---------------------------------------------------------------------- */

/* A layout in a table: the table's index and the generation it was added in. A ref from before a clear is stale. */
typedef struct draw_text_layout_ref
{
	uint32_t index;
	uint32_t generation;
} draw_text_layout_ref;

/* Room for layouts: pointers to them, in the arena of whoever owns the table. */
typedef struct draw_text_layout_slots
{
	const draw_text_layout** p;
	size_t len;
} draw_text_layout_slots;

/* The layouts a frame draws. All-zero is an empty table. Its room is in an arena the table's owner restores with the
   frame, so a clear forgets it without freeing anything. */
typedef struct draw_text_layouts
{
	draw_text_layout_slots items; /* the room; the first count hold layouts */
	size_t count;
	uint32_t generation;
} draw_text_layouts;

/* Forgets every layout and moves to a new generation. */
void draw_text_layouts_clear(draw_text_layouts* table);

/* Appends layout, which must outlive the table's use, growing the table's room in arena. DD_NO_MEMORY when arena
   refuses the growth; DD_LIMIT past UINT32_MAX layouts. */
dd_status draw_text_layouts_add(draw_text_layouts* table, dd_arena* arena, const draw_text_layout* layout,
                                draw_text_layout_ref* out);

/* The layout a ref names in table, or null when it is stale or out of range. */
const draw_text_layout* draw_text_layouts_get(const draw_text_layouts* table, draw_text_layout_ref ref);

/* Whether ref_a in table_a and ref_b in table_b name layouts with the same content. A stale ref equals nothing. */
bool draw_text_layouts_equal(const draw_text_layouts* table_a, draw_text_layout_ref ref_a,
                             const draw_text_layouts* table_b, draw_text_layout_ref ref_b);

/* ---- Highlights and glyph quads ------------------------------------------------------------------------------- */

/* A colour for bytes [offset, offset + length) of a text: a glyph whose cluster lies in one takes its colour. */
typedef struct draw_text_highlight
{
	uint32_t offset;
	uint32_t length;
	draw_color colour;
} draw_text_highlight;

typedef struct draw_highlight_view
{
	const draw_text_highlight* p;
	size_t len;
} draw_highlight_view;

/* One glyph placed on a target: its box there, and its source rect in the atlas page it is in. */
typedef struct draw_glyph_quad
{
	ld_rect dst;       /* pixels on the target */
	ld_rect src;       /* pixels in the page */
	draw_color colour; /* a coverage glyph blends it; a colour glyph ignores it */
	draw_glyph_format format;
	uint32_t page; /* 0 or 1 */
} draw_glyph_quad;

typedef struct draw_glyph_quad_slice
{
	draw_glyph_quad* p;
	size_t len;
} draw_glyph_quad_slice;

/* Makes every glyph of layout resident in atlas, rasterising those it lacks. Pass one of a frame, on one thread, for
   each layout a frame draws, before any quad is read. DD_LIMIT where a glyph did not fit: that glyph is left out. */
dd_status draw_text_resolve(draw_atlas* atlas, const draw_text_layout* layout);

/* The quads of layout placed at origin in colour, with highlights recolouring the glyphs they cover, into out, with
   *count their number. Every glyph must have been resolved in this frame. Reads only, so any thread may call it after
   pass one. DD_TOO_SMALL, writing nothing, when out is short: *count is then the number needed. Glyphs with an empty
   raster emit nothing. */
dd_status draw_text_glyph_quads(const draw_text_layout* layout, const draw_atlas* atlas, ld_point origin,
                                draw_color colour, draw_highlight_view highlights, draw_glyph_quad_slice out,
                                size_t* count);

#ifdef __cplusplus
}
#endif

#endif

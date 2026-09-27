// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the glyph atlas: the pixel pages a glyph's coverage or colour is packed into, so a GPU samples them and the
// rasteriser blends from them. An instance whose budget - entries, page sides, the largest glyph - is fixed when it is
// made: in the caller's block, held whole, or from an allocator, its pages then taking memory as they grow. Two generations of pages, one per format, each generation's glyphs in its own page: the older
// generation is retired whole when the newer fills, at the start of a frame. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_ATLAS_H
#define LIBDESKTOP_DRAW_ATLAS_H

#include "libdesktop/base.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text_host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct draw_atlas draw_atlas;

typedef struct draw_atlas_config
{
	uint32_t initial_side;    /* a page's side when it starts, pixels, a power of two; 0 is 512, or max_side if less */
	uint32_t max_side;        /* the largest side a coverage page grows to: a power of two from 16 to 4096 */
	uint32_t colour_max_side; /* the largest side a colour page grows to; 0 keeps no colour glyphs */
	uint32_t max_glyph_side;  /* the largest coverage glyph box kept, at most max_side; a larger one is not drawn */
	uint32_t entries;         /* glyph entries per generation: a power of two from 16 to 1048576 */
} draw_atlas_config;

/* The block draw_atlas_init needs, in bytes; zero for a configuration it refuses. Such an atlas's pages are held whole
   at their largest side, so the size does not change as they grow. */
size_t draw_atlas_size(const draw_atlas_config* config);

/* An atlas in block, which the caller owns and which must outlive it; the host must outlive it too. DD_INVALID_ARGUMENT
   for a refused configuration or a short block. */
dd_status draw_atlas_init(dd_slice_u8 block, const draw_text_host* host, const draw_atlas_config* config,
                          draw_atlas** out);

/* An atlas from alloc, which must outlive it: a block for its entries, and one for each page, at the side the page has
   reached. A page that grows is moved to a larger block in draw_atlas_resolve, and keeps it when its generation is
   retired. Where alloc refuses, the page is full at the side it has. */
dd_status draw_atlas_create(const draw_text_host* host, const draw_atlas_config* config, const dd_allocator* alloc,
                            draw_atlas** out);

/* Gives back the memory of an atlas draw_atlas_create made, to alloc, the allocator it was given. Null is ignored. */
void draw_atlas_destroy(draw_atlas* atlas, const dd_allocator* alloc);

/* Called once per presented frame, before the frame's glyphs are resolved. The only call that retires a generation:
   when the newer one is full, the older is dropped whole and the newer takes its place. A generation that filled in the
   frame it began, with glyphs that frame wanted left out, holds more than one generation can: it is kept, not retired,
   for a number of calls that doubles each time this happens again (to 64), so the frame's glyphs are not copied forward
   and dropped every frame. Nothing else changes which pixels a slot names, so the slots a frame resolves stay valid
   until the next call. */
void draw_atlas_frame_begin(draw_atlas* atlas);

/* Drops every glyph of both generations and starts both generations' pages again: for a change every glyph was
   rasterised under, such as a new icon font, after draw_text_icon_font. Call it between frames. */
void draw_atlas_forget(draw_atlas* atlas);

/* Where a glyph's pixels are. rect is in its page, empty for a glyph that draws nothing; left and top are its bearings,
   as draw_glyph_raster gives them. */
typedef struct draw_atlas_slot
{
	ld_rect rect;
	int32_t left;
	int32_t top;
	draw_glyph_format format;
	uint32_t page; /* 0 or 1: the generation the glyph is in */
} draw_atlas_slot;

/* The slot of a glyph already resolved in either generation. Reads only, so any thread may call it while no resolve
   runs. DD_NOT_FOUND where the glyph is not in the atlas; DD_INVALID_ARGUMENT for face zero. A glyph the atlas refused
   for good (see resolve) is found, with an empty rect: it draws nothing. */
dd_status draw_atlas_find(const draw_atlas* atlas, draw_face face, uint32_t glyph, draw_atlas_slot* out);

/* The slot of a glyph, rasterising it through the host and packing it into the current generation when it is in
   neither (a glyph of the previous generation is copied across, or, when the current generation has no room, answered
   from the previous one). One thread: only resolve writes the atlas. DD_LIMIT when the glyph cannot be packed in this
   frame: it is then not drawn until a generation has room for it. A glyph the atlas will never hold - larger than
   max_glyph_side, colour where it keeps none, or one the host fails for any reason but DD_NO_MEMORY - is remembered as
   refused: resolve answers the same status again without asking the host, and its slot's rect is empty. */
dd_status draw_atlas_resolve(draw_atlas* atlas, draw_face face, uint32_t glyph, draw_atlas_slot* out);

/* A page's pixels: GRAY8 for coverage, BGRA8 for colour, its width and height the page's side. The view is valid until
   the atlas is destroyed or its epoch changes. DD_UNSUPPORTED for colour where the atlas keeps none. */
dd_status draw_atlas_page(const draw_atlas* atlas, draw_glyph_format format, uint32_t page, dd_image_view* out);

/* Counts the changes that replace a page's texture: a page grown, and a generation retired. A GPU compares it with its
   last value and makes and uploads the page whole when it differs. */
uint64_t draw_atlas_epoch(const draw_atlas* atlas);

/* The union of pixels written to a page since its last take, empty when none were. Taking clears it. */
ld_rect draw_atlas_take_dirty(draw_atlas* atlas, draw_glyph_format format, uint32_t page);

#ifdef __cplusplus
}
#endif

#endif

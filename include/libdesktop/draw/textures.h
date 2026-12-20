// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the textures a draw list names by handle. A table is an instance of a fixed number of slots, made in one
// block; a texture in it is a copy of the caller's pixels, one allocation from the allocator the table's configuration
// names, or the caller's own pixels borrowed until it is removed. A ref is a slot and the generation that slot held
// when the texture was put there, so a ref to a removed or cleared texture names nothing. A texture's pixels can be
// replaced in place - a video surface's frames - and its version says how often they were. C17 that also compiles as
// C++.

#ifndef LIBDESKTOP_DRAW_TEXTURES_H
#define LIBDESKTOP_DRAW_TEXTURES_H

#include "libdesktop/base.h"
#include "libdesktop/draw/surface.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A texture in a table: its slot and the generation the slot held when the texture was put there. Generation zero is
   none, so a zeroed ref names nothing. */
typedef struct draw_texture_ref
{
	uint32_t index;
	uint32_t generation;
} draw_texture_ref;

typedef struct draw_textures draw_textures;

typedef struct draw_textures_config
{
	/* The most textures the table holds at once: 1 to 1048576. */
	uint32_t slots;
	/* Where a copied texture's pixels come from, one allocation each, given back when it is removed, cleared or the
	   table destroyed; it must outlive the table. Null: the table only borrows. */
	const dd_allocator* alloc;
} draw_textures_config;

/* The table's block in bytes; zero for a configuration it refuses. */
size_t draw_textures_size(const draw_textures_config* config);

/* A table in block, which the caller owns and which must outlive it. A table made here is finished with
   draw_textures_clear, which gives back its copies. DD_INVALID_ARGUMENT for a refused configuration or a short
   block. */
dd_status draw_textures_init(dd_slice_u8 block, const draw_textures_config* config, draw_textures** out);

/* A table in one block from alloc. */
dd_status draw_textures_create(const draw_textures_config* config, const dd_allocator* alloc, draw_textures** out);

/* Gives back every copy the table holds, and its block to alloc, the allocator create was given. Null is ignored. */
void draw_textures_destroy(draw_textures* textures, const dd_allocator* alloc);

/* Copies the pixels of view into the table - packed rows, and for NV12 and P010 the chroma rows after the luma - and
   sets out to a ref to the copy. The view's orientation, range, matrix and siting are kept. DD_INVALID_ARGUMENT for an
   empty view or one whose planes are inconsistent; DD_UNSUPPORTED for a table with no allocator; DD_LIMIT when every
   slot is taken; DD_NO_MEMORY when the allocator refuses. out is written only on success. */
dd_status draw_textures_put(draw_textures* textures, dd_image_view view, draw_texture_ref* out);

/* Holds view itself: its pixels are the caller's, and must stay valid and unchanged, but through
   draw_textures_replace, until the texture is removed, the table cleared or destroyed. Errors as draw_textures_put,
   but for the allocator's. */
dd_status draw_textures_borrow(draw_textures* textures, dd_image_view view, draw_texture_ref* out);

/* The texture's pixels replaced by view's, which is the texture's size and format: copied into its copy, or held in
   place of the borrowed view. Its version rises, so a backend that keeps an upload sends it again. DD_NOT_FOUND for a
   stale ref; DD_INVALID_ARGUMENT for a view of another size or format, or one whose planes are inconsistent. */
dd_status draw_textures_replace(draw_textures* textures, draw_texture_ref ref, dd_image_view view);

/* Removes the texture a ref names, giving back its copy. Its slot is reused by a later put under a newer generation. A
   stale ref does nothing. */
void draw_textures_remove(draw_textures* textures, draw_texture_ref ref);

/* Removes every texture, giving back their copies, and moves every slot to a newer generation, so every older ref is
   stale. */
void draw_textures_clear(draw_textures* textures);

/* The view of the texture a ref names, valid until it is replaced or removed; null when the ref is stale or out of
   range. */
const dd_image_view* draw_textures_get(const draw_textures* textures, draw_texture_ref ref);

/* How many times the texture's pixels were replaced since it was put: zero at first. Zero for a stale ref. */
uint32_t draw_textures_version(const draw_textures* textures, draw_texture_ref ref);

/* How many textures the table holds now. */
size_t draw_textures_count(const draw_textures* textures);

#ifdef __cplusplus
}
#endif

#endif

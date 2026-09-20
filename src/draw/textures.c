// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the texture table: a fixed number of slots in one block, each holding a view - of a copy the table took
// from its configuration's allocator, or of the caller's pixels it borrows - and the generation that names it, so a ref
// to a removed or cleared texture is stale. Every view it hands out names its chroma plane, where it has one. A
// texture drawn as a panorama keeps its levels with it, made once from the table's allocator.

#include "textures_internal.h"

#include "video.h"
#include <string.h>

enum
{
	DRAW_TEXTURES_ALIGN = 8,        // the instance's: an allocator's least, so a block from create starts it
	DRAW_TEXTURES_PLANE_ALIGN = 16, // where a copy's chroma rows start
	DRAW_TEXTURES_MAX_SLOTS = 1048576
};

static const uint32_t draw_textures_no_free = UINT32_MAX;

typedef struct draw_texture_slot
{
	dd_image_view view;
	const void* owner;
	void (*release)(const void*);
	void* surface;
	const dd_image_view* (*read)(void*);
	uint8_t* copy;                  // the table's copy of the pixels, or null for a borrowed view
	size_t copy_size;               // what the copy was allocated with
	draw_panorama_source* panorama; // the levels of these pixels, once drawn as a panorama; null until then
	ld_rect last_dirty;
	uint32_t dirty_version;
	uint32_t generation;
	uint32_t version;
	uint32_t next_free; // intrusive free list link; draw_textures_no_free at the end
	bool live;
} draw_texture_slot;

_Static_assert(_Alignof(draw_texture_slot) <= DRAW_TEXTURES_ALIGN, "a slot aligns within the block");

struct draw_textures
{
	const dd_allocator* alloc; // where copies come from; null: borrowed views alone
	size_t size;               // the block's bytes, as draw_textures_size gave them
	uint32_t capacity;
	uint32_t used;      // slots that have held a texture: the rest are untouched
	uint32_t free_head; // head of the intrusive free list, or draw_textures_no_free
	size_t live;
	draw_texture_slot* slots;
};

// The rows a view's pixels take: a luma row and the rows of it, and for a planar view the chroma plane's. NV12 takes a
// byte a luma sample and P010 two; each chroma pair covers two columns and takes two samples.
typedef struct draw_texture_rows
{
	size_t row;
	size_t rows;
	size_t chroma_row;
	size_t chroma_rows;
	const uint8_t* chroma;
	ptrdiff_t chroma_stride;
	bool planar;
	size_t luma_bytes; // row * rows
	size_t chroma_at;  // where the chroma rows start in a copy: past the luma, aligned
	size_t total;      // a copy's bytes
} draw_texture_rows;

static size_t draw_textures_round(size_t n)
{
	return (n + (DRAW_TEXTURES_ALIGN - 1)) & ~(size_t)(DRAW_TEXTURES_ALIGN - 1);
}

// The generation after this one. Zero names no texture, so the counter skips it when it wraps.
static uint32_t draw_generation_next(uint32_t generation)
{
	const uint32_t next = generation + 1u;
	return next != 0u ? next : 1u;
}

static dd_status draw_texture_rows_of(const dd_image_view* view, draw_texture_rows* rows)
{
	memset(rows, 0, sizeof *rows);
	if (view->pixels == NULL || view->width <= 0 || view->height <= 0 || view->stride < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	rows->planar = dd_pixel_is_planar(view->format);
	rows->rows = (size_t)view->height;
	if (rows->planar)
	{
		const size_t sample = view->format == DD_PIXEL_P010 ? 2 : 1;
		const size_t pairs = ((size_t)view->width + 1) / 2;
		rows->chroma_rows = ((size_t)view->height + 1) / 2;
		if (!dd_mul_size((size_t)view->width, sample, &rows->row) || !dd_mul_size(pairs * 2, sample, &rows->chroma_row))
		{
			return DD_INVALID_ARGUMENT;
		}
		// A chroma plane the view does not name follows the luma at its stride.
		if (view->chroma != NULL)
		{
			rows->chroma = view->chroma;
			rows->chroma_stride = view->chroma_stride;
		}
		else
		{
			size_t luma_span;
			if (!dd_mul_size((size_t)view->stride, rows->rows, &luma_span))
			{
				return DD_INVALID_ARGUMENT;
			}
			rows->chroma = view->pixels + luma_span;
			rows->chroma_stride = view->stride;
		}
		if (rows->chroma_stride < 0 || (size_t)rows->chroma_stride < rows->chroma_row)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	else
	{
		const size_t bytes = draw_pixel_size(view->format);
		if (bytes == 0 || !dd_mul_size((size_t)view->width, bytes, &rows->row))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if ((size_t)view->stride < rows->row)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t chroma_bytes = 0;
	if (!dd_mul_size(rows->row, rows->rows, &rows->luma_bytes) ||
	    !dd_mul_size(rows->chroma_row, rows->chroma_rows, &chroma_bytes) ||
	    !dd_align_size(rows->luma_bytes, DRAW_TEXTURES_PLANE_ALIGN, &rows->chroma_at) ||
	    !dd_add_size(rows->chroma_at, chroma_bytes, &rows->total))
	{
		return DD_INVALID_ARGUMENT;
	}
	return DD_OK;
}

// The view as the table hands it out: its planes named.
static dd_image_view draw_texture_named(const dd_image_view* view, const draw_texture_rows* rows)
{
	dd_image_view v = *view;
	v.chroma = rows->planar ? rows->chroma : NULL;
	v.chroma_stride = rows->planar ? rows->chroma_stride : 0;
	return v;
}

// Copies the view's rows into copy, laid out as rows says, and returns the copy's view.
static dd_image_view draw_texture_copy_rows(const dd_image_view* view, const draw_texture_rows* rows, uint8_t* copy)
{
	dd_image_view v = *view;
	if (view->pixels != copy || (size_t)view->stride != rows->row)
	{
		for (size_t y = 0; y < rows->rows; ++y)
		{
			uint8_t* dst = copy + y * rows->row;
			const uint8_t* src = view->pixels + y * (size_t)view->stride;
			if (dst != src)
			{
				memmove(dst, src, rows->row);
			}
		}
	}
	if (rows->chroma_rows != 0 &&
	    (rows->chroma != copy + rows->chroma_at || (size_t)rows->chroma_stride != rows->chroma_row))
	{
		for (size_t y = 0; y < rows->chroma_rows; ++y)
		{
			uint8_t* dst = copy + rows->chroma_at + y * rows->chroma_row;
			const uint8_t* src = rows->chroma + y * (size_t)rows->chroma_stride;
			if (dst != src)
			{
				memmove(dst, src, rows->chroma_row);
			}
		}
	}
	v.pixels = copy;
	v.stride = (ptrdiff_t)rows->row;
	v.chroma = rows->planar ? copy + rows->chroma_at : NULL;
	v.chroma_stride = rows->planar ? (ptrdiff_t)rows->chroma_row : 0;
	return v;
}

// The slot a ref names, when that texture is live: the index is in range, the slot is live and its generation matches.
static draw_texture_slot* draw_textures_live(const draw_textures* textures, draw_texture_ref ref)
{
	draw_texture_slot* slot;
	if (textures == NULL || ref.index >= textures->used)
	{
		return NULL;
	}
	slot = &textures->slots[ref.index];
	return slot->live && slot->generation == ref.generation ? slot : NULL;
}

// The slot a new texture takes: the head of the free list, else the next never used. DD_LIMIT when every one is live.
static dd_status draw_textures_free_slot(const draw_textures* textures, uint32_t* index)
{
	if (textures->free_head != draw_textures_no_free)
	{
		*index = textures->free_head;
		return DD_OK;
	}
	if (textures->used >= textures->capacity)
	{
		return DD_LIMIT;
	}
	*index = textures->used;
	return DD_OK;
}

// Fills slot index with view and copy, under a newer generation, and writes its ref.
static void draw_textures_commit(draw_textures* textures, uint32_t index, dd_image_view view, uint8_t* copy,
                                 size_t copy_size, draw_texture_ref* out)
{
	draw_texture_slot* slot = &textures->slots[index];
	if (index == textures->free_head)
	{
		textures->free_head = slot->next_free;
		slot->next_free = draw_textures_no_free;
	}
	else
	{
		LD_CHECK(index == textures->used);
		++textures->used;
	}
	slot->view = view;
	slot->copy = copy;
	slot->copy_size = copy_size;
	slot->panorama = NULL;
	slot->last_dirty = (ld_rect){0, 0, 0, 0};
	slot->dirty_version = UINT32_MAX;
	slot->generation = draw_generation_next(slot->generation);
	slot->version = 0;
	slot->live = true;
	++textures->live;
	out->index = index;
	out->generation = slot->generation;
}

// Gives back the panorama levels kept with a slot: its pixels are about to change or go.
static void draw_textures_drop_levels(const draw_textures* textures, draw_texture_slot* slot)
{
	draw_panorama_source_destroy(slot->panorama, textures->alloc);
	slot->panorama = NULL;
}

static void draw_textures_drop_frame(draw_texture_slot* slot)
{
	if (slot->release != NULL)
	{
		slot->release(slot->owner);
		slot->release = NULL;
		slot->owner = NULL;
		slot->surface = NULL;
		slot->read = NULL;
	}
}

static void draw_textures_release_slot(draw_textures* textures, draw_texture_slot* slot)
{
	draw_textures_drop_levels(textures, slot);
	draw_textures_drop_frame(slot);
	if (slot->copy != NULL)
	{
		dd_free(textures->alloc, slot->copy, slot->copy_size);
	}
	slot->copy = NULL;
	slot->copy_size = 0;
	slot->live = false;
	slot->version = 0;
	slot->dirty_version = UINT32_MAX;
	slot->last_dirty = (ld_rect){0, 0, 0, 0};
	memset(&slot->view, 0, sizeof slot->view);
	--textures->live;
}

static void draw_textures_release(draw_textures* textures, draw_texture_slot* slot)
{
	const uint32_t index = (uint32_t)(slot - textures->slots);
	draw_textures_release_slot(textures, slot);
	slot->next_free = textures->free_head;
	textures->free_head = index;
}

// ---- The instance ---------------------------------------------------------------------------------------------------

static bool draw_textures_config_ok(const draw_textures_config* config)
{
	return config != NULL && config->slots >= 1 && config->slots <= DRAW_TEXTURES_MAX_SLOTS;
}

size_t draw_textures_size(const draw_textures_config* config)
{
	size_t slots;
	size_t total;
	if (!draw_textures_config_ok(config) || !dd_mul_size(sizeof(draw_texture_slot), config->slots, &slots) ||
	    !dd_add_size(draw_textures_round(sizeof(struct draw_textures)), slots, &total) ||
	    !dd_add_size(total, DRAW_TEXTURES_ALIGN, &total))
	{
		return 0;
	}
	return total;
}

dd_status draw_textures_init(dd_slice_u8 block, const draw_textures_config* config, draw_textures** out)
{
	const size_t size = draw_textures_size(config);
	if (size == 0 || block.p == NULL || block.len < size)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t pad = (size_t)((DRAW_TEXTURES_ALIGN - ((uintptr_t)block.p & (DRAW_TEXTURES_ALIGN - 1))) &
	                            (DRAW_TEXTURES_ALIGN - 1));
	const dd_slice_u8 aligned = ld_slice_u8_sub(block, pad, block.len - pad);
	draw_textures* t = (draw_textures*)(void*)aligned.p;
	const size_t head = draw_textures_round(sizeof(struct draw_textures));
	memset(t, 0, sizeof *t);
	t->alloc = config->alloc;
	t->size = size;
	t->capacity = config->slots;
	t->free_head = draw_textures_no_free;
	t->slots = (draw_texture_slot*)(void*)ld_slice_u8_sub(aligned, head, sizeof(draw_texture_slot) * config->slots).p;
	memset(t->slots, 0, sizeof(draw_texture_slot) * config->slots);
	*out = t;
	return DD_OK;
}

dd_status draw_textures_create(const draw_textures_config* config, const dd_allocator* alloc, draw_textures** out)
{
	const size_t size = draw_textures_size(config);
	uint8_t* block;
	dd_status status;
	if (size == 0 || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = draw_textures_init(ld_slice_u8_make(block, size), config, out);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
		return status;
	}
	// An allocator's block is aligned to 8, so the instance starts it, and destroy gives back what create took.
	LD_CHECK((uint8_t*)(void*)*out == block);
	return DD_OK;
}

void draw_textures_destroy(draw_textures* textures, const dd_allocator* alloc)
{
	if (textures == NULL)
	{
		return;
	}
	draw_textures_clear(textures);
	dd_free(alloc, textures, textures->size);
}

// ---- Textures -------------------------------------------------------------------------------------------------------

dd_status draw_textures_put(draw_textures* textures, dd_image_view view, draw_texture_ref* out)
{
	draw_texture_rows rows;
	uint32_t index = 0;
	uint8_t* copy;
	LD_CHECK(textures != NULL && out != NULL);
	dd_status status = draw_texture_rows_of(&view, &rows);
	if (status != DD_OK)
	{
		return status;
	}
	if (textures->alloc == NULL)
	{
		return DD_UNSUPPORTED;
	}
	status = draw_textures_free_slot(textures, &index);
	if (status != DD_OK)
	{
		return status;
	}
	copy = (uint8_t*)dd_alloc(textures->alloc, rows.total);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	draw_textures_commit(textures, index, draw_texture_copy_rows(&view, &rows, copy), copy, rows.total, out);
	return DD_OK;
}

dd_status draw_textures_borrow(draw_textures* textures, dd_image_view view, draw_texture_ref* out)
{
	draw_texture_rows rows;
	uint32_t index = 0;
	LD_CHECK(textures != NULL && out != NULL);
	dd_status status = draw_texture_rows_of(&view, &rows);
	if (status != DD_OK)
	{
		return status;
	}
	status = draw_textures_free_slot(textures, &index);
	if (status != DD_OK)
	{
		return status;
	}
	draw_textures_commit(textures, index, draw_texture_named(&view, &rows), NULL, 0, out);
	return DD_OK;
}

static dd_status draw_textures_replace_impl(draw_textures* textures, draw_texture_ref ref, dd_image_view view,
                                            bool has_dirty, ld_rect dirty)
{
	draw_texture_rows rows;
	draw_texture_slot* slot = draw_textures_live(textures, ref);
	if (slot == NULL)
	{
		return DD_NOT_FOUND;
	}
	const dd_status status = draw_texture_rows_of(&view, &rows);
	if (status != DD_OK)
	{
		return status;
	}
	if (view.width != slot->view.width || view.height != slot->view.height || view.format != slot->view.format)
	{
		return DD_INVALID_ARGUMENT;
	}
	draw_textures_drop_levels(textures, slot);
	if (slot->copy != NULL)
	{
		// The same size and format lay the copy out alike, so it takes the new pixels where the old ones were.
		LD_CHECK(rows.total == slot->copy_size);
		slot->view = draw_texture_copy_rows(&view, &rows, slot->copy);
	}
	else
	{
		slot->view = draw_texture_named(&view, &rows);
		draw_textures_drop_frame(slot);
	}
	++slot->version;
	if (has_dirty)
	{
		const ld_rect bounds = {0, 0, view.width, view.height};
		slot->last_dirty = ld_rect_intersect(dirty, bounds);
		slot->dirty_version = slot->version;
	}
	else
	{
		slot->last_dirty = (ld_rect){0, 0, 0, 0};
		slot->dirty_version = slot->version - 1u;
	}
	return DD_OK;
}

dd_status draw_textures_replace(draw_textures* textures, draw_texture_ref ref, dd_image_view view)
{
	return draw_textures_replace_impl(textures, ref, view, false, (ld_rect){0, 0, 0, 0});
}

dd_status draw_textures_set_frame(draw_textures* textures, dd_image_view view, const void* owner,
                                  void (*release)(const void*), draw_texture_ref* ref)
{
	LD_CHECK(textures != NULL && ref != NULL);
	if (owner == NULL || release == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	draw_texture_slot* slot = draw_textures_live(textures, *ref);
	if (slot != NULL && slot->copy == NULL && slot->view.width == view.width && slot->view.height == view.height &&
	    slot->view.format == view.format)
	{
		const dd_status status = draw_textures_replace(textures, *ref, view);
		if (status != DD_OK)
		{
			return status;
		}
	}
	else
	{
		draw_texture_rows rows;
		uint32_t index = 0;
		dd_status status = draw_texture_rows_of(&view, &rows);
		if (status != DD_OK)
		{
			return status;
		}
		if (slot != NULL)
		{
			draw_textures_release(textures, slot);
		}
		status = draw_textures_free_slot(textures, &index);
		if (status != DD_OK)
		{
			return status;
		}
		draw_textures_commit(textures, index, draw_texture_named(&view, &rows), NULL, 0, ref);
		slot = &textures->slots[index];
	}
	slot->owner = owner;
	slot->release = release;
	return DD_OK;
}

dd_status draw_textures_replace_rect(draw_textures* textures, draw_texture_ref ref, dd_image_view view, ld_rect dirty)
{
	return draw_textures_replace_impl(textures, ref, view, true, dirty);
}

void draw_textures_remove(draw_textures* textures, draw_texture_ref ref)
{
	draw_texture_slot* slot = draw_textures_live(textures, ref);
	if (slot != NULL)
	{
		draw_textures_release(textures, slot);
	}
}

void draw_textures_clear(draw_textures* textures)
{
	if (textures == NULL)
	{
		return;
	}
	textures->free_head = draw_textures_no_free;
	for (uint32_t i = textures->used; i-- > 0;)
	{
		draw_texture_slot* slot = &textures->slots[i];
		if (slot->live)
		{
			draw_textures_release_slot(textures, slot);
		}
		slot->generation = draw_generation_next(slot->generation);
		slot->next_free = textures->free_head;
		textures->free_head = i;
	}
}

dd_status draw_textures_set_video(draw_textures* textures, void* surface, int32_t width, int32_t height,
                                  const dd_image_view* (*read)(void*), const void* owner, void (*release)(const void*),
                                  draw_texture_ref* ref)
{
	if (textures == NULL || surface == NULL || width <= 0 || height <= 0 || read == NULL || owner == NULL ||
	    release == NULL || ref == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	draw_texture_slot* slot = draw_textures_live(textures, *ref);
	if (slot != NULL && slot->surface != NULL && slot->view.width == width && slot->view.height == height)
	{
		draw_textures_drop_levels(textures, slot);
		draw_textures_drop_frame(slot);
		++slot->version;
		slot->dirty_version = slot->version - 1u;
	}
	else
	{
		if (slot != NULL)
		{
			draw_textures_release(textures, slot);
		}
		uint32_t index = 0;
		const dd_status status = draw_textures_free_slot(textures, &index);
		if (status != DD_OK)
		{
			return status;
		}
		const dd_image_view info = {.width = width, .height = height, .format = DD_PIXEL_BGRX8};
		draw_textures_commit(textures, index, info, NULL, 0, ref);
		slot = &textures->slots[index];
	}
	slot->owner = owner;
	slot->release = release;
	slot->surface = surface;
	slot->read = read;
	return DD_OK;
}

void* draw_textures_video(const draw_textures* textures, draw_texture_ref ref)
{
	const draw_texture_slot* slot = draw_textures_live(textures, ref);
	return slot != NULL ? slot->surface : NULL;
}

const dd_image_view* draw_textures_get(const draw_textures* textures, draw_texture_ref ref)
{
	const draw_texture_slot* slot = draw_textures_live(textures, ref);
	if (slot == NULL)
	{
		return NULL;
	}
	return slot->read != NULL ? slot->read(slot->surface) : &slot->view;
}

const dd_image_view* draw_textures_info(const draw_textures* textures, draw_texture_ref ref)
{
	const draw_texture_slot* slot = draw_textures_live(textures, ref);
	return slot != NULL ? &slot->view : NULL;
}

uint32_t draw_textures_version(const draw_textures* textures, draw_texture_ref ref)
{
	const draw_texture_slot* slot = draw_textures_live(textures, ref);
	return slot != NULL ? slot->version : 0;
}

bool draw_textures_dirty(const draw_textures* textures, draw_texture_ref ref, uint32_t since_version, ld_rect* out)
{
	const draw_texture_slot* slot = draw_textures_live(textures, ref);
	if (slot == NULL || out == NULL)
	{
		return false;
	}
	if (since_version + 1u == slot->version && slot->dirty_version == slot->version)
	{
		*out = slot->last_dirty;
		return true;
	}
	return false;
}

dd_status draw_textures_panorama_levels(const draw_textures* textures, draw_texture_ref ref, dd_arena* scratch,
                                        const draw_panorama_levels** out)
{
	// The levels are a cache the table keeps, not a change to a texture: the table is const to the raster that asks.
	draw_texture_slot* slot = draw_textures_live(textures, ref);
	LD_CHECK(scratch != NULL && out != NULL);
	if (slot == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (slot->panorama == NULL)
	{
		dd_status status;
		if (textures->alloc == NULL)
		{
			return DD_UNSUPPORTED;
		}
		const dd_image_view* view = draw_textures_get(textures, ref);
		if (view == NULL)
		{
			return DD_IO;
		}
		status = draw_panorama_source_create(*view, textures->alloc, scratch, &slot->panorama);
		if (status != DD_OK)
		{
			slot->panorama = NULL;
			return status == DD_INVALID_ARGUMENT ? DD_UNSUPPORTED : status;
		}
	}
	*out = draw_panorama_source_levels(slot->panorama);
	return DD_OK;
}

size_t draw_textures_count(const draw_textures* textures)
{
	return textures != NULL ? textures->live : 0;
}

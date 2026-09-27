// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A page grows by raising its logical side, at first within the pixels it holds, then, in an atlas made by create, by
// moving into a block of twice the side; a glyph keeps its place in its page, so slots stay good. An atlas in the
// caller's block holds its pages at their largest side from the start and never allocates. Pass one owns every write:
// resolve packs and rotates nothing it has not been asked to.

#include "libdesktop/draw/atlas.h"

#include <string.h>

enum
{
	ATLAS_COVERAGE = 0,
	ATLAS_COLOUR = 1,
	ATLAS_FORMATS = 2,
	ATLAS_GENERATIONS = 2,
	ATLAS_ALIGN = 16,
	ATLAS_DEFAULT_SIDE = 512,
	ATLAS_MAX_SIDE = 4096,
	ATLAS_MIN_SIDE = 16,
	ATLAS_MAX_ENTRIES = 1048576,
	ATLAS_MAX_HOLD = 64 // the most frame begins a generation is held full before it is retired
};

typedef struct atlas_entry
{
	uint64_t key; // the face and glyph; zero marks an unused entry
	ld_rect rect;
	int32_t left;
	int32_t top;
	draw_glyph_format format;
	uint32_t draws;    // zero for a glyph that draws nothing or that the atlas refuses
	dd_status refused; // DD_OK, or why the atlas will never hold the glyph: it is remembered, not asked for again
} atlas_entry;

typedef struct atlas_page
{
	uint8_t* pixels; // held rows of held pixels, or null where the atlas keeps no page of the format
	int32_t held;    // the side the pixels have room for, at least side
	int32_t side;
	int32_t cur_x;
	int32_t cur_y;
	int32_t row_h;
	bool overflow;
	ld_rect dirty;
} atlas_page;

struct draw_atlas
{
	const draw_text_host* host;
	const dd_allocator* alloc; // create's, which a page grows from; null for an atlas in the caller's block
	void* owned_block;         // the block create took, which the atlas's alignment may have moved it into
	size_t owned_size;
	uint32_t max_side[ATLAS_FORMATS];
	uint32_t initial_side[ATLAS_FORMATS];
	uint32_t max_glyph;
	uint32_t entries;
	uint32_t count[ATLAS_GENERATIONS];
	uint32_t gen;
	uint64_t epoch;
	// A generation that fills in the frame it began, with glyphs that frame still wanted left out, has a working set
	// larger than itself: retiring it at once would drop the glyphs that frame drew and copy the rest forward every
	// frame. It is held full instead, for a hold that doubles each time it happens again, up to ATLAS_MAX_HOLD; a frame
	// begin that finds the generation not full ends the doubling.
	bool fresh;       // the current generation began at the last frame begin
	bool short_frame; // since the last frame begin, a glyph found no room in the current generation
	uint32_t hold;    // frame begins left before a full generation is retired
	uint32_t backoff; // the hold the next fill of a fresh generation takes
	atlas_entry* table[ATLAS_GENERATIONS];
	atlas_page page[ATLAS_FORMATS][ATLAS_GENERATIONS];
	uint8_t* scratch;
	size_t scratch_len;
};

// The regions of a block, in bytes from its aligned start.
typedef struct atlas_plan
{
	size_t head;
	size_t tables;
	size_t scratch;
	size_t pages[ATLAS_FORMATS];
	size_t total;
	uint32_t side_max[ATLAS_FORMATS];
	uint32_t glyph_max;
	uint32_t entries;
} atlas_plan;

static size_t atlas_round(const size_t n)
{
	return (n + (ATLAS_ALIGN - 1)) & ~(size_t)(ATLAS_ALIGN - 1);
}

static bool atlas_power_of_two(const uint32_t v)
{
	return v != 0 && (v & (v - 1)) == 0;
}

static uint32_t atlas_format_index(const draw_glyph_format format, bool* ok)
{
	*ok = true;
	if (format == DRAW_GLYPH_COVERAGE)
	{
		return ATLAS_COVERAGE;
	}
	if (format == DRAW_GLYPH_COLOUR)
	{
		return ATLAS_COLOUR;
	}
	*ok = false;
	return ATLAS_COVERAGE;
}

static uint32_t atlas_bytes_per_pixel(const uint32_t index)
{
	return index == ATLAS_COLOUR ? 4u : 1u;
}

static size_t atlas_stride(const uint32_t index, const atlas_page* page)
{
	return (size_t)page->held * atlas_bytes_per_pixel(index);
}

static size_t atlas_held_bytes(const uint32_t index, const atlas_page* page)
{
	return atlas_stride(index, page) * (size_t)page->held;
}

// The bytes of a page its packing has written: the rows up to the bottom of its current row, at its stride.
static size_t atlas_used_bytes(const uint32_t index, const atlas_page* page)
{
	const int32_t rows = page->cur_y + page->row_h;
	return (size_t)(rows < page->side ? rows : page->side) * atlas_stride(index, page);
}

// The configuration with its defaults filled in and every limit checked.
static dd_status atlas_check(const draw_atlas_config* config, draw_atlas_config* valid)
{
	if (config == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*valid = *config;
	if (valid->initial_side == 0)
	{
		valid->initial_side = valid->max_side < ATLAS_DEFAULT_SIDE ? valid->max_side : ATLAS_DEFAULT_SIDE;
	}
	if (!atlas_power_of_two(valid->max_side) || valid->max_side < ATLAS_MIN_SIDE || valid->max_side > ATLAS_MAX_SIDE)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (valid->colour_max_side != 0 &&
	    (!atlas_power_of_two(valid->colour_max_side) || valid->colour_max_side < ATLAS_MIN_SIDE ||
	     valid->colour_max_side > ATLAS_MAX_SIDE))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!atlas_power_of_two(valid->initial_side) || valid->initial_side > valid->max_side)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (valid->max_glyph_side == 0 || valid->max_glyph_side > valid->max_side)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!atlas_power_of_two(valid->entries) || valid->entries < 16 || valid->entries > ATLAS_MAX_ENTRIES)
	{
		return DD_INVALID_ARGUMENT;
	}
	return DD_OK;
}

// The regions a block of this configuration holds, its pages among them or left to be allocated on their own. Returns
// false when the sizes do not fit size_t.
static bool atlas_plan_of(const draw_atlas_config* valid, const bool pages, atlas_plan* plan)
{
	const uint32_t colour = valid->colour_max_side;
	const uint32_t glyph = valid->max_glyph_side;
	size_t cov = 0;
	size_t col = 0;
	size_t scratch_side = 0;
	size_t total = 0;
	memset(plan, 0, sizeof *plan);
	plan->side_max[ATLAS_COVERAGE] = valid->max_side;
	plan->side_max[ATLAS_COLOUR] = colour;
	plan->glyph_max = valid->max_glyph_side;
	plan->entries = valid->entries;
	plan->head = atlas_round(sizeof(struct draw_atlas));
	if (!dd_mul_size(sizeof(atlas_entry), (size_t)valid->entries * ATLAS_GENERATIONS, &plan->tables))
	{
		return false;
	}
	plan->tables = atlas_round(plan->tables);
	scratch_side = glyph != 0 ? glyph : 1u;
	if (!dd_mul_size(scratch_side * scratch_side, 4u, &plan->scratch))
	{
		return false;
	}
	plan->scratch = atlas_round(plan->scratch);
	if (pages)
	{
		if (!dd_mul_size((size_t)valid->max_side * valid->max_side, ATLAS_GENERATIONS, &cov))
		{
			return false;
		}
		plan->pages[ATLAS_COVERAGE] = atlas_round(cov);
	}
	if (pages && colour != 0)
	{
		if (!dd_mul_size((size_t)colour * colour * 4u, ATLAS_GENERATIONS, &col))
		{
			return false;
		}
		plan->pages[ATLAS_COLOUR] = atlas_round(col);
	}
	total = plan->head;
	if (!dd_add_size(total, plan->tables, &total))
	{
		return false;
	}
	if (!dd_add_size(total, plan->scratch, &total))
	{
		return false;
	}
	if (!dd_add_size(total, plan->pages[ATLAS_COVERAGE], &total))
	{
		return false;
	}
	if (!dd_add_size(total, plan->pages[ATLAS_COLOUR], &total))
	{
		return false;
	}
	if (!dd_add_size(total, ATLAS_ALIGN, &total))
	{
		return false;
	}
	plan->total = total;
	return true;
}

size_t draw_atlas_size(const draw_atlas_config* config)
{
	draw_atlas_config valid;
	atlas_plan plan;
	if (atlas_check(config, &valid) != DD_OK || !atlas_plan_of(&valid, true, &plan))
	{
		return 0;
	}
	return plan.total;
}

// Carves the atlas out of block, which holds the plan's bytes, and fills in its empty state.
static void atlas_carve(draw_atlas* a, const atlas_plan* plan, const draw_atlas_config* valid, const dd_slice_u8 block)
{
	size_t at = plan->head;
	const size_t table_bytes = (size_t)plan->entries * sizeof(atlas_entry);
	memset(a, 0, sizeof *a);
	for (uint32_t g = 0; g < ATLAS_GENERATIONS; ++g)
	{
		a->table[g] = (atlas_entry*)(void*)ld_slice_u8_sub(block, at + g * table_bytes, table_bytes).p;
	}
	memset(ld_slice_u8_sub(block, plan->head, plan->tables).p, 0, plan->tables);
	at = plan->head + plan->tables;
	a->scratch = ld_slice_u8_sub(block, at, plan->scratch).p;
	a->scratch_len = plan->scratch;
	at += plan->scratch;
	a->max_glyph = valid->max_glyph_side;
	a->entries = valid->entries;
	a->max_side[ATLAS_COVERAGE] = valid->max_side;
	a->max_side[ATLAS_COLOUR] = valid->colour_max_side;
	a->initial_side[ATLAS_COVERAGE] = valid->initial_side;
	a->initial_side[ATLAS_COLOUR] = valid->colour_max_side != 0 && valid->initial_side > valid->colour_max_side
	                                    ? valid->colour_max_side
	                                    : valid->initial_side;
	for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
	{
		const size_t per_gen = plan->pages[f] / ATLAS_GENERATIONS;
		for (uint32_t g = 0; g < ATLAS_GENERATIONS; ++g)
		{
			atlas_page* page = &a->page[f][g];
			page->side = (int32_t)a->initial_side[f];
			if (per_gen != 0)
			{
				page->pixels = ld_slice_u8_sub(block, at + g * per_gen, per_gen).p;
				page->held = (int32_t)a->max_side[f];
				memset(page->pixels, 0, per_gen);
			}
		}
		at += plan->pages[f];
	}
	a->epoch = 1;
	a->gen = 0;
}

static dd_status atlas_setup(const dd_slice_u8 block, const draw_text_host* host, const draw_atlas_config* valid,
                             const dd_allocator* alloc, draw_atlas** out)
{
	atlas_plan plan;
	uintptr_t addr = (uintptr_t)block.p;
	size_t pad = (size_t)((ATLAS_ALIGN - (addr & (ATLAS_ALIGN - 1))) & (ATLAS_ALIGN - 1));
	dd_slice_u8 aligned;
	draw_atlas* a = NULL;
	if (!atlas_plan_of(valid, alloc == NULL, &plan))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (block.len < plan.total)
	{
		return DD_INVALID_ARGUMENT;
	}
	aligned = ld_slice_u8_sub(block, pad, block.len - pad);
	a = (draw_atlas*)(void*)aligned.p;
	atlas_carve(a, &plan, valid, aligned);
	a->host = host;
	if (alloc != NULL)
	{
		a->alloc = alloc;
		a->owned_block = block.p;
		a->owned_size = block.len;
	}
	*out = a;
	return DD_OK;
}

dd_status draw_atlas_init(const dd_slice_u8 block, const draw_text_host* host, const draw_atlas_config* config,
                          draw_atlas** out)
{
	draw_atlas_config valid;
	dd_status status = DD_OK;
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = NULL;
	if (host == NULL || block.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = atlas_check(config, &valid);
	if (status != DD_OK)
	{
		return status;
	}
	return atlas_setup(block, host, &valid, NULL, out);
}

// Gives a page room for side rows of side pixels, moving what it holds. False, changing nothing, when the allocator
// refuses.
static bool atlas_hold(draw_atlas* a, const uint32_t index, atlas_page* page, const int32_t side)
{
	atlas_page grown = *page;
	size_t used = 0;
	if (side <= page->held)
	{
		return true;
	}
	grown.held = side;
	grown.pixels = (uint8_t*)dd_alloc(a->alloc, atlas_held_bytes(index, &grown));
	if (grown.pixels == NULL)
	{
		return false;
	}
	memset(grown.pixels, 0, atlas_held_bytes(index, &grown));
	if (page->pixels != NULL)
	{
		const size_t from = atlas_stride(index, page);
		const size_t to = atlas_stride(index, &grown);
		used = atlas_used_bytes(index, page) / from;
		for (size_t y = 0; y < used; ++y)
		{
			memcpy(grown.pixels + y * to, page->pixels + y * from, from);
		}
		dd_free(a->alloc, page->pixels, atlas_held_bytes(index, page));
	}
	*page = grown;
	return true;
}

dd_status draw_atlas_create(const draw_text_host* host, const draw_atlas_config* config, const dd_allocator* alloc,
                            draw_atlas** out)
{
	draw_atlas_config valid;
	atlas_plan plan;
	dd_status status = DD_OK;
	draw_atlas* atlas = NULL;
	uint8_t* block = NULL;
	size_t total = 0;
	if (out == NULL || host == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = atlas_check(config, &valid);
	if (status != DD_OK)
	{
		return status;
	}
	*out = NULL;
	if (!atlas_plan_of(&valid, false, &plan))
	{
		return DD_INVALID_ARGUMENT;
	}
	total = plan.total;
	block = (uint8_t*)dd_alloc(alloc, total);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = atlas_setup(ld_slice_u8_make(block, total), host, &valid, alloc, &atlas);
	if (status != DD_OK)
	{
		dd_free(alloc, block, total);
		return status;
	}
	for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
	{
		for (uint32_t g = 0; g < ATLAS_GENERATIONS && atlas->max_side[f] != 0; ++g)
		{
			if (!atlas_hold(atlas, f, &atlas->page[f][g], atlas->page[f][g].side))
			{
				draw_atlas_destroy(atlas, alloc);
				return DD_NO_MEMORY;
			}
		}
	}
	*out = atlas;
	return DD_OK;
}

void draw_atlas_destroy(draw_atlas* atlas, const dd_allocator* alloc)
{
	if (atlas == NULL || atlas->alloc == NULL)
	{
		return;
	}
	for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
	{
		for (uint32_t g = 0; g < ATLAS_GENERATIONS; ++g)
		{
			dd_free(alloc, atlas->page[f][g].pixels, atlas_held_bytes(f, &atlas->page[f][g]));
		}
	}
	dd_free(alloc, atlas->owned_block, atlas->owned_size);
}

static uint64_t atlas_key(const draw_face face, const uint32_t glyph)
{
	return ((uint64_t)face << 32) | (uint64_t)glyph;
}

static uint32_t atlas_slot_of(const uint64_t key, const uint32_t mask)
{
	uint64_t h = key;
	h ^= h >> 33;
	h *= UINT64_C(0xff51afd7ed558ccd);
	h ^= h >> 33;
	return (uint32_t)h & mask;
}

// The entry for key in generation g, or null.
static atlas_entry* atlas_find_entry(const draw_atlas* a, const uint32_t g, const uint64_t key)
{
	const uint32_t mask = a->entries - 1;
	uint32_t i = atlas_slot_of(key, mask);
	for (uint32_t probes = 0; probes < a->entries; ++probes)
	{
		atlas_entry* e = &a->table[g][i];
		if (e->key == 0)
		{
			return NULL;
		}
		if (e->key == key)
		{
			return e;
		}
		i = (i + 1) & mask;
	}
	return NULL;
}

// Stores entry in generation g. False when the generation is at its limit of three quarters, which keeps probes short.
static bool atlas_store(draw_atlas* a, const uint32_t g, const atlas_entry* entry)
{
	const uint32_t mask = a->entries - 1;
	uint32_t i = 0;
	if ((uint64_t)a->count[g] * 4u >= (uint64_t)a->entries * 3u)
	{
		return false;
	}
	i = atlas_slot_of(entry->key, mask);
	while (a->table[g][i].key != 0)
	{
		i = (i + 1) & mask;
	}
	a->table[g][i] = *entry;
	++a->count[g];
	return true;
}

static void atlas_dirty(atlas_page* page, const ld_rect r)
{
	page->dirty = ld_rect_union(page->dirty, r);
}

// Places a w by h piece in the current page of a format, growing the page when it can. False when it cannot be placed.
static bool atlas_pack(draw_atlas* a, const uint32_t index, const int32_t w, const int32_t h, ld_rect* at)
{
	atlas_page* page = &a->page[index][a->gen];
	const int32_t limit = (int32_t)a->max_side[index];
	if (w > limit || h > limit)
	{
		return false;
	}
	for (;;)
	{
		if (page->cur_x + w > page->side)
		{
			page->cur_x = 0;
			page->cur_y += page->row_h;
			page->row_h = 0;
		}
		if (page->cur_x + w <= page->side && page->cur_y + h <= page->side)
		{
			at->left = page->cur_x;
			at->top = page->cur_y;
			at->right = page->cur_x + w;
			at->bottom = page->cur_y + h;
			page->cur_x += w;
			if (h > page->row_h)
			{
				page->row_h = h;
			}
			return true;
		}
		if (page->side >= limit)
		{
			page->overflow = true;
			return false;
		}
		{
			const int32_t side = page->side * 2 > limit ? limit : page->side * 2;
			if (!atlas_hold(a, index, page, side))
			{
				// Full at the side it has, so its generation is retired rather than left refusing glyphs.
				page->overflow = true;
				return false;
			}
			page->side = side;
			++a->epoch;
		}
	}
}

// Copies a rectangle of pixels from page of generation src to page of generation dst, both of one format.
static void atlas_copy(draw_atlas* a, const uint32_t index, const uint32_t src, const uint32_t dst, const ld_rect from,
                       const ld_rect to)
{
	const size_t bpp = atlas_bytes_per_pixel(index);
	const size_t row = (size_t)(from.right - from.left) * bpp;
	const atlas_page* source = &a->page[index][src];
	const atlas_page* target = &a->page[index][dst];
	for (int32_t y = 0; y < from.bottom - from.top; ++y)
	{
		const size_t s = (size_t)(from.top + y) * atlas_stride(index, source) + (size_t)from.left * bpp;
		const size_t d = (size_t)(to.top + y) * atlas_stride(index, target) + (size_t)to.left * bpp;
		memcpy(target->pixels + d, source->pixels + s, row);
	}
	atlas_dirty(&a->page[index][dst], to);
}

static atlas_entry atlas_entry_of(const uint64_t key, const ld_rect rect, const int32_t left, const int32_t top,
                                  const draw_glyph_format format, const uint32_t draws)
{
	atlas_entry e;
	e.key = key;
	e.rect = rect;
	e.left = left;
	e.top = top;
	e.format = format;
	e.draws = draws;
	e.refused = DD_OK;
	return e;
}

static draw_atlas_slot atlas_slot_from(const atlas_entry* e, const uint32_t page)
{
	draw_atlas_slot slot;
	slot.rect = e->draws != 0 ? e->rect : (ld_rect){0, 0, 0, 0};
	slot.left = e->left;
	slot.top = e->top;
	slot.format = e->format;
	slot.page = page;
	return slot;
}

// Remembers in generation g that the atlas will never hold a glyph, so neither the host nor the frame asks again:
// find answers it as a glyph that draws nothing, and resolve answers why. Returns why.
static dd_status atlas_refuse(draw_atlas* a, const uint32_t g, const uint64_t key, const draw_glyph_format format,
                              const dd_status why, draw_atlas_slot* out)
{
	atlas_entry entry = atlas_entry_of(key, (ld_rect){0, 0, 0, 0}, 0, 0, format, 0);
	entry.refused = why;
	if (atlas_store(a, g, &entry))
	{
		*out = atlas_slot_from(&entry, g);
	}
	return why;
}

dd_status draw_atlas_find(const draw_atlas* atlas, const draw_face face, const uint32_t glyph, draw_atlas_slot* out)
{
	const uint64_t key = atlas_key(face, glyph);
	const atlas_entry* e = NULL;
	if (atlas == NULL || out == NULL || face == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	e = atlas_find_entry(atlas, atlas->gen, key);
	if (e != NULL)
	{
		*out = atlas_slot_from(e, atlas->gen);
		return DD_OK;
	}
	e = atlas_find_entry(atlas, atlas->gen ^ 1u, key);
	if (e != NULL)
	{
		*out = atlas_slot_from(e, atlas->gen ^ 1u);
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

// Resolves a glyph the current generation lacks: promoted from the previous generation when it is there, else
// rasterised.
static dd_status atlas_resolve_missing(draw_atlas* a, const draw_face face, const uint32_t glyph, draw_atlas_slot* out)
{
	const uint64_t key = atlas_key(face, glyph);
	const uint32_t cur = a->gen;
	const uint32_t old = cur ^ 1u;
	const atlas_entry* from = atlas_find_entry(a, old, key);
	draw_glyph_raster raster;
	bool format_ok = false;
	uint32_t index = 0;
	ld_rect at;
	atlas_entry entry;
	dd_status status = DD_OK;
	const bool full = (uint64_t)a->count[cur] * 4u >= (uint64_t)a->entries * 3u;
	if (from != NULL)
	{
		const atlas_entry copy = *from;
		if (copy.draws == 0)
		{
			entry = copy;
			if (!full && atlas_store(a, cur, &entry))
			{
				*out = atlas_slot_from(&entry, cur);
				return entry.refused;
			}
			*out = atlas_slot_from(&copy, old);
			return copy.refused;
		}
		index = copy.format == DRAW_GLYPH_COLOUR ? ATLAS_COLOUR : ATLAS_COVERAGE;
		if (!full && atlas_pack(a, index, copy.rect.right - copy.rect.left, copy.rect.bottom - copy.rect.top, &at))
		{
			atlas_copy(a, index, old, cur, copy.rect, at);
			entry = atlas_entry_of(key, at, copy.left, copy.top, copy.format, 1);
			if (atlas_store(a, cur, &entry))
			{
				*out = atlas_slot_from(&entry, cur);
				return DD_OK;
			}
		}
		// The current generation has no room: the glyph draws from the older, whose pixels stay until it is retired.
		a->short_frame = true;
		*out = atlas_slot_from(&copy, old);
		return DD_OK;
	}
	if (full)
	{
		a->short_frame = true;
		return DD_LIMIT;
	}

	memset(&raster, 0, sizeof raster);
	raster.pixels = ld_slice_u8_make(a->scratch, a->scratch_len);
	status = a->host->glyph(a->host->ctx, face, glyph, &raster);
	if (status == DD_TOO_SMALL)
	{
		status = DD_LIMIT; // larger than the scratch the largest glyph fits
	}
	if (status != DD_OK)
	{
		// Memory may be found next time; any other failure would happen again.
		return status == DD_NO_MEMORY ? status : atlas_refuse(a, cur, key, DRAW_GLYPH_COVERAGE, status, out);
	}
	index = atlas_format_index(raster.format, &format_ok);
	if (!format_ok)
	{
		return atlas_refuse(a, cur, key, DRAW_GLYPH_COVERAGE, DD_UNSUPPORTED, out);
	}
	if (raster.width <= 0 || raster.height <= 0)
	{
		entry = atlas_entry_of(key, (ld_rect){0, 0, 0, 0}, raster.left, raster.top, raster.format, 0);
		if (!atlas_store(a, cur, &entry))
		{
			return DD_LIMIT;
		}
		*out = atlas_slot_from(&entry, cur);
		return DD_OK;
	}
	if (index == ATLAS_COLOUR && a->max_side[ATLAS_COLOUR] == 0)
	{
		return atlas_refuse(a, cur, key, raster.format, DD_UNSUPPORTED, out);
	}
	{
		const uint32_t max_side = index == ATLAS_COLOUR && a->max_side[ATLAS_COLOUR] < a->max_glyph
		                              ? a->max_side[ATLAS_COLOUR]
		                              : a->max_glyph;
		const int32_t limit = (int32_t)max_side;
		if (raster.width > limit || raster.height > limit)
		{
			return atlas_refuse(a, cur, key, raster.format, DD_LIMIT, out);
		}
	}
	if (!atlas_pack(a, index, raster.width, raster.height, &at))
	{
		a->short_frame = true;
		return DD_LIMIT;
	}
	{
		const size_t bpp = atlas_bytes_per_pixel(index);
		const size_t row = (size_t)raster.width * bpp;
		const atlas_page* page = &a->page[index][cur];
		for (int32_t y = 0; y < raster.height; ++y)
		{
			const size_t d = (size_t)(at.top + y) * atlas_stride(index, page) + (size_t)at.left * bpp;
			memcpy(page->pixels + d, a->scratch + (size_t)y * row, row);
		}
	}
	atlas_dirty(&a->page[index][cur], at);
	entry = atlas_entry_of(key, at, raster.left, raster.top, raster.format, 1);
	if (!atlas_store(a, cur, &entry))
	{
		return DD_LIMIT;
	}
	*out = atlas_slot_from(&entry, cur);
	return DD_OK;
}

dd_status draw_atlas_resolve(draw_atlas* atlas, const draw_face face, const uint32_t glyph, draw_atlas_slot* out)
{
	const atlas_entry* e = NULL;
	if (atlas == NULL || out == NULL || face == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	e = atlas_find_entry(atlas, atlas->gen, atlas_key(face, glyph));
	if (e != NULL)
	{
		*out = atlas_slot_from(e, atlas->gen);
		return e->refused;
	}
	return atlas_resolve_missing(atlas, face, glyph, out);
}

dd_status draw_atlas_page(const draw_atlas* atlas, const draw_glyph_format format, const uint32_t page,
                          dd_image_view* out)
{
	bool ok = false;
	const uint32_t index = atlas_format_index(format, &ok);
	if (atlas == NULL || out == NULL || !ok || page >= ATLAS_GENERATIONS)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (index == ATLAS_COLOUR && atlas->max_side[ATLAS_COLOUR] == 0)
	{
		return DD_UNSUPPORTED;
	}
	memset(out, 0, sizeof *out);
	out->pixels = atlas->page[index][page].pixels;
	out->stride = (ptrdiff_t)atlas_stride(index, &atlas->page[index][page]);
	out->width = atlas->page[index][page].side;
	out->height = atlas->page[index][page].side;
	out->format = index == ATLAS_COVERAGE ? DD_PIXEL_GRAY8 : DD_PIXEL_BGRA8;
	out->orientation = DD_ORIENTATION_TOP_LEFT;
	return DD_OK;
}

uint64_t draw_atlas_epoch(const draw_atlas* atlas)
{
	return atlas != NULL ? atlas->epoch : 0;
}

ld_rect draw_atlas_take_dirty(draw_atlas* atlas, const draw_glyph_format format, const uint32_t page)
{
	bool ok = false;
	const uint32_t index = atlas_format_index(format, &ok);
	ld_rect r = {0, 0, 0, 0};
	if (atlas == NULL || !ok || page >= ATLAS_GENERATIONS)
	{
		return r;
	}
	r = atlas->page[index][page].dirty;
	atlas->page[index][page].dirty = (ld_rect){0, 0, 0, 0};
	return r;
}

void draw_atlas_frame_begin(draw_atlas* atlas)
{
	bool overflow = false;
	bool fresh;
	bool short_frame;
	uint32_t next = 0;
	if (atlas == NULL)
	{
		return;
	}
	fresh = atlas->fresh;
	short_frame = atlas->short_frame;
	atlas->fresh = false;
	atlas->short_frame = false;
	for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
	{
		overflow = overflow || atlas->page[f][atlas->gen].overflow;
	}
	if (!overflow && (uint64_t)atlas->count[atlas->gen] * 4u < (uint64_t)atlas->entries * 3u)
	{
		atlas->hold = 0;
		atlas->backoff = 0;
		return;
	}
	if (atlas->hold > 0)
	{
		--atlas->hold;
		return;
	}
	if (fresh && short_frame)
	{
		atlas->backoff = atlas->backoff == 0                    ? 1u
		                 : atlas->backoff * 2u > ATLAS_MAX_HOLD ? (uint32_t)ATLAS_MAX_HOLD
		                                                        : atlas->backoff * 2u;
		atlas->hold = atlas->backoff - 1u;
		return;
	}

	// The older generation is dropped whole: its entries go, and its pages are reused for the newer one.
	next = atlas->gen ^ 1u;
	memset(atlas->table[next], 0, (size_t)atlas->entries * sizeof(atlas_entry));
	atlas->count[next] = 0;
	for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
	{
		atlas_page* page = &atlas->page[f][next];
		if (page->pixels != NULL)
		{
			memset(page->pixels, 0, atlas_used_bytes(f, page));
		}
		page->side = (int32_t)atlas->initial_side[f];
		page->cur_x = 0;
		page->cur_y = 0;
		page->row_h = 0;
		page->overflow = false;
		page->dirty = (ld_rect){0, 0, 0, 0};
	}
	atlas->gen = next;
	atlas->fresh = true;
	++atlas->epoch;
}

void draw_atlas_forget(draw_atlas* atlas)
{
	if (atlas == NULL)
	{
		return;
	}
	for (uint32_t g = 0; g < ATLAS_GENERATIONS; ++g)
	{
		memset(atlas->table[g], 0, (size_t)atlas->entries * sizeof(atlas_entry));
		atlas->count[g] = 0;
		for (uint32_t f = 0; f < ATLAS_FORMATS; ++f)
		{
			atlas_page* page = &atlas->page[f][g];
			if (page->pixels != NULL)
			{
				memset(page->pixels, 0, atlas_used_bytes(f, page));
			}
			page->side = (int32_t)atlas->initial_side[f];
			page->cur_x = 0;
			page->cur_y = 0;
			page->row_h = 0;
			page->overflow = false;
			page->dirty = (ld_rect){0, 0, 0, 0};
		}
	}
	atlas->fresh = false;
	atlas->short_frame = false;
	atlas->hold = 0;
	atlas->backoff = 0;
	++atlas->epoch;
}

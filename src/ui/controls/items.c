// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the collection engine (items.h). Geometry first - a grid of cells under section headings, worked out from
// the sections alone, and a flow of lines walked from an anchor - then the selection, kept in each record's state byte
// with the keyboard's cursor and the anchor a range extends from held by key, and what moves it: clicks, the keys,
// type-ahead and a band dragged across the records; renaming in place, dragging out and dropping in; the range that
// shows, the snapshot's rows and the agent's actions; and the pieces of painting the kinds share. A record's
// state is its byte, and the walks keep their place in the collection's state; the one allocation is its cache
// (cache_open), which the engine does without where it is refused.

#include "controls_internal.h"
#include "items.h"

#include "libdesktop/text/case.h"

#include <math.h>
#include <string.h>

/* What a press fell on, and what it waits for: ui_items.pressed_on. */
enum
{
	PRESS_DEFER = 0x01,     /* the selection is settled at the release, unless the press becomes a drag */
	PRESS_ALONE = 0x02,     /* the record was the selection alone: a slow second click on its title renames it */
	PRESS_TITLE = 0x04,     /* the press was on its title */
	PRESS_SECONDARY = 0x08, /* the secondary button: the context menu, at the release */
	PRESS_SELECTED = 0x10,
	GALLERY_DRAG_PX = 5,
	GALLERY_SCROLL_EDGE = 40
};

static const dd_string comma = DD_STR(", ");
static const dd_string colon = DD_STR(": ");

/* ---- Records -------------------------------------------------------------------------------------------------- */

static dd_string no_text(void)
{
	return dd_string_make(NULL, 0);
}

/* The positions a binding shows; none for a binding of no records. */
static uint32_t positions(const ui_binding* b)
{
	return b->records != NULL && b->fields != NULL ? ui_binding_count(b) : 0;
}

static bool has_state(const ui_binding* b)
{
	return b->records != NULL && ui_binding_field(b, UI_USE_STATE, 0) != NULL;
}

uint8_t* ui_items_record(const ui_binding* b, uint32_t position)
{
	return ui_binding_at(b, ui_binding_record(b, position));
}

uint64_t ui_items_key(const ui_binding* b, uint32_t position)
{
	return ui_record_key(b, ui_items_record(b, position));
}

uint8_t ui_items_state(const ui_binding* b, uint32_t position)
{
	return ui_record_state(b, ui_items_record(b, position));
}

bool ui_items_selected(const ui_items* items, const ui_binding* b, uint32_t position)
{
	if (!has_state(b))
	{
		return items->focus != 0 && ui_items_key(b, position) == items->focus;
	}
	return (ui_items_state(b, position) & UI_ITEM_SELECTED) != 0;
}

/* ---- The engine's blocks -------------------------------------------------------------------------------------- */

enum
{
	INDEX_LEAST = 64, /* fewer positions than this are looked for by a scan: an index is no faster */
	SELECTED_KEYS = 16,
	MARK_EVERY = 256 /* a flow keeps a mark before every this many lines */
};

/* Where a flow's walk stood before a line: the top of its block, and the kind's walk state. */
typedef struct flow_mark
{
	float y;
	uint32_t walk;
} flow_mark;

struct ui_items_cache
{
	const dd_allocator* alloc;
	/* The key index: a slot holds a position + 1, placed by its key's hash; 0 is empty. Built for one binding,
	   whose records, order, ring and generation it names, and built again for another. */
	uint32_t* slots;
	uint32_t slot_count; /* a power of two */
	bool indexed;
	const void* records;
	const uint32_t* order;
	uint32_t count;
	uint32_t order_count;
	uint32_t ring_first;
	uint32_t generation;
	/* The selection's keys while there are few: what a click's clear walks in place of every record. */
	uint64_t keys[SELECTED_KEYS];
	uint32_t key_count;
	bool keys_over; /* more are selected than it holds, or which is not known */
	/* A flow's marks: marks[i] stands before line i * MARK_EVERY; the first mark_count are good, for the shape
	   below. */
	flow_mark* marks;
	uint32_t mark_cap;
	uint32_t mark_count;
	float shape_width;
	float shape_pad;
	uint32_t shape_walk;
	uint32_t shape_lines;
	uint64_t shape_metrics;
	/* Each line as the last whole walk took it, where the kind's metrics let a flow be kept between layouts: its
	   block's height, the walk after it, and whether its record was open. */
	float* sizes;
	uint32_t* walks;
	uint8_t* opens;
	uint32_t line_cap;
	bool lines_known;
	float total; /* the extent, while lines_known */
	/* The kind's own block: what it keeps between calls, good while kind_known. */
	void* kind;
	size_t kind_size;
	bool kind_known;
};

static void* cache_alloc(const ui_items_cache* m, size_t size)
{
	return m->alloc->alloc(m->alloc->ctx, size);
}

static void cache_free(const ui_items_cache* m, void* p, size_t size)
{
	if (p != NULL)
	{
		m->alloc->free(m->alloc->ctx, p, size);
	}
}

static void cache_drop_lines(ui_items_cache* m)
{
	cache_free(m, m->sizes, (size_t)m->line_cap * sizeof *m->sizes);
	cache_free(m, m->walks, (size_t)m->line_cap * sizeof *m->walks);
	cache_free(m, m->opens, (size_t)m->line_cap * sizeof *m->opens);
	m->sizes = NULL;
	m->walks = NULL;
	m->opens = NULL;
	m->line_cap = 0;
	m->lines_known = false;
}

/* The engine's blocks, from the context's allocator, the first time a collection is shown or bound; none where the
   allocator refuses, and the engine does without. */
static void cache_open(ui_ctx* c, ui_items* it)
{
	const dd_allocator* a = c->scratch != NULL ? c->scratch->alloc : NULL;
	ui_items_cache* m;
	if (it->cache != NULL || a == NULL)
	{
		return;
	}
	m = (ui_items_cache*)a->alloc(a->ctx, sizeof *m);
	if (m != NULL)
	{
		memset(m, 0, sizeof *m);
		m->alloc = a;
		m->keys_over = true;
	}
	it->cache = m;
}

void ui_items_close(ui_items* items)
{
	ui_items_cache* m = items->cache;
	if (m == NULL)
	{
		return;
	}
	cache_free(m, m->slots, (size_t)m->slot_count * sizeof *m->slots);
	cache_free(m, m->marks, (size_t)m->mark_cap * sizeof *m->marks);
	cache_drop_lines(m);
	cache_free(m, m->kind, m->kind_size);
	items->cache = NULL;
	m->alloc->free(m->alloc->ctx, m, sizeof *m);
}

static uint32_t key_slot(uint64_t key, uint32_t mask)
{
	return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 32) & mask;
}

static bool index_current(const ui_items_cache* m, const ui_binding* b)
{
	return m->indexed && m->records == b->records && m->order == b->order && m->count == b->count &&
	       m->order_count == b->order_count && m->ring_first == b->ring_first && m->generation == b->generation;
}

static bool index_build(ui_items_cache* m, const ui_binding_reader* r)
{
	const ui_binding* b = r->binding;
	uint32_t want = INDEX_LEAST;
	uint32_t mask;
	m->indexed = false;
	while (want < r->positions && want < 0x40000000u)
	{
		want <<= 1;
	}
	want <<= 1;
	if (m->slot_count != want)
	{
		cache_free(m, m->slots, (size_t)m->slot_count * sizeof *m->slots);
		m->slots = (uint32_t*)cache_alloc(m, (size_t)want * sizeof *m->slots);
		m->slot_count = m->slots != NULL ? want : 0;
		if (m->slots == NULL)
		{
			return false;
		}
	}
	memset(m->slots, 0, (size_t)want * sizeof *m->slots);
	mask = want - 1;
	for (uint32_t p = 0; p < r->positions; ++p)
	{
		const uint64_t key = ui_reader_key(r, ui_reader_at(r, p));
		uint32_t s;
		if (key == 0)
		{
			continue;
		}
		for (s = key_slot(key, mask); m->slots[s] != 0; s = (s + 1) & mask)
		{
		}
		m->slots[s] = p + 1;
	}
	m->records = b->records;
	m->order = b->order;
	m->count = b->count;
	m->order_count = b->order_count;
	m->ring_first = b->ring_first;
	m->generation = b->generation;
	m->indexed = true;
	return true;
}

uint32_t ui_items_find(const ui_items* items, uint64_t key)
{
	const ui_binding* b = &items->binding;
	const uint32_t n = positions(b);
	ui_items_cache* m = items->cache;
	ui_binding_reader r;
	if (key == 0 || n == 0)
	{
		return UINT32_MAX;
	}
	if (m == NULL || n < INDEX_LEAST)
	{
		return ui_binding_find(b, key, items->focus_at);
	}
	r = ui_binding_read(b);
	if (!index_current(m, b) && !index_build(m, &r))
	{
		return ui_binding_find(b, key, items->focus_at);
	}
	/* Each slot's key is read again from its record: a hit is what is bound now. A key is an identity, which the
	   application changes in place only with ui_changed for every record or a binding again. */
	for (uint32_t s = key_slot(key, m->slot_count - 1); m->slots[s] != 0; s = (s + 1) & (m->slot_count - 1))
	{
		const uint32_t p = m->slots[s] - 1;
		if (p < r.positions && ui_reader_key(&r, ui_reader_at(&r, p)) == key)
		{
			return p;
		}
	}
	return UINT32_MAX;
}

/* The selection's keys: one selected or let go. */
static void keys_note(ui_items* it, uint64_t key, bool on)
{
	ui_items_cache* m = it->cache;
	if (m == NULL || m->keys_over)
	{
		return;
	}
	for (uint32_t i = 0; i < m->key_count; ++i)
	{
		if (m->keys[i] == key)
		{
			if (!on)
			{
				m->keys[i] = m->keys[m->key_count - 1];
				m->key_count -= 1;
			}
			return;
		}
	}
	if (on)
	{
		if (m->key_count < SELECTED_KEYS)
		{
			m->keys[m->key_count++] = key;
		}
		else
		{
			m->keys_over = true;
		}
	}
}

void ui_items_forget(ui_items* items)
{
	if (items->cache != NULL)
	{
		items->cache->indexed = false;
		items->cache->kind_known = false;
	}
}

void* ui_items_kind_block(ui_items* items, size_t size, bool* fresh)
{
	ui_items_cache* m = items->cache;
	*fresh = true;
	if (m == NULL || size == 0)
	{
		return NULL;
	}
	if (m->kind_size != size)
	{
		cache_free(m, m->kind, m->kind_size);
		m->kind = cache_alloc(m, size);
		m->kind_size = m->kind != NULL ? size : 0;
		m->kind_known = false;
	}
	if (m->kind != NULL)
	{
		*fresh = !m->kind_known;
		m->kind_known = true;
	}
	return m->kind;
}

void ui_items_kind_stale(ui_items* items)
{
	if (items->cache != NULL)
	{
		items->cache->kind_known = false;
	}
}

static void keys_reset(ui_items* it, bool over)
{
	if (it->cache != NULL)
	{
		it->cache->key_count = 0;
		it->cache->keys_over = over;
	}
}

/* Sets or clears bits of a record's state byte, writing it only where it changes. */
static void mark(const ui_binding* b, uint8_t* record, uint8_t bits, bool on)
{
	const uint8_t was = ui_record_state(b, record);
	const uint8_t now = on ? (uint8_t)(was | bits) : (uint8_t)(was & (uint8_t)~bits);
	if (now != was)
	{
		ui_record_set_state(b, record, now);
	}
}

dd_string ui_items_title(ui_ctx* c, const ui_binding* b, uint32_t position)
{
	const ui_field* f = ui_binding_field(b, UI_USE_TITLE, 0);
	if (f == NULL || position >= positions(b))
	{
		return no_text();
	}
	return ui_field_string(c, b, f, ui_items_record(b, position));
}

/* Whether a field is read out with its record: what shows of it beside its title. */
static bool described(const ui_field* f)
{
	if ((f->flags & UI_FIELD_HIDDEN) != 0)
	{
		return false;
	}
	switch (f->use)
	{
	case UI_USE_SUBTITLE:
	case UI_USE_BODY:
	case UI_USE_ASPECT:
	case UI_USE_COLUMN:
	case UI_USE_VALUE:
	case UI_USE_TIME:
	case UI_USE_OPEN:
	case UI_USE_HIGH:
	case UI_USE_LOW:
	case UI_USE_CLOSE:
	case UI_USE_VOLUME:
	case UI_USE_GROUP:
	case UI_USE_RATING:
	case UI_USE_BADGE:
	case UI_USE_CHECK: return true;
	default: return false;
	}
}

/* Takes back what was added to a buffer since it held len bytes. */
static void buf_cut(ld_string_buf* out, size_t len)
{
	if (len < out->len)
	{
		out->len = len;
		if (out->p != NULL)
		{
			out->p[len] = 0;
		}
	}
}

void ui_items_describe(ui_ctx* c, const ui_binding* b, uint32_t position, ld_string_buf* out)
{
	const uint8_t* record;
	uint64_t key;
	uint32_t i;
	if (position >= positions(b))
	{
		return;
	}
	record = ui_items_record(b, position);
	key = ui_record_key(b, record);
	for (i = 0; i < b->field_count; ++i)
	{
		const ui_field* f = &b->fields[i];
		const size_t before = out->len;
		size_t value_at;
		dd_string label;
		if (!described(f))
		{
			continue;
		}
		if (out->len != 0)
		{
			ld_string_buf_add(out, comma);
		}
		label = f->label != 0 ? ui_ctx_string(c, f->label) : f->text;
		if (label.len != 0 && f->use != UI_USE_BODY)
		{
			ld_string_buf_add(out, label);
			ld_string_buf_add(out, colon);
		}
		value_at = out->len;
		ui_field_format(c, b, f, record, key, out);
		if (out->len == value_at)
		{
			buf_cut(out, before);
		}
	}
}

bool ui_items_can_rename(const ui_items_call* k)
{
	const ui_binding* b = &k->items->binding;
	const ui_field* f;
	if (positions(b) == 0 || (k->control->flags & UI_READ_ONLY) != 0)
	{
		return false;
	}
	f = ui_binding_field(b, UI_USE_TITLE, 0);
	return f != NULL && (f->flags & UI_FIELD_EDIT) != 0 && ui_def_buffer(k->c, k->d).len > 1;
}

/* ---- A grid: cells under section headings --------------------------------------------------------------------- */

/* A section as a grid lays it out, worked out from the sections before it. */
typedef struct grid_section
{
	uint32_t index;
	uint32_t first;
	uint32_t count;
	uint32_t rows;  /* rows of cells that show: none for a closed section */
	float top;      /* its heading's top, in the content's dips */
	float rows_top; /* its first row's */
	float bottom;   /* where the next section's heading starts */
	bool closed;
	bool headed;
} grid_section;

static uint32_t grid_columns(const ui_items_geo* g)
{
	return g->columns != 0 ? g->columns : 1;
}

static uint32_t grid_sections(const ui_items_geo* g)
{
	return g->binding->section_count != 0 ? g->binding->section_count : 1;
}

static float grid_pitch(const ui_items_geo* g)
{
	return g->cell_height + g->gap_y;
}

static void grid_load(const ui_items_geo* g, uint32_t index, float top, grid_section* s)
{
	const ui_binding* b = g->binding;
	const uint32_t columns = grid_columns(g);
	s->index = index;
	s->top = top;
	if (b->section_count == 0)
	{
		s->first = 0;
		s->count = positions(b);
		s->closed = false;
		s->headed = false;
	}
	else
	{
		const ui_section* section = &b->sections[index];
		s->first = section->first;
		s->count = section->count;
		s->closed = (section->flags & UI_SECTION_COLLAPSED) != 0;
		s->headed = g->heading > 0.0f;
	}
	s->rows = s->closed ? 0 : s->count / columns + (s->count % columns != 0 ? 1u : 0u);
	s->rows_top = top + (s->headed ? g->heading : 0.0f);
	s->bottom = s->rows_top + (float)s->rows * grid_pitch(g);
	if (index + 1 < grid_sections(g))
	{
		s->bottom += g->section_gap;
	}
}

static void grid_start(const ui_items_geo* g, grid_section* s)
{
	grid_load(g, 0, g->pad, s);
}

static bool grid_next(const ui_items_geo* g, grid_section* s)
{
	if (s->index + 1 >= grid_sections(g))
	{
		return false;
	}
	grid_load(g, s->index + 1, s->bottom, s);
	return true;
}

static bool grid_open(const grid_section* s)
{
	return !s->closed && s->count != 0;
}

static ld_rectf grid_cell(const ui_items_geo* g, const grid_section* s, uint32_t position)
{
	const uint32_t columns = grid_columns(g);
	const uint32_t i = position - s->first;
	const uint32_t row = i / columns;
	const uint32_t column = i % columns;
	const int64_t dx = g->centered_strip ? (int64_t)column - g->center_column : (int64_t)column;
	return ui_rectf(g->inset + (float)dx * (g->cell_width + g->gap_x), s->rows_top + (float)row * grid_pitch(g),
	                g->cell_width, g->cell_height);
}

static ui_items_spot grid_record_spot(const ui_items_geo* g, const grid_section* s, uint32_t position)
{
	ui_items_spot spot;
	spot.kind = UI_ITEMS_SPOT_RECORD;
	spot.position = position;
	spot.section = g->binding->section_count != 0 ? s->index : UINT32_MAX;
	spot.depth = 0;
	spot.rect = grid_cell(g, s, position);
	return spot;
}

static ui_items_spot grid_heading_spot(const ui_items_geo* g, const grid_section* s)
{
	ui_items_spot spot;
	spot.kind = UI_ITEMS_SPOT_HEADING;
	spot.position = s->first;
	spot.section = s->index;
	spot.depth = 0;
	spot.rect = ui_rectf(0.0f, s->top, g->width, g->heading);
	return spot;
}

static float grid_extent(const ui_items_geo* g)
{
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more)
	{
		more = grid_next(g, &s);
	}
	return s.bottom + g->pad;
}

/* The row of a section that holds content y, held to its rows; and the column that holds x, held to the columns. */
static uint32_t grid_row_at(const ui_items_geo* g, const grid_section* s, float y)
{
	const float pitch = grid_pitch(g);
	float row;
	if (s->rows == 0 || pitch <= 0.0f || y <= s->rows_top)
	{
		return 0;
	}
	row = (y - s->rows_top) / pitch;
	return row < (float)s->rows ? (uint32_t)row : s->rows - 1;
}

static uint32_t grid_column_at(const ui_items_geo* g, float x)
{
	const float pitch = g->cell_width + g->gap_x;
	const uint32_t columns = grid_columns(g);
	if (pitch <= 0.0f)
	{
		return g->centered_strip ? (g->center_column < columns ? g->center_column : 0) : 0;
	}
	if (g->centered_strip)
	{
		const double column = (double)g->center_column + floor(((double)x - (double)g->inset) / (double)pitch);
		return column <= 0.0 ? 0 : column < (double)columns ? (uint32_t)column : columns - 1;
	}
	float column;
	if (x <= g->inset)
	{
		return 0;
	}
	column = (x - g->inset) / pitch;
	return column < (float)columns ? (uint32_t)column : columns - 1;
}

static void grid_visit(const ui_items_geo* g, ld_rectf content, ui_items_visit_fn* fn, void* ctx)
{
	const float top = content.y;
	const float bottom = content.y + content.height;
	const uint32_t columns = grid_columns(g);
	const float pitch = grid_pitch(g);
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more && s.top < bottom)
	{
		if (s.bottom > top)
		{
			if (s.headed)
			{
				const ui_items_spot spot = grid_heading_spot(g, &s);
				if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
				{
					return;
				}
			}
			if (s.rows != 0 && pitch > 0.0f && bottom > s.rows_top)
			{
				const uint32_t r0 = grid_row_at(g, &s, top);
				const uint32_t r1 = grid_row_at(g, &s, bottom);
				const uint32_t c0 = g->centered_strip ? grid_column_at(g, content.x) : 0;
				const uint32_t c1 = g->centered_strip ? grid_column_at(g, content.x + content.width) : columns - 1;
				uint32_t r;
				for (r = r0; r <= r1; ++r)
				{
					uint32_t column;
					for (column = c0; column <= c1; ++column)
					{
						const uint32_t i = r * columns + column;
						ui_items_spot spot;
						if (i >= s.count)
						{
							break;
						}
						spot = grid_record_spot(g, &s, s.first + i);
						if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
						{
							return;
						}
					}
				}
			}
		}
		more = grid_next(g, &s);
	}
}

static void grid_each(const ui_items_geo* g, uint32_t from, uint32_t to, ui_items_visit_fn* fn, void* ctx)
{
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more)
	{
		if (grid_open(&s) && s.first <= to && s.first + s.count > from)
		{
			uint32_t p = from > s.first ? from : s.first;
			const uint32_t end = to < s.first + s.count - 1 ? to : s.first + s.count - 1;
			for (; p <= end; ++p)
			{
				const ui_items_spot spot = grid_record_spot(g, &s, p);
				if (!fn(ctx, &spot))
				{
					return;
				}
			}
		}
		more = grid_next(g, &s);
	}
}

/* The section that holds position, with the open sections of records before and after it; false where none holds
   it. */
static bool grid_around(const ui_items_geo* g, uint32_t position, grid_section* before, grid_section* at,
                        grid_section* after, bool* has_before, bool* has_after)
{
	grid_section s;
	bool more = true;
	bool found = false;
	memset(before, 0, sizeof *before);
	memset(at, 0, sizeof *at);
	memset(after, 0, sizeof *after);
	*has_before = false;
	*has_after = false;
	grid_start(g, &s);
	while (more)
	{
		if (!found && position >= s.first && position - s.first < s.count)
		{
			*at = s;
			found = true;
		}
		else if (grid_open(&s))
		{
			if (!found)
			{
				*before = s;
				*has_before = true;
			}
			else
			{
				*after = s;
				*has_after = true;
				return true;
			}
		}
		more = grid_next(g, &s);
	}
	return found;
}

static bool grid_rect(const ui_items_geo* g, uint32_t position, ld_rectf* out)
{
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more)
	{
		if (position >= s.first && position - s.first < s.count)
		{
			if (s.closed)
			{
				return false;
			}
			*out = grid_cell(g, &s, position);
			return true;
		}
		more = grid_next(g, &s);
	}
	return false;
}

static ui_items_spot grid_hit(const ui_items_geo* g, ld_pointf at)
{
	const uint32_t columns = grid_columns(g);
	ui_items_spot none;
	grid_section s;
	bool more = true;
	memset(&none, 0, sizeof none);
	none.section = UINT32_MAX;
	grid_start(g, &s);
	while (more && s.top <= at.y)
	{
		if (at.y < s.bottom)
		{
			if (s.headed && at.y < s.rows_top)
			{
				return grid_heading_spot(g, &s);
			}
			if (s.rows != 0 && (g->centered_strip || at.x >= g->inset) && at.y >= s.rows_top)
			{
				const uint32_t i = grid_row_at(g, &s, at.y) * columns + grid_column_at(g, at.x);
				if (i < s.count)
				{
					const ui_items_spot spot = grid_record_spot(g, &s, s.first + i);
					if (ld_rectf_contains(spot.rect, at))
					{
						return spot;
					}
				}
			}
			return none;
		}
		more = grid_next(g, &s);
	}
	return none;
}

static uint32_t grid_nearest(const ui_items_geo* g, ld_pointf at)
{
	const uint32_t columns = grid_columns(g);
	uint32_t found = UINT32_MAX;
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more)
	{
		if (grid_open(&s))
		{
			uint32_t i = grid_row_at(g, &s, at.y) * columns + grid_column_at(g, at.x);
			if (i >= s.count)
			{
				i = s.count - 1;
			}
			found = s.first + i;
			if (at.y < s.bottom)
			{
				return found;
			}
		}
		more = grid_next(g, &s);
	}
	return found;
}

static uint32_t grid_end(const ui_items_geo* g, bool last)
{
	uint32_t found = UINT32_MAX;
	grid_section s;
	bool more = true;
	grid_start(g, &s);
	while (more)
	{
		if (grid_open(&s))
		{
			if (!last)
			{
				return s.first;
			}
			found = s.first + s.count - 1;
		}
		more = grid_next(g, &s);
	}
	return found;
}

/* One step across, forward or back, to the next position that shows; UINT32_MAX at an end. */
static uint32_t grid_across(const ui_items_geo* g, uint32_t position, bool forward)
{
	grid_section before;
	grid_section at;
	grid_section after;
	bool has_before;
	bool has_after;
	if (!grid_around(g, position, &before, &at, &after, &has_before, &has_after))
	{
		return UINT32_MAX;
	}
	if (forward)
	{
		if (!at.closed && position + 1 < at.first + at.count)
		{
			return position + 1;
		}
		return has_after ? after.first : UINT32_MAX;
	}
	if (!at.closed && position > at.first)
	{
		return position - 1;
	}
	return has_before ? before.first + before.count - 1 : UINT32_MAX;
}

/* One row down or up, keeping the column where the row it comes to has one. */
static uint32_t grid_down(const ui_items_geo* g, uint32_t position, bool forward)
{
	const uint32_t columns = grid_columns(g);
	grid_section before;
	grid_section at;
	grid_section after;
	bool has_before;
	bool has_after;
	uint32_t i;
	uint32_t row;
	uint32_t column;
	if (!grid_around(g, position, &before, &at, &after, &has_before, &has_after))
	{
		return UINT32_MAX;
	}
	i = position - at.first;
	row = i / columns;
	column = i % columns;
	if (forward)
	{
		if (!at.closed && row + 1 < at.rows)
		{
			const uint32_t j = i + columns < at.count ? i + columns : at.count - 1;
			return at.first + j;
		}
		if (has_after)
		{
			return after.first + (column < after.count ? column : after.count - 1);
		}
		return UINT32_MAX;
	}
	if (!at.closed && row > 0)
	{
		return position - columns;
	}
	if (has_before)
	{
		const uint32_t j = (before.rows - 1) * columns + column;
		return before.first + (j < before.count ? j : before.count - 1);
	}
	return UINT32_MAX;
}

/* ---- A flow: lines of their own heights, walked ---------------------------------------------------------------- */

/* Where a walk stands: the position whose block - its heading, then its line - starts at y, and the kind's walk state
   before it. */
typedef struct flow_cursor
{
	uint32_t position;
	uint32_t walk;
	float y;
} flow_cursor;

static flow_cursor flow_origin(const ui_items_geo* g)
{
	flow_cursor f;
	f.position = 0;
	f.walk = g->walk;
	f.y = g->pad;
	return f;
}

static uint32_t flow_lines(const ui_items_geo* g)
{
	return positions(g->binding) + (g->trailing_heading ? 1u : 0u);
}

/* Whether the marks were walked for this flow's shape. */
static bool marks_fit(const ui_items_cache* m, const ui_items_geo* g)
{
	return m != NULL && m->mark_count != 0 && m->shape_width == g->width && m->shape_pad == g->pad &&
	       m->shape_walk == g->walk && m->shape_lines == flow_lines(g) && m->shape_metrics == g->metrics;
}

/* Where a walk to content y and position starts: the latest of the marks and the anchor that lies at or before both,
   else the origin. */
static flow_cursor flow_start(const ui_items_geo* g, float y, uint32_t position)
{
	const ui_items* it = g->items;
	const ui_items_cache* m = it != NULL ? it->cache : NULL;
	flow_cursor best = flow_origin(g);
	if (marks_fit(m, g) && m->marks[0].y <= y)
	{
		uint32_t lo = 0;
		uint32_t hi = m->mark_count - 1;
		if (position / MARK_EVERY < hi)
		{
			hi = position / MARK_EVERY;
		}
		while (lo < hi)
		{
			const uint32_t mid = lo + (hi - lo + 1) / 2;
			if (m->marks[mid].y <= y)
			{
				lo = mid;
			}
			else
			{
				hi = mid - 1;
			}
		}
		best.position = lo * MARK_EVERY;
		best.walk = m->marks[lo].walk;
		best.y = m->marks[lo].y;
	}
	if (it != NULL && it->anchor_at != 0 && it->anchor_at < flow_lines(g) && it->anchor_y <= y &&
	    it->anchor_at <= position && it->anchor_at > best.position)
	{
		best.position = it->anchor_at;
		best.walk = it->anchor_walk;
		best.y = it->anchor_y;
	}
	return best;
}

/* The latest mark before position: where a walk back past position's start begins; the origin for none. */
static flow_cursor flow_before(const ui_items_geo* g, uint32_t position)
{
	const ui_items_cache* m = g->items != NULL ? g->items->cache : NULL;
	flow_cursor f = flow_origin(g);
	if (position != 0 && marks_fit(m, g))
	{
		uint32_t i = (position - 1) / MARK_EVERY;
		if (i >= m->mark_count)
		{
			i = m->mark_count - 1;
		}
		f.position = i * MARK_EVERY;
		f.walk = m->marks[i].walk;
		f.y = m->marks[i].y;
	}
	return f;
}

/* The line of the cursor's position, and the cursor moved past its block. */
static ui_items_line flow_take(const ui_items_geo* g, flow_cursor* f)
{
	ui_items_line line;
	uint32_t walk = f->walk;
	LD_CHECK(g->line != NULL);
	g->line(g->line_ctx, f->position, &walk, &line);
	f->walk = walk;
	f->y += line.heading + line.height;
	f->position += 1;
	return line;
}

static void flow_keep(const ui_items_geo* g, flow_cursor anchor)
{
	if (g->items != NULL)
	{
		g->items->anchor_at = anchor.position;
		g->items->anchor_walk = anchor.walk;
		g->items->anchor_y = anchor.y;
	}
}

static ui_items_spot flow_spot(const ui_items_geo* g, uint32_t kind, flow_cursor at, const ui_items_line* line)
{
	ui_items_spot spot;
	spot.kind = kind;
	spot.position = at.position;
	spot.section = line->group;
	spot.depth = line->depth;
	if (kind == UI_ITEMS_SPOT_HEADING)
	{
		spot.rect = ui_rectf(0.0f, at.y, g->width, line->heading);
	}
	else
	{
		spot.rect = ui_rectf(0.0f, at.y + line->heading, g->width, line->height);
	}
	return spot;
}

static void anchor_reset(ui_items* items)
{
	items->anchor_at = 0;
	items->anchor_walk = 0;
	items->anchor_y = 0.0f;
}

void ui_items_flow_reset(ui_items* items)
{
	anchor_reset(items);
	if (items->cache != NULL)
	{
		items->cache->mark_count = 0;
		items->cache->lines_known = false;
	}
}

/* A line changed at position: the marks at or before it hold, and a walk resumes from the last of them. */
static void flow_reset_from(ui_items* items, uint32_t position)
{
	ui_items_cache* m = items->cache;
	if (items->anchor_at > position)
	{
		anchor_reset(items);
	}
	if (m != NULL)
	{
		if (m->mark_count > position / MARK_EVERY + 1)
		{
			m->mark_count = position / MARK_EVERY + 1;
		}
		m->lines_known = false;
	}
}

/* What a line holds of its record's bits: whether it is open, and whether it shows. */
static uint8_t flow_open(const ui_items_geo* g, uint32_t position, const ui_items_line* line)
{
	const bool open = position < positions(g->binding) && has_state(g->binding) &&
	                  (ui_items_state(g->binding, position) & UI_ITEM_EXPANDED) != 0;
	return (uint8_t)((open ? 1u : 0u) | (line->height > 0.0f ? 2u : 0u));
}

static bool cache_marks(ui_items_cache* m, uint32_t need)
{
	if (m->mark_cap < need)
	{
		uint32_t cap = m->mark_cap != 0 ? m->mark_cap : 16;
		while (cap < need)
		{
			cap *= 2;
		}
		cache_free(m, m->marks, (size_t)m->mark_cap * sizeof *m->marks);
		m->mark_count = 0;
		m->marks = (flow_mark*)cache_alloc(m, (size_t)cap * sizeof *m->marks);
		m->mark_cap = m->marks != NULL ? cap : 0;
	}
	return m->marks != NULL;
}

static bool cache_lines(ui_items_cache* m, uint32_t need)
{
	if (m->line_cap < need || m->sizes == NULL)
	{
		uint32_t cap = 256;
		while (cap < need)
		{
			cap *= 2;
		}
		cache_drop_lines(m);
		m->mark_count = 0;
		m->line_cap = cap; /* what a refusal part way frees the others by */
		m->sizes = (float*)cache_alloc(m, (size_t)cap * sizeof *m->sizes);
		m->walks = (uint32_t*)cache_alloc(m, (size_t)cap * sizeof *m->walks);
		m->opens = (uint8_t*)cache_alloc(m, (size_t)cap * sizeof *m->opens);
		if (m->sizes == NULL || m->walks == NULL || m->opens == NULL)
		{
			cache_drop_lines(m);
			return false;
		}
	}
	return true;
}

/* The flow's extent: every line walked, marks left along the way. Where the kind names its metrics, the lines are
   kept, so that the next asks the walk only from the first line changed since - or not at all. */
static float flow_extent(ui_items_geo* g)
{
	const uint32_t n = flow_lines(g);
	ui_items_cache* m = g->items != NULL ? g->items->cache : NULL;
	flow_cursor f = flow_origin(g);
	bool lines = false;
	if (m == NULL)
	{
		while (f.position < n)
		{
			(void)flow_take(g, &f);
		}
		if (g->items != NULL)
		{
			anchor_reset(g->items);
		}
		return f.y + g->pad;
	}
	if (g->metrics != 0 && marks_fit(m, g) && m->sizes != NULL)
	{
		if (m->lines_known)
		{
			return m->total;
		}
		f.position = (m->mark_count - 1) * MARK_EVERY;
		f.walk = m->marks[m->mark_count - 1].walk;
		f.y = m->marks[m->mark_count - 1].y;
		lines = true;
	}
	else
	{
		m->mark_count = 0;
		m->lines_known = false;
		m->shape_width = g->width;
		m->shape_pad = g->pad;
		m->shape_walk = g->walk;
		m->shape_lines = n;
		m->shape_metrics = g->metrics;
		lines = g->metrics != 0 && cache_lines(m, n);
		if (!cache_marks(m, n / MARK_EVERY + 1))
		{
			lines = false;
		}
	}
	while (f.position < n)
	{
		const uint32_t at = f.position;
		ui_items_line line;
		if (at % MARK_EVERY == 0 && m->marks != NULL)
		{
			m->marks[at / MARK_EVERY].y = f.y;
			m->marks[at / MARK_EVERY].walk = f.walk;
			m->mark_count = at / MARK_EVERY + 1;
		}
		line = flow_take(g, &f);
		if (lines)
		{
			m->sizes[at] = line.heading + line.height;
			m->walks[at] = f.walk;
			m->opens[at] = flow_open(g, at, &line);
		}
	}
	anchor_reset(g->items);
	m->total = f.y + g->pad;
	m->lines_known = lines;
	return m->total;
}

bool ui_items_changed(ui_items_geo* g, uint64_t key)
{
	ui_items* it = g->items;
	ui_items_cache* m = it != NULL ? it->cache : NULL;
	uint32_t p;
	uint32_t i;
	flow_cursor f;
	ui_items_line line;
	float delta;
	if (it == NULL)
	{
		return true;
	}
	if (key == 0 || g->metrics == 0 || !marks_fit(m, g) || !m->lines_known || m->sizes == NULL)
	{
		ui_items_flow_reset(it);
		return true;
	}
	p = ui_items_find(it, key);
	i = p != UINT32_MAX ? p / MARK_EVERY : UINT32_MAX;
	if (p == UINT32_MAX || i >= m->mark_count)
	{
		ui_items_flow_reset(it);
		return true;
	}
	f.position = i * MARK_EVERY;
	f.walk = m->marks[i].walk;
	f.y = m->marks[i].y;
	while (f.position < p)
	{
		(void)flow_take(g, &f);
	}
	line = flow_take(g, &f);
	if (flow_open(g, p, &line) != m->opens[p])
	{
		/* Opening or closing shows or hides the lines under it: after it, where they follow it; else anywhere. */
		if (g->forward)
		{
			flow_reset_from(it, p);
		}
		else
		{
			ui_items_flow_reset(it);
		}
		return true;
	}
	if (f.walk != m->walks[p])
	{
		flow_reset_from(it, p);
		return true;
	}
	delta = line.heading + line.height - m->sizes[p];
	if (delta == 0.0f)
	{
		return false;
	}
	m->sizes[p] += delta;
	m->total += delta;
	for (uint32_t j = i + 1; j < m->mark_count; ++j)
	{
		m->marks[j].y += delta;
	}
	if (it->anchor_at > p)
	{
		it->anchor_y += delta;
	}
	return true;
}

static void flow_visit(ui_items_geo* g, ld_rectf content, ui_items_visit_fn* fn, void* ctx)
{
	const uint32_t n = flow_lines(g);
	const float top = content.y;
	const float bottom = content.y + content.height;
	flow_cursor f = flow_start(g, top, UINT32_MAX);
	flow_cursor anchor = f;
	while (f.position < n && f.y < bottom)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (at.y <= top)
		{
			anchor = at;
		}
		if (f.y <= top)
		{
			continue;
		}
		if (line.heading > 0.0f)
		{
			const ui_items_spot spot = flow_spot(g, UI_ITEMS_SPOT_HEADING, at, &line);
			if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
			{
				break;
			}
		}
		if (line.height > 0.0f)
		{
			const ui_items_spot spot = flow_spot(g, UI_ITEMS_SPOT_RECORD, at, &line);
			if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
			{
				break;
			}
		}
	}
	flow_keep(g, anchor);
}

static void flow_each(ui_items_geo* g, uint32_t from, uint32_t to, ui_items_visit_fn* fn, void* ctx)
{
	const uint32_t n = positions(g->binding);
	flow_cursor f = flow_start(g, INFINITY, from);
	while (f.position < n && f.position <= to)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (at.position >= from && line.height > 0.0f)
		{
			const ui_items_spot spot = flow_spot(g, UI_ITEMS_SPOT_RECORD, at, &line);
			if (!fn(ctx, &spot))
			{
				return;
			}
		}
	}
}

static bool flow_rect(ui_items_geo* g, uint32_t position, ld_rectf* out)
{
	const uint32_t n = positions(g->binding);
	flow_cursor f = flow_start(g, INFINITY, position);
	while (f.position < n)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (at.position == position)
		{
			if (line.height <= 0.0f)
			{
				return false;
			}
			*out = flow_spot(g, UI_ITEMS_SPOT_RECORD, at, &line).rect;
			return true;
		}
	}
	return false;
}

static ui_items_spot flow_hit(ui_items_geo* g, ld_pointf p)
{
	const uint32_t n = flow_lines(g);
	flow_cursor f = flow_start(g, p.y, UINT32_MAX);
	ui_items_spot none;
	memset(&none, 0, sizeof none);
	none.section = UINT32_MAX;
	while (f.position < n && f.y <= p.y)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (p.y < f.y)
		{
			if (p.y < at.y + line.heading)
			{
				return flow_spot(g, UI_ITEMS_SPOT_HEADING, at, &line);
			}
			if (line.height > 0.0f)
			{
				return flow_spot(g, UI_ITEMS_SPOT_RECORD, at, &line);
			}
			return none;
		}
	}
	return none;
}

/* The last position that shows, from a cursor on; UINT32_MAX where none does. */
static uint32_t flow_last_from(ui_items_geo* g, flow_cursor f)
{
	const uint32_t n = positions(g->binding);
	uint32_t found = UINT32_MAX;
	while (f.position < n)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (line.height > 0.0f)
		{
			found = at.position;
		}
	}
	return found;
}

static uint32_t flow_end(ui_items_geo* g, bool last)
{
	const uint32_t n = positions(g->binding);
	flow_cursor f;
	if (last)
	{
		flow_cursor start = flow_start(g, INFINITY, UINT32_MAX);
		uint32_t found = flow_last_from(g, start);
		/* Back a mark at a time, each walked to the start before it: the last that shows may lie far back. */
		while (found == UINT32_MAX && start.position != 0)
		{
			const uint32_t to = start.position;
			start = flow_before(g, to);
			f = start;
			while (f.position < to)
			{
				const flow_cursor at = f;
				const ui_items_line line = flow_take(g, &f);
				if (line.height > 0.0f)
				{
					found = at.position;
				}
			}
		}
		return found;
	}
	f = flow_origin(g);
	while (f.position < n)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (line.height > 0.0f)
		{
			return at.position;
		}
	}
	return UINT32_MAX;
}

/* The first position after position that shows, or the last before it; UINT32_MAX where none does. */
static uint32_t flow_next(ui_items_geo* g, uint32_t position)
{
	const uint32_t n = positions(g->binding);
	flow_cursor f = flow_start(g, INFINITY, position);
	while (f.position < n)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (at.position > position && line.height > 0.0f)
		{
			return at.position;
		}
	}
	return UINT32_MAX;
}

static uint32_t flow_previous(ui_items_geo* g, uint32_t position)
{
	uint32_t found = UINT32_MAX;
	flow_cursor f = position > 0 ? flow_start(g, INFINITY, position - 1) : flow_origin(g);
	const uint32_t from = f.position;
	while (f.position < position)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (line.height > 0.0f)
		{
			found = at.position;
		}
	}
	for (uint32_t to = from; found == UINT32_MAX && to != 0;)
	{
		f = flow_before(g, to);
		const uint32_t back = f.position;
		while (f.position < to)
		{
			const flow_cursor at = f;
			const ui_items_line line = flow_take(g, &f);
			if (line.height > 0.0f)
			{
				found = at.position;
			}
		}
		to = back;
	}
	return found;
}

static uint32_t flow_nearest(ui_items_geo* g, ld_pointf p)
{
	const uint32_t n = positions(g->binding);
	flow_cursor f = flow_start(g, p.y, UINT32_MAX);
	uint32_t last = UINT32_MAX;
	while (f.position < n)
	{
		const flow_cursor at = f;
		const ui_items_line line = flow_take(g, &f);
		if (line.height > 0.0f)
		{
			last = at.position;
			if (f.y > p.y)
			{
				return last;
			}
		}
	}
	return last != UINT32_MAX ? last : flow_end(g, true);
}

/* ---- Justified rows (UI_ITEMS_ROWS) --------------------------------------------------------------------------- */

static ld_rectf rows_cell_rect(const ui_items_geo* g, const ui_items_row* row, uint32_t position)
{
	const ui_items_cell* cell = &g->row_cells[position];
	return ui_rectf(cell->x, row->y, cell->width, row->height);
}

static ui_items_spot rows_record_spot(const ui_items_geo* g, const ui_items_row* row, uint32_t position)
{
	ui_items_spot spot;
	spot.kind = UI_ITEMS_SPOT_RECORD;
	spot.position = position;
	spot.section = row->section;
	spot.depth = 0;
	spot.rect = rows_cell_rect(g, row, position);
	return spot;
}

static ui_items_spot rows_heading_spot(const ui_items_geo* g, uint32_t section, float top)
{
	ui_items_spot spot;
	spot.kind = UI_ITEMS_SPOT_HEADING;
	spot.position = g->binding->sections[section].first;
	spot.section = section;
	spot.depth = 0;
	spot.rect = ui_rectf(0.0f, top, g->width, g->heading);
	return spot;
}

static uint32_t rows_find_row(const ui_items_geo* g, uint32_t position)
{
	uint32_t lo = 0;
	uint32_t hi = g->row_count;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2u;
		const ui_items_row* r = &g->rows[mid];
		if (position < r->first)
		{
			hi = mid;
		}
		else if (position >= r->first + r->count)
		{
			lo = mid + 1u;
		}
		else
		{
			return mid;
		}
	}
	return UINT32_MAX;
}

static uint32_t rows_first_row_after(const ui_items_row* rows, uint32_t first_row, uint32_t row_count, float y)
{
	uint32_t lo = first_row;
	uint32_t hi = first_row + row_count;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2u;
		if (rows[mid].y + rows[mid].height <= y)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static uint32_t rows_nearest_in_row(const ui_items_geo* g, const ui_items_row* row, float x)
{
	uint32_t best = row->first;
	float best_dist = INFINITY;
	uint32_t i;
	for (i = 0; i < row->count; ++i)
	{
		const uint32_t pos = row->first + i;
		const ui_items_cell* cell = &g->row_cells[pos];
		const float mid = cell->x + cell->width * 0.5f;
		const float dist = fabsf(mid - x);
		if (dist < best_dist)
		{
			best_dist = dist;
			best = pos;
		}
	}
	return best;
}

static float rows_extent(const ui_items_geo* g)
{
	return g->rows_extent;
}

static uint32_t rows_first_section_after(const ui_items_row_section* sections, uint32_t count, float y)
{
	uint32_t lo = 0;
	uint32_t hi = count;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2u;
		if (sections[mid].bottom <= y)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static void rows_visit(const ui_items_geo* g, ld_rectf content, ui_items_visit_fn* fn, void* ctx)
{
	const float top = content.y;
	const float bottom = content.y + content.height;
	const bool headed = g->binding->section_count != 0 && g->heading > 0.0f;
	uint32_t s = rows_first_section_after(g->row_sections, g->row_section_count, top);
	for (; s < g->row_section_count; ++s)
	{
		const ui_items_row_section* sec = &g->row_sections[s];
		if (sec->top >= bottom)
		{
			break;
		}
		if (headed)
		{
			const ui_items_spot spot = rows_heading_spot(g, s, sec->top);
			if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
			{
				return;
			}
		}
		if (sec->row_count != 0)
		{
			const uint32_t end_r = sec->first_row + sec->row_count;
			uint32_t r = rows_first_row_after(g->rows, sec->first_row, sec->row_count, top);
			for (; r < end_r && g->rows[r].y < bottom; ++r)
			{
				const ui_items_row* row = &g->rows[r];
				uint32_t i;
				for (i = 0; i < row->count; ++i)
				{
					const ui_items_spot spot = rows_record_spot(g, row, row->first + i);
					if (ld_rectf_intersects(spot.rect, content) && !fn(ctx, &spot))
					{
						return;
					}
				}
			}
		}
	}
}

static void rows_each(const ui_items_geo* g, uint32_t from, uint32_t to, ui_items_visit_fn* fn, void* ctx)
{
	uint32_t lo = 0;
	uint32_t hi = g->row_count;
	uint32_t r;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2u;
		if (g->rows[mid].first + g->rows[mid].count <= from)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	for (r = lo; r < g->row_count && g->rows[r].first <= to; ++r)
	{
		const ui_items_row* row = &g->rows[r];
		uint32_t p = from > row->first ? from : row->first;
		const uint32_t end = to < row->first + row->count - 1u ? to : row->first + row->count - 1u;
		for (; p <= end; ++p)
		{
			const ui_items_spot spot = rows_record_spot(g, row, p);
			if (!fn(ctx, &spot))
			{
				return;
			}
		}
	}
}

static bool rows_rect(const ui_items_geo* g, uint32_t position, ld_rectf* out)
{
	const uint32_t r = rows_find_row(g, position);
	if (r == UINT32_MAX)
	{
		return false;
	}
	*out = rows_cell_rect(g, &g->rows[r], position);
	return true;
}

static ui_items_spot rows_hit(const ui_items_geo* g, ld_pointf at)
{
	const bool headed = g->binding->section_count != 0 && g->heading > 0.0f;
	ui_items_spot none;
	const uint32_t s = rows_first_section_after(g->row_sections, g->row_section_count, at.y);
	memset(&none, 0, sizeof none);
	none.section = UINT32_MAX;
	if (s < g->row_section_count)
	{
		const ui_items_row_section* sec = &g->row_sections[s];
		if (at.y >= sec->top && at.y < sec->bottom)
		{
			if (headed && at.y < sec->top + g->heading)
			{
				return rows_heading_spot(g, s, sec->top);
			}
			if (sec->row_count != 0)
			{
				const uint32_t r = rows_first_row_after(g->rows, sec->first_row, sec->row_count, at.y);
				if (r < sec->first_row + sec->row_count)
				{
					const ui_items_row* row = &g->rows[r];
					if (at.y >= row->y && at.y < row->y + row->height)
					{
						uint32_t i;
						for (i = 0; i < row->count; ++i)
						{
							const ui_items_spot spot = rows_record_spot(g, row, row->first + i);
							if (ld_rectf_contains(spot.rect, at))
							{
								return spot;
							}
						}
					}
				}
			}
		}
	}
	return none;
}

static uint32_t rows_nearest(const ui_items_geo* g, ld_pointf at)
{
	uint32_t r;
	if (g->row_count == 0)
	{
		return UINT32_MAX;
	}
	r = rows_first_row_after(g->rows, 0, g->row_count, at.y);
	if (r >= g->row_count)
	{
		r = g->row_count - 1u;
	}
	return rows_nearest_in_row(g, &g->rows[r], at.x);
}

static uint32_t rows_end(const ui_items_geo* g, bool last)
{
	const ui_items_row* r;
	if (g->row_count == 0)
	{
		return UINT32_MAX;
	}
	if (!last)
	{
		return g->rows[0].first;
	}
	r = &g->rows[g->row_count - 1u];
	return r->first + r->count - 1u;
}

static uint32_t rows_across(const ui_items_geo* g, uint32_t position, bool forward)
{
	const uint32_t r = rows_find_row(g, position);
	const ui_items_row* row;
	if (r == UINT32_MAX)
	{
		return UINT32_MAX;
	}
	row = &g->rows[r];
	if (forward)
	{
		if (position + 1u < row->first + row->count)
		{
			return position + 1u;
		}
		return r + 1u < g->row_count ? g->rows[r + 1u].first : UINT32_MAX;
	}
	if (position > row->first)
	{
		return position - 1u;
	}
	if (r > 0)
	{
		const ui_items_row* prev = &g->rows[r - 1u];
		return prev->first + prev->count - 1u;
	}
	return UINT32_MAX;
}

static uint32_t rows_down(const ui_items_geo* g, uint32_t position, bool forward)
{
	const uint32_t r = rows_find_row(g, position);
	uint32_t target;
	float x_mid;
	if (r == UINT32_MAX)
	{
		return UINT32_MAX;
	}
	if (forward)
	{
		if (r + 1u >= g->row_count)
		{
			return UINT32_MAX;
		}
		target = r + 1u;
	}
	else
	{
		if (r == 0)
		{
			return UINT32_MAX;
		}
		target = r - 1u;
	}
	x_mid = g->row_cells[position].x + g->row_cells[position].width * 0.5f;
	return rows_nearest_in_row(g, &g->rows[target], x_mid);
}

/* ---- The geometry's operations -------------------------------------------------------------------------------- */

float ui_items_extent(ui_items_geo* g)
{
	if (g->mode == UI_ITEMS_FLOW)
	{
		return flow_extent(g);
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		return rows_extent(g);
	}
	return grid_extent(g);
}

void ui_items_visit(ui_items_geo* g, ld_rectf content, ui_items_visit_fn* fn, void* ctx)
{
	if (positions(g->binding) == 0 && g->binding->section_count == 0)
	{
		return;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		flow_visit(g, content, fn, ctx);
	}
	else if (g->mode == UI_ITEMS_ROWS)
	{
		rows_visit(g, content, fn, ctx);
	}
	else
	{
		grid_visit(g, content, fn, ctx);
	}
}

void ui_items_each(ui_items_geo* g, uint32_t from, uint32_t to, ui_items_visit_fn* fn, void* ctx)
{
	if (from > to || positions(g->binding) == 0)
	{
		return;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		flow_each(g, from, to, fn, ctx);
	}
	else if (g->mode == UI_ITEMS_ROWS)
	{
		rows_each(g, from, to, fn, ctx);
	}
	else
	{
		grid_each(g, from, to, fn, ctx);
	}
}

bool ui_items_rect(ui_items_geo* g, uint32_t position, ld_rectf* out)
{
	if (position >= positions(g->binding))
	{
		return false;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		return flow_rect(g, position, out);
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		return rows_rect(g, position, out);
	}
	return grid_rect(g, position, out);
}

ui_items_spot ui_items_hit(ui_items_geo* g, ld_pointf content)
{
	if (positions(g->binding) == 0 && g->binding->section_count == 0)
	{
		ui_items_spot none;
		memset(&none, 0, sizeof none);
		none.section = UINT32_MAX;
		return none;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		return flow_hit(g, content);
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		return rows_hit(g, content);
	}
	return grid_hit(g, content);
}

uint32_t ui_items_nearest(ui_items_geo* g, ld_pointf content)
{
	if (positions(g->binding) == 0)
	{
		return UINT32_MAX;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		return flow_nearest(g, content);
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		return rows_nearest(g, content);
	}
	return grid_nearest(g, content);
}

uint32_t ui_items_end(ui_items_geo* g, bool last)
{
	if (positions(g->binding) == 0)
	{
		return UINT32_MAX;
	}
	if (g->mode == UI_ITEMS_FLOW)
	{
		return flow_end(g, last);
	}
	if (g->mode == UI_ITEMS_ROWS)
	{
		return rows_end(g, last);
	}
	return grid_end(g, last);
}

uint32_t ui_items_step(ui_items_geo* g, uint32_t position, int32_t across, int32_t down)
{
	uint32_t at = position;
	if (positions(g->binding) == 0)
	{
		return UINT32_MAX;
	}
	if (at >= positions(g->binding))
	{
		return ui_items_end(g, false);
	}
	while (across != 0 && (g->mode == UI_ITEMS_GRID || g->mode == UI_ITEMS_ROWS))
	{
		const uint32_t next = g->mode == UI_ITEMS_ROWS ? rows_across(g, at, across > 0)
		                                               : grid_across(g, at, across > 0);
		if (next == UINT32_MAX)
		{
			break;
		}
		at = next;
		across += across > 0 ? -1 : 1;
	}
	while (down != 0)
	{
		uint32_t next;
		if (g->mode == UI_ITEMS_FLOW)
		{
			next = down > 0 ? flow_next(g, at) : flow_previous(g, at);
		}
		else if (g->mode == UI_ITEMS_ROWS)
		{
			next = rows_down(g, at, down > 0);
		}
		else
		{
			next = grid_down(g, at, down > 0);
		}
		if (next == UINT32_MAX)
		{
			break;
		}
		at = next;
		down += down > 0 ? -1 : 1;
	}
	return at;
}

ld_rectf ui_items_to_view(const ui_items_geo* g, ld_rectf content)
{
	return ui_rectf(g->area.x + content.x - g->offset.x, g->area.y + content.y - g->offset.y, content.width,
	                content.height);
}

ld_pointf ui_items_to_content(const ui_items_geo* g, ld_pointf view)
{
	return ui_pointf(view.x - g->area.x + g->offset.x, view.y - g->area.y + g->offset.y);
}

/* ---- The selection -------------------------------------------------------------------------------------------- */

ui_selection ui_items_selection(const ui_items* items)
{
	ui_selection s;
	memset(&s, 0, sizeof s);
	s.focus = items->focus;
	s.anchor = items->anchor;
	s.count = items->selected;
	return s;
}

static void settle_bits(ui_items* it, bool rebound);

/* Selects or deselects a record that shows, counting the selection; whether it changed. */
static bool set_selected(ui_items* it, uint8_t* record, bool on)
{
	const ui_binding* b = &it->binding;
	const bool was = (ui_record_state(b, record) & UI_ITEM_SELECTED) != 0;
	if (was == on || !has_state(b))
	{
		return false;
	}
	mark(b, record, UI_ITEM_SELECTED, on);
	keys_note(it, ui_record_key(b, record), on);
	if (on)
	{
		it->selected += 1;
	}
	else if (it->selected > 0)
	{
		it->selected -= 1;
	}
	return true;
}

/* Deselects every record but keep's, those the order leaves out too; whether any was selected. While the selection's
   keys are known and none is hidden, it walks them; else every record. */
static bool clear_except(ui_items* it, uint64_t keep)
{
	const ui_binding* b = &it->binding;
	const ui_items_cache* m = it->cache;
	ui_binding_reader r;
	bool changed = false;
	bool kept = false;
	if (!has_state(b) || (it->selected == 0 && it->hidden_selected == 0))
	{
		return false;
	}
	if (it->hidden_selected == 0 && m != NULL && !m->keys_over)
	{
		uint64_t keys[SELECTED_KEYS];
		const uint32_t n = m->key_count;
		bool found = true;
		memcpy(keys, m->keys, sizeof keys);
		for (uint32_t i = 0; i < n; ++i)
		{
			const uint32_t p = keys[i] != keep ? ui_items_find(it, keys[i]) : UINT32_MAX;
			if (p != UINT32_MAX)
			{
				changed = set_selected(it, ui_items_record(b, p), false) || changed;
			}
			else if (keys[i] != keep)
			{
				found = false;
			}
			else
			{
				kept = true;
			}
		}
		/* The keys are the whole selection where the count agrees; else the records are walked. */
		if (found && it->selected == (kept ? 1u : 0u))
		{
			return changed;
		}
		kept = false;
	}
	r = ui_binding_read(b);
	keys_reset(it, false);
	for (uint32_t i = 0; i < r.count; ++i)
	{
		uint8_t* record = ui_reader_record(&r, i);
		const uint8_t was = ui_reader_state(&r, record);
		if ((was & UI_ITEM_SELECTED) == 0)
		{
			continue;
		}
		if (keep != 0 && ui_reader_key(&r, record) == keep)
		{
			kept = true;
			continue;
		}
		ui_reader_set_state(&r, record, (uint8_t)(was & ~UI_ITEM_SELECTED));
		changed = true;
	}
	it->selected = 0;
	it->hidden_selected = 0;
	if (kept)
	{
		keys_note(it, keep, true);
		if (ui_items_find(it, keep) != UINT32_MAX)
		{
			it->selected = 1;
		}
		else
		{
			it->hidden_selected = 1;
		}
	}
	return changed;
}

typedef struct select_walk
{
	ui_items* items;
	bool changed;
} select_walk;

static bool select_visit(void* ctx, const ui_items_spot* spot)
{
	select_walk* w = (select_walk*)ctx;
	if (set_selected(w->items, ui_items_record(&w->items->binding, spot->position), true))
	{
		w->changed = true;
	}
	return true;
}

/* Selects what shows from one position to another, either way round. */
static bool select_range(ui_items_call* k, uint32_t a, uint32_t b)
{
	select_walk w;
	w.items = k->items;
	w.changed = false;
	ui_items_each(&k->geo, a < b ? a : b, a < b ? b : a, select_visit, &w);
	return w.changed;
}

/* Moves the keyboard's cursor to key, at position. */
static bool set_focus(ui_items* it, uint64_t key, uint32_t position)
{
	const ui_binding* b = &it->binding;
	const bool changed = it->focus != key;
	if (it->focus != 0 && changed)
	{
		const uint32_t old = ui_items_find(it, it->focus);
		if (old != UINT32_MAX)
		{
			mark(b, ui_items_record(b, old), UI_ITEM_FOCUSED, false);
		}
	}
	it->focus = key;
	it->focus_at = key != 0 && position != UINT32_MAX ? position : 0;
	if (key != 0 && position != UINT32_MAX)
	{
		mark(b, ui_items_record(b, position), UI_ITEM_FOCUSED, true);
	}
	if (!has_state(b))
	{
		it->selected = key != 0 ? 1u : 0u;
	}
	return changed;
}

/* The view hears the selection, where there is an input's context to tell it through. */
static void emit_select(ui_items_call* k)
{
	ui_event e;
	if (k->input == NULL)
	{
		return;
	}
	memset(&e, 0, sizeof e);
	e.type = UI_EV_SELECT;
	e.item = k->items->focus;
	e.in.selection = ui_items_selection(k->items);
	(void)ui_emit_event(k->input, &e);
}

static void emit_context(ui_items_call* k, uint64_t key, ld_pointf at)
{
	ui_event e;
	if (k->input == NULL)
	{
		return;
	}
	memset(&e, 0, sizeof e);
	e.type = UI_EV_CONTEXT;
	e.item = key;
	e.in.point = at;
	(void)ui_emit_event(k->input, &e);
}

/* The height of the column headings pinned over a justified record's section, which cover the rows under them. */
static float pinned_band(const ui_items_call* k, uint32_t position)
{
	const ui_binding* b = &k->items->binding;
	const ui_tiles_details* spec;
	uint32_t row;
	if (k->geo.mode != UI_ITEMS_ROWS || b->section_count == 0)
	{
		return 0.0f;
	}
	row = rows_find_row(&k->geo, position);
	if (row == UINT32_MAX || k->geo.rows[row].section >= b->section_count)
	{
		return 0.0f;
	}
	spec = b->sections[k->geo.rows[row].section].details;
	if (spec == NULL || (spec->flags & UI_TILES_DETAILS_PINNED) == 0)
	{
		return 0.0f;
	}
	return (float)(spec->height != 0 ? spec->height : k->c->theme->metrics.row);
}

bool ui_items_reveal_position(ui_items_call* k, uint32_t position)
{
	ld_rectf r;
	float bottom;
	float band;
	if (k->geo.centered_strip)
	{
		if (position >= positions(&k->items->binding) || position == k->geo.center_column ||
		    ui_items_key(&k->items->binding, position) != k->items->focus)
		{
			return false;
		}
		k->geo.center_column = position;
		ui_ctx_dirty(k->c);
		return true;
	}
	if (!ui_items_rect(&k->geo, position, &r))
	{
		return false;
	}
	if (k->parent_scroll)
	{
		const bool moved = ui_ctx_reveal_in_scrolls(k->c, r);
		k->geo.area = k->control->bounds;
		return moved;
	}
	band = pinned_band(k, position);
	r.y -= band;
	r.height += band;
	/* A record of the first line shows with what is above it, and one of the last with the room below it, so that
	   revealing either scrolls to the content's end. */
	if (r.y <= k->geo.pad + k->geo.heading + 0.5f)
	{
		r.height += r.y;
		r.y = 0.0f;
	}
	bottom = (float)k->items->scroll.content.height;
	if (bottom - (r.y + r.height) <= k->geo.pad + k->geo.gap_y + 0.5f && bottom > r.y + r.height)
	{
		r.height = bottom - r.y;
	}
	if (!ui_scroller_reveal(&k->items->scroll, r))
	{
		return false;
	}
	k->geo.offset = ui_scroller_offset(&k->items->scroll);
	ui_ctx_dirty(k->c);
	return true;
}

void ui_items_reveal(ui_items_call* k, uint64_t key)
{
	const uint32_t p = ui_items_find(k->items, key);
	if (p != UINT32_MAX)
	{
		(void)ui_items_reveal_position(k, p);
		ui_items_range(k);
	}
}

void ui_items_click(ui_items_call* k, uint32_t position, uint16_t mods)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool ctrl = (mods & UI_MOD_CTRL) != 0;
	const uint64_t anchor = it->anchor;
	bool changed = false;
	uint64_t key;
	if (position >= positions(b))
	{
		return;
	}
	key = ui_items_key(b, position);
	if (has_state(b) && shift)
	{
		uint32_t from = ui_items_find(it, it->anchor);
		if (from == UINT32_MAX && !k->gallery_selection)
		{
			from = ui_items_find(it, it->focus);
		}
		if (from == UINT32_MAX)
		{
			from = position;
		}
		it->anchor = ui_items_key(b, from);
		if (!ctrl)
		{
			changed = clear_except(it, k->gallery_selection ? 0 : k->selection_pin);
		}
		changed = select_range(k, from, position) || changed;
	}
	else if (has_state(b) && ctrl)
	{
		uint8_t* r = ui_items_record(b, position);
		changed = set_selected(it, r, (ui_record_state(b, r) & UI_ITEM_SELECTED) == 0);
		it->anchor = key;
	}
	else
	{
		const bool alone = it->selected == 1 && it->hidden_selected == 0 && ui_items_selected(it, b, position);
		if (!alone)
		{
			changed = clear_except(it, k->gallery_selection ? 0 : k->selection_pin);
			changed = set_selected(it, ui_items_record(b, position), true) || changed;
		}
		it->anchor = key;
	}
	changed = set_focus(it, key, position) || changed || anchor != it->anchor;
	(void)ui_items_reveal_position(k, position);
	ui_items_range(k);
	ui_ctx_dirty(k->c);
	if (changed)
	{
		emit_select(k);
	}
}

/* Adds the record at position to the selection, and moves the cursor and the anchor to it: the agent's extend. */
static void select_add(ui_items_call* k, uint32_t position)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const uint64_t key = ui_items_key(b, position);
	bool changed = set_selected(it, ui_items_record(b, position), true);
	changed = set_focus(it, key, position) || changed || it->anchor != key;
	it->anchor = key;
	(void)ui_items_reveal_position(k, position);
	ui_items_range(k);
	ui_ctx_dirty(k->c);
	if (changed)
	{
		emit_select(k);
	}
}

/* Moves the cursor as a key does: alone with Ctrl, extending from the anchor with Shift, selecting otherwise. */
static void move_to(ui_items_call* k, uint32_t target, uint16_t mods)
{
	ui_items* it = k->items;
	if (target == UINT32_MAX)
	{
		return;
	}
	if (k->kind == UI_LIST && (k->control->flags & UI_LIST_LINKS) != 0)
	{
		(void)set_focus(it, ui_items_key(&it->binding, target), target);
		(void)ui_items_reveal_position(k, target);
		ui_items_range(k);
		ui_ctx_dirty(k->c);
		return;
	}
	if ((mods & UI_MOD_CTRL) != 0 && (mods & UI_MOD_SHIFT) == 0 && has_state(&it->binding))
	{
		const bool changed = set_focus(it, ui_items_key(&it->binding, target), target);
		(void)ui_items_reveal_position(k, target);
		ui_items_range(k);
		ui_ctx_dirty(k->c);
		if (changed)
		{
			emit_select(k);
		}
		return;
	}
	ui_items_click(k, target, mods);
}

static void select_all(ui_items_call* k)
{
	const uint32_t first = ui_items_end(&k->geo, false);
	const uint32_t last = ui_items_end(&k->geo, true);
	if (first == UINT32_MAX || !has_state(&k->items->binding))
	{
		return;
	}
	if (select_range(k, first, last))
	{
		ui_ctx_dirty(k->c);
		emit_select(k);
	}
}

/* ---- Renaming in place ---------------------------------------------------------------------------------------- */

/* Where the rename's text lies, in the view's dips; false where its record does not show. */
static bool rename_box(ui_items_call* k, ld_rectf* out)
{
	const uint32_t p = ui_items_find(k->items, k->items->renaming);
	ld_rectf r;
	if (p == UINT32_MAX || !ui_items_rect(&k->geo, p, &r))
	{
		return false;
	}
	r = ui_items_to_view(&k->geo, r);
	*out = k->title != NULL ? k->title(k, p, r) : r;
	return true;
}

/* Puts the IME at the rename's caret; where there is no input's context to say it through - a tick's, a layout's - at
   the next input. */
static void rename_ime(ui_items_call* k)
{
	ui_items* it = k->items;
	ld_rectf box;
	if (k->input == NULL)
	{
		it->due = (uint8_t)(it->due | UI_ITEMS_DUE_IME);
		return;
	}
	it->due = (uint8_t)(it->due & ~UI_ITEMS_DUE_IME);
	if (it->renaming != 0 && rename_box(k, &box))
	{
		ui_line_ime(k->input, &it->rename, ui_def_buffer(k->c, k->d), box, UI_FACE_BODY, 0);
	}
}

bool ui_items_rename_begin(ui_items_call* k, uint64_t key)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	dd_slice_u8 buffer;
	dd_string title;
	size_t n;
	size_t stem;
	size_t i;
	uint32_t p;
	if (key == 0 || !ui_items_can_rename(k))
	{
		return false;
	}
	p = ui_items_find(it, key);
	if (p == UINT32_MAX)
	{
		return false;
	}
	buffer = ui_def_buffer(k->c, k->d);
	title = ui_items_title(k->c, b, p);
	n = title.len < buffer.len - 1 ? title.len : buffer.len - 1;
	while (n > 0 && n < title.len && (title.p[n] & 0xC0u) == 0x80u)
	{
		--n;
	}
	if (n != 0)
	{
		memmove(buffer.p, title.p, n);
	}
	buffer.p[n] = 0;
	ui_line_reset(&it->rename, buffer);
	stem = it->rename.len;
	for (i = it->rename.len; i > 1; --i)
	{
		if (buffer.p[i - 1] == '.')
		{
			stem = i - 1;
			break;
		}
	}
	it->rename.anchor = 0;
	it->rename.caret = (uint32_t)stem;
	it->renaming = key;
	it->rename_at = 0.0;
	(void)ui_items_reveal_position(k, p);
	rename_ime(k);
	ui_ctx_dirty(k->c);
	return true;
}

void ui_items_rename_end(ui_items_call* k, bool commit)
{
	ui_items* it = k->items;
	const uint64_t key = it->renaming;
	dd_string text;
	uint32_t p;
	if (key == 0)
	{
		return;
	}
	it->renaming = 0;
	ui_ctx_dirty(k->c);
	if (k->input == NULL)
	{
		return;
	}
	if (!commit)
	{
		(void)ui_emit(k->input, UI_EV_CANCEL, key);
		return;
	}
	text = ui_line_text(&it->rename, ui_def_buffer(k->c, k->d));
	p = ui_items_find(it, key);
	if (p != UINT32_MAX && !dd_string_eq(text, ui_items_title(k->c, &it->binding, p)))
	{
		(void)ui_emit_text(k->input, UI_EV_RENAME, key, text);
	}
}

/* An input to the rename's line: what it did ends the rename, or draws it again. */
static void rename_input(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	ld_rectf box;
	uint32_t did;
	if (!rename_box(k, &box))
	{
		ui_items_rename_end(k, true);
		return;
	}
	did = ui_line_input(k->input, &it->rename, ui_def_buffer(k->c, k->d), ui_def_extra(k->c, k->d), box, UI_FACE_BODY,
	                    0, in);
	if ((did & UI_LINE_COMMIT) != 0)
	{
		ui_items_rename_end(k, true);
		return;
	}
	if ((did & UI_LINE_CANCEL) != 0)
	{
		ui_items_rename_end(k, false);
		return;
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(k->c);
	}
}

/* ---- What shows ----------------------------------------------------------------------------------------------- */

typedef struct range_walk
{
	uint32_t first;
	uint32_t last;
	uint32_t count;
} range_walk;

static bool range_visit(void* ctx, const ui_items_spot* spot)
{
	range_walk* r = (range_walk*)ctx;
	if (spot->kind == UI_ITEMS_SPOT_RECORD)
	{
		if (r->first == UINT32_MAX)
		{
			r->first = spot->position;
		}
		r->last = spot->position;
		r->count += 1;
	}
	return true;
}

ld_rectf ui_items_viewport(const ui_items_call* k)
{
	ld_rectf r = k->geo.area;
	if (k->parent_scroll)
	{
		r = ld_rectf_intersect(r, ui_ctx_scrollport(k->c));
	}
	const ld_pointf at = ui_items_to_content(&k->geo, ui_pointf(r.x, r.y));
	return ui_rectf(at.x, at.y, r.width, r.height);
}

/* items->shown counts the records that show; the range the view hears runs from the first to the last of them, the
   positions a closed record or group hides between them included. */
void ui_items_range(ui_items_call* k)
{
	ui_items* it = k->items;
	const ld_rectf view = ui_items_viewport(k);
	range_walk r;
	ui_range range;
	r.first = UINT32_MAX;
	r.last = UINT32_MAX;
	r.count = 0;
	ui_items_visit(&k->geo, view, range_visit, &r);
	if (it->renaming != 0)
	{
		rename_ime(k);
	}
	memset(&range, 0, sizeof range);
	range.first = r.first != UINT32_MAX ? r.first : 0;
	range.count = r.first != UINT32_MAX ? r.last - r.first + 1 : 0;
	range.total = positions(&it->binding);
	if (range.first != it->first || r.count != it->shown || range.count != it->span)
	{
		it->first = range.first;
		it->shown = r.count;
		it->span = range.count;
		it->due = (uint8_t)(it->due | UI_ITEMS_DUE_RANGE);
	}
	if ((it->due & UI_ITEMS_DUE_RANGE) == 0)
	{
		return;
	}
	if (k->input != NULL)
	{
		ui_event e;
		memset(&e, 0, sizeof e);
		e.type = UI_EV_RANGE;
		e.in.range = range;
		it->due = (uint8_t)(it->due & ~UI_ITEMS_DUE_RANGE);
		(void)ui_emit_event(k->input, &e);
	}
	else if (k->layout != NULL)
	{
		it->due = (uint8_t)(it->due & ~UI_ITEMS_DUE_RANGE);
		ui_layout_range(k->layout, range);
	}
	else
	{
		ui_ctx_relayout(k->c);
	}
}

/* ---- Type-ahead ----------------------------------------------------------------------------------------------- */

/* Whether text begins with prefix, case aside. */
static bool starts_with(dd_string text, dd_string prefix)
{
	size_t i = 0;
	size_t j = 0;
	while (j < prefix.len)
	{
		uint32_t a;
		uint32_t b;
		if (i >= text.len)
		{
			return false;
		}
		a = txt_to_lower(txt_utf8_pop(text, &i));
		b = txt_to_lower(txt_utf8_pop(prefix, &j));
		if (a != b)
		{
			return false;
		}
	}
	return true;
}

typedef struct seek_walk
{
	ui_ctx* c;
	const ui_binding* binding;
	dd_string prefix;
	uint32_t found;
} seek_walk;

static bool seek_visit(void* ctx, const ui_items_spot* spot)
{
	seek_walk* s = (seek_walk*)ctx;
	if (starts_with(ui_items_title(s->c, s->binding, spot->position), s->prefix))
	{
		s->found = spot->position;
		return false;
	}
	return true;
}

/* The letters typed, a run of one letter repeated cycling through the records it begins. */
static bool type_ahead(ui_items_call* k, dd_string text)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const double wait = (double)k->c->theme->metrics.type_ahead / 1000.0;
	const uint32_t n = positions(b);
	seek_walk s;
	uint32_t from;
	bool repeated = true;
	size_t i = 0;
	uint32_t first;
	if (n == 0 || text.len == 0 || text.p[0] < 0x20 || ui_binding_field(b, UI_USE_TITLE, 0) == NULL)
	{
		return false;
	}
	if (k->c->now - it->typed_at > wait)
	{
		it->typed_len = 0;
	}
	if (it->typed_len == 0 && text.len == 1 && text.p[0] == ' ')
	{
		return false;
	}
	it->typed_at = k->c->now;
	if (text.len <= (size_t)UI_TYPED_LETTERS - it->typed_len)
	{
		memcpy(it->typed + it->typed_len, text.p, text.len);
		it->typed_len += (uint32_t)text.len;
	}
	if (it->typed_len == 0)
	{
		return true;
	}
	s.c = k->c;
	s.binding = b;
	s.prefix = dd_string_make(it->typed, it->typed_len);
	s.found = UINT32_MAX;
	first = txt_to_lower(txt_utf8_pop(s.prefix, &i));
	if (i == s.prefix.len)
	{
		repeated = false;
	}
	while (repeated && i < s.prefix.len)
	{
		repeated = txt_to_lower(txt_utf8_pop(s.prefix, &i)) == first;
	}
	if (repeated)
	{
		size_t one = 0;
		(void)txt_utf8_pop(s.prefix, &one);
		s.prefix = dd_string_make(it->typed, one);
	}
	from = ui_items_find(it, it->focus);
	if (from == UINT32_MAX)
	{
		from = 0;
	}
	else if (repeated || it->typed_len == text.len)
	{
		from = from + 1 < n ? from + 1 : 0;
	}
	ui_items_each(&k->geo, from, n - 1, seek_visit, &s);
	if (s.found == UINT32_MAX && from > 0)
	{
		ui_items_each(&k->geo, 0, from - 1, seek_visit, &s);
	}
	if (s.found != UINT32_MAX)
	{
		ui_items_click(k, s.found, 0);
	}
	return true;
}

/* ---- The band ------------------------------------------------------------------------------------------------- */

static ld_rectf band_rect(ld_pointf a, ld_pointf b)
{
	const float x = ui_minf(a.x, b.x);
	const float y = ui_minf(a.y, b.y);
	return ui_rectf(x, y, ui_maxf(a.x, b.x) - x, ui_maxf(a.y, b.y) - y);
}

static ld_rectf gallery_band_rect(ld_pointf a, ld_pointf b)
{
	ld_rectf r = band_rect(a, b);
	r.width += 1.0f;
	r.height += 1.0f;
	return r;
}

/* Keeps each record's selection in its transient bit while a band with Ctrl toggles what it covers, or lets them go. */
static void hold_selection(ui_items* it, bool hold)
{
	const ui_binding* b = &it->binding;
	uint32_t i;
	if (!has_state(b))
	{
		return;
	}
	{
		const ui_binding_reader r = ui_binding_read(b);
		for (i = 0; i < r.count; ++i)
		{
			uint8_t* record = ui_reader_record(&r, i);
			const uint8_t was = ui_reader_state(&r, record);
			const bool on = hold && (was & UI_ITEM_SELECTED) != 0;
			const uint8_t now = on ? (uint8_t)(was | UI_ITEM_TRANSIENT) : (uint8_t)(was & ~UI_ITEM_TRANSIENT);
			if (now != was)
			{
				ui_reader_set_state(&r, record, now);
			}
		}
	}
}

typedef struct band_walk
{
	ui_items* items;
	ld_rectf band;
	bool toggle;
	bool changed;
	bool add;
	uint32_t last;
} band_walk;

static bool band_visit(void* ctx, const ui_items_spot* spot)
{
	band_walk* w = (band_walk*)ctx;
	const ui_binding* b = &w->items->binding;
	uint8_t* r;
	bool inside;
	bool want;
	if (spot->kind != UI_ITEMS_SPOT_RECORD)
	{
		return true;
	}
	r = ui_items_record(b, spot->position);
	inside = ld_rectf_intersects(spot->rect, w->band);
	if (inside)
	{
		w->last = spot->position;
	}
	want = inside;
	if (w->toggle || w->add)
	{
		const bool initial = (ui_record_state(b, r) & UI_ITEM_TRANSIENT) != 0;
		want = w->add ? initial || inside : initial != inside;
	}
	if (set_selected(w->items, r, want))
	{
		w->changed = true;
	}
	return true;
}

/* The band's far corner moved to `to`, a point of the content: what it covered and covers is selected again. */
static uint32_t band_update(ui_items_call* k, ld_pointf to)
{
	ui_items* it = k->items;
	const ld_rectf was = k->gallery_selection ? gallery_band_rect(it->drag_from, it->drag_to)
	                                          : band_rect(it->drag_from, it->drag_to);
	const ld_rectf now = k->gallery_selection ? gallery_band_rect(it->drag_from, to) : band_rect(it->drag_from, to);
	const float top = ui_minf(was.y, now.y);
	const float bottom = ui_maxf(was.y + was.height, now.y + now.height);
	band_walk w;
	it->drag_to = to;
	w.items = it;
	w.band = now;
	w.toggle = (it->pressed_mods & UI_MOD_CTRL) != 0;
	w.changed = false;
	w.add = k->gallery_selection && (it->pressed_mods & UI_MOD_SHIFT) != 0;
	w.last = UINT32_MAX;
	ui_items_visit(&k->geo, ui_rectf(0.0f, top, ui_maxf(k->geo.width, 1.0f), bottom - top), band_visit, &w);
	ui_ctx_dirty(k->c);
	if (w.changed && !k->gallery_selection)
	{
		emit_select(k);
	}
	return w.last;
}

static void band_end(ui_items_call* k, bool cancel)
{
	ui_items* it = k->items;
	if (k->gallery_selection && cancel && has_state(&it->binding))
	{
		const ui_binding_reader r = ui_binding_read(&it->binding);
		for (uint32_t i = 0; i < r.count; ++i)
		{
			uint8_t* record = ui_reader_record(&r, i);
			const uint8_t was = ui_reader_state(&r, record);
			const uint8_t now = (was & UI_ITEM_TRANSIENT) != 0 ? (uint8_t)(was | UI_ITEM_SELECTED)
			                                                   : (uint8_t)(was & ~UI_ITEM_SELECTED);
			if (now != was)
			{
				ui_reader_set_state(&r, record, now);
			}
		}
		settle_bits(it, false);
	}
	if (k->gallery_selection || (it->pressed_mods & UI_MOD_CTRL) != 0)
	{
		hold_selection(it, false);
	}
	it->drag = UI_DRAG_NONE;
	ui_ctx_dirty(k->c);
}

static void drag_cancel(ui_items_call* k)
{
	ui_items* it = k->items;
	if (it->drag == UI_DRAG_BAND)
	{
		band_end(k, true);
	}
	it->drag = UI_DRAG_NONE;
	it->pressed = 0;
	it->pressed_on = 0;
	if (k->input != NULL && ui_input_captured(k->input))
	{
		ui_input_release(k->input);
	}
	ui_ctx_dirty(k->c);
}

/* ---- Pointer -------------------------------------------------------------------------------------------------- */

ld_rectf ui_items_scroll_bounds(const ui_items_call* k)
{
	ld_rectf bounds = k->geo.area;
	bounds.y += k->track_inset;
	bounds.height -= k->track_inset;
	return bounds;
}

static bool scrolled(ui_items_call* k, const ui_input* in)
{
	const ld_pointf old = k->geo.offset;
	if (!ui_scroller_input(k->input, &k->items->scroll, ui_items_scroll_bounds(k), in))
	{
		return false;
	}
	k->geo.offset = ui_scroller_offset(&k->items->scroll);
	if (k->gallery_selection && k->items->drag == UI_DRAG_BAND)
	{
		const ld_pointf to = k->items->drag_to;
		(void)band_update(k, ui_pointf(to.x + k->geo.offset.x - old.x, to.y + k->geo.offset.y - old.y));
		ui_ctx_wake(k->c, k->c->now + 0.016);
	}
	ui_ctx_dirty(k->c);
	ui_items_range(k);
	return true;
}

static void track_hot(ui_items_call* k, ld_pointf view)
{
	ui_items* it = k->items;
	uint64_t key = 0;
	ld_rectf bounds = {0};
	if (ld_rectf_contains(k->geo.area, view))
	{
		const ui_items_spot spot = ui_items_hit(&k->geo, ui_items_to_content(&k->geo, view));
		if (spot.kind == UI_ITEMS_SPOT_RECORD)
		{
			key = ui_items_key(&it->binding, spot.position);
			bounds = ui_items_to_view(&k->geo, spot.rect);
		}
	}
	if (k->kind == UI_LIST && (k->control->flags & UI_LIST_LINKS) != 0)
	{
		if (key != 0)
		{
			ui_input_cursor(k->input, UI_CURSOR_LINK);
		}
		if ((k->control->flags & UI_TOOLTIP) != 0)
		{
			ui_input_tooltip(k->input, key, bounds);
		}
	}
	if (key != it->hot)
	{
		it->hot = key;
		ui_ctx_dirty(k->c);
	}
}

/* The modifiers a selection reads: Command on macOS is every collection's Ctrl, as it is a gallery's everywhere. */
static uint16_t items_mods(const ui_items_call* k, const ui_input* in)
{
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
#if defined(__APPLE__)
	const bool command = true;
	(void)k;
#else
	const bool command = k->gallery_selection;
#endif
	return command && (mods & UI_MOD_META) != 0 ? (uint16_t)((mods & ~UI_MOD_META) | UI_MOD_CTRL) : mods;
}

static bool press(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const uint16_t mods = items_mods(k, in);
	ld_pointf at;
	ui_items_spot spot;
	if (it->drag == UI_DRAG_BAND)
	{
		return true;
	}
	it->rename_at = 0.0;
	if (it->renaming != 0)
	{
		ld_rectf box;
		if (rename_box(k, &box) && ld_rectf_contains(box, in->at))
		{
			rename_input(k, in);
			return true;
		}
		ui_items_rename_end(k, true);
		return true;
	}
	if (!k->no_bar && scrolled(k, in))
	{
		return true;
	}
	if (!ld_rectf_contains(k->geo.area, in->at))
	{
		return false;
	}
	ui_input_focus(k->input);
	at = ui_items_to_content(&k->geo, in->at);
	spot = ui_items_hit(&k->geo, at);
	if (spot.kind == UI_ITEMS_SPOT_HEADING)
	{
		return false;
	}
	if (in->button == UI_POINTER_LEFT)
	{
		if (k->kind == UI_LIST && (k->control->flags & UI_LIST_LINKS) != 0)
		{
			if (spot.kind != UI_ITEMS_SPOT_RECORD)
			{
				return false;
			}
			it->pressed = ui_items_key(b, spot.position);
			(void)set_focus(it, it->pressed, spot.position);
			it->pressed_on = 0;
			it->drag = UI_DRAG_PENDING;
			it->drag_from = at;
			ui_input_capture(k->input);
			ui_ctx_dirty(k->c);
			return true;
		}
		if (spot.kind == UI_ITEMS_SPOT_RECORD)
		{
			const uint64_t key = ui_items_key(b, spot.position);
			const bool selected = ui_items_selected(it, b, spot.position);
			if (in->clicks >= 2)
			{
				if (!selected)
				{
					ui_items_click(k, spot.position, k->gallery_selection ? mods : 0);
				}
				(void)ui_emit(k->input, UI_EV_OPEN, key);
				return true;
			}
			it->pressed = key;
			it->pressed_mods = mods;
			it->pressed_on = selected ? PRESS_SELECTED : 0;
			if (it->focus == key && selected && it->selected == 1 && it->hidden_selected == 0)
			{
				it->pressed_on = (uint8_t)(it->pressed_on | PRESS_ALONE);
			}
			if (k->title == NULL ||
			    ld_rectf_contains(k->title(k, spot.position, ui_items_to_view(&k->geo, spot.rect)), in->at))
			{
				it->pressed_on = (uint8_t)(it->pressed_on | PRESS_TITLE);
			}
			it->drag = UI_DRAG_PENDING;
			it->drag_from = at;
			it->drag_to = k->gallery_selection ? in->at : at;
			ui_input_capture(k->input);
			if (k->gallery_selection || (selected && (mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0) ||
			    ((mods & UI_MOD_CTRL) != 0 && (mods & UI_MOD_SHIFT) == 0))
			{
				it->pressed_on = (uint8_t)(it->pressed_on | PRESS_DEFER);
			}
			else
			{
				ui_items_click(k, spot.position, mods);
			}
			return true;
		}
		if (!k->gallery_selection && (mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0 && clear_except(it, 0))
		{
			ui_ctx_dirty(k->c);
			emit_select(k);
		}
		it->pressed = 0;
		it->pressed_mods = mods;
		it->pressed_on = 0;
		it->drag = UI_DRAG_PENDING;
		it->drag_from = at;
		it->drag_to = k->gallery_selection ? in->at : at;
		ui_input_capture(k->input);
		return true;
	}
	if (in->button == UI_POINTER_RIGHT)
	{
		it->pressed = 0;
		if (spot.kind == UI_ITEMS_SPOT_RECORD)
		{
			const uint64_t key = ui_items_key(b, spot.position);
			if ((k->kind != UI_LIST || (k->control->flags & UI_LIST_LINKS) == 0) &&
			    !ui_items_selected(it, b, spot.position))
			{
				ui_items_click(k, spot.position, 0);
			}
			it->pressed = key;
		}
		it->pressed_mods = mods;
		it->pressed_on = PRESS_SECONDARY;
		it->drag = UI_DRAG_NONE;
		ui_input_capture(k->input);
		return true;
	}
	return false;
}

static bool move(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	ld_pointf at;
	if (it->scroll.dragging != 0)
	{
		return scrolled(k, in);
	}
	if (it->renaming != 0 && it->rename.selecting != 0)
	{
		rename_input(k, in);
		return true;
	}
	if (it->drag != UI_DRAG_PENDING && it->drag != UI_DRAG_BAND)
	{
		if ((k->d->flags & UI_SCROLL_SPLIT_RAIL) != 0)
		{
			(void)scrolled(k, in);
		}
		track_hot(k, in->at);
		return ld_rectf_contains(k->geo.area, in->at);
	}
	if (it->drag == UI_DRAG_BAND && !k->gallery_selection)
	{
		float by = 0.0f;
		if (in->at.y < k->geo.area.y)
		{
			by = in->at.y - k->geo.area.y;
		}
		else if (in->at.y > k->geo.area.y + k->geo.area.height)
		{
			by = in->at.y - (k->geo.area.y + k->geo.area.height);
		}
		if (by != 0.0f && ui_scroller_by(&it->scroll, ui_pointf(0.0f, by)))
		{
			k->geo.offset = ui_scroller_offset(&it->scroll);
			ui_items_range(k);
		}
	}
	at = ui_items_to_content(&k->geo, in->at);
	if (it->drag == UI_DRAG_PENDING)
	{
		const float dx = in->at.x - it->drag_to.x;
		const float dy = in->at.y - it->drag_to.y;
		if (k->gallery_selection ? dx * dx + dy * dy < GALLERY_DRAG_PX * GALLERY_DRAG_PX
		                         : !ui_input_dragged(k->input, it->drag_from, at))
		{
			return true;
		}
		if (it->pressed != 0)
		{
			const bool can_drag = (k->control->flags & UI_DRAG) != 0 &&
			                      (!k->gallery_selection || ((it->pressed_on & PRESS_SELECTED) != 0 &&
			                                                 (it->pressed_mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0));
			if (can_drag)
			{
				const ui_selection selection = ui_items_selection(it);
				it->drag = UI_DRAG_ITEMS;
				it->pressed_on = 0;
				it->pressed = 0;
				ui_input_release(k->input);
				if (ui_input_drag_out(k->input, selection))
				{
					return true;
				}
				it->drag = UI_DRAG_NONE;
				return true;
			}
			if (!k->gallery_selection)
			{
				return true;
			}
		}
		it->drag = UI_DRAG_BAND;
		if (k->gallery_selection || (it->pressed_mods & UI_MOD_CTRL) != 0)
		{
			hold_selection(it, true);
		}
		if (k->gallery_selection)
		{
			it->drag_to = it->drag_from;
			if ((it->pressed_mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0)
			{
				(void)clear_except(it, 0);
			}
		}
	}
	(void)band_update(k, at);
	if (k->gallery_selection)
	{
		ui_input_cursor(k->input, UI_CURSOR_CROSS);
		ui_ctx_wake(k->c, k->c->now + 0.016);
	}
	return true;
}

static bool release(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	const uint8_t on = it->pressed_on;
	const uint8_t drag = it->drag;
	const uint64_t key = it->pressed;
	const uint16_t mods = it->pressed_mods;
	if (it->scroll.dragging != 0)
	{
		return scrolled(k, in);
	}
	if (it->renaming != 0 && it->rename.selecting != 0)
	{
		rename_input(k, in);
		return true;
	}
	if (drag == UI_DRAG_NONE && key == 0 && on == 0)
	{
		return false;
	}
	if ((on & PRESS_SECONDARY) != 0)
	{
		if (in->button != UI_POINTER_RIGHT)
		{
			return true;
		}
	}
	else if (drag == UI_DRAG_PENDING && in->button != UI_POINTER_LEFT)
	{
		/* Any button's release ends the capture, so the left one's may never come: the press is given up here, and a
		   band ends below with what it selected. */
		drag_cancel(k);
		return true;
	}
	if (ui_input_captured(k->input))
	{
		ui_input_release(k->input);
	}
	if (drag == UI_DRAG_BAND)
	{
		if (k->gallery_selection)
		{
			const uint32_t last = band_update(k, ui_items_to_content(&k->geo, in->at));
			if (last == UINT32_MAX)
			{
				drag_cancel(k);
				ui_input_cursor(k->input, UI_CURSOR_ARROW);
				return true;
			}
			if (it->selected != 0)
			{
				it->anchor = ui_items_key(&it->binding, last);
				(void)set_focus(it, it->anchor, last);
			}
		}
		band_end(k, false);
		ui_input_cursor(k->input, UI_CURSOR_ARROW);
	}
	it->drag = UI_DRAG_NONE;
	it->pressed = 0;
	it->pressed_on = 0;
	if (k->gallery_selection && drag == UI_DRAG_BAND)
	{
		emit_select(k);
		return true;
	}
	if ((on & PRESS_SECONDARY) != 0)
	{
		if (in->button == UI_POINTER_RIGHT)
		{
			emit_context(k, key, in->at);
		}
		return true;
	}
	if (drag == UI_DRAG_PENDING && key != 0)
	{
		if (k->kind == UI_LIST && (k->control->flags & UI_LIST_LINKS) != 0)
		{
			const ld_pointf at = ui_items_to_content(&k->geo, in->at);
			const ui_items_spot spot = ui_items_hit(&k->geo, at);
			if (in->button == UI_POINTER_LEFT && ld_rectf_contains(ui_items_viewport(k), at) &&
			    !ui_input_dragged(k->input, it->drag_from, at) && spot.kind == UI_ITEMS_SPOT_RECORD &&
			    ui_items_key(&it->binding, spot.position) == key)
			{
				(void)ui_emit(k->input, UI_EV_OPEN, key);
			}
			return true;
		}
		const uint32_t p = ui_items_find(it, key);
		if (p == UINT32_MAX)
		{
			return true;
		}
		if ((on & PRESS_DEFER) != 0)
		{
			ui_items_click(k, p, mods);
		}
		if (!k->gallery_selection && (on & (PRESS_ALONE | PRESS_TITLE)) == (PRESS_ALONE | PRESS_TITLE) && mods == 0 &&
		    it->focus == key && ui_items_can_rename(k))
		{
			it->rename_at = k->c->now + (double)k->c->theme->metrics.double_click / 1000.0;
			ui_ctx_wake(k->c, it->rename_at);
		}
	}
	return true;
}

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

/* The position a page away from position, keeping its place across. */
static uint32_t page_from(ui_items_call* k, uint32_t position, int32_t pages)
{
	ld_rectf r;
	float by;
	if (position == UINT32_MAX || !ui_items_rect(&k->geo, position, &r))
	{
		return ui_items_end(&k->geo, pages > 0);
	}
	const float page = k->parent_scroll ? ui_ctx_scrollport(k->c).height : k->geo.area.height;
	by = ui_maxf(page - r.height, r.height);
	return ui_items_nearest(&k->geo, ui_pointf(r.x + r.width * 0.5f, r.y + r.height * 0.5f + (float)pages * by));
}

static void context_of_focus(ui_items_call* k)
{
	ui_items* it = k->items;
	const uint32_t p = ui_items_find(it, it->focus);
	ld_pointf at = ui_pointf(k->geo.area.x, k->geo.area.y);
	ld_rectf r;
	if (p != UINT32_MAX && ui_items_rect(&k->geo, p, &r))
	{
		r = ui_items_to_view(&k->geo, r);
		if (ld_rectf_intersects(r, k->geo.area))
		{
			at = ui_pointf(r.x + ui_minf(r.width, 16.0f), r.y + r.height);
		}
	}
	emit_context(k, p != UINT32_MAX ? it->focus : 0, at);
}

static uint32_t arrow_target(ui_items_call* k, uint32_t from, bool vertical, bool forward)
{
	if (from == UINT32_MAX)
	{
		return ui_items_end(&k->geo, k->gallery_selection && !forward);
	}
	const int32_t step = forward ? 1 : -1;
	uint32_t to = ui_items_step(&k->geo, from, vertical ? 0 : step, vertical ? step : 0);
	if (k->gallery_selection && (!vertical || to == from))
	{
		to = ui_items_step(&k->geo, from, step, 0);
		if (to == from && !k->stop_at_ends)
		{
			to = ui_items_end(&k->geo, !forward);
		}
	}
	return to;
}

static uint32_t gallery_page(ui_items_call* k, uint32_t from, bool forward)
{
	const ui_binding* b = &k->items->binding;
	if (b->section_count < 2)
	{
		return ui_items_end(&k->geo, forward);
	}
	const uint32_t current = ui_binding_section(b, from);
	uint32_t section = current < b->section_count ? current : (forward ? b->section_count - 1u : 0);
	for (uint32_t n = 0; n < b->section_count; ++n)
	{
		if (k->stop_at_ends && current < b->section_count &&
		    (forward ? section + 1u == b->section_count : section == 0))
		{
			return ui_items_end(&k->geo, forward);
		}
		section = forward ? (section + 1u) % b->section_count : (section == 0 ? b->section_count - 1u : section - 1u);
		const ui_section* group = &b->sections[section];
		if (group->count > 0 && (group->flags & UI_SECTION_COLLAPSED) == 0)
		{
			return group->first;
		}
	}
	return UINT32_MAX;
}

static bool keys(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	const uint16_t mods = items_mods(k, in);
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool ctrl = (mods & UI_MOD_CTRL) != 0;
	const bool alt = (mods & UI_MOD_ALT) != 0;
	const bool grid = k->geo.mode == UI_ITEMS_ROWS || (k->geo.mode == UI_ITEMS_GRID && k->geo.columns > 1);
	const bool links = k->kind == UI_LIST && (k->control->flags & UI_LIST_LINKS) != 0;
	uint32_t from;
	if (it->renaming != 0)
	{
		rename_input(k, in);
		return true;
	}
	it->rename_at = 0.0;
	if (in->key == UI_KEY_ESCAPE && it->drag != UI_DRAG_NONE)
	{
		drag_cancel(k);
		ui_input_cursor(k->input, UI_CURSOR_ARROW);
		return true;
	}
	if (k->gallery_selection && (it->drag == UI_DRAG_PENDING || it->drag == UI_DRAG_BAND))
	{
		return true;
	}
	if (positions(&it->binding) == 0 || alt)
	{
		return false;
	}
	from = ui_items_find(it, it->focus);
	switch (in->key)
	{
	case UI_KEY_UP:
	case UI_KEY_DOWN: move_to(k, arrow_target(k, from, true, in->key == UI_KEY_DOWN), mods); return true;
	case UI_KEY_LEFT:
	case UI_KEY_RIGHT:
		if (!grid && !k->gallery_selection)
		{
			return false;
		}
		move_to(k, arrow_target(k, from, false, in->key == UI_KEY_RIGHT), mods);
		return true;
	case UI_KEY_HOME:
	case UI_KEY_END: move_to(k, ui_items_end(&k->geo, in->key == UI_KEY_END), mods); return true;
	case UI_KEY_PAGE_UP:
	case UI_KEY_PAGE_DOWN:
		if (k->gallery_selection && !ctrl && !shift)
		{
			move_to(k, gallery_page(k, from, in->key == UI_KEY_PAGE_DOWN), mods);
		}
		else
		{
			move_to(k, page_from(k, from, in->key == UI_KEY_PAGE_DOWN ? 1 : -1), mods);
		}
		return true;
	case UI_KEY_ENTER:
		if (k->gallery_selection || from == UINT32_MAX || ctrl || shift)
		{
			return false;
		}
		(void)ui_emit(k->input, UI_EV_OPEN, it->focus);
		return true;
	case UI_KEY_SPACE:
		if (from == UINT32_MAX || (k->gallery_selection && (!ctrl || shift)))
		{
			return false;
		}
		if (links)
		{
			if (ctrl || shift)
			{
				return false;
			}
			(void)ui_emit(k->input, UI_EV_OPEN, it->focus);
		}
		else if (k->gallery_selection)
		{
			ui_items_click(k, from, UI_MOD_CTRL);
		}
		else if (ctrl || shift || !ui_items_selected(it, &it->binding, from))
		{
			ui_items_click(k, from, mods);
		}
		return true;
	case UI_KEY_F1 + 1: return !links && !ctrl && !shift && ui_items_rename_begin(k, it->focus);
	case UI_KEY_APPS: context_of_focus(k); return true;
	case UI_KEY_F1 + 9:
		if (!shift || ctrl)
		{
			return false;
		}
		context_of_focus(k);
		return true;
	case 'A':
		if (links || !ctrl || shift)
		{
			return false;
		}
		select_all(k);
		return true;
	default: return false;
	}
}

/* ---- Drops ---------------------------------------------------------------------------------------------------- */

static void drop_over(ui_items* it, uint64_t key)
{
	const ui_binding* b = &it->binding;
	if (it->drop == key)
	{
		return;
	}
	if (it->drop != 0)
	{
		const uint32_t p = ui_items_find(it, it->drop);
		if (p != UINT32_MAX)
		{
			mark(b, ui_items_record(b, p), UI_ITEM_DROP, false);
		}
	}
	it->drop = key;
	if (key != 0)
	{
		const uint32_t p = ui_items_find(it, key);
		if (p != UINT32_MAX)
		{
			mark(b, ui_items_record(b, p), UI_ITEM_DROP, true);
		}
	}
}

/* What the view lets land on the record of key, or between the records (key 0): its answer to UI_Q_DROP, a copy where
   it gives none; and what the platform tells the system. */
static uint32_t drop_effect(ui_items_call* k, uint64_t key, const ui_drop* drop)
{
	ui_event q;
	const ui_reply* answer = NULL;
	uint32_t effect = drop->image != NULL ? UI_EFFECT_NONE : UI_EFFECT_COPY;
	memset(&q, 0, sizeof q);
	q.type = UI_Q_DROP;
	q.item = key;
	q.in.drop = *drop;
	if (ui_query(k->c, &q, &answer) == UI_ANSWERED && answer != NULL)
	{
		effect = ui_answer_effect(answer) & drop->effects;
	}
	ui_input_drop_effect(k->input, effect);
	return effect;
}

static bool dropping(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	ui_drop drop;
	uint64_t key = 0;
	if ((k->control->flags & UI_DROP) == 0)
	{
		return false;
	}
	if (in->kind != UI_IN_DRAG_LEAVE && ld_rectf_contains(k->geo.area, in->at))
	{
		const ui_items_spot spot = ui_items_hit(&k->geo, ui_items_to_content(&k->geo, in->at));
		if (spot.kind == UI_ITEMS_SPOT_RECORD)
		{
			key = ui_items_key(&it->binding, spot.position);
		}
	}
	memset(&drop, 0, sizeof drop);
	drop.paths = in->paths;
	drop.image = in->drop_image;
	drop.text = in->text;
	drop.at = in->at;
	drop.effects = in->effects;
	drop.mods = in->mods;
	drop.local = ui_input_local_drag(k->input);
	if (in->kind == UI_IN_DRAG_LEAVE)
	{
		drop_over(it, 0);
		it->drag = UI_DRAG_NONE;
		ui_ctx_dirty(k->c);
		return true;
	}
	if (in->kind == UI_IN_DROP)
	{
		const uint32_t effect = drop_effect(k, key, &drop);
		ui_event e;
		drop_over(it, 0);
		it->drag = UI_DRAG_NONE;
		ui_ctx_dirty(k->c);
		if (effect == UI_EFFECT_NONE)
		{
			return true;
		}
		memset(&e, 0, sizeof e);
		e.type = UI_EV_DROP;
		e.item = key;
		e.in.drop = drop;
		const ui_reply* answer;
		if (ui_query(k->c, &e, &answer) == UI_ANSWERED && answer != NULL)
		{
			ui_input_drop_effect(k->input, ui_answer_effect(answer));
		}
		return true;
	}
	drop_over(it, drop_effect(k, key, &drop) != UI_EFFECT_NONE ? key : 0);
	it->drag = UI_DRAG_OVER;
	ui_ctx_dirty(k->c);
	return true;
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

bool ui_items_input(ui_items_call* k, const ui_input* in)
{
	ui_items* it = k->items;
	if (k->input == NULL)
	{
		return false;
	}
	if ((it->due & UI_ITEMS_DUE_IME) != 0)
	{
		rename_ime(k);
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN: return press(k, in);
	case UI_IN_POINTER_MOVE: return move(k, in);
	case UI_IN_POINTER_UP: return release(k, in);
	case UI_IN_POINTER_LEAVE:
		if (it->scroll.hot != 0)
		{
			(void)scrolled(k, in);
		}
		if (it->hot != 0)
		{
			it->hot = 0;
			ui_ctx_dirty(k->c);
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		if (it->scroll.dragging != 0)
		{
			return scrolled(k, in);
		}
		drag_cancel(k);
		return true;
	case UI_IN_WHEEL: return scrolled(k, in);
	case UI_IN_KEY_DOWN: return keys(k, in);
	case UI_IN_TEXT:
		if (it->renaming != 0)
		{
			rename_input(k, in);
			return true;
		}
		return type_ahead(k, in->text);
	case UI_IN_COMPOSE:
		if (it->renaming != 0)
		{
			rename_input(k, in);
			return true;
		}
		return false;
	case UI_IN_DRAG_ENTER:
	case UI_IN_DRAG_OVER:
	case UI_IN_DRAG_LEAVE:
	case UI_IN_DROP: return dropping(k, in);
	case UI_IN_DRAG_DONE:
		if (it->drag == UI_DRAG_ITEMS)
		{
			it->drag = UI_DRAG_NONE;
			it->pressed = 0;
		}
		return true;
	case UI_IN_FOCUS:
		if (in->value == 0 && it->renaming != 0)
		{
			ui_items_rename_end(k, true);
		}
		ui_ctx_dirty(k->c);
		return false;
	default: return false;
	}
}

/* ---- Binding -------------------------------------------------------------------------------------------------- */

void ui_items_check_base(const ui_binding* b)
{
	LD_CHECK(b->base == NULL || b->base->tag == b->generation);
}

void ui_items_init(ui_items_call* k)
{
	ui_items* it = k->items;
	if (it->scroll.axes == 0)
	{
		it->scroll.axes = UI_AXIS_Y;
	}
	it->drag = UI_DRAG_NONE;
	it->pressed = 0;
	it->pressed_on = 0;
	it->pressed_mods = 0;
	it->renaming = 0;
	it->rename_at = 0.0;
	it->hot = 0;
	it->drop = 0;
	it->typed_len = 0;
	it->stale = 1;
	it->due = 0;
	it->span = 0;
	cache_open(k->c, it);
	ui_items_forget(it);
	ui_items_flow_reset(it);
}

/* Holds the records' bits to the binding: the count of the selection (over visible positions), the cursor's bit on its
   record alone, no record left marked by a drag. */
static void settle_bits(ui_items* it, bool rebound)
{
	const ui_binding* b = &it->binding;
	ui_binding_reader r;
	uint32_t total = 0;
	uint32_t i;
	it->selected = 0;
	it->hidden_selected = 0;
	keys_reset(it, false);
	if (!has_state(b))
	{
		it->selected = it->focus != 0 ? 1u : 0u;
		return;
	}
	r = ui_binding_read(b);
	/* Every record, those the order leaves out too: the selection's count and keys, and what a binding clears. */
	for (i = 0; i < r.count; ++i)
	{
		uint8_t* record = ui_reader_record(&r, i);
		const uint8_t was = ui_reader_state(&r, record);
		uint8_t now = was;
		if (rebound)
		{
			now = (uint8_t)(now & ~(UI_ITEM_DROP | UI_ITEM_TRANSIENT));
		}
		if (b->order == NULL)
		{
			const bool focused = it->focus != 0 && ui_reader_key(&r, record) == it->focus;
			now = focused ? (uint8_t)(now | UI_ITEM_FOCUSED) : (uint8_t)(now & ~UI_ITEM_FOCUSED);
		}
		else if (rebound)
		{
			now = (uint8_t)(now & ~UI_ITEM_FOCUSED);
		}
		if ((now & UI_ITEM_SELECTED) != 0)
		{
			total += 1;
			keys_note(it, ui_reader_key(&r, record), true);
		}
		if (now != was)
		{
			ui_reader_set_state(&r, record, now);
		}
	}
	if (b->order == NULL)
	{
		it->selected = total;
		return;
	}
	for (i = 0; i < r.positions; ++i)
	{
		uint8_t* record = ui_reader_at(&r, i);
		const uint8_t was = ui_reader_state(&r, record);
		const bool focused = it->focus != 0 && ui_reader_key(&r, record) == it->focus;
		const uint8_t now = focused ? (uint8_t)(was | UI_ITEM_FOCUSED) : (uint8_t)(was & ~UI_ITEM_FOCUSED);
		if ((now & UI_ITEM_SELECTED) != 0)
		{
			it->selected += 1;
		}
		if (now != was)
		{
			ui_reader_set_state(&r, record, now);
		}
	}
	it->hidden_selected = total > it->selected ? total - it->selected : 0;
}

void ui_items_sync_selection(ui_items* it)
{
	settle_bits(it, false);
}

dd_status ui_items_bind(ui_ctx* c, ui_items* items, bool gallery_selection, const ui_bound* bound)
{
	ui_items_call call = {.c = c, .items = items, .gallery_selection = gallery_selection};
	ui_items_call* k = &call;
	ui_items* it = items;
	const ui_binding* next;
	uint32_t p;
	uint32_t i;
	if (bound->kind != UI_BOUND_NONE && bound->kind != UI_BOUND_RECORDS)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (bound->kind == UI_BOUND_RECORDS)
	{
		next = &bound->as.records;
		if (next->fields == NULL || ui_binding_field(next, UI_USE_KEY, 0) == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (i = 0; next->templates != NULL && i < next->template_count; ++i)
		{
			if (!ui_template_valid(&next->templates[i], next))
			{
				return DD_INVALID_ARGUMENT;
			}
		}
		ui_items_check_base(next);
	}
	/* A band in progress ends over the old records only while they are live: a gallery's restores its selection where
	   the same records come back; elsewhere the new binding's bits are settled below. */
	if (it->drag == UI_DRAG_BAND && ui_binding_live(&it->binding) &&
	    (!k->gallery_selection ||
	     (bound->kind == UI_BOUND_RECORDS && it->binding.records == bound->as.records.records &&
	      it->binding.generation == bound->as.records.generation)))
	{
		band_end(k, true);
	}
	it->drag = UI_DRAG_NONE;
	it->pressed = 0;
	it->pressed_on = 0;
	it->hot = 0;
	it->drop = 0;
	it->rename_at = 0.0;
	it->typed_len = 0;
	it->stale = 1;
	it->due = (uint8_t)(it->due | UI_ITEMS_DUE_RANGE);
	cache_open(c, it);
	ui_items_forget(it);
	ui_items_flow_reset(it);
	ui_ctx_relayout(k->c);
	ui_ctx_dirty(k->c);
	if (bound->kind == UI_BOUND_NONE)
	{
		memset(&it->binding, 0, sizeof it->binding);
		it->focus = 0;
		it->focus_at = 0;
		it->anchor = 0;
		it->renaming = 0;
		it->selected = 0;
		it->hidden_selected = 0;
		it->first = 0;
		it->shown = 0;
		it->span = 0;
		keys_reset(it, false);
		return DD_OK;
	}
	it->binding = bound->as.records;
	p = it->focus != 0 ? ui_binding_find(&it->binding, it->focus, it->focus_at) : UINT32_MAX;
	if (p == UINT32_MAX)
	{
		it->focus = 0;
		it->focus_at = 0;
	}
	else
	{
		it->focus_at = p;
	}
	if (it->anchor != 0 && ui_items_find(it, it->anchor) == UINT32_MAX)
	{
		it->anchor = it->focus;
	}
	if (it->renaming != 0 && ui_items_find(it, it->renaming) == UINT32_MAX)
	{
		it->renaming = 0;
	}
	settle_bits(it, true);
	return DD_OK;
}

/* ---- Commands and time ---------------------------------------------------------------------------------------- */

bool ui_items_command(ui_items_call* k, uint32_t command, bool run)
{
	ui_items* it = k->items;
	if (it->renaming != 0 && k->input != NULL)
	{
		const uint32_t did = ui_line_command(k->input, &it->rename, ui_def_buffer(k->c, k->d), ui_def_extra(k->c, k->d),
		                                     0, command, run);
		if (run && (did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
		{
			ui_ctx_dirty(k->c);
			rename_ime(k);
		}
		return did != 0;
	}
	switch (command)
	{
	case UI_CMD_SELECT_ALL:
		if (!has_state(&it->binding) || positions(&it->binding) == 0)
		{
			return false;
		}
		if (run)
		{
			select_all(k);
		}
		return true;
	case UI_CMD_RENAME:
		if (!ui_items_can_rename(k) || ui_items_find(it, it->focus) == UINT32_MAX)
		{
			return false;
		}
		if (run)
		{
			(void)ui_items_rename_begin(k, it->focus);
		}
		return true;
	case UI_CMD_CONTEXT_MENU:
		if (run)
		{
			context_of_focus(k);
		}
		return true;
	default: return false;
	}
}

bool ui_items_tick(ui_items_call* k, double now)
{
	ui_items* it = k->items;
	if (k->gallery_selection && it->drag == UI_DRAG_BAND)
	{
		const float y = it->drag_to.y - k->geo.offset.y;
		const float edge = ui_minf((float)GALLERY_SCROLL_EDGE, k->geo.area.height * 0.5f);
		const float bottom = k->geo.area.height - edge;
		const float distance = y < edge ? y - edge : (y > bottom ? y - bottom : 0.0f);
		const float by = ui_clampf(distance * 0.25f, -16.0f, 16.0f);
		if (by != 0.0f && ui_scroller_by(&it->scroll, ui_pointf(0.0f, by)))
		{
			const ld_pointf to = ui_pointf(it->drag_to.x, it->drag_to.y + (float)it->scroll.offset.y - k->geo.offset.y);
			k->geo.offset = ui_scroller_offset(&it->scroll);
			(void)band_update(k, to);
			ui_items_range(k);
			ui_ctx_wake(k->c, now + 0.016);
			return true;
		}
	}
	if (it->rename_at <= 0.0)
	{
		return false;
	}
	if (now < it->rename_at)
	{
		ui_ctx_wake(k->c, it->rename_at);
		return false;
	}
	it->rename_at = 0.0;
	if (it->renaming == 0 && it->focus != 0 && it->drag == UI_DRAG_NONE)
	{
		const uint32_t p = ui_items_find(it, it->focus);
		if (p != UINT32_MAX && ui_items_selected(it, &it->binding, p))
		{
			(void)ui_items_rename_begin(k, it->focus);
		}
	}
	return false;
}

/* ---- The snapshot --------------------------------------------------------------------------------------------- */

enum
{
	SNAPSHOT_RECORDS = 2048 /* the most records one collection lists: what shows and those about it */
};

typedef struct snap_walk
{
	ui_items_call* k;
	ui_snapshot_ctx* s;
	ld_rectf viewport; /* the part of the content that shows */
	bool pushed;       /* a heading's node holds the records added since */
	bool focus_seen;
	uint32_t added;
} snap_walk;

static void snap_record(snap_walk* w, uint32_t position, ld_rectf rect, bool shows, uint32_t depth)
{
	ui_items_call* k = w->k;
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const uint64_t key = ui_items_key(b, position);
	const ui_field* check = ui_binding_field(b, UI_USE_CHECK, 0);
	uint8_t store[512];
	ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	ui_snapshot_entry e;
	memset(&e, 0, sizeof e);
	ui_items_describe(k->c, b, position, &text);
	e.key = key;
	e.role = k->role;
	e.name = ui_items_title(k->c, b, position);
	e.text = ld_string_buf_text(&text);
	e.bounds = shows ? ui_items_to_view(&k->geo, rect) : ui_rectf(0.0f, 0.0f, 0.0f, 0.0f);
	e.value = (double)depth;
	e.actions = UI_CAN_SELECT | UI_CAN_OPEN | UI_CAN_CONTEXT | UI_CAN_SCROLL;
	if (ui_items_can_rename(k))
	{
		e.actions |= UI_CAN_RENAME;
	}
	if (ui_items_selected(it, b, position))
	{
		e.state |= UI_STATE_SELECTED;
	}
	if (key == it->focus)
	{
		w->focus_seen = true;
		if (ui_ctx_focused(k->c))
		{
			e.state |= UI_STATE_FOCUSED;
		}
	}
	if (!shows || !ld_rectf_intersects(rect, w->viewport))
	{
		e.state |= UI_STATE_OFFSCREEN;
	}
	if (check != NULL)
	{
		e.state |= UI_STATE_CHECKABLE;
		e.actions |= UI_CAN_TOGGLE;
		if (ui_field_u64(check, ui_items_record(b, position)) != 0)
		{
			e.state |= UI_STATE_CHECKED;
		}
	}
	if (k->entry != NULL)
	{
		k->entry(k, position, &e);
	}
	if (ui_snapshot_add(w->s, &e))
	{
		w->added += 1;
	}
}

static bool snap_heading(snap_walk* w, const ui_items_spot* spot, bool decorative)
{
	uint8_t store[256];
	ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const ui_items_heading h = ui_items_heading_at(w->k, spot, &text);
	ui_snapshot_entry e = {0};
	if (w->pushed)
	{
		ui_snapshot_pop(w->s);
		w->pushed = false;
	}
	if (decorative && h.title.len == 0)
	{
		return true;
	}
	e.key = h.key;
	e.role = UI_ROLE_SECTION;
	e.name = h.title;
	e.value = (double)h.count;
	e.bounds = ui_items_to_view(&w->k->geo, spot->rect);
	if (!decorative && h.closable)
	{
		e.state |= UI_STATE_EXPANDABLE;
		e.actions |= h.closed ? UI_CAN_EXPAND : UI_CAN_COLLAPSE;
		if (!h.closed)
		{
			e.state |= UI_STATE_EXPANDED;
		}
	}
	if (!ld_rectf_intersects(spot->rect, w->viewport))
	{
		e.state |= UI_STATE_OFFSCREEN;
	}
	if (ui_snapshot_add(w->s, &e) && (!decorative || h.count != 0))
	{
		ui_snapshot_push(w->s);
		w->pushed = true;
		if (w->k->section_snapshot != NULL)
		{
			w->k->section_snapshot(w->k, w->s, spot);
		}
	}
	return true;
}

static bool snap_link_heading(void* ctx, const ui_items_spot* spot)
{
	return snap_heading(ctx, spot, true);
}

static bool snap_visit(void* ctx, const ui_items_spot* spot)
{
	snap_walk* w = ctx;
	if (w->added >= SNAPSHOT_RECORDS)
	{
		return false;
	}
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		if (w->k->link_headings != NULL)
		{
			return w->k->link_headings(w->k, spot, snap_link_heading, ctx);
		}
		return snap_heading(w, spot, false);
	}
	snap_record(w, spot->position, spot->rect, true, spot->depth);
	return true;
}

void ui_items_snapshot(ui_items_call* k, ui_snapshot_ctx* s, ui_snapshot_entry* node)
{
	ui_items* it = k->items;
	const uint32_t n = positions(&it->binding);
	const ld_rectf viewport = ui_items_viewport(k);
	const float margin = viewport.height * 0.5f;
	snap_walk w;
	node->value = (double)n;
	node->min = 0.0;
	node->max = (double)n;
	node->actions |= UI_CAN_SELECT;
	if (!k->parent_scroll)
	{
		node->actions |= UI_CAN_SCROLL;
	}
	if (it->scroll.content.height > (double)it->scroll.viewport.height)
	{
		node->state |= UI_STATE_SCROLLABLE;
	}
	if (n == 0 && !k->geo.trailing_heading)
	{
		return;
	}
	w.k = k;
	w.s = s;
	w.viewport = viewport;
	w.pushed = false;
	w.focus_seen = false;
	w.added = 0;
	ui_items_visit(&k->geo, ui_rectf(viewport.x, viewport.y - margin, viewport.width, viewport.height + 2.0f * margin),
	               snap_visit, &w);
	if (w.pushed)
	{
		ui_snapshot_pop(s);
	}
	if (!w.focus_seen && it->focus != 0)
	{
		const uint32_t p = ui_items_find(it, it->focus);
		ld_rectf r = ui_rectf(0.0f, 0.0f, 0.0f, 0.0f);
		if (p != UINT32_MAX)
		{
			const bool shows = ui_items_rect(&k->geo, p, &r);
			snap_record(&w, p, r, shows, 0);
		}
	}
}

/* ---- The agent's actions -------------------------------------------------------------------------------------- */

dd_status ui_items_act(ui_items_call* k, const ui_action* action)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	const uint64_t key = action->key != 0 ? action->key : it->focus;
	const uint32_t p = ui_items_find(it, key);
	const dd_status missing = key == 0 ? DD_INVALID_ARGUMENT : DD_NOT_FOUND;
	if (k->input == NULL)
	{
		return DD_UNSUPPORTED;
	}
	switch (action->kind)
	{
	case UI_DO_FOCUS: ui_input_focus(k->input); return DD_OK;
	case UI_DO_SELECT:
		if (action->key == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		if (p == UINT32_MAX)
		{
			return DD_NOT_FOUND;
		}
		if (action->extend != 0)
		{
			select_add(k, p);
		}
		else
		{
			ui_items_click(k, p, 0);
		}
		return DD_OK;
	case UI_DO_OPEN:
	case UI_DO_PRESS:
		if (p == UINT32_MAX)
		{
			return missing;
		}
		(void)ui_emit(k->input, UI_EV_OPEN, key);
		return DD_OK;
	case UI_DO_SCROLL:
		if (action->key != 0)
		{
			if (p == UINT32_MAX)
			{
				return DD_NOT_FOUND;
			}
			(void)ui_items_reveal_position(k, p);
			ui_items_range(k);
			return DD_OK;
		}
		if (k->parent_scroll)
		{
			return DD_UNSUPPORTED;
		}
		if (ui_scroller_by(&it->scroll, action->delta))
		{
			k->geo.offset = ui_scroller_offset(&it->scroll);
			ui_ctx_dirty(k->c);
			ui_items_range(k);
		}
		return DD_OK;
	case UI_DO_RENAME:
		if (!ui_items_can_rename(k))
		{
			return DD_UNSUPPORTED;
		}
		if (p == UINT32_MAX)
		{
			return missing;
		}
		if (action->text.len == 0 || !txt_utf8_valid(action->text))
		{
			return DD_INVALID_ARGUMENT;
		}
		(void)ui_emit_text(k->input, UI_EV_RENAME, key, action->text);
		return DD_OK;
	case UI_DO_CONTEXT:
	{
		ld_pointf at = ui_pointf(k->geo.area.x, k->geo.area.y);
		ld_rectf r;
		if (action->key != 0 && p == UINT32_MAX)
		{
			return DD_NOT_FOUND;
		}
		if (p != UINT32_MAX && ui_items_rect(&k->geo, p, &r))
		{
			r = ui_items_to_view(&k->geo, r);
			at = ui_pointf(r.x + r.width * 0.5f, r.y + r.height * 0.5f);
		}
		if (p != UINT32_MAX && !ui_items_selected(it, b, p))
		{
			ui_items_click(k, p, 0);
		}
		emit_context(k, p != UINT32_MAX ? key : 0, at);
		return DD_OK;
	}
	case UI_DO_TOGGLE:
	{
		const ui_field* f = ui_binding_field(b, UI_USE_CHECK, 0);
		bool was;
		bool want;
		if (f == NULL)
		{
			return DD_UNSUPPORTED;
		}
		if (p == UINT32_MAX)
		{
			return missing;
		}
		was = ui_field_u64(f, ui_items_record(b, p)) != 0;
		want = action->number < 0.0 ? !was : action->number != 0.0;
		(void)ui_emit_value(k->input, UI_EV_TOGGLE, key, want ? 1 : 0);
		return DD_OK;
	}
	case UI_DO_EXPAND:
	case UI_DO_COLLAPSE:
	{
		uint32_t i;
		for (i = 0; i < b->section_count && action->key != 0; ++i)
		{
			if (ui_items_section_heading_key(k, &b->sections[i]) == action->key)
			{
				(void)ui_emit(k->input, (uint16_t)(action->kind == UI_DO_EXPAND ? UI_EV_EXPAND : UI_EV_COLLAPSE),
				              action->key);
				return DD_OK;
			}
		}
		return action->key != 0 ? DD_NOT_FOUND : DD_UNSUPPORTED;
	}
	default: return DD_UNSUPPORTED;
	}
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

ui_color ui_items_fade(ui_color color, float share)
{
	return ui_ctrl_color_fade(color, ui_clampf(share, 0.0f, 1.0f));
}

uint64_t ui_items_part(uint32_t what, uint64_t value)
{
	return ui_hash_u64(ui_hash_u64(0, (uint64_t)what), value) | 1u;
}

ui_items_look ui_items_look_of(const ui_items_call* k, uint8_t state, uint64_t key)
{
	const ui_theme* t = k->c->theme;
	const ui_items* it = k->items;
	const bool active = ui_ctx_focused(k->c) && ui_ctx_window_active(k->c);
	ui_items_look look;
	look.selected = has_state(&it->binding) ? (state & UI_ITEM_SELECTED) != 0 : key != 0 && key == it->focus;
	look.focused = active && key != 0 && key == it->focus;
	look.ground = 0;
	look.text = t->text;
	look.muted = t->text_muted;
	look.border = (state & UI_ITEM_DROP) != 0 ? t->accent : 0;
	look.alpha = (state & UI_ITEM_CUT) != 0 ? 0.45f : 1.0f;
	if (look.selected)
	{
		look.ground = active ? t->selection : t->selection_inactive;
		if (active)
		{
			look.text = t->selection_text;
			look.muted = ui_items_fade(t->selection_text, 0.75f);
		}
	}
	else if (key != 0 && key == it->hot && ui_ctx_hot(k->c))
	{
		look.ground = t->hover;
	}
	if ((state & UI_ITEM_CUT) != 0)
	{
		look.text = ui_items_fade(look.text, 0.5f);
		look.muted = ui_items_fade(look.muted, 0.5f);
	}
	return look;
}

void ui_items_paint_ground(ui_paint* p, const ui_items_call* k, const ui_items_look* look, ld_rectf rect, float radius)
{
	(void)k;
	if (look->ground != 0)
	{
		if (radius > 0.0f)
		{
			ui_paint_round(p, rect, radius, look->ground);
		}
		else
		{
			ui_paint_rect(p, rect, look->ground);
		}
	}
	if (look->border != 0)
	{
		ui_paint_border(p, rect, 2.0f, radius, look->border);
	}
	if (look->focused)
	{
		ui_paint_focus_ring(p, rect, radius);
	}
}

void ui_items_paint_line(ui_paint* p, ld_rectf box, ui_face face, dd_string text, ui_color color, uint32_t justify)
{
	ui_ctx* c = ui_paint_base(p);
	float h;
	bool clipped = false;
	if (text.len == 0 || box.width <= 0.0f || box.height <= 0.0f)
	{
		return;
	}
	h = ui_text_line_height(c, face);
	if (ui_text_size(c, face, text, INFINITY, false).width > box.width)
	{
		clipped = ui_paint_clip_push(p, box);
	}
	(void)ui_paint_text(p, ui_rectf(box.x, box.y + (box.height - h) * 0.5f, box.width, h), face, text, color, justify,
	                    false);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
}

dd_string ui_items_field_label(ui_ctx* c, const ui_field* f)
{
	return f->label != 0 ? ui_ctx_string(c, f->label) : f->text;
}

dd_string ui_items_field_text(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record, uint64_t key,
                              ld_string_buf* room)
{
	if (f == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	switch (f->type)
	{
	case UI_TYPE_REF:
	case UI_TYPE_STRING:
	case UI_TYPE_CHARS:
	case UI_TYPE_TEXT_ID: return ui_field_string(c, b, f, record);
	default: ui_field_format(c, b, f, record, key, room); return ld_string_buf_text(room);
	}
}

void ui_items_paint_column_header(ui_paint* p, ld_rectf cell, float pad, dd_string label, bool right, bool sorted,
                                  bool descending)
{
	const ui_theme* t = ui_paint_base(p)->theme;
	const float icon = (float)t->metrics.icon;
	ld_rectf text = ui_rectf(cell.x + pad, cell.y, ui_maxf(0.0f, cell.width - 2.0f * pad), cell.height);
	if (sorted && text.width >= icon)
	{
		text.width -= icon;
		ui_paint_chevron(p, ui_rectf(text.x + text.width, cell.y + (cell.height - icon) * 0.5f, icon, icon),
		                 descending ? UI_BOTTOM : UI_TOP, t->header_text);
	}
	ui_items_paint_line(p, text, UI_FACE_BODY, label, t->header_text, right ? UI_JUSTIFY_END : UI_JUSTIFY_START);
}

ui_items_heading ui_items_heading_at(const ui_items_call* k, const ui_items_spot* spot, ld_string_buf* text)
{
	const ui_binding* b = &k->items->binding;
	ui_items_heading h;
	memset(&h, 0, sizeof h);
	if (k->heading != NULL)
	{
		k->heading(k, spot, text, &h);
		return h;
	}
	if (spot->section < b->section_count)
	{
		const ui_section* s = &b->sections[spot->section];
		h.title = s->title;
		h.key = ui_items_section_heading_key(k, s);
		h.count = s->count;
		h.closable = h.key != 0;
		h.closed = (s->flags & UI_SECTION_COLLAPSED) != 0;
		if (k->kind == UI_TABLE && !h.closable)
		{
			h.icon = s->icon;
		}
	}
	return h;
}

void ui_items_paint_heading(ui_paint* p, const ui_items_call* k, ld_rectf rect, const ui_items_heading* h)
{
	const ui_theme* t = k->c->theme;
	const float pad = (float)t->metrics.pad_x;
	const float icon = (float)t->metrics.icon;
	const float gap = (float)t->metrics.gap;
	uint8_t store[24];
	ld_string_buf count = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	float x = rect.x + pad;
	float right = rect.x + rect.width - pad;
	float width;
	ui_paint_rect(p, rect, t->section);
	if (h->closable)
	{
		ui_paint_chevron(p, ui_rectf(x, rect.y + (rect.height - icon) * 0.5f, icon, icon),
		                 h->closed ? UI_RIGHT : UI_BOTTOM, t->section_text);
		x += icon + gap;
	}
	else if (h->icon != 0)
	{
		ui_paint_icon(p, ui_rectf(x, rect.y + (rect.height - icon) * 0.5f, icon, icon), h->icon, UI_FACE_ICONS,
		              t->section_text);
		x += icon + gap;
	}
	ld_string_buf_add_u64(&count, h->count);
	width = ui_text_size(k->c, UI_FACE_SMALL, ld_string_buf_text(&count), INFINITY, false).width;
	ui_items_paint_line(p, ui_rectf(right - width, rect.y, width, rect.height), UI_FACE_SMALL,
	                    ld_string_buf_text(&count), t->text_muted, UI_JUSTIFY_END);
	right -= width + gap;
	ui_items_paint_line(p, ui_rectf(x, rect.y, ui_maxf(0.0f, right - x), rect.height), UI_FACE_BODY, h->title,
	                    t->section_text, UI_JUSTIFY_START);
}

void ui_items_paint_rename(ui_paint* p, const ui_items_call* k, uint32_t position, ld_rectf rect)
{
	const ui_theme* t = k->c->theme;
	const ld_rectf box = k->title != NULL ? k->title(k, position, rect) : rect;
	const ld_rectf ground = ui_rectf(box.x - 2.0f, box.y - 1.0f, box.width + 4.0f, box.height + 2.0f);
	ui_paint_rect(p, ground, t->edit);
	ui_paint_border(p, ground, (float)t->metrics.border, 0.0f, t->focus_ring);
	ui_line_paint(p, &k->items->rename, ui_def_buffer(k->c, k->d), box, UI_FACE_BODY, 0, t->edit_text, no_text());
}

void ui_items_paint_band(ui_paint* p, const ui_items_call* k)
{
	const ui_items* it = k->items;
	ld_rectf r;
	if (it->drag != UI_DRAG_BAND)
	{
		return;
	}
	r = ui_items_to_view(&k->geo, k->gallery_selection ? gallery_band_rect(it->drag_from, it->drag_to)
	                                                   : band_rect(it->drag_from, it->drag_to));
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAND, 0), r);
	ui_paint_rect(p, r, ui_items_fade(k->c->theme->accent, 0.25f));
	ui_paint_border(p, r, 1.0f, 0.0f, k->c->theme->accent);
}

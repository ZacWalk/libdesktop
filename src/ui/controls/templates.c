// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: templates - small definitions whose rows name a binding's fields instead of block offsets, each drawing one
// record - and the built-in ones the collections draw with where a binding names none: a tile, a detail row, a tree
// row. A template is laid out for each record it draws, in four passes over its rows in their depth-first order with
// no recursion: widths up from the leaves, widths and places down from the root, heights up, heights and places down.
// A row's field is 1 + its index in the binding's table; a built-in's names a use (UI_TEMPLATE_BY_USE), and a row
// whose field the binding lacks takes no room, so one built-in serves every binding. Which template draws a record is
// its template field's choice.

#include "controls_internal.h"
#include "items.h"
#include "libdesktop/text/table.h"

#include <math.h>
#include <string.h>

enum
{
	TEXT_ROOM = 256 /* the bytes of a field formatted for a label */
};

/* ---- The built-in templates ----------------------------------------------------------------------------------- */

/* A tile: its picture, as wide as the tile and shaped by its aspect, over its title. */
static const ui_def tile_rows[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 4, .gap = 4, .align = UI_ALIGN_STRETCH},
	{.kind = UI_PICTURE, .grow = 1, .field = UI_TEMPLATE_BY_USE + UI_USE_ASPECT},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .align = UI_JUSTIFY_CENTRE, .field = UI_TEMPLATE_BY_USE + UI_USE_TITLE},
};

/* A detail row: its icon; its title over its subtitle; its badge; its first two columns, at the right. */
static const ui_def detail_rows[] = {
	{.kind = UI_ROW, .children = 5, .pad_x = 6, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .field = UI_TEMPLATE_BY_USE + UI_USE_ICON},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .align = UI_ALIGN_STRETCH},
	{.kind = UI_LABEL, .field = UI_TEMPLATE_BY_USE + UI_USE_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_MUTED, .field = UI_TEMPLATE_BY_USE + UI_USE_SUBTITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_BADGE, .field = UI_TEMPLATE_BY_USE + UI_USE_BADGE},
	{.kind = UI_LABEL, .style = UI_TEXT_MUTED, .align = UI_JUSTIFY_END, .field = UI_TEMPLATE_BY_USE + UI_USE_COLUMN},
	{.kind = UI_LABEL,
     .style = UI_TEXT_MUTED,
     .align = UI_JUSTIFY_END,
     .field = UI_TEMPLATE_BY_USE + 256 + UI_USE_COLUMN},
};

/* A tree row, after the indent and the chevron the tree draws: its icon, its title, its badge. */
static const ui_def tree_rows[] = {
	{.kind = UI_ROW, .children = 3, .gap = 6, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .field = UI_TEMPLATE_BY_USE + UI_USE_ICON},
	{.kind = UI_LABEL, .grow = 1, .field = UI_TEMPLATE_BY_USE + UI_USE_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_BADGE, .field = UI_TEMPLATE_BY_USE + UI_USE_BADGE},
};

static const ui_template tile_template = {tile_rows, sizeof tile_rows / sizeof tile_rows[0], 0, 0};
static const ui_template detail_template = {detail_rows, sizeof detail_rows / sizeof detail_rows[0], 0, 0};
static const ui_template tree_template = {tree_rows, sizeof tree_rows / sizeof tree_rows[0], 0, 0};

const ui_template* ui_template_tile(void)
{
	return &tile_template;
}

const ui_template* ui_template_detail(void)
{
	return &detail_template;
}

const ui_template* ui_template_tree(void)
{
	return &tree_template;
}

/* ---- Which template draws a record ------------------------------------------------------------------------------- */

const ui_template* ui_template_choose(const ui_binding* b, uint32_t position, const ui_template* builtin)
{
	const ui_field* f;
	uint64_t index = 0;
	if (b->templates == NULL || b->template_count == 0)
	{
		return builtin;
	}
	f = ui_binding_field(b, UI_USE_TEMPLATE, 0);
	if (f != NULL && b->records != NULL && position < ui_binding_count(b))
	{
		index = ui_field_u64(f, ui_binding_at(b, ui_binding_record(b, position)));
	}
	if (index >= b->template_count)
	{
		index = 0;
	}
	return &b->templates[index];
}

/* ---- Rows and their fields ------------------------------------------------------------------------------------ */

/* The field a row shows, or null for none. */
static const ui_field* row_field(const ui_binding* b, uint16_t field)
{
	if (field == 0)
	{
		return NULL;
	}
	if ((field & UI_TEMPLATE_BY_USE) != 0)
	{
		return ui_binding_field(b, (uint32_t)(field & 0xFFu), (uint32_t)((field >> 8) & 0x7Fu));
	}
	return (uint32_t)field - 1u < b->field_count ? &b->fields[field - 1u] : NULL;
}

static bool is_box(uint16_t kind)
{
	return kind == UI_ROW || kind == UI_COLUMN;
}

static bool allowed(uint16_t kind)
{
	switch (kind)
	{
	case UI_ROW:
	case UI_COLUMN:
	case UI_LABEL:
	case UI_ICON:
	case UI_PICTURE:
	case UI_CHECK:
	case UI_PROGRESS:
	case UI_SEPARATOR:
	case UI_SPACER: return true;
	default: return false;
	}
}

bool ui_template_valid(const ui_template* t, const ui_binding* b)
{
	uint32_t i;
	if (t->def == NULL || t->count == 0 || t->count > UI_TEMPLATE_ROWS || !is_box(t->def[0].kind))
	{
		return false;
	}
	if (ui_def_next(ui_def_list_make(t->def, t->count), 0) != t->count)
	{
		return false;
	}
	for (i = 0; i < t->count; ++i)
	{
		const ui_def* d = &t->def[i];
		if (!allowed(d->kind) || (!is_box(d->kind) && d->children != 0))
		{
			return false;
		}
		if (d->kind == UI_PICTURE && d->style == UI_PICTURE_STACK)
		{
			const ui_field* count = row_field(b, d->field);
			if (d->height <= 0 || count == NULL || (count->type != UI_TYPE_U32 && count->type != UI_TYPE_U8))
			{
				return false;
			}
		}
		if (d->field != 0 && (d->field & UI_TEMPLATE_BY_USE) == 0 && (uint32_t)d->field - 1u >= b->field_count)
		{
			return false;
		}
		if (is_box(d->kind))
		{
			uint32_t child = i + 1;
			uint32_t n;
			for (n = 0; n < d->children; ++n)
			{
				if (child >= t->count)
				{
					return false;
				}
				child = ui_def_next(ui_def_list_make(t->def, t->count), child);
			}
			if (child > ui_def_next(ui_def_list_make(t->def, t->count), i))
			{
				return false;
			}
		}
	}
	return true;
}

/* ---- Laying a record out -------------------------------------------------------------------------------------- */

typedef struct tpl_row
{
	const ui_field* field; /* what it shows; null: its definition's own */
	float width;           /* what it asks across, then what it is given */
	float height;          /* what it asks down at that width */
	ld_rectf rect;         /* where it lies */
	bool empty;            /* it takes no room */
	bool blank;            /* a label whose field has no text for this record */
} tpl_row;

typedef struct tpl_layout
{
	ui_ctx* c;
	const ui_template* t;
	const ui_binding* b;
	const uint8_t* record;
	uint64_t key;
	tpl_row rows[UI_TEMPLATE_ROWS];
} tpl_layout;

/* The text a label shows: its field's, through the base and the tables, else its definition's. */
static dd_string label_text(const tpl_layout* L, const ui_def* d, const ui_field* f, ld_string_buf* room)
{
	if (f == NULL)
	{
		return ui_def_label(L->c, d);
	}
	return ui_items_field_text(L->c, L->b, f, L->record, L->key, room);
}

static uint32_t icon_of(const tpl_layout* L, const ui_def* d, const ui_field* f)
{
	if (f != NULL)
	{
		return (uint32_t)ui_field_u64(f, L->record);
	}
	return d->icon;
}

static uint32_t icon_count(const tpl_layout* L, const ui_def* d)
{
	if (d->style == UI_ICON_RECORD)
	{
		const ui_field* f = ui_binding_field(L->b, UI_USE_RATING, 0);
		const uint64_t n = f != NULL ? ui_field_u64(f, L->record) : 0;
		return n > 5 ? 5u : n != 0 ? (uint32_t)n : 1u;
	}
	return 1;
}

/* A picture's shape from its aspect field: width over height, or 0 where it has none. */
static float aspect_of(const tpl_layout* L, const ui_field* f)
{
	uint32_t wh[2];
	if (f == NULL || f->type != UI_TYPE_WH32)
	{
		return 0.0f;
	}
	memcpy(wh, L->record + f->at, sizeof wh);
	return wh[0] != 0 && wh[1] != 0 ? (float)wh[0] / (float)wh[1] : 0.0f;
}

static float pad_across(const ui_def* d)
{
	return 2.0f * (float)(d->pad + d->pad_x);
}

static float pad_down(const ui_def* d)
{
	return 2.0f * (float)(d->pad + d->pad_y);
}

static float held(float v, int16_t least, int16_t most)
{
	if (most > 0 && v > (float)most)
	{
		v = (float)most;
	}
	if (least > 0 && v < (float)least)
	{
		v = (float)least;
	}
	return v;
}

/* The children of a box: the first, and the one after each. */
static uint32_t first_child(const tpl_layout* L, uint32_t row)
{
	(void)L;
	return row + 1;
}

static uint32_t next_child(const tpl_layout* L, uint32_t child)
{
	return ui_def_next(ui_def_list_make(L->t->def, L->t->count), child);
}

static uint32_t stack_count(const tpl_layout* L, const tpl_row* r)
{
	const uint64_t n = ui_field_u64(r->field, L->record);
	return n > 3 ? 3u : (uint32_t)n;
}

static float stack_span(uint32_t count)
{
	return count > 1 ? 0.5f * (float)(count + 1) : 1.0f;
}

/* Pass one, leaves up: what each row asks across, and which take no room. */
static void ask_widths(tpl_layout* L, bool fitting)
{
	const ui_metrics* m = &L->c->theme->metrics;
	uint32_t i = L->t->count;
	while (i > 0)
	{
		const ui_def* d;
		tpl_row* r;
		float w = 0.0f;
		i -= 1;
		d = &L->t->def[i];
		r = &L->rows[i];
		r->field = row_field(L->b, d->field);
		r->empty = (d->flags & UI_HIDDEN) != 0 || (d->field != 0 && r->field == NULL && d->kind != UI_PICTURE);
		if (is_box(d->kind))
		{
			uint32_t child = first_child(L, i);
			uint32_t n;
			uint32_t shown = 0;
			const bool centred = d->kind == UI_COLUMN && (d->align & UI_JUSTIFY_MASK) == UI_JUSTIFY_CENTRE;
			for (n = 0; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				tpl_row* cr = &L->rows[child];
				/* A line with nothing to say would push the others off the centre. */
				cr->empty = cr->empty || (centred && cr->blank);
				if (cr->empty)
				{
					continue;
				}
				if (d->kind == UI_ROW)
				{
					w += cr->width + (shown != 0 ? (float)d->gap : 0.0f);
				}
				else
				{
					w = ui_maxf(w, cr->width);
				}
				shown += 1;
			}
			if (shown == 0)
			{
				r->empty = true;
			}
		}
		else if (!r->empty)
		{
			switch (d->kind)
			{
			case UI_LABEL:
			{
				uint8_t store[TEXT_ROOM];
				ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
				const dd_string text = fitting && r->field != NULL && r->field->type == UI_TYPE_QUERY
				                           ? dd_string_make(NULL, 0)
				                           : label_text(L, d, r->field, &room);
				if (text.len == 0 && r->field != NULL)
				{
					r->blank = !fitting;
					w = 0.0f;
				}
				else
				{
					w = ui_text_size(L->c, ui_text_style_face(d->style), text, INFINITY, false).width;
					if (d->style == UI_TEXT_BADGE && text.len != 0)
					{
						w += 8.0f;
					}
				}
				break;
			}
			case UI_ICON:
				r->empty = icon_of(L, d, r->field) == 0;
				w = (float)m->icon * (float)icon_count(L, d);
				break;
			case UI_PICTURE:
				if (d->style == UI_PICTURE_STACK)
				{
					w = (float)d->height * stack_span(stack_count(L, r));
				}
				break;
			case UI_CHECK: w = (float)m->check; break;
			case UI_SEPARATOR: w = 1.0f; break;
			default: w = 0.0f; break;
			}
		}
		if (!r->empty)
		{
			w += pad_across(d);
			if (d->width > 0)
			{
				w = (float)d->width;
			}
			w = held(w, d->min_width, d->max_width);
		}
		r->width = r->empty ? 0.0f : w;
	}
}

/* Whether a row shrinks where its box is short: text and what grows; an icon or a check keeps its size. */
static bool shrinks(const ui_def* d)
{
	return d->grow != 0 || d->kind == UI_LABEL || is_box(d->kind);
}

static float row_width(tpl_layout* L, uint32_t child, uint32_t count, float gap)
{
	float width = 0.0f;
	bool shown = false;
	for (uint32_t n = 0; n < count && child < L->t->count; ++n, child = next_child(L, child))
	{
		if (!L->rows[child].empty)
		{
			width += L->rows[child].width + (shown ? gap : 0.0f);
			shown = true;
		}
	}
	return width;
}

static void give_columns(tpl_layout* L, const ui_def* root, const ui_template_columns* columns, float x)
{
	uint32_t child = 1;
	for (uint32_t i = 0; i < columns->spec->count; ++i)
	{
		const uint32_t count = columns->spec->columns[i].children;
		const float width = columns->widths[i];
		const float padding = ui_minf(width * 0.5f, (float)root->gap * 0.5f);
		const float gap = (float)root->gap;
		const float inner = ui_maxf(0.0f, width - 2.0f * padding);
		float remaining = inner;
		float at = x + padding;
		for (uint32_t n = 0; n < count; ++n)
		{
			const uint32_t next = next_child(L, child);
			tpl_row* r = &L->rows[child];
			if (width <= 0.0f)
			{
				for (uint32_t k = child; k < next; ++k)
				{
					L->rows[k].empty = true;
				}
			}
			else if (!r->empty)
			{
				r->rect.x = at;
				r->width = n + 1 == count ? remaining : ui_minf(r->width, remaining);
				at += r->width + gap;
				remaining = ui_maxf(0.0f, remaining - r->width - gap);
			}
			child = next;
		}
		x += width;
	}
}

/* Pass two, root down: what each row is given across, and where it lies across. */
static void give_widths(tpl_layout* L, ld_rectf box, const ui_template_columns* columns)
{
	uint32_t i;
	L->rows[0].rect.x = box.x;
	L->rows[0].width = box.width;
	for (i = 0; i < L->t->count; ++i)
	{
		const ui_def* d = &L->t->def[i];
		const tpl_row* r = &L->rows[i];
		const float inner_x = r->rect.x + (float)(d->pad + d->pad_x);
		const float inner = ui_maxf(0.0f, r->width - pad_across(d));
		uint32_t child;
		uint32_t n;
		if (!is_box(d->kind) || r->empty)
		{
			continue;
		}
		if (d->kind == UI_ROW)
		{
			if (i == 0 && columns != NULL)
			{
				give_columns(L, d, columns, inner_x);
				continue;
			}
			float asked = 0.0f;
			float shrinkable = 0.0f;
			float spare;
			float x = inner_x;
			uint32_t grow = 0;
			uint32_t shown = 0;
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				if (!L->rows[child].empty)
				{
					asked += L->rows[child].width;
					grow += L->t->def[child].grow;
					shrinkable += shrinks(&L->t->def[child]) ? L->rows[child].width : 0.0f;
					shown += 1;
				}
			}
			spare = inner - asked - (shown > 1 ? (float)(shown - 1) * (float)d->gap : 0.0f);
			if (spare > 0.0f && grow == 0)
			{
				const uint32_t justify = d->align & UI_JUSTIFY_MASK;
				x += justify == UI_JUSTIFY_CENTRE ? spare * 0.5f : (justify == UI_JUSTIFY_END ? spare : 0.0f);
			}
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				tpl_row* cr = &L->rows[child];
				const ui_def* cd = &L->t->def[child];
				float w = cr->width;
				if (cr->empty)
				{
					cr->rect.x = x;
					cr->width = 0.0f;
					continue;
				}
				if (spare > 0.0f && grow != 0)
				{
					w += spare * (float)cd->grow / (float)grow;
				}
				else if (spare < 0.0f && shrinkable > 0.0f && shrinks(cd))
				{
					w = ui_maxf(0.0f, w + spare * w / shrinkable);
				}
				cr->rect.x = x;
				cr->width = w;
				x += w + (float)d->gap;
			}
		}
		else
		{
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				tpl_row* cr = &L->rows[child];
				const uint32_t align = L->t->def[child].align & UI_ALIGN_MASK;
				const float w = ui_minf(cr->width, inner);
				if (align == UI_ALIGN_START || align == UI_ALIGN_CENTRE || align == UI_ALIGN_END)
				{
					const float share = align == UI_ALIGN_START ? 0.0f : (align == UI_ALIGN_END ? 1.0f : 0.5f);
					cr->rect.x = inner_x + (inner - w) * share;
					cr->width = w;
				}
				else
				{
					cr->rect.x = inner_x;
					cr->width = inner;
				}
			}
		}
	}
}

/* Pass three, leaves up: what each row asks down at the width it was given. */
static void ask_heights(tpl_layout* L)
{
	const ui_metrics* m = &L->c->theme->metrics;
	uint32_t i = L->t->count;
	while (i > 0)
	{
		const ui_def* d;
		tpl_row* r;
		float h = 0.0f;
		i -= 1;
		d = &L->t->def[i];
		r = &L->rows[i];
		if (r->empty)
		{
			r->height = 0.0f;
			continue;
		}
		if (is_box(d->kind))
		{
			uint32_t child;
			uint32_t n;
			uint32_t shown = 0;
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				const tpl_row* cr = &L->rows[child];
				if (cr->empty)
				{
					continue;
				}
				if (d->kind == UI_ROW)
				{
					h = ui_maxf(h, cr->height);
				}
				else
				{
					h += cr->height + (shown != 0 ? (float)d->gap : 0.0f);
				}
				shown += 1;
			}
		}
		else
		{
			const float inner = ui_maxf(0.0f, r->width - pad_across(d));
			switch (d->kind)
			{
			case UI_LABEL:
			{
				const ui_face face = ui_text_style_face(d->style);
				if ((d->flags & UI_WRAP) != 0)
				{
					uint8_t store[TEXT_ROOM];
					ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
					h = ui_text_size(L->c, face, label_text(L, d, r->field, &room), inner, true).height;
				}
				h = ui_maxf(h, ui_text_line_height(L->c, face));
				break;
			}
			case UI_ICON: h = (float)m->icon; break;
			case UI_PICTURE:
			{
				const float aspect = aspect_of(L, r->field);
				h = aspect > 0.0f ? inner / aspect : inner;
				break;
			}
			case UI_CHECK: h = (float)m->check; break;
			case UI_PROGRESS: h = (float)m->progress; break;
			case UI_SEPARATOR: h = 1.0f; break;
			default: h = 0.0f; break;
			}
		}
		h += pad_down(d);
		if (d->height > 0)
		{
			h = (float)d->height;
		}
		r->height = held(h, d->min_height, d->max_height);
	}
}

/* Pass four, root down: what each row is given down, and where it lies down. */
static void give_heights(tpl_layout* L, ld_rectf box)
{
	uint32_t i;
	L->rows[0].rect.y = box.y;
	L->rows[0].rect.height = box.height > 0.0f ? box.height : L->rows[0].height;
	L->rows[0].rect.width = L->rows[0].width;
	for (i = 0; i < L->t->count; ++i)
	{
		const ui_def* d = &L->t->def[i];
		tpl_row* r = &L->rows[i];
		const float inner_y = r->rect.y + (float)(d->pad + d->pad_y);
		const float inner = ui_maxf(0.0f, r->rect.height - pad_down(d));
		uint32_t child;
		uint32_t n;
		r->rect.width = r->width;
		if (!is_box(d->kind) || r->empty)
		{
			continue;
		}
		if (d->kind == UI_ROW)
		{
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				tpl_row* cr = &L->rows[child];
				const uint32_t align = L->t->def[child].align & UI_ALIGN_MASK;
				const float h = align == UI_ALIGN_STRETCH ? inner : ui_minf(cr->height, inner);
				const float share = align == UI_ALIGN_START ? 0.0f : (align == UI_ALIGN_END ? 1.0f : 0.5f);
				cr->rect.y = inner_y + (inner - h) * share;
				cr->rect.height = h;
			}
		}
		else
		{
			float asked = 0.0f;
			float growing = 0.0f;
			float y = inner_y;
			float spare;
			uint32_t grow = 0;
			uint32_t shown = 0;
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				if (!L->rows[child].empty)
				{
					asked += L->rows[child].height;
					grow += L->t->def[child].grow;
					growing += L->t->def[child].grow != 0 ? L->rows[child].height : 0.0f;
					shown += 1;
				}
			}
			spare = inner - asked - (shown > 1 ? (float)(shown - 1) * (float)d->gap : 0.0f);
			if (spare > 0.0f && grow == 0)
			{
				const uint32_t justify = d->align & UI_JUSTIFY_MASK;
				y += justify == UI_JUSTIFY_CENTRE ? spare * 0.5f : (justify == UI_JUSTIFY_END ? spare : 0.0f);
			}
			for (n = 0, child = i + 1; n < d->children && child < L->t->count; ++n, child = next_child(L, child))
			{
				tpl_row* cr = &L->rows[child];
				const ui_def* cd = &L->t->def[child];
				float h = cr->height;
				if (cr->empty)
				{
					cr->rect.y = y;
					cr->rect.height = 0.0f;
					continue;
				}
				if (grow != 0 && cd->grow != 0)
				{
					if (spare > 0.0f)
					{
						h += spare * (float)cd->grow / (float)grow;
					}
					else if (spare < 0.0f && growing > 0.0f)
					{
						h = ui_maxf(0.0f, h + spare * h / growing);
					}
				}
				cr->rect.y = y;
				cr->rect.height = h;
				y += h + (float)d->gap;
			}
		}
	}
}

/* Lays the record out in box; a box of no height takes what the template asks. False for a template with no rows. */
static bool lay_out(tpl_layout* L, ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record,
                    uint64_t key, ld_rectf box, const ui_template_columns* columns)
{
	if (t == NULL || t->def == NULL || t->count == 0 || t->count > UI_TEMPLATE_ROWS || record == NULL)
	{
		return false;
	}
	L->c = c;
	L->t = t;
	L->b = b;
	L->record = record;
	L->key = key;
	memset(L->rows, 0, sizeof(tpl_row) * t->count);
	ask_widths(L, false);
	give_widths(L, box, columns);
	ask_heights(L);
	give_heights(L, box);
	return true;
}

ld_sizef ui_template_measure(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, float width)
{
	tpl_layout L;
	if (!lay_out(&L, c, t, b, record, ui_record_key(b, record), ui_rectf(0.0f, 0.0f, width, 0.0f), NULL))
	{
		return ui_sizef(0.0f, 0.0f);
	}
	return ui_sizef(width, L.rows[0].height);
}

bool ui_template_find_columns(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, ld_rectf box,
                              uint32_t use, const ui_template_columns* columns, ld_rectf* out)
{
	tpl_layout L;
	uint32_t i;
	if (!lay_out(&L, c, t, b, record, ui_record_key(b, record), box, columns))
	{
		return false;
	}
	for (i = 0; i < t->count; ++i)
	{
		const tpl_row* r = &L.rows[i];
		if (!r->empty && r->field != NULL && r->field->use == use)
		{
			const ui_def* d = &t->def[i];
			*out = ui_rectf(r->rect.x + (float)(d->pad + d->pad_x), r->rect.y + (float)(d->pad + d->pad_y),
			                ui_maxf(0.0f, r->rect.width - pad_across(d)), ui_maxf(0.0f, r->rect.height - pad_down(d)));
			return true;
		}
	}
	return false;
}

bool ui_template_find(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, ld_rectf box,
                      uint32_t use, ld_rectf* out)
{
	return ui_template_find_columns(c, t, b, record, box, use, NULL, out);
}

void ui_template_fit_columns(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record,
                             const ui_tiles_details* spec, float* widths)
{
	tpl_layout L = {.c = c, .t = t, .b = b, .record = record, .key = ui_record_key(b, record)};
	const float gap = (float)t->def[0].gap;
	uint32_t child = 1;
	ask_widths(&L, true);
	for (uint32_t i = 0; i < spec->count; ++i)
	{
		const ui_tiles_detail_column* col = &spec->columns[i];
		if (col->width == 0 && (col->flags & UI_TILES_DETAIL_FILL) == 0)
		{
			widths[i] = ui_maxf(widths[i], row_width(&L, child, col->children, gap) + gap);
		}
		for (uint32_t n = 0; n < col->children; ++n)
		{
			child = next_child(&L, child);
		}
	}
}

/* ---- Drawing a record ----------------------------------------------------------------------------------------- */

/* What a record's state makes of a colour: the selection's text where it is selected in a control with the keyboard,
   half its alpha where it is cut. */
static ui_color state_color(const tpl_layout* L, ui_color color, uint8_t state)
{
	if ((state & UI_ITEM_SELECTED) != 0 && ui_ctx_focused(L->c) && ui_ctx_window_active(L->c))
	{
		color = L->c->theme->selection_text;
	}
	return (state & UI_ITEM_CUT) != 0 ? ui_items_fade(color, 0.5f) : color;
}

static void paint_picture(ui_paint* p, const tpl_layout* L, const tpl_row* r, ld_rectf box, uint8_t state,
                          bool icon_fallback)
{
	const ui_theme* t = L->c->theme;
	const float alpha = (state & UI_ITEM_CUT) != 0 ? 0.45f : 1.0f;
	const float aspect = aspect_of(L, r->field);
	draw_texture_ref texture;
	ld_size size;
	ld_size wanted;
	uint32_t answer;
	uint32_t icon = 0;
	ld_rectf shape = box;
	if (box.width <= 0.0f || box.height <= 0.0f)
	{
		return;
	}
	wanted.width = (int32_t)ceilf(box.width * L->c->scale);
	wanted.height = (int32_t)ceilf(box.height * L->c->scale);
	memset(&texture, 0, sizeof texture);
	size.width = 0;
	size.height = 0;
	answer = ui_query_picture(L->c, L->key, wanted, &texture, &size, icon_fallback ? &icon : NULL);
	if (answer == UI_PICTURE_SHOWN && size.width > 0 && size.height > 0 && (icon == 0 || texture.generation != 0))
	{
		ld_rect whole;
		memset(&whole, 0, sizeof whole);
		ui_paint_image(p, texture, ui_fit_rect(size, 0, box, UI_FIT_CONTAIN), whole, 0.0f, alpha,
		               DRAW_SAMPLER_BILINEAR);
		return;
	}
	if (icon != 0 && ui_paint_clip_push(p, box))
	{
		ui_paint_icon(p, box, icon, UI_FACE_ICONS, state_color(L, t->text_muted, state));
		ui_paint_clip_pop(p);
		return;
	}
	if (aspect > 0.0f)
	{
		const float clamped = ui_clampf(aspect, 0.01f, 100.0f);
		ld_size shape_size;
		shape_size.width = 1000;
		shape_size.height = (int32_t)(1000.0f / clamped);
		if (shape_size.height < 1)
		{
			shape_size.height = 1;
		}
		shape = ui_fit_rect(shape_size, 0, box, UI_FIT_CONTAIN);
	}
	ui_paint_rect(p, shape, answer == UI_PICTURE_PENDING ? ui_items_fade(t->raised, 0.6f) : t->raised);
}

static void paint_stack(ui_paint* p, const tpl_layout* L, const tpl_row* r, ld_rectf box, uint8_t state)
{
	const uint32_t count = stack_count(L, r);
	const float side = ui_minf(box.height, box.width / stack_span(count));
	if (side <= 0.0f)
	{
		return;
	}
	const float radius = ui_minf(6.0f, side * 0.5f);
	const int32_t pixels = (int32_t)ceilf(side * L->c->scale);
	ui_event q = {.type = UI_Q_PICTURE, .item = L->key, .in.stack.pixels = {pixels, pixels}};
	ld_rectf square = ui_rectf(box.x, box.y + (box.height - side) * 0.5f, side, side);
	if (count == 0)
	{
		ui_paint_round(p, square, radius, L->c->theme->raised);
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		q.in.stack.index = i;
		const ui_reply* reply = NULL;
		draw_texture_ref texture;
		ld_size size;
		if (ui_query(L->c, &q, &reply) == UI_ANSWERED && ui_answer_picture(reply, &texture, &size) &&
		    texture.generation != 0 && size.width > 0 && size.height > 0)
		{
			const int32_t edge = size.width < size.height ? size.width : size.height;
			const int32_t x = (size.width - edge) / 2;
			const int32_t y = (size.height - edge) / 2;
			ui_paint_image(p, texture, square, (ld_rect){x, y, x + edge, y + edge}, radius,
			               (state & UI_ITEM_CUT) != 0 ? 0.45f : 1.0f, DRAW_SAMPLER_BILINEAR);
		}
		else
		{
			ui_paint_round(p, square, radius, L->c->theme->raised);
		}
		square.x += side * 0.5f;
	}
}

typedef struct tpl_measure
{
	ui_ctx* c;
	ui_face face;
} tpl_measure;

static int32_t label_width(void* ctx, dd_string text)
{
	const tpl_measure* m = ctx;
	return (int32_t)ceilf(ui_text_size(m->c, m->face, text, INFINITY, false).width);
}

static void paint_row(ui_paint* p, const tpl_layout* L, uint32_t i, uint8_t state)
{
	const ui_def* d = &L->t->def[i];
	const tpl_row* r = &L->rows[i];
	const ui_theme* t = L->c->theme;
	const ld_rectf inner = ui_rectf(r->rect.x + (float)(d->pad + d->pad_x), r->rect.y + (float)(d->pad + d->pad_y),
	                                ui_maxf(0.0f, r->rect.width - pad_across(d)),
	                                ui_maxf(0.0f, r->rect.height - pad_down(d)));
	switch (d->kind)
	{
	case UI_LABEL:
	{
		uint8_t store[TEXT_ROOM];
		ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
		const dd_string text = label_text(L, d, r->field, &room);
		const ui_face face = ui_text_style_face(d->style);
		const uint32_t justify = d->align & UI_JUSTIFY_MASK;
		ui_color color = ui_text_style_color(t, d->style);
		if (L->c->defs[L->c->row].kind == UI_TILES && r->field != NULL &&
		    (r->field->use == UI_USE_TITLE || r->field == ui_binding_field(L->b, UI_USE_COLUMN, 0)))
		{
			color = ui_tiles_title_color(t, L->b, L->record, color);
		}
		if (d->style == UI_TEXT_BADGE && text.len != 0)
		{
			const ui_field* color_field = ui_binding_field(L->b, UI_USE_COLOR, 0);
			const ui_color tint = color_field != NULL ? (uint32_t)ui_field_u64(color_field, L->record) : 0;
			const ui_color fill = tint != 0 ? ui_items_fade(tint, 0.22f) : t->badge;
			const ui_color border = tint != 0 ? ui_items_fade(tint, 0.45f) : 0;
			const ui_color ink = tint != 0
			                         ? draw_color_to_color32(draw_color_lerp(draw_color_from_color32(tint),
			                                                                 draw_color_from_color32(t->text), 0.25f))
			                         : t->badge_text;
			ui_ctrl_paint_badge(p, inner, face, text, justify, 4.0f, fill, border, ink);
			break;
		}
		color = state_color(L, color, state);
		if ((d->flags & UI_WRAP) != 0)
		{
			(void)ui_paint_text(p, inner, face, text, color, justify, true);
		}
		else if (L->c->defs[L->c->row].kind == UI_LIST && (L->c->defs[L->c->row].style & UI_LIST_ROUNDED) != 0)
		{
			tpl_measure m = {L->c, face};
			const txt_measure measure = {.ctx = &m, .width = label_width};
			uint8_t fitted[TEXT_ROOM * 4];
			dd_string line;
			const dd_status status = txt_fit_text(&measure, text, (int32_t)inner.width,
			                                      dd_slice_u8_make(fitted, sizeof fitted), &line);
			/* An exceptionally long prefix that exceeds scratch still clips at the row's edge. */
			ui_items_paint_line(p, inner, face, status == DD_OK ? line : text, color, justify);
		}
		else
		{
			ui_items_paint_line(p, inner, face, text, color, justify);
		}
		break;
	}
	case UI_ICON:
	{
		const uint32_t icon = icon_of(L, d, r->field);
		if (icon != 0)
		{
			ui_color color = t->text_muted;
			if (d->style == UI_ICON_RECORD)
			{
				const ui_field* f = ui_binding_field(L->b, UI_USE_COLOR, 0);
				const ui_color tint = f != NULL ? (uint32_t)ui_field_u64(f, L->record) : 0;
				if (tint != 0)
				{
					color = draw_color_to_color32(
						draw_color_lerp(draw_color_from_color32(t->text), draw_color_from_color32(tint), 0.5f));
				}
			}
			const uint32_t n = icon_count(L, d);
			const float width = inner.width / (float)n;
			color = state_color(L, color, state);
			for (uint32_t j = 0; j < n; ++j)
			{
				ui_paint_icon(p, ui_rectf(inner.x + (float)j * width, inner.y, width, inner.height), icon,
				              UI_FACE_ICONS, color);
			}
		}
		break;
	}
	case UI_PICTURE:
		if (d->style == UI_PICTURE_STACK)
		{
			paint_stack(p, L, r, inner, state);
		}
		else
		{
			paint_picture(p, L, r, inner, state, d->style == UI_PICTURE_ICON_FALLBACK);
		}
		break;
	case UI_CHECK:
	{
		const float side = ui_minf((float)t->metrics.check, ui_minf(inner.width, inner.height));
		const ld_rectf box = ui_rectf(inner.x + (inner.width - side) * 0.5f, inner.y + (inner.height - side) * 0.5f,
		                              side, side);
		const uint8_t value = (r->field != NULL && ui_field_u64(r->field, L->record) != 0) ? UI_CHECK_ON : UI_CHECK_OFF;
		ui_ctrl_paint_check_box(p, box, value, false, false);
		break;
	}
	case UI_PROGRESS:
	{
		const float h = ui_minf((float)t->metrics.progress, inner.height);
		const ld_rectf track = ui_rectf(inner.x, inner.y + (inner.height - h) * 0.5f, inner.width, h);
		double v = r->field != NULL ? ui_field_f64(r->field, L->record) : 0.0;
		double share = d->max > d->min ? (v - d->min) / (d->max - d->min) : v;
		ui_ctrl_paint_bar(p, track, (float)share, t->fill);
		break;
	}
	case UI_SEPARATOR:
		if (inner.width >= inner.height)
		{
			ui_paint_rect(p, ui_rectf(inner.x, inner.y + inner.height * 0.5f, inner.width, 1.0f), t->divider);
		}
		else
		{
			ui_paint_rect(p, ui_rectf(inner.x + inner.width * 0.5f, inner.y, 1.0f, inner.height), t->divider);
		}
		break;
	default: break;
	}
}

void ui_template_paint_columns(ui_paint* p, const ui_template* t, const ui_binding* b, const uint8_t* record,
                               uint64_t key, ld_rectf box, uint8_t state, const ui_template_columns* columns)
{
	tpl_layout L;
	uint32_t i;
	if (!lay_out(&L, ui_paint_base(p), t, b, record, key, box, columns))
	{
		return;
	}
	for (i = 0; i < t->count; ++i)
	{
		if (!L.rows[i].empty && !is_box(t->def[i].kind))
		{
			paint_row(p, &L, i, state);
		}
	}
}

void ui_template_paint(ui_paint* p, const ui_template* t, const ui_binding* b, const uint8_t* record, uint64_t key,
                       ld_rectf box, uint8_t state)
{
	ui_template_paint_columns(p, t, b, record, key, box, state, NULL);
}

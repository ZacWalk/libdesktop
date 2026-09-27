// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: layout - the window's slots docked to its edges with their splitters, and each view's rows measured and
// arranged: rows and columns that grow, wrap and justify, grids, docks, splits, switches, scrolls and repeats - and the
// layout kinds' own operations: their checks, grounds, bars and the input that drags and scrolls them.

#include "core.h"

ui_ctx* ui_layout_base(ui_layout* l)
{
	return &l->base;
}

void ui_layout_range(ui_layout* l, ui_range range)
{
	ui_ctx* c = &l->base;
	ui_event e;
	if (c->window == NULL || c->view == NULL || c->row >= c->count)
	{
		return;
	}
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_RANGE;
	e.id = c->defs[c->row].id;
	e.item = c->element != 0 ? (uint64_t)(c->element - 1) : 0;
	e.in.range = range;
	ui_core_post(c->window, c->view, &e);
}

/* ---- Rows ----------------------------------------------------------------------------------------------------- */

static float pad_x(const ui_def* d)
{
	return (float)d->pad + (float)d->pad_x;
}

static float pad_y(const ui_def* d)
{
	return (float)d->pad + (float)d->pad_y;
}

static ld_rectf inner_of(const ui_def* d, ld_rectf r)
{
	float px = pad_x(d);
	float py = pad_y(d);
	return ui_rectf(r.x + px, r.y + py, ui_maxf(0.0f, r.width - 2.0f * px), ui_maxf(0.0f, r.height - 2.0f * py));
}

static float less(float avail, float by)
{
	return avail == INFINITY ? INFINITY : ui_maxf(0.0f, avail - by);
}

/* Whether what comes next overruns the room, and so starts a new line. The room is often the very width measuring
 * found, summed in another order, so a hundredth of a pixel is allowed for rounding: an exact fit stays on its line. */
static bool wraps(float end, float room)
{
	return end > room + 0.01f;
}

static const ui_control* layout_control(const ui_def* d, const uint8_t* base)
{
	return d->state != 0 && base != NULL ? (const ui_control*)(const void*)(base + d->state) : NULL;
}

static bool row_hidden(const ui_def* d, const uint8_t* base)
{
	const ui_control* control = layout_control(d, base);
	if (control != NULL)
	{
		return (control->flags & UI_HIDDEN) != 0;
	}
	return (d->flags & UI_HIDDEN) != 0;
}

/* The context's row: what the kind's operation is handed. */
static void at_row(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element)
{
	ui_ctx* c = &l->base;
	c->row = row;
	c->base = base;
	c->base_size = c->view != NULL ? ui_core_block_at(c->view, base).len : 0;
	c->state = row < c->count ? ui_core_state(base, &c->defs[row]) : NULL;
	c->element = element;
}

/* The room a row's width and height, and their limits, leave its content. */
static ld_sizef avail_of(const ui_def* d, ld_sizef avail)
{
	if (d->width > 0)
	{
		avail.width = (float)d->width;
	}
	if (d->height > 0)
	{
		avail.height = (float)d->height;
	}
	if (d->max_width > 0)
	{
		avail.width = ui_minf(avail.width, (float)d->max_width);
	}
	if (d->max_height > 0)
	{
		avail.height = ui_minf(avail.height, (float)d->max_height);
	}
	return avail;
}

static ld_sizef constrain(const ui_def* d, ld_sizef s)
{
	if (d->width > 0)
	{
		s.width = (float)d->width;
	}
	if (d->height > 0)
	{
		s.height = (float)d->height;
	}
	if (d->min_width > 0)
	{
		s.width = ui_maxf(s.width, (float)d->min_width);
	}
	if (d->max_width > 0)
	{
		s.width = ui_minf(s.width, (float)d->max_width);
	}
	if (d->min_height > 0)
	{
		s.height = ui_maxf(s.height, (float)d->min_height);
	}
	if (d->max_height > 0)
	{
		s.height = ui_minf(s.height, (float)d->max_height);
	}
	if (!(s.width >= 0.0f) || s.width == INFINITY)
	{
		s.width = 0.0f;
	}
	if (!(s.height >= 0.0f) || s.height == INFINITY)
	{
		s.height = 0.0f;
	}
	return s;
}

static uint8_t scroll_axes(const ui_def* d)
{
	switch (d->style)
	{
	case UI_SCROLL_HORIZONTAL: return UI_AXIS_X;
	case UI_SCROLL_BOTH: return UI_AXIS_X | UI_AXIS_Y;
	default: return UI_AXIS_Y;
	}
}

static uint32_t repeat_count(const ui_def* d, uint8_t* base)
{
	const ui_repeat_state* s = (const ui_repeat_state*)ui_core_state(base, d);
	uint32_t capacity = ui_core_repeat_capacity(d);
	if (s == NULL)
	{
		return 0;
	}
	return s->count < capacity ? s->count : capacity;
}

static uint32_t switch_shown(const ui_def* d, uint8_t* base)
{
	const ui_switch_state* s = (const ui_switch_state*)ui_core_state(base, d);
	uint32_t shown = s != NULL ? s->shown : 0;
	return d->children == 0 ? 0 : (shown < d->children ? shown : (uint32_t)d->children - 1);
}

/* The first pane's size, the bar's and the second's, along a split's axis. */
static float split_fit(const ui_ctx* c, const ui_def* d, float room, float pos)
{
	float least = d->min > 0.0 ? (float)d->min : (float)c->theme->metrics.split_min;
	float most = d->max > 0.0 ? (float)d->max : room;
	if ((d->flags & UI_SPLIT_RATIO) != 0)
	{
		least = ui_minf(least, room * 0.5f);
	}
	return ui_minf(room, ui_clampf(pos, least, ui_maxf(least, ui_minf(most, room - least))));
}

bool ui_core_scroll_split_rail(const ui_def* d)
{
	return d->kind == UI_SCROLL && d->style == UI_SCROLL_VERTICAL && (d->flags & UI_SCROLL_SPLIT_RAIL) != 0;
}

ld_rectf ui_core_scroll_track_area(const ui_def* d, ld_rectf bounds)
{
	if (ui_core_scroll_split_rail(d))
	{
		const float bottom = bounds.y + bounds.height;
		bounds.y = ui_rail_seam(bounds);
		bounds.height = bottom - bounds.y;
	}
	return bounds;
}

static const ui_def* split_scroll_def(const ui_ctx* c, const ui_def* d)
{
	const uint32_t first = (uint32_t)(d - c->defs) + 1u;
	if (d->style != UI_SPLIT_ROW || first >= c->count)
	{
		return NULL;
	}
	const ui_def* pane = &c->defs[first];
	/* A table that fills a dock, as one with a message over it does, lies along the rail as if it were the pane. */
	if (pane->kind == UI_DOCK && pane->pad == 0 && pane->pad_x == 0 && first + 1 < c->count &&
	    pane[1].kind == UI_TABLE && pane[1].dock == UI_FILL)
	{
		++pane;
	}
	if (ui_core_scroll_split_rail(pane) || (pane->kind == UI_TABLE && (pane->flags & UI_SCROLL_SPLIT_RAIL) != 0))
	{
		return pane;
	}
	if (pane->kind == UI_COLUMN)
	{
		const ui_def_list defs = ui_def_list_make(c->defs, c->count);
		const uint32_t end = ui_def_next(defs, first);
		for (uint32_t row = first + 1; row < end; row = ui_def_next(defs, row))
		{
			const ui_def* child = &c->defs[row];
			if (child->kind == UI_LIST && (child->flags & UI_SCROLL_SPLIT_RAIL) != 0)
			{
				return child;
			}
		}
	}
	return NULL;
}

static float split_bar_width(const ui_ctx* c, const ui_def* d)
{
	return (float)(split_scroll_def(c, d) != NULL ? c->theme->metrics.scroll_bar : c->theme->metrics.splitter);
}

static void split_sizes(const ui_ctx* c, const ui_def* d, const ui_split_state* s, float total, float* first,
                        float* bar)
{
	float b = ui_minf(total, split_bar_width(c, d));
	float room = ui_maxf(0.0f, total - b);
	float pos = s != NULL ? s->position : 0.0f;
	if (pos <= 0.0f)
	{
		uint32_t child = ui_def_child(ui_def_list_make(c->defs, c->count), (uint32_t)(d - c->defs), 0);
		const ui_def* cd = child < c->count ? &c->defs[child] : NULL;
		float asked = cd == NULL ? 0.0f : (d->style == UI_SPLIT_COLUMN ? (float)cd->height : (float)cd->width);
		pos = asked > 0.0f ? asked : room * 0.5f;
	}
	else if ((d->flags & UI_SPLIT_RATIO) != 0)
	{
		pos *= room;
	}
	*first = split_fit(c, d, room, pos);
	*bar = b;
}

/* ---- Measuring ------------------------------------------------------------------------------------------------ */

static uint32_t skip_row(const ui_def* defs, uint32_t count, uint32_t row)
{
	if (row >= count)
	{
		return count;
	}
	return defs[row].children == 0 ? row + 1 : ui_def_next(ui_def_list_make(defs, count), row);
}

static ld_sizef measure_row_next(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail,
                                 uint32_t* next_out);

static ld_sizef measure_row(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail)
{
	return measure_row_next(l, row, base, element, avail, NULL);
}

/* A vertical scroll measures its column at natural height, and may give one child a finite share of the viewport.
   Measuring both the scroll-fit budget and the column's total size in a single pass avoids measuring every child twice. */
static ld_sizef measure_scroll_column(ui_layout* l, uint32_t column, uint8_t* base, uint32_t element, ld_sizef avail,
                                      float viewport_height)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d;
	ld_sizef col_avail;
	uint32_t target = 0;
	uint32_t child;
	uint32_t i;
	if (column >= count || viewport_height == INFINITY)
	{
		return measure_row(l, column, base, element, avail);
	}
	d = &defs[column];
	if (d->kind != (uint16_t)UI_COLUMN || row_hidden(d, base))
	{
		return measure_row(l, column, base, element, avail);
	}
	col_avail = avail_of(d, avail);
	if (col_avail.height != INFINITY)
	{
		return measure_row(l, column, base, element, avail);
	}
	child = column + 1;
	for (i = 0; i < d->children && child < count; ++i)
	{
		const ui_def* cd = &defs[child];
		if ((cd->flags & UI_SCROLL_FIT) != 0 && !row_hidden(cd, base))
		{
			target = child;
			break;
		}
		child = skip_row(defs, count, child);
	}
	if (target == 0)
	{
		return measure_row(l, column, base, element, avail);
	}
	{
		const ld_sizef room = ui_sizef(less(col_avail.width, 2.0f * pad_x(d)), INFINITY);
		const float gap = (float)d->gap;
		float used = 2.0f * pad_y(d);
		float sum = 0.0f;
		float cross = 0.0f;
		uint32_t shown = 0;
		ld_sizef s;
		l->depth += 1;
		child = column + 1;
		for (i = 0; i < d->children && child < count; ++i)
		{
			const ui_def* cd = &defs[child];
			uint32_t next;
			if (row_hidden(cd, base))
			{
				child = skip_row(defs, count, child);
				continue;
			}
			shown += 1;
			if (child == target)
			{
				child = skip_row(defs, count, child);
				continue;
			}
			s = measure_row_next(l, child, base, element, room, &next);
			sum += s.height;
			cross = ui_maxf(cross, s.width);
			if ((cd->flags & UI_SCROLL_DETAIL) == 0)
			{
				used += gap + s.height;
			}
			child = next;
		}
		l->scroll_fit.row = target;
		l->scroll_fit.height = ui_maxf(viewport_height * 0.5f, viewport_height - used);
		s = measure_row(l, target, base, element, room);
		sum += s.height;
		cross = ui_maxf(cross, s.width);
		l->depth -= 1;
		if (shown > 1)
		{
			sum += gap * (float)(shown - 1);
		}
		s = ui_sizef(cross + 2.0f * pad_x(d), sum + 2.0f * pad_y(d));
		return constrain(d, s);
	}
}

static uint32_t layout_line(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner,
                            bool horizontal, bool disabled, ld_sizef* measured);

/* A row's or a column's children: their sum along its axis and their largest across it. */
static ld_sizef measure_line(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef inner,
                             bool horizontal, uint32_t* next_out)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	float gap = (float)d->gap;
	float main_avail = horizontal ? inner.width : inner.height;
	float cross_avail = horizontal ? inner.height : inner.width;
	float sum = 0.0f;
	float cross = 0.0f;
	uint32_t shown = 0;
	uint32_t grow = 0;
	uint32_t grow_rows[16];
	uint32_t grow_count = 0;
	uint32_t child = row + 1;
	uint32_t i;
	if (horizontal && (d->flags & UI_WRAP) != 0 && main_avail != INFINITY)
	{
		/* Wrapped text must be measured at the width it will receive after distributing spare room. */
		ld_sizef measured = {0};
		child = layout_line(l, row, base, element, ui_rectf(0.0f, 0.0f, main_avail, cross_avail), true, false,
		                    &measured);
		if (next_out != NULL)
		{
			*next_out = child;
		}
		return measured;
	}
	for (i = 0; i < d->children && child < count; ++i)
	{
		const ui_def* cd = &defs[child];
		ld_sizef s;
		uint32_t next;
		if (row_hidden(cd, base))
		{
			child = skip_row(defs, count, child);
			continue;
		}
		shown += 1;
		if (cd->grow != 0)
		{
			grow += cd->grow;
			if (grow_count < (uint32_t)(sizeof grow_rows / sizeof grow_rows[0]))
			{
				grow_rows[grow_count] = child;
			}
			grow_count += 1;
			child = skip_row(defs, count, child);
			continue;
		}
		s = measure_row_next(l, child, base, element,
		                     horizontal ? ui_sizef(main_avail, cross_avail) : ui_sizef(cross_avail, main_avail), &next);
		sum += horizontal ? s.width : s.height;
		cross = ui_maxf(cross, horizontal ? s.height : s.width);
		child = next;
	}
	if (next_out != NULL)
	{
		*next_out = child;
	}
	if (grow != 0)
	{
		float rest = less(main_avail, sum + (shown > 1 ? gap * (float)(shown - 1) : 0.0f));
		if (grow_count <= (uint32_t)(sizeof grow_rows / sizeof grow_rows[0]))
		{
			for (i = 0; i < grow_count; ++i)
			{
				const ui_def* cd = &defs[grow_rows[i]];
				float share = rest == INFINITY ? INFINITY : rest * (float)cd->grow / (float)grow;
				ld_sizef s = measure_row(l, grow_rows[i], base, element,
				                         horizontal ? ui_sizef(share, cross_avail) : ui_sizef(cross_avail, share));
				sum += horizontal ? s.width : s.height;
				cross = ui_maxf(cross, horizontal ? s.height : s.width);
			}
		}
		else
		{
			uint32_t gchild = row + 1;
			for (i = 0; i < d->children && gchild < count; ++i)
			{
				const ui_def* cd = &defs[gchild];
				float share;
				ld_sizef s;
				uint32_t next;
				if (cd->grow == 0 || row_hidden(cd, base))
				{
					gchild = skip_row(defs, count, gchild);
					continue;
				}
				share = rest == INFINITY ? INFINITY : rest * (float)cd->grow / (float)grow;
				s = measure_row_next(l, gchild, base, element,
				                     horizontal ? ui_sizef(share, cross_avail) : ui_sizef(cross_avail, share), &next);
				sum += horizontal ? s.width : s.height;
				cross = ui_maxf(cross, horizontal ? s.height : s.width);
				gchild = next;
			}
		}
	}
	if (shown > 1)
	{
		sum += gap * (float)(shown - 1);
	}
	return horizontal ? ui_sizef(sum, cross) : ui_sizef(cross, sum);
}

static ld_sizef measure_grid(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef inner,
                             uint32_t* next_out)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	uint32_t columns = d->columns != 0 ? d->columns : 1;
	float gap = (float)d->gap;
	float cell = inner.width == INFINITY ? INFINITY
	                                     : ui_maxf(0.0f, (inner.width - gap * (float)(columns - 1)) / (float)columns);
	float widest = 0.0f;
	float height = 0.0f;
	float line = 0.0f;
	uint32_t at = 0;
	uint32_t lines = 0;
	uint32_t child = row + 1;
	uint32_t i;
	for (i = 0; i < d->children && child < count; ++i)
	{
		ld_sizef s;
		uint32_t next;
		if (row_hidden(&defs[child], base))
		{
			child = skip_row(defs, count, child);
			continue;
		}
		s = measure_row_next(l, child, base, element, ui_sizef(cell, INFINITY), &next);
		widest = ui_maxf(widest, s.width);
		line = ui_maxf(line, s.height);
		at += 1;
		if (at == columns)
		{
			height += line;
			lines += 1;
			line = 0.0f;
			at = 0;
		}
		child = next;
	}
	if (next_out != NULL)
	{
		*next_out = child;
	}
	if (at != 0)
	{
		height += line;
		lines += 1;
	}
	if (lines > 1)
	{
		height += gap * (float)(lines - 1);
	}
	return ui_sizef(widest * (float)columns + gap * (float)(columns - 1), height);
}

static ld_sizef measure_dock(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef inner,
                             uint32_t* next_out)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	float gap = (float)d->gap;
	float edges_x = 0.0f;
	float edges_y = 0.0f;
	float need_x = 0.0f;
	float need_y = 0.0f;
	float fill_x = 0.0f;
	float fill_y = 0.0f;
	float over_x = 0.0f;
	float over_y = 0.0f;
	uint32_t child = row + 1;
	uint32_t i;
	for (i = 0; i < d->children && child < count; ++i)
	{
		const ui_def* cd = &defs[child];
		ld_sizef s;
		uint32_t next;
		if (row_hidden(cd, base))
		{
			child = skip_row(defs, count, child);
			continue;
		}
		if (cd->dock == UI_OVER)
		{
			s = measure_row_next(l, child, base, element, inner, &next);
			over_x = ui_maxf(over_x, s.width);
			over_y = ui_maxf(over_y, s.height);
			child = next;
			continue;
		}
		s = measure_row_next(l, child, base, element, ui_sizef(less(inner.width, edges_x), less(inner.height, edges_y)),
		                     &next);
		switch (cd->dock)
		{
		case UI_TOP:
		case UI_BOTTOM:
			need_x = ui_maxf(need_x, edges_x + s.width);
			edges_y += s.height + gap;
			break;
		case UI_LEFT:
		case UI_RIGHT:
			need_y = ui_maxf(need_y, edges_y + s.height);
			edges_x += s.width + gap;
			break;
		default:
			fill_x = ui_maxf(fill_x, s.width);
			fill_y += s.height;
			break;
		}
		child = next;
	}
	if (next_out != NULL)
	{
		*next_out = child;
	}
	return ui_sizef(ui_maxf(over_x, ui_maxf(need_x, edges_x + fill_x)),
	                ui_maxf(over_y, ui_maxf(need_y, edges_y + fill_y)));
}

static ld_sizef measure_content(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail,
                                uint32_t* next_out)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	ld_sizef inner = ui_sizef(less(avail.width, 2.0f * pad_x(d)), less(avail.height, 2.0f * pad_y(d)));
	ld_sizef s = ui_sizef(0.0f, 0.0f);
	ui_kind kind;
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		if (next_out != NULL)
		{
			*next_out = skip_row(defs, count, row);
		}
		return s;
	}
	switch (kind)
	{
	case UI_ROW: s = measure_line(l, row, base, element, inner, true, next_out); break;
	case UI_COLUMN: s = measure_line(l, row, base, element, inner, false, next_out); break;
	case UI_GRID: s = measure_grid(l, row, base, element, inner, next_out); break;
	case UI_DOCK: s = measure_dock(l, row, base, element, inner, next_out); break;
	case UI_SPLIT:
	{
		uint32_t a = row + 1;
		uint32_t b = skip_row(defs, count, a);
		if (b >= count || row_hidden(&defs[b], base))
		{
			ld_sizef sa = measure_row(l, a, base, element, inner);
			if (next_out != NULL)
			{
				*next_out = b < count ? skip_row(defs, count, b) : b;
			}
			return sa;
		}
		if (row_hidden(&defs[a], base))
		{
			return measure_row_next(l, b, base, element, inner, next_out);
		}
		ld_sizef sa = measure_row(l, a, base, element, inner);
		ld_sizef sb = measure_row_next(l, b, base, element, inner, next_out);
		float bar = split_bar_width(&l->base, d);
		s = d->style == UI_SPLIT_COLUMN ? ui_sizef(ui_maxf(sa.width, sb.width), sa.height + bar + sb.height)
		                                : ui_sizef(sa.width + bar + sb.width, ui_maxf(sa.height, sb.height));
		break;
	}
	case UI_SWITCH:
	{
		uint32_t child = ui_def_child(ui_def_list_make(defs, count), row, switch_shown(d, base));
		if (child < count && !row_hidden(&defs[child], base))
		{
			s = measure_row(l, child, base, element, inner);
		}
		if (next_out != NULL)
		{
			*next_out = skip_row(defs, count, row);
		}
		break;
	}
	case UI_SCROLL:
	{
		uint8_t axes = scroll_axes(d);
		ld_sizef cs = measure_row_next(l, row + 1, base, element,
		                               ui_sizef((axes & UI_AXIS_X) != 0 ? INFINITY : inner.width,
		                                        (axes & UI_AXIS_Y) != 0 ? INFINITY : inner.height),
		                               next_out);
		s.width = (axes & UI_AXIS_X) != 0 && inner.width != INFINITY ? ui_minf(cs.width, inner.width) : cs.width;
		s.height = (axes & UI_AXIS_Y) != 0 && inner.height != INFINITY ? ui_minf(cs.height, inner.height) : cs.height;
		break;
	}
	case UI_REPEAT:
	{
		uint32_t n = repeat_count(d, base);
		uint32_t e;
		float gap = (float)d->gap;
		bool across = d->style == UI_REPEAT_ROW;
		float x = 0.0f;
		float line = 0.0f;
		float widest = 0.0f;
		float height = 0.0f;
		uint32_t sub_end = 0;
		for (e = 0; e < n; ++e)
		{
			uint8_t* eb = ui_core_repeat_base(base, d, e);
			ld_sizef es;
			if (row_hidden(&defs[row + 1], eb))
			{
				continue;
			}
			es = measure_row_next(l, row + 1, eb, e + 1, inner, sub_end == 0 ? &sub_end : NULL);
			if (!across)
			{
				widest = ui_maxf(widest, es.width);
				height += (height > 0.0f ? gap : 0.0f) + es.height;
				continue;
			}
			if ((d->flags & UI_WRAP) != 0 && inner.width != INFINITY && x > 0.0f &&
			    wraps(x + gap + es.width, inner.width))
			{
				widest = ui_maxf(widest, x);
				height += line + gap;
				x = 0.0f;
				line = 0.0f;
			}
			x += (x > 0.0f ? gap : 0.0f) + es.width;
			line = ui_maxf(line, es.height);
		}
		if (next_out != NULL)
		{
			*next_out = sub_end != 0 ? sub_end : skip_row(defs, count, row);
		}
		s = across ? ui_sizef(ui_maxf(widest, x), height + line) : ui_sizef(widest, height);
		break;
	}
	case UI_LABEL:
	case UI_MARKDOWN:
	case UI_ICON:
	case UI_PICTURE:
	case UI_SEPARATOR:
	case UI_SPACER:
	case UI_BUTTON:
	case UI_CHECK:
	case UI_RADIO:
	case UI_SLIDER:
	case UI_PROGRESS:
	case UI_EDIT:
	case UI_NUMBER:
	case UI_DROPDOWN:
	case UI_COLOR:
	case UI_TABS:
	case UI_BREADCRUMB:
	case UI_COMMANDS:
	case UI_MENU_BAR:
	case UI_MENU:
	case UI_LIST:
	case UI_TABLE:
	case UI_TILES:
	case UI_PROPERTIES:
	case UI_CODE:
	case UI_DIFF:
	case UI_HEX:
	case UI_VIEWER:
	case UI_CHART:
	case UI_FORM:
	case UI_CANVAS:
	{
		const ui_kind_ops* ops = ui_kind_ops_of(kind);
		if (ops != NULL && ops->measure != NULL)
		{
			at_row(l, row, base, element);
			ops->measure(l, d, l->base.state, avail, &s);
		}
		if (next_out != NULL)
		{
			*next_out = skip_row(defs, count, row);
		}
		return s;
	}
	}
	s.width += 2.0f * pad_x(d);
	s.height += 2.0f * pad_y(d);
	return s;
}

/* Keeps how a control whose measures are kept measured: each way, up to UI_MEASURE_AVAILS. */
static void keep_measure(ui_layout* l, uint32_t row, ld_sizef avail, ld_sizef s, bool fit)
{
	for (uint32_t i = 0; i < UI_MEASURES; ++i)
	{
		ui_measure_rt* m = &l->w->measures[i];
		if (m->view != l->base.view || m->row != row || m->avails == UINT32_MAX)
		{
			continue;
		}
		if (fit)
		{
			m->avails = UINT32_MAX;
			return;
		}
		for (uint32_t k = 0; k < m->avails; ++k)
		{
			if (m->avail[k].width == avail.width && m->avail[k].height == avail.height)
			{
				if (m->size[k].width != s.width || m->size[k].height != s.height)
				{
					m->avails = UINT32_MAX;
				}
				return;
			}
		}
		if (m->avails == UI_MEASURE_AVAILS)
		{
			m->avails = UINT32_MAX;
			return;
		}
		m->avail[m->avails] = avail;
		m->size[m->avails] = s;
		m->avails += 1;
		return;
	}
}

static ld_sizef measure_row_body(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail,
                                 uint32_t* next_out);

static ld_sizef measure_row_next(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail,
                                 uint32_t* next_out)
{
	const ld_sizef s = measure_row_body(l, row, base, element, avail, next_out);
	if (l->kept != 0 && base == (uint8_t*)l->base.view && row < l->base.count)
	{
		keep_measure(l, row, avail, s, row != 0 && l->scroll_fit.row == row);
	}
	return s;
}

static ld_sizef measure_row_body(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_sizef avail,
                                 uint32_t* next_out)
{
	const ui_def* d;
	ld_sizef s;
	if (row >= l->base.count || l->depth >= UI_MAX_DEPTH + 2)
	{
		if (next_out != NULL)
		{
			*next_out = l->base.count;
		}
		return ui_sizef(0.0f, 0.0f);
	}
	d = &l->base.defs[row];
	if (row_hidden(d, base))
	{
		if (next_out != NULL)
		{
			*next_out = skip_row(l->base.defs, l->base.count, row);
		}
		return ui_sizef(0.0f, 0.0f);
	}
	avail = avail_of(d, avail);
	const bool fit = row != 0 && l->scroll_fit.row == row;
	if (fit)
	{
		avail.height = ui_minf(avail.height, l->scroll_fit.height);
	}
	l->depth += 1;
	s = measure_content(l, row, base, element, avail, next_out);
	l->depth -= 1;
	s = constrain(d, s);
	if (fit)
	{
		s.height = ui_minf(s.height, ui_maxf((float)d->min_height, l->scroll_fit.height));
	}
	return s;
}

/* ---- Arranging ------------------------------------------------------------------------------------------------ */

typedef struct layout_child
{
	uint32_t row;
	ld_sizef size;
	uint8_t hidden;
	uint8_t measured;
} layout_child;

static uint32_t arrange_row_next(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf bounds,
                                 bool disabled);

/* What is kept of the repeat at row, at base, since its last arrangement; null for none. */
static ui_repeat_rt* kept_repeat(const ui_layout* l, uint32_t row, const uint8_t* base)
{
	const ui_view* view = l->base.view;
	const size_t offset = (size_t)(base - (const uint8_t*)view);
	for (uint32_t i = 0; l->w != NULL && i < (uint32_t)UI_REPEATS; ++i)
	{
		ui_repeat_rt* r = &l->w->repeats[i];
		if (r->view == view && r->row == row && r->offset == offset)
		{
			return r;
		}
	}
	return NULL;
}

/* Takes the bounds from every control in row's subtree and returns the row index right after it. */
static uint32_t hide_node(ui_layout* l, uint32_t row, uint8_t* base)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d;
	ui_control* control;
	if (row >= count)
	{
		return count;
	}
	d = &defs[row];
	control = ui_core_control(base, d);
	if (control != NULL)
	{
		memset(&control->bounds, 0, sizeof control->bounds);
		control->live &= (uint16_t)~(UI_SHOWN | UI_HOT | UI_PRESSED | UI_RELAYOUT);
	}
	if (d->children == 0)
	{
		return row + 1;
	}
	if (ui_core_choices(d))
	{
		return ui_def_next(ui_def_list_make(defs, count), row);
	}
	if (d->kind == (uint16_t)UI_REPEAT)
	{
		uint32_t sub_end = ui_def_next(ui_def_list_make(defs, count), row);
		ui_repeat_rt* kept = kept_repeat(l, row, base);
		uint32_t shown = kept != NULL ? kept->shown : ui_core_repeat_capacity(d);
		uint32_t e;
		for (e = 0; e < shown; ++e)
		{
			uint32_t c = row + 1;
			while (c < sub_end)
			{
				c = hide_node(l, c, ui_core_repeat_base(base, d, e));
			}
		}
		if (kept != NULL)
		{
			kept->shown = 0;
		}
		return sub_end;
	}
	{
		uint32_t c = row + 1;
		uint32_t i;
		for (i = 0; i < d->children && c < count; ++i)
		{
			c = hide_node(l, c, base);
		}
		return c;
	}
}

/* Where a child lies across its parent's axis: its own alignment, or its parent's default - stretched where column says
   the parent is a column. across_width says whether the room across is a width, so a stretched child stops at its own
   greatest size there: max_width, or max_height. */
static void place_across(const ui_def* cd, float start, float room, float asked, bool column, bool across_width,
                         float* at, float* size)
{
	uint32_t align = cd->align & UI_ALIGN_MASK;
	if (align == UI_ALIGN_AUTO)
	{
		align = column ? UI_ALIGN_STRETCH : UI_ALIGN_CENTRE;
	}
	asked = ui_minf(asked, room);
	switch (align)
	{
	case UI_ALIGN_START:
		*at = start;
		*size = asked;
		break;
	case UI_ALIGN_CENTRE:
		*at = start + (room - asked) * 0.5f;
		*size = asked;
		break;
	case UI_ALIGN_END:
		*at = start + room - asked;
		*size = asked;
		break;
	default:
	{
		const int16_t most = across_width ? cd->max_width : cd->max_height;
		*at = start;
		*size = most > 0 ? ui_minf(room, (float)most) : room;
		break;
	}
	}
}

static layout_child* layout_kids_acquire(const ui_layout* l, uint32_t count, layout_child* stack_buf,
                                         uint32_t stack_cap, dd_arena_mark* mark, bool* used_scratch)
{
	*used_scratch = false;
	if (count <= stack_cap)
	{
		return stack_buf;
	}
	if (l->base.scratch != NULL)
	{
		*mark = dd_arena_save(l->base.scratch);
		layout_child* kids = (layout_child*)dd_arena_array(l->base.scratch, count, sizeof(layout_child), 4);
		*used_scratch = kids != NULL;
		return kids;
	}
	return NULL;
}

static uint32_t layout_line(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner,
                            bool horizontal, bool disabled, ld_sizef* measured)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	float gap = (float)d->gap;
	float main_room = horizontal ? inner.width : inner.height;
	float cross_room = horizontal ? inner.height : inner.width;
	layout_child stack_kids[16];
	dd_arena_mark scratch_mark = {0};
	bool used_scratch = false;
	uint32_t n_kids = 0;
	uint32_t child = row + 1;
	uint32_t i;
	if (d->children == 0)
	{
		return row + 1;
	}
	layout_child* kids = layout_kids_acquire(l, d->children, stack_kids, sizeof stack_kids / sizeof stack_kids[0],
	                                         &scratch_mark, &used_scratch);
	if (horizontal && (d->flags & UI_WRAP) != 0)
	{
		float y = 0.0f;
		if (kids != NULL)
		{
			uint32_t line_first = 0;
			for (i = 0; i < d->children && child < count; ++i)
			{
				layout_child* k = &kids[n_kids];
				uint32_t next;
				k->row = child;
				if (row_hidden(&defs[child], base))
				{
					k->hidden = 1;
					k->measured = 0;
					k->size = ui_sizef(0.0f, 0.0f);
					next = skip_row(defs, count, child);
				}
				else if (defs[child].grow != 0 && defs[child].min_width > 0 && defs[child].width == 0)
				{
					/* Pack flexible columns by their minimum, not by the longest unwrapped caption. */
					k->hidden = 0;
					k->measured = 0;
					k->size = ui_sizef(ui_minf(main_room, (float)defs[child].min_width), 0.0f);
					next = skip_row(defs, count, child);
				}
				else
				{
					k->hidden = 0;
					k->measured = 1;
					k->size = measure_row_next(l, child, base, element,
					                           ui_sizef(defs[child].grow != 0 ? INFINITY : main_room, cross_room),
					                           &next);
				}
				n_kids += 1;
				child = next;
			}
			while (line_first < n_kids)
			{
				uint32_t line_end = line_first;
				float x = 0.0f;
				float line = 0.0f;
				uint32_t line_shown = 0;
				uint32_t line_grow = 0;
				float line_gap = gap;
				for (i = line_first; i < n_kids; ++i)
				{
					if (kids[i].hidden != 0)
					{
						line_end = i + 1;
						continue;
					}
					if (line_shown != 0 && wraps(x + gap + kids[i].size.width, main_room))
					{
						break;
					}
					x += (line_shown != 0 ? gap : 0.0f) + kids[i].size.width;
					line = ui_maxf(line, kids[i].size.height);
					line_grow += defs[kids[i].row].grow;
					++line_shown;
					line_end = i + 1;
				}
				const float left_over = ui_maxf(0.0f, main_room - x);
				if (line_grow != 0)
				{
					x += left_over;
					line = 0.0f;
					for (i = line_first; i < line_end; ++i)
					{
						if (kids[i].hidden != 0)
						{
							continue;
						}
						const ui_def* const child_def = &defs[kids[i].row];
						if (child_def->grow != 0 && (!kids[i].measured || left_over > 0.0f))
						{
							const float share = left_over * (float)child_def->grow / (float)line_grow;
							const float width = kids[i].size.width + share;
							const ld_sizef resized = measure_row(l, kids[i].row, base, element,
							                                     ui_sizef(width, cross_room));
							kids[i].size.height = resized.height;
							kids[i].size.width = width;
						}
						line = ui_maxf(line, kids[i].size.height);
					}
				}
				if (measured != NULL)
				{
					measured->width = ui_maxf(measured->width, x);
					measured->height = y + line;
					y += line + gap;
					line_first = line_end;
					continue;
				}
				{
					const uint32_t justify = d->align & UI_JUSTIFY_MASK;
					const float room = ui_maxf(0.0f, main_room - x);
					x = justify == UI_JUSTIFY_CENTRE ? room * 0.5f : justify == UI_JUSTIFY_END ? room : 0.0f;
					if (justify == UI_JUSTIFY_BETWEEN && line_shown > 1)
					{
						line_gap += room / (float)(line_shown - 1);
					}
				}
				for (i = line_first; i < line_end; ++i)
				{
					float cy;
					float ch;
					if (kids[i].hidden != 0)
					{
						(void)hide_node(l, kids[i].row, base);
						continue;
					}
					place_across(&defs[kids[i].row], inner.y + y, line, kids[i].size.height, false, false, &cy, &ch);
					(void)arrange_row_next(l, kids[i].row, base, element,
					                       ui_rectf(inner.x + x, cy, ui_minf(kids[i].size.width, main_room), ch),
					                       disabled);
					x += kids[i].size.width + line_gap;
				}
				y += line + gap;
				line_first = line_end;
			}
			if (used_scratch)
			{
				dd_arena_restore(l->base.scratch, scratch_mark);
			}
			return child;
		}
		/* Scratch OOM fallback for >16 wrapped children. */
		{
			uint32_t end = skip_row(defs, count, row);
			uint32_t line_first = row + 1;
			while (line_first < end)
			{
				uint32_t line_end = line_first;
				float x = 0.0f;
				float line = 0.0f;
				uint32_t line_shown = 0;
				float line_gap = gap;
				for (child = line_first; child < end;)
				{
					ld_sizef s;
					uint32_t next;
					if (row_hidden(&defs[child], base))
					{
						next = skip_row(defs, count, child);
						line_end = next;
						child = next;
						continue;
					}
					s = measure_row_next(l, child, base, element, ui_sizef(main_room, cross_room), &next);
					if (line_shown != 0 && wraps(x + gap + s.width, main_room))
					{
						break;
					}
					x += (line_shown != 0 ? gap : 0.0f) + s.width;
					line = ui_maxf(line, s.height);
					++line_shown;
					line_end = next;
					child = next;
				}
				if (measured != NULL)
				{
					measured->width = ui_maxf(measured->width, x);
					measured->height = y + line;
					y += line + gap;
					line_first = line_end;
					continue;
				}
				{
					const uint32_t justify = d->align & UI_JUSTIFY_MASK;
					const float left_over = ui_maxf(0.0f, main_room - x);
					x = justify == UI_JUSTIFY_CENTRE ? left_over * 0.5f : justify == UI_JUSTIFY_END ? left_over : 0.0f;
					if (justify == UI_JUSTIFY_BETWEEN && line_shown > 1)
					{
						line_gap += left_over / (float)(line_shown - 1);
					}
				}
				for (child = line_first; child < line_end;)
				{
					ld_sizef s;
					float cy;
					float ch;
					if (row_hidden(&defs[child], base))
					{
						child = hide_node(l, child, base);
						continue;
					}
					s = measure_row(l, child, base, element, ui_sizef(main_room, cross_room));
					place_across(&defs[child], inner.y + y, line, s.height, false, false, &cy, &ch);
					child = arrange_row_next(l, child, base, element,
					                         ui_rectf(inner.x + x, cy, ui_minf(s.width, main_room), ch), disabled);
					x += s.width + line_gap;
				}
				y += line + gap;
				line_first = line_end;
			}
			return end;
		}
	}
	{
		float fixed = 0.0f;
		uint32_t shown = 0;
		uint32_t grow = 0;
		float rest;
		float at;
		float between = gap;
		for (i = 0; i < d->children && child < count; ++i)
		{
			const ui_def* cd = &defs[child];
			ld_sizef s = ui_sizef(0.0f, 0.0f);
			uint32_t next;
			bool hid = row_hidden(cd, base);
			bool meas = false;
			if (hid)
			{
				next = skip_row(defs, count, child);
			}
			else
			{
				shown += 1;
				if (cd->grow != 0)
				{
					grow += cd->grow;
					next = skip_row(defs, count, child);
				}
				else
				{
					s = measure_row_next(l, child, base, element,
					                     horizontal ? ui_sizef(main_room, cross_room) : ui_sizef(cross_room, main_room),
					                     &next);
					fixed += horizontal ? s.width : s.height;
					meas = true;
				}
			}
			if (kids != NULL)
			{
				kids[n_kids].row = child;
				kids[n_kids].size = s;
				kids[n_kids].hidden = hid ? 1 : 0;
				kids[n_kids].measured = meas ? 1 : 0;
				n_kids += 1;
			}
			child = next;
		}
		rest = main_room - fixed - (shown > 1 ? gap * (float)(shown - 1) : 0.0f);
		at = horizontal ? inner.x : inner.y;
		if (grow == 0 && rest > 0.0f)
		{
			switch (d->align & UI_JUSTIFY_MASK)
			{
			case UI_JUSTIFY_CENTRE: at += rest * 0.5f; break;
			case UI_JUSTIFY_END: at += rest; break;
			case UI_JUSTIFY_BETWEEN:
				if (shown > 1)
				{
					between = gap + rest / (float)(shown - 1);
				}
				break;
			default: break;
			}
		}
		uint32_t crow = row + 1;
		uint32_t total = kids != NULL ? n_kids : d->children;
		for (i = 0; i < total && (kids != NULL || crow < count); ++i)
		{
			if (kids != NULL)
			{
				crow = kids[i].row;
			}
			const ui_def* cd = &defs[crow];
			float length;
			float cross_at;
			float cross_size;
			ld_sizef s;
			if (kids != NULL ? kids[i].hidden != 0 : row_hidden(cd, base))
			{
				crow = hide_node(l, crow, base);
				continue;
			}
			if (cd->grow != 0)
			{
				uint32_t align = cd->align & UI_ALIGN_MASK;
				bool stretched = align == UI_ALIGN_STRETCH || (align == UI_ALIGN_AUTO && !horizontal);
				length = grow != 0 ? ui_maxf(0.0f, rest) * (float)cd->grow / (float)grow : 0.0f;
				s = stretched ? ui_sizef(0.0f, 0.0f)
				              : measure_row(l, crow, base, element,
				                            horizontal ? ui_sizef(length, cross_room) : ui_sizef(cross_room, length));
			}
			else
			{
				s = kids != NULL
				        ? kids[i].size
				        : measure_row(l, crow, base, element,
				                      horizontal ? ui_sizef(main_room, cross_room) : ui_sizef(cross_room, main_room));
				length = horizontal ? s.width : s.height;
			}
			place_across(cd, horizontal ? inner.y : inner.x, cross_room, horizontal ? s.height : s.width, !horizontal,
			             !horizontal, &cross_at, &cross_size);
			if (!horizontal && l->slot_rail.width == 0.0f && cd->kind == UI_LIST &&
			    (cd->flags & UI_SCROLL_SPLIT_RAIL) != 0)
			{
				const ui_list_state* list = (const ui_list_state*)ui_core_state(base, cd);
				if (list != NULL && list->split_rail.width > 0.0f)
				{
					cross_size = list->split_rail.x + list->split_rail.width - cross_at;
					/* The list reaches the rail's bottom even if the column has a bottom inset. */
					length = ui_maxf(0.0f, list->split_rail.y + list->split_rail.height - at);
				}
			}
			crow = arrange_row_next(l, crow, base, element,
			                        horizontal ? ui_rectf(at, cross_at, length, cross_size)
			                                   : ui_rectf(cross_at, at, cross_size, length),
			                        disabled);
			at += length + between;
		}
		if (used_scratch)
		{
			dd_arena_restore(l->base.scratch, scratch_mark);
		}
		return kids != NULL ? child : crow;
	}
}

static uint32_t arrange_grid_cell(ui_layout* l, uint32_t crow, uint8_t* base, uint32_t element, float cell_x,
                                  float cell, float y, float line, ld_sizef s, bool disabled)
{
	const ui_def* cd = &l->base.defs[crow];
	float cx;
	float cw;
	float cy;
	float ch;
	place_across(cd, cell_x, cell, s.width, true, true, &cx, &cw);
	place_across(cd, y, line, s.height, true, false, &cy, &ch);
	return arrange_row_next(l, crow, base, element, ui_rectf(cx, cy, cw, ch), disabled);
}

static uint32_t arrange_grid(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner, bool disabled)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	uint32_t columns = d->columns != 0 ? d->columns : 1;
	float gap = (float)d->gap;
	float cell = ui_maxf(0.0f, (inner.width - gap * (float)(columns - 1)) / (float)columns);
	float y = inner.y;
	layout_child stack_kids[16];
	dd_arena_mark scratch_mark = {0};
	bool used_scratch = false;
	uint32_t child = row + 1;
	uint32_t i = 0;
	if (d->children == 0)
	{
		return row + 1;
	}
	layout_child* kids = layout_kids_acquire(l, d->children, stack_kids, sizeof stack_kids / sizeof stack_kids[0],
	                                         &scratch_mark, &used_scratch);
	if (kids != NULL)
	{
		uint32_t n_kids = 0;
		for (i = 0; i < d->children && child < count; ++i)
		{
			uint32_t next;
			kids[n_kids].row = child;
			if (row_hidden(&defs[child], base))
			{
				kids[n_kids].hidden = 1;
				kids[n_kids].measured = 0;
				kids[n_kids].size = ui_sizef(0.0f, 0.0f);
				next = skip_row(defs, count, child);
			}
			else
			{
				kids[n_kids].hidden = 0;
				kids[n_kids].measured = 1;
				kids[n_kids].size = measure_row_next(l, child, base, element, ui_sizef(cell, INFINITY), &next);
			}
			n_kids += 1;
			child = next;
		}
		i = 0;
		while (i < n_kids)
		{
			uint32_t first = i;
			uint32_t at = 0;
			float line = 0.0f;
			uint32_t k;
			while (i < n_kids && at < columns)
			{
				if (kids[i].hidden == 0)
				{
					line = ui_maxf(line, kids[i].size.height);
					at += 1;
				}
				i += 1;
			}
			at = 0;
			for (k = first; k < i; ++k)
			{
				if (kids[k].hidden != 0)
				{
					(void)hide_node(l, kids[k].row, base);
				}
				else
				{
					(void)arrange_grid_cell(l, kids[k].row, base, element, inner.x + (cell + gap) * (float)at, cell, y,
					                        line, kids[k].size, disabled);
					at += 1;
				}
			}
			y += line + gap;
		}
		if (used_scratch)
		{
			dd_arena_restore(l->base.scratch, scratch_mark);
		}
		return child;
	}
	while (i < d->children && child < count)
	{
		uint32_t first = child;
		uint32_t first_i = i;
		uint32_t at = 0;
		float line = 0.0f;
		while (i < d->children && child < count && at < columns)
		{
			uint32_t next;
			if (!row_hidden(&defs[child], base))
			{
				ld_sizef s = measure_row_next(l, child, base, element, ui_sizef(cell, INFINITY), &next);
				line = ui_maxf(line, s.height);
				at += 1;
			}
			else
			{
				next = skip_row(defs, count, child);
			}
			child = next;
			i += 1;
		}
		at = 0;
		child = first;
		i = first_i;
		while (i < d->children && child < count && at < columns)
		{
			if (row_hidden(&defs[child], base))
			{
				child = hide_node(l, child, base);
			}
			else
			{
				ld_sizef s = measure_row(l, child, base, element, ui_sizef(cell, INFINITY));
				child = arrange_grid_cell(l, child, base, element, inner.x + (cell + gap) * (float)at, cell, y, line, s,
				                          disabled);
				at += 1;
			}
			i += 1;
		}
		y += line + gap;
	}
	return child;
}

static uint32_t arrange_dock(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner, bool disabled)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	float gap = (float)d->gap;
	ld_rectf rest = inner;
	uint32_t fills = 0;
	uint32_t overs = 0;
	uint32_t fill_rows[16];
	uint32_t over_rows[16];
	uint32_t child = row + 1;
	uint32_t i;
	for (i = 0; i < d->children && child < count; ++i)
	{
		const ui_def* cd = &defs[child];
		ld_sizef s;
		if (row_hidden(cd, base))
		{
			child = hide_node(l, child, base);
			continue;
		}
		if (cd->dock == UI_OVER)
		{
			if (overs < (uint32_t)(sizeof over_rows / sizeof over_rows[0]))
			{
				over_rows[overs] = child;
			}
			overs += 1;
			child = skip_row(defs, count, child);
			continue;
		}
		if (cd->dock == UI_FILL || cd->dock > UI_RIGHT)
		{
			if (fills < (uint32_t)(sizeof fill_rows / sizeof fill_rows[0]))
			{
				fill_rows[fills] = child;
			}
			fills += 1;
			child = skip_row(defs, count, child);
			continue;
		}
		s = measure_row(l, child, base, element, ui_sizef(rest.width, rest.height));
		switch (cd->dock)
		{
		case UI_TOP:
		case UI_BOTTOM:
		{
			const uint32_t align = cd->align & UI_ALIGN_MASK;
			float cx = rest.x;
			float cw = rest.width;
			s.height = ui_minf(s.height, rest.height);
			if (cd->width > 0 && align != UI_ALIGN_AUTO && align != UI_ALIGN_STRETCH)
			{
				place_across(cd, rest.x, rest.width, s.width, true, true, &cx, &cw);
			}
			child = arrange_row_next(l, child, base, element,
			                         ui_rectf(cx, cd->dock == UI_TOP ? rest.y : rest.y + rest.height - s.height, cw,
			                                  s.height),
			                         disabled);
			if (cd->dock == UI_TOP)
			{
				rest.y += s.height + gap;
			}
			rest.height = ui_maxf(0.0f, rest.height - s.height - gap);
			break;
		}
		default:
		{
			const uint32_t align = cd->align & UI_ALIGN_MASK;
			float cy = rest.y;
			float ch = rest.height;
			s.width = ui_minf(s.width, rest.width);
			if (cd->height > 0 && align != UI_ALIGN_AUTO && align != UI_ALIGN_STRETCH)
			{
				place_across(cd, rest.y, rest.height, s.height, false, false, &cy, &ch);
			}
			child = arrange_row_next(l, child, base, element,
			                         ui_rectf(cd->dock == UI_LEFT ? rest.x : rest.x + rest.width - s.width, cy, s.width,
			                                  ch),
			                         disabled);
			if (cd->dock == UI_LEFT)
			{
				rest.x += s.width + gap;
			}
			rest.width = ui_maxf(0.0f, rest.width - s.width - gap);
			break;
		}
		}
	}
	if (fills != 0)
	{
		/* What is left is shared, one above another. */
		float each = ui_maxf(0.0f, (rest.height - gap * (float)(fills - 1)) / (float)fills);
		float y = rest.y;
		if (fills <= (uint32_t)(sizeof fill_rows / sizeof fill_rows[0]))
		{
			for (i = 0; i < fills; ++i)
			{
				(void)arrange_row_next(l, fill_rows[i], base, element, ui_rectf(rest.x, y, rest.width, each), disabled);
				y += each + gap;
			}
		}
		else
		{
			uint32_t c = row + 1;
			for (i = 0; i < d->children && c < count; ++i)
			{
				const ui_def* cd = &defs[c];
				if (row_hidden(cd, base) || (cd->dock != UI_FILL && cd->dock <= UI_RIGHT) || cd->dock == UI_OVER)
				{
					c = skip_row(defs, count, c);
					continue;
				}
				c = arrange_row_next(l, c, base, element, ui_rectf(rest.x, y, rest.width, each), disabled);
				y += each + gap;
			}
		}
	}
	if (overs != 0)
	{
		/* Over the room the rest were given, taking none of it. */
		if (overs <= (uint32_t)(sizeof over_rows / sizeof over_rows[0]))
		{
			for (i = 0; i < overs; ++i)
			{
				(void)arrange_row_next(l, over_rows[i], base, element, inner, disabled);
			}
		}
		else
		{
			uint32_t c = row + 1;
			for (i = 0; i < d->children && c < count; ++i)
			{
				const ui_def* cd = &defs[c];
				if (cd->dock == UI_OVER && !row_hidden(cd, base))
				{
					c = arrange_row_next(l, c, base, element, inner, disabled);
				}
				else
				{
					c = skip_row(defs, count, c);
				}
			}
		}
	}
	return child;
}

static uint32_t arrange_split(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner,
                              bool disabled)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	ui_split_state* s = (ui_split_state*)ui_core_state(base, d);
	uint32_t a = row + 1;
	uint32_t b = skip_row(defs, count, a);
	if (b >= count || row_hidden(&defs[a], base) || row_hidden(&defs[b], base))
	{
		(void)arrange_row_next(l, a, base, element, inner, disabled);
		if (b < count)
		{
			return arrange_row_next(l, b, base, element, inner, disabled);
		}
		return b;
	}
	bool column = d->style == UI_SPLIT_COLUMN;
	float first;
	float bar;
	split_sizes(&l->base, d, s, column ? inner.height : inner.width, &first, &bar);
	if (column)
	{
		(void)arrange_row_next(l, a, base, element, ui_rectf(inner.x, inner.y, inner.width, first), disabled);
		return arrange_row_next(l, b, base, element,
		                        ui_rectf(inner.x, inner.y + first + bar, inner.width,
		                                 ui_maxf(0.0f, inner.height - first - bar)),
		                        disabled);
	}
	else
	{
		const ui_def* scroll = split_scroll_def(&l->base, d);
		const float scroll_width = scroll != NULL && scroll->kind != UI_LIST ? bar : 0.0f;
		if (scroll != NULL && scroll->kind == UI_LIST)
		{
			ui_list_state* list = (ui_list_state*)ui_core_state(base, scroll);
			if (list != NULL)
			{
				list->split_rail = ui_rectf(inner.x + first, inner.y, bar, inner.height);
			}
		}
		(void)arrange_row_next(l, a, base, element, ui_rectf(inner.x, inner.y, first + scroll_width, inner.height),
		                       disabled);
		return arrange_row_next(l, b, base, element,
		                        ui_rectf(inner.x + first + bar, inner.y, ui_maxf(0.0f, inner.width - first - bar),
		                                 inner.height),
		                        disabled);
	}
}

static uint32_t arrange_switch(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner,
                               bool disabled)
{
	const ui_def* defs = l->base.defs;
	uint32_t count = l->base.count;
	const ui_def* d = &defs[row];
	ui_switch_state* s = (ui_switch_state*)ui_core_state(base, d);
	uint32_t shown = switch_shown(d, base);
	uint32_t child = row + 1;
	uint32_t i;
	for (i = 0; i < d->children && child < count; ++i)
	{
		if (i == shown)
		{
			child = arrange_row_next(l, child, base, element, inner, disabled);
		}
		else
		{
			child = hide_node(l, child, base);
		}
	}
	if (s != NULL)
	{
		s->previous = shown;
	}
	return child;
}

static uint32_t arrange_scroll(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf inner,
                               bool disabled)
{
	const ui_def* d = &l->base.defs[row];
	ui_scroll_state* s = (ui_scroll_state*)ui_core_state(base, d);
	uint8_t axes = scroll_axes(d);
	float bar = (float)l->base.theme->metrics.scroll_bar;
	const bool shared_rail = ui_core_scroll_split_rail(d);
	ld_sizef avail = ui_sizef((axes & UI_AXIS_X) != 0 ? INFINITY : inner.width,
	                          (axes & UI_AXIS_Y) != 0 ? INFINITY : inner.height);
	uint32_t next;
	if (shared_rail)
	{
		avail.width = ui_maxf(0.0f, inner.width - bar);
	}
	const uint32_t outer_fit_row = l->scroll_fit.row;
	const float outer_fit_height = l->scroll_fit.height;
	ld_sizef cs = axes == UI_AXIS_Y ? measure_scroll_column(l, row + 1, base, element, avail, inner.height)
	                                : measure_row(l, row + 1, base, element, avail);
	ld_sizef content;
	ld_pointf offset = {0.0f, 0.0f};
	if (!shared_rail && (axes & UI_AXIS_X) == 0 && cs.height > inner.height + 0.5f)
	{
		/* The vertical bar takes its room from the content. */
		avail.width = ui_maxf(0.0f, inner.width - bar);
		cs = axes == UI_AXIS_Y ? measure_scroll_column(l, row + 1, base, element, avail, inner.height)
		                       : measure_row(l, row + 1, base, element, avail);
	}
	content.width = (axes & UI_AXIS_X) != 0 ? ui_maxf(cs.width, inner.width) : avail.width;
	content.height = (axes & UI_AXIS_Y) != 0 ? ui_maxf(cs.height, inner.height) : inner.height;
	if (s != NULL)
	{
		ui_scroller_set(&s->scroll, content, ui_sizef(shared_rail ? avail.width : inner.width, inner.height), axes);
		offset = ui_scroller_offset(&s->scroll);
	}
	next = arrange_row_next(l, row + 1, base, element,
	                        ui_rectf(inner.x - offset.x, inner.y - offset.y, content.width, content.height), disabled);
	l->scroll_fit.row = outer_fit_row;
	l->scroll_fit.height = outer_fit_height;
	return next;
}

/* Unites into acc the bounds of every control of child_count rows from first, and of their children, at base. */
static uint32_t unite_rows(const ui_view* view, uint32_t first, uint32_t child_count, uint8_t* base, ld_rectf* acc)
{
	const ui_def_list defs = ui_def_list_make(view->def, view->count);
	uint32_t row = first;
	uint32_t done = 0;
	while (done < child_count && row < view->count)
	{
		const ui_def* d = &view->def[row];
		const ui_control* c = d->state != 0 ? (const ui_control*)ui_core_state(base, d) : NULL;
		if (c != NULL && c->bounds.width > 0.0f && c->bounds.height > 0.0f)
		{
			if (acc->width > 0.0f)
			{
				float right = ui_maxf(acc->x + acc->width, c->bounds.x + c->bounds.width);
				float bottom = ui_maxf(acc->y + acc->height, c->bounds.y + c->bounds.height);
				acc->x = ui_minf(acc->x, c->bounds.x);
				acc->y = ui_minf(acc->y, c->bounds.y);
				acc->width = right - acc->x;
				acc->height = bottom - acc->y;
			}
			else
			{
				*acc = c->bounds;
			}
		}
		if (d->children == 0)
		{
			row += 1;
		}
		else if (d->kind == (uint16_t)UI_REPEAT)
		{
			uint32_t n = repeat_count(d, base);
			for (uint32_t e = 0; e < n; ++e)
			{
				(void)unite_rows(view, row + 1, d->children, ui_core_repeat_base(base, d, e), acc);
			}
			row = ui_def_next(defs, row);
		}
		else
		{
			row = unite_rows(view, row + 1, d->children, base, acc);
		}
		done += 1;
	}
	return row;
}

/* Keeps where the elements of the repeat at row, at base, now lie. */
static void keep_repeat(ui_layout* l, uint32_t row, uint8_t* base)
{
	ui_window* w = l->w;
	ui_view* view = l->base.view;
	const ui_def* d = &view->def[row];
	size_t offset = (size_t)(base - (uint8_t*)view);
	ui_repeat_rt* r;
	ld_rectf united = {0.0f, 0.0f, 0.0f, 0.0f};
	uint32_t n = repeat_count(d, base);
	if (w == NULL || view->window != w || offset > UINT32_MAX)
	{
		return;
	}
	r = kept_repeat(l, row, base);
	if (r == NULL)
	{
		r = &w->repeats[w->repeats_next];
		w->repeats_next = (w->repeats_next + 1) % (uint32_t)UI_REPEATS;
	}
	for (uint32_t e = 0; e < n; ++e)
	{
		(void)unite_rows(view, row + 1, d->children, ui_core_repeat_base(base, d, e), &united);
	}
	r->view = view;
	r->row = row;
	r->offset = (uint32_t)offset;
	r->shown = n;
	r->united = united;
}

const ld_rectf* ui_core_repeat_united(const ui_window* w, const ui_view* view, uint32_t row, size_t offset)
{
	for (uint32_t i = 0; w != NULL && i < (uint32_t)UI_REPEATS; ++i)
	{
		const ui_repeat_rt* r = &w->repeats[i];
		if (r->view == view && r->row == row && r->offset == offset)
		{
			return &r->united;
		}
	}
	return NULL;
}

static uint32_t arrange_repeat(ui_layout* l, uint32_t row, uint8_t* base, ld_rectf inner, bool disabled)
{
	const ui_def* defs = l->base.defs;
	const ui_def* d = &defs[row];
	uint32_t n = repeat_count(d, base);
	const ui_repeat_rt* kept = kept_repeat(l, row, base);
	/* The elements after those of the last arrangement were hidden by it: only these are visited. */
	uint32_t visited = kept == NULL ? ui_core_repeat_capacity(d) : (kept->shown > n ? kept->shown : n);
	uint32_t sub_end = skip_row(defs, l->base.count, row);
	float gap = (float)d->gap;
	bool across = d->style == UI_REPEAT_ROW;
	bool wrap = (d->flags & UI_WRAP) != 0;
	float x = 0.0f;
	float y = inner.y;
	float line = 0.0f;
	uint32_t e;
	for (e = 0; e < visited; ++e)
	{
		uint8_t* eb = ui_core_repeat_base(base, d, e);
		ld_sizef es;
		if (e >= n || row_hidden(&defs[row + 1], eb))
		{
			uint32_t c = row + 1;
			while (c < sub_end)
			{
				c = hide_node(l, c, eb);
			}
			continue;
		}
		if (!across)
		{
			float cx;
			float cw;
			es = measure_row(l, row + 1, eb, e + 1, ui_sizef(inner.width, INFINITY));
			place_across(&defs[row + 1], inner.x, inner.width, es.width, true, true, &cx, &cw);
			(void)arrange_row_next(l, row + 1, eb, e + 1, ui_rectf(cx, y, cw, es.height), disabled);
			y += es.height + gap;
			continue;
		}
		es = measure_row(l, row + 1, eb, e + 1, ui_sizef(wrap ? inner.width : INFINITY, inner.height));
		if (wrap && x > 0.0f && wraps(x + gap + es.width, inner.width))
		{
			x = 0.0f;
			y += line + gap;
			line = 0.0f;
		}
		x += x > 0.0f ? gap : 0.0f;
		(void)arrange_row_next(l, row + 1, eb, e + 1,
		                       ui_rectf(inner.x + x, y, es.width, wrap ? es.height : ui_maxf(es.height, inner.height)),
		                       disabled);
		x += es.width;
		line = ui_maxf(line, es.height);
	}
	keep_repeat(l, row, base);
	return sub_end;
}

/* Gives a control its bounds, starting its transition where its row names one and it moved. */
static void set_bounds(ui_layout* l, const ui_def* d, ui_control* control, ld_rectf bounds)
{
	ui_window* w = l->w;
	ld_rectf old = control->bounds;
	bool was_shown = (control->live & UI_SHOWN) != 0;
	bool moved = old.x != bounds.x || old.y != bounds.y || old.width != bounds.width || old.height != bounds.height;
	uint16_t props = (uint16_t)(d->motion & (UI_MOTION_MOVE | UI_MOTION_SIZE | UI_MOTION_FADE | UI_MOTION_SLIDE));
	if (moved)
	{
		control->live |= (uint16_t)UI_DIRTY;
	}
	if (props != 0 && w != NULL && (w->flags & UI_WIN_STILL) == 0 && (w->flags & UI_WIN_CLOCK) != 0)
	{
		if (!was_shown && (props & (UI_MOTION_FADE | UI_MOTION_SLIDE)) != 0)
		{
			control->motion = (uint16_t)(props & (UI_MOTION_FADE | UI_MOTION_SLIDE));
			control->start = w->now;
			control->from = bounds;
			control->opacity = 0.0f;
		}
		else if (was_shown && moved && (props & (UI_MOTION_MOVE | UI_MOTION_SIZE)) != 0)
		{
			control->motion = (uint16_t)(props & (UI_MOTION_MOVE | UI_MOTION_SIZE));
			control->start = w->now;
			control->from = old;
		}
		if (control->motion != 0)
		{
			control->live |= (uint16_t)UI_MOVING;
			ui_core_wake(w, w->now + 1.0 / 60.0);
		}
	}
	control->bounds = bounds;
}

static uint32_t arrange_row_next(ui_layout* l, uint32_t row, uint8_t* base, uint32_t element, ld_rectf bounds,
                                 bool disabled)
{
	const ui_def* d;
	ui_control* control;
	ld_rectf inner;
	ui_kind kind;
	uint32_t next = row + 1;
	if (row >= l->base.count || l->depth >= UI_MAX_DEPTH + 2)
	{
		return l->base.count;
	}
	d = &l->base.defs[row];
	control = ui_core_control(base, d);
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return skip_row(l->base.defs, l->base.count, row);
	}
	if (row_hidden(d, base))
	{
		return hide_node(l, row, base);
	}
	if (kind == UI_LIST && control != NULL)
	{
		ui_list_state* list = (ui_list_state*)(void*)control;
		if ((d->flags & UI_SCROLL_SPLIT_RAIL) == 0)
		{
			list->split_rail = (ld_rectf){0};
		}
		else if (l->slot_rail.width > 0.0f)
		{
			list->split_rail = l->slot_rail;
			bounds.width = ui_maxf(0.0f, l->slot_rail.x + l->slot_rail.width - bounds.x);
		}
	}
	if (row != 0 && l->slot_rail.width > 0.0f && ui_core_scroll_split_rail(d) &&
	    bounds.x + bounds.width >= l->slot_rail.x - 0.5f)
	{
		bounds.width = ui_maxf(0.0f, l->slot_rail.x + l->slot_rail.width - bounds.x);
	}
	if (control != NULL)
	{
		set_bounds(l, d, control, bounds);
		control->live |= (uint16_t)UI_SHOWN;
		control->live &= (uint16_t)~UI_RELAYOUT;
		if (disabled)
		{
			control->live |= (uint16_t)UI_LIVE_DISABLED_UP;
		}
		else
		{
			control->live &= (uint16_t)~UI_LIVE_DISABLED_UP;
		}
		disabled = disabled || (control->flags & UI_DISABLED) != 0;
	}
	inner = inner_of(d, bounds);
	if (row == 0 && kind != UI_LIST && l->slot_rail.width > 0.0f)
	{
		inner.width = ui_maxf(0.0f, inner.width - l->slot_rail.width);
	}
	l->depth += 1;
	switch (kind)
	{
	case UI_ROW: next = layout_line(l, row, base, element, inner, true, disabled, NULL); break;
	case UI_COLUMN: next = layout_line(l, row, base, element, inner, false, disabled, NULL); break;
	case UI_GRID: next = arrange_grid(l, row, base, element, inner, disabled); break;
	case UI_DOCK: next = arrange_dock(l, row, base, element, inner, disabled); break;
	case UI_SPLIT: next = arrange_split(l, row, base, element, inner, disabled); break;
	case UI_SWITCH: next = arrange_switch(l, row, base, element, inner, disabled); break;
	case UI_SCROLL: next = arrange_scroll(l, row, base, element, inner, disabled); break;
	case UI_REPEAT: next = arrange_repeat(l, row, base, inner, disabled); break;
	case UI_LABEL:
	case UI_MARKDOWN:
	case UI_ICON:
	case UI_PICTURE:
	case UI_SEPARATOR:
	case UI_SPACER:
	case UI_BUTTON:
	case UI_CHECK:
	case UI_RADIO:
	case UI_SLIDER:
	case UI_PROGRESS:
	case UI_EDIT:
	case UI_NUMBER:
	case UI_DROPDOWN:
	case UI_COLOR:
	case UI_TABS:
	case UI_BREADCRUMB:
	case UI_COMMANDS:
	case UI_MENU_BAR:
	case UI_MENU:
	case UI_LIST:
	case UI_TABLE:
	case UI_TILES:
	case UI_PROPERTIES:
	case UI_CODE:
	case UI_DIFF:
	case UI_HEX:
	case UI_VIEWER:
	case UI_CHART:
	case UI_FORM:
	case UI_CANVAS:
	{
		const ui_kind_ops* ops = ui_kind_ops_of(kind);
		if (ops != NULL && ops->arrange != NULL)
		{
			at_row(l, row, base, element);
			ops->arrange(l, d, l->base.state, bounds);
		}
		next = skip_row(l->base.defs, l->base.count, row);
		break;
	}
	}
	l->depth -= 1;
	return next;
}

/* ---- Views and slots ------------------------------------------------------------------------------------------ */

static void begin_layout(ui_window* w, ui_view* view, ui_layout* l)
{
	memset(l, 0, sizeof *l);
	ui_core_ctx(w, view, 0, ui_core_block(view), 0, &l->base);
	l->w = w;
	l->depth = 0;
}

static void begin_view_layout(ui_window* w, ui_view* view, ui_layout* l)
{
	begin_layout(w, view, l);
	const ui_slot_rt* slot = ui_core_content_rail_slot(view);
	if (slot != NULL)
	{
		l->slot_rail = slot->bar;
		l->slot_rail.x -= view->bounds.x;
		l->slot_rail.y -= view->bounds.y;
	}
}

void ui_core_layout_view(ui_window* w, ui_view* view)
{
	ui_layout l;
	dd_arena_mark mark = dd_arena_save(w->config.scratch);
	begin_view_layout(w, view, &l);
	/* The measures kept are this layout's: each control's way of measuring may change with its view's size. */
	for (uint32_t i = 0; i < UI_MEASURES; ++i)
	{
		ui_measure_rt* m = &w->measures[i];
		if (m->view == view)
		{
			m->avails = 0;
			m->pending = 0;
			l.kept += 1;
		}
	}
	(void)arrange_row_next(&l, 0, (uint8_t*)view, 0, ui_core_popup_body(w, view), false);
	dd_arena_restore(w->config.scratch, mark);
	view->flags &= ~(uint32_t)((uint32_t)UI_VIEW_LAYOUT | (uint32_t)UI_VIEW_PARTIAL);
	/* What moved is read again by assistive technology. */
	ui_core_access(w, view, (uint32_t)UI_ACCESS_STRUCTURE, 0);
}

/* Arranges again the controls of view that changed, each in the bounds it had, where each measures every way it did in
   the view's last layout - so that nothing else of the view would move; false where one does not, and the view is to
   be laid out whole. */
static bool layout_changed_controls(ui_window* w, ui_view* view)
{
	ui_layout l;
	bool same = true;
	dd_arena_mark mark = dd_arena_save(w->config.scratch);
	begin_view_layout(w, view, &l);
	for (uint32_t i = 0; i < UI_MEASURES && same; ++i)
	{
		const ui_measure_rt* m = &w->measures[i];
		if (m->view != view || m->pending == 0)
		{
			continue;
		}
		/* Not measured: its parent placed it by something else - its being hidden, say - so it is laid out whole. */
		if (m->row >= view->count || m->avails == 0 || m->avails == UINT32_MAX)
		{
			same = false;
			break;
		}
		for (uint32_t k = 0; k < m->avails; ++k)
		{
			const ld_sizef s = measure_row(&l, m->row, (uint8_t*)view, 0, m->avail[k]);
			if (s.width != m->size[k].width || s.height != m->size[k].height)
			{
				same = false;
				break;
			}
		}
	}
	for (uint32_t i = 0; i < UI_MEASURES && same; ++i)
	{
		ui_measure_rt* m = &w->measures[i];
		ui_control* control;
		if (m->view != view || m->pending == 0)
		{
			continue;
		}
		m->pending = 0;
		control = ui_core_control((uint8_t*)view, &view->def[m->row]);
		if (control == NULL)
		{
			continue;
		}
		if ((control->live & UI_SHOWN) != 0)
		{
			(void)arrange_row_next(&l, m->row, (uint8_t*)view, 0, control->bounds,
			                       (control->live & UI_LIVE_DISABLED_UP) != 0);
		}
		else
		{
			control->live &= (uint16_t)~UI_RELAYOUT;
		}
	}
	dd_arena_restore(w->config.scratch, mark);
	view->flags &= ~(uint32_t)UI_VIEW_PARTIAL;
	return same;
}

void ui_core_relayout_control(ui_window* w, ui_view* view, uint32_t row)
{
	ui_measure_rt* m = NULL;
	ui_measure_rt* oldest = NULL;
	if (row == 0 || row >= view->count || ui_core_repeat_of(view, row) != UINT32_MAX)
	{
		ui_core_relayout(w, view);
		return;
	}
	w->measure_stamp += 1;
	for (uint32_t i = 0; i < UI_MEASURES && m == NULL; ++i)
	{
		ui_measure_rt* at = &w->measures[i];
		if (at->view == view && at->row == row)
		{
			m = at;
		}
		else if (oldest == NULL || at->view == NULL || (oldest->view != NULL && at->used < oldest->used))
		{
			oldest = at;
		}
	}
	if (m == NULL)
	{
		/* Kept from the next layout of its view on, which it now asks for. */
		if (oldest->view != NULL && oldest->pending != 0 && oldest->view->window == w)
		{
			ui_core_relayout(w, oldest->view);
		}
		memset(oldest, 0, sizeof *oldest);
		oldest->view = view;
		oldest->row = row;
		oldest->used = w->measure_stamp;
		ui_core_relayout(w, view);
		return;
	}
	m->used = w->measure_stamp;
	if ((view->flags & UI_VIEW_LAYOUT) != 0 || m->avails == 0 || m->avails == UINT32_MAX)
	{
		ui_core_relayout(w, view);
		return;
	}
	m->pending = 1;
	view->flags |= UI_VIEW_PARTIAL;
	ui_core_forget_extent(w, view);
	if (ui_core_draws_alone(view, row))
	{
		ui_core_dirty_alone(w, view);
	}
	else
	{
		ui_core_dirty(w, view);
	}
}

ld_sizef ui_core_measure_view(ui_window* w, ui_view* view, ld_sizef avail)
{
	ui_layout l;
	ld_sizef s;
	dd_arena_mark mark = dd_arena_save(w->config.scratch);
	begin_layout(w, view, &l);
	s = measure_row(&l, 0, (uint8_t*)view, 0, avail);
	dd_arena_restore(w->config.scratch, mark);
	return s;
}

void ui_core_forget_extent(ui_window* w, const ui_view* view)
{
	for (uint32_t i = 0; w->slots != NULL && i < w->config.slots; ++i)
	{
		if (w->slots[i].asked_view == view)
		{
			w->slots[i].asked_view = NULL;
		}
	}
}

static bool has_splitter(const ui_slot* s)
{
	return s->split.initial != 0 || s->split.min != 0 || s->split.max != 0 || s->split.max_divisor > 0;
}

static void set_view_bounds(ui_window* w, ui_view* view, ld_rectf bounds)
{
	bool sized = view->bounds.width != bounds.width || view->bounds.height != bounds.height;
	bool moved = view->bounds.x != bounds.x || view->bounds.y != bounds.y;
	view->bounds = bounds;
	if (sized)
	{
		view->flags |= UI_VIEW_NEW;
		view->flags |= UI_VIEW_RESIZED;
		ui_core_relayout(w, view);
	}
	else if (moved)
	{
		ui_core_dirty(w, view);
	}
}

/* The size along a slot's axis: its splitter's place, held to its limits, or what its view asks. */
static float slot_extent(ui_window* w, ui_slot_rt* s, bool vertical, ld_rectf rest)
{
	const ui_slot* def = s->def;
	float room = vertical ? rest.height : rest.width;
	float size;
	if (has_splitter(def))
	{
		float least = def->split.min > 0 ? (float)def->split.min : (float)w->theme.metrics.split_min;
		float most = def->split.max > 0 ? (float)def->split.max : room;
		size = s->size > 0.0f ? s->size : (float)def->split.initial;
		size = ui_clampf(size, least, ui_maxf(least, most));
		s->size = size;
		if (def->split.max_divisor > 0)
		{
			float scale = w->scale > 0.0f ? w->scale : 1.0f;
			float window_extent = (float)(vertical ? w->pixels.height : w->pixels.width) / scale;
			size = ui_minf(size, ui_maxf(least, window_extent / (float)def->split.max_divisor));
			if (s->dragging != 0)
			{
				s->size = size;
			}
		}
	}
	else if (s->view != NULL)
	{
		ld_sizef avail = vertical ? ui_sizef(rest.width, INFINITY) : ui_sizef(INFINITY, rest.height);
		if (s->asked_view != s->view || s->asked_avail.width != avail.width || s->asked_avail.height != avail.height)
		{
			ld_sizef asked = ui_core_measure_view(w, s->view, avail);
			s->asked_view = s->view;
			s->asked_avail = avail;
			s->asked = vertical ? asked.height : asked.width;
		}
		size = s->asked;
	}
	else
	{
		size = 0.0f;
	}
	return ui_clampf(size, 0.0f, room);
}

/* The flagged scroll or list in a left slot, possibly below a header or behind a switch. */
static const ui_def* slot_rail_def(ui_view* view, bool shown)
{
	const ui_def_list defs = ui_def_list_make(view->def, view->count);
	for (uint32_t row = 0; row < view->count;)
	{
		const ui_def* d = &view->def[row];
		if (ui_core_scroll_split_rail(d) || (d->kind == UI_LIST && (d->flags & UI_SCROLL_SPLIT_RAIL) != 0))
		{
			const ui_control* control = ui_core_control((uint8_t*)view, d);
			if (control != NULL && (!shown || (control->live & UI_SHOWN) != 0))
			{
				return d;
			}
		}
		row = d->kind == UI_COLUMN || d->kind == UI_SWITCH ? row + 1 : ui_def_next(defs, row);
	}
	return NULL;
}

static bool slot_can_share_rail(const ui_slot_rt* slot)
{
	return slot->def->dock == UI_LEFT && has_splitter(slot->def) && slot->view != NULL && slot->view->count > 0;
}

bool ui_core_slot_scroll_rail(const ui_slot_rt* slot)
{
	return slot_can_share_rail(slot) && slot_rail_def(slot->view, false) != NULL;
}

const ui_slot_rt* ui_core_content_rail_slot(const ui_view* view)
{
	const ui_window* w = view->window;
	if (w != NULL && view->surface == 0 && view->def[0].state != 0 && !ui_core_scroll_split_rail(&view->def[0]))
	{
		for (uint32_t i = 0; i < w->slot_count; ++i)
		{
			const ui_slot_rt* slot = &w->slots[i];
			if (slot->view == view && ui_core_slot_scroll_rail(slot))
			{
				return slot;
			}
		}
	}
	return NULL;
}

ld_rectf ui_core_slot_resize_bar(const ui_slot_rt* slot)
{
	ld_rectf bar = slot->bar;
	const ui_def* d = slot_can_share_rail(slot) ? slot_rail_def(slot->view, true) : NULL;
	if (d != NULL && d->kind == UI_SCROLL)
	{
		const ui_scroll_state* s = ui_core_state((uint8_t*)slot->view, d);
		const ld_rectf bounds = s->control.bounds;
		const float right = bounds.x + bounds.width + slot->view->bounds.x;
		if (bounds.height > 0.0f && right >= bar.x + bar.width - 0.5f && ui_scroller_overflows(&s->scroll, UI_AXIS_Y))
		{
			const ld_rectf track = ui_core_scroll_track_area(d, bounds);
			bar.height = ui_clampf(track.y + slot->view->bounds.y - bar.y, 0.0f, bar.height);
		}
	}
	else if (d != NULL)
	{
		const ui_control* control = ui_core_control((uint8_t*)slot->view, d);
		const ui_items* items = &((const ui_list_state*)(const void*)control)->items;
		if (control->bounds.height > 0.0f && ui_scroller_overflows(&items->scroll, UI_AXIS_Y))
		{
			bar.height = ui_clampf(control->bounds.y + slot->view->bounds.y - bar.y, ui_rail_seam(bar) - bar.y,
			                       bar.height);
		}
	}
	return bar;
}

static void layout_slots(ui_window* w)
{
	float scale = w->scale > 0.0f ? w->scale : 1.0f;
	ld_rectf rest = ui_rectf(0.0f, 0.0f, (float)w->pixels.width / scale, (float)w->pixels.height / scale);
	ld_rectf empty = {0.0f, 0.0f, 0.0f, 0.0f};
	float bar = (float)w->theme.metrics.splitter;
	uint32_t i;
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		uint16_t dock = s->def->dock;
		float size;
		float b;
		s->bar = empty;
		if (s->shown == 0 || dock == UI_FILL || dock > UI_RIGHT)
		{
			continue;
		}
		const bool shared_rail = ui_core_slot_scroll_rail(s);
		b = has_splitter(s->def) ? (shared_rail ? (float)w->theme.metrics.scroll_bar : bar) : 0.0f;
		size = slot_extent(w, s, dock == UI_TOP || dock == UI_BOTTOM, rest);
		switch (dock)
		{
		case UI_TOP:
			s->bounds = ui_rectf(rest.x, rest.y, rest.width, size);
			s->bar = b > 0.0f ? ui_rectf(rest.x, rest.y + size, rest.width, b) : empty;
			rest.y += size + b;
			rest.height = ui_maxf(0.0f, rest.height - size - b);
			break;
		case UI_BOTTOM:
			s->bounds = ui_rectf(rest.x, rest.y + rest.height - size, rest.width, size);
			s->bar = b > 0.0f ? ui_rectf(rest.x, rest.y + rest.height - size - b, rest.width, b) : empty;
			rest.height = ui_maxf(0.0f, rest.height - size - b);
			break;
		case UI_LEFT:
			if (shared_rail)
			{
				b = ui_minf(b, rest.width - size);
			}
			s->bounds = ui_rectf(rest.x, rest.y, shared_rail ? size + b : size, rest.height);
			s->bar = b > 0.0f ? ui_rectf(rest.x + size, rest.y, b, rest.height) : empty;
			rest.x += size + b;
			rest.width = ui_maxf(0.0f, rest.width - size - b);
			break;
		default:
			s->bounds = ui_rectf(rest.x + rest.width - size, rest.y, size, rest.height);
			s->bar = b > 0.0f ? ui_rectf(rest.x + rest.width - size - b, rest.y, b, rest.height) : empty;
			rest.width = ui_maxf(0.0f, rest.width - size - b);
			break;
		}
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		if (s->shown == 0)
		{
			s->bounds = empty;
			s->bar = empty;
			continue;
		}
		if (s->def->dock == UI_FILL || s->def->dock > UI_RIGHT)
		{
			s->bounds = rest;
		}
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		if (s->view != NULL)
		{
			set_view_bounds(w, s->view, s->shown != 0 ? s->bounds : empty);
		}
	}
}

void ui_core_layout(ui_window* w)
{
	uint32_t round;
	uint32_t i;
	for (round = 0; round < 3; ++round)
	{
		bool again = false;
		if ((w->flags & UI_WIN_LAYOUT) != 0)
		{
			w->flags &= ~(uint32_t)UI_WIN_LAYOUT;
			layout_slots(w);
		}
		ui_core_popups_layout(w);
		for (i = 0; i < w->view_cap; ++i)
		{
			ui_view* view = w->views[i];
			if (view != NULL &&
			    (view->flags & ((uint32_t)UI_VIEW_LAYOUT | (uint32_t)UI_VIEW_PARTIAL)) == (uint32_t)UI_VIEW_PARTIAL &&
			    !layout_changed_controls(w, view))
			{
				ui_core_relayout(w, view);
			}
		}
		for (i = 0; i < w->view_cap; ++i)
		{
			ui_view* view = w->views[i];
			if (view != NULL && (view->flags & UI_VIEW_LAYOUT) != 0)
			{
				ui_core_layout_view(w, view);
			}
		}
		/* A view whose size changed hears it now that layout is done; what it changes is laid out in the next
		   round. */
		for (i = 0; i < w->view_cap; ++i)
		{
			ui_view* view = w->views[i];
			if (view != NULL && (view->flags & UI_VIEW_RESIZED) != 0)
			{
				ui_event e;
				view->flags &= ~(uint32_t)UI_VIEW_RESIZED;
				memset(&e, 0, sizeof e);
				e.type = (uint16_t)UI_EV_RESIZED;
				e.in.size = ui_sizef(view->bounds.width, view->bounds.height);
				(void)ui_core_call(w, view, &e, NULL);
			}
		}
		for (i = 0; i < w->view_cap; ++i)
		{
			if (w->views[i] != NULL &&
			    (w->views[i]->flags & ((uint32_t)UI_VIEW_LAYOUT | (uint32_t)UI_VIEW_PARTIAL)) != 0)
			{
				again = true;
			}
		}
		if (!again && (w->flags & UI_WIN_LAYOUT) == 0)
		{
			break;
		}
	}
}

/* ---- Revealing ------------------------------------------------------------------------------------------------ */

static uint32_t scroll_ancestor(ui_def_list defs, uint32_t at)
{
	for (uint32_t r = at; r-- > 0;)
	{
		if (defs.p[r].kind == UI_SCROLL && at < ui_def_next(defs, r))
		{
			return r;
		}
	}
	return UINT32_MAX;
}

ld_rectf ui_ctx_scrollport(const ui_ctx* c)
{
	ld_rectf port = ui_rectf(0.0f, 0.0f, c->view->bounds.width, c->view->bounds.height);
	const ui_def_list defs = ui_def_list_make(c->defs, c->count);
	for (uint32_t r = scroll_ancestor(defs, c->row); r != UINT32_MAX; r = scroll_ancestor(defs, r))
	{
		const ui_scroll_state* s = ui_core_state(ui_core_base_of(c->view, r, c->element), &c->defs[r]);
		if (s != NULL)
		{
			const ld_rectf inner = inner_of(&c->defs[r], s->control.bounds);
			port = ld_rectf_intersect(port,
			                          ui_rectf(inner.x, inner.y, s->scroll.viewport.width, s->scroll.viewport.height));
		}
	}
	return port;
}

/* target_part is relative to the control, whose position can change as each ancestor scrolls. */
static bool reveal_in_scrolls(ui_window* w, ui_view* view, uint32_t row, uint32_t element, const ld_rectf* target_part)
{
	const ui_def* defs = view->def;
	uint32_t count = view->count;
	uint32_t repeat = row < count ? ui_core_repeat_of(view, row) : UINT32_MAX;
	uint8_t* inner_base = (uint8_t*)view;
	uint32_t at = row;
	uint32_t guard;
	bool moved = false;
	if (row >= count)
	{
		return false;
	}
	if (repeat != UINT32_MAX)
	{
		const ui_repeat_state* rs = (const ui_repeat_state*)ui_core_state((uint8_t*)view, &defs[repeat]);
		uint32_t e = element != 0 ? element : (rs != NULL ? rs->focus : 0);
		inner_base = ui_core_repeat_base((uint8_t*)view, &defs[repeat], e != 0 ? e - 1 : 0);
	}
	/* The scrolls that hold it, innermost first, each scrolled the least that shows it; a row inside the repeat lies
	   in its element, a row outside in the block. */
	for (guard = 0; guard < UI_MAX_DEPTH; ++guard)
	{
		const uint32_t holder = scroll_ancestor(ui_def_list_make(defs, count), at);
		uint8_t* target_base = repeat != UINT32_MAX && row > repeat ? inner_base : (uint8_t*)view;
		ui_control* target = ui_core_control(target_base, &defs[row]);
		if (holder == UINT32_MAX || target == NULL)
		{
			break;
		}
		{
			uint8_t* holder_base = repeat != UINT32_MAX && holder > repeat ? inner_base : (uint8_t*)view;
			ui_scroll_state* s = (ui_scroll_state*)ui_core_state(holder_base, &defs[holder]);
			if (s != NULL)
			{
				ld_rectf vp = inner_of(&defs[holder], s->control.bounds);
				ld_rectf t = target->bounds;
				if (target_part != NULL)
				{
					t = ui_rectf(t.x + target_part->x, t.y + target_part->y, target_part->width, target_part->height);
				}
				t.x = t.x - vp.x + (float)s->scroll.offset.x;
				t.y = t.y - vp.y + (float)s->scroll.offset.y;
				if (ui_scroller_reveal(&s->scroll, t))
				{
					ui_core_layout_view(w, view);
					ui_core_dirty(w, view);
					moved = true;
				}
			}
		}
		at = holder;
	}
	return moved;
}

bool ui_ctx_reveal_in_scrolls(ui_ctx* c, ld_rectf target)
{
	return reveal_in_scrolls(c->window, c->view, c->row, c->element, &target);
}

void ui_core_reveal_control(ui_window* w, ui_view* view, uint32_t row, uint32_t element)
{
	if (row < view->count && (view->def[row].flags & UI_SCROLL_CONTENT) != 0)
	{
		ui_kind kind;
		const ui_kind_ops* ops = ui_kind_from_u16(view->def[row].kind, &kind) ? ui_kind_ops_of(kind) : NULL;
		if (ops != NULL && ops->reveal != NULL)
		{
			ui_ctx c;
			ui_core_ctx(w, view, row, ui_core_block_at(view, ui_core_base_of(view, row, element)), element, &c);
			ops->reveal(&c, &view->def[row], c.state, 0);
			return;
		}
	}
	(void)reveal_in_scrolls(w, view, row, element, NULL);
}
/* ---- The layout kinds ----------------------------------------------------------------------------------------- */

static const char* box_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	uint64_t needs = UI_PANEL | UI_BORDER | UI_CLIP | UI_HIDDEN | UI_DISABLED | UI_CAPTION | UI_TOOLTIP | UI_DROP |
	                 UI_CHROME;
	if (d->state == 0 && !k->in_template && (d->id != 0 || (d->flags & needs) != 0 || d->motion != 0))
	{
		return "a box named by an id, or that draws, clips, hides, disables, moves or is a caption, needs a state";
	}
	if (d->kind == (uint16_t)UI_DOCK)
	{
		uint32_t child = k->row + 1;
		uint32_t i;
		for (i = 0; i < d->children && child < k->count;
		     ++i, child = ui_def_next(ui_def_list_make(k->defs, k->count), child))
		{
			if (k->defs[child].dock > UI_OVER)
			{
				return "a dock's child names no edge";
			}
		}
	}
	return NULL;
}

static void box_paint(ui_paint* p, const ui_def* d, void* state)
{
	const ui_ctx* c = ui_paint_base(p);
	const ui_control* control = (const ui_control*)state;
	float radius = (float)c->theme->metrics.radius;
	if ((d->flags & UI_CHROME) != 0)
	{
		ui_paint_rect(p, control->bounds, c->theme->chrome);
		radius = 0.0f;
	}
	else if ((d->flags & UI_PANEL) != 0)
	{
		ui_paint_round(p, control->bounds, radius, c->theme->panel);
	}
	if ((d->flags & UI_BORDER) != 0)
	{
		ui_paint_border(p, control->bounds, (float)c->theme->metrics.border, (d->flags & UI_PANEL) != 0 ? radius : 0.0f,
		                c->theme->border);
	}
}

static void box_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	(void)s;
	(void)state;
	if ((d->flags & UI_CAPTION) != 0)
	{
		node->role = UI_ROLE_CAPTION;
	}
}

static const ui_kind_ops box_ops = {
	.kind = UI_ROW,
	.state_size = sizeof(ui_box_state),
	.state_align = _Alignof(ui_box_state),
	.flags = UI_KIND_CONTAINER | UI_KIND_TEMPLATE,
	.role = UI_ROLE_GROUP,
	.check = box_check,
	.paint = box_paint,
	.snapshot = box_snapshot,
};

const ui_kind_ops* ui_ops_box(void)
{
	return &box_ops;
}

/* UI_SPLIT */

static const char* split_check(const ui_check* k)
{
	return k->defs[k->row].style > UI_SPLIT_COLUMN ? "a split's style is UI_SPLIT_ROW or UI_SPLIT_COLUMN" : NULL;
}

static ld_rectf split_bar(const ui_ctx* c, const ui_def* d, const ui_split_state* s, const uint8_t* base, bool resize)
{
	const uint32_t a = (uint32_t)(d - c->defs) + 1;
	const uint32_t b = ui_def_next(ui_def_list_make(c->defs, c->count), a);
	if (b >= c->count || row_hidden(&c->defs[a], base) || row_hidden(&c->defs[b], base))
	{
		return (ld_rectf){0};
	}
	ld_rectf inner = inner_of(d, s->control.bounds);
	bool column = d->style == UI_SPLIT_COLUMN;
	float first;
	float bar;
	split_sizes(c, d, s, column ? inner.height : inner.width, &first, &bar);
	const ui_def* scroll = resize ? split_scroll_def(c, d) : NULL;
	const ui_control* control = scroll != NULL ? layout_control(scroll, base) : NULL;
	if (control != NULL && (control->live & UI_SHOWN) != 0)
	{
		if (scroll->kind == UI_SCROLL || scroll->kind == UI_TABLE)
		{
			const ui_scroller* scroller = scroll->kind == UI_TABLE
			                                  ? &((const ui_table_state*)(const void*)control)->items.scroll
			                                  : &((const ui_scroll_state*)(const void*)control)->scroll;
			if (ui_scroller_overflows(scroller, UI_AXIS_Y))
			{
				const float header = scroll->kind == UI_TABLE ? (float)c->theme->metrics.header : 0.0f;
				inner.height = ui_minf(inner.height, ui_maxf(header, ui_rail_seam(inner) - inner.y));
			}
		}
		else
		{
			const ui_list_state* list = (const ui_list_state*)(const void*)control;
			if (ui_scroller_overflows(&list->items.scroll, UI_AXIS_Y) && control->bounds.height > 0.0f)
			{
				inner.height = ui_clampf(control->bounds.y - inner.y, ui_rail_seam(inner) - inner.y, inner.height);
			}
		}
	}
	return column ? ui_rectf(inner.x, inner.y + first, inner.width, bar)
	              : ui_rectf(inner.x + first, inner.y, bar, inner.height);
}

ld_rectf ui_core_split_resize_bar(const ui_view* view, const ui_def* d, const ui_split_state* s, const uint8_t* base)
{
	if (view->window == NULL)
	{
		return (ld_rectf){0};
	}
	const ui_ctx c = {.defs = view->def, .count = view->count, .theme = &view->window->theme};
	return split_bar(&c, d, s, base, true);
}

static void split_paint(ui_paint* p, const ui_def* d, void* state)
{
	const ui_split_state* s = (const ui_split_state*)state;
	const ui_ctx* c = ui_paint_base(p);
	ui_core_paint_rail(p, split_bar(c, d, s, c->base, false), split_bar(c, d, s, c->base, true),
	                   d->style == UI_SPLIT_COLUMN, s->hot != 0 || s->dragging != 0);
}

static bool split_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_split_state* s = (ui_split_state*)state;
	ld_rectf bar = split_bar(c, d, s, c->base, true);
	ld_rectf inner = inner_of(d, s->control.bounds);
	bool column = d->style == UI_SPLIT_COLUMN;
	float along = column ? in->at.y : in->at.x;
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
		if (s->dragging != 0)
		{
			float pos = along - s->grab - (column ? inner.y : inner.x);
			if ((d->flags & UI_SPLIT_RATIO) != 0)
			{
				float room = (column ? inner.height : inner.width) - split_bar_width(c, d);
				if (room > 0.0f)
				{
					s->position = split_fit(c, d, room, pos) / room;
				}
			}
			else
			{
				s->position = ui_maxf(1.0f, pos);
			}
			ui_input_cursor(ic, column ? UI_CURSOR_SIZE_V : UI_CURSOR_SIZE_H);
			ui_ctx_relayout(c);
			return true;
		}
		{
			uint8_t hot = ld_rectf_contains(bar, in->at) ? 1 : 0;
			if (hot != s->hot)
			{
				s->hot = hot;
				ui_ctx_dirty(c);
			}
			if (hot != 0)
			{
				ui_input_cursor(ic, column ? UI_CURSOR_SIZE_V : UI_CURSOR_SIZE_H);
				return true;
			}
		}
		return false;
	case UI_IN_POINTER_LEAVE:
		if (s->hot != 0)
		{
			s->hot = 0;
			ui_ctx_dirty(c);
		}
		return false;
	case UI_IN_POINTER_DOWN:
		if (in->button == UI_POINTER_LEFT && ld_rectf_contains(bar, in->at))
		{
			s->dragging = 1;
			s->start = s->position;
			s->grab = along - (column ? bar.y : bar.x);
			ui_input_capture(ic);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_POINTER_UP:
		if (s->dragging != 0 && in->button == UI_POINTER_LEFT)
		{
			s->dragging = 0;
			ui_input_release(ic);
			ui_ctx_dirty(c);
			if (s->position != s->start)
			{
				(void)ui_emit_number(ic, UI_EV_COMMIT, 0, (double)s->position);
			}
			return true;
		}
		return false;
	case UI_IN_KEY_DOWN:
	case UI_IN_CAPTURE_LOST:
		if (in->kind == UI_IN_KEY_DOWN && in->key != UI_KEY_ESCAPE)
		{
			return false;
		}
		if (s->dragging != 0)
		{
			s->dragging = 0;
			s->position = s->start;
			ui_input_release(ic);
			ui_ctx_relayout(c);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	default: return false;
	}
}

static const ui_kind_ops split_ops = {
	.kind = UI_SPLIT,
	.state_size = sizeof(ui_split_state),
	.state_align = _Alignof(ui_split_state),
	.flags = UI_KIND_CONTAINER | UI_KIND_STATE | UI_KIND_HOVER,
	.role = UI_ROLE_GROUP,
	.check = split_check,
	.paint = split_paint,
	.input = split_input,
};

const ui_kind_ops* ui_ops_split(void)
{
	return &split_ops;
}

/* UI_SWITCH */

static const ui_kind_ops switch_ops = {
	.kind = UI_SWITCH,
	.state_size = sizeof(ui_switch_state),
	.state_align = _Alignof(ui_switch_state),
	.flags = UI_KIND_CONTAINER | UI_KIND_STATE,
	.role = UI_ROLE_GROUP,
};

const ui_kind_ops* ui_ops_switch(void)
{
	return &switch_ops;
}

/* UI_SCROLL */

static const char* scroll_check(const ui_check* k)
{
	return k->defs[k->row].style > UI_SCROLL_BOTH ? "a scroll's style is UI_SCROLL_VERTICAL, HORIZONTAL or BOTH" : NULL;
}

static bool scroll_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_scroll_state* s = (ui_scroll_state*)state;
	const ui_scroll_point before = s->scroll.offset;
	const ld_rectf bounds = s->control.bounds;
	const ld_rectf track = ui_core_scroll_track_area(d, ui_core_scroll_split_rail(d) ? bounds : inner_of(d, bounds));
	bool taken = ui_scroller_input(ic, &s->scroll, track, in);
	if (before.x != s->scroll.offset.x || before.y != s->scroll.offset.y)
	{
		ui_ctx_relayout(c);
	}
	return taken;
}

static void scroll_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_scroll_state* s = (const ui_scroll_state*)state;
	(void)sc;
	(void)d;
	if (s->scroll.content.height > (double)s->scroll.viewport.height + 0.5 ||
	    s->scroll.content.width > (double)s->scroll.viewport.width + 0.5)
	{
		node->state |= UI_STATE_SCROLLABLE;
		node->actions |= UI_CAN_SCROLL;
	}
	node->value = (double)s->scroll.offset.y;
	node->max = s->scroll.content.height > (double)s->scroll.viewport.height
	                ? s->scroll.content.height - (double)s->scroll.viewport.height
	                : 0.0;
}

static dd_status scroll_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_scroll_state* s = (ui_scroll_state*)state;
	(void)d;
	if (action->kind != (uint32_t)UI_DO_SCROLL)
	{
		return DD_UNSUPPORTED;
	}
	if (ui_scroller_by(&s->scroll, action->delta))
	{
		ui_ctx_relayout(c);
	}
	return DD_OK;
}

static const ui_kind_ops scroll_ops = {
	.kind = UI_SCROLL,
	.state_size = sizeof(ui_scroll_state),
	.state_align = _Alignof(ui_scroll_state),
	.flags = UI_KIND_CONTAINER | UI_KIND_STATE | UI_KIND_WHEEL | UI_KIND_HOVER,
	.role = UI_ROLE_SCROLL_PANE,
	.check = scroll_check,
	.input = scroll_input,
	.snapshot = scroll_snapshot,
	.act = scroll_act,
};

const ui_kind_ops* ui_ops_scroll(void)
{
	return &scroll_ops;
}

/* UI_REPEAT */

static const char* repeat_check(const ui_check* k)
{
	return k->defs[k->row].style > UI_REPEAT_ROW ? "a repeat's style is UI_REPEAT_COLUMN or UI_REPEAT_ROW" : NULL;
}

static void repeat_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_repeat_state* s = (ui_repeat_state*)state;
	uint32_t capacity = ui_core_repeat_capacity(d);
	(void)c;
	if (s->count > capacity)
	{
		s->count = capacity;
	}
	if (s->hot > s->count)
	{
		s->hot = 0;
	}
	if (s->focus > s->count)
	{
		s->focus = 0;
	}
}

static void repeat_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_repeat_state* s = (ui_repeat_state*)state;
	s->hot = 0;
	s->focus = 0;
	repeat_update(c, d, state);
}

static void repeat_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_repeat_state* s = (const ui_repeat_state*)state;
	(void)sc;
	(void)d;
	node->value = (double)s->count;
}

static const ui_kind_ops repeat_ops = {
	.kind = UI_REPEAT,
	.state_size = sizeof(ui_repeat_state),
	.state_align = _Alignof(ui_repeat_state),
	.flags = UI_KIND_CONTAINER | UI_KIND_STATE,
	.role = UI_ROLE_GROUP,
	.check = repeat_check,
	.init = repeat_init,
	.update = repeat_update,
	.snapshot = repeat_snapshot,
};

const ui_kind_ops* ui_ops_repeat(void)
{
	return &repeat_ops;
}

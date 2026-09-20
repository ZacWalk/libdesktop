// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what a control that scrolls keeps and does: its offset held to its content, the bars - their tracks and
// thumbs, drawn and dragged - and the wheel and keys that move it.

#include "core.h"

static double clamp_d(double v, double lo, double hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void clamp_offset(ui_scroller* s)
{
	const double max_x = s->content.width > (double)s->viewport.width ? s->content.width - (double)s->viewport.width
	                                                                  : 0.0;
	const double max_y = s->content.height > (double)s->viewport.height ? s->content.height - (double)s->viewport.height
	                                                                    : 0.0;
	s->offset.x = (s->axes & UI_AXIS_X) != 0 ? clamp_d(s->offset.x, 0.0, max_x) : 0.0;
	s->offset.y = (s->axes & UI_AXIS_Y) != 0 ? clamp_d(s->offset.y, 0.0, max_y) : 0.0;
}

void ui_scroller_extend(ui_scroller* s, ui_scroll_size content, ld_sizef viewport, uint8_t axes)
{
	s->content = content;
	s->viewport = viewport;
	s->axes = axes;
	clamp_offset(s);
}

void ui_scroller_set(ui_scroller* s, ld_sizef content, ld_sizef viewport, uint8_t axes)
{
	const ui_scroll_size extent = {(double)content.width, (double)content.height};
	ui_scroller_extend(s, extent, viewport, axes);
}

bool ui_scroller_to(ui_scroller* s, ui_scroll_point at)
{
	const ui_scroll_point old = s->offset;
	s->offset = at;
	clamp_offset(s);
	return old.x != s->offset.x || old.y != s->offset.y;
}

bool ui_scroller_by(ui_scroller* s, ld_pointf delta)
{
	const ui_scroll_point to = {s->offset.x + (double)delta.x, s->offset.y + (double)delta.y};
	return ui_scroller_to(s, to);
}

bool ui_scroller_reveal_at(ui_scroller* s, ui_scroll_point at, ld_sizef size)
{
	ui_scroll_point to = s->offset;
	if ((s->axes & UI_AXIS_X) != 0)
	{
		if (at.x < to.x)
		{
			to.x = at.x;
		}
		else if (at.x + (double)size.width > to.x + (double)s->viewport.width)
		{
			to.x = at.x + (double)size.width - (double)s->viewport.width;
		}
	}
	if ((s->axes & UI_AXIS_Y) != 0)
	{
		if (at.y < to.y)
		{
			to.y = at.y;
		}
		else if (at.y + (double)size.height > to.y + (double)s->viewport.height)
		{
			to.y = at.y + (double)size.height - (double)s->viewport.height;
		}
	}
	return ui_scroller_to(s, to);
}

bool ui_scroller_reveal(ui_scroller* s, ld_rectf target)
{
	const ui_scroll_point at = {(double)target.x, (double)target.y};
	return ui_scroller_reveal_at(s, at, ui_sizef(target.width, target.height));
}

bool ui_scroller_overflows(const ui_scroller* s, uint8_t axis)
{
	if ((s->axes & axis) == 0)
	{
		return false;
	}
	return axis == UI_AXIS_X ? s->content.width > (double)s->viewport.width + 0.5
	                         : s->content.height > (double)s->viewport.height + 0.5;
}

static bool shared_rail(const ui_ctx* c)
{
	return c->row < c->count && (c->defs[c->row].flags & UI_SCROLL_SPLIT_RAIL) != 0;
}

static ld_rectf scroll_hit(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis)
{
	float bar = (float)c->theme->metrics.scroll_bar;
	ld_rectf r = {0.0f, 0.0f, 0.0f, 0.0f};
	if (!ui_scroller_overflows(s, axis))
	{
		return r;
	}
	/* A shared table excludes the rail from both the column viewport and horizontal travel. */
	const bool table = shared_rail(c) && c->defs[c->row].kind == UI_TABLE;
	if (axis == UI_AXIS_Y)
	{
		r.x = bounds.x + bounds.width - (table ? 0.0f : bar);
		r.y = bounds.y;
		r.width = bar;
		r.height = bounds.height - (!table && ui_scroller_overflows(s, UI_AXIS_X) ? bar : 0.0f);
	}
	else
	{
		r.x = bounds.x;
		r.y = bounds.y + bounds.height - bar;
		r.width = bounds.width - (!table && ui_scroller_overflows(s, UI_AXIS_Y) ? bar : 0.0f);
		r.height = bar;
	}
	r.width = ui_maxf(0.0f, r.width);
	r.height = ui_maxf(0.0f, r.height);
	return r;
}

ld_rectf ui_scroller_track(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis)
{
	ld_rectf track = scroll_hit(c, s, bounds, axis);
	if (axis == UI_AXIS_Y && shared_rail(c))
	{
		const float gap = ui_rail_gap(track.height * 100.0f / UI_RAIL_SCROLL_PERCENT);
		track.y += gap * 0.5f;
		track.height -= gap * 1.5f;
	}
	return track;
}

ld_rectf ui_scroller_thumb(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis)
{
	ld_rectf track = ui_scroller_track(c, s, bounds, axis);
	ld_rectf r = track;
	const double content = axis == UI_AXIS_Y ? s->content.height : s->content.width;
	const double view = (double)(axis == UI_AXIS_Y ? s->viewport.height : s->viewport.width);
	const double offset = axis == UI_AXIS_Y ? s->offset.y : s->offset.x;
	float length = axis == UI_AXIS_Y ? track.height : track.width;
	float thumb;
	double range;
	float at;
	if (track.width <= 0.0f || track.height <= 0.0f || content <= 0.0)
	{
		return r;
	}
	thumb = ui_maxf((float)c->theme->metrics.scroll_thumb, (float)((double)length * view / content));
	thumb = ui_minf(thumb, length);
	range = content - view;
	at = range > 0.0 ? (float)((double)(length - thumb) * offset / range) : 0.0f;
	if (axis == UI_AXIS_Y)
	{
		r.y = track.y + at;
		r.height = thumb;
	}
	else
	{
		r.x = track.x + at;
		r.width = thumb;
	}
	return r;
}

void ui_scroller_paint(ui_paint* p, const ui_scroller* s, ld_rectf bounds)
{
	const ui_ctx* c = ui_paint_base(p);
	uint8_t axes[2] = {UI_AXIS_Y, UI_AXIS_X};
	size_t i;
	for (i = 0; i < 2; ++i)
	{
		ld_rectf track = ui_scroller_track(c, s, bounds, axes[i]);
		ld_rectf thumb;
		bool hot = s->hot == axes[i] || s->dragging == axes[i];
		if (track.width <= 0.0f)
		{
			continue;
		}
		thumb = ui_scroller_thumb(c, s, bounds, axes[i]);
		const ui_color color = hot ? c->theme->scroll_thumb_hover : c->theme->scroll_thumb;
		if (axes[i] == UI_AXIS_Y && shared_rail(c))
		{
			ld_rect line = ui_px_rect(c, ui_rectf(track.x + track.width * 0.5f, track.y, 0.0f, track.height));
			line.right = line.left + 1;
			draw_list_fill_rect(&p->rec, line, ui_color_draw(c->theme->divider));
			const int32_t half = ui_rail_half_width(c, ui_minf(thumb.width, hot ? 7.0f : 3.0f));
			ld_rect mark = ui_px_rect(c, thumb);
			mark.left = line.left - half;
			mark.right = line.right + half;
			draw_list_fill_rounded_rect(&p->rec, mark, half + 1, ui_color_draw(color));
			continue;
		}
		if (hot)
		{
			ui_paint_rect(p, track, c->theme->scroll_track);
		}
		if (axes[i] == UI_AXIS_Y)
		{
			const float width = ui_minf(thumb.width, hot ? 7.0f : 3.0f);
			thumb.x += (thumb.width - width) * 0.5f;
			thumb.width = width;
		}
		else
		{
			const float width = ui_minf(thumb.height, hot ? 7.0f : 3.0f);
			thumb.y += (thumb.height - width) * 0.5f;
			thumb.height = width;
		}
		ui_paint_round(p, thumb, ui_minf(thumb.width, thumb.height) * 0.5f, color);
	}
}

/* Where the content's offset is when a thumb lies at a point along its track. */
static double offset_at(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis, float along)
{
	ld_rectf track = ui_scroller_track(c, s, bounds, axis);
	ld_rectf thumb = ui_scroller_thumb(c, s, bounds, axis);
	float length = axis == UI_AXIS_Y ? track.height : track.width;
	float size = axis == UI_AXIS_Y ? thumb.height : thumb.width;
	float start = axis == UI_AXIS_Y ? track.y : track.x;
	const double range = axis == UI_AXIS_Y ? s->content.height - (double)s->viewport.height
	                                       : s->content.width - (double)s->viewport.width;
	float room = length - size;
	if (room <= 0.0f)
	{
		return 0.0;
	}
	return (double)ui_clampf((along - start) / room, 0.0f, 1.0f) * range;
}

bool ui_scroller_input(ui_input_ctx* ic, ui_scroller* s, ld_rectf bounds, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	uint8_t axes[2] = {UI_AXIS_Y, UI_AXIS_X};
	size_t i;
	switch (in->kind)
	{
	case UI_IN_WHEEL:
	{
		ld_pointf d = in->delta;
		if ((s->axes & UI_AXIS_Y) == 0 && d.x == 0.0f)
		{
			d.x = d.y;
			d.y = 0.0f;
		}
		if (ui_scroller_by(s, d))
		{
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	}
	case UI_IN_POINTER_DOWN:
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		for (i = 0; i < 2; ++i)
		{
			ld_rectf track = scroll_hit(c, s, bounds, axes[i]);
			ld_rectf thumb = ui_scroller_thumb(c, s, bounds, axes[i]);
			float along = axes[i] == UI_AXIS_Y ? in->at.y : in->at.x;
			if (track.width <= 0.0f || !ld_rectf_contains(track, in->at))
			{
				continue;
			}
			if (ld_rectf_contains(thumb, in->at) ||
			    (axes[i] == UI_AXIS_Y && shared_rail(c) &&
			     ((along < thumb.y && s->offset.y == 0.0) ||
			      (along >= thumb.y + thumb.height && s->offset.y >= s->content.height - (double)s->viewport.height))))
			{
				s->dragging = axes[i];
				s->grab = along - (axes[i] == UI_AXIS_Y ? thumb.y : thumb.x);
			}
			else
			{
				float page = axes[i] == UI_AXIS_Y ? s->viewport.height : s->viewport.width;
				float before = axes[i] == UI_AXIS_Y ? thumb.y : thumb.x;
				ld_pointf d = {0.0f, 0.0f};
				float step = along < before ? -page * 0.9f : page * 0.9f;
				if (axes[i] == UI_AXIS_Y)
				{
					d.y = step;
				}
				else
				{
					d.x = step;
				}
				(void)ui_scroller_by(s, d);
			}
			ui_input_capture(ic);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_POINTER_MOVE:
		if (s->dragging != 0)
		{
			float along = s->dragging == UI_AXIS_Y ? in->at.y : in->at.x;
			const double o = offset_at(c, s, bounds, s->dragging, along - s->grab);
			ui_scroll_point to = s->offset;
			if (s->dragging == UI_AXIS_Y)
			{
				to.y = o;
			}
			else
			{
				to.x = o;
			}
			if (ui_scroller_to(s, to))
			{
				ui_ctx_dirty(c);
			}
			return true;
		}
		{
			uint8_t hot = 0;
			for (i = 0; i < 2; ++i)
			{
				ld_rectf track = scroll_hit(c, s, bounds, axes[i]);
				if (track.width > 0.0f && ld_rectf_contains(track, in->at))
				{
					hot = axes[i];
				}
			}
			if (hot != s->hot)
			{
				s->hot = hot;
				ui_ctx_dirty(c);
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
	case UI_IN_POINTER_UP:
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		if (s->dragging != 0)
		{
			s->dragging = 0;
			ui_input_release(ic);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		if (s->dragging != 0)
		{
			s->dragging = 0;
			ui_input_release(ic);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_KEY_DOWN:
	{
		ui_scroll_point to = s->offset;
		bool y = (s->axes & UI_AXIS_Y) != 0;
		double page = (double)(y ? s->viewport.height : s->viewport.width) * 0.9;
		const double all = y ? s->content.height : s->content.width;
		if (!ui_key_plain(in))
		{
			return false;
		}
		switch (in->key)
		{
		case UI_KEY_PAGE_UP: page = -page; break;
		case UI_KEY_PAGE_DOWN: break;
		case UI_KEY_HOME: page = -all; break;
		case UI_KEY_END: page = all; break;
		default: return false;
		}
		if (y)
		{
			to.y += page;
		}
		else
		{
			to.x += page;
		}
		if (ui_scroller_to(s, to))
		{
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	}
	default: return false;
	}
}

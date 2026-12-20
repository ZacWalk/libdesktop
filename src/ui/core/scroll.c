// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what a control that scrolls keeps and does: its offset held to its content, the bars - their tracks and
// thumbs, drawn and dragged - and the wheel and keys that move it.

#include "core.h"

static void clamp_offset(ui_scroller* s)
{
	float max_x = ui_maxf(0.0f, s->content.width - s->viewport.width);
	float max_y = ui_maxf(0.0f, s->content.height - s->viewport.height);
	s->offset.x = (s->axes & UI_AXIS_X) != 0 ? ui_clampf(s->offset.x, 0.0f, max_x) : 0.0f;
	s->offset.y = (s->axes & UI_AXIS_Y) != 0 ? ui_clampf(s->offset.y, 0.0f, max_y) : 0.0f;
}

void ui_scroller_set(ui_scroller* s, ld_sizef content, ld_sizef viewport, uint8_t axes)
{
	s->content = content;
	s->viewport = viewport;
	s->axes = axes;
	clamp_offset(s);
}

bool ui_scroller_by(ui_scroller* s, ld_pointf delta)
{
	ld_pointf old = s->offset;
	s->offset.x += delta.x;
	s->offset.y += delta.y;
	clamp_offset(s);
	return old.x != s->offset.x || old.y != s->offset.y;
}

bool ui_scroller_reveal(ui_scroller* s, ld_rectf target)
{
	ld_pointf old = s->offset;
	if ((s->axes & UI_AXIS_X) != 0)
	{
		if (target.x < s->offset.x)
		{
			s->offset.x = target.x;
		}
		else if (target.x + target.width > s->offset.x + s->viewport.width)
		{
			s->offset.x = target.x + target.width - s->viewport.width;
		}
	}
	if ((s->axes & UI_AXIS_Y) != 0)
	{
		if (target.y < s->offset.y)
		{
			s->offset.y = target.y;
		}
		else if (target.y + target.height > s->offset.y + s->viewport.height)
		{
			s->offset.y = target.y + target.height - s->viewport.height;
		}
	}
	clamp_offset(s);
	return old.x != s->offset.x || old.y != s->offset.y;
}

bool ui_scroller_overflows(const ui_scroller* s, uint8_t axis)
{
	if ((s->axes & axis) == 0)
	{
		return false;
	}
	return axis == UI_AXIS_X ? s->content.width > s->viewport.width + 0.5f
	                         : s->content.height > s->viewport.height + 0.5f;
}

ld_rectf ui_scroller_track(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis)
{
	float bar = (float)c->theme->metrics.scroll_bar;
	ld_rectf r = {0.0f, 0.0f, 0.0f, 0.0f};
	if (!ui_scroller_overflows(s, axis))
	{
		return r;
	}
	if (axis == UI_AXIS_Y)
	{
		r.x = bounds.x + bounds.width - bar;
		r.y = bounds.y;
		r.width = bar;
		r.height = bounds.height - (ui_scroller_overflows(s, UI_AXIS_X) ? bar : 0.0f);
	}
	else
	{
		r.x = bounds.x;
		r.y = bounds.y + bounds.height - bar;
		r.width = bounds.width - (ui_scroller_overflows(s, UI_AXIS_Y) ? bar : 0.0f);
		r.height = bar;
	}
	r.width = ui_maxf(0.0f, r.width);
	r.height = ui_maxf(0.0f, r.height);
	return r;
}

ld_rectf ui_scroller_thumb(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis)
{
	ld_rectf track = ui_scroller_track(c, s, bounds, axis);
	ld_rectf r = track;
	float content = axis == UI_AXIS_Y ? s->content.height : s->content.width;
	float view = axis == UI_AXIS_Y ? s->viewport.height : s->viewport.width;
	float offset = axis == UI_AXIS_Y ? s->offset.y : s->offset.x;
	float length = axis == UI_AXIS_Y ? track.height : track.width;
	float thumb;
	float range;
	float at;
	if (track.width <= 0.0f || track.height <= 0.0f || content <= 0.0f)
	{
		return r;
	}
	thumb = ui_maxf((float)c->theme->metrics.scroll_thumb, length * view / content);
	thumb = ui_minf(thumb, length);
	range = content - view;
	at = range > 0.0f ? (length - thumb) * offset / range : 0.0f;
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
		if (hot)
		{
			ui_paint_rect(p, track, c->theme->scroll_track);
		}
		thumb = ui_scroller_thumb(c, s, bounds, axes[i]);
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
		ui_paint_round(p, thumb, ui_minf(thumb.width, thumb.height) * 0.5f,
		               hot ? c->theme->scroll_thumb_hover : c->theme->scroll_thumb);
	}
}

/* Where the content's offset is when a thumb lies at a point along its track. */
static float offset_at(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis, float along)
{
	ld_rectf track = ui_scroller_track(c, s, bounds, axis);
	ld_rectf thumb = ui_scroller_thumb(c, s, bounds, axis);
	float length = axis == UI_AXIS_Y ? track.height : track.width;
	float size = axis == UI_AXIS_Y ? thumb.height : thumb.width;
	float start = axis == UI_AXIS_Y ? track.y : track.x;
	float range = axis == UI_AXIS_Y ? s->content.height - s->viewport.height : s->content.width - s->viewport.width;
	float room = length - size;
	if (room <= 0.0f)
	{
		return 0.0f;
	}
	return ui_clampf((along - start) / room, 0.0f, 1.0f) * range;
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
		for (i = 0; i < 2; ++i)
		{
			ld_rectf track = ui_scroller_track(c, s, bounds, axes[i]);
			ld_rectf thumb = ui_scroller_thumb(c, s, bounds, axes[i]);
			float along = axes[i] == UI_AXIS_Y ? in->at.y : in->at.x;
			if (track.width <= 0.0f || !ld_rectf_contains(track, in->at))
			{
				continue;
			}
			if (ld_rectf_contains(thumb, in->at))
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
			float o = offset_at(c, s, bounds, s->dragging, along - s->grab);
			ld_pointf d = {0.0f, 0.0f};
			if (s->dragging == UI_AXIS_Y)
			{
				d.y = o - s->offset.y;
			}
			else
			{
				d.x = o - s->offset.x;
			}
			if (ui_scroller_by(s, d))
			{
				ui_ctx_dirty(c);
			}
			return true;
		}
		{
			uint8_t hot = 0;
			for (i = 0; i < 2; ++i)
			{
				ld_rectf track = ui_scroller_track(c, s, bounds, axes[i]);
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
		ld_pointf d = {0.0f, 0.0f};
		bool y = (s->axes & UI_AXIS_Y) != 0;
		float page = (y ? s->viewport.height : s->viewport.width) * 0.9f;
		float all = y ? s->content.height : s->content.width;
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
			d.y = page;
		}
		else
		{
			d.x = page;
		}
		if (ui_scroller_by(s, d))
		{
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	}
	default: return false;
	}
}

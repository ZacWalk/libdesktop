// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the plain kinds that show rather than take: labels - their text from a literal, a string id, a buffer or a
// bound text, in a style, with the links they hold pressed, their text selected and copied where the row says, and the
// link style pressed as a button is - icons, pictures (asked of the view where the application gives none), separators,
// spacers, and progress as a bar or a ring, determinate or not.

#include "controls_internal.h"

#include "libdesktop/text/strings.h"

#include <math.h>
#include <string.h>

static const float plain_pi = 3.14159265f;

enum
{
	LABEL_LINKS = 16,        /* the links a label finds in its text */
	LABEL_SELECTING = 1,     /* ui_label_state.selecting: a press extends the selection */
	LABEL_PRESSING = 2,      /* a press on a link, or on a link-style label, that its release performs */
	PROGRESS_ARC_POINTS = 65 /* the most points an arc of a ring is drawn with */
};

/* ---- Shared ------------------------------------------------------------------------------------------------- */

/* Pixels of the layer as dips: a length. */
static float plain_dips(const ui_ctx* c, float pixels)
{
	return c->scale > 0.0f ? pixels / c->scale : pixels;
}

/* The row whose direct child row is; UINT32_MAX for a row nothing holds. */
static uint32_t plain_parent(ui_def_list defs, uint32_t row)
{
	for (uint32_t r = row; r > 0 && r <= defs.len; --r)
	{
		uint32_t up = r - 1;
		if (defs.p[up].children != 0 && ui_def_next(defs, up) > row)
		{
			return up;
		}
	}
	return UINT32_MAX;
}

/* A row of a kind a template may hold, with no state there and one everywhere else. The core never asks a choice - the
   UI_LABEL rows a radio, a dropdown or tabs read - to check itself. */
static const char* plain_check_state(const ui_check* k, const char* missing)
{
	if (!k->in_template && k->defs[k->row].state == 0)
	{
		return missing;
	}
	return NULL;
}

/* The line of a layout that holds offset: the last for an offset past them all. */
static size_t plain_line_of(const draw_text_layout* layout, uint32_t offset)
{
	size_t n = layout->lines.len;
	for (size_t i = 0; i < n; ++i)
	{
		if (offset < layout->lines.p[i].end || i + 1 == n)
		{
			return i;
		}
	}
	return 0;
}

/* The x of offset on a line of a layout, in its pixels with the line's alignment: the pen at the first glyph of the
   offset's cluster or after it, else the end of the line. */
static float plain_line_x(const draw_text_layout* layout, size_t line, uint32_t offset)
{
	const draw_line* ln = &layout->lines.p[line];
	float x = 0.0f;
	for (uint32_t g = 0; g < ln->glyph_count; ++g)
	{
		size_t at = (size_t)ln->glyph_first + g;
		if (at >= layout->glyphs.len)
		{
			break;
		}
		if (layout->glyphs.p[at].cluster >= offset)
		{
			return layout->glyphs.p[at].x;
		}
		x = layout->glyphs.p[at].x + layout->glyphs.p[at].advance;
	}
	return x;
}

/* The baseline of a line of a layout, in its pixels. */
static float plain_line_baseline(const draw_text_layout* layout, size_t line)
{
	const draw_line* ln = &layout->lines.p[line];
	if (ln->glyph_count != 0 && ln->glyph_first < layout->glyphs.len)
	{
		return layout->glyphs.p[ln->glyph_first].y;
	}
	return ln->top + ln->height * 0.8f;
}

/* A line under bytes [from, to) of a layout drawn at origin, on the line from begins on. */
static void plain_underline(ui_paint* p, const draw_text_layout* layout, ld_pointf origin, uint32_t from, uint32_t to,
                            ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	size_t line;
	uint32_t end;
	float x0;
	float x1;
	float y;
	if (layout == NULL || layout->lines.len == 0)
	{
		return;
	}
	line = plain_line_of(layout, from);
	end = to < layout->lines.p[line].end ? to : layout->lines.p[line].end;
	x0 = plain_dips(c, plain_line_x(layout, line, from));
	x1 = plain_dips(c, plain_line_x(layout, line, end));
	y = origin.y + plain_dips(c, plain_line_baseline(layout, line)) + 1.0f;
	if (x1 > x0)
	{
		ui_paint_line(p, ui_pointf(origin.x + x0, y), ui_pointf(origin.x + x1, y), 1.0f, color);
	}
}

/* A point of the view, in dips, as the layer's pixels inside the control painted now. */
static ld_pointf plain_to_px(const ui_ctx* c, ld_rect pixels, ld_rectf bounds, ld_pointf at)
{
	return ui_pointf((float)pixels.left + (at.x - bounds.x) * c->scale,
	                 (float)pixels.top + (at.y - bounds.y) * c->scale);
}

/* ---- UI_LABEL ----------------------------------------------------------------------------------------------- */

typedef struct label_links
{
	txt_str_range ranges[LABEL_LINKS];
	size_t count;
} label_links;

/* Where a label's text lies, and how it is set. */
typedef struct label_geometry
{
	dd_string text;
	ld_rectf box;
	uint32_t justify;
	ui_face face;
	bool wrap;
} label_geometry;

static dd_string label_text(const ui_ctx* c, const ui_def* d, const ui_label_state* s)
{
	return ui_def_shown_text(c, d, s != NULL ? s->bound : ui_ctrl_empty());
}

static uint32_t label_justify(const ui_def* d)
{
	uint32_t justify = (uint32_t)d->align & (uint32_t)UI_JUSTIFY_MASK;
	return justify == (uint32_t)UI_JUSTIFY_BETWEEN ? (uint32_t)UI_JUSTIFY_START : justify;
}

static float label_badge_pad(const ui_ctx* c)
{
	return (float)c->theme->metrics.unit * 1.5f;
}

static label_geometry label_geometry_of(ui_ctx* c, const ui_def* d, const ui_label_state* s)
{
	label_geometry g;
	ld_rectf b = s->control.bounds;
	g.face = ui_text_style_face(d->style);
	g.text = label_text(c, d, s);
	g.justify = label_justify(d);
	g.wrap = (d->flags & UI_WRAP) != 0;
	if (g.wrap)
	{
		g.box = b;
	}
	else
	{
		float line = ui_text_line_height(c, g.face);
		g.box = ui_rectf(b.x, b.y + (b.height - line) * 0.5f, b.width, line);
	}
	return g;
}

static const draw_text_layout* label_layout(ui_ctx* c, const label_geometry* g)
{
	return ui_text_layout(c, g->face, g->text, g->box.width, g->wrap ? 0.0f : g->box.height, g->justify, g->wrap);
}

/* Clamps offset to [0, text.len] and snaps back to a UTF-8 code-point start. */
static uint32_t label_utf8_snap(dd_string text, uint32_t offset)
{
	const uint32_t len = (uint32_t)text.len;
	if (offset > len)
	{
		offset = len;
	}
	while (offset > 0 && offset < len && (text.p[offset] & 0xC0u) == 0x80u)
	{
		--offset;
	}
	return offset;
}

/* The links of a label's text: none in a link-style label, a badge or a password.
   s->links caches whether links were absent (1) or present (2) since the last init/update/bind. */
static void label_find_links(const ui_def* d, ui_label_state* s, dd_string text, label_links* out)
{
	txt_str_range_slice slice;
	slice.p = out->ranges;
	slice.len = LABEL_LINKS;
	out->count = 0;
	if (d->style == UI_TEXT_LINK || d->style == UI_TEXT_BADGE || (d->flags & UI_PASSWORD) != 0 || text.len == 0)
	{
		if (s != NULL)
		{
			s->links = 1;
		}
		return;
	}
	if (s != NULL && s->links == 1)
	{
		return;
	}
	if (txt_str_url_ranges(text, slice, &out->count) != DD_OK)
	{
		out->count = 0;
	}
	if (s != NULL)
	{
		s->links = out->count != 0 ? 2 : 1;
	}
}

/* The link at a point of the view + 1, or 0: the pointer over its run of text on the line it begins on. */
static uint32_t label_link_at(ui_ctx* c, const label_geometry* g, const draw_text_layout* layout,
                              const label_links* links, ld_pointf at)
{
	if (layout == NULL || layout->lines.len == 0)
	{
		return 0;
	}
	for (size_t i = 0; i < links->count; ++i)
	{
		uint32_t from = (uint32_t)links->ranges[i].start;
		uint32_t to = (uint32_t)links->ranges[i].end;
		size_t line = plain_line_of(layout, from);
		const draw_line* ln = &layout->lines.p[line];
		uint32_t end = to < ln->end ? to : ln->end;
		float x0 = g->box.x + plain_dips(c, plain_line_x(layout, line, from));
		float x1 = g->box.x + plain_dips(c, plain_line_x(layout, line, end));
		float y0 = g->box.y + plain_dips(c, ln->top);
		float y1 = y0 + plain_dips(c, ln->height);
		if (at.x >= x0 && at.x < x1 && at.y >= y0 && at.y < y1)
		{
			return (uint32_t)i + 1;
		}
	}
	return 0;
}

static uint32_t label_hit(ui_ctx* c, const label_geometry* g, const draw_text_layout* layout, ld_pointf at)
{
	if (layout == NULL)
	{
		return 0;
	}
	return ui_text_hit(layout, ui_pointf(ui_px(c, at.x - g->box.x), ui_px(c, at.y - g->box.y)));
}

static const char* label_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style >= UI_TEXT_STYLE_COUNT)
	{
		return "a label's style is a ui_text_style";
	}
	return plain_check_state(k, "a label needs a state");
}

static void label_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_label_state* s = (ui_label_state*)state;
	(void)c;
	(void)d;
	if (s != NULL)
	{
		s->anchor = 0;
		s->caret = 0;
		s->hot_link = 0;
		s->selecting = 0;
		s->links = 0;
	}
}

static void label_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_label_state* s = (ui_label_state*)state;
	if (s != NULL)
	{
		const dd_string text = label_text(c, d, s);
		s->anchor = label_utf8_snap(text, s->anchor);
		s->caret = label_utf8_snap(text, s->caret);
		s->hot_link = 0;
		s->links = 0;
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* Plain lines span the tooltip. Tabbed lines share up to two right-aligned value columns. */
static size_t tip_row(dd_string text, size_t* pos, dd_string cells[3])
{
	size_t n = 0;
	for (;;)
	{
		const size_t start = *pos;
		while (*pos < text.len && text.p[*pos] != '\n' && (n == 2 || text.p[*pos] != '\t'))
		{
			++*pos;
		}
		cells[n++] = dd_string_make(text.p + start, *pos - start);
		if (*pos == text.len || text.p[(*pos)++] == '\n')
		{
			return n;
		}
	}
}

static ld_sizef tip_columns(ui_ctx* c, ui_paint* p, dd_string text, ld_rectf box)
{
	dd_string cells[3];
	float widths[3] = {0};
	float prose = 0.0f;
	for (size_t pos = 0; pos < text.len;)
	{
		const size_t n = tip_row(text, &pos, cells);
		for (size_t i = 0; i < n; ++i)
		{
			float* w = n == 1 ? &prose : &widths[i];
			*w = ui_maxf(*w, ui_text_size(c, UI_FACE_SMALL, cells[i], INFINITY, false).width);
		}
	}
	const float gap = ui_minf(12.0f, box.width / 8.0f);
	const float gaps = widths[2] > 0.0f ? gap * 2.0f : gap;
	const float width = ui_minf(box.width, ui_maxf(prose, widths[0] + widths[1] + widths[2] + gaps));
	const float room = ui_maxf(0.0f, width - gaps);
	if (widths[0] + widths[1] + widths[2] > room)
	{
		widths[2] = ui_minf(widths[2], room * 0.4f);
		widths[1] = ui_minf(widths[1], (room - widths[2]) * 0.6f);
	}
	widths[0] = room - widths[1] - widths[2];
	float y = 0.0f;
	for (size_t pos = 0; pos < text.len;)
	{
		const size_t n = tip_row(text, &pos, cells);
		float x = box.x;
		float height = ui_text_line_height(c, UI_FACE_SMALL);
		for (size_t i = 0; i < n; ++i)
		{
			const float w = n == 1 ? width : widths[i];
			const float h = ui_text_size(c, UI_FACE_SMALL, cells[i], w, true).height;
			height = ui_maxf(height, h);
			if (p != NULL && w > 0.0f && h > 0.0f)
			{
				(void)ui_paint_text(p, ui_rectf(x, box.y + y, w, h), UI_FACE_SMALL, cells[i],
				                    i == 0 ? c->theme->text_muted : c->theme->tooltip_text,
				                    i == 0 ? UI_JUSTIFY_START : UI_JUSTIFY_END, true);
			}
			x += w + gap;
		}
		y += height + 2.0f;
	}
	return (ld_sizef){width, y};
}

static bool tip_has_columns(const ui_def* d, dd_string text)
{
	return ui_is_tooltip_detail(d) && text.len != 0 && memchr(text.p, '\t', text.len) != NULL;
}

static void label_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_label_state* s = (const ui_label_state*)state;
	ui_face face = ui_text_style_face(d->style);
	bool wrap = (d->flags & UI_WRAP) != 0;
	float limit = wrap && isfinite(avail.width) ? avail.width : INFINITY;
	const dd_string text = label_text(c, d, s);
	if (tip_has_columns(d, text))
	{
		*out = tip_columns(c, NULL, text, ui_rectf(0, 0, limit, 0));
		return;
	}
	ld_sizef size = ui_text_size(c, face, text, limit, wrap);
	float line = ui_text_line_height(c, face);
	if (size.height < line)
	{
		size.height = line;
	}
	if (d->style == UI_TEXT_BADGE)
	{
		size.width += 2.0f * label_badge_pad(c);
		size.height += 2.0f;
	}
	*out = size;
}

static void label_paint_badge(ui_paint* p, const ui_def* d, const ui_label_state* s)
{
	ui_ctx* c = ui_paint_base(p);
	const bool disabled = ui_ctx_disabled(c);
	ui_ctrl_paint_badge(p, s->control.bounds, ui_text_style_face(d->style), label_text(c, d, s), label_justify(d),
	                    label_badge_pad(c), disabled ? ui_ctrl_color_fade(c->theme->badge, 0.5f) : c->theme->badge, 0,
	                    disabled ? c->theme->text_disabled : c->theme->badge_text);
}

static void label_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_label_state* s = (ui_label_state*)state;
	label_geometry g;
	label_links links;
	ui_color color;
	bool selection;
	const draw_text_layout* layout;
	draw_text_highlight highlights[LABEL_LINKS + 1];
	draw_highlight_view view;
	size_t count = 0;
	if (s == NULL)
	{
		return;
	}
	if (d->style == UI_TEXT_BADGE)
	{
		label_paint_badge(p, d, s);
		return;
	}
	const dd_string detail = label_text(c, d, s);
	if (tip_has_columns(d, detail))
	{
		(void)tip_columns(c, p, detail, s->control.bounds);
		return;
	}
	g = label_geometry_of(c, d, s);
	color = ui_ctx_disabled(c) ? c->theme->text_disabled
	        : s->color != 0    ? s->color
	                           : ui_text_style_color(c->theme, d->style);
	label_find_links(d, s, g.text, &links);
	selection = (d->flags & UI_SELECTABLE) != 0 && s->anchor != s->caret;
	if (links.count == 0 && !selection)
	{
		layout = ui_paint_text(p, g.box, g.face, g.text, color, g.justify, g.wrap);
		if (d->style == UI_TEXT_LINK && (ui_ctx_hot(c) || ui_ctx_pressed(c)))
		{
			plain_underline(p, layout, ui_pointf(g.box.x, g.box.y), 0, (uint32_t)g.text.len, color);
		}
		if ((s->control.flags & UI_FOCUSABLE) != 0)
		{
			ui_paint_focus_ring(p, s->control.bounds, (float)c->theme->metrics.radius);
		}
		return;
	}
	layout = label_layout(c, &g);
	if (layout == NULL)
	{
		return;
	}
	if (selection)
	{
		uint32_t lo = s->anchor < s->caret ? s->anchor : s->caret;
		uint32_t hi = s->anchor < s->caret ? s->caret : s->anchor;
		for (size_t i = 0; i < layout->lines.len; ++i)
		{
			const draw_line* ln = &layout->lines.p[i];
			uint32_t from = lo > ln->begin ? lo : ln->begin;
			uint32_t to = hi < ln->end ? hi : ln->end;
			float x0;
			float x1;
			if (from >= to)
			{
				continue;
			}
			x0 = plain_dips(c, plain_line_x(layout, i, from));
			x1 = plain_dips(c, plain_line_x(layout, i, to));
			ui_paint_rect(p,
			              ui_rectf(g.box.x + x0, g.box.y + plain_dips(c, ln->top), x1 - x0, plain_dips(c, ln->height)),
			              c->theme->selection);
		}
	}
	for (size_t i = 0; i < links.count; ++i)
	{
		highlights[count].offset = (uint32_t)links.ranges[i].start;
		highlights[count].length = (uint32_t)(links.ranges[i].end - links.ranges[i].start);
		highlights[count].colour = ui_color_draw(c->theme->link);
		++count;
	}
	if (selection)
	{
		uint32_t lo = s->anchor < s->caret ? s->anchor : s->caret;
		uint32_t hi = s->anchor < s->caret ? s->caret : s->anchor;
		highlights[count].offset = lo;
		highlights[count].length = hi - lo;
		highlights[count].colour = ui_color_draw(c->theme->selection_text);
		++count;
	}
	view.p = highlights;
	view.len = count;
	ui_paint_layout(p, layout, ui_pointf(g.box.x, g.box.y), color, view);
	if (s->hot_link != 0 && s->hot_link <= links.count && ui_ctx_hot(c))
	{
		const txt_str_range* r = &links.ranges[s->hot_link - 1];
		plain_underline(p, layout, ui_pointf(g.box.x, g.box.y), (uint32_t)r->start, (uint32_t)r->end, c->theme->link);
	}
	if ((s->control.flags & UI_FOCUSABLE) != 0)
	{
		ui_paint_focus_ring(p, s->control.bounds, (float)c->theme->metrics.radius);
	}
}

/* A link-style label's press: its command, or UI_EV_PRESS. */
static void label_press(ui_input_ctx* ic, const ui_def* d)
{
	if (d->command != 0)
	{
		ui_emit_command(ic, d->command, 0);
	}
	else
	{
		(void)ui_emit(ic, UI_EV_PRESS, 0);
	}
}

static void label_emit_link(ui_input_ctx* ic, dd_string text, const label_links* links, uint32_t link)
{
	const txt_str_range* r = &links->ranges[link - 1];
	(void)ui_emit_text(ic, UI_EV_LINK, link, ld_string_sub(text, r->start, r->end - r->start));
}

static void label_copy(ui_input_ctx* ic, const ui_def* d, const ui_label_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = label_text(c, d, s);
	uint32_t lo = s->anchor < s->caret ? s->anchor : s->caret;
	uint32_t hi = s->anchor < s->caret ? s->caret : s->anchor;
	if (hi > text.len || lo == hi || (d->flags & UI_PASSWORD) != 0)
	{
		return;
	}
	ui_input_clipboard_set(ic, ld_string_sub(text, lo, hi - lo));
}

static bool label_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_label_state* s = (ui_label_state*)state;
	bool link_style = d->style == UI_TEXT_LINK;
	bool selectable = (d->flags & UI_SELECTABLE) != 0;
	label_geometry g;
	label_links links;
	const draw_text_layout* layout;
	if (s == NULL || d->style == UI_TEXT_BADGE)
	{
		return false;
	}
	g = label_geometry_of(c, d, s);
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
	{
		uint32_t link;
		if (link_style)
		{
			ui_input_cursor(ic, UI_CURSOR_LINK);
			return true;
		}
		label_find_links(d, s, g.text, &links);
		if (links.count == 0 && !selectable)
		{
			return false;
		}
		layout = label_layout(c, &g);
		link = label_link_at(c, &g, layout, &links, in->at);
		if (link != s->hot_link)
		{
			s->hot_link = link;
			ui_ctx_dirty(c);
		}
		if (link != 0)
		{
			ui_input_cursor(ic, UI_CURSOR_LINK);
		}
		else if (selectable)
		{
			ui_input_cursor(ic, UI_CURSOR_TEXT);
		}
		if (s->selecting == LABEL_SELECTING)
		{
			uint32_t at = label_hit(c, &g, layout, in->at);
			if (at != s->caret)
			{
				s->caret = at;
				ui_ctx_dirty(c);
			}
		}
		return true;
	}
	case UI_IN_POINTER_DOWN:
	{
		uint32_t link;
		if (in->button != UI_POINTER_LEFT || ui_ctx_disabled(c))
		{
			return false;
		}
		if (link_style)
		{
			if ((s->control.flags & UI_FOCUSABLE) != 0)
			{
				ui_input_focus(ic);
			}
			s->selecting = LABEL_PRESSING;
			ui_ctrl_live(&s->control, UI_PRESSED, true);
			ui_input_capture(ic);
			ui_ctx_dirty(c);
			return true;
		}
		label_find_links(d, s, g.text, &links);
		if (links.count == 0 && !selectable)
		{
			return false;
		}
		layout = label_layout(c, &g);
		link = label_link_at(c, &g, layout, &links, in->at);
		if (link != 0)
		{
			s->hot_link = link;
			s->selecting = LABEL_PRESSING;
			ui_input_capture(ic);
			return true;
		}
		if (!selectable)
		{
			return false;
		}
		ui_input_focus(ic);
		s->caret = label_hit(c, &g, layout, in->at);
		if ((in->mods & UI_MOD_SHIFT) == 0)
		{
			s->anchor = s->caret;
		}
		if (in->clicks >= 2)
		{
			s->anchor = 0;
			s->caret = (uint32_t)g.text.len;
		}
		s->selecting = LABEL_SELECTING;
		ui_input_capture(ic);
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_POINTER_UP:
	{
		bool pressing = s->selecting == LABEL_PRESSING;
		bool held = ui_input_captured(ic);
		if (in->button != UI_POINTER_LEFT || (s->selecting == 0 && !held))
		{
			return false;
		}
		s->selecting = 0;
		if (held)
		{
			ui_input_release(ic);
		}
		if (link_style)
		{
			ui_ctrl_live(&s->control, UI_PRESSED, false);
			ui_ctx_dirty(c);
			if (pressing && ui_ctx_contains(c, in->at))
			{
				label_press(ic, d);
			}
			return true;
		}
		if (pressing)
		{
			uint32_t link;
			label_find_links(d, s, g.text, &links);
			layout = label_layout(c, &g);
			link = label_link_at(c, &g, layout, &links, in->at);
			if (link != 0 && link == s->hot_link)
			{
				label_emit_link(ic, g.text, &links, link);
			}
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		s->selecting = 0;
		ui_ctrl_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN:
	{
		if (link_style && ui_key_plain(in) && (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE))
		{
			if ((in->mods & UI_MOD_REPEAT) == 0)
			{
				label_press(ic, d);
			}
			return true;
		}
		if (selectable && ui_ctrl_chord(in, 'C', (uint16_t)UI_MOD_CTRL))
		{
			label_copy(ic, d, s);
			return true;
		}
		if (selectable && ui_ctrl_chord(in, 'A', (uint16_t)UI_MOD_CTRL))
		{
			s->anchor = 0;
			s->caret = (uint32_t)g.text.len;
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	}
	default: return false;
	}
}

static bool label_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_label_state* s = (ui_label_state*)state;
	if (s == NULL || (d->flags & UI_SELECTABLE) == 0)
	{
		return false;
	}
	if (command == UI_CMD_COPY)
	{
		if (s->anchor == s->caret || (d->flags & UI_PASSWORD) != 0)
		{
			return false;
		}
		if (run)
		{
			label_copy(ic, d, s);
		}
		return true;
	}
	if (command == UI_CMD_SELECT_ALL)
	{
		if (run)
		{
			s->anchor = 0;
			s->caret = (uint32_t)label_text(c, d, s).len;
			ui_ctx_dirty(c);
		}
		return true;
	}
	return false;
}

static dd_status label_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_label_state* s = (ui_label_state*)state;
	(void)d;
	if (s == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		s->bound = ui_ctrl_empty();
		s->generation = 0;
		break;
	case UI_BOUND_TEXT:
		s->bound = bound->as.text;
		s->generation = bound->generation;
		break;
	case UI_BOUND_RECORDS:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_PIXELS:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	s->anchor = 0;
	s->caret = 0;
	s->hot_link = 0;
	s->selecting = 0;
	s->links = 0;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

static void label_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_label_state* s = (const ui_label_state*)state;
	dd_string text = label_text(c, d, s);
	label_links links;
	if ((d->flags & UI_PASSWORD) == 0)
	{
		node->text = text;
	}
	if (node->name.len == 0)
	{
		node->name = node->text;
	}
	if (d->style == UI_TEXT_HEADING || d->style == UI_TEXT_MEGA)
	{
		node->role = UI_ROLE_HEADING;
	}
	if (d->style == UI_TEXT_LINK)
	{
		node->role = UI_ROLE_LINK;
		node->actions |= UI_CAN_PRESS;
		return;
	}
	if ((d->flags & UI_SELECTABLE) != 0 && s != NULL && s->anchor != s->caret)
	{
		node->state |= UI_STATE_SELECTED;
	}
	label_find_links(d, NULL, text, &links);
	for (size_t i = 0; i < links.count; ++i)
	{
		ui_snapshot_entry link;
		memset(&link, 0, sizeof link);
		link.key = (uint64_t)i + 1;
		link.role = UI_ROLE_LINK;
		link.actions = UI_CAN_PRESS;
		link.name = ld_string_sub(text, links.ranges[i].start, links.ranges[i].end - links.ranges[i].start);
		link.text = link.name;
		link.bounds = node->bounds;
		(void)ui_snapshot_add(sc, &link);
	}
}

static dd_status label_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	const ui_label_state* s = (const ui_label_state*)state;
	label_links links;
	dd_string text;
	if (action->kind != UI_DO_PRESS)
	{
		return DD_UNSUPPORTED;
	}
	if (d->style == UI_TEXT_LINK)
	{
		label_press(ic, d);
		return DD_OK;
	}
	text = label_text(c, d, s);
	label_find_links(d, NULL, text, &links);
	if (action->key == 0 && links.count == 1)
	{
		label_emit_link(ic, text, &links, 1);
		return DD_OK;
	}
	if (action->key == 0 || action->key > links.count)
	{
		return links.count == 0 ? DD_UNSUPPORTED : DD_NOT_FOUND;
	}
	label_emit_link(ic, text, &links, (uint32_t)action->key);
	return DD_OK;
}

static const ui_kind_ops label_ops = {
	.kind = UI_LABEL,
	.state_size = sizeof(ui_label_state),
	.state_align = _Alignof(ui_label_state),
	.flags = UI_KIND_TEMPLATE | UI_KIND_BINDS | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_TEXT,
	.check = label_check,
	.init = label_init,
	.update = label_update,
	.measure = label_measure,
	.paint = label_paint,
	.input = label_input,
	.command = label_command,
	.bind = label_bind,
	.snapshot = label_snapshot,
	.act = label_act,
};

const ui_kind_ops* ui_ops_label(void)
{
	return &label_ops;
}

/* ---- UI_ICON ------------------------------------------------------------------------------------------------ */

static uint32_t icon_code(const ui_ctx* c, const ui_def* d, const ui_icon_state* s)
{
	if (s != NULL && s->icon != 0)
	{
		return s->icon;
	}
	if (d->icon != 0)
	{
		return d->icon;
	}
	return d->command != 0 ? ui_ctx_command_icon(c, d->command) : 0;
}

static const char* icon_check(const ui_check* k)
{
	return plain_check_state(k, "an icon needs a state");
}

static void icon_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_dirty(c);
}

static void icon_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	float size = (float)c->theme->metrics.icon;
	(void)d;
	(void)state;
	(void)avail;
	*out = ui_sizef(size, size);
}

static void icon_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_icon_state* s = (const ui_icon_state*)state;
	uint32_t code;
	ui_color color;
	if (s == NULL)
	{
		return;
	}
	code = icon_code(c, d, s);
	if (code == 0)
	{
		return;
	}
	color = s->color != 0 ? s->color : c->theme->text;
	if (ui_ctx_disabled(c))
	{
		color = c->theme->text_disabled;
	}
	ui_paint_icon(p, s->control.bounds, code, UI_FACE_ICONS, color);
}

static const ui_kind_ops icon_ops = {
	.kind = UI_ICON,
	.state_size = sizeof(ui_icon_state),
	.state_align = _Alignof(ui_icon_state),
	.flags = UI_KIND_TEMPLATE,
	.role = UI_ROLE_IMAGE,
	.check = icon_check,
	.update = icon_update,
	.measure = icon_measure,
	.paint = icon_paint,
};

const ui_kind_ops* ui_ops_icon(void)
{
	return &icon_ops;
}

/* ---- UI_PICTURE --------------------------------------------------------------------------------------------- */

static bool picture_is_video(const ui_def* d)
{
	return d->style == UI_PICTURE_VIDEO;
}

static bool picture_is_pixels(const ui_picture_state* s)
{
	return s != NULL && ui_ctrl_pixels_has(&s->pixels);
}

static uint64_t picture_key(const ui_picture_state* s)
{
	return (uint64_t)(uintptr_t)(const void*)s;
}

static ld_sizef picture_shown(const ui_picture_state* s)
{
	int32_t width;
	int32_t height;
	float aspect;
	if (s == NULL)
	{
		return ui_sizef(0.0f, 0.0f);
	}
	if (picture_is_pixels(s))
	{
		width = s->pixels.image.width;
		height = s->pixels.image.height;
		aspect = s->pixels.aspect;
	}
	else
	{
		width = s->size.width;
		height = s->size.height;
		aspect = s->aspect;
	}
	if (width <= 0 || height <= 0)
	{
		return ui_sizef(0.0f, 0.0f);
	}
	return ui_sizef((float)width * (aspect > 0.0f ? aspect : 1.0f), (float)height);
}

static ld_rect picture_fit_pixels(ld_sizef shown, ld_rect box, uint32_t fit)
{
	const float box_width = (float)(box.right - box.left);
	const float box_height = (float)(box.bottom - box.top);
	float scale;
	float width;
	float height;
	ld_rect r;
	memset(&r, 0, sizeof r);
	if (shown.width <= 0.0f || shown.height <= 0.0f || box_width <= 0.0f || box_height <= 0.0f)
	{
		return r;
	}
	scale = ui_minf(box_width / shown.width, box_height / shown.height);
	switch (fit)
	{
	case UI_FIT_STRETCH: return box;
	case UI_FIT_COVER: scale = ui_maxf(box_width / shown.width, box_height / shown.height); break;
	case UI_FIT_INTEGER: scale = floorf(scale) >= 1.0f ? floorf(scale) : scale; break;
	case UI_FIT_CONTAIN:
	default: break;
	}
	width = shown.width * scale;
	height = shown.height * scale;
	r.left = box.left + (int32_t)floorf((box_width - width) * 0.5f);
	r.top = box.top + (int32_t)floorf((box_height - height) * 0.5f);
	r.right = r.left + (int32_t)floorf(width + 0.5f);
	r.bottom = r.top + (int32_t)floorf(height + 0.5f);
	return r;
}

static draw_sampler picture_sampler(ld_rect dst, ld_sizef shown, bool smooth)
{
	const float width = (float)(dst.right - dst.left);
	const float height = (float)(dst.bottom - dst.top);
	if (!smooth || (fabsf(width - shown.width) < 0.5f && fabsf(height - shown.height) < 0.5f))
	{
		return DRAW_SAMPLER_POINT;
	}
	return DRAW_SAMPLER_BILINEAR;
}

static void picture_drop_pixels(ui_ctx* c, ui_picture_state* s)
{
	if (s->own_texture != 0 && s->texture.generation != 0 && c->host != NULL && c->host->texture_drop != NULL)
	{
		c->host->texture_drop(c->host->ctx, c->window, picture_key(s));
	}
	if (s->own_texture != 0)
	{
		memset(&s->texture, 0, sizeof s->texture);
	}
	s->own_texture = 0;
	s->uploaded = 0;
	s->upload_due = 0;
}

static void picture_video_settle(ui_picture_state* s)
{
	const bool pending = s->texture.generation == 0 || s->size.width <= 0 || s->size.height <= 0;
	s->pending = (uint8_t)(pending ? 1 : 0);
}

static void picture_video_keep(ui_picture_state* s)
{
	s->laid_size = s->size;
	s->laid_aspect = s->aspect;
	s->laid_fit = s->fit;
}

static const char* picture_check(const ui_check* k)
{
	if (k->defs[k->row].style > UI_PICTURE_VIDEO)
	{
		return "unknown picture style";
	}
	return plain_check_state(k, "a picture needs a state");
}

static void picture_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_picture_state* s = (ui_picture_state*)state;
	(void)c;
	if (s == NULL)
	{
		return;
	}
	if (picture_is_pixels(s))
	{
		memset(&s->texture, 0, sizeof s->texture);
		s->own_texture = 0;
		s->uploaded = 0;
		s->upload_due = 0;
	}
	else if (picture_is_video(d))
	{
		picture_video_settle(s);
		picture_video_keep(s);
	}
}

static void picture_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_picture_state* s = (ui_picture_state*)state;
	if (s == NULL)
	{
		return;
	}
	if (picture_is_video(d))
	{
		const bool was_pending = s->pending != 0;
		const bool reshaped = s->size.width != s->laid_size.width || s->size.height != s->laid_size.height ||
		                      s->aspect != s->laid_aspect || s->fit != s->laid_fit;
		s->frames += 1;
		picture_video_settle(s);
		picture_video_keep(s);
		if (was_pending != (s->pending != 0) || reshaped)
		{
			ui_ctx_relayout(c);
		}
		ui_ctx_dirty(c);
		return;
	}
	s->pending = 0;
	s->asked = 0;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* As large as its pixels, in dips, where the application has given them; video and bound pixels stay within avail. */
static void picture_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_picture_state* s = (const ui_picture_state*)state;
	const ld_sizef shown = picture_shown(s);
	if (shown.width <= 0.0f || shown.height <= 0.0f)
	{
		*out = ui_sizef(0.0f, 0.0f);
		return;
	}
	if (picture_is_video(d) || picture_is_pixels(s))
	{
		const float scale = c->scale > 0.0f ? c->scale : 1.0f;
		ld_sizef want = ui_sizef(shown.width / scale, shown.height / scale);
		if (want.width > avail.width && want.width > 0.0f)
		{
			want.height *= avail.width / want.width;
			want.width = avail.width;
		}
		if (want.height > avail.height && want.height > 0.0f)
		{
			want.width *= avail.height / want.height;
			want.height = avail.height;
		}
		*out = want;
		return;
	}
	*out = ui_sizef(plain_dips(c, shown.width), plain_dips(c, shown.height));
}

static void picture_paint_overlay(ui_paint* p, ld_rect dst)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_reply* answer = NULL;
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_PAINT;
	e.in.paint = (ui_paint_event){.rec = ui_paint_recorder(p),
	                              .pixels = dst,
	                              .scale = c->scale,
	                              .now = c->now,
	                              .text = c->host != NULL ? c->host->text : NULL,
	                              .scratch = c->scratch};
	(void)ui_query(c, &e, &answer);
}

static void picture_paint_media(ui_paint* p, const ui_picture_state* s, bool smooth)
{
	ui_ctx* c = ui_paint_base(p);
	const ld_sizef shown = picture_shown(s);
	ld_rect whole;
	ld_rect dst;
	ui_paint_salt(p, s->frames);
	if (s->texture.generation == 0 || shown.width <= 0.0f)
	{
		return;
	}
	dst = picture_fit_pixels(shown, ui_paint_bounds(p), s->fit);
	if (ld_rect_is_empty(dst))
	{
		return;
	}
	memset(&whole, 0, sizeof whole);
	draw_list_image(ui_paint_recorder(p), s->texture, dst, whole, (int32_t)ui_px(c, s->radius),
	                ui_ctx_disabled(c) ? 0.5f : 1.0f, picture_sampler(dst, shown, smooth));
	if (s->overlay)
	{
		picture_paint_overlay(p, dst);
	}
}

static void picture_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_picture_state* s = (ui_picture_state*)state;
	draw_texture_ref texture;
	ld_size size;
	ld_rectf b;
	ld_rect whole;
	float alpha;
	if (s == NULL)
	{
		return;
	}
	if (picture_is_pixels(s))
	{
		if (ui_ctrl_pixels_upload(c, picture_key(s), &s->pixels, &s->texture, &s->uploaded, &s->frames, &s->upload_due))
		{
			s->own_texture = 1;
		}
		picture_paint_media(p, s, s->smooth != 0);
		return;
	}
	if (picture_is_video(d))
	{
		picture_paint_media(p, s, true);
		return;
	}
	memset(&whole, 0, sizeof whole);
	b = s->control.bounds;
	texture = s->texture;
	size = s->size;
	if (texture.generation == 0)
	{
		uint32_t got;
		ld_size want;
		if (s->pending != 0)
		{
			ui_paint_round(p, b, s->radius, c->theme->raised);
			return;
		}
		if (s->asked != 0)
		{
			return;
		}
		want.width = (int32_t)ui_px(c, b.width);
		want.height = (int32_t)ui_px(c, b.height);
		got = ui_query_picture(c, 0, want, &texture, &size, NULL);
		if (got == UI_PICTURE_PENDING)
		{
			s->pending = 1;
			s->asked = 1;
			ui_paint_round(p, b, s->radius, c->theme->raised);
			return;
		}
		if (got != UI_PICTURE_SHOWN)
		{
			s->asked = 1;
			return;
		}
	}
	alpha = ui_ctx_disabled(c) ? 0.5f : 1.0f;
	ui_paint_image(p, texture, ui_fit_rect(size, 0, b, s->fit), whole, s->radius, alpha, DRAW_SAMPLER_BILINEAR);
	if ((s->control.flags & UI_FOCUSABLE) != 0)
	{
		ui_paint_focus_ring(p, b, s->radius);
	}
}

static void picture_press(ui_input_ctx* ic, const ui_def* d)
{
	if (d->command != 0)
	{
		ui_emit_command(ic, d->command, 0);
	}
	else
	{
		(void)ui_emit(ic, UI_EV_PRESS, 0);
	}
}

static bool picture_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_picture_state* s = (ui_picture_state*)state;
	const bool media = picture_is_video(d) || picture_is_pixels(s);
	if (s == NULL || (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST))
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_FOCUSABLE) != 0)
		{
			ui_input_focus(ic);
		}
		if (media && in->clicks >= 2)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, 0);
			return true;
		}
		ui_input_capture(ic);
		ui_ctrl_live(&s->control, UI_PRESSED, true);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_UP:
	{
		bool inside = ui_ctx_contains(c, in->at);
		if (in->button != UI_POINTER_LEFT || !ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		ui_ctrl_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		if (inside)
		{
			picture_press(ic, d);
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		ui_ctrl_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN:
		if (ui_key_plain(in) && (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE))
		{
			if ((in->mods & UI_MOD_REPEAT) == 0)
			{
				picture_press(ic, d);
			}
			return true;
		}
		return false;
	default: return false;
	}
}

static dd_status picture_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_picture_state* s = (ui_picture_state*)state;
	if (s == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		picture_drop_pixels(c, s);
		memset(&s->pixels, 0, sizeof s->pixels);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_PIXELS:
		if (picture_is_video(d) || !ui_ctrl_pixels_valid(&bound->as.pixels))
		{
			return DD_INVALID_ARGUMENT;
		}
		s->pixels = bound->as.pixels;
		s->upload_due = 1;
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_RECORDS:
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

static void picture_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_picture_state* s = (ui_picture_state*)state;
	(void)d;
	(void)key;
	if (s != NULL)
	{
		if (picture_is_pixels(s))
		{
			s->upload_due = 1;
		}
		else
		{
			s->pending = 0;
			s->asked = 0;
		}
	}
	ui_ctx_dirty(c);
}

static void picture_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_picture_state* s = (const ui_picture_state*)state;
	(void)sc;
	node->actions |= UI_CAN_PRESS;
	if (s == NULL)
	{
		return;
	}
	if (picture_is_video(d))
	{
		node->role = UI_ROLE_VIDEO;
		node->actions |= UI_CAN_OPEN;
		node->value = (double)s->frames;
		if (s->texture.generation == 0)
		{
			node->state |= UI_STATE_BUSY;
		}
		return;
	}
	if (picture_is_pixels(s))
	{
		node->actions |= UI_CAN_OPEN;
		node->value = (double)s->pixels.generation;
		return;
	}
	if (s->pending != 0)
	{
		node->state |= UI_STATE_BUSY;
	}
}

static dd_status picture_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	const ui_picture_state* s = (const ui_picture_state*)state;
	if (action->kind == UI_DO_PRESS)
	{
		picture_press(ic, d);
		return DD_OK;
	}
	if (action->kind == UI_DO_OPEN && (picture_is_video(d) || picture_is_pixels(s)))
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, 0);
		return DD_OK;
	}
	return DD_UNSUPPORTED;
}

static void picture_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_picture_state* s = (ui_picture_state*)state;
	(void)d;
	if (s != NULL)
	{
		picture_drop_pixels(c, s);
	}
}

static const ui_kind_ops picture_ops = {
	.kind = UI_PICTURE,
	.state_size = sizeof(ui_picture_state),
	.state_align = _Alignof(ui_picture_state),
	.flags = UI_KIND_TEMPLATE | UI_KIND_BINDS | UI_KIND_PRESS,
	.role = UI_ROLE_IMAGE,
	.check = picture_check,
	.init = picture_init,
	.update = picture_update,
	.measure = picture_measure,
	.paint = picture_paint,
	.input = picture_input,
	.bind = picture_bind,
	.changed = picture_changed,
	.snapshot = picture_snapshot,
	.act = picture_act,
	.close = picture_close,
};

const ui_kind_ops* ui_ops_picture(void)
{
	return &picture_ops;
}

/* ---- UI_SEPARATOR ------------------------------------------------------------------------------------------- */

/* A separator in a row stands upright; anywhere else it lies across. */
static bool separator_upright(const ui_ctx* c)
{
	uint32_t parent = plain_parent(ui_def_list_make(c->defs, c->count), c->row);
	const ui_def* up;
	if (parent >= c->count)
	{
		return false;
	}
	up = &c->defs[parent];
	return up->kind == UI_ROW || (up->kind == UI_REPEAT && up->style == UI_REPEAT_ROW);
}

static const char* separator_check(const ui_check* k)
{
	return plain_check_state(k, "a separator needs a state");
}

static void separator_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	float line = (float)c->theme->metrics.border;
	float room = (float)c->theme->metrics.unit;
	(void)d;
	(void)state;
	(void)avail;
	if (separator_upright(c))
	{
		*out = ui_sizef(line + 2.0f * room, ui_maxf(line, (float)c->theme->metrics.control - 2.0f * room));
	}
	else
	{
		*out = ui_sizef(0.0f, line + 2.0f * room);
	}
}

static void separator_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_separator_state* s = (const ui_separator_state*)state;
	float line = (float)c->theme->metrics.border;
	ld_rectf b;
	(void)d;
	if (s == NULL)
	{
		return;
	}
	b = s->control.bounds;
	if (b.width >= b.height)
	{
		ui_paint_rect(p, ui_rectf(b.x, b.y + (b.height - line) * 0.5f, b.width, line), c->theme->divider);
	}
	else
	{
		ui_paint_rect(p, ui_rectf(b.x + (b.width - line) * 0.5f, b.y, line, b.height), c->theme->divider);
	}
}

static const ui_kind_ops separator_ops = {
	.kind = UI_SEPARATOR,
	.state_size = sizeof(ui_separator_state),
	.state_align = _Alignof(ui_separator_state),
	.flags = UI_KIND_TEMPLATE,
	.role = UI_ROLE_SEPARATOR,
	.check = separator_check,
	.measure = separator_measure,
	.paint = separator_paint,
};

const ui_kind_ops* ui_ops_separator(void)
{
	return &separator_ops;
}

/* ---- UI_SPACER ---------------------------------------------------------------------------------------------- */

/* Room and nothing else: the core's default measure gives it its row's width and height, and grow the rest. */
static const ui_kind_ops spacer_ops = {
	.kind = UI_SPACER,
	.state_size = sizeof(ui_spacer_state),
	.state_align = _Alignof(ui_spacer_state),
	.flags = UI_KIND_TEMPLATE,
	.role = UI_ROLE_NONE,
};

const ui_kind_ops* ui_ops_spacer(void)
{
	return &spacer_ops;
}

/* ---- UI_PROGRESS -------------------------------------------------------------------------------------------- */

static void progress_range(const ui_def* d, double* lo, double* hi)
{
	*lo = d->min;
	*hi = d->max;
	if (!(*hi > *lo))
	{
		*lo = 0.0;
		*hi = 1.0;
	}
}

static float progress_fraction(const ui_def* d, const ui_progress_state* s)
{
	double lo;
	double hi;
	if (!isfinite(s->value))
	{
		return 0.0f;
	}
	progress_range(d, &lo, &hi);
	return (float)ui_clampd((s->value - lo) / (hi - lo), 0.0, 1.0);
}

/* Where an indeterminate bar or ring is in its cycle, from 0 to 1. */
static float progress_cycle(const ui_ctx* c)
{
	return (float)(fmod(c->now, 1.5) / 1.5);
}

static ui_color progress_fill(const ui_ctx* c, const ui_progress_state* s)
{
	ui_color fill = c->theme->fill;
	if (s->failed != 0)
	{
		fill = c->theme->error;
	}
	else if (s->paused != 0)
	{
		fill = c->theme->warning;
	}
	return ui_ctx_disabled(c) ? ui_ctrl_color_fade(fill, 0.5f) : fill;
}

static const char* progress_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_PROGRESS_RING)
	{
		return "a progress's style is UI_PROGRESS_BAR or UI_PROGRESS_RING";
	}
	if (!isfinite(d->min) || !isfinite(d->max) || ((d->min != 0.0 || d->max != 0.0) && !(d->max > d->min)))
	{
		return "a progress's max is above its min";
	}
	return plain_check_state(k, "a progress needs a state");
}

static void progress_start(ui_ctx* c, const ui_def* d, void* state)
{
	const ui_progress_state* s = (const ui_progress_state*)state;
	(void)d;
	if (s != NULL && s->indeterminate != 0)
	{
		ui_ctx_wake(c, c->now);
	}
	ui_ctx_dirty(c);
}

static void progress_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	(void)state;
	(void)avail;
	if (d->style == UI_PROGRESS_RING)
	{
		float size = (float)c->theme->metrics.icon_large;
		*out = ui_sizef(size, size);
		return;
	}
	*out = ui_sizef((float)c->theme->metrics.control * 4.0f, (float)c->theme->metrics.progress);
}

/* An arc of a circle about centre in the view's dips, from angle from to angle to (radians, clockwise from the top),
   stroked width dips wide. */
static void progress_arc(ui_paint* p, ld_rectf bounds, ld_pointf centre, float radius, float from, float to,
                         float width, ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	ld_rect pixels = ui_paint_bounds(p);
	ld_pointf points[PROGRESS_ARC_POINTS];
	draw_pointf_view view;
	const uint32_t most = (uint32_t)PROGRESS_ARC_POINTS - 1u;
	float span = to - from;
	uint32_t n;
	if (color == 0 || span <= 0.0f)
	{
		return;
	}
	n = (uint32_t)ceilf(ui_minf(span / (2.0f * plain_pi), 1.0f) * (float)most);
	if (n < 2)
	{
		n = 2;
	}
	if (n > most)
	{
		n = most;
	}
	for (uint32_t i = 0; i <= n; ++i)
	{
		float a = from + span * (float)i / (float)n;
		ld_pointf at = ui_pointf(centre.x + radius * sinf(a), centre.y - radius * cosf(a));
		points[i] = plain_to_px(c, pixels, bounds, at);
	}
	view.p = points;
	view.len = (size_t)n + 1;
	draw_list_polyline(ui_paint_recorder(p), view, width * c->scale, ui_color_draw(color));
}

static void progress_paint_ring(ui_paint* p, const ui_def* d, ui_progress_state* s)
{
	ui_ctx* c = ui_paint_base(p);
	ld_rectf b = s->control.bounds;
	float size = ui_minf(b.width, b.height);
	float width = ui_maxf(2.0f, size / 10.0f);
	float radius = (size - width) * 0.5f;
	ld_pointf centre = ui_pointf(b.x + b.width * 0.5f, b.y + b.height * 0.5f);
	ui_color fill = progress_fill(c, s);
	if (radius <= 0.0f)
	{
		return;
	}
	progress_arc(p, b, centre, radius, 0.0f, 2.0f * plain_pi, width, c->theme->track);
	if (s->indeterminate != 0)
	{
		float start = progress_cycle(c) * 2.0f * plain_pi;
		s->phase = progress_cycle(c);
		progress_arc(p, b, centre, radius, start, start + plain_pi * 0.5f, width, fill);
		return;
	}
	progress_arc(p, b, centre, radius, 0.0f, progress_fraction(d, s) * 2.0f * plain_pi, width, fill);
}

static void progress_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_progress_state* s = (ui_progress_state*)state;
	ld_rectf b;
	ld_rectf track;
	float thick;
	float radius;
	ui_color fill;
	if (s == NULL)
	{
		return;
	}
	if (d->style == UI_PROGRESS_RING)
	{
		progress_paint_ring(p, d, s);
		return;
	}
	b = s->control.bounds;
	thick = ui_minf(b.height, (float)c->theme->metrics.progress);
	track = ui_rectf(b.x, b.y + (b.height - thick) * 0.5f, b.width, thick);
	radius = thick * 0.5f;
	fill = progress_fill(c, s);
	if (s->indeterminate != 0)
	{
		float t = progress_cycle(c);
		float run = track.width * 0.3f;
		float x0 = ui_maxf(track.x, track.x - run + (track.width + run) * t);
		float x1 = ui_minf(track.x + track.width, track.x - run + (track.width + run) * t + run);
		s->phase = t;
		ui_paint_round(p, track, radius, c->theme->track);
		if (x1 > x0)
		{
			ui_paint_round(p, ui_rectf(x0, track.y, x1 - x0, thick), radius, fill);
		}
		return;
	}
	ui_ctrl_paint_bar(p, track, progress_fraction(d, s), fill);
}

static bool progress_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	const ui_progress_state* s = (const ui_progress_state*)state;
	(void)d;
	(void)now;
	if (s == NULL || s->indeterminate == 0)
	{
		return false;
	}
	ui_ctx_dirty(c);
	return true;
}

static void progress_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_progress_state* s = (const ui_progress_state*)state;
	double lo;
	double hi;
	(void)sc;
	if (s == NULL)
	{
		return;
	}
	progress_range(d, &lo, &hi);
	node->value = s->value;
	node->min = lo;
	node->max = hi;
	if (s->indeterminate != 0)
	{
		node->state |= UI_STATE_BUSY;
	}
	if (s->failed != 0)
	{
		node->state |= UI_STATE_INVALID;
	}
}

static const ui_kind_ops progress_ops = {
	.kind = UI_PROGRESS,
	.state_size = sizeof(ui_progress_state),
	.state_align = _Alignof(ui_progress_state),
	.flags = UI_KIND_TEMPLATE,
	.role = UI_ROLE_PROGRESS,
	.check = progress_check,
	.init = progress_start,
	.update = progress_start,
	.measure = progress_measure,
	.paint = progress_paint,
	.tick = progress_tick,
	.snapshot = progress_snapshot,
};

const ui_kind_ops* ui_ops_progress(void)
{
	return &progress_ops;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the navigation kinds: tabs - a page's strip, documents' tabs that close and are dragged to reorder, and
// segmented buttons - from their rows or a bounded array of the application's; a breadcrumb of segments, each with its
// children's list, that is typed into as a path; a command bar of a command group, whose buttons that do not fit go
// under "More"; and the menu bar, whose titles open their menus, by the pointer, Alt and F10, and their letters.

#include "controls_internal.h"

#include <math.h>

enum
{
	NAV_LABEL = 256,            /* the bytes of a label once its & is read */
	TABS_MAX = 128,             /* the tabs a strip lays out */
	CRUMBS_MAX = 64,            /* the segments a breadcrumb lays out */
	COMMANDS_MAX = 64,          /* the commands a bar lays out */
	MENU_BAR_MAX = 32,          /* the titles a menu bar lays out */
	CRUMB_OVERFLOW = 0x7FFFFFFF /* ui_breadcrumb_state.hot and .open: the button listing the segments that do not fit */
};

/* ---- Shared ------------------------------------------------------------------------------------------------- */

static void nav_more(ui_paint* p, ld_rectf r, bool open, bool hot, bool focus)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	float dot = ui_maxf(2.0f, r.height / 10.0f);
	float cx = r.x + r.width * 0.5f;
	float cy = r.y + r.height * 0.5f;
	ui_color ink = ui_ctx_disabled(c) ? t->text_disabled : t->text;
	ui_paint_part(p, UI_CMD_MORE, r);
	if (open || hot)
	{
		ui_paint_round(p, r, (float)t->metrics.radius, open ? t->button_pressed : t->button_hover);
	}
	for (int32_t k = -1; k <= 1; ++k)
	{
		float x = cx + (float)k * dot * 2.5f;
		ui_paint_ellipse(p, ui_rectf(x - dot * 0.5f, cy - dot * 0.5f, dot, dot), ink);
	}
	if (focus)
	{
		ui_paint_focus_ring(p, r, (float)t->metrics.radius);
	}
}

/* The x of offset on the first line of a layout, in its pixels with the line's alignment. */
static float nav_layout_x(const draw_text_layout* layout, uint32_t offset)
{
	float x = 0.0f;
	if (layout->lines.len == 0)
	{
		return 0.0f;
	}
	for (uint32_t g = 0; g < layout->lines.p[0].glyph_count; ++g)
	{
		size_t at = (size_t)layout->lines.p[0].glyph_first + g;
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

/* A line under the character a mnemonic marks, in a label drawn on one line in box. */
static void nav_mnemonic_line(ui_paint* p, const draw_text_layout* layout, ld_rectf box, ui_mnemonic m, ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	float line = ui_text_line_height(c, UI_FACE_BODY);
	float scale = c->scale > 0.0f ? c->scale : 1.0f;
	float x0;
	float x1;
	float y;
	if (layout == NULL || m.key == 0 || m.offset >= m.text.len)
	{
		return;
	}
	x0 = nav_layout_x(layout, m.offset) / scale;
	x1 = nav_layout_x(layout, (uint32_t)txt_utf8_step(m.text, m.offset)) / scale;
	y = box.y + (box.height - line) * 0.5f + line * 0.9f;
	if (x1 > x0)
	{
		ui_paint_line(p, ui_pointf(box.x + x0, y), ui_pointf(box.x + x1, y), 1.0f, color);
	}
}

/* The text in a fixed array of chars, up to its first zero. */
static dd_string nav_chars(dd_view_u8 chars)
{
	const void* zero = chars.len != 0 ? memchr(chars.p, 0, chars.len) : NULL;
	size_t len = zero != NULL ? (size_t)((const uint8_t*)zero - chars.p) : chars.len;
	return dd_string_make(chars.p, len);
}

/* ---- UI_TABS ------------------------------------------------------------------------------------------------ */

/* A tab, as a strip shows it: its title, its key - a static tab's id, or an item's key - and how it is. */
typedef struct tab_info
{
	dd_string text;
	uint64_t key;
	uint32_t value; /* what the strip's selected holds for it: a static tab's id, or an item's index */
	uint32_t icon;
	uint32_t flags; /* UI_TAB_* */
	bool disabled;
} tab_info;

/* Where the tabs lie: each one's left and width along the strip before it is scrolled, and the strip's room. */
typedef struct tabs_layout
{
	uint32_t count;
	float x[TABS_MAX];
	float width[TABS_MAX];
	float total;
	ld_rectf strip;
	ld_rectf more;
} tabs_layout;

static bool tabs_items(const ui_def* d)
{
	return d->extra != 0;
}

/* Whether a static strip hides its nth row. */
static bool tabs_hides(const ui_tabs_state* s, uint32_t n)
{
	return n < 32 && (s->hidden >> n & 1u) != 0;
}

static uint32_t tabs_count(const ui_def* d, const ui_tabs_state* s)
{
	uint32_t n;
	if (!tabs_items(d))
	{
		n = d->children;
		for (uint32_t k = 0; k < d->children && k < 32; ++k)
		{
			n -= tabs_hides(s, k) ? 1u : 0u;
		}
	}
	else
	{
		uint32_t room = (uint32_t)(d->extra_capacity / sizeof(ui_tab_item));
		n = s->count < room ? s->count : room;
	}
	return n < TABS_MAX ? n : TABS_MAX;
}

/* The row of the ith tab a static strip shows, or the definition's length for none. */
static uint32_t tabs_row(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, uint32_t i)
{
	ui_def_list defs = ui_def_list_make(c->defs, c->count);
	uint32_t row = c->row + 1;
	for (uint32_t n = 0; n < d->children && row < c->count; ++n, row = ui_def_next(defs, row))
	{
		if (tabs_hides(s, n))
		{
			continue;
		}
		if (i == 0)
		{
			return row;
		}
		i -= 1;
	}
	return c->count;
}

static bool tabs_info(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, uint32_t i, dd_slice_u8 storage,
                      tab_info* out)
{
	memset(out, 0, sizeof *out);
	if (i >= tabs_count(d, s))
	{
		return false;
	}
	if (tabs_items(d))
	{
		const ui_tab_item* items = (const ui_tab_item*)ui_def_extra(c, d).p;
		const ui_tab_item* item = &items[i];
		out->text = nav_chars(dd_view_u8_make((const uint8_t*)item->text, sizeof item->text));
		out->key = item->key;
		out->value = i;
		out->icon = item->icon;
		out->flags = item->flags;
		return true;
	}
	{
		uint32_t row = tabs_row(c, d, s, i);
		const ui_def* t;
		if (row >= c->count)
		{
			return false;
		}
		t = &c->defs[row];
		out->text = ui_mnemonic_parse(ui_def_label(c, t), storage).text;
		out->key = t->id;
		out->value = t->id;
		out->icon = t->icon;
		out->disabled = (t->flags & UI_DISABLED) != 0;
		return true;
	}
}

/* A tab's close button: documents' tabs not pinned, and items marked closable. */
static bool tabs_closable(const ui_def* d, const tab_info* tab)
{
	if ((tab->flags & UI_TAB_PINNED) != 0)
	{
		return false;
	}
	return d->style == UI_TABS_DOCUMENT || (tab->flags & UI_TAB_CLOSABLE) != 0;
}

static float tabs_height(const ui_ctx* c, const ui_def* d)
{
	return d->style == UI_TABS_SEGMENTED ? (float)c->theme->metrics.control : (float)c->theme->metrics.tab;
}

static float tabs_natural(ui_ctx* c, const ui_def* d, const tab_info* tab)
{
	const ui_metrics* m = &c->theme->metrics;
	float w = 2.0f * (float)m->pad_x + ui_ctrl_text_width(c, tab->text);
	if (tab->icon != 0 || (tab->flags & UI_TAB_BUSY) != 0)
	{
		w += (float)m->icon + (tab->text.len != 0 ? (float)m->gap : 0.0f);
	}
	if (tabs_closable(d, tab))
	{
		w += (float)m->icon + (float)m->gap * 0.5f;
	}
	if (d->style == UI_TABS_DOCUMENT)
	{
		w = ui_minf(w, (float)m->tab_width);
	}
	return w;
}

/* The tabs along bounds: as wide as their titles - documents' no wider than the theme's tab_width, and narrower in
   proportion down to a least where they do not fit; segments all as wide as the widest. What still does not fit
   scrolls. */
static void tabs_lay(ui_ctx* c, const ui_def* d, const ui_tabs_state* s, ld_rectf b, tabs_layout* out)
{
	const ui_metrics* m = &c->theme->metrics;
	uint8_t storage[NAV_LABEL];
	float widest = 0.0f;
	float x = 0.0f;
	size_t text_bytes = 0;
	out->count = tabs_count(d, s);
	out->total = 0.0f;
	out->strip = ui_rectf(b.x, b.y, b.width, ui_minf(b.height, tabs_height(c, d)));
	out->more = (ld_rectf){0};
	if (d->style == UI_TABS_SEGMENTED)
	{
		out->strip.y = b.y + (b.height - out->strip.height) * 0.5f;
	}
	for (uint32_t i = 0; i < out->count; ++i)
	{
		tab_info tab;
		(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
		out->width[i] = tabs_natural(c, d, &tab);
		text_bytes += tab.text.len;
		widest = ui_maxf(widest, out->width[i]);
		out->total += out->width[i];
	}
	if (d->style == UI_TABS_SEGMENTED)
	{
		for (uint32_t i = 0; i < out->count; ++i)
		{
			out->width[i] = widest;
		}
		out->total = widest * (float)out->count;
	}
	if (d->style == UI_TABS_DOCUMENT && out->total > b.width && out->total > 0.0f)
	{
		float least = 2.0f * (float)m->pad_x + 2.0f * (float)m->icon;
		float share = b.width / out->total;
		out->total = 0.0f;
		for (uint32_t i = 0; i < out->count; ++i)
		{
			out->width[i] = ui_maxf(ui_minf(least, out->width[i]), out->width[i] * share);
			out->total += out->width[i];
		}
	}
	/* Fixed-width strips and sets too large for a complete chooser keep wheel and keyboard scrolling. */
	if (d->width == 0 && out->count > 1 && out->count <= UI_POPUP_ROWS && text_bytes <= UI_POPUP_TEXT &&
	    out->total > b.width + 0.01f && b.width > 0.0f)
	{
		const float more = ui_minf(b.width, (float)m->control);
		out->strip.width -= more;
		out->more = ui_rectf(b.x + out->strip.width, out->strip.y, more, out->strip.height);
		out->total = 0.0f;
		for (uint32_t i = 0; i < out->count; ++i)
		{
			out->width[i] = ui_minf(out->width[i], out->strip.width);
			out->total += out->width[i];
		}
	}
	for (uint32_t i = 0; i < out->count; ++i)
	{
		out->x[i] = x;
		x += out->width[i];
	}
}

static float tabs_scroll_max(const tabs_layout* lay)
{
	return ui_maxf(0.0f, lay->total - lay->strip.width);
}

static ld_rectf tabs_rect(const tabs_layout* lay, const ui_tabs_state* s, uint32_t i)
{
	return ui_rectf(lay->strip.x + lay->x[i] - s->scroll, lay->strip.y, lay->width[i], lay->strip.height);
}

static ld_rectf tabs_close_rect(const ui_ctx* c, ld_rectf tab)
{
	float size = (float)c->theme->metrics.icon;
	return ui_rectf(tab.x + tab.width - (float)c->theme->metrics.pad_x * 0.5f - size,
	                tab.y + (tab.height - size) * 0.5f, size, size);
}

/* The tab at a point + 1, and whether the point is on its close button. */
static uint32_t tabs_at(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, const tabs_layout* lay, ld_pointf at,
                        bool* on_close)
{
	uint8_t storage[NAV_LABEL];
	*on_close = false;
	if (!ld_rectf_contains(lay->strip, at))
	{
		return 0;
	}
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		ld_rectf r = tabs_rect(lay, s, i);
		if (ld_rectf_contains(r, at))
		{
			tab_info tab;
			(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
			*on_close = tabs_closable(d, &tab) && ld_rectf_contains(ui_rectf_inset(tabs_close_rect(c, r), -2.0f), at);
			return i + 1;
		}
	}
	return 0;
}

/* The position of the tab the strip holds selected, or the count for none. */
static uint32_t tabs_selected(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s)
{
	uint32_t n = tabs_count(d, s);
	if (tabs_items(d))
	{
		return s->selected < n ? s->selected : n;
	}
	for (uint32_t i = 0; i < n; ++i)
	{
		uint32_t row = tabs_row(c, d, s, i);
		if (row < c->count && c->defs[row].id == s->selected)
		{
			return i;
		}
	}
	return n;
}

/* Scrolls the strip so that tab i shows whole. */
static void tabs_reveal_at(const tabs_layout* lay, ui_tabs_state* s, uint32_t i)
{
	if (i >= lay->count)
	{
		return;
	}
	if (lay->x[i] < s->scroll)
	{
		s->scroll = lay->x[i];
	}
	else if (lay->x[i] + lay->width[i] > s->scroll + lay->strip.width)
	{
		s->scroll = lay->x[i] + lay->width[i] - lay->strip.width;
	}
	s->scroll = ui_clampf(s->scroll, 0.0f, tabs_scroll_max(lay));
}

static const char* tabs_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_TABS_SEGMENTED)
	{
		return "a tab strip's style is a UI_TABS_*";
	}
	if (d->extra != 0)
	{
		if (d->children != 0)
		{
			return "a tab strip takes its tabs from its rows or from its extra array, not both";
		}
		if (d->extra_capacity < sizeof(ui_tab_item) || d->extra % _Alignof(ui_tab_item) != 0)
		{
			return "a tab strip's extra array holds ui_tab_items, aligned as they are";
		}
	}
	for (uint32_t n = 0; n < d->children; ++n)
	{
		uint32_t r = ui_def_child(ui_def_list_make(k->defs, k->count), k->row, n);
		if (r >= k->count || k->defs[r].kind != UI_LABEL || k->defs[r].id == 0)
		{
			return "a tab strip's tabs are UI_LABEL rows, each with its id";
		}
	}
	return NULL;
}

static void tabs_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_tabs_state* s = (ui_tabs_state*)state;
	(void)d;
	s->hot = 0;
	s->close = 0;
	s->dragging = 0;
	s->pressed = 0;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void tabs_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_tabs_state* s = (const ui_tabs_state*)state;
	tabs_layout lay;
	(void)avail;
	tabs_lay(c, d, s, ui_rectf(0.0f, 0.0f, INFINITY, tabs_height(c, d)), &lay);
	*out = ui_sizef(lay.total, tabs_height(c, d));
}

static void tabs_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_ctx* c = ui_layout_base(l);
	ui_tabs_state* s = (ui_tabs_state*)state;
	tabs_layout lay;
	tabs_lay(c, d, s, bounds, &lay);
	s->scroll = ui_clampf(s->scroll, 0.0f, tabs_scroll_max(&lay));
	tabs_reveal_at(&lay, s, tabs_selected(c, d, s));
}

/* One tab, painted as its part. */
static void tabs_paint_tab(ui_paint* p, const ui_def* d, const ui_tabs_state* s, const tab_info* tab, ld_rectf r,
                           uint32_t i, bool selected, bool dragged)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_metrics* m = &t->metrics;
	bool disabled = ui_ctx_disabled(c) || tab->disabled;
	bool hot = !disabled && ui_ctx_hot(c) && s->hot == i + 1;
	bool closable = tabs_closable(d, tab);
	float radius = (float)m->radius;
	float x = r.x + (float)m->pad_x;
	float right = r.x + r.width - (float)m->pad_x;
	ui_color ink = selected ? t->text : t->text_muted;
	ld_rectf close = tabs_close_rect(c, r);
	if (disabled)
	{
		ink = t->text_disabled;
	}
	ui_paint_part(p, (uint64_t)i + 1, r);
	switch (d->style)
	{
	case UI_TABS_DOCUMENT:
		if (selected || dragged)
		{
			ui_paint_round(p, r, radius, t->ground);
			ui_paint_rect(p, ui_rectf(r.x, r.y + r.height - radius, r.width, radius), t->ground);
			ui_paint_rect(p, ui_rectf(r.x + radius, r.y, ui_maxf(0.0f, r.width - 2.0f * radius), 2.0f), t->accent);
			if (dragged)
			{
				ui_paint_shadow(p, r, (float)m->shadow * 0.5f);
			}
		}
		else if (hot)
		{
			ui_paint_round(p, ui_rectf_inset(r, 2.0f), radius, t->hover);
		}
		else
		{
			ui_paint_rect(p, ui_rectf(r.x + r.width - 1.0f, r.y + r.height * 0.25f, 1.0f, r.height * 0.5f), t->divider);
		}
		break;
	case UI_TABS_SEGMENTED:
		if (selected)
		{
			ui_paint_round(p, ui_rectf_inset(r, 2.0f), radius,
			               disabled ? ui_ctrl_color_fade(t->accent, 0.4f) : t->accent);
			ink = disabled ? t->text_disabled : t->accent_text;
		}
		else if (hot)
		{
			ui_paint_round(p, ui_rectf_inset(r, 2.0f), radius, t->button_hover);
		}
		break;
	default:
		if (hot && !selected)
		{
			ui_paint_round(p, ui_rectf_inset(r, (float)m->unit * 0.5f), radius, t->hover);
		}
		if (selected)
		{
			float w = ui_maxf(0.0f, r.width - 2.0f * (float)m->pad_x);
			ui_paint_round(p, ui_rectf(r.x + (float)m->pad_x, r.y + r.height - 3.0f, w, 3.0f), 1.5f,
			               disabled ? t->text_disabled : t->accent);
		}
		break;
	}
	if ((tab->flags & UI_TAB_BUSY) != 0)
	{
		float size = (float)m->icon * 0.5f;
		ui_paint_dot(p, ui_rectf(x + size * 0.5f, r.y + (r.height - size) * 0.5f, size, size), t->accent);
		x += (float)m->icon + (float)m->gap;
	}
	else if (tab->icon != 0)
	{
		ui_paint_icon(p, ui_rectf(x, r.y, (float)m->icon, r.height), tab->icon, UI_FACE_ICONS, ink);
		x += (float)m->icon + (tab->text.len != 0 ? (float)m->gap : 0.0f);
	}
	if (closable)
	{
		bool on_close = hot && s->close == i + 1;
		right = close.x - (float)m->gap * 0.5f;
		if ((tab->flags & UI_TAB_MODIFIED) != 0 && !on_close)
		{
			ui_paint_dot(p, ui_rectf_inset(close, close.width * 0.3f), ink);
		}
		else if (selected || hot || d->style != UI_TABS_DOCUMENT)
		{
			if (on_close)
			{
				ui_paint_round(p, close, radius, t->button_hover);
			}
			ui_paint_cross(p, ui_rectf_inset(close, close.width * 0.25f), on_close ? t->text : ink);
		}
	}
	if (ui_paint_clip_push(p, ui_rectf(x, r.y, ui_maxf(0.0f, right - x), r.height)))
	{
		(void)ui_ctrl_paint_line_text(p, ui_rectf(x, r.y, ui_maxf(0.0f, right - x), r.height), tab->text, ink,
		                              d->style == UI_TABS_DOCUMENT || closable ? UI_JUSTIFY_START : UI_JUSTIFY_CENTRE);
		ui_paint_clip_pop(p);
	}
	if (selected)
	{
		ui_paint_focus_ring(p, ui_rectf_inset(r, 1.0f), radius);
	}
}

static void tabs_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_tabs_state* s = (const ui_tabs_state*)state;
	uint8_t storage[NAV_LABEL];
	tabs_layout lay;
	uint32_t selected;
	bool clipped;
	tabs_lay(c, d, s, s->control.bounds, &lay);
	selected = tabs_selected(c, d, s);
	if (lay.more.width > 0.0f)
	{
		nav_more(p, lay.more, ui_popup_is_open(c), s->hot == UI_CMD_MORE && ui_ctx_hot(c), false);
	}
	clipped = ui_paint_clip_push(p, lay.strip);
	if (d->style == UI_TABS_SEGMENTED && lay.count != 0)
	{
		ld_rectf pill = ui_rectf(lay.strip.x - s->scroll, lay.strip.y, lay.total, lay.strip.height);
		ui_paint_round(p, pill, (float)t->metrics.radius + 2.0f, t->button);
		ui_paint_border(p, pill, (float)t->metrics.border, (float)t->metrics.radius + 2.0f, t->border);
	}
	else if (d->style == UI_TABS_STRIP)
	{
		ld_rectf b = s->control.bounds;
		ui_paint_rect(p, ui_rectf(b.x, lay.strip.y + lay.strip.height - 1.0f, b.width, 1.0f), t->divider);
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		tab_info tab;
		if (s->dragging == i + 1)
		{
			continue;
		}
		(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
		tabs_paint_tab(p, d, s, &tab, tabs_rect(&lay, s, i), i, i == selected, false);
	}
	if (s->dragging != 0 && s->dragging <= lay.count)
	{
		uint32_t i = s->dragging - 1;
		tab_info tab;
		ld_rectf r = tabs_rect(&lay, s, i);
		r.x = ui_clampf(s->drag_x - s->grab, lay.strip.x, lay.strip.x + ui_maxf(0.0f, lay.strip.width - r.width));
		(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
		tabs_paint_tab(p, d, s, &tab, r, i, i == selected, true);
	}
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
}

/* Selects tab i: the strip holds it, and the view hears UI_EV_SELECT - in.value a static tab's id or an item's
   index, item its key - where it changed. */
static void tabs_select(ui_input_ctx* ic, const ui_def* d, ui_tabs_state* s, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	uint8_t storage[NAV_LABEL];
	tab_info tab;
	tabs_layout lay;
	if (!tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab) || tab.disabled)
	{
		return;
	}
	tabs_lay(c, d, s, s->control.bounds, &lay);
	tabs_reveal_at(&lay, s, i);
	ui_ctx_dirty(c);
	if (s->selected == tab.value && tabs_selected(c, d, s) == i)
	{
		return;
	}
	s->selected = tab.value;
	(void)ui_emit_value(ic, UI_EV_SELECT, tab.key, (int64_t)tab.value);
}

/* Asks for tab i to close: UI_EV_CLOSE, item its key, or an item's index where it has no key. */
static void tabs_close(ui_input_ctx* ic, const ui_def* d, ui_tabs_state* s, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	uint8_t storage[NAV_LABEL];
	tab_info tab;
	if (!tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab))
	{
		return;
	}
	(void)ui_emit(ic, UI_EV_CLOSE, tab.key != 0 ? tab.key : (uint64_t)i);
}

/* The enabled tab step places from i, round from one end to the other; the count for none. */
static uint32_t tabs_step(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, uint32_t i, int32_t step)
{
	uint32_t n = tabs_count(d, s);
	uint32_t at = i < n ? i : (step < 0 ? 0 : n - 1);
	uint8_t storage[NAV_LABEL];
	for (uint32_t tries = 0; tries < n; ++tries)
	{
		tab_info tab;
		at = step < 0 ? (at == 0 ? n - 1 : at - 1) : (at + 1 >= n ? 0 : at + 1);
		if (tabs_info(c, d, s, at, dd_slice_u8_make(storage, sizeof storage), &tab) && !tab.disabled)
		{
			return at;
		}
	}
	return n;
}

static dd_status tabs_more(ui_input_ctx* ic, const ui_def* d, ui_tabs_state* s, const tabs_layout* lay)
{
	ui_ctx* c = ui_input_base(ic);
	const uint32_t selected = tabs_selected(c, d, s);
	dd_status st = ui_popup_list(ic, lay->more, 0);
	for (uint32_t i = 0; st == DD_OK && i < lay->count; ++i)
	{
		uint8_t storage[NAV_LABEL];
		tab_info tab;
		(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
		ui_choice choice = {.text = tab.text, .item = tab.key, .icon = tab.icon};
		if (i == selected)
		{
			choice.flags |= UI_CHOICE_CHECKED;
		}
		if (tab.disabled)
		{
			choice.flags |= UI_CHOICE_DISABLED;
		}
		st = ui_popup_add(ic, &choice);
	}
	if (st != DD_OK)
	{
		ui_popup_close(c);
	}
	return st;
}

static uint32_t tabs_find(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, const ui_action* action);

static void tabs_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                       const ui_choice* choice)
{
	if (news == UI_POPUP_CHOSEN && choice != NULL)
	{
		ui_tabs_state* s = (ui_tabs_state*)state;
		ui_action action = {.key = choice->item, .number = (double)row};
		tabs_select(ic, d, s, tabs_find(ui_input_base(ic), d, s, &action));
	}
}

static bool tabs_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_tabs_state* s = (ui_tabs_state*)state;
	tabs_layout lay;
	bool on_close = false;
	uint32_t hit;
	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		s->dragging = 0;
		s->pressed = 0;
		ui_ctx_dirty(c);
		return true;
	}
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	tabs_lay(c, d, s, s->control.bounds, &lay);
	if (in->kind == UI_IN_KEY_DOWN && ui_popup_is_open(c))
	{
		switch (in->key)
		{
		case UI_KEY_DOWN: return ui_popup_step(ic, 1);
		case UI_KEY_UP: return ui_popup_step(ic, -1);
		case UI_KEY_ENTER: return ui_popup_choose(ic);
		case UI_KEY_ESCAPE: ui_popup_close(c); return true;
		default: break;
		}
	}
	const bool more = (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_DOWN) && lay.more.width > 0.0f &&
	                  ld_rectf_contains(lay.more, in->at);
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
	{
		uint32_t close;
		hit = more ? UI_CMD_MORE : tabs_at(c, d, s, &lay, in->at, &on_close);
		close = on_close ? hit : 0;
		if (hit != s->hot || close != s->close)
		{
			s->hot = hit;
			s->close = close;
			ui_ctx_dirty(c);
		}
		if (s->pressed != 0 && s->dragging == 0 && d->style == UI_TABS_DOCUMENT &&
		    ui_input_dragged(ic, ui_pointf(s->drag_x, in->at.y), in->at))
		{
			s->dragging = s->pressed;
		}
		if (s->dragging != 0)
		{
			s->drag_x = in->at.x;
			ui_input_cursor(ic, UI_CURSOR_GRABBING);
			ui_ctx_dirty(c);
		}
		return s->pressed != 0;
	}
	case UI_IN_POINTER_DOWN:
	{
		uint8_t storage[NAV_LABEL];
		tab_info tab;
		if (more && in->button == UI_POINTER_LEFT)
		{
			if ((s->control.flags & UI_NO_FOCUS) == 0)
			{
				ui_input_focus(ic);
			}
			if (ui_popup_is_open(c))
			{
				ui_popup_close(c);
				return true;
			}
			return tabs_more(ic, d, s, &lay) == DD_OK;
		}
		hit = tabs_at(c, d, s, &lay, in->at, &on_close);
		if (hit == 0 || !tabs_info(c, d, s, hit - 1, dd_slice_u8_make(storage, sizeof storage), &tab) || tab.disabled)
		{
			return false;
		}
		if (in->button == UI_POINTER_MIDDLE)
		{
			if (tabs_closable(d, &tab))
			{
				tabs_close(ic, d, s, hit - 1);
				return true;
			}
			return false;
		}
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		if (on_close)
		{
			tabs_close(ic, d, s, hit - 1);
			return true;
		}
		tabs_select(ic, d, s, hit - 1);
		s->pressed = hit;
		s->grab = in->at.x - tabs_rect(&lay, s, hit - 1).x;
		s->drag_x = in->at.x;
		ui_input_capture(ic);
		return true;
	}
	case UI_IN_POINTER_UP:
		if (in->button != UI_POINTER_LEFT || s->pressed == 0)
		{
			return false;
		}
		if (s->dragging != 0 && s->dragging <= lay.count)
		{
			uint32_t from = s->dragging - 1;
			float centre = s->drag_x - s->grab + lay.width[from] * 0.5f - lay.strip.x + s->scroll;
			uint32_t to = 0;
			uint8_t storage[NAV_LABEL];
			tab_info tab;
			while (to + 1 < lay.count && centre > lay.x[to] + lay.width[to])
			{
				to += 1;
			}
			if (to != from && tabs_info(c, d, s, from, dd_slice_u8_make(storage, sizeof storage), &tab))
			{
				(void)ui_emit_value(ic, UI_EV_MOVE, tab.key != 0 ? tab.key : (uint64_t)from, (int64_t)to);
			}
		}
		s->dragging = 0;
		s->pressed = 0;
		ui_input_release(ic);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_CAPTURE_LOST:
		s->dragging = 0;
		s->pressed = 0;
		ui_ctx_dirty(c);
		return true;
	case UI_IN_WHEEL:
	{
		float by = fabsf(in->delta.x) > fabsf(in->delta.y) ? in->delta.x : in->delta.y;
		float max = tabs_scroll_max(&lay);
		float was = s->scroll;
		if (max <= 0.0f || by == 0.0f)
		{
			return false;
		}
		s->scroll = ui_clampf(s->scroll + by, 0.0f, max);
		if (s->scroll != was)
		{
			ui_ctx_dirty(c);
		}
		return true;
	}
	case UI_IN_KEY_DOWN:
	{
		uint32_t at = tabs_selected(c, d, s);
		uint32_t n = lay.count;
		uint32_t to = n;
		bool ctrl = (in->mods & UI_MOD_CTRL) != 0;
		bool shift = (in->mods & UI_MOD_SHIFT) != 0;
		if (lay.more.width > 0.0f && in->key == UI_KEY_DOWN && (in->mods & UI_MOD_MASK) == UI_MOD_ALT)
		{
			return tabs_more(ic, d, s, &lay) == DD_OK;
		}
		if (n == 0 || (in->mods & (UI_MOD_ALT | UI_MOD_META)) != 0)
		{
			return false;
		}
		if ((in->key == UI_KEY_LEFT && !ctrl) || (ctrl && in->key == UI_KEY_TAB && shift) ||
		    (ctrl && in->key == UI_KEY_PAGE_UP))
		{
			to = tabs_step(c, d, s, at, -1);
		}
		else if ((in->key == UI_KEY_RIGHT && !ctrl) || (ctrl && in->key == UI_KEY_TAB && !shift) ||
		         (ctrl && in->key == UI_KEY_PAGE_DOWN))
		{
			to = tabs_step(c, d, s, at, 1);
		}
		else if (in->key == UI_KEY_HOME && !ctrl)
		{
			to = tabs_step(c, d, s, n - 1, 1);
		}
		else if (in->key == UI_KEY_END && !ctrl)
		{
			to = tabs_step(c, d, s, 0, -1);
		}
		else
		{
			return false;
		}
		if (to < n)
		{
			tabs_select(ic, d, s, to);
		}
		return true;
	}
	default: return false;
	}
}

static void tabs_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_tabs_state* s = (ui_tabs_state*)state;
	uint8_t storage[NAV_LABEL];
	tabs_layout lay;
	tabs_lay(c, d, s, s->control.bounds, &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		tab_info tab;
		if (tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab) && tab.key == key)
		{
			tabs_reveal_at(&lay, s, i);
			ui_ctx_dirty(c);
			return;
		}
	}
}

static void tabs_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_tabs_state* s = (const ui_tabs_state*)state;
	uint8_t storage[NAV_LABEL];
	tabs_layout lay;
	uint32_t selected = tabs_selected(c, d, s);
	tabs_lay(c, d, s, s->control.bounds, &lay);
	node->value = (double)s->selected;
	node->actions |= UI_CAN_SELECT;
	if (tabs_scroll_max(&lay) > 0.0f)
	{
		node->state |= UI_STATE_SCROLLABLE;
	}
	if (lay.more.width > 0.0f)
	{
		ui_snapshot_entry more = {.role = UI_ROLE_BUTTON,
		                          .name = DD_STR("More"),
		                          .bounds = lay.more,
		                          .state = UI_STATE_EXPANDABLE,
		                          .actions = UI_CAN_EXPAND | UI_CAN_COLLAPSE};
		if (ui_popup_is_open(c))
		{
			more.state |= UI_STATE_EXPANDED;
		}
		(void)ui_snapshot_add(sc, &more);
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		ui_snapshot_entry entry;
		tab_info tab;
		ld_rectf r = tabs_rect(&lay, s, i);
		(void)tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab);
		memset(&entry, 0, sizeof entry);
		entry.key = tab.key;
		entry.role = UI_ROLE_TAB;
		entry.name = tab.text;
		entry.value = (double)tab.value;
		entry.bounds = ld_rectf_intersect(r, lay.strip);
		entry.actions = UI_CAN_SELECT;
		entry.state = UI_STATE_FOCUSABLE;
		if (i == selected)
		{
			entry.state |= UI_STATE_SELECTED;
		}
		if (tab.disabled)
		{
			entry.state |= UI_STATE_DISABLED;
		}
		if ((tab.flags & UI_TAB_BUSY) != 0)
		{
			entry.state |= UI_STATE_BUSY;
		}
		if (entry.bounds.width <= 0.0f)
		{
			entry.state |= UI_STATE_OFFSCREEN;
		}
		if (tabs_closable(d, &tab))
		{
			entry.actions |= UI_CAN_DISMISS;
		}
		(void)ui_snapshot_add(sc, &entry);
	}
}

/* The tab an action names: by key, else by its number - a static tab's id, an item's index. */
static uint32_t tabs_find(const ui_ctx* c, const ui_def* d, const ui_tabs_state* s, const ui_action* action)
{
	uint32_t n = tabs_count(d, s);
	uint8_t storage[NAV_LABEL];
	bool by_number = action->key == 0 && action->number >= 0.0 && action->number <= 4294967295.0;
	for (uint32_t i = 0; i < n; ++i)
	{
		tab_info tab;
		if (!tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab))
		{
			continue;
		}
		if (by_number ? (double)tab.value == action->number : (action->key != 0 && tab.key == action->key))
		{
			return i;
		}
	}
	return n;
}

static dd_status tabs_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_tabs_state* s = (ui_tabs_state*)state;
	uint8_t storage[NAV_LABEL];
	uint32_t i;
	tab_info tab;
	if (action->kind == UI_DO_COLLAPSE)
	{
		ui_popup_close(c);
		return DD_OK;
	}
	if (action->kind == UI_DO_EXPAND)
	{
		tabs_layout lay;
		tabs_lay(c, d, s, s->control.bounds, &lay);
		return lay.more.width > 0.0f ? tabs_more(ic, d, s, &lay) : DD_NOT_FOUND;
	}
	if (action->kind != UI_DO_SELECT && action->kind != UI_DO_PRESS && action->kind != UI_DO_DISMISS)
	{
		return DD_UNSUPPORTED;
	}
	i = tabs_find(c, d, s, action);
	if (!tabs_info(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &tab))
	{
		return DD_NOT_FOUND;
	}
	if (tab.disabled)
	{
		return DD_ACCESS_DENIED;
	}
	if (action->kind == UI_DO_DISMISS)
	{
		if (!tabs_closable(d, &tab))
		{
			return DD_UNSUPPORTED;
		}
		tabs_close(ic, d, s, i);
		return DD_OK;
	}
	tabs_select(ic, d, s, i);
	return DD_OK;
}

static const ui_kind_ops tabs_ops = {
	.kind = UI_TABS,
	.state_size = sizeof(ui_tabs_state),
	.state_align = _Alignof(ui_tabs_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_CHOICES | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_WHEEL,
	.role = UI_ROLE_TAB_LIST,
	.check = tabs_check,
	.init = tabs_update,
	.update = tabs_update,
	.measure = tabs_measure,
	.arrange = tabs_arrange,
	.paint = tabs_paint,
	.input = tabs_input,
	.popup = tabs_popup,
	.reveal = tabs_reveal,
	.snapshot = tabs_snapshot,
	.act = tabs_act,
};

const ui_kind_ops* ui_ops_tabs(void)
{
	return &tabs_ops;
}

/* ---- UI_BREADCRUMB ------------------------------------------------------------------------------------------ */

/* Where a breadcrumb's segments lie: those that do not fit, from the first, behind the overflow button. */
typedef struct crumb_layout
{
	uint32_t count;
	uint32_t first; /* the first segment that shows */
	ld_rectf inner;
	ld_rectf overflow;            /* empty: every segment shows */
	ld_rectf seg[CRUMBS_MAX];     /* each segment's button; empty for one behind the overflow button */
	ld_rectf chevron[CRUMBS_MAX]; /* its children's button, after it; empty where it has none */
	ld_rectf divider[CRUMBS_MAX]; /* passive separator between segments without a children chevron */
	ld_rectf rest;                /* after the last: a press there types a path */
} crumb_layout;

static uint32_t crumbs_count(const ui_def* d, const ui_breadcrumb_state* s)
{
	uint32_t room = (uint32_t)(d->extra_capacity / sizeof(ui_crumb_item));
	uint32_t n = s->count < room ? s->count : room;
	return n < CRUMBS_MAX ? n : CRUMBS_MAX;
}

static const ui_crumb_item* crumbs_item(const ui_ctx* c, const ui_def* d, uint32_t i)
{
	const ui_crumb_item* items = (const ui_crumb_item*)ui_def_extra(c, d).p;
	return &items[i];
}

static dd_string crumbs_text(const ui_crumb_item* item)
{
	return nav_chars(dd_view_u8_make((const uint8_t*)item->text, sizeof item->text));
}

static bool crumbs_editable(const ui_def* d)
{
	return d->buffer != 0;
}

static float crumbs_pad(const ui_ctx* c)
{
	return (float)c->theme->metrics.unit * 1.5f;
}

static float crumbs_segment_width(ui_ctx* c, const ui_crumb_item* item)
{
	const ui_metrics* m = &c->theme->metrics;
	float w = 2.0f * crumbs_pad(c) + ui_ctrl_text_width(c, crumbs_text(item));
	if (item->icon != 0)
	{
		w += (float)m->icon + (crumbs_text(item).len != 0 ? (float)m->gap : 0.0f);
	}
	return w;
}

static float crumbs_divider_width(const ui_ctx* c, const ui_crumb_item* item, uint32_t i, uint32_t count)
{
	if ((item->flags & UI_CRUMB_CHILDREN) != 0)
	{
		return (float)c->theme->metrics.icon;
	}
	return (item->flags & UI_CRUMB_DIVIDER) != 0 && i + 1 < count ? (float)c->theme->metrics.icon * 0.75f : 0.0f;
}

static void crumbs_lay(ui_ctx* c, const ui_def* d, const ui_breadcrumb_state* s, ld_rectf b, crumb_layout* out)
{
	const ui_metrics* m = &c->theme->metrics;
	float widths[CRUMBS_MAX];
	float chevrons[CRUMBS_MAX];
	float dividers[CRUMBS_MAX];
	float overflow = (float)m->icon + 2.0f * (float)m->unit;
	float total = 0.0f;
	float x;
	memset(out, 0, sizeof *out);
	out->count = crumbs_count(d, s);
	out->inner = ui_rectf(b.x + (float)m->unit * 0.5f, b.y + 2.0f, ui_maxf(0.0f, b.width - (float)m->unit),
	                      ui_maxf(0.0f, b.height - 4.0f));
	for (uint32_t i = 0; i < out->count; ++i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i);
		widths[i] = crumbs_segment_width(c, item);
		chevrons[i] = (item->flags & UI_CRUMB_CHILDREN) != 0 ? (float)m->icon : 0.0f;
		dividers[i] = chevrons[i] == 0.0f && (item->flags & UI_CRUMB_DIVIDER) != 0 && i + 1 < out->count
		                  ? (float)m->icon * 0.75f
		                  : 0.0f;
		total += widths[i] + chevrons[i] + dividers[i];
	}
	while (out->first + 1 < out->count && total > out->inner.width)
	{
		total -= widths[out->first] + chevrons[out->first] + dividers[out->first];
		if (out->first == 0)
		{
			total += overflow;
		}
		out->first += 1;
	}
	x = out->inner.x;
	if (out->first != 0)
	{
		out->overflow = ui_rectf(x, out->inner.y, overflow, out->inner.height);
		x += overflow;
	}
	for (uint32_t i = out->first; i < out->count; ++i)
	{
		out->seg[i] = ui_rectf(x, out->inner.y, widths[i], out->inner.height);
		x += widths[i];
		if (chevrons[i] > 0.0f)
		{
			out->chevron[i] = ui_rectf(x, out->inner.y, chevrons[i], out->inner.height);
			x += chevrons[i];
		}
		else if (dividers[i] > 0.0f)
		{
			out->divider[i] = ui_rectf(x, out->inner.y, dividers[i], out->inner.height);
			x += dividers[i];
		}
	}
	out->rest = ui_rectf(x, out->inner.y, ui_maxf(0.0f, out->inner.x + out->inner.width - x), out->inner.height);
}

/* What a point is over: a segment + 1, the overflow button, or 0; and, for a segment, whether its chevron. */
static uint32_t crumbs_at(const crumb_layout* lay, ld_pointf at, bool* chevron)
{
	*chevron = false;
	if (lay->first != 0 && ld_rectf_contains(lay->overflow, at))
	{
		return CRUMB_OVERFLOW;
	}
	for (uint32_t i = lay->first; i < lay->count; ++i)
	{
		if (ld_rectf_contains(lay->seg[i], at))
		{
			return i + 1;
		}
		if (lay->chevron[i].width > 0.0f && ld_rectf_contains(lay->chevron[i], at))
		{
			*chevron = true;
			return i + 1;
		}
	}
	return 0;
}

/* The path's text while it is typed: one line, centred across b. */
static ld_rectf crumbs_box(ui_ctx* c, ld_rectf b)
{
	float line = ui_text_line_height(c, UI_FACE_BODY);
	float pad = (float)c->theme->metrics.pad_x;
	return ui_rectf(b.x + pad, b.y + (b.height - line) * 0.5f, ui_maxf(0.0f, b.width - 2.0f * pad), line);
}

static const char* crumbs_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->extra == 0 || d->extra_capacity < sizeof(ui_crumb_item) || d->extra % _Alignof(ui_crumb_item) != 0)
	{
		return "a breadcrumb's extra array holds its ui_crumb_items, aligned as they are";
	}
	return NULL;
}

static uint32_t crumbs_hash(dd_string text)
{
	const uint64_t h = ui_hash_bytes(0, dd_string_bytes(text));
	return (uint32_t)(h ^ (h >> 32));
}

static void crumbs_remember(ui_breadcrumb_state* s, dd_string text)
{
	s->text_hash = crumbs_hash(text);
	s->text_known = 1;
}

static bool crumbs_matches_hash(const ui_breadcrumb_state* s, dd_string text)
{
	return s->text_known != 0 && s->text_hash == crumbs_hash(text);
}

static uint32_t crumbs_path_hash(const ui_ctx* c, const ui_def* d, const ui_breadcrumb_state* s)
{
	const uint32_t n = crumbs_count(d, s);
	uint64_t h = 0;
	for (uint32_t i = 0; i < n; ++i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i);
		h = ui_hash_bytes(h, dd_view_u8_make((const uint8_t*)&item->key, sizeof item->key));
		h = ui_hash_bytes(h, dd_string_bytes(crumbs_text(item)));
	}
	return (uint32_t)(h ^ (h >> 32));
}

static void crumbs_opened(ui_ctx* c, const ui_def* d, ui_breadcrumb_state* s, uint32_t open)
{
	s->open = open;
	s->open_hash = crumbs_path_hash(c, d, s);
	ui_ctx_dirty(c);
}

static void crumbs_shut(ui_ctx* c, ui_breadcrumb_state* s)
{
	ui_popup_close(c);
	s->open = 0;
	ui_ctx_dirty(c);
}

static void crumbs_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	/* A menu of the path that was is no menu of the path that is. */
	if (s->editing == 0 && ui_popup_is_open(c) && (s->open == 0 || s->open_hash != crumbs_path_hash(c, d, s)))
	{
		crumbs_shut(c, s);
	}
	s->hot = 0;
	s->arrow = 0;
	if (s->editing != 0)
	{
		const dd_string current = ui_def_text(c, d);
		if (current.len != s->line.len || !crumbs_matches_hash(s, current))
		{
			ui_line_reset(&s->line, ui_def_buffer(c, d));
			crumbs_remember(s, ui_line_text(&s->line, ui_def_buffer(c, d)));
		}
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void crumbs_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	s->editing = 0;
	s->open = 0;
	crumbs_update(c, d, state);
}

static void crumbs_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_breadcrumb_state* s = (const ui_breadcrumb_state*)state;
	const uint32_t count = crumbs_count(d, s);
	float width = 0.0f;
	(void)avail;
	for (uint32_t i = 0; i < count; ++i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i);
		width += crumbs_segment_width(c, item) + crumbs_divider_width(c, item, i, count);
	}
	*out = ui_sizef(width + 2.0f * (float)c->theme->metrics.unit + (float)c->theme->metrics.control,
	                (float)c->theme->metrics.control);
}

static void crumbs_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_metrics* m = &t->metrics;
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	ld_rectf b = s->control.bounds;
	bool disabled = ui_ctx_disabled(c);
	bool hot = ui_ctx_hot(c) && !disabled;
	float radius = (float)m->radius;
	ui_color ink = disabled ? t->text_disabled : t->text;
	ui_color muted = disabled ? t->text_disabled : t->text_muted;
	crumb_layout lay;
	ui_ctrl_paint_entry_frame(p, t, b, false, disabled, ui_ctx_focused(c), hot, false, false);
	if (s->editing != 0)
	{
		ui_line_paint(p, &s->line, ui_def_buffer(c, d), crumbs_box(c, b), UI_FACE_BODY, 0, ink, ui_def_label(c, d));
		return;
	}
	crumbs_lay(c, d, s, b, &lay);
	if (lay.first != 0)
	{
		ld_rectf o = lay.overflow;
		ld_rectf half = ui_rectf(o.x + o.width * 0.2f, o.y + o.height * 0.3f, o.width * 0.3f, o.height * 0.4f);
		ui_paint_part(p, 1, o);
		if ((hot && s->hot == CRUMB_OVERFLOW) || s->open == CRUMB_OVERFLOW)
		{
			ui_paint_round(p, o, radius, s->open == CRUMB_OVERFLOW ? t->button_pressed : t->hover);
		}
		ui_paint_chevron(p, half, UI_LEFT, muted);
		half.x += o.width * 0.3f;
		ui_paint_chevron(p, half, UI_LEFT, muted);
	}
	for (uint32_t i = lay.first; i < lay.count; ++i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i);
		ld_rectf r = lay.seg[i];
		float x = r.x + crumbs_pad(c);
		ui_paint_part(p, ((uint64_t)i + 1) * 2, r);
		if (hot && s->hot == i + 1 && s->arrow != i + 1)
		{
			ui_paint_round(p, r, radius, t->hover);
		}
		if (item->icon != 0)
		{
			ui_paint_icon(p, ui_rectf(x, r.y, (float)m->icon, r.height), item->icon, UI_FACE_ICONS, ink);
			x += (float)m->icon + (float)m->gap;
		}
		(void)ui_ctrl_paint_line_text(p, ui_rectf(x, r.y, ui_maxf(0.0f, r.x + r.width - crumbs_pad(c) - x), r.height),
		                              crumbs_text(item), ink, UI_JUSTIFY_START);
		if (lay.chevron[i].width > 0.0f)
		{
			ld_rectf ch = lay.chevron[i];
			bool open = s->open == i + 1;
			ui_paint_part(p, ((uint64_t)i + 1) * 2 + 1, ch);
			if ((hot && s->arrow == i + 1) || open)
			{
				ui_paint_round(p, ch, radius, open ? t->button_pressed : t->hover);
			}
			ui_paint_chevron(p, ui_rectf_inset(ch, ch.width * 0.3f), open ? UI_BOTTOM : UI_RIGHT, muted);
		}
		else if (lay.divider[i].width > 0.0f)
		{
			const ld_rectf div = lay.divider[i];
			const float side = ui_minf(div.width, div.height) * 0.55f;
			const ld_rectf glyph = ui_rectf(div.x + (div.width - side) * 0.5f, div.y + (div.height - side) * 0.5f, side,
			                                side);
			ui_paint_chevron(p, glyph, UI_RIGHT, muted);
		}
	}
	if (ui_ctx_focused(c) && s->hot != 0 && s->hot != CRUMB_OVERFLOW && s->hot - 1 < lay.count &&
	    s->hot - 1 >= lay.first)
	{
		ui_paint_focus_ring(p, lay.seg[s->hot - 1], radius);
	}
	else
	{
		ui_paint_focus_ring(p, b, radius);
	}
}

/* Segment i chosen: UI_EV_SELECT, in.value its position and item its key. */
static void crumbs_select(ui_input_ctx* ic, const ui_def* d, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	ui_ctx_dirty(c);
	(void)ui_emit_value(ic, UI_EV_SELECT, crumbs_item(c, d, i)->key, (int64_t)i);
}

/* Lists segment i's children, asked of the view: UI_Q_MENU, item the segment's key and in.value its position. */
static void crumbs_children(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s, uint32_t i, ld_rectf anchor)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event q;
	const ui_reply* answer = NULL;
	size_t n = 0;
	memset(&q, 0, sizeof q);
	q.type = UI_Q_MENU;
	q.item = crumbs_item(c, d, i)->key;
	q.in.value = (int64_t)i;
	if (ui_query(c, &q, &answer) == UI_ANSWERED && answer != NULL)
	{
		n = ui_answer_choices(answer);
	}
	if (n == 0 || ui_popup_list(ic, anchor, 0) != DD_OK)
	{
		return;
	}
	for (size_t k = 0; k < n; ++k)
	{
		ui_choice choice = ui_answer_choice(answer, k);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	crumbs_opened(c, d, s, i + 1);
}

/* Lists the segments behind the overflow button. */
static void crumbs_overflow(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s, const crumb_layout* lay)
{
	ui_ctx* c = ui_input_base(ic);
	if (lay->first == 0 || ui_popup_list(ic, lay->overflow, 0) != DD_OK)
	{
		return;
	}
	for (uint32_t i = lay->first; i > 0; --i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i - 1);
		ui_choice choice;
		memset(&choice, 0, sizeof choice);
		choice.text = crumbs_text(item);
		choice.item = item->key;
		choice.icon = item->icon;
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	s->overflow_at = lay->first;
	crumbs_opened(c, d, s, CRUMB_OVERFLOW);
}

/* Typing a path: the buffer's text, all of it selected. */
static void crumbs_edit(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	if (!crumbs_editable(d) || s->editing != 0)
	{
		return;
	}
	ui_popup_close(c);
	s->open = 0;
	s->editing = 1;
	s->hot = 0;
	ui_line_reset(&s->line, ui_def_buffer(c, d));
	crumbs_remember(s, ui_line_text(&s->line, ui_def_buffer(c, d)));
	s->line.anchor = 0;
	s->line.caret = s->line.len;
	ui_input_focus(ic);
	/* The input method is on at the caret from the start, so that the first key typed may compose. */
	ui_line_ime(ic, &s->line, ui_def_buffer(c, d), crumbs_box(c, s->control.bounds), UI_FACE_BODY, 0);
	ui_ctx_dirty(c);
}

static void crumbs_stop(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s, bool commit)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = ui_line_text(&s->line, ui_def_buffer(c, d));
	ui_popup_close(c);
	s->editing = 0;
	s->hot = 0;
	ui_ctx_dirty(c);
	if (commit)
	{
		(void)ui_emit_text(ic, UI_EV_COMMIT, 0, text);
	}
	else
	{
		(void)ui_emit(ic, UI_EV_CANCEL, 0);
	}
}

/* What the path typed so far may complete to, asked of the view and listed below. */
static void crumbs_complete(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event q;
	const ui_reply* answer = NULL;
	size_t n = 0;
	memset(&q, 0, sizeof q);
	q.type = UI_Q_COMPLETIONS;
	q.in.text = ui_line_text(&s->line, ui_def_buffer(c, d));
	s->hot = 0;
	if (ui_query(c, &q, &answer) == UI_ANSWERED && answer != NULL)
	{
		n = ui_answer_choices(answer);
	}
	if (n == 0)
	{
		ui_popup_close(c);
		return;
	}
	if (ui_popup_list(ic, s->control.bounds, 0) != DD_OK)
	{
		return;
	}
	for (size_t k = 0; k < n; ++k)
	{
		ui_choice choice = ui_answer_choice(answer, k);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
}

static bool crumbs_input_editing(ui_input_ctx* ic, const ui_def* d, ui_breadcrumb_state* s, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	dd_slice_u8 buffer = ui_def_buffer(c, d);
	uint32_t did;
	if (in->kind == UI_IN_FOCUS)
	{
		if (in->value == 0)
		{
			crumbs_stop(ic, d, s, false);
		}
		return true;
	}
	if (in->kind == UI_IN_KEY_DOWN && ui_popup_is_open(c) && ui_key_plain(in))
	{
		switch (in->key)
		{
		case UI_KEY_DOWN: return ui_popup_step(ic, 1);
		case UI_KEY_UP: return ui_popup_step(ic, -1);
		case UI_KEY_ENTER:
		case UI_KEY_TAB:
			if (s->hot != 0 && ui_popup_choose(ic))
			{
				return true;
			}
			break;
		case UI_KEY_ESCAPE: ui_popup_close(c); return true;
		default: break;
		}
	}
	if (in->kind == UI_IN_POINTER_MOVE && ld_rectf_contains(s->control.bounds, in->at))
	{
		ui_input_cursor(ic, UI_CURSOR_TEXT);
	}
	did = ui_line_input(ic, &s->line, buffer, dd_slice_u8_make(NULL, 0), crumbs_box(c, s->control.bounds), UI_FACE_BODY,
	                    0, in);
	crumbs_remember(s, ui_line_text(&s->line, buffer));
	if ((did & UI_LINE_CHANGED) != 0)
	{
		s->line.modified = 1;
		(void)ui_emit_text(ic, UI_EV_CHANGE, 0, ui_line_text(&s->line, buffer));
		crumbs_complete(ic, d, s);
	}
	if ((did & UI_LINE_COMMIT) != 0)
	{
		crumbs_stop(ic, d, s, true);
	}
	else if ((did & UI_LINE_CANCEL) != 0)
	{
		crumbs_stop(ic, d, s, false);
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return (did & UI_LINE_TAKEN) != 0;
}

static bool crumbs_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	crumb_layout lay;
	bool chevron = false;
	uint32_t at;
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	if (s->editing != 0)
	{
		return crumbs_input_editing(ic, d, s, in);
	}
	crumbs_lay(c, d, s, s->control.bounds, &lay);
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			s->hot = 0;
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_MOVE:
	{
		uint32_t arrow;
		at = crumbs_at(&lay, in->at, &chevron);
		arrow = chevron ? at : 0;
		if (at != s->hot || arrow != s->arrow)
		{
			s->hot = at;
			s->arrow = arrow;
			ui_ctx_dirty(c);
		}
		if (at == 0 && crumbs_editable(d) && ld_rectf_contains(lay.rest, in->at))
		{
			ui_input_cursor(ic, UI_CURSOR_TEXT);
		}
		return false;
	}
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		at = crumbs_at(&lay, in->at, &chevron);
		if (at != 0 && (chevron || at == CRUMB_OVERFLOW) && s->open == at && ui_popup_is_open(c))
		{
			/* Its list, open, closes as its button is pressed again. */
			crumbs_shut(c, s);
			return true;
		}
		if (at == CRUMB_OVERFLOW)
		{
			crumbs_overflow(ic, d, s, &lay);
			return true;
		}
		if (at != 0 && chevron)
		{
			crumbs_children(ic, d, s, at - 1, lay.chevron[at - 1]);
			return true;
		}
		if (at != 0)
		{
			ui_popup_close(c);
			s->open = 0;
			crumbs_select(ic, d, at - 1);
			return true;
		}
		if (crumbs_editable(d) && ld_rectf_contains(lay.rest, in->at))
		{
			crumbs_edit(ic, d, s);
			return true;
		}
		return false;
	case UI_IN_KEY_DOWN:
	{
		uint16_t chord = ui_key_chord(in);
		uint32_t n = lay.count;
		uint32_t hot = s->hot != 0 && s->hot != CRUMB_OVERFLOW && s->hot <= n ? s->hot : n;
		if (ui_popup_is_open(c))
		{
			if (ui_key_plain(in))
			{
				switch (in->key)
				{
				case UI_KEY_DOWN: return ui_popup_step(ic, 1);
				case UI_KEY_UP: return ui_popup_step(ic, -1);
				case UI_KEY_ENTER:
				case UI_KEY_SPACE: return ui_popup_choose(ic);
				default: break;
				}
			}
			crumbs_shut(c, s);
			if (in->key == UI_KEY_ESCAPE)
			{
				return true;
			}
		}
		if (in->key == UI_KEY_F1 + 3 || chord == (uint16_t)(UI_MOD_CTRL | 'L') || chord == (uint16_t)(UI_MOD_ALT | 'D'))
		{
			crumbs_edit(ic, d, s);
			return crumbs_editable(d);
		}
		if (!ui_key_plain(in) && !(in->key == UI_KEY_DOWN && (in->mods & UI_MOD_ALT) != 0))
		{
			return false;
		}
		if (n == 0)
		{
			return false;
		}
		switch (in->key)
		{
		case UI_KEY_LEFT: s->hot = hot > lay.first + 1 ? hot - 1 : lay.first + 1; break;
		case UI_KEY_RIGHT: s->hot = hot >= n ? n : hot + 1; break;
		case UI_KEY_HOME: s->hot = lay.first + 1; break;
		case UI_KEY_END: s->hot = n; break;
		case UI_KEY_ENTER:
		case UI_KEY_SPACE: crumbs_select(ic, d, (hot >= 1 ? hot : n) - 1); return true;
		case UI_KEY_DOWN:
		{
			uint32_t i = (hot >= 1 ? hot : n) - 1;
			if ((crumbs_item(c, d, i)->flags & UI_CRUMB_CHILDREN) != 0)
			{
				crumbs_children(ic, d, s, i, lay.chevron[i].width > 0.0f ? lay.chevron[i] : lay.seg[i]);
			}
			return true;
		}
		default: return false;
		}
		ui_ctx_dirty(c);
		return true;
	}
	default: return false;
	}
}

static void crumbs_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                         const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	uint32_t open = s->open;
	ui_ctx_dirty(c);
	if (news == UI_POPUP_HOT)
	{
		if (s->editing != 0)
		{
			s->hot = row + 1;
		}
		return;
	}
	s->open = 0;
	if (news != UI_POPUP_CHOSEN || choice == NULL)
	{
		if (s->editing != 0)
		{
			s->hot = 0;
		}
		return;
	}
	if (s->editing != 0)
	{
		ui_line_set(&s->line, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0), choice->text);
		crumbs_remember(s, ui_line_text(&s->line, ui_def_buffer(c, d)));
		s->line.modified = 1;
		(void)ui_emit_text(ic, UI_EV_CHANGE, 0, ui_line_text(&s->line, ui_def_buffer(c, d)));
		crumbs_complete(ic, d, s);
		return;
	}
	if (open == CRUMB_OVERFLOW)
	{
		const uint32_t n = crumbs_count(d, s);
		const uint32_t first = s->overflow_at;
		if (row < first)
		{
			const uint32_t idx = first - 1u - row;
			if (idx < n && (choice->item == 0 || crumbs_item(c, d, idx)->key == choice->item))
			{
				crumbs_select(ic, d, idx);
				return;
			}
		}
		if (choice->item != 0)
		{
			for (uint32_t i = 0; i < n; ++i)
			{
				if (crumbs_item(c, d, i)->key == choice->item)
				{
					crumbs_select(ic, d, i);
					return;
				}
			}
		}
		return;
	}
	if (open != 0)
	{
		(void)ui_emit_value(ic, UI_EV_OPEN, choice->item, (int64_t)(open - 1));
	}
}

static void crumbs_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_breadcrumb_state* s = (const ui_breadcrumb_state*)state;
	crumb_layout lay;
	crumbs_lay(c, d, s, s->control.bounds, &lay);
	node->actions |= UI_CAN_SELECT;
	if (crumbs_editable(d))
	{
		node->text = s->editing != 0 ? ui_line_text(&s->line, ui_def_buffer(c, d)) : ui_def_text(c, d);
		node->actions |= UI_CAN_SET_TEXT;
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		const ui_crumb_item* item = crumbs_item(c, d, i);
		ui_snapshot_entry entry;
		memset(&entry, 0, sizeof entry);
		entry.key = item->key;
		entry.role = UI_ROLE_BUTTON;
		entry.name = crumbs_text(item);
		entry.value = (double)i;
		entry.bounds = i >= lay.first ? lay.seg[i] : lay.overflow;
		entry.actions = UI_CAN_PRESS | UI_CAN_SELECT;
		if (i < lay.first)
		{
			entry.state |= UI_STATE_OFFSCREEN;
		}
		if ((item->flags & UI_CRUMB_CHILDREN) != 0)
		{
			entry.state |= UI_STATE_EXPANDABLE;
			entry.actions |= UI_CAN_EXPAND;
			if (s->open == i + 1)
			{
				entry.state |= UI_STATE_EXPANDED;
			}
		}
		(void)ui_snapshot_add(sc, &entry);
	}
}

static dd_status crumbs_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_breadcrumb_state* s = (ui_breadcrumb_state*)state;
	uint32_t n = crumbs_count(d, s);
	uint32_t i = n;
	if (action->kind == UI_DO_SET_TEXT)
	{
		if (!crumbs_editable(d))
		{
			return DD_UNSUPPORTED;
		}
		if (!txt_utf8_valid(action->text))
		{
			return DD_INVALID_ARGUMENT;
		}
		ui_popup_close(c);
		s->editing = 0;
		s->open = 0;
		ui_line_set(&s->line, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0), action->text);
		crumbs_remember(s, ui_line_text(&s->line, ui_def_buffer(c, d)));
		ui_ctx_dirty(c);
		(void)ui_emit_text(ic, UI_EV_CHANGE, 0, ui_line_text(&s->line, ui_def_buffer(c, d)));
		(void)ui_emit_text(ic, UI_EV_COMMIT, 0, ui_line_text(&s->line, ui_def_buffer(c, d)));
		return DD_OK;
	}
	if (action->kind == UI_DO_COLLAPSE)
	{
		crumbs_shut(c, s);
		return DD_OK;
	}
	if (action->kind != UI_DO_SELECT && action->kind != UI_DO_PRESS && action->kind != UI_DO_EXPAND)
	{
		return DD_UNSUPPORTED;
	}
	for (uint32_t k = 0; k < n; ++k)
	{
		if (action->key != 0 ? crumbs_item(c, d, k)->key == action->key : (double)k == action->number)
		{
			i = k;
			break;
		}
	}
	if (i >= n)
	{
		return DD_NOT_FOUND;
	}
	if (action->kind == UI_DO_EXPAND)
	{
		crumb_layout lay;
		if ((crumbs_item(c, d, i)->flags & UI_CRUMB_CHILDREN) == 0)
		{
			return DD_UNSUPPORTED;
		}
		crumbs_lay(c, d, s, s->control.bounds, &lay);
		crumbs_children(ic, d, s, i, lay.chevron[i].width > 0.0f ? lay.chevron[i] : s->control.bounds);
		return DD_OK;
	}
	crumbs_select(ic, d, i);
	return DD_OK;
}

static void crumbs_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_popup_close(c);
}

static const ui_kind_ops breadcrumb_ops = {
	.kind = UI_BREADCRUMB,
	.state_size = sizeof(ui_breadcrumb_state),
	.state_align = _Alignof(ui_breadcrumb_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_TEXT_INPUT,
	.role = UI_ROLE_BREADCRUMB,
	.check = crumbs_check,
	.init = crumbs_init,
	.update = crumbs_update,
	.measure = crumbs_measure,
	.paint = crumbs_paint,
	.input = crumbs_input,
	.popup = crumbs_popup,
	.snapshot = crumbs_snapshot,
	.act = crumbs_act,
	.close = crumbs_close,
};

const ui_kind_ops* ui_ops_breadcrumb(void)
{
	return &breadcrumb_ops;
}

/* ---- UI_COMMANDS -------------------------------------------------------------------------------------------- */

/* Where a command bar's buttons lie: its group's commands that are not hidden, in the table's order, each shown or
   under More. */
typedef struct commands_layout
{
	uint32_t count;
	uint32_t ids[COMMANDS_MAX];
	ld_rectf rects[COMMANDS_MAX]; /* empty for a command under More */
	bool shown[COMMANDS_MAX];
	uint32_t shown_count;
	ld_rectf more; /* empty: every command fits */
} commands_layout;

static bool commands_text_shown(const ui_def* d, const ui_command* command)
{
	return d->style == UI_COMMANDS_TEXT || (command->flags & UI_COMMAND_TEXT) != 0 || command->icon == 0;
}

static dd_string commands_label(const ui_ctx* c, uint32_t id, dd_slice_u8 storage)
{
	return ui_mnemonic_parse(ui_ctx_command_text(c, id), storage).text;
}

static float commands_gap(const ui_ctx* c)
{
	return (float)c->theme->metrics.unit * 0.5f;
}

static float commands_width(ui_ctx* c, const ui_def* d, const ui_command* command)
{
	const ui_metrics* m = &c->theme->metrics;
	uint8_t storage[NAV_LABEL];
	dd_string text;
	float w;
	if (!commands_text_shown(d, command))
	{
		return (float)m->control;
	}
	text = commands_label(c, command->id, dd_slice_u8_make(storage, sizeof storage));
	w = 2.0f * (float)m->pad_x + ui_ctrl_text_width(c, text);
	if (command->icon != 0)
	{
		w += (float)m->icon + (text.len != 0 ? (float)m->gap : 0.0f);
	}
	return ui_maxf(w, (float)m->control);
}

/* Lays the bar along b: every command where they all fit; else More at the end, the commands marked
   UI_COMMAND_OVERFLOW going under it first, and then the others from the last, until the rest fit. */
static void commands_lay(ui_ctx* c, const ui_def* d, ld_rectf b, commands_layout* out)
{
	const ui_app_def* tables = c->tables;
	const ui_metrics* m = &c->theme->metrics;
	float widths[COMMANDS_MAX];
	float gap = commands_gap(c);
	float total = 0.0f;
	float height = ui_minf((float)m->control, b.height);
	float more = (float)m->control;
	uint32_t justify = (uint32_t)d->align & (uint32_t)UI_JUSTIFY_MASK;
	float x;
	bool hidden = false;
	out->count = 0;
	out->shown_count = 0;
	out->more = ui_rectf(0.0f, 0.0f, 0.0f, 0.0f);
	for (uint32_t i = 0; tables != NULL && i < tables->command_count && out->count < COMMANDS_MAX; ++i)
	{
		const ui_command* command = &tables->commands[i];
		if (command->group != d->group || (ui_ctx_command_state(c, command->id) & UI_COMMAND_HIDDEN) != 0)
		{
			continue;
		}
		out->ids[out->count] = command->id;
		out->shown[out->count] = true;
		widths[out->count] = commands_width(c, d, command);
		total += widths[out->count] + (out->count != 0 ? gap : 0.0f);
		out->count += 1;
	}
	if (total > b.width && out->count != 0)
	{
		float shown_width = 0.0f;
		uint32_t visible = out->count;
		for (uint32_t i = 0; i < out->count; ++i)
		{
			shown_width += widths[i];
		}
		total = shown_width + (float)visible * gap + more;
		for (uint32_t pass = 0; pass < 2 && total > b.width; ++pass)
		{
			for (uint32_t k = out->count; k > 0 && total > b.width; --k)
			{
				const ui_command* command = ui_ctx_command(c, out->ids[k - 1]);
				bool first = command != NULL && (command->flags & UI_COMMAND_OVERFLOW) != 0;
				if (!out->shown[k - 1] || (pass == 0 && !first))
				{
					continue;
				}
				out->shown[k - 1] = false;
				shown_width -= widths[k - 1];
				visible -= 1u;
				hidden = true;
				total = shown_width + (float)visible * gap + more;
			}
		}
		if (!hidden)
		{
			total = shown_width + (visible > 1u ? (float)(visible - 1u) * gap : 0.0f);
		}
	}
	x = b.x;
	if (justify == (uint32_t)UI_JUSTIFY_CENTRE)
	{
		x = b.x + ui_maxf(0.0f, (b.width - total) * 0.5f);
	}
	else if (justify == (uint32_t)UI_JUSTIFY_END)
	{
		x = b.x + ui_maxf(0.0f, b.width - total);
	}
	for (uint32_t i = 0; i < out->count; ++i)
	{
		out->rects[i] = ui_rectf(0.0f, 0.0f, 0.0f, 0.0f);
		if (!out->shown[i])
		{
			continue;
		}
		out->rects[i] = ui_rectf(x, b.y + (b.height - height) * 0.5f, widths[i], height);
		x += widths[i] + gap;
		out->shown_count += 1;
	}
	if (hidden)
	{
		out->more = ui_rectf(x, b.y + (b.height - height) * 0.5f, more, height);
	}
}

/* The command under a point, UI_CMD_MORE for More, or 0. */
static uint32_t commands_at(const commands_layout* lay, ld_pointf at)
{
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		if (lay->shown[i] && ld_rectf_contains(lay->rects[i], at))
		{
			return lay->ids[i];
		}
	}
	return lay->more.width > 0.0f && ld_rectf_contains(lay->more, at) ? (uint32_t)UI_CMD_MORE : 0u;
}

static bool commands_enabled(ui_ctx* c, uint32_t id)
{
	return !ui_ctx_disabled(c) && ui_ctx_command_enabled(c, id);
}

static const char* commands_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->group == 0)
	{
		return "a command bar names its command group in group";
	}
	if (d->style > UI_COMMANDS_TEXT)
	{
		return "a command bar's style is UI_COMMANDS_ICONS or UI_COMMANDS_TEXT";
	}
	return NULL;
}

static void commands_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_commands_state* s = (ui_commands_state*)state;
	(void)d;
	s->hot = 0;
	s->pressed = 0;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void commands_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	commands_layout lay;
	float total = 0.0f;
	(void)state;
	commands_lay(c, d, ui_rectf(0.0f, 0.0f, INFINITY, (float)c->theme->metrics.control), &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		total += lay.rects[i].width + (i != 0 ? commands_gap(c) : 0.0f);
	}
	if (isfinite(avail.width) && avail.width < total)
	{
		total = ui_maxf(avail.width, (float)c->theme->metrics.control);
	}
	*out = ui_sizef(total, (float)c->theme->metrics.control);
}

static void commands_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_ctx* c = ui_layout_base(l);
	ui_commands_state* s = (ui_commands_state*)state;
	commands_layout lay;
	commands_lay(c, d, bounds, &lay);
	s->shown = lay.shown_count;
}

static void commands_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_metrics* m = &t->metrics;
	ui_commands_state* s = (ui_commands_state*)state;
	commands_layout lay;
	commands_lay(c, d, s->control.bounds, &lay);
	s->shown = lay.shown_count;
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		uint32_t id = lay.ids[i];
		const ui_command* command = ui_ctx_command(c, id);
		ld_rectf r = lay.rects[i];
		uint8_t storage[NAV_LABEL];
		dd_string text;
		bool enabled;
		bool hot;
		bool pressed;
		bool checked;
		bool highlight;
		ui_color ground = 0;
		ui_color ink;
		float x;
		if (!lay.shown[i] || command == NULL)
		{
			continue;
		}
		enabled = commands_enabled(c, id);
		hot = enabled && ui_ctx_hot(c) && s->hot == id;
		pressed = hot && s->pressed == id;
		checked = (ui_ctx_command_state(c, id) & UI_COMMAND_CHECKED) != 0;
		highlight = enabled && (command->flags & UI_COMMAND_HIGHLIGHT) != 0;
		ink = enabled ? t->text : t->text_disabled;
		if (highlight)
		{
			ground = hot ? t->accent_hover : t->accent;
			ink = t->accent_text;
		}
		else if (pressed || checked)
		{
			ground = t->button_pressed;
		}
		else if (hot)
		{
			ground = t->button_hover;
		}
		ink = ui_button_ink(c, ground, ink, !enabled);
		ui_paint_part(p, id, r);
		ui_paint_round(p, r, (float)m->radius, ground);
		if (checked && !highlight)
		{
			ui_paint_round(p, ui_rectf(r.x + r.width * 0.3f, r.y + r.height - 3.0f, r.width * 0.4f, 2.0f), 1.0f,
			               t->accent);
		}
		text = commands_text_shown(d, command) ? commands_label(c, id, dd_slice_u8_make(storage, sizeof storage))
		                                       : ui_ctrl_empty();
		if (text.len == 0)
		{
			ui_paint_icon(p, r, command->icon, UI_FACE_ICONS, ink);
		}
		else
		{
			x = r.x + (float)m->pad_x;
			if (command->icon != 0)
			{
				ui_paint_icon(p, ui_rectf(x, r.y, (float)m->icon, r.height), command->icon, UI_FACE_ICONS, ink);
				x += (float)m->icon + (float)m->gap;
			}
			(void)ui_ctrl_paint_line_text(p, ui_rectf(x, r.y, ui_maxf(0.0f, r.x + r.width - x), r.height), text, ink,
			                              UI_JUSTIFY_START);
		}
		if (s->focus == id)
		{
			ui_paint_focus_ring(p, r, (float)m->radius);
		}
	}
	if (lay.more.width > 0.0f)
	{
		nav_more(p, lay.more, ui_popup_is_open(c), ui_ctx_hot(c) && s->hot == UI_CMD_MORE && !ui_ctx_disabled(c),
		         s->focus == UI_CMD_MORE);
	}
}

/* Lists the commands under More, below it: each runs from its row. */
static void commands_more(ui_input_ctx* ic, const ui_def* d, ui_commands_state* s, const commands_layout* lay)
{
	ui_ctx* c = ui_input_base(ic);
	(void)d;
	if (ui_popup_is_open(c))
	{
		ui_popup_close(c);
		ui_ctx_dirty(c);
		return;
	}
	if (lay->more.width <= 0.0f || ui_popup_list(ic, lay->more, 0) != DD_OK)
	{
		return;
	}
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		const ui_command* command = ui_ctx_command(c, lay->ids[i]);
		uint8_t text[NAV_LABEL];
		uint8_t keys[64];
		uint8_t st;
		ui_choice choice;
		if (lay->shown[i] || command == NULL)
		{
			continue;
		}
		st = ui_ctx_command_state(c, command->id);
		memset(&choice, 0, sizeof choice);
		choice.text = commands_label(c, command->id, dd_slice_u8_make(text, sizeof text));
		choice.detail = ui_command_keys_text(command, dd_slice_u8_make(keys, sizeof keys));
		choice.command = command->id;
		choice.icon = command->icon;
		if ((st & UI_COMMAND_CHECKED) != 0)
		{
			choice.flags |= UI_CHOICE_CHECKED;
		}
		if ((command->flags & UI_COMMAND_RADIO) == UI_COMMAND_RADIO)
		{
			choice.flags |= UI_CHOICE_RADIO;
		}
		if (!commands_enabled(c, command->id))
		{
			choice.flags |= UI_CHOICE_DISABLED;
		}
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	s->pressed = 0;
	ui_ctx_dirty(c);
}

/* The shown command, or More, step places along the bar from the one with the ring; 0 for none. */
static uint32_t commands_step(const commands_layout* lay, uint32_t from, int32_t step)
{
	uint32_t order[COMMANDS_MAX + 1];
	uint32_t n = 0;
	uint32_t at = 0;
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		if (lay->shown[i])
		{
			order[n] = lay->ids[i];
			n += 1;
		}
	}
	if (lay->more.width > 0.0f)
	{
		order[n] = UI_CMD_MORE;
		n += 1;
	}
	if (n == 0)
	{
		return 0;
	}
	while (at < n && order[at] != from)
	{
		at += 1;
	}
	if (at >= n)
	{
		return step < 0 ? order[n - 1] : order[0];
	}
	if (step == 0)
	{
		return order[at];
	}
	return step < 0 ? order[at == 0 ? n - 1 : at - 1] : order[at + 1 >= n ? 0 : at + 1];
}

/* A key while the bar has the keyboard: Left and Right move its ring, Home and End to its ends, Enter and Space run
   the command it is on, or open More. */
static bool commands_key(ui_input_ctx* ic, const ui_def* d, ui_commands_state* s, const commands_layout* lay,
                         const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t at;
	if (!ui_key_plain(in))
	{
		return false;
	}
	if (in->key == UI_KEY_LEFT || in->key == UI_KEY_RIGHT || in->key == UI_KEY_HOME || in->key == UI_KEY_END)
	{
		if (in->key == UI_KEY_HOME || in->key == UI_KEY_END)
		{
			s->focus = commands_step(lay, 0, in->key == UI_KEY_HOME ? 1 : -1);
		}
		else
		{
			s->focus = commands_step(lay, s->focus, in->key == UI_KEY_LEFT ? -1 : 1);
		}
		ui_ctx_dirty(c);
		return true;
	}
	if (in->key != UI_KEY_ENTER && in->key != UI_KEY_SPACE)
	{
		return false;
	}
	at = commands_step(lay, s->focus, 0);
	if ((in->mods & UI_MOD_REPEAT) != 0 || at == 0)
	{
		return true;
	}
	if (at == UI_CMD_MORE)
	{
		commands_more(ic, d, s, lay);
	}
	else if (commands_enabled(c, at))
	{
		ui_emit_command(ic, at, 0);
	}
	return true;
}

static bool commands_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_commands_state* s = (ui_commands_state*)state;
	commands_layout lay;
	uint32_t at;
	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		s->pressed = 0;
		ui_ctx_dirty(c);
		return true;
	}
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	commands_lay(c, d, s->control.bounds, &lay);
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value != 0 && commands_step(&lay, s->focus, 0) != s->focus)
		{
			s->focus = commands_step(&lay, 0, 1);
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_MOVE:
		at = commands_at(&lay, in->at);
		if (at != s->hot)
		{
			s->hot = at;
			ui_ctx_dirty(c);
		}
		return s->pressed != 0;
	case UI_IN_POINTER_DOWN:
		at = commands_at(&lay, in->at);
		if (in->button != UI_POINTER_LEFT || at == 0)
		{
			return false;
		}
		if (at == UI_CMD_MORE)
		{
			commands_more(ic, d, s, &lay);
			return true;
		}
		/* More's list, open as another command is pressed, closes. */
		ui_popup_close(c);
		if (!commands_enabled(c, at))
		{
			return true;
		}
		s->pressed = at;
		s->hot = at;
		ui_input_capture(ic);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_UP:
	{
		uint32_t pressed = s->pressed;
		if (in->button != UI_POINTER_LEFT || pressed == 0)
		{
			return false;
		}
		s->pressed = 0;
		ui_input_release(ic);
		ui_ctx_dirty(c);
		if (commands_at(&lay, in->at) == pressed && commands_enabled(c, pressed))
		{
			ui_emit_command(ic, pressed, 0);
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		s->pressed = 0;
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN: return commands_key(ic, d, s, &lay, in);
	default: return false;
	}
}

static void commands_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                           const ui_choice* choice)
{
	ui_commands_state* s = (ui_commands_state*)state;
	(void)d;
	(void)news;
	(void)row;
	(void)choice;
	s->pressed = 0;
	ui_ctx_dirty(ui_input_base(ic));
}

static void commands_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_commands_state* s = (const ui_commands_state*)state;
	commands_layout lay;
	(void)node;
	commands_lay(c, d, s->control.bounds, &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		const ui_command* command = ui_ctx_command(c, lay.ids[i]);
		uint8_t text[NAV_LABEL];
		uint8_t keys[64];
		uint8_t st;
		ui_snapshot_entry entry;
		if (command == NULL)
		{
			continue;
		}
		st = ui_ctx_command_state(c, command->id);
		memset(&entry, 0, sizeof entry);
		entry.key = command->id;
		entry.command = command->id;
		entry.role = (command->flags & UI_COMMAND_CHECKABLE) != 0 ? UI_ROLE_TOGGLE_BUTTON : UI_ROLE_BUTTON;
		entry.name = commands_label(c, command->id, dd_slice_u8_make(text, sizeof text));
		entry.hint = ui_command_keys_text(command, dd_slice_u8_make(keys, sizeof keys));
		entry.bounds = lay.shown[i] ? lay.rects[i] : lay.more;
		entry.actions = UI_CAN_PRESS;
		entry.state = UI_STATE_FOCUSABLE;
		if (!lay.shown[i])
		{
			entry.state |= UI_STATE_OFFSCREEN;
		}
		if (!commands_enabled(c, command->id))
		{
			entry.state |= UI_STATE_DISABLED;
		}
		if ((command->flags & UI_COMMAND_CHECKABLE) != 0)
		{
			entry.state |= UI_STATE_CHECKABLE;
		}
		if ((st & UI_COMMAND_CHECKED) != 0)
		{
			entry.state |= UI_STATE_CHECKED;
			entry.value = 1.0;
		}
		(void)ui_snapshot_add(sc, &entry);
	}
}

static dd_status commands_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_commands_state* s = (ui_commands_state*)state;
	commands_layout lay;
	uint32_t id;
	commands_lay(c, d, s->control.bounds, &lay);
	if (action->kind == UI_DO_EXPAND || action->kind == UI_DO_COLLAPSE)
	{
		if (lay.more.width <= 0.0f)
		{
			return DD_UNSUPPORTED;
		}
		if (ui_popup_is_open(c) != (action->kind == UI_DO_EXPAND))
		{
			commands_more(ic, d, s, &lay);
		}
		return DD_OK;
	}
	if (action->kind != UI_DO_PRESS)
	{
		return DD_UNSUPPORTED;
	}
	id = action->command != 0 ? action->command : (action->key <= UINT32_MAX ? (uint32_t)action->key : 0u);
	if (id == UI_CMD_MORE)
	{
		commands_more(ic, d, s, &lay);
		return DD_OK;
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		if (lay.ids[i] == id && id != 0)
		{
			if (!commands_enabled(c, id))
			{
				return DD_ACCESS_DENIED;
			}
			ui_emit_command(ic, id, 0);
			return DD_OK;
		}
	}
	return DD_NOT_FOUND;
}

static void commands_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_popup_close(c);
}

static const ui_kind_ops commands_ops = {
	.kind = UI_COMMANDS,
	.state_size = sizeof(ui_commands_state),
	.state_align = _Alignof(ui_commands_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_TOOLBAR,
	.check = commands_check,
	.init = commands_update,
	.update = commands_update,
	.measure = commands_measure,
	.arrange = commands_arrange,
	.paint = commands_paint,
	.input = commands_input,
	.popup = commands_popup,
	.snapshot = commands_snapshot,
	.act = commands_act,
	.close = commands_close,
};

const ui_kind_ops* ui_ops_commands(void)
{
	return &commands_ops;
}

/* ---- UI_MENU_BAR -------------------------------------------------------------------------------------------- */

/* Where a menu bar's titles lie: its menu's submenus, in order. */
typedef struct bar_layout
{
	uint32_t count;
	uint32_t shown;
	uint32_t menus[MENU_BAR_MAX + 1];
	ld_rectf rects[MENU_BAR_MAX + 1];
} bar_layout;

static const ui_menu* bar_menu(const ui_ctx* c, const ui_def* d)
{
	uint32_t id = d->group != 0 ? d->group : (c->tables != NULL ? c->tables->menu_bar : 0u);
	return id != 0 ? ui_ctx_menu(c, id) : NULL;
}

/* A title's words: its entry's, else its menu's. */
static dd_string bar_words(const ui_ctx* c, const ui_menu_entry* entry)
{
	const ui_menu* sub;
	if (entry->label != 0)
	{
		return ui_ctx_string(c, entry->label);
	}
	if (entry->text.len != 0)
	{
		return entry->text;
	}
	sub = ui_ctx_menu(c, entry->menu);
	if (sub == NULL)
	{
		return ui_ctrl_empty();
	}
	return sub->label != 0 ? ui_ctx_string(c, sub->label) : sub->text;
}

/* Title i read for its mnemonic, into storage: its key the first letter where none is marked. */
static ui_mnemonic bar_title(const ui_ctx* c, const ui_def* d, uint32_t i, dd_slice_u8 storage)
{
	const ui_menu* bar = bar_menu(c, d);
	ui_mnemonic m;
	uint32_t n = 0;
	memset(&m, 0, sizeof m);
	for (uint32_t k = 0; bar != NULL && k < bar->entry_count; ++k)
	{
		const ui_menu_entry* entry = &bar->entries[k];
		if (entry->kind != UI_MENU_SUBMENU)
		{
			continue;
		}
		if (n == i)
		{
			m = ui_mnemonic_parse(bar_words(c, entry), storage);
			if (m.key == 0 && m.text.len != 0)
			{
				uint8_t first = m.text.p[0];
				m.key = first >= 'a' && first <= 'z' ? (uint16_t)(first - 'a' + 'A') : (uint16_t)first;
				m.offset = UINT32_MAX;
			}
			return m;
		}
		n += 1;
	}
	return m;
}

static void bar_lay(ui_ctx* c, const ui_def* d, ld_rectf b, bar_layout* out)
{
	const ui_menu* bar = bar_menu(c, d);
	float pad = (float)c->theme->metrics.pad_x * 0.8f;
	float x = b.x;
	out->count = 0;
	for (uint32_t k = 0; bar != NULL && k < bar->entry_count && out->count < MENU_BAR_MAX; ++k)
	{
		const ui_menu_entry* entry = &bar->entries[k];
		uint8_t storage[NAV_LABEL];
		float w;
		if (entry->kind != UI_MENU_SUBMENU)
		{
			continue;
		}
		w = 2.0f * pad +
		    ui_ctrl_text_width(c,
		                       ui_mnemonic_parse(bar_words(c, entry), dd_slice_u8_make(storage, sizeof storage)).text);
		out->menus[out->count] = entry->menu;
		out->rects[out->count] = ui_rectf(x, b.y, w, b.height);
		out->count += 1;
		x += w;
	}
	out->shown = out->count;
	if (bar != NULL && x > b.x + b.width)
	{
		const float more = ui_minf(b.width, (float)c->theme->metrics.control);
		while (out->shown > 0 && x + more > b.x + b.width)
		{
			x = out->rects[--out->shown].x;
		}
		/* Keep the original indices for Alt+letter and agent actions, anchored at More. */
		for (uint32_t i = out->shown; i <= out->count; ++i)
		{
			out->rects[i] = ui_rectf(x, b.y, more, b.height);
		}
		out->menus[out->count] = bar->id;
	}
}

static uint32_t bar_at(const bar_layout* lay, ld_pointf at)
{
	for (uint32_t i = 0; i < lay->shown; ++i)
	{
		if (ld_rectf_contains(lay->rects[i], at))
		{
			return i + 1;
		}
	}
	return lay->shown < lay->count && ld_rectf_contains(lay->rects[lay->count], at) ? lay->count + 1 : 0;
}

/* The title whose mnemonic is key + 1, or 0. */
static uint32_t bar_mnemonic(const ui_ctx* c, const ui_def* d, const bar_layout* lay, uint16_t key)
{
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		uint8_t storage[NAV_LABEL];
		if (bar_title(c, d, i, dd_slice_u8_make(storage, sizeof storage)).key == key)
		{
			return i + 1;
		}
	}
	return 0;
}

static void bar_leave(ui_ctx* c, ui_menu_bar_state* s)
{
	s->keyboard = 0;
	s->mnemonics = 0;
	s->alt = 0;
	if (s->open == 0)
	{
		s->hot = 0;
	}
	ui_ctx_dirty(c);
}

/* Opens title i's menu below it, closing the one open. */
static void bar_open(ui_input_ctx* ic, ui_menu_bar_state* s, const bar_layout* lay, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	if (i > lay->count || (i == lay->count && lay->shown == lay->count) || s->open == i + 1)
	{
		return;
	}
	ui_popup_close(c);
	s->open = 0;
	s->hot = i + 1;
	if (ui_popup_menu(ic, lay->menus[i], lay->rects[i], 0) == DD_OK)
	{
		s->open = i + 1;
	}
	ui_ctx_dirty(c);
}

static void bar_shut(ui_ctx* c, ui_menu_bar_state* s)
{
	ui_popup_close(c);
	s->open = 0;
	ui_ctx_dirty(c);
}

/* Menu mode, from Alt or F10: the keyboard on the first title, its letters underlined. */
static void bar_enter(ui_input_ctx* ic, ui_menu_bar_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	s->keyboard = 1;
	s->mnemonics = 1;
	if (s->hot == 0)
	{
		s->hot = 1;
	}
	ui_input_focus(ic);
	ui_ctx_dirty(c);
}

static void bar_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	bar_layout lay;
	float width = 0.0f;
	(void)state;
	(void)avail;
	bar_lay(c, d, ui_rectf(0.0f, 0.0f, INFINITY, (float)c->theme->metrics.control), &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		width += lay.rects[i].width;
	}
	*out = ui_sizef(width, (float)c->theme->metrics.control);
}

static void bar_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void bar_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_menu_bar_state* s = (const ui_menu_bar_state*)state;
	bool disabled = ui_ctx_disabled(c);
	bar_layout lay;
	bar_lay(c, d, s->control.bounds, &lay);
	if (lay.shown < lay.count)
	{
		const bool hot = !disabled && s->hot > lay.shown && (ui_ctx_hot(c) || s->keyboard != 0);
		nav_more(p, lay.rects[lay.count], s->open > lay.shown, hot, s->keyboard != 0 && hot);
	}
	for (uint32_t i = 0; i < lay.shown; ++i)
	{
		uint8_t storage[NAV_LABEL];
		ui_mnemonic m = bar_title(c, d, i, dd_slice_u8_make(storage, sizeof storage));
		ld_rectf r = lay.rects[i];
		bool open = s->open == i + 1;
		bool hot = !disabled && s->hot == i + 1 && (ui_ctx_hot(c) || s->keyboard != 0);
		ui_color ink = disabled ? t->text_disabled : t->text;
		const draw_text_layout* layout;
		ui_paint_part(p, (uint64_t)i + 1, r);
		if (open || hot)
		{
			ui_paint_round(p, ui_rectf_inset(r, 2.0f), (float)t->metrics.radius,
			               open ? t->button_pressed : t->button_hover);
		}
		layout = ui_ctrl_paint_line_text(p, r, m.text, ink, UI_JUSTIFY_CENTRE);
		if (s->mnemonics != 0 && m.offset != UINT32_MAX)
		{
			float line = ui_text_line_height(c, UI_FACE_BODY);
			nav_mnemonic_line(p, layout, ui_rectf(r.x, r.y + (r.height - line) * 0.5f, r.width, line), m, ink);
		}
		if (s->keyboard != 0 && hot)
		{
			ui_paint_focus_ring(p, ui_rectf_inset(r, 2.0f), (float)t->metrics.radius);
		}
	}
}

/* A key for the bar: Alt held and let go alone and F10 put it in menu mode and take it out; Alt and a title's letter
   open its menu; in menu mode, or with a menu open, Left and Right move along it, Down, Enter and Space open, Escape
   closes and leaves, and a letter opens its title. */
static bool bar_key(ui_input_ctx* ic, const ui_def* d, ui_menu_bar_state* s, const bar_layout* lay, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	bool alt = (in->mods & UI_MOD_ALT) != 0 && (in->mods & (UI_MOD_CTRL | UI_MOD_META)) == 0;
	uint32_t at;
	if (in->key == UI_KEY_ALT)
	{
		s->alt = (in->mods & UI_MOD_REPEAT) != 0 ? s->alt : 1;
		return true;
	}
	s->alt = 0;
	if (lay->count == 0)
	{
		return false;
	}
	if (in->key == UI_KEY_F1 + 9 && (in->mods & UI_MOD_MASK) == 0)
	{
		if (s->keyboard != 0)
		{
			bar_shut(c, s);
			bar_leave(c, s);
		}
		else
		{
			bar_enter(ic, s);
		}
		return true;
	}
	if (alt && in->key != 0)
	{
		at = bar_mnemonic(c, d, lay, in->key);
		if (at == 0)
		{
			return false;
		}
		bar_enter(ic, s);
		bar_open(ic, s, lay, at - 1);
		return true;
	}
	if ((s->keyboard == 0 && s->open == 0) || !ui_key_plain(in))
	{
		return false;
	}
	if (in->key == UI_KEY_LEFT || in->key == UI_KEY_RIGHT)
	{
		const uint32_t last = lay->shown < lay->count ? lay->shown : lay->count - 1;
		const uint32_t from = s->hot > last ? last : (s->hot == 0 ? 0 : s->hot - 1);
		uint32_t to = in->key == UI_KEY_LEFT ? (from == 0 ? last : from - 1) : (from == last ? 0 : from + 1);
		if (to == lay->shown)
		{
			to = lay->count;
		}
		s->hot = to + 1;
		if (s->open != 0)
		{
			bar_open(ic, s, lay, to);
		}
		ui_ctx_dirty(c);
		return true;
	}
	if (in->key == UI_KEY_DOWN || in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE)
	{
		if (s->open == 0)
		{
			const uint32_t at_title = s->hot != 0 && s->hot <= lay->count ? s->hot - 1 : 0;
			bar_open(ic, s, lay, s->hot > lay->shown && lay->shown < lay->count ? lay->count : at_title);
		}
		return true;
	}
	if (in->key == UI_KEY_ESCAPE)
	{
		if (s->open != 0)
		{
			bar_shut(c, s);
		}
		else
		{
			bar_leave(c, s);
		}
		return true;
	}
	at = s->keyboard != 0 ? bar_mnemonic(c, d, lay, in->key) : 0;
	if (at == 0)
	{
		return s->keyboard != 0;
	}
	bar_open(ic, s, lay, at - 1);
	return true;
}

static bool bar_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_menu_bar_state* s = (ui_menu_bar_state*)state;
	bar_layout lay;
	uint32_t at;
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	bar_lay(c, d, s->control.bounds, &lay);
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			bar_leave(c, s);
		}
		return true;
	case UI_IN_POINTER_MOVE:
		at = bar_at(&lay, in->at);
		if (at != s->hot)
		{
			if (at != 0)
			{
				s->hot = at;
				ui_ctx_dirty(c);
				if (s->open != 0 && at != s->open)
				{
					bar_open(ic, s, &lay, at - 1);
				}
			}
			else if (s->keyboard == 0 && s->open == 0)
			{
				s->hot = 0;
				ui_ctx_dirty(c);
			}
		}
		return at != 0;
	case UI_IN_POINTER_DOWN:
		at = bar_at(&lay, in->at);
		if (in->button != UI_POINTER_LEFT || at == 0)
		{
			return false;
		}
		if (s->open == at)
		{
			bar_shut(c, s);
		}
		else
		{
			bar_open(ic, s, &lay, at - 1);
		}
		return true;
	case UI_IN_KEY_UP:
		if (in->key == UI_KEY_ALT && s->alt != 0)
		{
			s->alt = 0;
			if (s->keyboard != 0)
			{
				bar_shut(c, s);
				bar_leave(c, s);
			}
			else if (lay.count != 0)
			{
				bar_enter(ic, s);
			}
			return true;
		}
		return false;
	case UI_IN_KEY_DOWN: return bar_key(ic, d, s, &lay, in);
	default: return false;
	}
}

static void bar_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                      const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_menu_bar_state* s = (ui_menu_bar_state*)state;
	(void)d;
	(void)row;
	(void)choice;
	if (news == UI_POPUP_HOT)
	{
		return;
	}
	s->open = 0;
	if (news == UI_POPUP_CHOSEN)
	{
		bar_leave(c, s);
		s->hot = 0;
	}
	ui_ctx_dirty(c);
}

static void bar_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_menu_bar_state* s = (const ui_menu_bar_state*)state;
	bar_layout lay;
	(void)node;
	bar_lay(c, d, s->control.bounds, &lay);
	if (lay.shown < lay.count)
	{
		ui_snapshot_entry more = {.role = UI_ROLE_MENU_ITEM,
		                          .name = DD_STR("More"),
		                          .key = lay.menus[lay.count],
		                          .bounds = lay.rects[lay.count],
		                          .state = UI_STATE_EXPANDABLE,
		                          .actions = UI_CAN_EXPAND | UI_CAN_COLLAPSE | UI_CAN_PRESS};
		if (s->open > lay.shown)
		{
			more.state |= UI_STATE_EXPANDED;
		}
		(void)ui_snapshot_add(sc, &more);
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		uint8_t storage[NAV_LABEL];
		ui_snapshot_entry entry;
		memset(&entry, 0, sizeof entry);
		entry.key = lay.menus[i];
		entry.role = UI_ROLE_MENU_ITEM;
		entry.name = bar_title(c, d, i, dd_slice_u8_make(storage, sizeof storage)).text;
		entry.bounds = lay.rects[i];
		entry.state = UI_STATE_EXPANDABLE;
		if (i >= lay.shown)
		{
			entry.state |= UI_STATE_OFFSCREEN;
		}
		entry.actions = UI_CAN_EXPAND | UI_CAN_COLLAPSE | UI_CAN_PRESS;
		if (s->open == i + 1)
		{
			entry.state |= UI_STATE_EXPANDED;
		}
		(void)ui_snapshot_add(sc, &entry);
	}
}

static dd_status bar_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_menu_bar_state* s = (ui_menu_bar_state*)state;
	bar_layout lay;
	bar_lay(c, d, s->control.bounds, &lay);
	if (action->kind == UI_DO_COLLAPSE)
	{
		bar_shut(c, s);
		return DD_OK;
	}
	if (action->kind != UI_DO_PRESS && action->kind != UI_DO_EXPAND)
	{
		return DD_UNSUPPORTED;
	}
	if (lay.shown < lay.count && action->key == lay.menus[lay.count])
	{
		bar_open(ic, s, &lay, lay.count);
		return DD_OK;
	}
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		if (action->key != 0 ? lay.menus[i] == action->key : (double)i == action->number)
		{
			bar_open(ic, s, &lay, i);
			return DD_OK;
		}
	}
	return DD_NOT_FOUND;
}

static void bar_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_popup_close(c);
}

static const ui_kind_ops menu_bar_ops = {
	.kind = UI_MENU_BAR,
	.state_size = sizeof(ui_menu_bar_state),
	.state_align = _Alignof(ui_menu_bar_state),
	.flags = UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_MENU_BAR,
	.init = bar_update,
	.update = bar_update,
	.measure = bar_measure,
	.paint = bar_paint,
	.input = bar_input,
	.popup = bar_popup,
	.snapshot = bar_snapshot,
	.act = bar_act,
	.close = bar_close,
};

const ui_kind_ops* ui_ops_menu_bar(void)
{
	return &menu_bar_ops;
}

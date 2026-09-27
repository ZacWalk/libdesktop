// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: popups - surfaces of the window, each a native window the host makes, each showing a view: menus and their
// submenus, a control's list, tooltips, all three views of ui's own showing a UI_MENU or two labels; and bubbles and
// dialogs, the application's views. Their placement within the monitor's work area, their news to the control that
// opened them, and their closing, which waits for the operation in hand to finish.

#include "core.h"

#include <stddef.h>

enum
{
	POPUP_MENU_ID = 1,
	POPUP_HEADING_ID = 1,
	POPUP_DETAIL_ID = 2,
	POPUP_PICTURE_ID = 3
};

/* A menu's or a list's view: one UI_MENU filling it. */
static const ui_def menu_defs[1] = {
	{.kind = UI_MENU, .id = POPUP_MENU_ID, .state = (uint32_t)offsetof(ui_builtin, as.list.menu)},
};

/* A tooltip's heading, optional picture and detail. */
static const ui_def tip_defs[] = {
	{.kind = UI_COLUMN,
     .children = 3,
     .pad = 10,
     .pad_x = 2,
     .flags = UI_CLIP,
     .gap = 2,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.box)},
	{.kind = UI_LABEL,
     .id = POPUP_HEADING_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.heading),
     .buffer = (uint32_t)offsetof(ui_builtin, as.tip.heading_text),
     .capacity = UI_BUILTIN_TEXT,
     .flags = UI_WRAP},
	{.kind = UI_PICTURE,
     .id = POPUP_PICTURE_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.picture),
     .max_width = 160,
     .max_height = 160,
     .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = POPUP_DETAIL_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.detail),
     .buffer = (uint32_t)offsetof(ui_builtin, as.tip.detail_text),
     .capacity = UI_BUILTIN_DETAIL,
     .style = UI_TEXT_SMALL,
     .flags = UI_WRAP},
};

/* Reserve the same frame before and after the asynchronous seek completes. */
static const ui_def timeline_tip_defs[] = {
	{.kind = UI_COLUMN,
     .children = 3,
     .pad = 2,
     .flags = UI_CLIP,
     .gap = 2,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.box)},
	{.kind = UI_LABEL,
     .id = POPUP_HEADING_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.heading),
     .buffer = (uint32_t)offsetof(ui_builtin, as.tip.heading_text),
     .capacity = UI_BUILTIN_TEXT,
     .align = UI_JUSTIFY_CENTRE},
	{.kind = UI_PICTURE,
     .id = POPUP_PICTURE_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.picture),
     .width = 160,
     .height = 90,
     .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = POPUP_DETAIL_ID,
     .state = (uint32_t)offsetof(ui_builtin, as.tip.detail),
     .buffer = (uint32_t)offsetof(ui_builtin, as.tip.detail_text),
     .capacity = UI_BUILTIN_DETAIL,
     .style = UI_TEXT_SMALL,
     .flags = UI_WRAP},
};

bool ui_is_tooltip_detail(const ui_def* d)
{
	return d == &tip_defs[3];
}

/* Copies s, cut at a character's boundary, with a zero after it. */
static void copy_text(dd_slice_u8 to, dd_string s)
{
	size_t n;
	LD_CHECK(to.len != 0);
	n = s.len < to.len - 1 ? s.len : to.len - 1;
	while (n > 0 && n < s.len && (s.p[n] & 0xC0u) == 0x80u)
	{
		n -= 1;
	}
	if (n != 0)
	{
		memcpy(to.p, s.p, n);
	}
	to.p[n] = 0;
}
/* A custom popup's view: a box filling it, whose content its owner's kind draws. */
static const ui_def custom_defs[1] = {
	{.kind = UI_COLUMN, .state = (uint32_t)offsetof(ui_builtin, as.tip.box)},
};

/* ---- The popups ----------------------------------------------------------------------------------------------- */

ui_popup_rt* ui_core_popup(const ui_window* w, uint32_t n)
{
	if (n == 0 || n > w->config.popups || w->popups[n - 1].used == 0)
	{
		return NULL;
	}
	return &w->popups[n - 1];
}

static ui_popup_rt* popup_new(ui_window* w, uint32_t kind)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used == 0)
		{
			uint32_t number = p->number;
			memset(p, 0, sizeof *p);
			p->number = number;
			p->used = 1;
			p->kind = kind;
			w->order += 1;
			p->order = w->order;
			p->owner_row = UINT32_MAX;
			return p;
		}
	}
	return NULL;
}

/* The popup a chain of submenus began with. */
static ui_popup_rt* chain_root(const ui_window* w, ui_popup_rt* p)
{
	uint32_t guard;
	for (guard = 0; p->parent != 0 && guard < 16; ++guard)
	{
		ui_popup_rt* parent = ui_core_popup(w, p->parent);
		if (parent == NULL)
		{
			break;
		}
		p = parent;
	}
	return p;
}

/* Whether a view is a popup's of ui's own that is closing. */
static bool view_closing(const ui_view* view)
{
	const ui_popup_rt* p;
	if (view->fn != ui_core_popup_fn)
	{
		return false;
	}
	p = (const ui_popup_rt*)view->app;
	return p == NULL || p->closing != 0 || p->used == 0;
}

/* Tells the control that opened a popup what came of it. What an agent chose stays the agent's, so what follows is held
   to its tiers; any other choice has no via. */
static void owner_news(ui_window* w, ui_view* view, uint32_t row, uint32_t element, uint32_t news, uint32_t index,
                       const ui_choice* choice, uint16_t via)
{
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	uint8_t* base;
	void* state;
	ui_input_ctx ic;
	if (view == NULL || view->window != w || row >= view->count || view_closing(view))
	{
		return;
	}
	d = &view->def[row];
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	base = ui_core_base_of(view, row, element);
	state = ui_core_state(base, d);
	if (ops == NULL || ops->popup == NULL || state == NULL)
	{
		return;
	}
	ui_core_input_ctx(w, view, row, ui_core_block_at(view, base), element,
	                  via == (uint16_t)UI_VIA_AGENT ? via : (uint16_t)UI_VIA_NONE, &ic);
	ops->popup(&ic, d, state, news, index, choice);
}

static void owner_open(ui_window* w, const ui_popup_rt* p, bool open)
{
	ui_view* view = p->owner_view;
	ui_control* c;
	if (view == NULL || view->window != w || p->owner_row >= view->count)
	{
		return;
	}
	c = ui_core_control(ui_core_base_of(view, p->owner_row, p->owner_element), &view->def[p->owner_row]);
	if (c != NULL)
	{
		if (open)
		{
			c->live |= (uint16_t)UI_OPEN;
		}
		else
		{
			c->live &= (uint16_t)~UI_OPEN;
		}
		c->live |= (uint16_t)UI_DIRTY;
	}
	ui_core_dirty(w, view);
}

void ui_core_popup_close(ui_window* w, uint32_t n)
{
	ui_popup_rt* p = ui_core_popup(w, n);
	if (p == NULL || p->closing != 0)
	{
		return;
	}
	p->closing = 1;
	if (w->config.host->invalidate != NULL)
	{
		w->config.host->invalidate(w->config.host->ctx, w);
	}
}

void ui_core_popups_dismiss(ui_window* w)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->kind != (uint32_t)UI_POPUP_DIALOG)
		{
			ui_core_popup_close(w, p->number);
		}
	}
}

/* Whether a list or a menu opened since from the same control is up, as when a list is filled again. */
static bool reopened(const ui_window* w, const ui_popup_rt* p)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		const ui_popup_rt* q = &w->popups[i];
		if (q != p && q->used != 0 && q->closing == 0 && q->owner_view == p->owner_view &&
		    q->owner_row == p->owner_row && q->owner_element == p->owner_element &&
		    (q->kind == (uint32_t)UI_POPUP_MENU || q->kind == (uint32_t)UI_POPUP_LIST))
		{
			return true;
		}
	}
	return false;
}

/* Closes p now: its window, its view, the keyboard given back, and its owner told where nothing was chosen. */
static void finish(ui_window* w, ui_popup_rt* p)
{
	const ui_host* h = w->config.host;
	ui_view* view = p->view;
	ui_view* owner = p->owner_view;
	uint32_t owner_row = p->owner_row;
	uint32_t owner_element = p->owner_element;
	ui_view* prev = p->prev_focus;
	bool news = p->quiet == 0 && p->chosen == 0 &&
	            (p->kind == (uint32_t)UI_POPUP_MENU || p->kind == (uint32_t)UI_POPUP_LIST);
	uint32_t number = p->number;
	bool had_keyboard = view != NULL && w->focus == view;
	if (p->opened != 0 && h->popup_close != NULL)
	{
		h->popup_close(h->ctx, w, number);
	}
	if (w->tooltip == number)
	{
		w->tooltip = 0;
	}
	if (!reopened(w, p))
	{
		owner_open(w, p, false);
	}
	p->opened = 0;
	if (view == &p->builtin.view && view->window == w)
	{
		/* ui's own view lives in p: it leaves the window before p is cleared. */
		ui_core_hide_view(w, view);
	}
	memset(p, 0, sizeof *p);
	p->number = number;
	if (view != NULL && view->window == w)
	{
		ui_core_hide_view(w, view);
	}
	if (had_keyboard && w->focus == NULL && prev != NULL && prev->window == w)
	{
		ui_window_set_focus(w, prev);
	}
	if (news)
	{
		owner_news(w, owner, owner_row, owner_element, (uint32_t)UI_POPUP_DISMISSED, 0, NULL, (uint16_t)UI_VIA_NONE);
	}
}

void ui_core_popups_reap(ui_window* w)
{
	uint32_t round;
	for (round = 0; round < 64; ++round)
	{
		ui_popup_rt* last = NULL;
		uint32_t i;
		/* What was opened from a closing popup closes with it, and the latest goes first. */
		for (i = 0; i < w->config.popups; ++i)
		{
			ui_popup_rt* p = &w->popups[i];
			if (p->used != 0 && p->closing == 0 && p->parent != 0)
			{
				ui_popup_rt* parent = ui_core_popup(w, p->parent);
				if (parent == NULL || parent->closing != 0)
				{
					p->closing = 1;
					p->quiet = 1;
				}
			}
			if (p->used != 0 && p->closing == 0 && p->owner_view != NULL &&
			    (p->owner_view->window != w || view_closing(p->owner_view)))
			{
				p->closing = 1;
				p->quiet = 1;
			}
		}
		for (i = 0; i < w->config.popups; ++i)
		{
			ui_popup_rt* p = &w->popups[i];
			if (p->used != 0 && p->closing != 0 && (last == NULL || p->order > last->order))
			{
				last = p;
			}
		}
		if (last == NULL)
		{
			return;
		}
		finish(w, last);
	}
}

uint32_t ui_core_popup_top(const ui_window* w)
{
	uint32_t best = 0;
	uint32_t order = 0;
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		const ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && p->kind == (uint32_t)UI_POPUP_MENU && p->order > order)
		{
			best = p->number;
			order = p->order;
		}
	}
	return best;
}

bool ui_core_modal(const ui_window* w)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		const ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && (p->flags & UI_POPUP_MODAL) != 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- Placing ui's own popups ---------------------------------------------------------------------------------- */

static ld_rect work_area(ui_window* w)
{
	const ui_host* h = w->config.host;
	ld_rect r;
	if (h->work_area != NULL)
	{
		r = h->work_area(h->ctx, w);
		if (!ld_rect_is_empty(r))
		{
			return r;
		}
	}
	r.left = 0;
	r.top = 0;
	r.right = w->pixels.width;
	r.bottom = w->pixels.height;
	return r;
}

static int32_t ceil_px(float v)
{
	float c = ceilf(v - 0.01f);
	return c < 1.0f ? 1 : (c > 1.0e6f ? 1000000 : (int32_t)c);
}

/* A rectangle of view's dips in the window's client pixels. */
static ld_rect window_px(const ui_window* w, const ui_view* view, ld_rectf r)
{
	float s = view->scale > 0.0f ? view->scale : 1.0f;
	ld_rect o;
	int32_t dx = 0;
	int32_t dy = 0;
	if (view->surface != 0)
	{
		const ui_popup_rt* p = ui_core_popup(w, view->surface);
		if (p != NULL)
		{
			dx = p->bounds.left;
			dy = p->bounds.top;
		}
	}
	o.left = dx + (int32_t)floorf((view->bounds.x + r.x) * s + 0.5f);
	o.top = dy + (int32_t)floorf((view->bounds.y + r.y) * s + 0.5f);
	o.right = dx + (int32_t)floorf((view->bounds.x + r.x + r.width) * s + 0.5f);
	o.bottom = dy + (int32_t)floorf((view->bounds.y + r.y + r.height) * s + 0.5f);
	return o;
}

bool ui_core_popup_bubble(const ui_popup_rt* p)
{
	return p != NULL && (p->kind == UI_POPUP_BUBBLE || p->kind == UI_POPUP_TOOLTIP);
}

ld_rectf ui_core_popup_body(const ui_window* w, const ui_view* view)
{
	const ui_popup_rt* p = view->surface != 0 ? ui_core_popup(w, view->surface) : NULL;
	const ld_rectf area = ui_rectf(0.0f, 0.0f, view->bounds.width, view->bounds.height);
	const float pad = (float)(w->theme.metrics.shadow + w->theme.metrics.arrow);
	return ui_core_popup_bubble(p) ? ui_rectf_inset(area, pad) : area;
}

/* Where a popup of size pixels goes from its anchor: below it, else above; a submenu beside it; inside the work area. */
static ld_rect place_rect(ui_window* w, ui_popup_rt* p, int32_t pw, int32_t ph)
{
	ld_rect work = work_area(w);
	ld_rect a = p->anchor;
	ld_rect r;
	int32_t x;
	int32_t y;
	int32_t pad = (int32_t)floorf((float)w->theme.metrics.menu_pad * w->scale + 0.5f);
	const bool bubble = ui_core_popup_bubble(p);
	const int32_t shadow = bubble ? (int32_t)floorf((float)w->theme.metrics.shadow * w->scale + 0.5f) : 0;
	pw = pw < work.right - work.left ? pw : work.right - work.left;
	ph = ph < work.bottom - work.top ? ph : work.bottom - work.top;
	if (p->kind == (uint32_t)UI_POPUP_LIST)
	{
		/* A long list scrolls in the larger room beside its control: it never covers what is typed. */
		const int32_t below = work.bottom - a.bottom;
		const int32_t over = a.top - work.top;
		const int32_t room = below > over ? below : over;
		ph = room > 0 && ph > room ? room : ph;
	}
	if (p->parent != 0 || p->tooltip_beside)
	{
		x = a.right - shadow;
		y = bubble ? a.top + (a.bottom - a.top - ph) / 2 : a.top - pad;
		p->bubble_side = UI_LEFT;
		if (x + pw > work.right)
		{
			x = a.left - pw + shadow;
			p->bubble_side = UI_RIGHT;
		}
	}
	else
	{
		x = bubble ? a.left + (a.right - a.left - pw) / 2 : a.left;
		y = a.bottom - shadow;
		p->bubble_side = UI_TOP;
		const int32_t above = a.top - ph + shadow;
		if (p->tooltip_above ? above >= work.top : y + ph > work.bottom)
		{
			y = above;
			p->bubble_side = UI_BOTTOM;
		}
	}
	if (y + ph > work.bottom)
	{
		y = work.bottom - ph;
	}
	if (y < work.top)
	{
		y = work.top;
	}
	if (x + pw > work.right)
	{
		x = work.right - pw;
	}
	if (x < work.left)
	{
		x = work.left;
	}
	r.left = x;
	r.top = y;
	r.right = x + pw;
	r.bottom = y + ph;
	return r;
}

static ld_rect place_content(ui_window* w, ui_popup_rt* p, ld_sizef size, float scale)
{
	if (ui_core_popup_bubble(p))
	{
		const float surround = 2.0f * (float)(w->theme.metrics.shadow + w->theme.metrics.arrow);
		const ld_rect work = work_area(w);
		const float limit = ui_maxf(1.0f, (float)(work.right - work.left) / scale - surround);
		/* A wrapped line's measured ink can be narrower than the width it wrapped at. Arrange at
		   the final pixel width, including any work-area constraint, before reserving height. */
		size.width = ui_minf(limit, ceilf(size.width * scale) / scale);
		size.height = ui_core_measure_view(w, p->view, ui_sizef(size.width, INFINITY)).height;
		size.width += surround;
		size.height += surround;
	}
	return place_rect(w, p, ceil_px(size.width * scale), ceil_px(size.height * scale));
}

static uint32_t popup_flags(const ui_popup_rt* p)
{
	switch (p->kind)
	{
	case UI_POPUP_MENU: return UI_POPUP_LAYERED | UI_POPUP_FOCUS;
	case UI_POPUP_DIALOG: return p->flags | UI_POPUP_FOCUS;
	default: return UI_POPUP_LAYERED;
	}
}

static dd_status host_open(ui_window* w, ui_popup_rt* p)
{
	const ui_host* h = w->config.host;
	ui_popup_desc desc;
	dd_status st;
	if (h->popup_open == NULL)
	{
		return DD_UNSUPPORTED;
	}
	memset(&desc, 0, sizeof desc);
	desc.kind = p->kind;
	desc.flags = popup_flags(p);
	desc.bounds = p->bounds;
	desc.scale = w->scale;
	desc.title = dd_string_cstr(p->title);
	st = h->popup_open(h->ctx, w, p->number, &desc);
	if (st == DD_OK)
	{
		p->opened = 1;
	}
	return st;
}

static void set_popup_view_bounds(ui_window* w, ui_popup_rt* p)
{
	ui_view* view = p->view;
	float s = w->scale > 0.0f ? w->scale : 1.0f;
	ld_rectf b;
	if (view == NULL)
	{
		return;
	}
	b = ui_rectf(0.0f, 0.0f, (float)(p->bounds.right - p->bounds.left) / s,
	             (float)(p->bounds.bottom - p->bounds.top) / s);
	if (b.width != view->bounds.width || b.height != view->bounds.height)
	{
		view->bounds = b;
		view->flags |= UI_VIEW_NEW;
		ui_core_relayout(w, view);
	}
}

/* Places one of ui's own popups where its rows ask, and has the host make or move its window. */
static void place(ui_window* w, ui_popup_rt* p)
{
	const ui_host* h = w->config.host;
	float s = w->scale > 0.0f ? w->scale : 1.0f;
	ld_rect work = work_area(w);
	float avail_w = p->kind == (uint32_t)UI_POPUP_TOOLTIP ? (float)w->theme.metrics.tooltip_width
	                                                      : (float)(work.right - work.left) / s;
	ld_sizef size = p->custom != 0 ? p->custom_size : ui_core_measure_view(w, p->view, ui_sizef(avail_w, INFINITY));
	ld_rect old = p->bounds;
	if (p->kind == (uint32_t)UI_POPUP_MENU)
	{
		size.width = ui_maxf(size.width, (float)w->theme.metrics.menu_width);
	}
	else if (p->kind == (uint32_t)UI_POPUP_LIST && p->custom == 0)
	{
		size.width = ui_maxf(size.width, (float)(p->anchor.right - p->anchor.left) / s);
	}
	p->bounds = place_content(w, p, size, s);
	p->placed = 1;
	set_popup_view_bounds(w, p);
	ui_core_dirty(w, p->view);
	if (p->opened == 0)
	{
		if (host_open(w, p) != DD_OK)
		{
			ui_core_popup_close(w, p->number);
		}
		return;
	}
	if ((old.left != p->bounds.left || old.top != p->bounds.top || old.right != p->bounds.right ||
	     old.bottom != p->bounds.bottom) &&
	    h->popup_move != NULL)
	{
		h->popup_move(h->ctx, w, p->number, p->bounds);
	}
}

void ui_core_popups_layout(ui_window* w)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && p->placed == 0 && p->view == &p->builtin.view)
		{
			place(w, p);
		}
	}
}

/* ---- ui's own views ------------------------------------------------------------------------------------------- */

static void builtin_begin(ui_popup_rt* p, ui_def_list defs, dd_string name)
{
	ui_builtin* b = &p->builtin;
	memset(b, 0, sizeof *b);
	LD_CHECK(defs.len <= UINT32_MAX);
	b->view.def = defs.p;
	b->view.count = (uint32_t)defs.len;
	b->view.size = (uint32_t)sizeof(ui_builtin);
	b->view.name = name;
	p->view = &b->view;
}

static void builtin_show(ui_window* w, ui_popup_rt* p)
{
	ui_core_show_view(w, p->view, ui_core_popup_fn, p, p->number, 0);
}

static ui_popup_rt* owned(const ui_window* w, const ui_ctx* c)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && p->owner_view == c->view && p->owner_row == c->row &&
		    p->owner_element == c->element &&
		    (p->kind == (uint32_t)UI_POPUP_MENU || p->kind == (uint32_t)UI_POPUP_LIST))
		{
			return p;
		}
	}
	return NULL;
}

static void close_quietly(ui_window* w, ui_popup_rt* p)
{
	p->quiet = 1;
	owner_open(w, p, false);
	ui_core_popup_close(w, p->number);
}

dd_status ui_popup_list(ui_input_ctx* ic, ld_rectf anchor, uint32_t selected)
{
	ui_ctx* c = ui_input_base(ic);
	ui_window* w = c->window;
	ui_popup_rt* old = owned(w, c);
	ui_popup_rt* p;
	if (old != NULL)
	{
		close_quietly(w, old);
	}
	p = popup_new(w, (uint32_t)UI_POPUP_LIST);
	if (p == NULL)
	{
		return DD_LIMIT;
	}
	p->owner_view = c->view;
	p->owner_row = c->row;
	p->owner_element = c->element;
	p->source = UI_MENU_FROM_ROWS;
	p->anchor = window_px(w, c->view, anchor);
	builtin_begin(p, ui_def_list_make(menu_defs, 1), dd_string_cstr("list"));
	p->builtin.as.list.menu.source = UI_MENU_FROM_ROWS;
	p->builtin.as.list.menu.hot = selected;
	builtin_show(w, p);
	owner_open(w, p, true);
	return DD_OK;
}

/* Copies s into the popup's text; *cut where it did not all fit. */
static dd_string popup_copy(ui_popup_rt* p, dd_string s, bool* cut)
{
	size_t room = UI_POPUP_TEXT - p->text_used;
	size_t n = s.len < room ? s.len : room;
	uint8_t* at = p->builtin.as.list.text + p->text_used;
	if (n < s.len)
	{
		while (n > 0 && (s.p[n] & 0xC0u) == 0x80u)
		{
			n -= 1;
		}
		*cut = true;
	}
	if (n != 0)
	{
		memcpy(at, s.p, n);
	}
	p->text_used += (uint32_t)n;
	return dd_string_make(at, n);
}

dd_status ui_popup_add(ui_input_ctx* ic, const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_window* w = c->window;
	ui_popup_rt* p = owned(w, c);
	ui_choice* row;
	bool cut = false;
	if (p == NULL || p->kind != (uint32_t)UI_POPUP_LIST)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (p->row_count >= UI_POPUP_ROWS)
	{
		return DD_LIMIT;
	}
	row = &p->builtin.as.list.rows[p->row_count];
	*row = *choice;
	row->text = popup_copy(p, choice->text, &cut);
	row->detail = popup_copy(p, choice->detail, &cut);
	p->row_count += 1;
	p->placed = 0;
	ui_core_relayout(w, p->view);
	return cut ? DD_TOO_SMALL : DD_OK;
}

dd_status ui_popup_menu(ui_input_ctx* ic, uint32_t menu, ld_rectf anchor, uint64_t item)
{
	ui_ctx* c = ui_input_base(ic);
	ui_window* w = c->window;
	ui_popup_rt* old = owned(w, c);
	ui_popup_rt* p;
	ui_popup_rt* parent = c->view->fn == ui_core_popup_fn ? (ui_popup_rt*)c->view->app : NULL;
	if (ui_app_menu(w->config.tables, menu) == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (old != NULL)
	{
		close_quietly(w, old);
	}
	p = popup_new(w, (uint32_t)UI_POPUP_MENU);
	if (p == NULL)
	{
		return DD_LIMIT;
	}
	p->owner_view = c->view;
	p->owner_row = c->row;
	p->owner_element = c->element;
	p->parent = parent != NULL ? parent->number : 0;
	p->menu = menu;
	p->source = UI_MENU_FROM_TABLE;
	p->item = item;
	p->anchor = window_px(w, c->view, anchor);
	builtin_begin(p, ui_def_list_make(menu_defs, 1), dd_string_cstr("menu"));
	p->builtin.as.list.menu.menu = menu;
	p->builtin.as.list.menu.source = UI_MENU_FROM_TABLE;
	p->builtin.as.list.menu.item = item;
	p->builtin.as.list.menu.owner = p->parent;
	builtin_show(w, p);
	owner_open(w, p, true);
	return DD_OK;
}

/* Feeds the keys that work a list to its menu: the keyboard stays with its owner. */
static void feed(ui_window* w, ui_popup_rt* p, uint16_t key, uint16_t via)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_KEY_DOWN;
	in.via = via;
	in.key = key;
	in.surface = p->number;
	(void)ui_core_give(w, p->view, 0, 0, (uint8_t*)p->view, &in, via);
}

/* The front list whose owner has not the keyboard, or null. */
static ui_popup_rt* unfocused_list(const ui_window* w)
{
	ui_popup_rt* best = NULL;
	uint32_t row = 0;
	uint32_t element = 0;
	uint8_t* base = NULL;
	const bool focused = w->focus != NULL && ui_core_focused(w, w->focus, &row, &element, &base);
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used == 0 || p->closing != 0 || p->custom != 0 || p->kind != (uint32_t)UI_POPUP_LIST ||
		    p->owner_view == NULL || ui_core_view_blocked(w, p->owner_view) ||
		    (focused && p->owner_view == w->focus && p->owner_row == row && p->owner_element == element))
		{
			continue;
		}
		if (best == NULL || p->order > best->order)
		{
			best = p;
		}
	}
	return best;
}

bool ui_core_list_key(ui_window* w, const ui_input* in, uint16_t via)
{
	ui_popup_rt* p = in->kind == (uint16_t)UI_IN_KEY_DOWN ? unfocused_list(w) : NULL;
	uint32_t i;
	if (p == NULL)
	{
		return false;
	}
	if (ui_key_plain(in))
	{
		switch (in->key)
		{
		case UI_KEY_DOWN:
		case UI_KEY_UP:
		case UI_KEY_ENTER: feed(w, p, in->key, via); return true;
		case UI_KEY_PAGE_DOWN:
		case UI_KEY_PAGE_UP:
			for (i = 0; i < 8u; ++i)
			{
				feed(w, p, in->key == UI_KEY_PAGE_DOWN ? (uint16_t)UI_KEY_DOWN : (uint16_t)UI_KEY_UP, via);
			}
			return true;
		default: break;
		}
	}
	/* Its owner hears now, not as the popup is reaped: the key may go on to open another list from it. */
	close_quietly(w, p);
	owner_news(w, p->owner_view, p->owner_row, p->owner_element, (uint32_t)UI_POPUP_DISMISSED, 0, NULL,
	           (uint16_t)UI_VIA_NONE);
	return in->key == UI_KEY_ESCAPE;
}

bool ui_popup_step(ui_input_ctx* ic, int32_t delta)
{
	ui_ctx* c = ui_input_base(ic);
	ui_popup_rt* p = owned(c->window, c);
	uint32_t i;
	uint32_t n = delta < 0 ? (uint32_t)0 - (uint32_t)delta : (uint32_t)delta;
	if (p == NULL)
	{
		return false;
	}
	for (i = 0; i < n && i < 1000u; ++i)
	{
		feed(c->window, p, delta < 0 ? (uint16_t)UI_KEY_UP : (uint16_t)UI_KEY_DOWN, c->via);
	}
	return true;
}

bool ui_popup_choose(ui_input_ctx* ic)
{
	ui_ctx* c = ui_input_base(ic);
	ui_popup_rt* p = owned(c->window, c);
	if (p == NULL)
	{
		return false;
	}
	feed(c->window, p, (uint16_t)UI_KEY_ENTER, c->via);
	return true;
}

void ui_popup_close(ui_ctx* c)
{
	ui_popup_rt* p = owned(c->window, c);
	if (p != NULL)
	{
		close_quietly(c->window, p);
	}
}

bool ui_popup_is_open(const ui_ctx* c)
{
	return c->window != NULL && owned(c->window, c) != NULL;
}

dd_status ui_popup_custom(ui_input_ctx* ic, ld_rectf anchor, ld_sizef size)
{
	ui_ctx* c = ui_input_base(ic);
	ui_window* w = c->window;
	ui_popup_rt* old = owned(w, c);
	ui_popup_rt* p;
	if (old != NULL)
	{
		close_quietly(w, old);
	}
	p = popup_new(w, (uint32_t)UI_POPUP_LIST);
	if (p == NULL)
	{
		return DD_LIMIT;
	}
	p->owner_view = c->view;
	p->owner_row = c->row;
	p->owner_element = c->element;
	p->custom = 1;
	p->custom_size = ui_sizef(ui_maxf(1.0f, size.width), ui_maxf(1.0f, size.height));
	p->anchor = window_px(w, c->view, anchor);
	builtin_begin(p, ui_def_list_make(custom_defs, 1), dd_string_cstr("picker"));
	builtin_show(w, p);
	owner_open(w, p, true);
	return DD_OK;
}

ui_popup_rt* ui_core_popup_custom_of(const ui_window* w, const ui_view* view, uint32_t row, uint32_t element)
{
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && p->custom != 0 && p->owner_view == view && p->owner_row == row &&
		    p->owner_element == element)
		{
			return p;
		}
	}
	return NULL;
}

bool ui_core_custom_give(ui_window* w, ui_popup_rt* p, const ui_input* in, uint16_t via)
{
	ui_view* owner = p->owner_view;
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	uint8_t* base;
	void* state;
	ui_input_ctx ic;
	dd_arena_mark mark;
	bool taken;
	if (owner == NULL || owner->window != w || p->owner_row >= owner->count)
	{
		return false;
	}
	d = &owner->def[p->owner_row];
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return false;
	}
	ops = ui_kind_ops_of(kind);
	base = ui_core_base_of(owner, p->owner_row, p->owner_element);
	state = ui_core_state(base, d);
	if (ops == NULL || ops->popup_input == NULL || state == NULL)
	{
		return false;
	}
	ui_core_input_ctx(w, owner, p->owner_row, ui_core_block_at(owner, base), p->owner_element, via, &ic);
	ic.surface = p->number;
	ic.base.scale = p->view != NULL && p->view->scale > 0.0f ? p->view->scale : ic.base.scale;
	mark = dd_arena_save(w->config.scratch);
	taken = ops->popup_input(&ic, d, state, in);
	dd_arena_restore(w->config.scratch, mark);
	return taken;
}

dd_status ui_menu_show(ui_view* view, uint32_t menu, uint32_t id, uint64_t item, ld_pointf at)
{
	ui_window* w = view->window;
	ui_popup_rt* p;
	uint32_t row = UINT32_MAX;
	if (w == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (ui_app_menu(w->config.tables, menu) == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (id != 0)
	{
		row = ui_core_find(view, id);
		if (row >= view->count)
		{
			row = UINT32_MAX;
		}
	}
	ui_core_begin(w);
	p = popup_new(w, (uint32_t)UI_POPUP_MENU);
	if (p == NULL)
	{
		ui_core_end(w);
		return DD_LIMIT;
	}
	p->owner_view = view;
	p->owner_row = row;
	p->owner_element = 0;
	p->menu = menu;
	p->source = UI_MENU_FROM_TABLE;
	p->item = item;
	p->anchor = window_px(w, view, ui_rectf(at.x, at.y, 0.0f, 0.0f));
	builtin_begin(p, ui_def_list_make(menu_defs, 1), dd_string_cstr("context_menu"));
	p->builtin.as.list.menu.menu = menu;
	p->builtin.as.list.menu.source = UI_MENU_FROM_TABLE;
	p->builtin.as.list.menu.item = item;
	builtin_show(w, p);
	ui_core_end(w);
	return DD_OK;
}

/* ---- Dialogs and bubbles -------------------------------------------------------------------------------------- */

/* Gives back a popup whose window could not be made, its view taken out again. */
static void abandon(ui_window* w, ui_popup_rt* p)
{
	uint32_t number = p->number;
	if (p->view != NULL && p->view->window == w)
	{
		ui_core_hide_view(w, p->view);
	}
	memset(p, 0, sizeof *p);
	p->number = number;
}

dd_status ui_dialog_show(ui_window* w, ui_view* view, ui_view_fn* fn, void* app, const ui_dialog_desc* desc)
{
	ui_popup_rt* p;
	float s = w->scale > 0.0f ? w->scale : 1.0f;
	ld_sizef size = {0.0f, 0.0f};
	int32_t pw;
	int32_t ph;
	dd_status st;
	ui_core_begin(w);
	p = popup_new(w, (uint32_t)UI_POPUP_DIALOG);
	if (p == NULL)
	{
		ui_core_end(w);
		return DD_LIMIT;
	}
	if (desc != NULL)
	{
		copy_text(dd_slice_u8_make((uint8_t*)p->title, sizeof p->title), desc->title);
		size = desc->size;
		p->flags = (desc->flags & UI_DIALOG_MODAL) != 0 ? (uint32_t)UI_POPUP_MODAL : 0u;
		p->flags |= (desc->flags & UI_DIALOG_RESIZABLE) != 0 ? (uint32_t)UI_POPUP_RESIZABLE : 0u;
		p->flags |= (desc->flags & UI_DIALOG_DRAWN_CAPTION) != 0 ? (uint32_t)UI_POPUP_DRAWN_CAPTION : 0u;
	}
	p->view = view;
	p->prev_focus = w->focus;
	ui_core_show_view(w, view, fn, app, p->number, 0);
	if (p->closing != 0 || p->view != view || view->window != w)
	{
		ui_core_end(w);
		return DD_OK;
	}
	if (size.width <= 0.0f || size.height <= 0.0f)
	{
		float width = size.width > 0.0f ? size.width : (float)w->theme.metrics.dialog_width;
		ld_sizef asked = ui_core_measure_view(w, view, ui_sizef(width, INFINITY));
		size.width = width;
		if (size.height <= 0.0f)
		{
			size.height = asked.height > 0.0f ? asked.height : (float)w->theme.metrics.dialog_width * 0.5f;
		}
	}
	pw = ceil_px(size.width * s);
	ph = ceil_px(size.height * s);
	p->bounds.left = (w->pixels.width - pw) / 2;
	p->bounds.top = (w->pixels.height - ph) / 2;
	p->bounds.right = p->bounds.left + pw;
	p->bounds.bottom = p->bounds.top + ph;
	p->placed = 1;
	set_popup_view_bounds(w, p);
	ui_core_dirty(w, p->view);
	st = host_open(w, p);
	if (st != DD_OK)
	{
		abandon(w, p);
		ui_core_end(w);
		return st;
	}
	if ((p->flags & UI_POPUP_MODAL) != 0)
	{
		view->flags |= UI_VIEW_MODAL;
	}
	ui_window_set_focus(w, view);
	ui_core_end(w);
	return DD_OK;
}

dd_status ui_bubble_show(ui_view* anchor, uint32_t id, ui_view* view, ui_view_fn* fn, void* app)
{
	ui_window* w = anchor->window;
	ui_popup_rt* p;
	uint32_t row;
	const ui_control* control;
	ld_rectf a;
	ld_sizef size;
	float s;
	dd_status st;
	if (w == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	s = w->scale > 0.0f ? w->scale : 1.0f;
	row = ui_core_find(anchor, id);
	control = row < anchor->count ? ui_core_control((uint8_t*)anchor, &anchor->def[row]) : NULL;
	a = control != NULL ? control->bounds : ui_rectf(0.0f, 0.0f, anchor->bounds.width, anchor->bounds.height);
	ui_core_begin(w);
	p = popup_new(w, (uint32_t)UI_POPUP_BUBBLE);
	if (p == NULL)
	{
		ui_core_end(w);
		return DD_LIMIT;
	}
	p->owner_view = anchor;
	p->owner_row = row < anchor->count ? row : UINT32_MAX;
	p->anchor_view = anchor->index;
	p->anchor_id = id;
	p->anchor = window_px(w, anchor, a);
	p->view = view;
	ui_core_show_view(w, view, fn, app, p->number, 0);
	if (p->closing != 0 || p->view != view || view->window != w)
	{
		ui_core_end(w);
		return DD_OK;
	}
	size = ui_core_measure_view(w, view, ui_sizef((float)w->theme.metrics.dialog_width, INFINITY));
	p->bounds = place_content(w, p, size, s);
	p->placed = 1;
	set_popup_view_bounds(w, p);
	ui_core_dirty(w, p->view);
	st = host_open(w, p);
	if (st != DD_OK)
	{
		abandon(w, p);
		ui_core_end(w);
		return st;
	}
	ui_core_end(w);
	return DD_OK;
}
/* ---- What a popup's rows tell ui ------------------------------------------------------------------------------ */

static uint32_t answer_menu(ui_window* w, ui_popup_rt* p, const ui_event* e, ui_reply* reply)
{
	ui_popup_rt* root;
	ui_event q;
	uint32_t i;
	if (p->source == UI_MENU_FROM_ROWS)
	{
		if (e->in.value != 0)
		{
			return UI_DEFAULT;
		}
		for (i = 0; i < p->row_count; ++i)
		{
			(void)ui_reply_choice(reply, &p->builtin.as.list.rows[i]);
		}
		return UI_ANSWERED;
	}
	/* A dynamic section of a table's menu: the view that opened the chain answers it. */
	root = chain_root(w, p);
	if (root->owner_view == NULL || root->owner_view->window != w)
	{
		return UI_DEFAULT;
	}
	q = *e;
	q.id = p->menu;
	return ui_core_call(w, root->owner_view, &q, reply);
}

static void chosen(ui_window* w, ui_popup_rt* p, uint32_t row, uint64_t item, uint16_t via)
{
	ui_popup_rt* root = chain_root(w, p);
	ui_choice choice;
	memset(&choice, 0, sizeof choice);
	if (p->source == UI_MENU_FROM_ROWS && row < p->row_count)
	{
		choice = p->builtin.as.list.rows[row];
	}
	else
	{
		choice.item = item;
	}
	root->chosen = 1;
	owner_news(w, root->owner_view, root->owner_row, root->owner_element, (uint32_t)UI_POPUP_CHOSEN, row, &choice, via);
	ui_core_popup_close(w, root->number);
}

uint32_t ui_core_popup_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	ui_popup_rt* p = (ui_popup_rt*)app;
	ui_window* w = view->window;
	if (p == NULL || w == NULL || p->used == 0 || p->view != view)
	{
		return UI_DEFAULT;
	}
	switch (e->type)
	{
	case UI_Q_MENU: return answer_menu(w, p, e, reply);
	case UI_Q_WHY:
	{
		ui_popup_rt* root = chain_root(w, p);
		if (root->owner_view != NULL && root->owner_view->window == w && root->owner_view != view)
		{
			return ui_core_call(w, root->owner_view, e, reply);
		}
		return UI_DEFAULT;
	}
	case UI_EV_SELECT: chosen(w, p, (uint32_t)e->in.value, e->item, e->via); return UI_DONE;
	case UI_EV_CHANGE:
	{
		ui_choice choice;
		uint32_t row = (uint32_t)e->in.value;
		memset(&choice, 0, sizeof choice);
		if (p->source == UI_MENU_FROM_ROWS && row < p->row_count)
		{
			choice = p->builtin.as.list.rows[row];
		}
		else
		{
			choice.item = e->item;
		}
		owner_news(w, p->owner_view, p->owner_row, p->owner_element, (uint32_t)UI_POPUP_HOT, row, &choice,
		           (uint16_t)UI_VIA_NONE);
		return UI_DONE;
	}
	case UI_EV_CANCEL: ui_core_popup_close(w, p->number); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* ---- Tooltips ------------------------------------------------------------------------------------------------- */

typedef struct tooltip_answer
{
	dd_string heading;
	dd_string detail;
	draw_texture_ref texture;
	ld_size size;
	bool pending;
	uint8_t heading_buf[UI_BUILTIN_TEXT];
	uint8_t detail_buf[64];
} tooltip_answer;

/* What the control under the pointer says: the view's answer, else its command's tooltip and keys. */
static bool tooltip_text(ui_window* w, ui_view* view, uint32_t row, uint32_t element, tooltip_answer* out,
                         ld_rectf* anchor)
{
	const ui_def* d = &view->def[row];
	uint8_t* base = ui_core_base_of(view, row, element);
	const ui_control* control = ui_core_control(base, d);
	const ui_app_def* tables = w->config.tables;
	uint32_t command = d->command;
	int64_t value = w->tooltip_subject != 0 ? w->tooltip_value : 0;
	bool ask = control != NULL && ((control->flags & UI_TOOLTIP) != 0 || w->tooltip_subject != 0);
	memset(out, 0, sizeof *out);
	if (d->kind == (uint16_t)UI_COMMANDS && control != NULL)
	{
		const ui_commands_state* cs = (const ui_commands_state*)(const void*)control;
		command = cs->hot;
		value = (int64_t)command;
		ask = true;
	}
	if (ask)
	{
		ui_event q;
		ui_reply* r = ui_core_reply(w, (uint16_t)UI_Q_TOOLTIP);
		memset(&q, 0, sizeof q);
		q.type = (uint16_t)UI_Q_TOOLTIP;
		q.via = (uint16_t)UI_VIA_POINTER;
		q.id = d->id;
		q.item = w->tooltip_subject != 0 ? w->tooltip_item : (element != 0 ? (uint64_t)(element - 1) : 0);
		q.in.value = value;
		if (ui_core_call(w, view, &q, r) == UI_ANSWERED)
		{
			out->heading = ui_answer_text(r);
			out->detail = ui_answer_detail(r);
			(void)ui_answer_picture(r, &out->texture, &out->size);
			out->pending = ui_answer_pending(r);
			*anchor = r->tooltip_anchor;
			if (anchor->width <= 0.0f && w->tooltip_subject != 0 &&
			    (value == UI_TOOLTIP_MINIMAP_SECTION || (d->kind == UI_LIST && (d->flags & UI_LIST_LINKS) != 0)))
			{
				*anchor = w->tooltip_area;
			}
		}
	}
	if (out->heading.len == 0 && command != 0)
	{
		const ui_command* cmd = ui_app_command(tables, command);
		dd_string tip = dd_string_make(NULL, 0);
		if (cmd != NULL)
		{
			tip = cmd->tip != 0 ? ui_app_string(tables, cmd->tip) : cmd->tooltip;
		}
		if (tip.len == 0 &&
		    (d->kind == (uint16_t)UI_COMMANDS || (d->kind == (uint16_t)UI_BUTTON && d->style == UI_BUTTON_ICON)))
		{
			ui_ctx c;
			ui_core_ctx(w, view, row, ui_core_block_at(view, base), element, &c);
			const dd_string label = d->restore_icon != 0 ? ui_def_label(&c, d) : ui_ctx_command_text(&c, command);
			tip = ui_mnemonic_parse(label, dd_slice_u8_make(out->heading_buf, sizeof out->heading_buf)).text;
		}
		out->heading = tip;
		if (cmd != NULL && out->heading.len != 0)
		{
			out->detail = ui_command_keys_text(cmd, dd_slice_u8_make(out->detail_buf, sizeof out->detail_buf));
		}
	}
	return out->heading.len != 0;
}

/* The pointer's place in the window's client pixels. */
static ld_pointf pointer_in_window(const ui_window* w)
{
	ld_pointf at = w->pointer;
	const ui_popup_rt* p = w->pointer_surface != 0 ? ui_core_popup(w, w->pointer_surface) : NULL;
	if (p != NULL)
	{
		at.x += (float)p->bounds.left;
		at.y += (float)p->bounds.top;
	}
	return at;
}

void ui_core_tooltip_hide(ui_window* w)
{
	/* A dismissed minimap subject cannot be queried again until a pointer move supplies it anew. */
	if (w->tooltip_value == UI_TOOLTIP_MINIMAP_SECTION)
	{
		w->tooltip_item = 0;
	}
	if (w->tooltip != 0)
	{
		ui_core_popup_close(w, w->tooltip);
		w->tooltip = 0;
	}
}

void ui_tooltip_refresh(ui_view* view, uint32_t id)
{
	ui_window* w = view->window;
	if (w != NULL && w->hot == view && w->hot_row < view->count && (id == 0 || view->def[w->hot_row].id == id) &&
	    w->tooltip_view != 0)
	{
		if (w->tooltip_value == UI_TOOLTIP_MINIMAP_SECTION)
		{
			const ui_popup_rt* p = ui_core_popup(w, w->tooltip);
			if (w->tooltip_item == 0 || p == NULL || p->closing != 0)
			{
				return;
			}
		}
		w->tooltip_view = 0;
		ui_core_wake(w, w->now);
	}
}

void ui_tooltip_retarget(ui_view* view, uint32_t id, int16_t delay)
{
	ui_window* w = view->window;
	if (w != NULL && w->hot == view && w->hot_row < view->count && view->def[w->hot_row].id == id)
	{
		w->tooltip_delay = delay;
		w->hover_since = w->now;
		w->tooltip_view = 0;
		ui_core_tooltip_hide(w);
		ui_core_wake(w, w->now);
	}
}

void ui_view_set_tooltips_enabled(ui_view* view, bool enabled)
{
	const bool was_enabled = (view->flags & UI_VIEW_NO_TOOLTIPS) == 0;
	if (enabled != was_enabled)
	{
		view->flags ^= UI_VIEW_NO_TOOLTIPS;
		ui_window* w = view->window;
		if (w != NULL && w->hot == view && w->hot_row < view->count)
		{
			ui_tooltip_retarget(view, view->def[w->hot_row].id, w->tooltip_delay);
		}
	}
}

void ui_core_tooltip_tick(ui_window* w)
{
	ui_view* view = w->hot;
	if (view == NULL || view->window != w || w->capture != NULL || ui_core_popup_top(w) != 0 ||
	    w->hot_row >= view->count || view->fn == ui_core_popup_fn || (view->flags & UI_VIEW_NO_TOOLTIPS) != 0 ||
	    (w->tooltip_value == UI_TOOLTIP_MINIMAP_SECTION &&
	     (w->tooltip_item == 0 || (view->flags & UI_VIEW_LAYOUT) != 0 || (w->flags & UI_WIN_LAYOUT) != 0)))
	{
		return;
	}
	if (w->tooltip_view == view->index + 1 && w->tooltip_row == w->hot_row && w->tooltip_element == w->hot_element)
	{
		return;
	}
	const int16_t ms = w->tooltip_delay;
	const double delay = (ms < 0 ? 0 : ms == 0 ? w->theme.metrics.tooltip_delay : ms) / 1000.0;
	if (w->now < w->hover_since + delay)
	{
		ui_core_wake(w, w->hover_since + delay);
		return;
	}
	const uint32_t row = w->hot_row;
	const uint32_t element = w->hot_element;
	const uint64_t minimap_key = w->tooltip_value == UI_TOOLTIP_MINIMAP_SECTION ? w->tooltip_item : 0;
	w->tooltip_view = view->index + 1;
	w->tooltip_row = row;
	w->tooltip_element = element;
	tooltip_answer answer;
	ld_rectf anchor = {0};
	const bool answered = tooltip_text(w, view, row, element, &answer, &anchor);
	if (minimap_key != 0 && (w->hot != view || w->hot_row != row || w->hot_element != element ||
	                         w->tooltip_value != UI_TOOLTIP_MINIMAP_SECTION || w->tooltip_item != minimap_key ||
	                         (view->flags & UI_VIEW_LAYOUT) != 0 || (w->flags & UI_WIN_LAYOUT) != 0))
	{
		return;
	}
	if (!answered)
	{
		ui_core_tooltip_hide(w);
		return;
	}
	const ui_def* d = &view->def[row];
	const bool timeline = d->kind == UI_SLIDER && d->style == UI_SLIDER_TIMELINE;
	ui_popup_rt* p = ui_core_popup(w, w->tooltip);
	const bool opening = p == NULL;
	if (opening)
	{
		p = popup_new(w, (uint32_t)UI_POPUP_TOOLTIP);
	}
	if (p == NULL)
	{
		return;
	}
	if (opening)
	{
		const ui_def_list defs = timeline ? ui_def_list_make(timeline_tip_defs,
		                                                     sizeof timeline_tip_defs / sizeof timeline_tip_defs[0])
		                                  : ui_def_list_make(tip_defs, sizeof tip_defs / sizeof tip_defs[0]);
		builtin_begin(p, defs, dd_string_cstr("tooltip"));
	}
	copy_text(dd_slice_u8_make((uint8_t*)p->builtin.as.tip.heading_text, sizeof p->builtin.as.tip.heading_text),
	          answer.heading);
	copy_text(dd_slice_u8_make((uint8_t*)p->builtin.as.tip.detail_text, sizeof p->builtin.as.tip.detail_text),
	          answer.detail);
	p->builtin.as.tip.picture.texture = answer.texture;
	p->builtin.as.tip.picture.size = answer.size;
	p->builtin.as.tip.detail.control.flags = p->builtin.as.tip.detail_text[0] == 0 ? (uint64_t)(UI_WRAP | UI_HIDDEN)
	                                                                               : (uint64_t)UI_WRAP;
	const bool pending = timeline && answer.pending && answer.texture.generation == 0;
	p->builtin.as.tip.picture.control.flags = answer.texture.generation == 0 && !pending ? (uint64_t)UI_HIDDEN : 0u;
	const float s = w->scale > 0.0f ? w->scale : 1.0f;
	const bool anchored = anchor.width > 0.0f && anchor.height > 0.0f;
	p->tooltip_beside = anchored && !timeline;
	p->tooltip_above = anchored && timeline;
	if (anchored)
	{
		p->anchor = window_px(w, view, anchor);
	}
	else
	{
		const ld_pointf at = pointer_in_window(w);
		p->anchor = (ld_rect){(int32_t)at.x, (int32_t)at.y, (int32_t)at.x + 1, (int32_t)at.y + (int32_t)(20.0f * s)};
	}
	if (opening)
	{
		p->owner_view = view;
		builtin_show(w, p);
		w->tooltip = p->number;
	}
	else
	{
		p->placed = 0;
		ui_update_view(p->view);
	}
	p->builtin.as.tip.picture.pending = pending;
}

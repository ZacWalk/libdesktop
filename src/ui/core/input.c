// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: input - the pointer hit against a surface's views and controls, held by a press, hovering and dragging
// splitters; the keyboard with its control, Tab between controls and views, a view's default buttons, the menu bar's
// keys, mnemonics and the commands' chords; the wheel bubbling to what scrolls; drags in and out; and the helpers the
// kinds take the keyboard, the pointer, the cursor, the IME and the clipboard through.

#include "core.h"
#include "../ui_popup.h"

ui_ctx* ui_input_base(ui_input_ctx* c)
{
	return &c->base;
}

void ui_core_input_ctx(ui_window* w, ui_view* view, uint32_t row, dd_slice_u8 base, uint32_t element, uint16_t via,
                       ui_input_ctx* out)
{
	memset(out, 0, sizeof *out);
	ui_core_ctx(w, view, row, base, element, &out->base);
	out->base.via = via;
	out->w = w;
	out->surface = view->surface;
}

uint8_t* ui_core_base_of(ui_view* view, uint32_t row, uint32_t element)
{
	uint32_t repeat;
	if (element == 0 || row >= view->count)
	{
		return (uint8_t*)view;
	}
	repeat = ui_core_repeat_of(view, row);
	if (repeat == UINT32_MAX)
	{
		return (uint8_t*)view;
	}
	return ui_core_repeat_base((uint8_t*)view, &view->def[repeat], element - 1);
}

/* A control an input goes to. */
typedef struct target
{
	ui_view* view;
	uint32_t row;
	uint32_t element;
	uint8_t* base;
} target;

static bool inside(ld_rectf r, ld_pointf p)
{
	return r.width > 0.0f && r.height > 0.0f && p.x >= r.x && p.y >= r.y && p.x < r.x + r.width && p.y < r.y + r.height;
}

static const ui_kind_ops* ops_of(const ui_def* d)
{
	ui_kind kind;
	return ui_kind_from_u16(d->kind, &kind) ? ui_kind_ops_of(kind) : NULL;
}

static ui_control* control_of(const target* t)
{
	return ui_core_control(t->base, &t->view->def[t->row]);
}

static uint32_t id_of(const ui_view* view, uint32_t row)
{
	return row < view->count ? view->def[row].id : 0;
}

/* Whether a modal dialog keeps view from input: one is open above it. */
bool ui_core_view_blocked(const ui_window* w, const ui_view* view)
{
	uint32_t modal = 0;
	uint32_t i;
	const ui_popup_rt* own;
	for (i = 0; i < w->config.popups; ++i)
	{
		const ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && (p->flags & UI_POPUP_MODAL) != 0 && p->order > modal)
		{
			modal = p->order;
		}
	}
	if (modal == 0)
	{
		return false;
	}
	if (view->surface == 0)
	{
		return true;
	}
	own = ui_core_popup(w, view->surface);
	return own == NULL || own->order < modal;
}

static bool disabled(const ui_window* w, const target* t)
{
	const ui_control* c = control_of(t);
	if (ui_core_view_blocked(w, t->view))
	{
		return true;
	}
	return c != NULL && ((c->flags & UI_DISABLED) != 0 || (c->live & UI_LIVE_DISABLED_UP) != 0);
}

/* The row that holds t, in the same element unless it is the repeat itself; false at the root. */
static bool parent_of(const target* t, target* out)
{
	const ui_def* defs = t->view->def;
	uint32_t count = t->view->count;
	uint32_t r;
	for (r = t->row; r-- > 0;)
	{
		if (ui_def_next(ui_def_list_make(defs, count), r) > t->row)
		{
			*out = *t;
			out->row = r;
			if (t->element != 0 && defs[r].kind == (uint16_t)UI_REPEAT)
			{
				out->element = 0;
				out->base = (uint8_t*)t->view;
			}
			return true;
		}
	}
	return false;
}

bool ui_core_give(ui_window* w, ui_view* view, uint32_t row, uint32_t element, uint8_t* base, const ui_input* in,
                  uint16_t via)
{
	const ui_def* d;
	const ui_kind_ops* ops;
	void* state;
	ui_input_ctx ic;
	dd_arena_mark mark;
	bool taken;
	if (row >= view->count)
	{
		return false;
	}
	if (view->fn == ui_core_popup_fn && view->app != NULL && ((ui_popup_rt*)view->app)->custom != 0)
	{
		/* A custom popup's surface: its owner's kind takes it. */
		return ui_core_custom_give(w, (ui_popup_rt*)view->app, in, via);
	}
	d = &view->def[row];
	ops = ops_of(d);
	state = ui_core_state(base, d);
	if (ops == NULL || ops->input == NULL || state == NULL)
	{
		return false;
	}
	ui_core_input_ctx(w, view, row, ui_core_block_at(view, base), element, via, &ic);
	ic.pointer_press = in->kind == UI_IN_POINTER_DOWN;
	mark = dd_arena_save(w->config.scratch);
	taken = ops->input(&ic, d, state, in);
	dd_arena_restore(w->config.scratch, mark);
	/* What the pointer only passes over changes nothing a reader of the window is told of. */
	if (taken && view->window == w && !(in->kind == UI_IN_POINTER_MOVE && w->capture == NULL) &&
	    in->kind != UI_IN_POINTER_LEAVE && in->kind != UI_IN_DRAG_ENTER && in->kind != UI_IN_DRAG_OVER &&
	    in->kind != UI_IN_DRAG_LEAVE)
	{
		ui_core_access(w, view, (uint32_t)UI_ACCESS_VALUE, d->id);
	}
	return taken;
}

/* Whether view is shown in w as it was before a callback ran: it may have closed, or closed and been shown again. */
static bool still_in(const ui_window* w, const ui_view* view, uint64_t generation)
{
	return view->window == w && view->generation == generation;
}

static bool give(ui_window* w, const target* t, const ui_input* in, uint16_t via)
{
	return ui_core_give(w, t->view, t->row, t->element, t->base, in, via);
}

/* Offers an input to t and then to what holds it, in turn, until one takes it; *taker is that one. */
static bool give_up(ui_window* w, const target* t, const ui_input* in, uint16_t via, target* taker)
{
	target at = *t;
	uint32_t guard;
	for (guard = 0; guard < UI_MAX_DEPTH + 8; ++guard)
	{
		if (!disabled(w, &at) && give(w, &at, in, via))
		{
			if (taker != NULL)
			{
				*taker = at;
			}
			return true;
		}
		if (!parent_of(&at, &at))
		{
			return false;
		}
	}
	return false;
}

bool ui_core_focusable(const ui_window* w, const ui_view* view, uint32_t row, uint8_t* base)
{
	const ui_def* d;
	const ui_control* c;
	const ui_kind_ops* ops;
	(void)w;
	if (row >= view->count)
	{
		return false;
	}
	d = &view->def[row];
	c = ui_core_control(base, d);
	ops = ops_of(d);
	if (c == NULL || ops == NULL)
	{
		return false;
	}
	if ((c->flags & (UI_HIDDEN | UI_DISABLED)) != 0 || (c->live & UI_LIVE_DISABLED_UP) != 0 ||
	    (c->live & UI_SHOWN) == 0)
	{
		return false;
	}
	if ((c->flags & UI_FOCUSABLE) != 0)
	{
		return true;
	}
	if (d->kind == (uint16_t)UI_LABEL && (c->flags & UI_SELECTABLE) != 0)
	{
		return (c->flags & UI_NO_FOCUS) == 0;
	}
	if (d->kind == (uint16_t)UI_CANVAS)
	{
		/* A canvas takes the keyboard where its wants ask for keys or text. */
		const ui_canvas_state* cs = (const ui_canvas_state*)ui_core_state(base, d);
		if (cs == NULL || (cs->wants & (UI_CANVAS_KEYS | UI_CANVAS_TEXT)) == 0)
		{
			return false;
		}
	}
	return (ops->flags & UI_KIND_FOCUSABLE) != 0 && (c->flags & UI_NO_FOCUS) == 0;
}

/* ---- Hit testing ---------------------------------------------------------------------------------------------- */

typedef struct hit_entry
{
	uint32_t row;
	uint32_t element;
	size_t base;
} hit_entry;

enum
{
	HIT_CHAIN_MAX = UI_MAX_DEPTH + 4
};

typedef struct hit_walk
{
	ld_pointf at;
	uint32_t row;
	uint32_t element;
	size_t base;
	bool found;
	hit_entry cur[HIT_CHAIN_MAX];
	uint32_t cur_depth;
	hit_entry chain[HIT_CHAIN_MAX];
	uint32_t chain_len;
} hit_walk;

static uint32_t hit_rows(const ui_view* view, uint32_t first, uint32_t child_count, size_t base, uint32_t element,
                         hit_walk* h)
{
	const ui_def* defs = view->def;
	uint32_t count = view->count;
	const uint8_t* block = (const uint8_t*)view;
	uint32_t row = first;
	uint32_t done = 0;
	while (done < child_count && row < count)
	{
		const ui_def* d = &defs[row];
		const ui_control* c = d->state != 0 ? (const ui_control*)(const void*)(block + base + d->state) : NULL;
		const uint64_t input_flags = UI_FOCUSABLE | UI_CAPTION | UI_TOOLTIP | UI_DRAG | UI_DROP;
		bool paint_only;
		bool pushed = false;
		uint32_t next;
		if (c != NULL && ((c->flags & UI_HIDDEN) != 0 || (c->live & UI_SHOWN) == 0))
		{
			row = ui_def_next(ui_def_list_make(defs, count), row);
			done += 1;
			continue;
		}
		if (h->cur_depth < (uint32_t)HIT_CHAIN_MAX)
		{
			h->cur[h->cur_depth].row = row;
			h->cur[h->cur_depth].element = element;
			h->cur[h->cur_depth].base = base;
			h->cur_depth += 1;
			pushed = true;
		}
		paint_only = c != NULL && d->kind == UI_CANVAS && (c->flags & (UI_DECORATIVE | input_flags)) == UI_DECORATIVE &&
		             ((const ui_canvas_state*)(const void*)c)->wants == 0;
		if (c != NULL && !paint_only && inside(c->bounds, h->at) &&
		    (d->kind != (uint16_t)UI_SPLIT ||
		     inside(ui_core_split_resize_bar(view, d, (const ui_split_state*)(const void*)c, block + base), h->at)))
		{
			h->row = row;
			h->element = element;
			h->base = base;
			h->found = true;
			h->chain_len = h->cur_depth;
			if (h->chain_len != 0)
			{
				memcpy(h->chain, h->cur, (size_t)h->chain_len * sizeof h->chain[0]);
			}
		}
		if (d->children == 0)
		{
			next = row + 1;
		}
		else if ((d->kind == UI_SPLIT && h->found && h->row == row && h->element == element) ||
		         (c != NULL && view->window != NULL && ui_core_scroll_split_rail(d) &&
		          h->at.x >= c->bounds.x + c->bounds.width - (float)view->window->theme.metrics.scroll_bar) ||
		         ui_core_choices(d) ||
		         (c != NULL && (d->kind == (uint16_t)UI_SCROLL || (d->flags & UI_CLIP) != 0) &&
		          !inside(c->bounds, h->at)))
		{
			next = ui_def_next(ui_def_list_make(defs, count), row);
		}
		else if (d->kind == (uint16_t)UI_REPEAT)
		{
			const ui_repeat_state* rs = (const ui_repeat_state*)(const void*)c;
			uint32_t n = rs != NULL ? rs->count : 0;
			uint32_t capacity = ui_core_repeat_capacity(d);
			uint32_t e;
			const ld_rectf* united = ui_core_repeat_united(view->window, view, row, base);
			n = n < capacity ? n : capacity;
			if (n == 0 || (united != NULL && !inside(*united, h->at)))
			{
				next = ui_def_next(ui_def_list_make(defs, count), row);
			}
			else
			{
				next = row + 1;
				for (e = 0; e < n; ++e)
				{
					next = hit_rows(view, row + 1, d->children, base + (size_t)e * d->stride, e + 1, h);
				}
			}
		}
		else
		{
			next = hit_rows(view, row + 1, d->children, base, element, h);
		}
		if (pushed)
		{
			h->cur_depth -= 1;
		}
		row = next;
		done += 1;
	}
	return row;
}

static bool hit_const(const ui_view* view, ld_pointf at, hit_walk* h)
{
	memset(h, 0, sizeof *h);
	h->at = at;
	(void)hit_rows(view, 0, UINT32_MAX, 0, 0, h);
	return h->found;
}

bool ui_core_hit(ui_window* w, ui_view* view, ld_pointf at, uint32_t* row, uint32_t* element, uint8_t** base)
{
	hit_walk h;
	(void)w;
	if (!hit_const(view, at, &h))
	{
		return false;
	}
	*row = h.row;
	*element = h.element;
	*base = (uint8_t*)view + h.base;
	return true;
}

static bool hit_chain(ui_view* view, ld_pointf at, hit_walk* h, target* t)
{
	if (!hit_const(view, at, h))
	{
		return false;
	}
	t->view = view;
	t->row = h->row;
	t->element = h->element;
	t->base = (uint8_t*)view + h->base;
	return true;
}

/* Offers an input up the ancestor chain recorded by hit_const, deepest first, without parent_of scans. */
static bool give_up_chain(ui_window* w, ui_view* view, const hit_walk* h, const ui_input* in, uint16_t via,
                          target* taker)
{
	const uint64_t generation = view->generation;
	uint32_t i = h->chain_len;
	while (i-- > 0 && still_in(w, view, generation))
	{
		target at;
		at.view = view;
		at.row = h->chain[i].row;
		at.element = h->chain[i].element;
		at.base = (uint8_t*)view + h->chain[i].base;
		if (!disabled(w, &at) && give(w, &at, in, via))
		{
			if (taker != NULL)
			{
				*taker = at;
			}
			return true;
		}
	}
	return false;
}

/* The view of a surface at a point of its pixels, and the point in the view's dips. */
static ui_view* view_at(const ui_window* w, uint32_t surface, ld_pointf px, ld_pointf* dips)
{
	float s = w->scale > 0.0f ? w->scale : 1.0f;
	uint32_t i;
	if (surface == 0)
	{
		ld_pointf p = ui_pointf(px.x / s, px.y / s);
		for (i = w->slot_count; i-- > 0;)
		{
			ui_view* v = w->slots[i].view;
			if (v != NULL && w->slots[i].shown != 0 && inside(v->bounds, p))
			{
				*dips = ui_pointf(p.x - v->bounds.x, p.y - v->bounds.y);
				return v;
			}
		}
		return NULL;
	}
	{
		const ui_popup_rt* p = ui_core_popup(w, surface);
		float ps;
		if (p == NULL || p->closing != 0 || p->view == NULL)
		{
			return NULL;
		}
		ps = p->view->scale > 0.0f ? p->view->scale : s;
		*dips = ui_pointf(px.x / ps - p->view->bounds.x, px.y / ps - p->view->bounds.y);
		return p->view;
	}
}

/* A point of a surface's pixels in another's. */
static ld_pointf across_surfaces(const ui_window* w, uint32_t from, uint32_t to, ld_pointf px)
{
	const ui_popup_rt* a = from != 0 ? ui_core_popup(w, from) : NULL;
	const ui_popup_rt* b = to != 0 ? ui_core_popup(w, to) : NULL;
	if (from == to)
	{
		return px;
	}
	if (a != NULL)
	{
		px.x += (float)a->bounds.left;
		px.y += (float)a->bounds.top;
	}
	if (b != NULL)
	{
		px.x -= (float)b->bounds.left;
		px.y -= (float)b->bounds.top;
	}
	return px;
}

/* A point of a surface's pixels in view's dips. */
static ld_pointf dips_in(const ui_window* w, const ui_view* view, uint32_t surface, ld_pointf px)
{
	float s = view->scale > 0.0f ? view->scale : 1.0f;
	ld_pointf p = across_surfaces(w, surface, view->surface, px);
	return ui_pointf(p.x / s - view->bounds.x, p.y / s - view->bounds.y);
}

/* ---- The pointer's shape, and what it is over ----------------------------------------------------------------- */

static void apply_cursor(ui_window* w)
{
	const ui_host* h = w->config.host;
	if (w->cursor_asked != w->cursor)
	{
		w->cursor = w->cursor_asked;
		if (h->cursor != NULL)
		{
			h->cursor(h->ctx, w, w->cursor);
		}
	}
}

static bool hot_target(const ui_window* w, target* t)
{
	if (w->hot == NULL || w->hot->window != w || w->hot_row >= w->hot->count)
	{
		return false;
	}
	t->view = w->hot;
	t->row = w->hot_row;
	t->element = w->hot_element;
	t->base = ui_core_base_of(w->hot, w->hot_row, w->hot_element);
	return ui_core_state(t->base, &w->hot->def[t->row]) != NULL;
}

static void set_repeat_hot(ui_view* view, uint32_t row, uint32_t value)
{
	uint32_t repeat = ui_core_repeat_of(view, row);
	if (repeat != UINT32_MAX)
	{
		ui_repeat_state* rs = (ui_repeat_state*)ui_core_state((uint8_t*)view, &view->def[repeat]);
		if (rs != NULL)
		{
			rs->hot = value;
		}
	}
}

/* The control under the pointer is now t (null: none): the one it left hears so. */
static void set_hot(ui_window* w, const target* t, uint16_t via)
{
	target old;
	const uint64_t generation = t != NULL ? t->view->generation : 0;
	bool had = hot_target(w, &old);
	if (t != NULL && had && old.view == t->view && old.row == t->row && old.element == t->element)
	{
		return;
	}
	if (had)
	{
		ui_control* c = control_of(&old);
		const ui_kind_ops* ops = ops_of(&old.view->def[old.row]);
		ui_input leave;
		if (c != NULL)
		{
			c->live &= (uint16_t)~UI_HOT;
			if (ops != NULL && (ops->flags & UI_KIND_HOVER) != 0)
			{
				c->live |= (uint16_t)UI_DIRTY;
				ui_core_dirty(w, old.view);
			}
		}
		memset(&leave, 0, sizeof leave);
		leave.kind = (uint16_t)UI_IN_POINTER_LEAVE;
		leave.via = via;
		(void)give(w, &old, &leave, via);
		set_repeat_hot(old.view, old.row, 0);
		old.view->hot = 0;
	}
	w->hot = NULL;
	w->hot_row = 0;
	w->hot_element = 0;
	w->hover_since = w->now;
	w->tooltip_delay = 0;
	w->tooltip_view = 0;
	w->tooltip_subject = 0;
	w->tooltip_value = 0;
	const bool bubble_was_up = w->tooltip != 0;
	if (w->tooltip != 0)
	{
		ui_core_tooltip_hide(w);
	}
	if (t != NULL && still_in(w, t->view, generation))
	{
		ui_control* c = control_of(t);
		const ui_kind_ops* ops = ops_of(&t->view->def[t->row]);
		w->hot = t->view;
		w->hot_row = t->row;
		w->hot_element = t->element;
		w->tooltip_delay = t->view->def[t->row].tooltip_delay;
		t->view->hot = id_of(t->view, t->row);
		set_repeat_hot(t->view, t->row, t->element);
		if (c != NULL)
		{
			c->live |= (uint16_t)UI_HOT;
			if (ops != NULL && (ops->flags & UI_KIND_HOVER) != 0)
			{
				c->live |= (uint16_t)UI_DIRTY;
				ui_core_dirty(w, t->view);
			}
		}
		if (bubble_was_up)
		{
			/* A bubble that was up follows the pointer onto what it rests on now - the next row of a list, the next
			   button - at once, without the hover delay again. */
			w->hover_since = w->now - (double)w->theme.metrics.tooltip_delay / 1000.0 - 0.001;
			const ui_def* d = &t->view->def[t->row];
			if (d->kind != UI_TILES || (d->style & UI_TILES_MINIMAP_TOOLTIP) == 0)
			{
				ui_core_tooltip_tick(w);
			}
		}
	}
}

static bool capture_target(const ui_window* w, target* t)
{
	if (w->capture == NULL || w->capture->window != w || w->capture_row >= w->capture->count)
	{
		return false;
	}
	t->view = w->capture;
	t->row = w->capture_row;
	t->element = w->capture_element;
	t->base = ui_core_base_of(w->capture, w->capture_row, w->capture_element);
	return ui_core_state(t->base, &w->capture->def[t->row]) != NULL;
}

static void capture(ui_window* w, const target* t, uint32_t popup)
{
	w->capture = t->view;
	w->capture_row = t->row;
	w->capture_element = t->element;
	w->capture_popup = popup;
	t->view->capture = id_of(t->view, t->row);
}

static void release(ui_window* w)
{
	target t;
	if (capture_target(w, &t))
	{
		t.view->capture = 0;
	}
	w->capture = NULL;
	w->capture_row = 0;
	w->capture_element = 0;
	w->capture_popup = 0;
}

void ui_core_release_capture_in(ui_window* w, ui_view* view, uint32_t row, uint32_t end)
{
	target held;
	if (w != NULL && w->capture == view && w->capture_row >= row && w->capture_row < end && capture_target(w, &held))
	{
		ui_input lost;
		memset(&lost, 0, sizeof lost);
		lost.kind = (uint16_t)UI_IN_CAPTURE_LOST;
		release(w);
		(void)give(w, &held, &lost, (uint16_t)UI_VIA_NONE);
	}
}

/* ---- The keyboard's control ----------------------------------------------------------------------------------- */

bool ui_core_focused(const ui_window* w, ui_view* view, uint32_t* row, uint32_t* element, uint8_t** base)
{
	uint32_t r = view->focus_row;
	uint32_t repeat;
	uint32_t e = 0;
	ui_view* v = view;
	(void)w;
	if (r == 0 || r > view->count)
	{
		return false;
	}
	repeat = ui_core_repeat_of(view, r - 1);
	if (repeat != UINT32_MAX)
	{
		const ui_repeat_state* rs = (const ui_repeat_state*)ui_core_state((uint8_t*)v, &view->def[repeat]);
		e = rs != NULL && rs->focus != 0 ? rs->focus : 1;
	}
	*row = r - 1;
	*element = e;
	*base = ui_core_base_of(v, r - 1, e);
	return ui_core_state(*base, &view->def[r - 1]) != NULL;
}

static bool focused_target(const ui_window* w, target* t)
{
	if (w->focus == NULL || w->focus->window != w)
	{
		return false;
	}
	t->view = w->focus;
	return ui_core_focused(w, w->focus, &t->row, &t->element, &t->base);
}

static void view_focus_event(ui_window* w, ui_view* view, uint32_t id, int64_t value)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_FOCUS;
	e.id = id;
	e.in.value = value;
	(void)ui_core_call(w, view, &e, NULL);
}

/* The control at t loses the keyboard: it hears UI_IN_FOCUS 0, and commits. As it commits its kind may ask the view
   whether its text is valid; where the view cannot be asked now - its callback runs - it hears this once the callback
   returns. */
static void lose(ui_window* w, const target* t)
{
	ui_control* c = control_of(t);
	ui_input in;
	if (c != NULL)
	{
		c->live &= (uint16_t)~UI_FOCUSED;
		c->live |= (uint16_t)UI_DIRTY;
	}
	ui_core_dirty(w, t->view);
	if (!ui_core_may_ask(w, t->view) && w->blur_count < UI_BLURS)
	{
		ui_blur_rt* b = &w->blurs[w->blur_count];
		w->blur_count += 1;
		b->view = t->view;
		b->generation = t->view->generation;
		b->row = t->row;
		b->element = t->element;
		return;
	}
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_FOCUS;
	in.value = 0;
	(void)give(w, t, &in, (uint16_t)UI_VIA_NONE);
}

void ui_core_run_blurs(ui_window* w)
{
	ui_blur_rt blurs[UI_BLURS];
	uint32_t n = w->blur_count;
	uint32_t i;
	memcpy(blurs, w->blurs, (size_t)n * sizeof blurs[0]);
	w->blur_count = 0;
	ui_core_begin(w);
	for (i = 0; i < n; ++i)
	{
		ui_view* view = NULL;
		uint32_t v;
		target t;
		ui_control* c;
		ui_input in;
		for (v = 0; v < w->view_cap && view == NULL; ++v)
		{
			view = w->views[v] == blurs[i].view ? blurs[i].view : NULL;
		}
		/* A view closed since may be the application's again: it is compared, never read, until found shown. */
		if (view == NULL || view->generation != blurs[i].generation || blurs[i].row >= view->count)
		{
			continue;
		}
		t.view = view;
		t.row = blurs[i].row;
		t.element = blurs[i].element;
		t.base = ui_core_base_of(view, t.row, t.element);
		c = control_of(&t);
		if (c == NULL || (c->live & UI_FOCUSED) != 0)
		{
			continue;
		}
		memset(&in, 0, sizeof in);
		in.kind = (uint16_t)UI_IN_FOCUS;
		in.value = 0;
		(void)give(w, &t, &in, (uint16_t)UI_VIA_NONE);
	}
	ui_core_end(w);
}

static void ime_off(ui_window* w)
{
	const ui_host* h = w->config.host;
	ld_rect none = {0, 0, 0, 0};
	if (w->ime_on != 0)
	{
		w->ime_on = 0;
		if (h->ime != NULL)
		{
			h->ime(h->ctx, w, 0, none, false);
		}
	}
}

static void set_repeat_focus(ui_view* view, uint32_t row, uint32_t element)
{
	uint32_t repeat = ui_core_repeat_of(view, row);
	if (repeat != UINT32_MAX)
	{
		ui_repeat_state* rs = (ui_repeat_state*)ui_core_state((uint8_t*)view, &view->def[repeat]);
		if (rs != NULL)
		{
			rs->focus = element;
		}
	}
}

/* via is UI_VIA_KEY where a key moved the keyboard, on which an edit selects its text. */
static void focus_control(ui_window* w, ui_view* view, uint32_t row, uint32_t element, bool reveal, uint16_t via)
{
	target old;
	target now;
	bool had = focused_target(w, &old);
	ui_view* old_view = w->focus;
	ui_control* c;
	const ui_kind_ops* ops;
	ui_input in;
	const ui_host* h = w->config.host;
	const uint64_t generation = view->generation;
	if (view->window != w || row >= view->count)
	{
		return;
	}
	now.view = view;
	now.row = row;
	now.element = element;
	now.base = ui_core_base_of(view, row, element);
	c = control_of(&now);
	ops = ops_of(&view->def[row]);
	if (c == NULL)
	{
		return;
	}
	if (had && old.view == view && old.row == row && old.element == element && (c->live & UI_FOCUSED) != 0)
	{
		return;
	}
	if (had && (control_of(&old) == NULL || (control_of(&old)->live & UI_FOCUSED) != 0))
	{
		lose(w, &old);
	}
	if (old_view != NULL && old_view != view && old_view->window == w)
	{
		old_view->flags &= ~(uint32_t)UI_VIEW_FOCUS;
		view_focus_event(w, old_view, 0, 0);
	}
	/* What heard the keyboard go may have closed the view, or given the keyboard to another control: that stands. */
	if (!still_in(w, view, generation) ||
	    (focused_target(w, &old) && control_of(&old) != NULL && (control_of(&old)->live & UI_FOCUSED) != 0))
	{
		return;
	}
	view->focus_row = row + 1;
	view->focus = id_of(view, row);
	set_repeat_focus(view, row, element);
	c->live |= (uint16_t)(UI_FOCUSED | UI_DIRTY);
	w->focus = view;
	view->flags |= UI_VIEW_FOCUS;
	ui_core_dirty(w, view);
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_FOCUS;
	in.value = 1;
	(void)give(w, &now, &in, via);
	if (!still_in(w, view, generation) || w->focus != view || view->focus_row != row + 1)
	{
		return;
	}
	if (reveal)
	{
		ui_core_reveal_control(w, view, row, element);
	}
	view_focus_event(w, view, view->focus, 1);
	if (!still_in(w, view, generation) || w->focus != view || view->focus_row != row + 1)
	{
		return;
	}
	if (h->access != NULL)
	{
		h->access(h->ctx, w, (uint32_t)UI_ACCESS_FOCUS, view->index, view->focus, 0);
	}
	if (ops == NULL || (ops->flags & UI_KIND_TEXT_INPUT) == 0)
	{
		ime_off(w);
	}
}

void ui_core_focus(ui_window* w, ui_view* view, uint32_t row, uint32_t element)
{
	focus_control(w, view, row, element, true, (uint16_t)UI_VIA_NONE);
}

void ui_core_default_focus(ui_window* w, ui_view* view)
{
	if (w->focus != NULL || view->window != w || view->surface != 0)
	{
		return;
	}
	w->focus = view;
	view->flags |= UI_VIEW_FOCUS;
	view_focus_event(w, view, 0, 1);
}

void ui_core_blur(ui_window* w, ui_view* view)
{
	target t;
	t.view = view;
	if (ui_core_focused(w, view, &t.row, &t.element, &t.base))
	{
		if (control_of(&t) != NULL && (control_of(&t)->live & UI_FOCUSED) != 0)
		{
			lose(w, &t);
		}
		set_repeat_focus(view, t.row, 0);
	}
	view->focus_row = 0;
	view->focus = 0;
	if (w->focus == view)
	{
		w->focus = NULL;
		view->flags &= ~(uint32_t)UI_VIEW_FOCUS;
		view_focus_event(w, view, 0, 0);
		ime_off(w);
	}
}

/* ---- Walking what takes the keyboard -------------------------------------------------------------------------- */

typedef bool focus_visit_fn(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base);

static uint32_t walk_rows(ui_window* w, ui_view* view, uint32_t first, uint32_t end, uint32_t child_count,
                          uint8_t* base, uint32_t element, bool focusable, focus_visit_fn* fn, void* ctx,
                          bool* stopped);

/* Visits each control of rows [first, end) that can take the keyboard, in Tab order, until fn says stop. */
static bool focus_rows(ui_window* w, ui_view* view, uint32_t first, uint32_t end, uint8_t* base, uint32_t element,
                       focus_visit_fn* fn, void* ctx)
{
	bool stopped = false;
	(void)walk_rows(w, view, first, end, UINT32_MAX, base, element, true, fn, ctx, &stopped);
	return stopped;
}

/* Visits each control of rows [first, end) that shows and is enabled, whether it takes the keyboard or not. */
static bool shown_rows(ui_window* w, ui_view* view, uint32_t first, uint32_t end, uint8_t* base, uint32_t element,
                       focus_visit_fn* fn, void* ctx)
{
	bool stopped = false;
	(void)walk_rows(w, view, first, end, UINT32_MAX, base, element, false, fn, ctx, &stopped);
	return stopped;
}

static uint32_t walk_rows(ui_window* w, ui_view* view, uint32_t first, uint32_t end, uint32_t child_count,
                          uint8_t* base, uint32_t element, bool focusable, focus_visit_fn* fn, void* ctx, bool* stopped)
{
	const ui_def* defs = view->def;
	uint32_t count = view->count;
	uint32_t row = first;
	uint32_t done = 0;
	while (done < child_count && row < end && row < count && !*stopped)
	{
		const ui_def* d = &defs[row];
		const ui_control* c = ui_core_control(base, d);
		uint32_t next;
		if (c != NULL && ((c->flags & UI_HIDDEN) != 0 || (c->live & UI_SHOWN) == 0))
		{
			row = ui_def_next(ui_def_list_make(defs, count), row);
			done += 1;
			continue;
		}
		if (c != NULL &&
		    (focusable ? ui_core_focusable(w, view, row, base)
		               : (c->flags & UI_DISABLED) == 0 && (c->live & UI_LIVE_DISABLED_UP) == 0) &&
		    fn(ctx, view, row, element, base))
		{
			*stopped = true;
			return row + 1;
		}
		if (d->children == 0)
		{
			next = row + 1;
		}
		else if (ui_core_choices(d))
		{
			next = ui_def_next(ui_def_list_make(defs, count), row);
		}
		else if (d->kind == (uint16_t)UI_REPEAT)
		{
			const ui_repeat_state* rs = (const ui_repeat_state*)(const void*)c;
			uint32_t n = rs != NULL ? rs->count : 0;
			uint32_t capacity = ui_core_repeat_capacity(d);
			uint32_t e;
			n = n < capacity ? n : capacity;
			if (n == 0)
			{
				next = ui_def_next(ui_def_list_make(defs, count), row);
			}
			else
			{
				next = row + 1;
				for (e = 0; e < n && !*stopped; ++e)
				{
					next = walk_rows(w, view, row + 1, end, d->children, ui_core_repeat_base(base, d, e), e + 1,
					                 focusable, fn, ctx, stopped);
				}
			}
		}
		else
		{
			next = walk_rows(w, view, row + 1, end, d->children, base, element, focusable, fn, ctx, stopped);
		}
		row = next;
		done += 1;
	}
	return row;
}

/* A UI_CHECK_RADIO, one of a group of rows of their own (controls.h). */
static bool in_group(const ui_view* view, uint32_t row)
{
	return view->def[row].kind == (uint16_t)UI_CHECK && view->def[row].style == UI_CHECK_RADIO;
}

static bool group_chosen(const target* t)
{
	const ui_def* d = &t->view->def[t->row];
	const ui_check_state* s = (const ui_check_state*)ui_core_state(t->base, d);
	if (d->command != 0)
	{
		return (ui_app_command_state(t->view->window->config.tables, d->command) & UI_COMMAND_CHECKED) != 0;
	}
	return s != NULL && s->value == UI_CHECK_ON;
}

typedef struct tab_walk
{
	bool has_current;
	uint32_t current_row;
	uint32_t current_element;
	bool seen;
	bool have_first;
	bool have_prev;
	bool have_before;
	bool have_after;
	target first;
	target last;
	target prev;
	target before;
	target after;
	bool grouped;       /* a group's stop is held until its last member is seen */
	bool group_current; /* the group has the keyboard */
	target group;       /* its chosen member, or its first */
} tab_walk;

static void tab_stop(tab_walk* t, target here, bool current)
{
	if (!t->have_first)
	{
		t->first = here;
		t->have_first = true;
	}
	if (current)
	{
		t->seen = true;
		t->before = t->prev;
		t->have_before = t->have_prev;
	}
	else if (t->seen && !t->have_after)
	{
		t->after = here;
		t->have_after = true;
	}
	t->prev = here;
	t->have_prev = true;
	t->last = here;
}

static void tab_group_end(tab_walk* t)
{
	if (t->grouped)
	{
		t->grouped = false;
		tab_stop(t, t->group, t->group_current);
	}
}

static bool tab_visit(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base)
{
	tab_walk* t = (tab_walk*)ctx;
	const bool current = t->has_current && row == t->current_row && element == t->current_element;
	target here;
	here.view = view;
	here.row = row;
	here.element = element;
	here.base = base;
	if (!in_group(view, row))
	{
		tab_group_end(t);
		tab_stop(t, here, current);
		return false;
	}
	if (t->grouped && view->def[t->group.row].group != view->def[row].group)
	{
		tab_group_end(t);
	}
	if (!t->grouped)
	{
		t->grouped = true;
		t->group_current = current;
		t->group = here;
		return false;
	}
	t->group_current = t->group_current || current;
	if (group_chosen(&here) && !group_chosen(&t->group))
	{
		t->group = here;
	}
	return false;
}

static void walk_view(ui_window* w, ui_view* view, tab_walk* t)
{
	(void)focus_rows(w, view, 0, view->count, (uint8_t*)view, 0, tab_visit, t);
	tab_group_end(t);
}

typedef struct group_walk
{
	uint32_t row; /* the member stepped from */
	uint32_t element;
	uint32_t members; /* of the group being walked */
	bool found;
	bool have_before;
	bool have_after;
	target first;
	target last;
	target before;
	target after;
} group_walk;

static bool group_visit(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base)
{
	group_walk* g = (group_walk*)ctx;
	target here;
	if (!in_group(view, row) || (g->members != 0 && view->def[g->last.row].group != view->def[row].group))
	{
		if (g->found)
		{
			return true;
		}
		g->members = 0;
		if (!in_group(view, row))
		{
			return false;
		}
	}
	here.view = view;
	here.row = row;
	here.element = element;
	here.base = base;
	if (g->members == 0)
	{
		g->first = here;
	}
	if (row == g->row && element == g->element)
	{
		g->found = true;
		g->have_before = g->members != 0;
		g->before = g->last;
	}
	else if (g->found && !g->have_after)
	{
		g->have_after = true;
		g->after = here;
	}
	g->last = here;
	g->members += 1;
	return false;
}

/* The view after (or before) view among the slots, wrapping; null where there is none other. */
static ui_view* next_slot_view(ui_window* w, ui_view* view, bool back)
{
	uint32_t n = w->slot_count;
	uint32_t at = n;
	uint32_t i;
	for (i = 0; i < n; ++i)
	{
		if (w->slots[i].view == view)
		{
			at = i;
		}
	}
	for (i = 1; i <= n; ++i)
	{
		uint32_t k = at == n ? (back ? n - i : i - 1) : (back ? (at + n - i) % n : (at + i) % n);
		ui_view* v = w->slots[k].view;
		if (v != NULL && w->slots[k].shown != 0)
		{
			return v;
		}
	}
	return NULL;
}

static bool tab_move(ui_window* w, bool back)
{
	ui_view* view = w->focus;
	tab_walk t;
	target cur;
	uint32_t guard;
	if (view == NULL)
	{
		view = next_slot_view(w, NULL, back);
		if (view == NULL)
		{
			return false;
		}
	}
	memset(&t, 0, sizeof t);
	if (focused_target(w, &cur) && cur.view == view)
	{
		t.has_current = true;
		t.current_row = cur.row;
		t.current_element = cur.element;
	}
	walk_view(w, view, &t);
	if (back ? t.have_before : t.have_after)
	{
		const target* to = back ? &t.before : &t.after;
		focus_control(w, to->view, to->row, to->element, true, (uint16_t)UI_VIA_KEY);
		return true;
	}
	if (!t.has_current && t.have_first)
	{
		const target* to = back ? &t.last : &t.first;
		focus_control(w, to->view, to->row, to->element, true, (uint16_t)UI_VIA_KEY);
		return true;
	}
	/* Past the view's end: on to the next view that takes the keyboard, a dialog keeping it to itself. */
	if (view->surface == 0)
	{
		ui_view* v = view;
		for (guard = 0; guard < w->slot_count; ++guard)
		{
			tab_walk n;
			v = next_slot_view(w, v, back);
			if (v == NULL)
			{
				break;
			}
			memset(&n, 0, sizeof n);
			walk_view(w, v, &n);
			if (n.have_first)
			{
				const target* to = back ? &n.last : &n.first;
				focus_control(w, to->view, to->row, to->element, true, (uint16_t)UI_VIA_KEY);
				return true;
			}
		}
	}
	if (t.have_first)
	{
		const target* to = back ? &t.last : &t.first;
		focus_control(w, to->view, to->row, to->element, true, (uint16_t)UI_VIA_KEY);
		return true;
	}
	return false;
}

static bool first_visit(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base)
{
	target* t = (target*)ctx;
	t->view = view;
	t->row = row;
	t->element = element;
	t->base = base;
	return true;
}

ui_view* ui_window_focus(const ui_window* w)
{
	return w->focus;
}

void ui_window_set_focus(ui_window* w, ui_view* view)
{
	target t;
	if (view == NULL || view->window != w)
	{
		return;
	}
	ui_core_begin(w);
	ui_core_layout(w);
	t.view = view;
	if (ui_core_focused(w, view, &t.row, &t.element, &t.base) && ui_core_focusable(w, view, t.row, t.base))
	{
		ui_core_focus(w, view, t.row, t.element);
	}
	else if (focus_rows(w, view, 0, view->count, (uint8_t*)view, 0, first_visit, &t))
	{
		ui_core_focus(w, view, t.row, t.element);
	}
	else if (w->focus != view)
	{
		target old;
		ui_view* old_view = w->focus;
		const uint64_t generation = view->generation;
		if (focused_target(w, &old) && control_of(&old) != NULL && (control_of(&old)->live & UI_FOCUSED) != 0)
		{
			lose(w, &old);
		}
		if (old_view != NULL && old_view->window == w)
		{
			old_view->flags &= ~(uint32_t)UI_VIEW_FOCUS;
			view_focus_event(w, old_view, 0, 0);
		}
		if (still_in(w, view, generation))
		{
			w->focus = view;
			view->flags |= UI_VIEW_FOCUS;
			view_focus_event(w, view, 0, 1);
			ime_off(w);
		}
	}
	ui_core_end(w);
}

/* ---- Popups a press lands outside ----------------------------------------------------------------------------- */

/* Whether popup a is b or opened from it, through its submenus. */
static bool popup_within(const ui_window* w, const ui_popup_rt* a, uint32_t b)
{
	uint32_t guard;
	for (guard = 0; a != NULL && guard < 16; ++guard)
	{
		if (a->number == b)
		{
			return true;
		}
		a = a->parent != 0 ? ui_core_popup(w, a->parent) : NULL;
	}
	return false;
}

/* The popup a chain of submenus began with. */
static const ui_popup_rt* root_of(const ui_window* w, const ui_popup_rt* p)
{
	uint32_t guard;
	for (guard = 0; p->parent != 0 && guard < 16; ++guard)
	{
		const ui_popup_rt* parent = ui_core_popup(w, p->parent);
		if (parent == NULL)
		{
			break;
		}
		p = parent;
	}
	return p;
}

/* Closes the menus, lists, pickers, tooltips and bubbles a press on surface is not in. Those the pressed control
   opened stay open: it takes the press and closes them itself, as a dropdown's second press does. */
static void press_outside(ui_window* w, uint32_t surface, const target* t, bool have)
{
	const ui_popup_rt* on = surface != 0 ? ui_core_popup(w, surface) : NULL;
	uint32_t i;
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		const ui_popup_rt* root;
		if (p->used == 0 || p->closing != 0 || p->kind == (uint32_t)UI_POPUP_DIALOG || p->number == surface)
		{
			continue;
		}
		if (on != NULL && (popup_within(w, on, p->number) || popup_within(w, p, on->number)))
		{
			continue;
		}
		root = root_of(w, p);
		if (have && root->owner_view == t->view && root->owner_row == t->row && root->owner_element == t->element)
		{
			continue;
		}
		ui_core_popup_close(w, p->number);
	}
}
/* ---- Splitters of the slots ----------------------------------------------------------------------------------- */

static void slot_bar_hot(ui_window* w, ui_slot_rt* hot)
{
	ui_slot_rt* const slots = w->slots;
	if (slots == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* slot = &slots[i];
		const uint8_t next = slot == hot ? 1 : 0;
		if (slot->bar_hot != next)
		{
			slot->bar_hot = next;
			if (slot->view != NULL)
			{
				ui_core_dirty(w, slot->view);
			}
		}
	}
}

static bool slot_bar_cancel(ui_window* w)
{
	if (w->slot_drag == 0 || w->slot_drag > w->slot_count)
	{
		return false;
	}
	ui_slot_rt* slot = &w->slots[w->slot_drag - 1];
	w->slot_drag = 0;
	slot->dragging = 0;
	ui_window_set_slot_size(w, slot->def->slot, slot->drag_start);
	return true;
}

static bool slot_bar_input(ui_window* w, const ui_input* in)
{
	float s = w->scale > 0.0f ? w->scale : 1.0f;
	ld_pointf p = ui_pointf(in->at.x / s, in->at.y / s);
	uint32_t i;
	if (w->slot_drag != 0 && w->slot_drag <= w->slot_count)
	{
		ui_slot_rt* slot = &w->slots[w->slot_drag - 1];
		uint16_t dock = slot->def->dock;
		bool vertical = dock == UI_TOP || dock == UI_BOTTOM;
		w->cursor_asked = vertical ? (uint32_t)UI_CURSOR_SIZE_V : (uint32_t)UI_CURSOR_SIZE_H;
		if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
		{
			float size;
			switch (dock)
			{
			case UI_TOP: size = p.y - slot->grab - slot->bounds.y; break;
			case UI_BOTTOM: size = slot->bounds.y + slot->bounds.height - (p.y - slot->grab + slot->bar.height); break;
			case UI_LEFT: size = p.x - slot->grab - slot->bounds.x; break;
			default: size = slot->bounds.x + slot->bounds.width - (p.x - slot->grab + slot->bar.width); break;
			}
			slot->size = ui_maxf(1.0f, size);
			w->flags |= UI_WIN_LAYOUT;
			if (slot->view != NULL)
			{
				ui_core_relayout(w, slot->view);
			}
		}
		else if (in->kind == (uint16_t)UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT)
		{
			slot->dragging = 0;
			w->slot_drag = 0;
			slot_bar_hot(w, inside(ui_core_slot_resize_bar(slot), p) ? slot : NULL);
		}
		return true;
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* slot = &w->slots[i];
		ld_rectf bar = ui_core_slot_resize_bar(slot);
		bool vertical;
		if (slot->shown == 0 || bar.width <= 0.0f || bar.height <= 0.0f)
		{
			continue;
		}
		vertical = slot->def->dock == UI_TOP || slot->def->dock == UI_BOTTOM;
		if (!ui_core_slot_scroll_rail(slot))
		{
			bar = vertical ? ui_rectf(bar.x, bar.y - 2.0f, bar.width, bar.height + 4.0f)
			               : ui_rectf(bar.x - 2.0f, bar.y, bar.width + 4.0f, bar.height);
		}
		if (!inside(bar, p))
		{
			continue;
		}
		if (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_DOWN)
		{
			slot_bar_hot(w, slot);
		}
		w->cursor_asked = vertical ? (uint32_t)UI_CURSOR_SIZE_V : (uint32_t)UI_CURSOR_SIZE_H;
		if (in->kind == (uint16_t)UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
		{
			slot->dragging = 1;
			slot->drag_start = slot->size;
			slot->grab = vertical ? p.y - slot->bar.y : p.x - slot->bar.x;
			w->slot_drag = i + 1;
		}
		return in->kind == (uint16_t)UI_IN_POINTER_DOWN || in->kind == (uint16_t)UI_IN_POINTER_MOVE;
	}
	slot_bar_hot(w, NULL);
	return false;
}

/* ---- The pointer ---------------------------------------------------------------------------------------------- */

static void leave_menu_mode(ui_window* w, uint16_t via);

static void context_event(ui_window* w, ui_view* view, const target* t, bool have, ld_pointf at, uint16_t via)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_CONTEXT;
	e.via = via;
	e.id = have ? id_of(view, t->row) : 0;
	e.item = have && t->element != 0 ? (uint64_t)(t->element - 1) : 0;
	e.in.point = at;
	(void)ui_core_call(w, view, &e, NULL);
}

static bool inside_px(ld_rect r, ld_pointf p)
{
	return p.x >= (float)r.left && p.y >= (float)r.top && p.x < (float)r.right && p.y < (float)r.bottom;
}

/* The pointer as it is over the window's surfaces. The platform holds a press's pointer to the surface it began on,
   in that surface's pixels, until its release, wherever it goes: a point that lies over another of the window's
   surfaces - a popup, or the window under one - is given to that one, as a person dragging into an open menu means. */
static ui_input retargeted(const ui_window* w, const ui_input* given)
{
	ui_input in = *given;
	ld_pointf px;
	const ui_popup_rt* own = in.surface != 0 ? ui_core_popup(w, in.surface) : NULL;
	uint32_t best = 0;
	uint32_t best_order = 0;
	uint32_t i;
	if (in.kind == (uint16_t)UI_IN_POINTER_LEAVE || (in.surface != 0 && own == NULL))
	{
		return in;
	}
	px = across_surfaces(w, in.surface, 0, in.at);
	for (i = 0; i < w->config.popups; ++i)
	{
		const ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->closing == 0 && p->opened != 0 && p->view != NULL &&
		    p->kind != (uint32_t)UI_POPUP_TOOLTIP && p->order > best_order && inside_px(p->bounds, px))
		{
			best = p->number;
			best_order = p->order;
		}
	}
	if (best != 0)
	{
		in.at = across_surfaces(w, 0, best, px);
		in.surface = best;
	}
	else if (in.surface != 0)
	{
		in.at = px;
		in.surface = 0;
	}
	return in;
}

static bool notify_view_pointer(ui_window* w, ui_view* view, const ui_input* in, ld_pointf dips, uint16_t via)
{
	ui_event e;
	if (view == NULL || view->window != w || view->fn == NULL || view->fn == ui_core_popup_fn || view->count == 0 ||
	    (view->def[0].flags & (uint64_t)UI_POINTER) == 0)
	{
		return false;
	}
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_POINTER;
	e.via = via;
	e.id = 0;
	e.in.input = *in;
	e.in.input.at = dips;
	return ui_core_call(w, view, &e, NULL) == UI_DONE;
}

static bool canvas_wants_bit(const target* t, uint32_t bit)
{
	const ui_def* d = &t->view->def[t->row];
	const ui_canvas_state* s;
	if (d->kind != (uint16_t)UI_CANVAS)
	{
		return false;
	}
	s = (const ui_canvas_state*)ui_core_state(t->base, d);
	return s != NULL && (s->wants & bit) != 0;
}

static bool pointer(ui_window* w, const ui_input* given)
{
	ui_input moved = retargeted(w, given);
	const ui_input* in = &moved;
	uint16_t via = in->via != 0 ? in->via : (uint16_t)UI_VIA_POINTER;
	ui_input local = *in;
	ld_pointf dips = {0.0f, 0.0f};
	ui_view* view;
	hit_walk hw;
	target t;
	bool have = false;
	bool took = false;
	memset(&t, 0, sizeof t);
	memset(&hw, 0, sizeof hw);
	w->pointer_surface = in->surface;
	w->pointer = in->at;
	if (in->kind == (uint16_t)UI_IN_POINTER_LEAVE)
	{
		slot_bar_hot(w, NULL);
		if (w->capture == NULL)
		{
			set_hot(w, NULL, via);
		}
		if (w->pointer_view != NULL)
		{
			ui_view* left = w->pointer_view;
			w->pointer_view = NULL;
			(void)notify_view_pointer(w, left, in, ui_pointf(0.0f, 0.0f), via);
		}
		ui_core_tooltip_hide(w);
		w->cursor_asked = UI_CURSOR_ARROW;
		apply_cursor(w);
		return false;
	}
	w->cursor_asked = UI_CURSOR_ARROW;
	view = view_at(w, in->surface, in->at, &dips);
	if (view != NULL && !ui_core_view_blocked(w, view))
	{
		have = hit_chain(view, dips, &hw, &t);
	}
	if (in->kind == (uint16_t)UI_IN_POINTER_DOWN)
	{
		ui_core_tooltip_hide(w);
		w->press_at = in->at;
		w->press_button = in->button;
		w->press_taken = 0;
		w->press_time = w->now;
		press_outside(w, in->surface, &t, have);
		if (in->surface == 0 && !(have && t.view->def[t.row].kind == (uint16_t)UI_MENU_BAR))
		{
			leave_menu_mode(w, via);
		}
	}
	/* A splitter between slots */
	if (in->surface == 0 && w->capture == NULL && w->slot_drag == 0 && slot_bar_input(w, in))
	{
		set_hot(w, NULL, via);
		apply_cursor(w);
		return true;
	}
	if (w->slot_drag != 0)
	{
		(void)slot_bar_input(w, in);
		apply_cursor(w);
		return true;
	}
	/* What a press holds */
	{
		target held;
		if (capture_target(w, &held))
		{
			ui_popup_rt* custom = w->capture_popup != 0 ? ui_core_popup(w, w->capture_popup) : NULL;
			if (custom != NULL && custom->view != NULL && custom->closing == 0)
			{
				local.at = dips_in(w, custom->view, in->surface, in->at);
				took = ui_core_custom_give(w, custom, &local, via);
			}
			else
			{
				local.at = dips_in(w, held.view, in->surface, in->at);
				took = give(w, &held, &local, via);
			}
			if (in->kind == (uint16_t)UI_IN_POINTER_UP)
			{
				release(w);
				if (!took && in->button == UI_POINTER_RIGHT && w->press_taken == 0)
				{
					context_event(w, held.view, &held, true, local.at, via);
				}
			}
			apply_cursor(w);
			return true;
		}
	}
	if (view == NULL)
	{
		if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
		{
			set_hot(w, NULL, via);
			if (w->pointer_view != NULL)
			{
				ui_input leave;
				ui_view* left = w->pointer_view;
				memset(&leave, 0, sizeof leave);
				leave.kind = (uint16_t)UI_IN_POINTER_LEAVE;
				leave.via = via;
				w->pointer_view = NULL;
				(void)notify_view_pointer(w, left, &leave, ui_pointf(0.0f, 0.0f), via);
			}
			apply_cursor(w);
		}
		return false;
	}
	if (ui_core_view_blocked(w, view))
	{
		return true;
	}
	local.at = dips;
	const uint64_t generation = view->generation;
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
		set_hot(w, have ? &t : NULL, via);
		if (w->pointer_view != view)
		{
			if (w->pointer_view != NULL)
			{
				ui_input leave;
				ui_view* left = w->pointer_view;
				memset(&leave, 0, sizeof leave);
				leave.kind = (uint16_t)UI_IN_POINTER_LEAVE;
				leave.via = via;
				w->pointer_view = NULL;
				(void)notify_view_pointer(w, left, &leave, ui_pointf(0.0f, 0.0f), via);
			}
			if (!still_in(w, view, generation))
			{
				apply_cursor(w);
				return true;
			}
			w->pointer_view = view;
		}
		w->tooltip_said = 0;
		took = have && give_up_chain(w, view, &hw, &local, via, NULL);
		if (!still_in(w, view, generation))
		{
			apply_cursor(w);
			return true;
		}
		if (!(have && canvas_wants_bit(&t, (uint32_t)UI_CANVAS_HOVER)) &&
		    notify_view_pointer(w, view, &local, dips, via))
		{
			took = true;
		}
		if (w->tooltip_said == 0 && w->tooltip_subject != 0 &&
		    (w->tooltip_value == UI_TOOLTIP_MINIMAP_SECTION || !inside(w->tooltip_area, dips)))
		{
			/* The pointer left what the tooltip was of: it goes, and the wait starts again. */
			w->tooltip_subject = 0;
			w->tooltip_value = 0;
			w->tooltip_view = 0;
			w->hover_since = w->now;
			ui_core_tooltip_hide(w);
		}
		apply_cursor(w);
		return took;
	case UI_IN_POINTER_DOWN:
	{
		target focus_to;
		bool focus_found = false;
		bool leaves_focus = false;
		if (notify_view_pointer(w, view, &local, dips, via))
		{
			apply_cursor(w);
			return true;
		}
		if (!still_in(w, view, generation))
		{
			apply_cursor(w);
			return true;
		}
		memset(&focus_to, 0, sizeof focus_to);
		set_hot(w, have ? &t : NULL, via);
		if (have && still_in(w, view, generation))
		{
			/* The keyboard goes to the nearest control that takes it, before the press. */
			uint32_t ci = hw.chain_len;
			while (ci-- > 0)
			{
				uint8_t* cbase = (uint8_t*)view + hw.chain[ci].base;
				const ui_control* c = ui_core_control(cbase, &view->def[hw.chain[ci].row]);
				leaves_focus = leaves_focus || (c != NULL && (c->flags & UI_NO_FOCUS) != 0);
				if (ui_core_focusable(w, view, hw.chain[ci].row, cbase))
				{
					focus_to.view = view;
					focus_to.row = hw.chain[ci].row;
					focus_to.element = hw.chain[ci].element;
					focus_to.base = cbase;
					focus_found = true;
					break;
				}
			}
		}
		/* A press in a menu's, a list's or a picker's rows leaves the keyboard with the control that opened them. */
		if (view->fn != ui_core_popup_fn)
		{
			if (focus_found)
			{
				focus_control(w, focus_to.view, focus_to.row, focus_to.element, false, (uint16_t)UI_VIA_NONE);
			}
			else if (w->focus != view && (!leaves_focus || w->focus == NULL))
			{
				/* A toolbar's button leaves the keyboard in the view that has it, not in the toolbar's first field. */
				ui_window_set_focus(w, view);
			}
		}
		if (!still_in(w, view, generation))
		{
			apply_cursor(w);
			return true;
		}
		took = have && give_up_chain(w, view, &hw, &local, via, NULL);
		w->press_taken = took ? 1u : 0u;
		apply_cursor(w);
		return took;
	}
	case UI_IN_POINTER_UP:
		took = have && give_up_chain(w, view, &hw, &local, via, NULL);
		if (!took && in->button == UI_POINTER_RIGHT && w->press_taken == 0 && still_in(w, view, generation))
		{
			context_event(w, view, &t, have, dips, via);
			took = true;
		}
		apply_cursor(w);
		return took;
	default: return false;
	}
}

static bool wheel(ui_window* w, const ui_input* in)
{
	uint16_t via = in->via != 0 ? in->via : (uint16_t)UI_VIA_POINTER;
	ui_input local = *in;
	ld_pointf dips;
	ui_view* view = view_at(w, in->surface, in->at, &dips);
	hit_walk hw;
	target t;
	float s;
	ui_core_tooltip_hide(w);
	if (view == NULL || ui_core_view_blocked(w, view) || !hit_chain(view, dips, &hw, &t))
	{
		return false;
	}
	s = view->scale > 0.0f ? view->scale : 1.0f;
	local.at = dips;
	if (in->kind == (uint16_t)UI_IN_WHEEL)
	{
		local.delta = ui_pointf(in->delta.x / s, in->delta.y / s);
	}
	if (give_up_chain(w, view, &hw, &local, via, NULL))
	{
		return true;
	}
	if (!canvas_wants_bit(&t, (uint32_t)UI_CANVAS_WHEEL))
	{
		return notify_view_pointer(w, view, &local, dips, via);
	}
	return false;
}

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

/* Acts on a control as the agent would - a press, a toggle, a choice by its id - through its kind, or the core. */
static bool press_target(ui_window* w, const target* t, uint32_t kind, double number, uint16_t via)
{
	const ui_def* d = &t->view->def[t->row];
	const ui_kind_ops* ops = ops_of(d);
	void* state = ui_core_state(t->base, d);
	ui_input_ctx ic;
	ui_action a;
	dd_status st = DD_UNSUPPORTED;
	if (state == NULL || disabled(w, t))
	{
		return false;
	}
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = via;
	a.view = t->view->index;
	a.id = d->id;
	a.number = number;
	ui_core_input_ctx(w, t->view, t->row, ui_core_block_at(t->view, t->base), t->element, via, &ic);
	if (ops != NULL && ops->act != NULL)
	{
		st = ops->act(&ic, d, state, &a);
	}
	if (st == DD_UNSUPPORTED)
	{
		st = ui_core_act_default(&ic, d, state, &a);
	}
	return st == DD_OK;
}

typedef struct flag_walk
{
	uint64_t flag;
	bool found;
	target t;
} flag_walk;

static bool flag_visit(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base)
{
	flag_walk* f = (flag_walk*)ctx;
	const ui_control* c = ui_core_control(base, &view->def[row]);
	if (view->def[row].kind == (uint16_t)UI_BUTTON && c != NULL && (c->flags & f->flag) != 0)
	{
		f->t.view = view;
		f->t.row = row;
		f->t.element = element;
		f->t.base = base;
		f->found = true;
		return true;
	}
	return false;
}

/* Enter presses the view's UI_PRIMARY button, Escape its UI_CANCEL. */
static bool default_button(ui_window* w, uint64_t flag, uint16_t via)
{
	flag_walk f;
	ui_view* view = w->focus;
	if (view == NULL)
	{
		return false;
	}
	memset(&f, 0, sizeof f);
	f.flag = flag;
	(void)shown_rows(w, view, 0, view->count, (uint8_t*)view, 0, flag_visit, &f);
	return f.found && press_target(w, &f.t, (uint32_t)UI_DO_PRESS, -1.0, via);
}

/* Offers an input to each menu bar of the window's views - to those in menu mode alone where in_mode says so - until
   one takes it. */
static bool offer_bars(ui_window* w, const ui_input* in, uint16_t via, bool in_mode)
{
	uint32_t i;
	for (i = 0; i < w->config.slots; ++i)
	{
		ui_view* view = i < w->slot_count ? w->slots[i].view : NULL;
		uint32_t row;
		if (view == NULL || w->slots[i].shown == 0 || ui_core_view_blocked(w, view))
		{
			continue;
		}
		for (row = 0; row < view->count; ++row)
		{
			target t;
			const ui_menu_bar_state* s;
			if (view->def[row].kind != (uint16_t)UI_MENU_BAR || view->def[row].state == 0)
			{
				continue;
			}
			s = (const ui_menu_bar_state*)ui_core_state((uint8_t*)view, &view->def[row]);
			if (in_mode && (s == NULL || s->keyboard == 0))
			{
				continue;
			}
			t.view = view;
			t.row = row;
			t.element = 0;
			t.base = (uint8_t*)view;
			if (!disabled(w, &t) && give(w, &t, in, via))
			{
				return true;
			}
		}
	}
	return false;
}

/* Offers a key to each menu bar of the window's views: Alt, F10 and Alt with a letter work them without the
   keyboard. */
static bool menu_bars(ui_window* w, const ui_input* in, uint16_t via)
{
	bool wants = in->kind == (uint16_t)UI_IN_KEY_UP
	                 ? in->key == UI_KEY_ALT
	                 : (in->mods & UI_MOD_ALT) != 0 || in->key == UI_KEY_ALT || in->key == UI_KEY_F1 + 9;
	return wants && offer_bars(w, in, via, false);
}

/* A menu bar in menu mode, from Alt or F10, leaves it as the keyboard would leave it: a press elsewhere, the window
   losing the keyboard. The control with the keyboard keeps it throughout, as it does in the system's menu mode. */
static void leave_menu_mode(ui_window* w, uint16_t via)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_FOCUS;
	in.value = 0;
	(void)offer_bars(w, &in, via, true);
}

typedef struct mnemonic_walk
{
	ui_window* w;
	uint16_t key;
	bool label_hit;
	bool found;
	uint32_t choice; /* the choice row whose letter it is, of a radio, a dropdown or tabs; UINT32_MAX: none */
	target t;
} mnemonic_walk;

static uint16_t letter_of(ui_window* w, ui_view* view, uint32_t row, uint8_t* base, uint32_t element)
{
	ui_ctx c;
	uint8_t storage[128];
	ui_core_ctx(w, view, row, ui_core_block_at(view, base), element, &c);
	return ui_mnemonic_parse(ui_def_label(&c, &view->def[row]), dd_slice_u8_make(storage, sizeof storage)).key;
}

static bool mnemonic_visit(void* ctx, ui_view* view, uint32_t row, uint32_t element, uint8_t* base)
{
	mnemonic_walk* m = (mnemonic_walk*)ctx;
	const ui_def* d = &view->def[row];
	if (!m->label_hit && d->kind == (uint16_t)UI_LABEL)
	{
		/* A label's letter is the next pass's. */
		return false;
	}
	m->t.view = view;
	m->t.row = row;
	m->t.element = element;
	m->t.base = base;
	if (m->label_hit || letter_of(m->w, view, row, base, element) == m->key)
	{
		/* A label's letter takes the keyboard to the control after it. */
		m->found = true;
		return true;
	}
	if (ui_core_choices(d))
	{
		/* A tab strip's hidden tabs have no letter. */
		const ui_tabs_state* tabs = d->kind == (uint16_t)UI_TABS ? (const ui_tabs_state*)ui_core_state(base, d) : NULL;
		uint32_t child = row + 1;
		uint32_t i;
		for (i = 0; i < d->children && child < view->count;
		     ++i, child = ui_def_next(ui_def_list_make(view->def, view->count), child))
		{
			if (tabs != NULL && i < 32 && (tabs->hidden >> i & 1u) != 0)
			{
				continue;
			}
			if (letter_of(m->w, view, child, base, element) == m->key)
			{
				m->choice = child;
				m->found = true;
				return true;
			}
		}
	}
	return false;
}

/* Alt and a letter in a view: the control whose label marks it is pressed, toggled or chosen, or takes the keyboard;
   a label's letter gives it to the control after the label. */
static bool mnemonic_in(ui_window* w, ui_view* view, uint16_t key, uint16_t via)
{
	mnemonic_walk m;
	uint32_t row;
	memset(&m, 0, sizeof m);
	m.w = w;
	m.key = key;
	m.choice = UINT32_MAX;
	(void)shown_rows(w, view, 0, view->count, (uint8_t*)view, 0, mnemonic_visit, &m);
	for (row = 0; row < view->count && !m.found; ++row)
	{
		if (view->def[row].kind == (uint16_t)UI_LABEL && ui_core_repeat_of(view, row) == UINT32_MAX &&
		    letter_of(w, view, row, (uint8_t*)view, 0) == key)
		{
			m.label_hit = true;
			(void)focus_rows(w, view, row + 1, view->count, (uint8_t*)view, 0, mnemonic_visit, &m);
		}
	}
	if (!m.found)
	{
		return false;
	}
	if (m.choice != UINT32_MAX)
	{
		ui_core_focus(w, m.t.view, m.t.row, m.t.element);
		return press_target(w, &m.t, (uint32_t)UI_DO_SELECT, (double)view->def[m.choice].id, via);
	}
	if (!m.label_hit)
	{
		switch (view->def[m.t.row].kind)
		{
		case UI_BUTTON: return press_target(w, &m.t, (uint32_t)UI_DO_PRESS, -1.0, via);
		case UI_CHECK:
			ui_core_focus(w, m.t.view, m.t.row, m.t.element);
			return press_target(w, &m.t, (uint32_t)UI_DO_TOGGLE, -1.0, via);
		default: break;
		}
	}
	if (ui_core_focusable(w, m.t.view, m.t.row, m.t.base))
	{
		focus_control(w, m.t.view, m.t.row, m.t.element, true, via);
	}
	return true;
}

/* The focused view's letters first, then each other view's but a dialog's, which keeps its own. */
static bool mnemonic(ui_window* w, uint16_t key, uint16_t via)
{
	ui_view* focus = w->focus;
	uint32_t i;
	if (focus != NULL && !ui_core_view_blocked(w, focus) && mnemonic_in(w, focus, key, via))
	{
		return true;
	}
	if (focus != NULL && focus->surface != 0)
	{
		return false;
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_view* v = w->slots[i].view;
		if (v == NULL || v == focus || w->slots[i].shown == 0 || ui_core_view_blocked(w, v))
		{
			continue;
		}
		if (mnemonic_in(w, v, key, via))
		{
			return true;
		}
	}
	return false;
}
static bool command_key(ui_window* w, const ui_input* in, uint16_t via)
{
	uint16_t key = (uint16_t)(in->key & UI_KEY_MASK);
	uint16_t chord = ui_key_chord(in);
	const ui_app_def* tables = w->config.tables;
	bool first = false;
	uint32_t command;
	uint8_t state;
	const ui_command* c;
	if (key == 0 || key == UI_KEY_SHIFT || key == UI_KEY_CONTROL || key == UI_KEY_ALT)
	{
		return false;
	}
	command = ui_core_command_for_key(tables, chord, w->chord, &first);
	if (w->chord != 0)
	{
		/* The second key of a chord: taken, whether it finishes one or not. */
		w->chord = 0;
		if (command == 0)
		{
			return true;
		}
	}
	else if (first)
	{
		w->chord = chord;
		return true;
	}
	if (command == 0)
	{
		return false;
	}
	c = ui_app_command(tables, command);
	if (c != NULL && (c->flags & UI_COMMAND_NO_REPEAT) != 0 && (in->mods & UI_MOD_REPEAT) != 0)
	{
		return true;
	}
	state = ui_app_command_state(tables, command);
	if ((state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0)
	{
		return true;
	}
	if (command >= (uint32_t)UI_CMD_FIRST && command <= (uint32_t)UI_CMD_LAST && !ui_core_can_run(w, command))
	{
		return false;
	}
	/* Behind a modal dialog the window takes no keys, as a system dialog disables its owner: the dialog hears the
	   command and ui's own run in it, but the window never runs one keyed there - Delete deleting what lies behind
	   the dialog - and the keyboard does not move to a view behind it. */
	if (ui_core_modal(w))
	{
		if (command != (uint32_t)UI_CMD_NEXT_VIEW && w->focus != NULL && !ui_core_view_blocked(w, w->focus))
		{
			ui_core_command(w, w->focus, 0, command, 0, via, false);
		}
		return true;
	}
	ui_core_command(w, w->focus, 0, command, 0, via, true);
	return true;
}

static bool key_event(ui_window* w, const ui_input* in, uint16_t via)
{
	ui_event e;
	target t;
	const bool modal = ui_core_modal(w);
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_KEY;
	e.via = via;
	e.id = focused_target(w, &t) ? id_of(t.view, t.row) : 0;
	e.in.input = *in;
	if (w->focus != NULL && !(modal && ui_core_view_blocked(w, w->focus)) &&
	    ui_core_call(w, w->focus, &e, NULL) != UI_DEFAULT)
	{
		return true;
	}
	/* Behind a modal dialog the window hears no keys: a digit would rate, an arrow move, what lies behind it. */
	return !modal && ui_core_call_window(w, &e, NULL) != UI_DEFAULT;
}

/* Whether the control takes every key while it has the keyboard. */
static bool all_keys(const target* t)
{
	const ui_def* d = &t->view->def[t->row];
	const ui_kind_ops* ops = ops_of(d);
	if (ops != NULL && (ops->flags & UI_KIND_ALL_KEYS) != 0)
	{
		return true;
	}
	if (d->kind == (uint16_t)UI_CANVAS)
	{
		const ui_canvas_state* cs = (const ui_canvas_state*)ui_core_state(t->base, d);
		return cs != NULL && (cs->wants & UI_CANVAS_KEYS) != 0;
	}
	return false;
}

/* A key while a menu is open: the menu's, then - for a menu bar's menu - the bar's, as Left and Right move along it. */
static bool menu_key(ui_window* w, uint32_t top, const ui_input* in, uint16_t via)
{
	ui_popup_rt* p = ui_core_popup(w, top);
	if (p == NULL || p->view == NULL)
	{
		return false;
	}
	if (ui_core_give(w, p->view, 0, 0, (uint8_t*)p->view, in, via))
	{
		return true;
	}
	if (p->parent == 0 && p->owner_view != NULL && p->owner_view->window == w && p->owner_row < p->owner_view->count &&
	    p->owner_view->def[p->owner_row].kind == (uint16_t)UI_MENU_BAR)
	{
		target owner;
		owner.view = p->owner_view;
		owner.row = p->owner_row;
		owner.element = p->owner_element;
		owner.base = ui_core_base_of(owner.view, owner.row, owner.element);
		if (give(w, &owner, in, via))
		{
			return true;
		}
	}
	if (in->kind == (uint16_t)UI_IN_KEY_DOWN && in->key == UI_KEY_ESCAPE)
	{
		ui_core_popup_close(w, top);
	}
	return true;
}

static bool key(ui_window* w, const ui_input* in)
{
	uint16_t via = in->via != 0 ? in->via : (uint16_t)UI_VIA_KEY;
	uint32_t top = ui_core_popup_top(w);
	target t;
	bool plain = (in->mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META)) == 0;
	ui_core_tooltip_hide(w);
	if (in->kind == (uint16_t)UI_IN_KEY_DOWN && in->key == UI_KEY_ESCAPE)
	{
		if (slot_bar_cancel(w))
		{
			return true;
		}
		if (capture_target(w, &t) && t.view->def[t.row].kind == (uint16_t)UI_SPLIT && give(w, &t, in, via))
		{
			return true;
		}
	}
	if (top != 0)
	{
		return menu_key(w, top, in, via);
	}
	if (ui_core_list_key(w, in, via))
	{
		return true;
	}
	/* In menu mode the bar's titles have every key, before the control with the keyboard. */
	if (offer_bars(w, in, via, true))
	{
		return true;
	}
	if (focused_target(w, &t) && !disabled(w, &t))
	{
		if (all_keys(&t))
		{
			/* A canvas has first refusal; keys it leaves can still reach the menu bar and commands.
			   A terminal's cells keep every key. */
			if (give(w, &t, in, via) || key_event(w, in, via))
			{
				return true;
			}
			return t.view->def[t.row].kind == (uint16_t)UI_CANVAS &&
			       (menu_bars(w, in, via) || (in->kind == (uint16_t)UI_IN_KEY_DOWN && command_key(w, in, via)));
		}
		if (give_up(w, &t, in, via, NULL))
		{
			return true;
		}
	}
	if (in->kind == (uint16_t)UI_IN_KEY_UP)
	{
		return menu_bars(w, in, via) || key_event(w, in, via);
	}
	if (in->kind != (uint16_t)UI_IN_KEY_DOWN)
	{
		return false;
	}
	if (in->key == UI_KEY_TAB && plain)
	{
		return tab_move(w, (in->mods & UI_MOD_SHIFT) != 0);
	}
	if (in->key == UI_KEY_ENTER && plain && default_button(w, UI_PRIMARY, via))
	{
		return true;
	}
	if (in->key == UI_KEY_ESCAPE && plain && default_button(w, UI_CANCEL, via))
	{
		return true;
	}
	if (menu_bars(w, in, via))
	{
		return true;
	}
	if ((in->mods & UI_MOD_ALT) != 0 && (in->mods & (UI_MOD_CTRL | UI_MOD_META)) == 0 &&
	    ((in->key >= 'A' && in->key <= 'Z') || (in->key >= '0' && in->key <= '9')) && mnemonic(w, in->key, via))
	{
		return true;
	}
	if (command_key(w, in, via))
	{
		return true;
	}
	return key_event(w, in, via);
}

static bool text_input(ui_window* w, const ui_input* in)
{
	uint16_t via = in->via != 0 ? in->via : (uint16_t)UI_VIA_KEY;
	uint32_t top = ui_core_popup_top(w);
	target t;
	if (top != 0)
	{
		ui_popup_rt* p = ui_core_popup(w, top);
		return p != NULL && p->view != NULL && ui_core_give(w, p->view, 0, 0, (uint8_t*)p->view, in, via);
	}
	return focused_target(w, &t) && !disabled(w, &t) && give(w, &t, in, via);
}

/* ---- Drags from outside --------------------------------------------------------------------------------------- */

static bool drop_target_chain(ui_window* w, ui_view* view, const hit_walk* h, target* out)
{
	uint32_t i = h->chain_len;
	while (i-- > 0)
	{
		target at;
		const ui_control* c;
		at.view = view;
		at.row = h->chain[i].row;
		at.element = h->chain[i].element;
		at.base = (uint8_t*)view + h->chain[i].base;
		c = control_of(&at);
		if (c != NULL && (c->flags & UI_DROP) != 0 && !disabled(w, &at))
		{
			*out = at;
			return true;
		}
	}
	return false;
}

enum
{
	EFFECTS_ALL = UI_EFFECT_COPY | UI_EFFECT_MOVE | UI_EFFECT_LINK
};

/* One effect of those asked that the source allows: a copy before a move before a link; none where it allows none. */
static uint32_t one_effect(uint32_t asked, uint32_t allowed)
{
	uint32_t e = asked & allowed;
	if ((e & UI_EFFECT_COPY) != 0)
	{
		return UI_EFFECT_COPY;
	}
	if ((e & UI_EFFECT_MOVE) != 0)
	{
		return UI_EFFECT_MOVE;
	}
	return (e & UI_EFFECT_LINK) != 0 ? (uint32_t)UI_EFFECT_LINK : (uint32_t)UI_EFFECT_NONE;
}

static void drag_out_of_target(ui_window* w, const ui_input* in, uint16_t via)
{
	if (w->drag_over != NULL && w->drag_over->window == w && w->drag_row < w->drag_over->count)
	{
		target last;
		last.view = w->drag_over;
		last.row = w->drag_row;
		last.element = w->drag_element;
		last.base = ui_core_base_of(last.view, last.row, last.element);
		ui_input leave = *in;
		leave.kind = (uint16_t)UI_IN_DRAG_LEAVE;
		(void)give(w, &last, &leave, via);
	}
	w->drag_over = NULL;
}

static bool drag_in(ui_window* w, const ui_input* in)
{
	uint16_t via = in->via != 0 ? in->via : (uint16_t)UI_VIA_POINTER;
	ui_input local = *in;
	ld_pointf dips = {0.0f, 0.0f};
	ui_view* view = view_at(w, in->surface, in->at, &dips);
	hit_walk hw;
	target dt;
	bool have = view != NULL && !ui_core_view_blocked(w, view) && hit_const(view, dips, &hw);
	bool drop = in->kind == (uint16_t)UI_IN_DROP;
	uint32_t allowed;
	uint32_t agreed;
	ui_event e;
	/* What the source allows: what this input says, else what its drag's entering said, else all three. */
	if (in->kind == (uint16_t)UI_IN_DRAG_ENTER)
	{
		w->drag_allowed = 0;
		w->drag_effect = 0;
	}
	allowed = (in->effects & (uint32_t)EFFECTS_ALL) != 0 ? in->effects & (uint32_t)EFFECTS_ALL
	          : w->drag_allowed != 0                     ? w->drag_allowed
	                                                     : (uint32_t)EFFECTS_ALL;
	w->drag_allowed = allowed;
	local.effects = allowed;
	/* The drop has what the last drag-over agreed unless what takes it says otherwise. */
	agreed = in->drop_image != NULL        ? 0
	         : drop && w->drag_effect != 0 ? w->drag_effect
	                                       : one_effect((uint32_t)EFFECTS_ALL, allowed);
	if (in->kind == (uint16_t)UI_IN_DRAG_LEAVE)
	{
		drag_out_of_target(w, in, via);
		w->drag_effect = 0;
		return true;
	}
	if (!have)
	{
		drag_out_of_target(w, in, via);
		w->drag_effect = 0;
		return false;
	}
	local.at = dips;
	{
		target taker;
		const uint64_t generation = view->generation;
		/* A control that takes it may say what it would do, or did (ui_input_drop_effect). */
		w->drag_effect = agreed;
		if (give_up_chain(w, view, &hw, &local, via, &taker))
		{
			if (w->drag_over != taker.view || w->drag_row != taker.row)
			{
				const uint32_t effect = w->drag_effect;
				drag_out_of_target(w, in, via);
				w->drag_effect = effect;
			}
			w->drag_effect = one_effect(w->drag_effect, allowed);
			/* A view closed as it heard the drag is no longer what the drag is over. */
			w->drag_over = drop || !still_in(w, view, generation) ? NULL : taker.view;
			w->drag_row = taker.row;
			w->drag_element = taker.element;
			return true;
		}
		if (!still_in(w, view, generation))
		{
			drag_out_of_target(w, in, via);
			w->drag_effect = 0;
			return false;
		}
	}
	if (!drop_target_chain(w, view, &hw, &dt))
	{
		drag_out_of_target(w, in, via);
		w->drag_effect = 0;
		return false;
	}
	if (w->drag_over != dt.view || w->drag_row != dt.row)
	{
		drag_out_of_target(w, in, via);
	}
	w->drag_over = dt.view;
	w->drag_row = dt.row;
	w->drag_element = dt.element;
	memset(&e, 0, sizeof e);
	e.via = via;
	e.id = id_of(dt.view, dt.row);
	e.item = dt.element != 0 ? (uint64_t)(dt.element - 1) : 0;
	e.in.drop.paths = in->paths;
	e.in.drop.image = in->drop_image;
	e.in.drop.text = in->text;
	e.in.drop.at = dips;
	e.in.drop.effects = allowed;
	e.in.drop.mods = in->mods;
	e.in.drop.local = w->drag_source != NULL;
	e.type = drop ? (uint16_t)UI_EV_DROP : (uint16_t)UI_Q_DROP;
	{
		/* The view answers what may land, and at the drop may answer what it did. */
		ui_reply* r = ui_core_reply(w, e.type);
		uint32_t answer = ui_core_call(w, dt.view, &e, r);
		w->drag_effect = one_effect(answer == UI_ANSWERED ? ui_answer_effect(r) : agreed, allowed);
	}
	if (drop)
	{
		w->drag_over = NULL;
		return true;
	}
	return w->drag_effect != 0;
}

/* ---- The input ------------------------------------------------------------------------------------------------ */

bool ui_window_input(ui_window* w, const ui_input* in)
{
	bool took = false;
	ui_core_begin(w);
	if (in->time > w->now)
	{
		w->now = in->time;
	}
	/* Input is hit against the layout about to be drawn. */
	ui_core_layout(w);
	switch ((ui_input_kind)in->kind)
	{
	case UI_IN_POINTER_MOVE:
	case UI_IN_POINTER_DOWN:
	case UI_IN_POINTER_UP:
	case UI_IN_POINTER_LEAVE: took = pointer(w, in); break;
	case UI_IN_WHEEL:
	case UI_IN_ZOOM: took = wheel(w, in); break;
	case UI_IN_KEY_DOWN:
	case UI_IN_KEY_UP: took = key(w, in); break;
	case UI_IN_TEXT:
	case UI_IN_COMPOSE: took = text_input(w, in); break;
	case UI_IN_FOCUS:
	{
		/* A native dialog takes focus from its owner but shares the owner's UI clock and active state. */
		const ui_popup_rt* popup = in->surface != 0 ? ui_core_popup(w, in->surface) : NULL;
		if (in->surface == 0 || (popup != NULL && popup->kind == UI_POPUP_DIALOG && popup->closing == 0))
		{
			uint32_t i;
			if (in->value != 0)
			{
				w->flags |= UI_WIN_ACTIVE;
			}
			else
			{
				w->flags &= ~(uint32_t)UI_WIN_ACTIVE;
				leave_menu_mode(w, (uint16_t)UI_VIA_NONE);
				for (i = 0; i < w->config.popups; ++i)
				{
					ui_popup_rt* p = &w->popups[i];
					if (p->used != 0 && p->kind != (uint32_t)UI_POPUP_DIALOG && p->kind != (uint32_t)UI_POPUP_BUBBLE)
					{
						ui_core_popup_close(w, p->number);
					}
				}
			}
			if (w->focus != NULL)
			{
				target t;
				if (focused_target(w, &t) && control_of(&t) != NULL)
				{
					control_of(&t)->live |= (uint16_t)UI_DIRTY;
				}
				ui_core_dirty(w, w->focus);
			}
		}
		took = true;
		break;
	}
	case UI_IN_CAPTURE_LOST:
	{
		target held;
		if (capture_target(w, &held))
		{
			(void)give(w, &held, in, in->via);
			release(w);
		}
		(void)slot_bar_cancel(w);
		took = true;
		break;
	}
	case UI_IN_DRAG_ENTER:
	case UI_IN_DRAG_OVER:
	case UI_IN_DRAG_LEAVE:
	case UI_IN_DROP: took = drag_in(w, in); break;
	case UI_IN_DRAG_DONE:
		if (w->drag_source != NULL && w->drag_source->window == w && w->drag_source_row < w->drag_source->count)
		{
			target src;
			src.view = w->drag_source;
			src.row = w->drag_source_row;
			src.element = w->drag_source_element;
			src.base = ui_core_base_of(src.view, src.row, src.element);
			took = give(w, &src, in, in->via);
		}
		w->drag_source = NULL;
		break;
	case UI_IN_CLOSED:
		if (in->surface != 0)
		{
			ui_core_popup_close(w, in->surface);
			took = true;
		}
		break;
	case UI_IN_MOVED:
	{
		ui_popup_rt* p = in->surface != 0 ? ui_core_popup(w, in->surface) : NULL;
		if (p != NULL)
		{
			float s = p->view != NULL && p->view->scale > 0.0f ? p->view->scale : w->scale;
			p->bounds = in->bounds;
			if (p->view != NULL)
			{
				ld_rectf b = ui_rectf(0.0f, 0.0f, (float)(in->bounds.right - in->bounds.left) / s,
				                      (float)(in->bounds.bottom - in->bounds.top) / s);
				if (b.width != p->view->bounds.width || b.height != p->view->bounds.height)
				{
					p->view->bounds = b;
					p->view->flags |= UI_VIEW_NEW;
					p->view->flags |= UI_VIEW_RESIZED;
					ui_core_relayout(w, p->view);
				}
			}
			took = true;
		}
		break;
	}
	}
	ui_core_end(w);
	return took;
}

ui_hit ui_window_hit(const ui_window* w, ld_point pixel)
{
	ld_pointf dips;
	ui_view* view = view_at(w, 0, ui_pointf((float)pixel.x, (float)pixel.y), &dips);
	hit_walk h;
	const ui_def* d;
	uint32_t r;
	bool caption = false;
	if (view == NULL || !hit_const(view, dips, &h))
	{
		return UI_HIT_CLIENT;
	}
	d = &view->def[h.row];
	if (d->kind == (uint16_t)UI_BUTTON)
	{
		switch (d->command)
		{
		case UI_CMD_MINIMISE: return UI_HIT_MINIMISE;
		case UI_CMD_MAXIMISE: return UI_HIT_MAXIMISE;
		case UI_CMD_CLOSE: return UI_HIT_CLOSE;
		default: return UI_HIT_CLIENT;
		}
	}
	switch (d->kind)
	{
	case UI_LABEL:
	case UI_ICON:
	case UI_PICTURE:
	case UI_SEPARATOR:
	case UI_SPACER:
	case UI_ROW:
	case UI_COLUMN:
	case UI_GRID:
	case UI_DOCK: break;
	default: return UI_HIT_CLIENT;
	}
	/* What it lies in: a caption, where nothing it holds takes the pointer. */
	for (r = h.chain_len; r-- > 0 && !caption;)
	{
		if ((view->def[h.chain[r].row].flags & UI_CAPTION) != 0)
		{
			caption = true;
		}
	}
	return caption ? UI_HIT_CAPTION : UI_HIT_CLIENT;
}

static bool dialog_background(ui_view* view, const hit_walk* h)
{
	uint32_t i = h->chain_len;
	bool caption = false;
	while (i-- > 0)
	{
		target at;
		const ui_def* d;
		const ui_kind_ops* ops;
		const ui_control* c;
		const uint64_t interactive = UI_FOCUSABLE | UI_SELECTABLE | UI_DROP | UI_DRAG | UI_POINTER;
		at.view = view;
		at.row = h->chain[i].row;
		at.element = h->chain[i].element;
		at.base = (uint8_t*)view + h->chain[i].base;
		d = &view->def[at.row];
		ops = ops_of(d);
		c = control_of(&at);
		if (ops == NULL || ops->input != NULL || (d->flags & interactive) != 0 ||
		    (c != NULL && ((c->flags & UI_DISABLED) != 0 || (c->live & UI_LIVE_DISABLED_UP) != 0)))
		{
			return false;
		}
		caption |= (d->flags & UI_CAPTION) != 0;
	}
	return caption;
}

ui_dialog_hit ui_window_dialog_hit(const ui_window* w, uint32_t surface, ld_point pixel)
{
	const ui_popup_rt* p = surface != 0 ? ui_core_popup(w, surface) : NULL;
	if (p == NULL || p->kind != (uint32_t)UI_POPUP_DIALOG || (p->flags & UI_POPUP_DRAWN_CAPTION) == 0 ||
	    w->capture != NULL)
	{
		return UI_DIALOG_HIT_INACTIVE;
	}
	ld_pointf dips;
	ui_view* view = view_at(w, surface, ui_pointf((float)pixel.x, (float)pixel.y), &dips);
	if (view == NULL || ui_core_view_blocked(w, view))
	{
		return UI_DIALOG_HIT_INACTIVE;
	}
	hit_walk h;
	if (!inside(ui_rectf(0.0f, 0.0f, view->bounds.width, view->bounds.height), dips) || !hit_const(view, dips, &h))
	{
		return UI_DIALOG_HIT_CLIENT;
	}
	return dialog_background(view, &h) ? UI_DIALOG_HIT_BACKGROUND : UI_DIALOG_HIT_CLIENT;
}

/* ---- The kinds' helpers --------------------------------------------------------------------------------------- */

void ui_input_focus(ui_input_ctx* c)
{
	ui_ctx* b = &c->base;
	if (ui_core_focusable(c->w, b->view, b->row, b->base) || b->view->fn == ui_core_popup_fn)
	{
		focus_control(c->w, b->view, b->row, b->element, !c->pointer_press, (uint16_t)UI_VIA_NONE);
	}
}

bool ui_input_group_step(ui_input_ctx* c, int32_t step)
{
	ui_window* w = c->w;
	ui_view* view = c->base.view;
	const uint64_t generation = view->generation;
	const uint16_t via = (uint16_t)UI_VIA_KEY;
	group_walk g;
	target to;
	memset(&g, 0, sizeof g);
	g.row = c->base.row;
	g.element = c->base.element;
	(void)focus_rows(w, view, 0, view->count, (uint8_t*)view, 0, group_visit, &g);
	if (!g.found)
	{
		return false;
	}
	if (step < 0)
	{
		to = g.have_before ? g.before : g.last;
	}
	else
	{
		to = g.have_after ? g.after : g.first;
	}
	focus_control(w, view, to.row, to.element, true, via);
	/* What heard the keyboard move may have closed the view, or moved it on. */
	if (still_in(w, view, generation) && ui_core_focused(w, view, &g.row, &g.element, &to.base) && g.row == to.row &&
	    g.element == to.element)
	{
		(void)press_target(w, &to, (uint32_t)UI_DO_PRESS, -1.0, via);
	}
	return true;
}

void ui_input_capture(ui_input_ctx* c)
{
	target t;
	t.view = c->base.view;
	t.row = c->base.row;
	t.element = c->base.element;
	t.base = c->base.base;
	/* A press in a control's custom popup holds the pointer there. */
	capture(c->w, &t, c->surface != c->base.view->surface ? c->surface : 0u);
}

void ui_input_release(ui_input_ctx* c)
{
	if (ui_input_captured(c))
	{
		release(c->w);
	}
}

void ui_ctx_release_capture(const ui_ctx* c)
{
	ui_window* w = c->window;
	if (w != NULL && w->capture == c->view && w->capture_row == c->row && w->capture_element == c->element)
	{
		release(w);
	}
}

bool ui_input_captured(const ui_input_ctx* c)
{
	const ui_window* w = c->w;
	return w->capture == c->base.view && w->capture_row == c->base.row && w->capture_element == c->base.element;
}

bool ui_capture_hand_over(ui_window* w, ui_view* view, uint32_t from_row, uint32_t to_row)
{
	target t;
	if (w == NULL || view == NULL || w->capture != view || w->capture_row != from_row || w->capture_element != 0 ||
	    ui_core_repeat_of(view, from_row) != UINT32_MAX || to_row >= view->count ||
	    ui_core_repeat_of(view, to_row) != UINT32_MAX)
	{
		return false;
	}
	t.view = view;
	t.row = to_row;
	t.element = 0;
	t.base = ui_core_base_of(view, to_row, 0);
	capture(w, &t, w->capture_popup);
	return true;
}

bool ui_ctx_cursor_is(const ui_ctx* c, ui_cursor cursor)
{
	return ui_ctx_hot(c) && c->window->cursor == (uint32_t)cursor;
}

void ui_input_cursor(ui_input_ctx* c, ui_cursor cursor)
{
	c->w->cursor_asked = (uint32_t)cursor;
}

void ui_input_tooltip_part(ui_input_ctx* c, uint64_t item, int64_t value, ld_rectf area)
{
	ui_window* w = c->w;
	bool same = w->tooltip_subject != 0 && w->tooltip_item == item && w->tooltip_value == value &&
	            w->tooltip_area.x == area.x && w->tooltip_area.y == area.y && w->tooltip_area.width == area.width &&
	            w->tooltip_area.height == area.height;
	w->tooltip_said = 1;
	if (area.width <= 0.0f || area.height <= 0.0f)
	{
		if (w->tooltip_subject != 0)
		{
			w->tooltip_subject = 0;
			w->tooltip_value = 0;
			w->tooltip_view = 0;
			w->hover_since = w->now;
			ui_core_tooltip_hide(w);
		}
		return;
	}
	if (!same)
	{
		const ui_def* d = &c->base.defs[c->base.row];
		const bool follow = w->tooltip != 0 && d->kind == UI_LIST && (d->flags & UI_LIST_LINKS) != 0;
		if (!follow)
		{
			w->hover_since = w->now;
			ui_core_tooltip_hide(w);
		}
		w->tooltip_subject = 1;
		w->tooltip_item = item;
		w->tooltip_value = value;
		w->tooltip_area = area;
		w->tooltip_view = 0;
	}
}

void ui_input_tooltip(ui_input_ctx* c, uint64_t item, ld_rectf area)
{
	ui_input_tooltip_part(c, item, 0, area);
}

static bool tooltip_of(const ui_ctx* c, int64_t value)
{
	const ui_window* w = c->window;
	return w != NULL && w->hot == c->view && w->hot_row == c->row && w->hot_element == c->element &&
	       w->tooltip_subject != 0 && w->tooltip_value == value;
}

uint64_t ui_ctx_tooltip_subject(const ui_ctx* c, int64_t value, ld_rectf* area)
{
	const ui_window* w = c->window;
	if (!tooltip_of(c, value))
	{
		return 0;
	}
	*area = w->tooltip_area;
	return w->tooltip_item;
}

void ui_ctx_tooltip_cancel(const ui_ctx* c, int64_t value)
{
	if (tooltip_of(c, value))
	{
		ui_core_tooltip_hide(c->window);
	}
}

void ui_input_drop_effect(ui_input_ctx* c, uint32_t effects)
{
	c->w->drag_effect = effects & (uint32_t)(UI_EFFECT_COPY | UI_EFFECT_MOVE | UI_EFFECT_LINK);
}

bool ui_input_local_drag(const ui_input_ctx* c)
{
	return c->w->drag_source != NULL;
}

uint32_t ui_window_drop_effect(const ui_window* w)
{
	return w->drag_effect;
}

void ui_input_ime(ui_input_ctx* c, ld_rectf caret)
{
	ui_window* w = c->w;
	const ui_view* view = c->base.view;
	const ui_host* h = w->config.host;
	float s = view->scale > 0.0f ? view->scale : 1.0f;
	ld_rect r;
	r.left = (int32_t)floorf((view->bounds.x + caret.x) * s + 0.5f);
	r.top = (int32_t)floorf((view->bounds.y + caret.y) * s + 0.5f);
	r.right = (int32_t)floorf((view->bounds.x + caret.x + caret.width) * s + 0.5f);
	r.bottom = (int32_t)floorf((view->bounds.y + caret.y + caret.height) * s + 0.5f);
	w->ime_on = 1;
	if (h->ime != NULL)
	{
		h->ime(h->ctx, w, view->surface, r, true);
	}
}

bool ui_key_plain(const ui_input* in)
{
	return (in->mods & UI_MOD_ALTGR) != 0 || (in->mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META)) == 0;
}

uint16_t ui_key_chord(const ui_input* in)
{
	return (uint16_t)((in->key & UI_KEY_MASK) | (in->mods & UI_MOD_MASK));
}

bool ui_input_dragged(const ui_input_ctx* c, ld_pointf origin, ld_pointf at)
{
	float dx = at.x - origin.x;
	float dy = at.y - origin.y;
	float limit = (float)c->base.theme->metrics.drag;
	return dx * dx + dy * dy >= limit * limit;
}

dd_string ui_input_clipboard(ui_input_ctx* c)
{
	const ui_host* h = c->base.host;
	size_t len = 0;
	dd_slice_u8 buffer;
	dd_status st;
	if (h == NULL || h->clipboard_get == NULL || c->base.scratch == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	buffer = dd_arena_bytes(c->base.scratch, 4096);
	if (buffer.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	st = h->clipboard_get(h->ctx, buffer, &len);
	if (st == DD_TOO_SMALL)
	{
		buffer = dd_arena_bytes(c->base.scratch, len);
		if (buffer.p == NULL)
		{
			return dd_string_make(NULL, 0);
		}
		st = h->clipboard_get(h->ctx, buffer, &len);
	}
	if (st != DD_OK || len > buffer.len)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(buffer.p, len);
}

void ui_input_clipboard_set(ui_input_ctx* c, dd_string text)
{
	const ui_host* h = c->base.host;
	if (h != NULL && h->clipboard_set != NULL)
	{
		(void)h->clipboard_set(h->ctx, text);
	}
}

bool ui_input_drag_out(ui_input_ctx* c, ui_selection selection)
{
	ui_window* w = c->w;
	const ui_host* h = w->config.host;
	ui_event q;
	ui_reply* r;
	dd_status st;
	if (h->drag_out == NULL)
	{
		return false;
	}
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_DRAG;
	q.via = c->base.via;
	q.id = id_of(c->base.view, c->base.row);
	q.in.selection = selection;
	r = ui_core_reply(w, q.type);
	if (ui_core_call(w, c->base.view, &q, r) != UI_ANSWERED || (r->path_count == 0 && (r->has & UI_HAS_TEXT) == 0))
	{
		return false;
	}
	w->drag_source = c->base.view;
	w->drag_source_row = c->base.row;
	w->drag_source_element = c->base.element;
	st = h->drag_out(h->ctx, w, ui_answer_text(r), ld_view_string_make(r->paths, r->path_count),
	                 (r->has & UI_HAS_EFFECT) != 0 ? ui_answer_effect(r) : (uint32_t)UI_EFFECT_COPY);
	if (st != DD_OK)
	{
		w->drag_source = NULL;
		return false;
	}
	return true;
}

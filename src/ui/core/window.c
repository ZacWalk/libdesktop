// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the window: its block, its arrangement of slots, the views shown in them and the window's operations - a
// resize, a theme, the clock, the fixed step, a worker's post, a close asked for - and what the application calls when
// it has written a view's block.

#include "core.h"

/* ---- The block ------------------------------------------------------------------------------------------------ */

typedef struct window_layout
{
	uint32_t slots;
	uint32_t popups;
	uint32_t timers;
	uint32_t parts;
	uint32_t reply_bytes;
	uint32_t reply_rows;
	size_t at_slots;
	size_t at_popups;
	size_t at_views;
	size_t at_timers;
	size_t at_parts;
	size_t at_reply;
	size_t at_choices;
	size_t at_paths;
	size_t at_nodes;
	size_t size;
} window_layout;

/* Takes count records of size at an 8-aligned offset; false where the block's size overflows. */
static bool carve(size_t* used, size_t count, size_t size, size_t* at)
{
	size_t bytes;
	size_t start;
	if (!dd_mul_size(count, size, &bytes) || !dd_align_size(*used, 8, &start) || !dd_add_size(start, bytes, used))
	{
		return false;
	}
	*at = start;
	return true;
}

static bool plan_window(const ui_window_config* config, window_layout* out)
{
	size_t used = sizeof(ui_window);
	memset(out, 0, sizeof *out);
	out->slots = config->slots != 0 ? config->slots : 16;
	out->popups = config->popups != 0 ? config->popups : 8;
	out->timers = config->timers != 0 ? config->timers : 32;
	out->parts = config->parts != 0 ? config->parts : 4096;
	out->reply_bytes = config->reply_bytes != 0 ? config->reply_bytes : 16384;
	out->reply_rows = config->reply_rows != 0 ? config->reply_rows : 256;
	if (out->slots > 0xFF00 || out->popups > 0xFF)
	{
		return false;
	}
	return carve(&used, out->slots, sizeof(ui_slot_rt), &out->at_slots) &&
	       carve(&used, out->popups, sizeof(ui_popup_rt), &out->at_popups) &&
	       carve(&used, (size_t)out->slots + out->popups, sizeof(ui_view*), &out->at_views) &&
	       carve(&used, out->timers, sizeof(ui_timer_rt), &out->at_timers) &&
	       carve(&used, (size_t)out->parts * 2, sizeof(ui_part_rt), &out->at_parts) &&
	       carve(&used, out->reply_bytes, 1, &out->at_reply) &&
	       carve(&used, out->reply_rows, sizeof(ui_choice), &out->at_choices) &&
	       carve(&used, out->reply_rows, sizeof(dd_string), &out->at_paths) &&
	       carve(&used, out->reply_rows, sizeof(ui_access_node), &out->at_nodes) && dd_align_size(used, 8, &out->size);
}

size_t ui_window_size(const ui_window_config* config)
{
	window_layout l;
	if (config == NULL || config->host == NULL || !plan_window(config, &l))
	{
		return 0;
	}
	return l.size;
}

dd_status ui_window_init(dd_slice_u8 block, const ui_window_config* config, ui_window** out)
{
	window_layout l;
	ui_window* w;
	uint8_t* base = block.p;
	ui_theme theme;
	uint32_t i;
	if (config == NULL || config->host == NULL || config->host->text == NULL || config->scratch == NULL ||
	    config->tables == NULL || !plan_window(config, &l) || block.p == NULL || block.len < l.size ||
	    ((uintptr_t)block.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, l.size);
	w = (ui_window*)(void*)base;
	w->magic = UI_WINDOW_MAGIC;
	w->size = l.size;
	w->config = *config;
	w->config.slots = l.slots;
	w->config.popups = l.popups;
	w->config.timers = l.timers;
	w->config.parts = l.parts;
	w->config.reply_bytes = l.reply_bytes;
	w->config.reply_rows = l.reply_rows;
	w->pixels = config->size;
	w->scale = config->scale > 0.0f ? config->scale : 1.0f;
	w->next_layer = UI_FIRST_LAYER;
	w->slots = (ui_slot_rt*)(void*)(base + l.at_slots);
	w->popups = (ui_popup_rt*)(void*)(base + l.at_popups);
	w->views = (ui_view**)(void*)(base + l.at_views);
	w->view_cap = l.slots + l.popups;
	w->timers = (ui_timer_rt*)(void*)(base + l.at_timers);
	w->parts_prev = (ui_part_rt*)(void*)(base + l.at_parts);
	w->parts_cur = w->parts_prev + l.parts;
	w->reply.text = dd_slice_u8_make(base + l.at_reply, l.reply_bytes);
	w->reply.choices = (ui_choice*)(void*)(base + l.at_choices);
	w->reply.paths = (dd_string*)(void*)(base + l.at_paths);
	w->reply.nodes = (ui_access_node*)(void*)(base + l.at_nodes);
	w->reply.rows = l.reply_rows;
	w->notice.text = dd_slice_u8_make(w->notice_text, sizeof w->notice_text);
	for (i = 0; i < l.popups; ++i)
	{
		w->popups[i].number = i + 1;
	}
	if (config->tables->theme != NULL)
	{
		ui_theme_resolve(config->tables->theme, &theme);
	}
	else
	{
		ui_theme_defaults(true, &theme);
	}
	w->theme = theme;
	w->flags = UI_WIN_ACTIVE | UI_WIN_LAYOUT;
	w->now = config->host->now != NULL ? config->host->now(config->host->ctx) : 0.0;
	*out = w;
	return DD_OK;
}

uint64_t ui_window_key(const ui_window* w)
{
	return w->config.key;
}

const ui_app_def* ui_window_tables(const ui_window* w)
{
	return w->config.tables;
}

/* ---- Operations and the work they leave ----------------------------------------------------------------------- */

void ui_core_begin(ui_window* w)
{
	w->op_depth += 1;
}

void ui_core_end(ui_window* w)
{
	uint32_t round;
	LD_CHECK(w->op_depth > 0);
	if (w->op_depth > 1 || w->call_depth != 0)
	{
		w->op_depth -= 1;
		return;
	}
	/* The outermost operation is ending: what it closed closes, and what waited for its callbacks is heard, until
	   nothing is left - a closed event may show a view, whose opened event waits in turn. */
	for (round = 0; round < 64; ++round)
	{
		ui_core_popups_layout(w);
		ui_core_popups_reap(w);
		if (w->deferred_count == 0)
		{
			break;
		}
		ui_core_run_deferred(w);
	}
	w->op_depth -= 1;
}

void ui_core_dirty(ui_window* w, ui_view* view)
{
	bool was = (view->flags & UI_VIEW_DIRTY) != 0;
	view->flags |= UI_VIEW_DIRTY;
	if (!was && w->config.host->invalidate != NULL)
	{
		w->config.host->invalidate(w->config.host->ctx, w);
	}
}

void ui_core_relayout(ui_window* w, ui_view* view)
{
	view->flags |= UI_VIEW_LAYOUT;
	ui_core_dirty(w, view);
}

void ui_core_wake(ui_window* w, double at)
{
	if (w->wake_at != 0.0 && w->wake_at <= at)
	{
		return;
	}
	w->wake_at = at;
	if (w->config.host->wake != NULL)
	{
		w->config.host->wake(w->config.host->ctx, w, at);
	}
}

ld_rect ui_core_layer_rect(const ui_view* view)
{
	ld_rect r;
	float s = view->scale > 0.0f ? view->scale : 1.0f;
	r.left = (int32_t)floorf(view->bounds.x * s + 0.5f);
	r.top = (int32_t)floorf(view->bounds.y * s + 0.5f);
	r.right = (int32_t)floorf((view->bounds.x + view->bounds.width) * s + 0.5f);
	r.bottom = (int32_t)floorf((view->bounds.y + view->bounds.height) * s + 0.5f);
	return r;
}

ui_view* ui_core_view(const ui_window* w, uint32_t index)
{
	return index < w->view_cap ? w->views[index] : NULL;
}

/* ---- Showing and closing views -------------------------------------------------------------------------------- */

static void release_layer(ui_window* w, uint32_t layer)
{
	if (layer != 0 && w->released_count < UI_RELEASED)
	{
		w->released[w->released_count] = layer;
		w->released_count += 1;
	}
}

/* The number a view is shown under: its slot's position, or its popup's after every slot. */
static uint32_t view_index(const ui_window* w, uint32_t surface, uint32_t slot)
{
	if (surface != 0)
	{
		return w->config.slots + surface - 1;
	}
	return slot;
}

static void notify_structure(ui_window* w, const ui_view* view)
{
	const ui_host* h = w->config.host;
	if (h->access != NULL)
	{
		h->access(h->ctx, w, (uint32_t)UI_ACCESS_STRUCTURE, view != NULL ? view->index : 0, 0, 0);
	}
}

/* A life event: heard at once, or after the callback running returns. */
static void deliver_life(ui_window* w, ui_view* view, uint16_t type)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	(void)ui_core_call(w, view, &e, NULL);
}

/* Takes view out of wherever it is shown in w with no event: it is moving. */
static void unplace(ui_window* w, ui_view* view)
{
	uint32_t i;
	if (view->index < w->view_cap && w->views[view->index] == view)
	{
		w->views[view->index] = NULL;
	}
	for (i = 0; i < w->config.slots; ++i)
	{
		if (w->slots[i].view == view)
		{
			w->slots[i].view = NULL;
			w->flags |= UI_WIN_LAYOUT;
		}
	}
	release_layer(w, view->layer);
	if (w->focus == view)
	{
		w->focus = NULL;
	}
	if (w->hot == view)
	{
		w->hot = NULL;
	}
	if (w->pointer_view == view)
	{
		w->pointer_view = NULL;
	}
	if (w->capture == view)
	{
		w->capture = NULL;
	}
}

void ui_core_show_view(ui_window* w, ui_view* view, ui_view_fn* fn, void* app, uint32_t surface, uint32_t slot)
{
	uint32_t index = view_index(w, surface, slot);
	bool moving = view->window != NULL;
	uint32_t number;
	LD_CHECK(index < w->view_cap);
	number = surface != 0 ? (uint32_t)UI_NO_SLOT : w->slots[slot].def->slot;
	if (moving)
	{
		unplace(view->window, view);
	}
	else
	{
		ui_core_check_view(view, number);
		view->generation += 1;
		view->depth = 0;
	}
	view->window = w;
	view->fn = fn;
	view->app = app;
	view->surface = surface;
	view->slot = number;
	view->layer = w->next_layer;
	w->next_layer += 1;
	view->focus = 0;
	view->hot = 0;
	view->capture = 0;
	view->reserved = 0;
	view->flags = UI_VIEW_CHECKED | UI_VIEW_DIRTY | UI_VIEW_LAYOUT | UI_VIEW_NEW | (surface != 0 ? UI_VIEW_POPUP : 0u);
	view->opacity = 1.0f;
	view->scale = w->scale;
	view->shown_at = w->now;
	memset(&view->damage, 0, sizeof view->damage);
	view->frame = 0;
	view->index = index;
	w->views[index] = view;
	ui_core_init_view(w, view);
	if (!moving)
	{
		deliver_life(w, view, (uint16_t)UI_EV_OPENED);
	}
	ui_core_default_focus(w, view);
	notify_structure(w, view);
	ui_core_dirty(w, view);
}

typedef struct close_walk
{
	ui_window* w;
} close_walk;

static void close_control(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	close_walk* walk = (close_walk*)ctx;
	const ui_def* d = &view->def[row];
	ui_kind kind;
	const ui_kind_ops* ops;
	ui_ctx c;
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	if (ops != NULL && ops->close != NULL)
	{
		ui_core_ctx(walk->w, view, row, block, element, &c);
		ops->close(&c, d, ui_core_state(base, d));
	}
}

void ui_core_hide_view(ui_window* w, ui_view* view)
{
	uint32_t i;
	close_walk walk;
	if (view->window != w)
	{
		return;
	}
	/* A view closed during its own callback is taken out now - nothing draws or hits it - and hears its closed event
	   once the operation is done, so its block lives as long as any of ui's code may touch it. Its popups go with
	   it. */
	for (i = 0; i < w->config.popups; ++i)
	{
		ui_popup_rt* p = &w->popups[i];
		if (p->used != 0 && p->owner_view == view)
		{
			ui_core_popup_close(w, p->number);
		}
	}
	for (i = 0; i < w->config.timers; ++i)
	{
		if (w->timers[i].view == view)
		{
			memset(&w->timers[i], 0, sizeof w->timers[i]);
		}
	}
	if (w->tooltip != 0 && w->tooltip_view == view->index + 1)
	{
		ui_core_tooltip_hide(w);
	}
	walk.w = w;
	ui_core_each(view, close_control, &walk);
	unplace(w, view);
	view->window = NULL;
	view->flags &= ~(uint32_t)(UI_VIEW_CLOSING | UI_VIEW_FOCUS);
	notify_structure(w, NULL);
	if (w->call_depth == 0 && w->op_depth <= 1)
	{
		deliver_life(w, view, (uint16_t)UI_EV_CLOSED);
	}
	else
	{
		ui_core_defer(w, view, (uint16_t)UI_EV_CLOSED);
	}
}

/* ---- Slots ---------------------------------------------------------------------------------------------------- */

static ui_slot_rt* slot_of(ui_window* w, uint32_t slot)
{
	uint32_t i;
	for (i = 0; i < w->slot_count; ++i)
	{
		if (w->slots[i].def != NULL && w->slots[i].def->slot == slot)
		{
			return &w->slots[i];
		}
	}
	return NULL;
}

static const ui_slot_rt* slot_of_const(const ui_window* w, uint32_t slot)
{
	uint32_t i;
	for (i = 0; i < w->slot_count; ++i)
	{
		if (w->slots[i].def != NULL && w->slots[i].def->slot == slot)
		{
			return &w->slots[i];
		}
	}
	return NULL;
}

void ui_window_set_slots(ui_window* w, ui_slot_list slots)
{
	const ui_slot* defs = slots.p;
	uint32_t count;
	uint32_t i;
	uint32_t k;
	uint32_t old_count = w->slot_count;
	dd_arena_mark mark;
	ui_slot_rt* old = NULL;
	LD_CHECK(slots.p != NULL || slots.len == 0);
	LD_CHECK(slots.len <= w->config.slots);
	count = (uint32_t)slots.len;
	ui_core_begin(w);
	/* The views whose slots are gone close first, while the old arrangement still numbers them. */
	for (k = 0; k < old_count; ++k)
	{
		ui_slot_rt* s = &w->slots[k];
		bool kept = false;
		for (i = 0; i < count && s->def != NULL; ++i)
		{
			kept = kept || defs[i].slot == s->def->slot;
		}
		if (s->view != NULL && !kept)
		{
			ui_view* gone = s->view;
			s->view = NULL;
			ui_core_hide_view(w, gone);
		}
	}
	mark = dd_arena_save(w->config.scratch);
	if (old_count != 0)
	{
		old = (ui_slot_rt*)dd_arena_array(w->config.scratch, old_count, sizeof *old, 8);
		LD_CHECK(old != NULL);
		memcpy(old, w->slots, (size_t)old_count * sizeof *old);
	}
	for (k = 0; k < old_count; ++k)
	{
		if (old[k].view != NULL && k < w->view_cap && w->views[k] == old[k].view)
		{
			w->views[k] = NULL;
		}
	}
	memset(w->slots, 0, (size_t)w->config.slots * sizeof w->slots[0]);
	w->slot_defs = defs;
	w->slot_count = count;
	for (i = 0; i < count; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		s->def = &defs[i];
		s->shown = defs[i].hidden == 0 ? 1 : 0;
		s->size = (float)defs[i].split.initial;
		for (k = 0; k < old_count; ++k)
		{
			if (old[k].def != NULL && old[k].def->slot == defs[i].slot)
			{
				s->shown = old[k].shown;
				s->size = old[k].size;
				s->view = old[k].view;
				if (s->view != NULL)
				{
					/* Its number follows its slot's new place. */
					s->view->index = i;
					s->view->slot = defs[i].slot;
					w->views[i] = s->view;
					ui_core_relayout(w, s->view);
				}
				break;
			}
		}
	}
	dd_arena_restore(w->config.scratch, mark);
	w->flags |= UI_WIN_LAYOUT;
	notify_structure(w, NULL);
	ui_core_end(w);
}

dd_status ui_window_set_view(ui_window* w, uint32_t slot, ui_view* view, ui_view_fn* fn, void* app)
{
	ui_slot_rt* s = slot_of(w, slot);
	uint32_t index;
	ui_view* old;
	if (s == NULL)
	{
		return DD_NOT_FOUND;
	}
	index = (uint32_t)(s - w->slots);
	ui_core_begin(w);
	old = s->view;
	if (old == view)
	{
		if (view != NULL)
		{
			view->fn = fn;
			view->app = app;
		}
		ui_core_end(w);
		return DD_OK;
	}
	if (old != NULL)
	{
		if ((s->def->motion & UI_MOTION_FADE) != 0 && view != NULL && (w->flags & UI_WIN_STILL) == 0 &&
		    (w->flags & UI_WIN_CLOCK) != 0)
		{
			/* The old layer stays to fade out under the new view: it is released when the fade ends. */
			release_layer(w, s->old_layer);
			s->old_layer = old->layer;
			s->old_bounds = ui_core_layer_rect(old);
			old->layer = 0;
		}
		s->view = NULL;
		ui_core_hide_view(w, old);
	}
	s->view = view;
	s->changed_at = w->now;
	if (view != NULL)
	{
		ui_core_show_view(w, view, fn, app, 0, index);
	}
	w->flags |= UI_WIN_LAYOUT;
	ui_core_end(w);
	return DD_OK;
}

ui_view* ui_window_view(const ui_window* w, uint32_t slot)
{
	const ui_slot_rt* s = slot_of_const(w, slot);
	return s != NULL ? s->view : NULL;
}

void ui_window_show_slot(ui_window* w, uint32_t slot, bool shown)
{
	ui_slot_rt* s = slot_of(w, slot);
	if (s == NULL || (s->shown != 0) == shown)
	{
		return;
	}
	ui_core_begin(w);
	s->shown = shown ? 1 : 0;
	s->changed_at = w->now;
	if (!shown && s->view != NULL && w->focus == s->view)
	{
		ui_core_blur(w, s->view);
		w->focus = NULL;
	}
	w->flags |= UI_WIN_LAYOUT;
	if (s->view != NULL)
	{
		ui_core_relayout(w, s->view);
	}
	else if (w->config.host->invalidate != NULL)
	{
		w->config.host->invalidate(w->config.host->ctx, w);
	}
	ui_core_end(w);
}

bool ui_window_slot_shown(const ui_window* w, uint32_t slot)
{
	const ui_slot_rt* s = slot_of_const(w, slot);
	return s != NULL && s->shown != 0;
}

float ui_window_slot_size(const ui_window* w, uint32_t slot)
{
	const ui_slot_rt* s = slot_of_const(w, slot);
	return s != NULL ? s->size : 0.0f;
}

void ui_window_set_slot_size(ui_window* w, uint32_t slot, float size)
{
	ui_slot_rt* s = slot_of(w, slot);
	if (s == NULL)
	{
		return;
	}
	s->size = size;
	w->flags |= UI_WIN_LAYOUT;
	if (s->view != NULL)
	{
		ui_core_relayout(w, s->view);
	}
}

ui_view* ui_window_find(const ui_window* w, dd_string name)
{
	uint32_t i;
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] != NULL && dd_string_eq(w->views[i]->name, name))
		{
			return w->views[i];
		}
	}
	return NULL;
}

/* ---- The window's own operations ------------------------------------------------------------------------------ */

void ui_window_close(ui_window* w)
{
	uint32_t i;
	ui_core_begin(w);
	for (i = 0; i < w->config.popups; ++i)
	{
		if (w->popups[i].used != 0)
		{
			ui_core_popup_close(w, w->popups[i].number);
		}
	}
	ui_core_popups_reap(w);
	for (i = 0; i < w->config.slots; ++i)
	{
		ui_view* view = w->slots[i].view;
		if (view != NULL)
		{
			w->slots[i].view = NULL;
			ui_core_hide_view(w, view);
		}
	}
	w->flags |= UI_WIN_CLOSED;
	ui_core_end(w);
}

static void life_to_all(ui_window* w, uint16_t type, double number)
{
	uint32_t i;
	for (i = 0; i < w->view_cap; ++i)
	{
		ui_view* view = w->views[i];
		if (view != NULL)
		{
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = type;
			e.in.number = number;
			(void)ui_core_call(w, view, &e, NULL);
		}
	}
}

void ui_window_resize(ui_window* w, ld_size size, float scale)
{
	float s = scale > 0.0f ? scale : 1.0f;
	bool rescaled = s != w->scale;
	uint32_t i;
	ui_core_begin(w);
	w->pixels = size;
	w->scale = s;
	w->flags |= UI_WIN_LAYOUT;
	for (i = 0; i < w->view_cap; ++i)
	{
		ui_view* view = w->views[i];
		if (view != NULL)
		{
			if (view->surface == 0)
			{
				view->scale = s;
			}
			view->flags |= UI_VIEW_NEW;
			ui_core_relayout(w, view);
		}
	}
	if (rescaled)
	{
		life_to_all(w, (uint16_t)UI_EV_SCALE, (double)s);
	}
	ui_core_end(w);
}

void ui_window_set_theme(ui_window* w, const ui_theme* theme)
{
	uint32_t i;
	ui_core_begin(w);
	ui_theme_resolve(theme, &w->theme);
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] != NULL)
		{
			/* The ground under every control changes too: each layer is drawn whole. */
			w->views[i]->flags |= UI_VIEW_NEW;
			ui_core_relayout(w, w->views[i]);
		}
	}
	life_to_all(w, (uint16_t)UI_EV_THEME, 0.0);
	ui_core_end(w);
}

typedef struct tick_walk
{
	ui_window* w;
	double now;
	bool moving;
} tick_walk;

static void tick_control(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	tick_walk* walk = (tick_walk*)ctx;
	const ui_def* d = &view->def[row];
	ui_control* control = ui_core_control(base, d);
	ui_kind kind;
	const ui_kind_ops* ops;
	if (control == NULL)
	{
		return;
	}
	if (control->motion != 0 || (control->live & UI_LIVE_WANT) != 0)
	{
		/* A transition of the control's own, or a time it asked to be drawn at: drawn again. */
		control->live &= (uint16_t)~UI_LIVE_WANT;
		control->live |= (uint16_t)UI_DIRTY;
		ui_core_dirty(walk->w, view);
		walk->moving = walk->moving || control->motion != 0;
		if ((control->live & UI_OPEN) != 0)
		{
			ui_popup_rt* p = ui_core_popup_custom_of(walk->w, view, row, element);
			if (p != NULL && p->view != NULL)
			{
				ui_core_dirty(walk->w, p->view);
			}
		}
	}
	if ((control->live & UI_LIVE_TICK) == 0 || !ui_kind_from_u16(d->kind, &kind))
	{
		return;
	}
	control->live &= (uint16_t)~UI_LIVE_TICK;
	ops = ui_kind_ops_of(kind);
	if (ops != NULL && ops->tick != NULL)
	{
		ui_ctx c;
		ui_core_ctx(walk->w, view, row, block, element, &c);
		c.now = walk->now;
		if (ops->tick(&c, d, control, walk->now))
		{
			control->live |= (uint16_t)UI_LIVE_TICK;
			walk->moving = true;
		}
	}
}

void ui_window_tick(ui_window* w, double now)
{
	uint32_t i;
	tick_walk walk;
	double next = 0.0;
	ui_core_begin(w);
	w->now = now;
	w->flags |= UI_WIN_CLOCK;
	w->wake_at = 0.0;
	for (i = 0; i < w->config.timers; ++i)
	{
		ui_timer_rt* t = &w->timers[i];
		if (t->view != NULL && t->next <= now)
		{
			ui_event e;
			ui_view* view = t->view;
			t->count += 1;
			t->next = now + (double)t->interval_ms / 1000.0;
			memset(&e, 0, sizeof e);
			e.type = (uint16_t)UI_EV_TIMER;
			e.id = t->timer;
			e.in.value = (int64_t)t->count;
			(void)ui_core_call(w, view, &e, NULL);
		}
	}
	walk.w = w;
	walk.now = now;
	walk.moving = false;
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] != NULL)
		{
			ui_core_each(w->views[i], tick_control, &walk);
		}
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		/* A slot's view fading in, or the one it replaced fading out: composited again each frame until done. */
		const ui_slot_rt* s = &w->slots[i];
		double duration = (double)(s->def->duration != 0 ? s->def->duration : w->theme.metrics.transition) / 1000.0;
		bool fading = (s->def->motion & UI_MOTION_FADE) != 0 && (w->flags & UI_WIN_STILL) == 0 &&
		              now - s->changed_at < duration;
		if (s->view != NULL && (s->old_layer != 0 || fading))
		{
			if (w->config.host->invalidate != NULL)
			{
				w->config.host->invalidate(w->config.host->ctx, w);
			}
			walk.moving = true;
		}
	}
	ui_core_tooltip_tick(w);
	for (i = 0; i < w->config.timers; ++i)
	{
		if (w->timers[i].view != NULL && (next == 0.0 || w->timers[i].next < next))
		{
			next = w->timers[i].next;
		}
	}
	if (walk.moving && (next == 0.0 || now + 1.0 / 60.0 < next))
	{
		next = now + 1.0 / 60.0;
	}
	if (next != 0.0)
	{
		ui_core_wake(w, next);
	}
	ui_core_end(w);
}

typedef struct step_walk
{
	ui_window* w;
	double now;
	double dt;
} step_walk;

static void step_control(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	step_walk* walk = (step_walk*)ctx;
	const ui_def* d = &view->def[row];
	ui_canvas_state* canvas;
	ui_event e;
	(void)element;
	if (d->kind != (uint16_t)UI_CANVAS)
	{
		return;
	}
	canvas = (ui_canvas_state*)ui_core_state(base, d);
	if (canvas == NULL || (canvas->wants & UI_CANVAS_STEP) == 0)
	{
		return;
	}
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_STEP;
	e.id = d->id;
	e.in.step.now = walk->now;
	e.in.step.dt = walk->dt;
	e.in.step.count = walk->w->steps;
	(void)ui_core_call(walk->w, view, &e, NULL);
	canvas->control.live |= (uint16_t)UI_DIRTY;
	ui_core_dirty(walk->w, view);
}

void ui_window_step(ui_window* w, double now)
{
	uint32_t i;
	step_walk walk;
	ui_core_begin(w);
	walk.w = w;
	walk.dt = w->step_at != 0.0 && now > w->step_at ? now - w->step_at : 0.0;
	walk.now = now;
	w->step_at = now;
	w->steps += 1;
	if (now > w->now)
	{
		w->now = now;
	}
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] != NULL)
		{
			ui_core_each(w->views[i], step_control, &walk);
		}
	}
	ui_core_end(w);
}

/* Whether view is shown in w, comparing it only. */
static bool shown_in(const ui_window* w, const ui_view* view)
{
	uint32_t i;
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] == view)
		{
			return true;
		}
	}
	return false;
}

void ui_window_post(ui_window* w, ui_view* view, uint64_t token, dd_view_u8 payload, uint64_t generation)
{
	ui_event e;
	if (view == NULL || !shown_in(w, view))
	{
		return;
	}
	ui_core_begin(w);
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_POSTED;
	e.in.posted.token = token;
	e.in.posted.generation = generation;
	e.in.posted.payload = payload;
	(void)ui_core_call(w, view, &e, NULL);
	ui_core_end(w);
}

void ui_window_timer(ui_window* w, ui_view* view, uint64_t token, uint64_t count)
{
	ui_event e;
	if (view == NULL || !shown_in(w, view))
	{
		return;
	}
	ui_core_begin(w);
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_TIMER;
	e.item = token;
	e.in.value = (int64_t)count;
	(void)ui_core_call(w, view, &e, NULL);
	ui_core_end(w);
}

bool ui_window_may_close(ui_window* w)
{
	uint32_t i;
	ui_event e;
	bool may = true;
	ui_core_begin(w);
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_Q_CLOSE;
	for (i = 0; i < w->view_cap && may; ++i)
	{
		ui_view* view = w->views[i];
		if (view != NULL)
		{
			ui_reply* r = ui_core_reply(w, e.type);
			if (ui_core_call(w, view, &e, r) == UI_ANSWERED && !ui_answer_bool(r, true))
			{
				may = false;
			}
		}
	}
	if (may)
	{
		ui_reply* r = ui_core_reply(w, e.type);
		if (ui_core_call_window(w, &e, r) == UI_ANSWERED && !ui_answer_bool(r, true))
		{
			may = false;
		}
	}
	ui_core_end(w);
	return may;
}

/* ---- What the application calls ------------------------------------------------------------------------------- */

typedef struct update_walk
{
	ui_window* w;
	uint32_t row; /* the row updated; UINT32_MAX: every row */
} update_walk;

static void update_control(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	update_walk* walk = (update_walk*)ctx;
	const ui_def* d = &view->def[row];
	ui_control* control = ui_core_control(base, d);
	ui_kind kind;
	const ui_kind_ops* ops;
	if (control == NULL || (walk->row != UINT32_MAX && walk->row != row))
	{
		return;
	}
	control->live |= (uint16_t)(UI_DIRTY | UI_RELAYOUT);
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	if (ops != NULL && ops->update != NULL && walk->w != NULL)
	{
		ui_ctx c;
		ui_core_ctx(walk->w, view, row, block, element, &c);
		ops->update(&c, d, control);
	}
}

void ui_update(ui_view* view, uint32_t id)
{
	update_walk walk;
	ui_window* w = view->window;
	walk.w = w;
	walk.row = UINT32_MAX;
	if (id != 0)
	{
		walk.row = ui_core_find(view, id);
		LD_CHECK(walk.row < view->count);
	}
	if (w == NULL)
	{
		return;
	}
	ui_core_begin(w);
	ui_core_each(view, update_control, &walk);
	ui_core_relayout(w, view);
	ui_core_end(w);
}

void ui_update_view(ui_view* view)
{
	ui_update(view, 0);
}

dd_status ui_set_text(ui_view* view, uint32_t id, dd_string text)
{
	const ui_def* d = ui_def_find(view, id);
	size_t n;
	uint8_t* buffer;
	if (d == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (d->buffer == 0 || d->capacity == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	buffer = (uint8_t*)view + d->buffer;
	n = text.len < d->capacity - 1 ? text.len : d->capacity - 1;
	while (n > 0 && n < text.len && (text.p[n] & 0xC0u) == 0x80u)
	{
		n -= 1;
	}
	if (n != 0)
	{
		memmove(buffer, text.p, n);
	}
	buffer[n] = 0;
	ui_update(view, id);
	return DD_OK;
}

static ui_control* control_of(ui_view* view, uint32_t id, uint32_t* row)
{
	*row = ui_core_find(view, id);
	LD_CHECK(*row < view->count && view->def[*row].state != 0);
	return (ui_control*)(void*)((uint8_t*)view + view->def[*row].state);
}

/* Starts a control's transition, where its row names one and the window has a clock. */
static void start_motion(ui_view* view, const ui_def* d, ui_control* control, uint16_t props)
{
	ui_window* w = view->window;
	if (w == NULL || (d->motion & props) == 0 || (w->flags & UI_WIN_STILL) != 0 || (w->flags & UI_WIN_CLOCK) == 0)
	{
		return;
	}
	control->motion = (uint16_t)(d->motion & props);
	control->start = w->now;
	control->from = control->bounds;
	ui_core_wake(w, w->now + 1.0 / 60.0);
}

void ui_show(ui_view* view, uint32_t id, bool shown)
{
	uint32_t row;
	ui_control* control = control_of(view, id, &row);
	bool was = (control->flags & UI_HIDDEN) == 0;
	if (was == shown)
	{
		return;
	}
	if (shown)
	{
		control->flags &= ~(uint32_t)UI_HIDDEN;
	}
	else
	{
		control->flags |= UI_HIDDEN;
	}
	start_motion(view, &view->def[row], control, (uint16_t)(UI_MOTION_FADE | UI_MOTION_SLIDE));
	ui_update(view, id);
}

void ui_enable(ui_view* view, uint32_t id, bool enabled)
{
	uint32_t row;
	ui_control* control = control_of(view, id, &row);
	if (enabled)
	{
		control->flags &= ~(uint32_t)UI_DISABLED;
	}
	else
	{
		if (view->window != NULL && view->window->capture == view)
		{
			const uint32_t end = ui_def_next(ui_def_list_make(view->def, view->count), row);
			if (view->window->capture_row >= row && view->window->capture_row < end)
			{
				ui_input lost;
				memset(&lost, 0, sizeof lost);
				lost.kind = (uint16_t)UI_IN_CAPTURE_LOST;
				(void)ui_window_input(view->window, &lost);
			}
		}
		control->flags |= UI_DISABLED;
		if ((control->live & UI_FOCUSED) != 0 && view->window != NULL)
		{
			ui_core_blur(view->window, view);
		}
	}
	ui_update(view, id);
}

bool ui_focus(ui_view* view, uint32_t id)
{
	uint32_t row = ui_core_find(view, id);
	ui_window* w = view->window;
	uint32_t element = 0;
	uint32_t repeat;
	bool took;
	if (w == NULL || row >= view->count || view->def[row].state == 0)
	{
		return false;
	}
	repeat = ui_core_repeat_of(view, row);
	if (repeat != UINT32_MAX)
	{
		/* In a repeat: the element that had the keyboard, or the first. */
		const ui_repeat_state* rs = (const ui_repeat_state*)ui_core_state((uint8_t*)view, &view->def[repeat]);
		element = rs != NULL && rs->focus != 0 ? rs->focus : 1;
	}
	ui_core_begin(w);
	ui_core_layout(w);
	took = ui_core_focusable(w, view, row, ui_core_base_of(view, row, element));
	if (took)
	{
		ui_core_focus(w, view, row, element);
	}
	ui_core_end(w);
	return took && w->focus == view && view->reserved == row + 1;
}

void ui_reveal(ui_view* view, uint32_t id, uint64_t key)
{
	uint32_t row = ui_core_find(view, id);
	ui_window* w = view->window;
	if (w == NULL || row >= view->count)
	{
		return;
	}
	ui_core_begin(w);
	ui_core_layout_view(w, view);
	if (key != 0)
	{
		ui_kind kind;
		const ui_kind_ops* ops = ui_kind_from_u16(view->def[row].kind, &kind) ? ui_kind_ops_of(kind) : NULL;
		if (ops != NULL && ops->reveal != NULL && view->def[row].state != 0)
		{
			ui_ctx c;
			ui_core_ctx(w, view, row, ui_core_block(view), 0, &c);
			ops->reveal(&c, &view->def[row], c.state, key);
		}
	}
	if (key == 0 || (view->def[row].flags & UI_SCROLL_CONTENT) == 0)
	{
		ui_core_reveal_control(w, view, row, 0);
	}
	ui_core_dirty(w, view);
	ui_core_end(w);
}

void ui_view_close(ui_view* view)
{
	ui_window* w = view->window;
	uint32_t i;
	if (w == NULL)
	{
		return;
	}
	ui_core_begin(w);
	if (view->surface != 0)
	{
		ui_core_popup_close(w, view->surface);
	}
	else
	{
		for (i = 0; i < w->config.slots; ++i)
		{
			if (w->slots[i].view == view)
			{
				w->slots[i].view = NULL;
				w->flags |= UI_WIN_LAYOUT;
			}
		}
		ui_core_hide_view(w, view);
	}
	ui_core_end(w);
}

bool ui_view_shown(const ui_view* view)
{
	return view->window != NULL;
}

dd_status ui_view_timer(ui_view* view, uint32_t timer, uint32_t interval_ms)
{
	ui_window* w = view->window;
	uint32_t i;
	ui_timer_rt* free_slot = NULL;
	double now;
	if (w == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (i = 0; i < w->config.timers; ++i)
	{
		ui_timer_rt* t = &w->timers[i];
		if (t->view == view && t->timer == timer)
		{
			if (interval_ms == 0)
			{
				memset(t, 0, sizeof *t);
				return DD_OK;
			}
			free_slot = t;
			break;
		}
		if (t->view == NULL && free_slot == NULL)
		{
			free_slot = t;
		}
	}
	if (interval_ms == 0)
	{
		return DD_OK;
	}
	if (free_slot == NULL)
	{
		return DD_LIMIT;
	}
	free_slot->view = view;
	free_slot->timer = timer;
	free_slot->interval_ms = interval_ms;
	/* From the host's clock: the window's is the last tick's, as old as the window has been quiet. */
	now = w->config.host->now != NULL ? w->config.host->now(w->config.host->ctx) : w->now;
	free_slot->next = (now > w->now ? now : w->now) + (double)interval_ms / 1000.0;
	free_slot->count = 0;
	ui_core_wake(w, free_slot->next);
	return DD_OK;
}

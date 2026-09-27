// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what a view hears, under the callback's rules: a callback runs from the loop and never inside another but to
// answer a query, so what comes while one runs waits for it to return - a close or a commit that needs a query waiting
// too, its text kept out of line and opened and closed never dropped; queries answered into the window's reply by a
// view whose own callback is not running; and commands, run by the control with the keyboard where they are ui's own,
// then heard by the view and its window.

#include "core.h"

/* ---- The reply ------------------------------------------------------------------------------------------------ */

static ui_reply* empty_reply(ui_reply* r, uint16_t type)
{
	r->type = type;
	r->has = 0;
	r->text_at = 0;
	r->text_len = 0;
	r->detail_at = 0;
	r->detail_len = 0;
	r->used = 0;
	memset(&r->picture, 0, sizeof r->picture);
	memset(&r->picture_size, 0, sizeof r->picture_size);
	r->tooltip_anchor = (ld_rectf){0};
	r->yes = true;
	r->effects_or_picture_icon = 0;
	r->choice_count = 0;
	r->path_count = 0;
	r->node_count = 0;
	return r;
}

ui_reply* ui_core_reply(ui_window* w, uint16_t type)
{
	return empty_reply(&w->reply, type);
}

/* Copies s into the reply's text at its end, cut at a character's boundary where it does not fit; *cut says whether
   it was. */
static dd_string reply_copy(ui_reply* r, dd_string s, bool* cut)
{
	size_t room = r->text.len - r->used;
	size_t n = s.len;
	uint8_t* at = r->text.p + r->used;
	*cut = false;
	if (n > room)
	{
		n = room;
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
	r->used += n;
	return dd_string_make(at, n);
}

dd_status ui_reply_text(ui_reply* reply, dd_string text)
{
	bool cut;
	dd_string copy;
	if ((reply->has & UI_HAS_TEXT) == 0 || reply->text_at + reply->text_len != reply->used)
	{
		reply->text_at = reply->used;
		reply->text_len = 0;
		reply->has |= UI_HAS_TEXT;
	}
	copy = reply_copy(reply, text, &cut);
	reply->text_len += copy.len;
	return cut ? DD_TOO_SMALL : DD_OK;
}

dd_status ui_reply_detail(ui_reply* reply, dd_string text)
{
	bool cut;
	dd_string copy;
	if ((reply->has & UI_HAS_DETAIL) == 0 || reply->detail_at + reply->detail_len != reply->used)
	{
		reply->detail_at = reply->used;
		reply->detail_len = 0;
		reply->has |= UI_HAS_DETAIL;
	}
	copy = reply_copy(reply, text, &cut);
	reply->detail_len += copy.len;
	return cut ? DD_TOO_SMALL : DD_OK;
}

void ui_reply_picture(ui_reply* reply, draw_texture_ref texture, ld_size size)
{
	reply->has |= UI_HAS_PICTURE;
	reply->has &= ~(uint32_t)UI_HAS_PENDING;
	reply->picture = texture;
	reply->picture_size = size;
}

void ui_reply_picture_fallback_icon(ui_reply* reply, uint32_t icon)
{
	if (reply->type == UI_Q_PICTURE)
	{
		reply->effects_or_picture_icon = icon;
	}
}

void ui_reply_tooltip_anchor(ui_reply* reply, ld_rectf anchor)
{
	reply->tooltip_anchor = anchor;
}

void ui_reply_pending(ui_reply* reply)
{
	reply->has |= UI_HAS_PENDING;
}

void ui_reply_bool(ui_reply* reply, bool yes)
{
	reply->has |= UI_HAS_BOOL;
	reply->yes = yes;
}

void ui_reply_code_link(ui_reply* reply, txt_selection span)
{
	reply->has |= UI_HAS_CODE_LINK;
	reply->code_link = span;
}

void ui_reply_effect(ui_reply* reply, uint32_t effects)
{
	if (reply->type != UI_Q_PICTURE)
	{
		reply->has |= UI_HAS_EFFECT;
		reply->effects_or_picture_icon = effects;
	}
}

dd_status ui_reply_choice(ui_reply* reply, const ui_choice* choice)
{
	ui_choice* c;
	bool cut_text;
	bool cut_detail;
	if (reply->choice_count >= reply->rows)
	{
		return DD_TOO_SMALL;
	}
	c = &reply->choices[reply->choice_count];
	*c = *choice;
	c->text = reply_copy(reply, choice->text, &cut_text);
	c->detail = reply_copy(reply, choice->detail, &cut_detail);
	reply->choice_count += 1;
	return cut_text || cut_detail ? DD_TOO_SMALL : DD_OK;
}

dd_status ui_reply_path(ui_reply* reply, dd_string path)
{
	bool cut;
	if (reply->path_count >= reply->rows || path.len > reply->text.len - reply->used)
	{
		return DD_TOO_SMALL;
	}
	reply->paths[reply->path_count] = reply_copy(reply, path, &cut);
	reply->path_count += 1;
	return cut ? DD_TOO_SMALL : DD_OK;
}

dd_status ui_reply_node(ui_reply* reply, const ui_access_node* node)
{
	ui_access_node* n;
	bool cut_name;
	bool cut_value;
	if (reply->node_count >= reply->rows)
	{
		return DD_TOO_SMALL;
	}
	n = &reply->nodes[reply->node_count];
	*n = *node;
	n->name = reply_copy(reply, node->name, &cut_name);
	n->value = reply_copy(reply, node->value, &cut_value);
	reply->node_count += 1;
	return cut_name || cut_value ? DD_TOO_SMALL : DD_OK;
}

size_t ui_reply_room(const ui_reply* reply)
{
	return reply->text.len - reply->used;
}

/* ---- Reading an answer ---------------------------------------------------------------------------------------- */

dd_string ui_answer_text(const ui_reply* r)
{
	if ((r->has & UI_HAS_TEXT) == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(r->text.p + r->text_at, r->text_len);
}

dd_string ui_answer_detail(const ui_reply* r)
{
	if ((r->has & UI_HAS_DETAIL) == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(r->text.p + r->detail_at, r->detail_len);
}

bool ui_answer_picture(const ui_reply* r, draw_texture_ref* texture, ld_size* size)
{
	if ((r->has & UI_HAS_PICTURE) == 0)
	{
		return false;
	}
	*texture = r->picture;
	*size = r->picture_size;
	return true;
}

bool ui_answer_pending(const ui_reply* r)
{
	return (r->has & UI_HAS_PENDING) != 0;
}

bool ui_answer_bool(const ui_reply* r, bool fallback)
{
	return (r->has & UI_HAS_BOOL) != 0 ? r->yes : fallback;
}

uint32_t ui_answer_effect(const ui_reply* r)
{
	return (r->has & UI_HAS_EFFECT) != 0 ? r->effects_or_picture_icon : 0;
}

size_t ui_answer_choices(const ui_reply* r)
{
	return r->choice_count;
}

ui_choice ui_answer_choice(const ui_reply* r, size_t index)
{
	ui_choice c;
	if (index < r->choice_count)
	{
		return r->choices[index];
	}
	memset(&c, 0, sizeof c);
	return c;
}

size_t ui_answer_paths(const ui_reply* r)
{
	return r->path_count;
}

dd_string ui_answer_path(const ui_reply* r, size_t index)
{
	return index < r->path_count ? r->paths[index] : dd_string_make(NULL, 0);
}

size_t ui_answer_nodes(const ui_reply* r)
{
	return r->node_count;
}

ui_access_node ui_answer_node(const ui_reply* r, size_t index)
{
	ui_access_node n;
	if (index < r->node_count)
	{
		return r->nodes[index];
	}
	memset(&n, 0, sizeof n);
	return n;
}

/* ---- Calls ---------------------------------------------------------------------------------------------------- */

static bool is_query(uint16_t type)
{
	return (type >= (uint16_t)UI_Q_PICTURE && type <= (uint16_t)UI_Q_CELL) || type == (uint16_t)UI_Q_CODE_LINK;
}

/* The reply a notification is given where its caller gives none: one of its own, so that the answer of the last
   query stays as the control that asked reads it. */
static ui_reply* notice_reply(ui_window* w, uint16_t type)
{
	return is_query(type) ? ui_core_reply(w, type) : empty_reply(&w->notice, type);
}

/* Whether an event's payload is the text of in.text, which a deferral copies: a rename's, a link's, typing, and what an
   entry changes and commits. */
static bool carries_text(const ui_view* view, const ui_event* e)
{
	switch (e->type)
	{
	case UI_EV_RENAME:
	case UI_EV_LINK:
	case UI_EV_TEXT: return true;
	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
	{
		const ui_def* d = view != NULL ? ui_def_find(view, e->id) : NULL;
		return d != NULL && (d->kind == (uint16_t)UI_EDIT || d->kind == (uint16_t)UI_BREADCRUMB);
	}
	default: return false;
	}
}

/* Whether an event's payload borrows what a deferral cannot keep: dropped paths, a posted payload, a recorder. */
static bool borrows(const ui_event* e)
{
	switch (e->type)
	{
	case UI_EV_DROP:
	case UI_EV_POSTED:
	case UI_EV_PAINT:
	case UI_EV_POINTER:
	case UI_EV_KEY: return true;
	default: return false;
	}
}

static bool is_life(uint16_t type)
{
	return type == (uint16_t)UI_EV_OPENED || type == (uint16_t)UI_EV_CLOSED;
}

/* Takes an event out of the queue. */
static void remove_deferred(ui_window* w, uint32_t i)
{
	if (!is_life(w->deferred[i].event.type))
	{
		w->deferred_notices -= 1;
	}
	w->deferred_count -= 1;
	if (i < w->deferred_count)
	{
		memmove(w->deferred + i, w->deferred + i + 1, (size_t)(w->deferred_count - i) * sizeof w->deferred[0]);
	}
}

/* Keeps a deferred event's text in the window's room for it: a coalesced event's text written last is written over;
   where the room is short the text is cut at a character's boundary, and counted. */
static void keep_text(ui_window* w, ui_deferred* d, dd_string s)
{
	size_t room;
	size_t n = s.len;
	if (d->has_text != 0 && d->text_at + d->text_len == w->deferred_text_used)
	{
		w->deferred_text_used = d->text_at;
	}
	room = (size_t)(w->deferred_text_cap - w->deferred_text_used);
	if (n > room)
	{
		n = room;
		while (n > 0 && (s.p[n] & 0xC0u) == 0x80u)
		{
			n -= 1;
		}
		w->deferred_dropped += 1;
	}
	d->has_text = 1;
	d->text_at = w->deferred_text_used;
	d->text_len = (uint32_t)n;
	if (n != 0)
	{
		memcpy(w->deferred_text + w->deferred_text_used, s.p, n);
	}
	w->deferred_text_used += (uint32_t)n;
}

static void defer_event(ui_window* w, ui_view* view, const ui_event* e, bool text)
{
	ui_deferred* d;
	uint32_t i;
	bool life = is_life(e->type);
	if (w->deferred_count == 0 && w->draining_deferred == 0)
	{
		w->deferred_text_used = 0;
	}
	if (e->type == (uint16_t)UI_EV_CLOSED && view != NULL)
	{
		/* What waits for a view now closed would be dropped as it came: its opened event and its notices go now, and
		   it hears only that it closed. */
		for (i = w->deferred_count; i-- > 0;)
		{
			if (w->deferred[i].view != view || w->deferred[i].event.type == (uint16_t)UI_EV_CLOSED)
			{
				continue;
			}
			if (w->deferred[i].window_too != 0)
			{
				w->deferred[i].view = NULL;
				w->deferred[i].window_too = 0;
			}
			else
			{
				remove_deferred(w, i);
			}
		}
	}
	if (!life && (w->deferred_notices >= UI_DEFERRED || w->deferred_count >= w->deferred_cap))
	{
		w->deferred_dropped += 1;
		return;
	}
	if (life && w->deferred_count >= w->deferred_cap)
	{
		/* A life event is never dropped: the oldest notice makes room for it. */
		for (i = 0; i < w->deferred_count && is_life(w->deferred[i].event.type); ++i)
		{
		}
		LD_CHECK(i < w->deferred_count);
		remove_deferred(w, i);
		w->deferred_dropped += 1;
	}
	d = &w->deferred[w->deferred_count];
	w->deferred_count += 1;
	w->deferred_notices += life ? 0u : 1u;
	memset(d, 0, sizeof *d);
	d->view = view;
	d->fn = view != NULL ? view->fn : NULL;
	d->app = view != NULL ? view->app : NULL;
	d->generation = view != NULL ? view->generation : 0;
	d->event = *e;
	if (text)
	{
		keep_text(w, d, e->in.text);
	}
}

void ui_core_defer(ui_window* w, ui_view* view, uint16_t type)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	defer_event(w, view, &e, false);
}

void ui_core_post(ui_window* w, ui_view* view, const ui_event* e)
{
	bool text = carries_text(view, e);
	uint32_t i;
	if (borrows(e))
	{
		return;
	}
	for (i = 0; i < w->deferred_count; ++i)
	{
		ui_deferred* d = &w->deferred[i];
		if (d->view == view && d->event.type == e->type && d->event.id == e->id && !is_life(d->event.type))
		{
			d->event = *e;
			if (text)
			{
				keep_text(w, d, e->in.text);
			}
			else
			{
				d->has_text = 0;
				d->text_len = 0;
			}
			return;
		}
	}
	defer_event(w, view, e, text);
}

void ui_ctx_post(ui_ctx* c, const ui_event* e)
{
	ui_event copy = *e;
	if (c->window == NULL || c->view == NULL)
	{
		return;
	}
	if (copy.id == 0 && c->row < c->count)
	{
		copy.id = c->defs[c->row].id;
	}
	if (copy.via == 0)
	{
		copy.via = c->via;
	}
	if (copy.item == 0 && c->element != 0)
	{
		copy.item = (uint64_t)(c->element - 1);
	}
	ui_core_post(c->window, c->view, &copy);
}

/* Whether a callback fn is the core's own: a popup's, which is no callback of the application's. */
static bool is_core_fn(ui_view_fn* fn)
{
	return fn == ui_core_popup_fn;
}

static uint32_t invoke(ui_window* w, ui_view* view, ui_view_fn* fn, void* app, const ui_event* e, ui_reply* reply)
{
	uint32_t answer;
	ui_reply* r = reply != NULL ? reply : notice_reply(w, e->type);
	bool query = is_query(e->type);
	/* Once its closed event returns, the view's block is the application's again: nothing touches it after. */
	bool closed = e->type == (uint16_t)UI_EV_CLOSED;
	if (is_core_fn(fn))
	{
		return fn(app, view, e, r);
	}
	w->call_depth += 1;
	w->query_depth += query ? 1u : 0u;
	if (!closed)
	{
		view->depth += 1;
	}
	answer = fn(app, view, e, r);
	if (!closed)
	{
		view->depth -= 1;
	}
	w->query_depth -= query ? 1u : 0u;
	w->call_depth -= 1;
	if (w->call_depth == 0 && w->op_depth == 0)
	{
		ui_core_run_deferred(w);
	}
	return answer;
}

bool ui_core_may_ask(const ui_window* w, const ui_view* view)
{
	if (w->call_depth == 0)
	{
		return true;
	}
	if (view == NULL)
	{
		return w->query_depth == 0 && w->window_depth == 0;
	}
	return is_core_fn(view->fn) || (w->query_depth == 0 && view->depth == 0);
}

uint32_t ui_core_call(ui_window* w, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (view == NULL || view->fn == NULL)
	{
		return UI_DEFAULT;
	}
	if (view->window != w && e->type != (uint16_t)UI_EV_CLOSED)
	{
		/* A view taken out of w, or moved to another window: what w had for it is no longer its. */
		return UI_DEFAULT;
	}
	if (w->call_depth > 0 && !is_core_fn(view->fn))
	{
		/* A callback is running: a query is asked where it may be, and is otherwise not asked; what is told waits for it
		   to return. */
		if (is_query(e->type))
		{
			return ui_core_may_ask(w, view) ? invoke(w, view, view->fn, view->app, e, reply) : UI_DEFAULT;
		}
		if (!borrows(e))
		{
			defer_event(w, view, e, carries_text(view, e));
		}
		return UI_DEFAULT;
	}
	return invoke(w, view, view->fn, view->app, e, reply);
}

uint32_t ui_core_call_window(ui_window* w, const ui_event* e, ui_reply* reply)
{
	uint32_t answer;
	ui_reply* r;
	bool query = is_query(e->type);
	if (w->config.fn == NULL)
	{
		return UI_DEFAULT;
	}
	if (w->call_depth > 0 && !(query && ui_core_may_ask(w, NULL)))
	{
		if (!query && !borrows(e))
		{
			defer_event(w, NULL, e, carries_text(NULL, e));
		}
		return UI_DEFAULT;
	}
	r = reply != NULL ? reply : notice_reply(w, e->type);
	w->call_depth += 1;
	w->window_depth += 1;
	w->query_depth += query ? 1u : 0u;
	answer = w->config.fn(w->config.app, w, e, r);
	w->query_depth -= query ? 1u : 0u;
	w->window_depth -= 1;
	w->call_depth -= 1;
	if (w->call_depth == 0 && w->op_depth == 0)
	{
		ui_core_run_deferred(w);
	}
	return answer;
}

/* Whether view is still the one a deferred event was made for: shown in w, with the generation it had. */
static bool still_shown(const ui_window* w, const ui_view* view, uint64_t generation)
{
	uint32_t i;
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] == view)
		{
			return view->generation == generation;
		}
	}
	return false;
}

bool ui_core_has_deferred(const ui_window* w)
{
	return w->deferred_count != 0 || w->blur_count != 0 || w->close_pending != 0;
}

/* A close asked for while a callback ran, which could not ask every view whether it may: asked now. */
static void run_close(ui_window* w)
{
	const ui_host* h = w->config.host;
	w->close_pending = 0;
	if (ui_window_may_close(w) && h->window_command != NULL)
	{
		h->window_command(h->ctx, w, (uint32_t)UI_CMD_CLOSE);
	}
}

void ui_core_run_deferred(ui_window* w)
{
	uint32_t delivered = 0;
	if (w->draining_deferred != 0)
	{
		return;
	}
	w->draining_deferred = 1;
	while (w->call_depth == 0 && delivered < 1024u)
	{
		ui_deferred d;
		delivered += 1;
		if (w->blur_count != 0)
		{
			/* A control's commit comes before what its loss of the keyboard led to. */
			ui_core_run_blurs(w);
			continue;
		}
		if (w->deferred_count == 0)
		{
			if (w->close_pending == 0)
			{
				break;
			}
			run_close(w);
			continue;
		}
		d = w->deferred[0];
		remove_deferred(w, 0);
		if (d.has_text != 0)
		{
			d.event.in.text = dd_string_make(w->deferred_text + d.text_at, d.text_len);
		}
		if (d.view == NULL)
		{
			(void)ui_core_call_window(w, &d.event, NULL);
		}
		else if (d.event.type == (uint16_t)UI_EV_CLOSED)
		{
			/* A closed view is no longer shown; it hears this with what it was shown with. */
			if (d.fn != NULL)
			{
				(void)invoke(w, d.view, d.fn, d.app, &d.event, NULL);
			}
		}
		else if (still_shown(w, d.view, d.generation))
		{
			if (ui_core_call(w, d.view, &d.event, NULL) == UI_DEFAULT && d.window_too != 0)
			{
				(void)ui_core_call_window(w, &d.event, NULL);
			}
		}
		else if (d.window_too != 0)
		{
			(void)ui_core_call_window(w, &d.event, NULL);
		}
		if (w->deferred_count == 0)
		{
			w->deferred_text_used = 0;
		}
	}
	w->draining_deferred = 0;
}

/* ---- What a control means ------------------------------------------------------------------------------------- */

static ui_event control_event(const ui_ctx* c, uint16_t type, uint64_t item)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	e.via = c->via;
	e.id = c->row < c->count ? c->defs[c->row].id : 0;
	e.item = item != 0 ? item : (c->element != 0 ? (uint64_t)(c->element - 1) : 0);
	return e;
}

uint32_t ui_emit(ui_input_ctx* ic, uint16_t type, uint64_t item)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event e = control_event(c, type, item);
	return ui_core_call(c->window, c->view, &e, NULL);
}

uint32_t ui_emit_value(ui_input_ctx* ic, uint16_t type, uint64_t item, int64_t value)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event e = control_event(c, type, item);
	e.in.value = value;
	return ui_core_call(c->window, c->view, &e, NULL);
}

uint32_t ui_emit_number(ui_input_ctx* ic, uint16_t type, uint64_t item, double number)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event e = control_event(c, type, item);
	e.in.number = number;
	return ui_core_call(c->window, c->view, &e, NULL);
}

uint32_t ui_emit_text(ui_input_ctx* ic, uint16_t type, uint64_t item, dd_string text)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event e = control_event(c, type, item);
	e.in.text = text;
	return ui_core_call(c->window, c->view, &e, NULL);
}

uint32_t ui_emit_event(ui_input_ctx* ic, const ui_event* e)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event copy = *e;
	if (copy.id == 0 && c->row < c->count)
	{
		copy.id = c->defs[c->row].id;
	}
	if (copy.via == 0)
	{
		copy.via = c->via;
	}
	return ui_core_call(c->window, c->view, &copy, NULL);
}

/* The view a command from view goes to: a popup's commands go to the view that opened it. */
static ui_view* command_target(ui_window* w, ui_view* view)
{
	uint32_t guard = 0;
	while (view != NULL && view->fn == ui_core_popup_fn && guard < 16)
	{
		const ui_popup_rt* p = (const ui_popup_rt*)view->app;
		view = p != NULL ? p->owner_view : NULL;
		guard += 1;
	}
	return view != NULL ? view : w->focus;
}

void ui_emit_command(ui_input_ctx* ic, uint32_t command, uint64_t item)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t from = c->row < c->count ? c->defs[c->row].id : 0;
	ui_core_command(c->window, command_target(c->window, c->view), from, command, item, c->via, true);
}

/* Runs one of ui's own commands through the control with view's keyboard: whether it did. */
static bool run_own(ui_window* w, ui_view* view, uint32_t command, bool run, uint16_t via)
{
	uint32_t row = 0;
	uint32_t element = 0;
	uint8_t* base = NULL;
	const ui_kind_ops* ops;
	ui_kind kind;
	ui_input_ctx ic;
	if (view == NULL || !ui_core_focused(w, view, &row, &element, &base))
	{
		return false;
	}
	if (!ui_kind_from_u16(view->def[row].kind, &kind))
	{
		return false;
	}
	ops = ui_kind_ops_of(kind);
	if (ops == NULL || ops->command == NULL)
	{
		return false;
	}
	ui_core_input_ctx(w, view, row, ui_core_block_at(view, base), element, via, &ic);
	return ops->command(&ic, &view->def[row], ui_core_state(base, &view->def[row]), command, run);
}

bool ui_core_can_run(ui_window* w, uint32_t command)
{
	switch (command)
	{
	case UI_CMD_MINIMISE:
	case UI_CMD_MAXIMISE:
	case UI_CMD_CLOSE:
	case UI_CMD_NEXT_VIEW:
	case UI_CMD_MORE:
	case UI_CMD_CONTEXT_MENU: return true;
	default: return run_own(w, w->focus, command, false, (uint16_t)UI_VIA_NONE);
	}
}

/* Moves the keyboard to the next view of the window, slots in order. */
static void next_view(ui_window* w)
{
	uint32_t i;
	uint32_t start = 0;
	uint32_t n = w->config.slots;
	if (n == 0)
	{
		return;
	}
	for (i = 0; i < n; ++i)
	{
		if (w->slots[i].view != NULL && w->slots[i].view == w->focus)
		{
			start = i + 1;
		}
	}
	for (i = 0; i < n; ++i)
	{
		ui_slot_rt* s = &w->slots[(start + i) % n];
		if (s->view != NULL && s->shown != 0 && s->view != w->focus)
		{
			ui_window_set_focus(w, s->view);
			return;
		}
	}
}

/* Whether the agent's session grants the tier command needs: its table's, reading where it has none. */
static bool agent_may(const ui_window* w, uint32_t command)
{
	if (command == (uint32_t)UI_CMD_CLOSE)
	{
		return false;
	}
	const ui_command* c = ui_app_command(w->config.tables, command);
	uint32_t tier = c != NULL ? (uint32_t)c->tier : (uint32_t)UI_AGENT_TIER_READ;
	if (tier >= (uint32_t)UI_AGENT_TIER_REFUSED)
	{
		return false;
	}
	return ((w->agent_tiers | (1u << UI_AGENT_TIER_READ)) & (1u << tier)) != 0;
}

void ui_window_set_agent_tiers(ui_window* w, uint32_t tiers)
{
	w->agent_tiers = (tiers | (1u << UI_AGENT_TIER_READ)) & ~(1u << UI_AGENT_TIER_REFUSED);
}

uint32_t ui_window_agent_refused(ui_window* w)
{
	uint32_t command = w->agent_refused;
	w->agent_refused = 0;
	return command;
}

void ui_core_command(ui_window* w, ui_view* view, uint32_t from_id, uint32_t command, uint64_t item, uint16_t via,
                     bool window)
{
	ui_event e;
	ui_view* target = view != NULL ? view : w->focus;
	uint8_t state = ui_app_command_state(w->config.tables, command);
	if ((state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0)
	{
		return;
	}
	/* Whatever path brought it - a press, a menu's row, a key - an agent runs only what its tiers grant. */
	if (via == (uint16_t)UI_VIA_AGENT && !agent_may(w, command))
	{
		w->agent_refused = command;
		return;
	}
	if (command >= (uint32_t)UI_CMD_FIRST && command <= (uint32_t)UI_CMD_LAST)
	{
		const ui_host* h = w->config.host;
		switch (command)
		{
		case UI_CMD_MINIMISE:
		case UI_CMD_MAXIMISE:
			if (h->window_command != NULL)
			{
				h->window_command(h->ctx, w, command);
			}
			return;
		case UI_CMD_CLOSE:
			if (w->call_depth > 0)
			{
				/* A callback runs, whose view cannot be asked whether the window may close: asked once it returns. */
				w->close_pending = 1;
			}
			else if (ui_window_may_close(w) && h->window_command != NULL)
			{
				h->window_command(h->ctx, w, command);
			}
			return;
		case UI_CMD_NEXT_VIEW: next_view(w); return;
		default:
			if (run_own(w, w->focus, command, true, via))
			{
				return;
			}
			break;
		}
	}
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_COMMAND;
	e.via = via;
	e.id = command;
	e.item = item;
	e.in.value = (int64_t)from_id;
	if (w->call_depth > 0 && window && w->config.fn != NULL && target != NULL && target->window == w &&
	    target->fn != NULL && !is_core_fn(target->fn))
	{
		/* The view's answer, which says whether the window hears it too, comes once the callback running returns. */
		const uint32_t at = w->deferred_count;
		defer_event(w, target, &e, false);
		if (w->deferred_count > at)
		{
			w->deferred[at].window_too = 1;
		}
		return;
	}
	if ((target == NULL || ui_core_call(w, target, &e, NULL) == UI_DEFAULT) && window)
	{
		(void)ui_core_call_window(w, &e, NULL);
	}
}

dd_status ui_command_run(ui_window* w, uint32_t id, uint64_t item, uint16_t via)
{
	const ui_command* command = ui_app_command(w->config.tables, id);
	uint8_t state = ui_app_command_state(w->config.tables, id);
	if (command == NULL)
	{
		return DD_NOT_FOUND;
	}
	if ((state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0)
	{
		return DD_ACCESS_DENIED;
	}
	if (via == (uint16_t)UI_VIA_AGENT && !agent_may(w, id))
	{
		w->agent_refused = id;
		return DD_ACCESS_DENIED;
	}
	ui_core_begin(w);
	ui_core_command(w, w->focus, 0, id, item, via, true);
	ui_core_end(w);
	return DD_OK;
}

/* ---- Questions ------------------------------------------------------------------------------------------------ */

uint32_t ui_query(ui_ctx* c, const ui_event* q, const ui_reply** answer)
{
	ui_event e = *q;
	ui_reply* reply;
	uint32_t code;
	if (!ui_core_may_ask(c->window, c->view))
	{
		/* The reply may hold the answer being given: it is left alone, and this one answered by default. */
		*answer = empty_reply(&c->window->notice, q->type);
		return UI_DEFAULT;
	}
	reply = ui_core_reply(c->window, q->type);
	if (e.id == 0 && c->row < c->count)
	{
		e.id = c->defs[c->row].id;
	}
	if (e.via == 0)
	{
		e.via = c->via;
	}
	code = ui_core_call(c->window, c->view, &e, reply);
	*answer = reply;
	return code;
}

bool ui_query_code_link(ui_ctx* c, txt_location at, uint32_t style, txt_selection* span, bool* passive)
{
	const ui_event q = {.type = UI_Q_CODE_LINK, .in.code_link = {.at = at, .style = style}};
	const ui_reply* answer = NULL;
	if (passive != NULL)
	{
		*passive = false;
	}
	if (ui_query(c, &q, &answer) != UI_ANSWERED || (answer->has & UI_HAS_CODE_LINK) == 0)
	{
		return false;
	}
	*span = answer->code_link;
	if (passive != NULL && (answer->has & UI_HAS_BOOL) != 0 && !answer->yes)
	{
		*passive = true;
	}
	return true;
}

uint32_t ui_query_picture(ui_ctx* c, uint64_t item, ld_size pixels, draw_texture_ref* texture, ld_size* size,
                          uint32_t* fallback_icon)
{
	ui_event q;
	const ui_reply* r = NULL;
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_PICTURE;
	q.item = item;
	q.in.pixels = pixels;
	if (ui_query(c, &q, &r) != UI_ANSWERED)
	{
		return UI_PICTURE_NONE;
	}
	if (fallback_icon != NULL)
	{
		*fallback_icon = r->effects_or_picture_icon;
	}
	if (ui_answer_picture(r, texture, size))
	{
		return UI_PICTURE_SHOWN;
	}
	return ui_answer_pending(r) ? UI_PICTURE_PENDING : UI_PICTURE_NONE;
}

bool ui_query_text(ui_ctx* c, uint16_t type, uint64_t item, int64_t value, dd_string* out)
{
	ui_event q;
	const ui_reply* r = NULL;
	memset(&q, 0, sizeof q);
	q.type = type;
	q.item = item;
	q.in.value = value;
	if (ui_query(c, &q, &r) != UI_ANSWERED || (r->has & UI_HAS_TEXT) == 0)
	{
		*out = dd_string_make(NULL, 0);
		return false;
	}
	*out = ui_answer_text(r);
	return true;
}

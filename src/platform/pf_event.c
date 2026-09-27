// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the system reports. A backend hands each report to pf_core_event, which routes it: input to the
// window's ui - or to its owner's, from a popup, with the popup's surface - the window's size and focus to its record,
// a close request to the window's views, a drop to the view it lands on, the session's changes to the platform and its
// listener. While a callback of the application's runs, a report waits for its end; the state of the keyboard and the
// pointer is kept here for what polls it.

#include "pf_internal.h"

#include <math.h>
#include <string.h>

/* ---- The keyboard and the pointer -------------------------------------------------------------------------------- */

bool pf_key_state_get(uint16_t key)
{
	return key < PF_KEY_LIMIT && (pf.keys[key >> 3] & (1u << (key & 7u))) != 0;
}

void pf_key_state_set(uint16_t key, bool down)
{
	if (key >= PF_KEY_LIMIT)
	{
		return;
	}
	const uint8_t bit = (uint8_t)(1u << (key & 7u));
	if (down)
	{
		pf.keys[key >> 3] = (uint8_t)(pf.keys[key >> 3] | bit);
	}
	else
	{
		pf.keys[key >> 3] = (uint8_t)(pf.keys[key >> 3] & (uint8_t)~bit);
	}
}

void pf_key_state_clear(void)
{
	memset(pf.keys, 0, sizeof pf.keys);
}

bool pf_key_down(uint16_t key)
{
	return pf_key_state_get(key);
}

uint16_t pf_modifiers(void)
{
	return pf.mods;
}

double pf_idle_seconds(void)
{
	const uint64_t now = pf_now_ns();
	return now > pf.last_input_ns ? (double)(now - pf.last_input_ns) / 1e9 : 0.0;
}

void pf_note_input(void)
{
	pf.last_input_ns = pf_now_ns();
}

int32_t pf_wheel_pixels(const struct pf_window* window, double detents)
{
	const double scale = window != NULL && window->scale > 0.0 ? window->scale : 1.0;
	const double pixels = detents * 48.0 * scale;
	return (int32_t)(pixels < 0.0 ? ceil(pixels - 0.5) : floor(pixels + 0.5));
}

dd_status pf_window_pointer(uint64_t key, pf_pointer* out)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	*out = w->pointer;
	return DD_OK;
}

/* ---- Routing input ----------------------------------------------------------------------------------------------- */

void pf_track_input(pf_window* w, const ui_input* in)
{
	pf.mods = (uint16_t)(in->mods & (UI_MOD_SHIFT | UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META));
	ld_point at;
	at.x = (int32_t)floorf(in->at.x);
	at.y = (int32_t)floorf(in->at.y);
	switch ((ui_input_kind)in->kind)
	{
	case UI_IN_KEY_DOWN:
		pf_key_state_set(in->key, true);
		pf.last_input_ns = pf_now_ns();
		break;
	case UI_IN_KEY_UP: pf_key_state_set(in->key, false); break;
	case UI_IN_POINTER_MOVE:
		if (at.x != w->pointer.at.x || at.y != w->pointer.at.y)
		{
			pf.last_input_ns = pf_now_ns();
		}
		w->pointer.at = at;
		w->pointer.inside = true;
		break;
	case UI_IN_POINTER_DOWN:
		w->pointer.at = at;
		w->pointer.inside = true;
		if (in->button < 32)
		{
			/* A press holds the pointer until its last button is let go, as the system's own controls do: a drag that
			   leaves the window is still the window's, and so is its release. */
			const bool first = w->pointer.buttons == 0;
			w->pointer.buttons |= UINT32_C(1) << in->button;
			if (first)
			{
				pf_window_ask_capture(w, true);
			}
		}
		pf.last_input_ns = pf_now_ns();
		break;
	case UI_IN_POINTER_UP:
		w->pointer.at = at;
		if (in->button < 32)
		{
			w->pointer.buttons &= ~(UINT32_C(1) << in->button);
			if (w->pointer.buttons == 0)
			{
				pf_window_ask_capture(w, false);
			}
		}
		pf.last_input_ns = pf_now_ns();
		break;
	case UI_IN_POINTER_LEAVE: w->pointer.inside = false; break;
	case UI_IN_WHEEL:
	case UI_IN_ZOOM:
	case UI_IN_TEXT:
	case UI_IN_COMPOSE: pf.last_input_ns = pf_now_ns(); break;
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			pf_key_state_clear();
		}
		break;
	case UI_IN_CAPTURE_LOST:
		/* The system took the pointer: the press it was held for is over, and the next one asks again. */
		w->pointer.buttons = 0;
		w->requested.capture = false;
		break;
	case UI_IN_DRAG_ENTER:
	case UI_IN_DRAG_OVER:
	case UI_IN_DRAG_LEAVE:
	case UI_IN_DROP:
	case UI_IN_DRAG_DONE:
	case UI_IN_CLOSED:
	case UI_IN_MOVED: break;
	}
}

static uint32_t input_event(pf_window* w, const pf_event* e)
{
	pf_input in = e->input;
	if (in.time_ms == 0)
	{
		in.time_ms = pf_now_ms();
	}
	return pf_ui_route(w, &in) ? (uint32_t)PF_INPUT_HANDLED : 0u;
}
/* What a drag or a drop may do, as bits: what the source allows - all three where it says nothing - narrowed to what
   the keys held ask for, where the source allows it: Shift a move, Ctrl a copy, Ctrl and Shift a link. Of these the
   window's ui chooses the one it does (ui_input.effects, ui_window_drop_effect). */
static uint32_t offered_of(const pf_event* e)
{
	const uint32_t all = (uint32_t)(PF_DROP_COPY | PF_DROP_MOVE | PF_DROP_LINK);
	const uint32_t allowed = (e->effect & all) != 0 ? (e->effect & all) : all;
	const bool shift = (e->input.mods & PF_MOD_SHIFT) != 0;
	const bool ctrl = (e->input.mods & PF_MOD_CTRL) != 0;
	uint32_t wanted = 0;
	if (shift && ctrl)
	{
		wanted = PF_DROP_LINK;
	}
	else if (shift)
	{
		wanted = PF_DROP_MOVE;
	}
	else if (ctrl)
	{
		wanted = PF_DROP_COPY;
	}
	return (allowed & wanted) != 0 ? wanted : allowed;
}

/* What is dropped is made one packed list, from the run's allocator, which the window's ui hears where it landed and
   the platform gives back after. Its effect is what the drop offers the ui. */
static const pf_paths_block* drop_pack(const pf_event* e)
{
	dd_pack pack = dd_pack_alloc(pf_alloc());
	const pf_paths_block* paths = NULL;
	const uint32_t kind = e->paths_kind != 0 ? e->paths_kind : (uint32_t)PF_PATHS_FILES;
	if (pf_paths_pack(e->items, kind, 0, 0, offered_of(e), &pack, &paths) != DD_OK)
	{
		pf_note("drop", "a drop was refused: no memory for what it carried");
		return NULL;
	}
	return paths;
}

/* The drop heard by the window's ui, and given back: the effect the ui says it did, of those offered, which the source
   is told; 0 where nothing took it. */
static uint32_t drop_deliver(pf_window* w, const pf_event* e, const pf_paths_block* paths)
{
	uint32_t effect = 0;
	const pf_window* owner = w->kind == PF_WINDOW_POPUP ? w->owner : w;
	if (owner != NULL && !owner->closing && (owner->flags & PF_WINDOW_ACCEPTS_DROPS) != 0 && owner->ui != NULL)
	{
		effect = pf_ui_drop(w, e, offered_of(e), paths);
	}
	dd_block_free(&paths->header, pf_alloc());
	return effect;
}
static uint32_t dispatch(pf_window* w, const pf_event* e)
{
	switch ((pf_event_kind)e->kind)
	{
	case PF_EV_INPUT:
		if (w == NULL || w->closing)
		{
			return 0;
		}
		return input_event(w, e);
	case PF_EV_SIZE:
		if (w != NULL)
		{
			w->native_dirty = true;
			w->blocked = false;
		}
		return 0;
	case PF_EV_CLOSE:
		if (w != NULL && !w->closing)
		{
			pf_ui_close_requested(w);
		}
		return 0;
	case PF_EV_FOCUS:
	{
		if (w == NULL || w->closing)
		{
			return 0;
		}
		w->focused = e->flag;
		if (!e->flag)
		{
			pf_key_state_clear();
		}
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = PF_IN_FOCUS;
		in.button = e->flag ? 1 : 0;
		in.time_ms = pf_now_ms();
		return pf_ui_route(w, &in) ? (uint32_t)PF_INPUT_HANDLED : 0u;
	}
	case PF_EV_ACTIVE:
		if (w != NULL && !w->closing && w->kind != PF_WINDOW_POPUP)
		{
			w->active = e->flag;
			w->native_dirty = true;
			w->needs_frame = true;
		}
		return 0;
	case PF_EV_EXPOSE:
		if (w != NULL)
		{
			const ld_rect whole = pf_rect_of_size(w->client);
			const ld_rect part = ld_rect_is_empty(e->rect) ? whole : ld_rect_intersect(e->rect, whole);
			w->damage = ld_rect_is_empty(w->damage) ? part : ld_rect_union(w->damage, part);
			w->native_dirty = true;
			w->blocked = false;
		}
		return 0;
	case PF_EV_DROP:
		if (w != NULL && !w->closing)
		{
			const pf_paths_block* paths = drop_pack(e);
			if (paths != NULL)
			{
				return drop_deliver(w, e, paths);
			}
		}
		return 0;
	case PF_EV_SYSTEM:
		if (e->value >= (uint32_t)PF_SYS_OPTIONS_CHANGED && e->value <= (uint32_t)PF_SYSTEM_EVENT_COUNT)
		{
			pf_system_report((pf_system_event)e->value);
		}
		return 0;
	case PF_EV_MENU:
		if (w != NULL && !w->closing && w->kind != PF_WINDOW_POPUP && w->ui != NULL)
		{
			pf_ui_menu_chosen(w, e->value);
		}
		return 0;
	case PF_EV_DRAG_DONE:
		if (w != NULL && !w->closing && w->kind != PF_WINDOW_POPUP && w->ui != NULL)
		{
			pf_ui_drag_done(w, e->effect);
		}
		return 0;
	case PF_EV_DRAG:
		if (w == NULL || w->closing)
		{
			return 0;
		}
		return pf_ui_drag(w, e, offered_of(e));
	}
	return 0;
}

/* ---- Reports that wait ------------------------------------------------------------------------------------------- */

_Static_assert(PF_SYSTEM_EVENT_COUNT < 32, "the deferred system events are a bit each of a uint32_t");

/* A report that only says what to read again - a size, an exposed part - and one kept for the same window before it:
   the two become one, so that a burst of them does not fill the queue. */
static bool coalesce(const pf_window* w, const pf_event* e)
{
	if (e->kind != PF_EV_SIZE && e->kind != PF_EV_EXPOSE)
	{
		return false;
	}
	for (uint32_t i = 0; i < pf.deferred_count; ++i)
	{
		pf_deferred* d = &pf.deferred[i];
		if (d->window != w || d->event.kind != e->kind)
		{
			continue;
		}
		if (e->kind == PF_EV_EXPOSE)
		{
			/* An empty rect is the whole window. */
			const bool whole = ld_rect_is_empty(d->event.rect) || ld_rect_is_empty(e->rect);
			d->event.rect = whole ? (ld_rect){0} : ld_rect_union(d->event.rect, e->rect);
		}
		return true;
	}
	return false;
}

/* False where the report is not kept: it is dropped, and the log is told at the next flush. */
static bool defer_report(pf_window* w, const pf_event* e)
{
	/* System events (device lost, session ending, etc.) live in a bitmask so they can never be dropped by a burst of
	   deferred input. */
	if (e->kind == PF_EV_SYSTEM)
	{
		if (e->value >= (uint32_t)PF_SYS_OPTIONS_CHANGED && e->value <= (uint32_t)PF_SYSTEM_EVENT_COUNT)
		{
			pf.deferred_system |= UINT32_C(1) << e->value;
		}
		return true;
	}
	if (coalesce(w, e))
	{
		return true;
	}
	if (pf.deferred_count >= PF_DEFERRED_CAP)
	{
		return false;
	}
	pf_deferred* d = &pf.deferred[pf.deferred_count];
	d->window = w;
	d->window_seq = w != NULL ? w->seq : 0;
	d->event = *e;
	d->event.items.p = NULL;
	d->event.items.len = 0;
	d->drop = NULL;
	/* A drop carries what is valid only for the call: it is packed now and heard when the callback returns. */
	if (e->kind == PF_EV_DROP)
	{
		if (w == NULL)
		{
			return false;
		}
		d->drop = drop_pack(e);
		if (d->drop == NULL)
		{
			return false;
		}
		++pf.deferred_count;
		return true;
	}
	const dd_string text = e->input.text;
	if (text.len != 0)
	{
		if (text.len > (size_t)(PF_DEFERRED_TEXT - pf.deferred_text_used))
		{
			return false;
		}
		uint8_t* at = pf.deferred_text + pf.deferred_text_used;
		memcpy(at, text.p, text.len);
		pf.deferred_text_used += (uint32_t)text.len;
		d->event.input.text = dd_string_make(at, text.len);
	}
	++pf.deferred_count;
	return true;
}

static bool defer(pf_window* w, const pf_event* e)
{
	/* A drag's answer is wanted now, and the next move asks again: only its leaving waits, so the ui forgets it. */
	if (e->kind == PF_EV_DRAG && e->value != (uint32_t)PF_DRAG_LEAVE)
	{
		return false;
	}
	if (defer_report(w, e))
	{
		return true;
	}
	++pf.deferred_dropped;
	return false;
}

/* Whether the window a report was kept for is still open: a report kept may outlive it, and a record made since at the
   same address is another window's. */
static bool still_open(const pf_deferred* d)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		const pf_window* w = pf.windows[i];
		if (w != NULL && w == d->window)
		{
			return w->seq == d->window_seq && w->native != NULL;
		}
	}
	return false;
}

static pf_deferred flush_items[PF_DEFERRED_CAP];
static uint8_t flush_text[PF_DEFERRED_TEXT];

void pf_events_flush(void)
{
	if (pf.flushing || pf.busy != 0)
	{
		return;
	}
	pf.flushing = true;
	if (pf.deferred_dropped != 0)
	{
		pf.deferred_dropped = 0;
		pf_note("events", "reports that came while a callback ran found no room, and were dropped");
	}
	/* Snapshot and reset the deferred queues before draining so cascading events generated during dispatch start fresh
	   at slot 0 without exhausting the 64-slot buffer. */
	for (uint32_t wave = 0; wave < 8 && (pf.deferred_system != 0 || pf.deferred_count != 0); ++wave)
	{
		const uint32_t sys_mask = pf.deferred_system;
		pf.deferred_system = 0;
		const uint32_t count = pf.deferred_count;
		const uint32_t text_used = pf.deferred_text_used;
		if (count != 0)
		{
			memcpy(flush_items, pf.deferred, (size_t)count * sizeof(pf_deferred));
			if (text_used != 0)
			{
				memcpy(flush_text, pf.deferred_text, text_used);
			}
			for (uint32_t i = 0; i < count; ++i)
			{
				if (flush_items[i].event.input.text.len != 0 && flush_items[i].event.input.text.p != NULL)
				{
					const size_t off = (size_t)(flush_items[i].event.input.text.p - pf.deferred_text);
					flush_items[i].event.input.text.p = flush_text + off;
				}
			}
		}
		pf.deferred_count = 0;
		pf.deferred_text_used = 0;

		for (uint32_t ev = (uint32_t)PF_SYS_OPTIONS_CHANGED; ev <= (uint32_t)PF_SYSTEM_EVENT_COUNT; ++ev)
		{
			if ((sys_mask & (UINT32_C(1) << ev)) != 0)
			{
				pf_system_report((pf_system_event)ev);
			}
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			const pf_deferred d = flush_items[i];
			if (d.window != NULL && !still_open(&d))
			{
				if (d.drop != NULL)
				{
					dd_block_free(&d.drop->header, pf_alloc());
				}
				continue;
			}
			if (d.drop != NULL)
			{
				(void)drop_deliver(d.window, &d.event, d.drop);
				continue;
			}
			(void)dispatch(d.window, &d.event);
		}
	}
	pf.flushing = false;
}

void pf_events_clear(void)
{
	for (uint32_t i = 0; i < pf.deferred_count; ++i)
	{
		if (pf.deferred[i].drop != NULL)
		{
			dd_block_free(&pf.deferred[i].drop->header, pf_alloc());
		}
	}
	pf.deferred_count = 0;
	pf.deferred_system = 0;
	pf.deferred_text_used = 0;
	pf.deferred_dropped = 0;
}

uint32_t pf_core_event(struct pf_window* window, const pf_event* event)
{
	if (!pf_is_running() || event == NULL)
	{
		return 0;
	}
	if (window != NULL && (window->native == NULL || window->closing))
	{
		return 0;
	}
	/* The session's end does not wait for a callback to return: the system may end the process as its report returns,
	   so the application stops - and saves - now, inside whatever it was doing. */
	const bool session_ending = event->kind == PF_EV_SYSTEM && event->value == (uint32_t)PF_SYS_SESSION_ENDING;
	if (pf.busy != 0 && !session_ending)
	{
		if ((event->kind == PF_EV_DROP || event->kind == PF_EV_DRAG) && event->image != NULL)
		{
			return 0;
		}
		(void)defer(window, event);
		return 0;
	}
	const uint32_t answer = dispatch(window, event);
	/* A drop's and a drag's answer is an effect; anything else's is whether it was taken. */
	return event->kind == PF_EV_DROP || event->kind == PF_EV_DRAG ? answer : answer & PF_INPUT_HANDLED;
}

dd_status pf_window_input(uint64_t key, const pf_input* input, uint32_t* result)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL || w->closing)
	{
		return DD_NOT_FOUND;
	}
	if (input == NULL || input->kind == PF_IN_NONE || input->kind >= PF_INPUT_KIND_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input = *input;
	uint32_t r = 0;
	if (pf.busy != 0)
	{
		if (!defer(w, &e))
		{
			return DD_LIMIT;
		}
		r = PF_INPUT_DEFERRED;
	}
	else
	{
		r = dispatch(w, &e) & PF_INPUT_HANDLED;
	}
	if (result != NULL)
	{
		*result = r;
	}
	return DD_OK;
}

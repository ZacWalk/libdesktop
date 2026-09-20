// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: windows and popups. Each is one block from the run's allocator - the loop's record, the system's record of
// it, and its ui - held in a table by pointer; the application names its windows by key, and a window's ui names its
// popups by id. Here are opening and closing, what one pass does for one window - read the system's window again, draw
// a frame where one is owed and present it - what a window asks of the system, kept so it is asked once for each
// change, and the hit test of a drawn caption.

#include "pf_internal.h"
#include "../ui/ui_popup.h"
#include <math.h>
#include <string.h>

/* ---- The table --------------------------------------------------------------------------------------------------- */

pf_window* pf_window_find(uint64_t key)
{
	if (key == PF_NO_WINDOW)
	{
		return NULL;
	}
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && w->kind != PF_WINDOW_POPUP && w->key == key)
		{
			return w;
		}
	}
	return NULL;
}

pf_window* pf_popup_find(const pf_window* owner, uint32_t id)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && !w->closing && w->kind == PF_WINDOW_POPUP && w->owner == owner && w->popup_id == id)
		{
			return w;
		}
	}
	return NULL;
}

pf_window* pf_window_of_ui(const struct ui_window* ui)
{
	if (ui == NULL)
	{
		return NULL;
	}
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && w->ui == ui)
		{
			return w;
		}
	}
	return NULL;
}

pf_window* pf_window_at(uint32_t index)
{
	uint64_t listed = 0; /* the order of the last window counted; the next is the least above it */
	for (uint32_t n = 0;; ++n)
	{
		pf_window* next = NULL;
		for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
		{
			pf_window* w = pf.windows[i];
			if (w == NULL || w->closing || w->native == NULL || w->seq <= listed)
			{
				continue;
			}
			if (next == NULL || w->seq < next->seq)
			{
				next = w;
			}
		}
		if (next == NULL || n == index)
		{
			return next;
		}
		listed = next->seq;
	}
}

/* The application window that opened first: the owner of a dialog that names none. */
static pf_window* first_window(void)
{
	pf_window* first = NULL;
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w == NULL || w->closing || w->kind == PF_WINDOW_POPUP || w->native == NULL)
		{
			continue;
		}
		if (first == NULL || w->seq < first->seq)
		{
			first = w;
		}
	}
	return first;
}

static int32_t free_slot(void)
{
	for (int32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] == NULL)
		{
			return i;
		}
	}
	return -1;
}

static size_t align16(size_t n)
{
	size_t out = 0;
	LD_CHECK(dd_align_size(n, 16, &out));
	return out;
}

/* A window's block: the record, then the system's record of it, then its ui, which is aligned to 16 within the block -
   the allocator's 8 made good by 8 bytes more - and zeroed. */
static pf_window* window_make(uint32_t kind, uint32_t flags)
{
	const size_t record = align16(sizeof(pf_window));
	const size_t native = align16(pf_native_size());
	const size_t ui = pf_ui_size(kind);
	size_t total = 0;
	if (!dd_add_size(record, native, &total) || !dd_add_size(total, ui, &total) ||
	    !dd_add_size(total, ui != 0 ? 8u : 0u, &total))
	{
		return NULL;
	}
	uint8_t* block = (uint8_t*)dd_alloc(pf_alloc(), total);
	if (block == NULL)
	{
		return NULL;
	}
	memset(block, 0, total);
	pf_window* w = (pf_window*)(void*)block;
	w->block_size = total;
	w->kind = kind;
	w->flags = flags;
	w->alpha = 255;
	if (ui != 0)
	{
		uint8_t* at = block + record + native;
		at += (16u - ((uintptr_t)at & 15u)) & 15u;
		w->ui_block = dd_slice_u8_make(at, ui);
	}
	dd_arena_init_growable(&w->frame_arena, pf_alloc(), PF_FRAME_CHUNK);
	return w;
}

static dd_slice_u8 native_block(pf_window* w)
{
	return dd_slice_u8_make((uint8_t*)(void*)w + align16(sizeof(pf_window)), pf_native_size());
}

/* Gives back what the window holds and its block: its ui has closed and its native window has gone. */
static void window_free(pf_window* w)
{
	dd_arena_free(&w->frame_arena);
	dd_free(pf_alloc(), w, w->block_size);
}

static void window_destroy_now(pf_window* w)
{
	if (w->owner_disabled && w->owner != NULL && w->owner->native != NULL && !w->owner->closing)
	{
		pf_native_set_enabled(w->owner->native, true);
	}
	if (w->ui != NULL)
	{
		pf_busy_enter();
		pf_ui_close(w);
		pf_busy_leave();
		w->ui = NULL;
	}
	if (w->kind == PF_WINDOW_POPUP && w->owner != NULL)
	{
		/* What the popup showed is its owner's: those layers go with it, and where it covered the owner is not
		   affected. */
		pf_layers_free_surface(w->owner, w->popup_id);
	}
	if (w->native != NULL)
	{
		pf_native_window_destroy(w->native);
		w->native = NULL;
	}
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] == w)
		{
			pf.windows[i] = NULL;
			--pf.window_count;
		}
	}
	window_free(w);
}
static bool has_live_owned(const pf_window* w)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] != NULL && pf.windows[i]->owner == w)
		{
			return true;
		}
	}
	return false;
}

/* The window closes, and with it everything it owns - its dialogs, its presentations, its popups, theirs - found in
   turns of the table until a turn finds no more. */
void pf_window_mark_closing(pf_window* w)
{
	w->closing = true;
	bool marked = true;
	while (marked)
	{
		marked = false;
		for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
		{
			pf_window* o = pf.windows[i];
			if (o != NULL && !o->closing && o->owner != NULL && o->owner->closing)
			{
				o->closing = true;
				marked = true;
			}
		}
	}
}

void pf_window_dispatch_enter(pf_window* w)
{
	if (w != NULL)
	{
		++w->dispatch_depth;
	}
}

void pf_window_dispatch_leave(pf_window* w)
{
	if (w != NULL && w->dispatch_depth != 0)
	{
		--w->dispatch_depth;
		if (w->dispatch_depth == 0 && w->closing && !pf.in_pass && pf_is_running())
		{
			pf_native_wake();
		}
	}
}

/* Destroys what was closed, what it owns first, so no native window outlives its owner. A window whose native
   window procedure is still on the stack (dispatch_depth > 0) is deferred until it unwinds. */
void pf_windows_reap(void)
{
	bool again = true;
	while (again)
	{
		again = false;
		for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
		{
			pf_window* w = pf.windows[i];
			if (w == NULL || !w->closing || w->dispatch_depth != 0 || has_live_owned(w))
			{
				continue;
			}
			window_destroy_now(w);
			again = true;
		}
	}
	if (pf.had_window && pf.window_count == 0 && !pf.config.keep_running && !pf.in_pass && pf_is_running())
	{
		sys_atomic_store_u32(&pf.quit_flag, 1);
	}
}

void pf_windows_close_all(void)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] != NULL)
		{
			pf_window_mark_closing(pf.windows[i]);
		}
	}
	pf_windows_reap();
}

/* ---- Opening and closing ----------------------------------------------------------------------------------------- */

static ld_size logical_default(ld_size size)
{
	if (size.width <= 0)
	{
		size.width = PF_DEFAULT_WIDTH;
	}
	if (size.height <= 0)
	{
		size.height = PF_DEFAULT_HEIGHT;
	}
	return size;
}

/* The title kept of a window, cut to what fits at a character's edge. */
static void set_title(pf_window* w, dd_string title)
{
	size_t len = title.len < PF_TITLE_MAX ? title.len : PF_TITLE_MAX;
	while (len < title.len && len > 0 && (title.p[len] & 0xC0u) == 0x80u)
	{
		--len;
	}
	if (len != 0)
	{
		memcpy(w->title, title.p, len);
	}
	w->title_len = (uint16_t)len;
}

static dd_status native_open(pf_window* w, pf_native_desc* nd)
{
	dd_status status = pf_native_window_create(nd, native_block(w), &w->native);
	if (status != DD_OK)
	{
		w->native = NULL;
		return status;
	}
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(w->native, &state);
	w->client = state.client;
	w->scale = state.scale > 0.0 ? state.scale : 1.0;
	w->focused = state.focused;
	w->maximised_seen = state.maximised;
	w->fullscreen_seen = state.fullscreen;
	w->minimised = state.minimised;
	w->occluded = state.occluded;
	return DD_OK;
}

/* Puts a window made but not yet in the table into it, or gives it back where the table is full. */
static bool table_put(pf_window* w)
{
	const int32_t slot = free_slot();
	if (slot < 0)
	{
		return false;
	}
	pf.windows[slot] = w;
	++pf.window_count;
	w->seq = ++pf.window_seq;
	return true;
}

dd_status pf_window_open(uint64_t key, const pf_window_desc* desc)
{
	LD_CHECK(desc != NULL);
	if (!pf_is_running())
	{
		return DD_NOT_FOUND;
	}
	LD_CHECK(pf_is_ui_thread());
	if (key == PF_NO_WINDOW || desc->kind >= PF_WINDOW_POPUP)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (pf_window_find(key) != NULL)
	{
		return DD_EXISTS;
	}
	pf_window* owner = NULL;
	if (desc->kind != PF_WINDOW_APP)
	{
		owner = desc->owner != PF_NO_WINDOW ? pf_window_find(desc->owner) : first_window();
		if (owner == NULL || owner->native == NULL || owner->closing)
		{
			return DD_NOT_FOUND;
		}
	}
	if (free_slot() < 0)
	{
		return DD_LIMIT;
	}
	/* A session that keeps its windows out of sight opens each of them so. */
	const uint32_t flags = desc->flags | (pf_session_offscreen() ? (uint32_t)PF_WINDOW_OFFSCREEN : 0u);
	pf_window* w = window_make(desc->kind, flags);
	if (w == NULL)
	{
		return DD_NO_MEMORY;
	}
	w->key = key;
	w->owner = owner;
	set_title(w, desc->title);
	(void)table_put(w);

	ld_size min_size = desc->min_size;
	if (desc->kind == PF_WINDOW_APP && min_size.width <= 0 && min_size.height <= 0)
	{
		min_size.width = 640;
		min_size.height = 320;
	}
	/* A window is never opened smaller than the least it may be resized to. */
	ld_size size = logical_default(desc->size);
	if (min_size.width > size.width)
	{
		size.width = min_size.width;
	}
	if (min_size.height > size.height)
	{
		size.height = min_size.height;
	}
	pf_native_desc nd;
	memset(&nd, 0, sizeof nd);
	nd.window = w;
	nd.kind = desc->kind;
	nd.flags = flags;
	nd.title = desc->title;
	nd.size = size;
	nd.min_size = min_size;
	nd.placement = desc->placement;
	nd.owner = owner != NULL ? owner->native : NULL;
	nd.alpha = 255;
	dd_status status = native_open(w, &nd);
	if (status == DD_OK)
	{
		pf_busy_enter();
		status = pf_ui_open(w);
		pf_busy_leave();
	}
	if (status != DD_OK)
	{
		window_destroy_now(w);
		return status;
	}
	pf.had_window = true;
	w->min_logical = min_size;
	w->needs_frame = true;
	if (w->ui != NULL)
	{
		/* The ui starts out knowing whether the window has the keyboard: a window opened where it never will draws no
		   focus ring. */
		pf_input focus;
		memset(&focus, 0, sizeof focus);
		focus.kind = PF_IN_FOCUS;
		focus.button = w->focused ? 1 : 0;
		(void)pf_ui_route(w, &focus);
	}
	if ((flags & PF_WINDOW_MODAL) != 0 && owner != NULL)
	{
		pf_native_set_enabled(owner->native, false);
		w->owner_disabled = true;
	}
	return DD_OK;
}

dd_status pf_window_close(uint64_t key)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->closing)
	{
		return DD_NOT_FOUND;
	}
	pf_window_mark_closing(w);
	/* Outside a pass and a callback nothing is running that could hold the window: it goes now. */
	if (!pf.in_pass && pf.busy == 0)
	{
		pf_windows_reap();
	}
	return DD_OK;
}

bool pf_window_exists(uint64_t key)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	return w != NULL && !w->closing;
}

uint32_t pf_display_hz(uint64_t window)
{
	LD_CHECK(window == PF_NO_WINDOW || !pf_is_running() || pf_is_ui_thread());
	const pf_window* w = window != PF_NO_WINDOW ? pf_window_find(window) : NULL;
	return pf_native_display_hz(w != NULL ? w->native : NULL);
}

/* ---- Popups ------------------------------------------------------------------------------------------------------ */

/* A rect of owner's client pixels on the screen. */
static ld_rect owner_to_screen(const pf_window* owner, ld_rect bounds)
{
	ld_point corner;
	corner.x = bounds.left;
	corner.y = bounds.top;
	const ld_point origin = pf_native_to_screen(owner->native, corner);
	ld_rect screen;
	screen.left = origin.x;
	screen.top = origin.y;
	screen.right = origin.x + (bounds.right - bounds.left);
	screen.bottom = origin.y + (bounds.bottom - bounds.top);
	return screen;
}

/* Where a popup's client area lies in its owner's client pixels, as the system has it now. */
static ld_rect popup_in_owner(const pf_window* popup)
{
	ld_point zero;
	zero.x = 0;
	zero.y = 0;
	const ld_point at = pf_native_to_screen(popup->native, zero);
	const ld_point owner_at = pf_native_to_screen(popup->owner->native, zero);
	ld_rect r;
	r.left = at.x - owner_at.x;
	r.top = at.y - owner_at.y;
	r.right = r.left + popup->client.width;
	r.bottom = r.top + popup->client.height;
	return r;
}

/* A dialog's window has a frame round its client area: it is moved so that its client area lies at bounds. */
static void place_dialog(pf_window* popup, ld_rect bounds)
{
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(popup->native, &state);
	ld_point zero;
	zero.x = 0;
	zero.y = 0;
	const ld_point client_at = pf_native_to_screen(popup->native, zero);
	const ld_rect want = owner_to_screen(popup->owner, bounds);
	const int32_t left = client_at.x - state.bounds.left;
	const int32_t top = client_at.y - state.bounds.top;
	const int32_t extra_x = (state.bounds.right - state.bounds.left) - state.client.width;
	const int32_t extra_y = (state.bounds.bottom - state.bounds.top) - state.client.height;
	ld_rect frame;
	frame.left = want.left - left;
	frame.top = want.top - top;
	frame.right = frame.left + (want.right - want.left) + extra_x;
	frame.bottom = frame.top + (want.bottom - want.top) + extra_y;
	pf_native_set_bounds(popup->native, frame);
}

dd_status pf_popup_open(pf_window* owner, uint32_t id, const ui_popup_desc* desc)
{
	if (owner == NULL || owner->native == NULL || owner->closing || id == 0 || desc == NULL ||
	    ld_rect_is_empty(desc->bounds))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (pf_popup_find(owner, id) != NULL)
	{
		return DD_EXISTS;
	}
	if (free_slot() < 0)
	{
		return DD_LIMIT;
	}
	const bool dialog = desc->kind == UI_POPUP_DIALOG;
	uint32_t popup_flags = 0;
	if ((desc->flags & UI_POPUP_LAYERED) != 0 && (pf_capabilities() & PF_CAP_LAYERED) != 0 && !dialog)
	{
		popup_flags |= PF_POPUP_LAYERED;
	}
	const bool takes_keys = dialog || desc->kind == UI_POPUP_MENU || (desc->flags & UI_POPUP_FOCUS) != 0;
	if (takes_keys && desc->kind != UI_POPUP_TOOLTIP)
	{
		popup_flags |= PF_POPUP_FOCUS;
	}
	uint32_t flags = owner->flags & (PF_WINDOW_OFFSCREEN | PF_WINDOW_SOFTWARE | PF_WINDOW_GPU);
	if ((popup_flags & PF_POPUP_FOCUS) == 0)
	{
		flags |= PF_WINDOW_NO_FOCUS;
	}
	if (dialog)
	{
		if ((desc->flags & UI_POPUP_RESIZABLE) == 0)
		{
			flags |= PF_WINDOW_FIXED_SIZE;
		}
		if ((desc->flags & UI_POPUP_DRAWN_CAPTION) != 0)
		{
			flags |= PF_WINDOW_DRAWN_CAPTION;
		}
	}
	pf_window* w = window_make(PF_WINDOW_POPUP, flags);
	if (w == NULL)
	{
		return DD_NO_MEMORY;
	}
	w->key = id;
	w->popup_id = id;
	w->popup_kind = desc->kind;
	w->popup_flags = popup_flags;
	w->owner = owner;
	w->bounds_in_owner = desc->bounds;
	set_title(w, desc->title);
	(void)table_put(w);

	const double scale = owner->scale > 0.0 ? owner->scale : 1.0;
	pf_native_desc nd;
	memset(&nd, 0, sizeof nd);
	nd.window = w;
	/* Use a native dialog so the system can move it by its own caption or the client's marked background. */
	nd.kind = dialog ? PF_WINDOW_DIALOG : PF_WINDOW_POPUP;
	nd.flags = flags;
	nd.popup_flags = popup_flags;
	nd.title = desc->title;
	nd.owner = owner->native;
	nd.alpha = 255;
	nd.size.width = (int32_t)floor((double)(desc->bounds.right - desc->bounds.left) / scale + 0.5);
	nd.size.height = (int32_t)floor((double)(desc->bounds.bottom - desc->bounds.top) / scale + 0.5);
	if (!dialog)
	{
		nd.placement.valid = true;
		nd.placement.bounds = owner_to_screen(owner, desc->bounds);
	}
	const dd_status status = native_open(w, &nd);
	if (status != DD_OK)
	{
		window_destroy_now(w);
		return status;
	}
	if (dialog)
	{
		place_dialog(w, desc->bounds);
		w->native_dirty = true;
		pf_window_sync_native(w);
	}
	/* It shows the pointer its owner last asked for: the pointer is the owner's there. */
	if (owner->requested_valid)
	{
		pf_native_set_cursor(w->native, (pf_cursor)owner->requested.cursor);
	}
	if ((desc->flags & UI_POPUP_MODAL) != 0)
	{
		pf_native_set_enabled(owner->native, false);
		w->owner_disabled = true;
	}
	w->damage = pf_rect_of_size(w->client);
	owner->needs_frame = true;
	pf_native_state placed;
	memset(&placed, 0, sizeof placed);
	pf_native_get(owner->native, &placed);
	owner->bounds_seen = placed.bounds;
	return DD_OK;
}

void pf_popup_move(pf_window* popup, ld_rect bounds)
{
	if (popup->owner == NULL || popup->owner->native == NULL || ld_rect_is_empty(bounds))
	{
		return;
	}
	popup->bounds_in_owner = bounds;
	if (popup->popup_kind == UI_POPUP_DIALOG)
	{
		place_dialog(popup, bounds);
	}
	else
	{
		pf_native_set_bounds(popup->native, owner_to_screen(popup->owner, bounds));
	}
	popup->native_dirty = true;
}

void pf_popup_close(pf_window* popup)
{
	pf_window_mark_closing(popup);
}

/* A window that moved takes its popups with it: they are placed by it. A dialog stays where the user put it. */
static void follow_owner(pf_window* owner)
{
	if (owner->native == NULL)
	{
		return;
	}
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(owner->native, &state);
	if (memcmp(&state.bounds, &owner->bounds_seen, sizeof state.bounds) == 0)
	{
		return;
	}
	owner->bounds_seen = state.bounds;
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && !w->closing && w->kind == PF_WINDOW_POPUP && w->owner == owner &&
		    w->popup_kind != UI_POPUP_DIALOG)
		{
			pf_popup_move(w, w->bounds_in_owner);
		}
	}
}
/* ---- Keeping up with the system's window ------------------------------------------------------------------------- */

void pf_window_sync_native(pf_window* w)
{
	if (!w->native_dirty || w->native == NULL)
	{
		return;
	}
	w->native_dirty = false;
	w->blocked = false;
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(w->native, &state);
	w->focused = state.focused;
	if (w->kind != PF_WINDOW_POPUP)
	{
		follow_owner(w);
	}
	/* A minimised window has no client area: it keeps what it had, to come back to. */
	const bool has_size = state.client.width > 0 && state.client.height > 0;
	const bool resized = has_size && (state.client.width != w->client.width || state.client.height != w->client.height);
	const bool rescaled = state.scale > 0.0 && fabs(state.scale - w->scale) > 1e-6;
	const bool restated = state.maximised != w->maximised_seen || state.fullscreen != w->fullscreen_seen;
	w->maximised_seen = state.maximised;
	w->fullscreen_seen = state.fullscreen;
	w->minimised = state.minimised;
	w->occluded = state.occluded;
	if (rescaled)
	{
		w->scale = state.scale;
	}
	if (resized)
	{
		w->client = state.client;
	}
	if (w->kind == PF_WINDOW_POPUP)
	{
		if (resized)
		{
			w->damage = pf_rect_of_size(w->client);
		}
		/* A dialog the user moved or resized: its view hears where it is now, in its owner's client pixels. */
		if (w->popup_kind == UI_POPUP_DIALOG && w->owner != NULL && w->owner->native != NULL && has_size)
		{
			const ld_rect now = popup_in_owner(w);
			if (memcmp(&now, &w->bounds_in_owner, sizeof now) != 0)
			{
				w->bounds_in_owner = now;
				ui_input moved;
				memset(&moved, 0, sizeof moved);
				moved.kind = UI_IN_MOVED;
				moved.surface = w->popup_id;
				moved.bounds = now;
				(void)pf_ui_input(w, &moved);
			}
		}
		return;
	}
	if (!resized && !rescaled)
	{
		/* A state the window shows - a drawn caption's maximise glyph - changed with no size to say so. */
		if (restated)
		{
			w->needs_frame = true;
		}
		return;
	}
	pf_ui_resize(w);
	w->needs_frame = true;
	w->damage = pf_rect_of_size(w->client);
}
/* ---- What a window asks of the system ---------------------------------------------------------------------------- */

void pf_window_ask_cursor(pf_window* w, pf_cursor cursor)
{
	if (w->requested_valid && w->requested.cursor == (uint32_t)cursor)
	{
		return;
	}
	w->requested.cursor = (uint32_t)cursor;
	w->requested_valid = true;
	if (w->native != NULL)
	{
		pf_native_set_cursor(w->native, cursor);
	}
	/* The pointer may be over one of its popups, whose pointer is the window's ui's: the cursor it asks for shows there
	   too. */
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		const pf_window* p = pf.windows[i];
		if (p != NULL && !p->closing && p->kind == PF_WINDOW_POPUP && p->owner == w && p->native != NULL)
		{
			pf_native_set_cursor(p->native, cursor);
		}
	}
}

void pf_window_ask_capture(pf_window* w, bool capture)
{
	if (w->requested_valid && w->requested.capture == capture)
	{
		return;
	}
	w->requested.capture = capture;
	w->requested_valid = true;
	if (w->native != NULL)
	{
		pf_native_set_capture(w->native, capture);
	}
}

void pf_window_ask_ime(pf_window* w, bool active, ld_rect caret)
{
	if (!active)
	{
		caret = pf_rect_empty();
	}
	const bool same = w->requested_valid && w->requested.ime_active == active &&
	                  memcmp(&w->requested.ime_caret, &caret, sizeof caret) == 0;
	if (same)
	{
		return;
	}
	w->requested.ime_active = active;
	w->requested.ime_caret = caret;
	w->requested_valid = true;
	if (w->native != NULL)
	{
		pf_native_set_ime(w->native, active, caret);
	}
}

dd_status pf_window_set_cursor(uint64_t key, pf_cursor cursor)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	if ((uint32_t)cursor >= PF_CURSOR_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_window_ask_cursor(w, cursor);
	return DD_OK;
}

dd_status pf_window_capture(uint64_t key, bool capture)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_window_ask_capture(w, capture);
	return DD_OK;
}

dd_status pf_window_set_ime(uint64_t key, bool active, ld_rect caret)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_window_ask_ime(w, active, caret);
	return DD_OK;
}

dd_status pf_window_requests(uint64_t key, pf_requests* out)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	if (w == NULL || out == NULL)
	{
		return out == NULL ? DD_INVALID_ARGUMENT : DD_NOT_FOUND;
	}
	*out = w->requested;
	return DD_OK;
}

/* ---- One pass for one window ------------------------------------------------------------------------------------- */

bool pf_window_work_area(const pf_window* w, ld_rect* out)
{
	memset(out, 0, sizeof *out);
	if (w->native == NULL)
	{
		return false;
	}
	ld_point zero;
	zero.x = 0;
	zero.y = 0;
	const ld_point origin = pf_native_to_screen(w->native, zero);
	ld_rect screen;
	if (pf.work_override_set)
	{
		screen = pf.work_override;
	}
	else
	{
		if ((w->flags & PF_WINDOW_OFFSCREEN) != 0)
		{
			return false;
		}
		pf_monitor monitors[16];
		memset(monitors, 0, sizeof monitors);
		size_t count = 0;
		pf_monitor_slice slice;
		slice.p = monitors;
		slice.len = 16;
		const dd_status listed = pf_monitors(slice, &count);
		if ((listed != DD_OK && listed != DD_TOO_SMALL) || count == 0)
		{
			return false;
		}
		if (count > 16)
		{
			count = 16;
		}
		pf_native_state state;
		memset(&state, 0, sizeof state);
		pf_native_get(w->native, &state);
		/* The screen that holds most of the window's frame; the first - the primary - where it is on none. */
		size_t best = 0;
		int64_t best_area = -1;
		for (size_t i = 0; i < count; ++i)
		{
			const ld_rect shared = ld_rect_intersect(state.bounds, monitors[i].bounds);
			const int64_t area = ld_rect_is_empty(shared)
			                         ? 0
			                         : (int64_t)(shared.right - shared.left) * (int64_t)(shared.bottom - shared.top);
			if (area > best_area)
			{
				best = i;
				best_area = area;
			}
		}
		screen = monitors[best].work;
	}
	out->left = screen.left - origin.x;
	out->top = screen.top - origin.y;
	out->right = screen.right - origin.x;
	out->bottom = screen.bottom - origin.y;
	return true;
}

void pf_test_work_area(const ld_rect* screen)
{
	pf.work_override_set = screen != NULL;
	if (screen != NULL)
	{
		pf.work_override = *screen;
	}
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] != NULL)
		{
			pf.windows[i]->needs_frame = true;
		}
	}
}

/* Hands the backend the window's snapshot where assistive technology reads the window: when a client first asks, after
   a frame, and after a change its ui told of. */
static void tell_accessibility(pf_window* w)
{
	if (w->ui == NULL || w->native == NULL)
	{
		return;
	}
	if (!pf_native_accessibility_wanted(w->native))
	{
		w->access_told = false;
		return;
	}
	if (w->access_told && !w->access_dirty)
	{
		return;
	}
	const ui_snapshot* snapshot = NULL;
	if (pf_ui_snapshot(w, &snapshot) == DD_OK && snapshot != NULL)
	{
		pf_native_accessibility_update(w->native, snapshot);
	}
	w->access_told = true;
	w->access_dirty = false;
}

/* A window nothing of which can be seen: minimised or occluded once shown, or opened hidden and not shown yet. It is
   not painted, and so asks for no pass until that changes. */
static bool window_hidden_away(const pf_window* w)
{
	if (!w->shown)
	{
		return (w->flags & PF_WINDOW_HIDDEN) != 0;
	}
	return w->minimised || w->occluded;
}

bool pf_window_wants_pass(const pf_window* w, uint64_t now_ns)
{
	if ((w->closing && w->dispatch_depth == 0) || w->native_dirty)
	{
		return true;
	}
	if (window_hidden_away(w))
	{
		return w->ui_wake_ns != 0 && w->ui_wake_ns <= now_ns;
	}
	if (w->needs_frame || w->ui_moving)
	{
		return true;
	}
	if (w->ui != NULL && w->native != NULL && pf_native_accessibility_wanted(w->native) &&
	    (!w->access_told || w->access_dirty))
	{
		return true;
	}
	if (w->ui_wake_ns != 0 && w->ui_wake_ns <= now_ns)
	{
		return true;
	}
	if (!ld_rect_is_empty(w->damage) && (!w->blocked || now_ns >= w->blocked_until_ns))
	{
		return true;
	}
	return w->frame_due_ns != 0 && w->frame_due_ns <= now_ns;
}

uint64_t pf_window_next_ns(const pf_window* w)
{
	if (window_hidden_away(w))
	{
		return w->ui_wake_ns != 0 ? w->ui_wake_ns : UINT64_MAX;
	}
	if (w->ui_moving)
	{
		return 0;
	}
	uint64_t next = UINT64_MAX;
	if (w->frame_due_ns != 0)
	{
		next = w->frame_due_ns;
	}
	if (w->ui_wake_ns != 0 && w->ui_wake_ns < next)
	{
		next = w->ui_wake_ns;
	}
	if (w->blocked && !ld_rect_is_empty(w->damage) && w->blocked_until_ns < next)
	{
		next = w->blocked_until_ns;
	}
	return next;
}

bool pf_windows_caught_up(void)
{
	const uint64_t now_ns = pf_now_ns();
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		const pf_window* w = pf.windows[i];
		if (w == NULL)
		{
			continue;
		}
		if (w->closing || w->native_dirty)
		{
			return false;
		}
		if (window_hidden_away(w))
		{
			if (w->ui_wake_ns != 0 && w->ui_wake_ns <= now_ns)
			{
				return false;
			}
			continue;
		}
		if (w->needs_frame || w->ui_moving || (w->ui_wake_ns != 0 && w->ui_wake_ns <= now_ns))
		{
			return false;
		}
		/* A window that cannot be seen owes what it cannot show; one that can is caught up once it has shown it. */
		if (!ld_rect_is_empty(w->damage) && !w->blocked)
		{
			return false;
		}
	}
	return true;
}

void pf_window_run(pf_window* w, uint64_t now_ns)
{
	(void)now_ns;
	pf_window_sync_native(w);
	if (w->native == NULL || w->closing)
	{
		return;
	}
	/* The clock is read here, not at the start of the pass: what was posted or stepped before this asked for its frame
	   after the pass began, and is due at once. */
	const uint64_t frame_now_ns = pf_now_ns();
	const bool hidden = window_hidden_away(w);
	if (w->ui != NULL && ((w->ui_wake_ns != 0 && w->ui_wake_ns <= frame_now_ns) || (w->ui_moving && !hidden)))
	{
		const double now = (double)frame_now_ns / 1e9;
		w->ui_wake_ns = 0;
		w->ui_moving = false;
		pf_busy_enter();
		if (hidden)
		{
			w->ui_moving = ui_window_tick_hidden(w->ui, now);
		}
		else
		{
			ui_window_tick(w->ui, now);
		}
		pf_busy_leave();
		if (w->closing)
		{
			return;
		}
	}
	/* Hidden by its flag until it is shown, or minimised/occluded once shown: timers still run, but nothing
	   animates, paints or presents. */
	if (window_hidden_away(w))
	{
		return;
	}
	pf_window_paint(w, frame_now_ns);
	if (w->closing)
	{
		return;
	}
	tell_accessibility(w);
	if (w->closing)
	{
		return;
	}
	const pf_window* owner = w->kind == PF_WINDOW_POPUP ? w->owner : w;
	if (!ld_rect_is_empty(w->damage) && (!w->blocked || frame_now_ns >= w->blocked_until_ns) && owner != NULL &&
	    owner->framed && w->framed)
	{
		/* The system's window is shown with its first frame, so no one sees it empty. */
		if (!w->shown)
		{
			w->shown = true;
			w->occluded = false;
			pf_native_command(w->native, PF_CMD_SHOW);
		}
		pf_window_present(w);
	}
}
/* ---- Public calls: what a window is, and what it is told --------------------------------------------------------- */

dd_status pf_window_titlebar_insets(uint64_t key, pf_titlebar_insets* out)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(out, 0, sizeof *out);
	const pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (pf.titlebar_insets != NULL)
	{
		pf.titlebar_insets(w->native, out);
	}
	return DD_OK;
}

dd_status pf_window_get(uint64_t key, pf_window_info* out)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(w->native, &state);
	memset(out, 0, sizeof *out);
	out->size = w->client;
	out->scale = w->scale;
	out->bounds = state.bounds;
	out->placement = state.placement;
	out->flags = w->flags & ~(w->shown ? (uint32_t)PF_WINDOW_HIDDEN : 0u);
	out->visible = state.visible;
	out->minimised = state.minimised;
	out->maximised = state.maximised;
	out->fullscreen = state.fullscreen;
	out->focused = state.focused;
	out->occluded = state.occluded;
	out->gpu = w->gpu;
	out->frames = w->frames;
	out->damage = w->last_damage;
	return DD_OK;
}

dd_status pf_window_command(uint64_t key, pf_command command)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	if ((uint32_t)command < PF_CMD_SHOW || (uint32_t)command > PF_CMD_FOCUS)
	{
		return DD_INVALID_ARGUMENT;
	}
	/* What a command did to the window is read at the next pass whatever the system reports of it: a notification is a
	   hint, and one that did not come must not leave the window laid out for the size it had. */
	if (command == PF_CMD_SHOW)
	{
		w->flags &= ~(uint32_t)PF_WINDOW_HIDDEN;
		w->needs_frame = true;
		w->damage = pf_rect_of_size(w->client);
		/* The first show is made with the first frame, which is drawn at the next pass. */
		if (w->shown)
		{
			pf_native_command(w->native, command);
			w->native_dirty = true;
		}
		return DD_OK;
	}
	pf_native_command(w->native, command);
	w->native_dirty = true;
	return DD_OK;
}

dd_status pf_window_set_title(uint64_t key, dd_string title)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_native_set_title(w->native, title);
	set_title(w, title);
	return DD_OK;
}

dd_status pf_window_set_size(uint64_t key, ld_size size)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (size.width <= 0 || size.height <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	ld_size px;
	px.width = (int32_t)floor((double)size.width * w->scale + 0.5);
	px.height = (int32_t)floor((double)size.height * w->scale + 0.5);
	pf_native_set_client_size(w->native, px);
	w->native_dirty = true;
	return DD_OK;
}

dd_status pf_window_set_dark_caption(uint64_t key, bool dark)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL || w->native == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_native_set_dark_caption(w->native, dark);
	return DD_OK;
}

struct ui_window* pf_window_ui(uint64_t key)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	return w != NULL && !w->closing ? w->ui : NULL;
}

void* pf_window_native(uint64_t key)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	return w != NULL && w->native != NULL ? pf_native_handle(w->native) : NULL;
}

struct draw_textures* pf_textures(void)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	return pf_is_running() ? pf.textures : NULL;
}

/* ---- The drawn caption ------------------------------------------------------------------------------------------- */

static pf_hit resize_hit(ld_size extent, ld_point at, double scale)
{
	if (at.x < 0 || at.x >= extent.width || at.y < 0 || at.y >= extent.height)
	{
		return PF_HIT_CLIENT;
	}
	int32_t edge = (int32_t)floor(9.0 * scale + 0.5);
	if (edge < 1)
	{
		edge = 1;
	}
	// Snap from the client origin like UI bounds so a half-pixel tie leaves the last painted button pixel clickable.
	int32_t bottom = (int32_t)floor((double)extent.height - 6.0 * scale + 0.5);
	if (bottom >= extent.height)
	{
		bottom = extent.height - 1;
	}
	int32_t corner = (int32_t)floor(24.0 * scale + 0.5);
	if (corner < edge)
	{
		corner = edge;
	}
	if (at.y < edge)
	{
		if (at.x < corner)
		{
			return PF_HIT_RESIZE_TOP_LEFT;
		}
		return at.x >= extent.width - corner ? PF_HIT_RESIZE_TOP_RIGHT : PF_HIT_RESIZE_TOP;
	}
	if (at.y >= bottom)
	{
		if (at.x < corner)
		{
			return PF_HIT_RESIZE_BOTTOM_LEFT;
		}
		return at.x >= extent.width - corner ? PF_HIT_RESIZE_BOTTOM_RIGHT : PF_HIT_RESIZE_BOTTOM;
	}
	if (at.x < edge)
	{
		if (at.y < corner)
		{
			return PF_HIT_RESIZE_TOP_LEFT;
		}
		return at.y >= extent.height - corner ? PF_HIT_RESIZE_BOTTOM_LEFT : PF_HIT_RESIZE_LEFT;
	}
	if (at.x >= extent.width - edge)
	{
		if (at.y < corner)
		{
			return PF_HIT_RESIZE_TOP_RIGHT;
		}
		return at.y >= extent.height - corner ? PF_HIT_RESIZE_BOTTOM_RIGHT : PF_HIT_RESIZE_RIGHT;
	}
	return PF_HIT_CLIENT;
}

static pf_hit window_hit(const pf_window* w, ld_point at)
{
	if ((w->flags & PF_WINDOW_DRAWN_CAPTION) == 0 || w->native == NULL)
	{
		return PF_HIT_CLIENT;
	}
	ui_dialog_hit dialog_hit = UI_DIALOG_HIT_CLIENT;
	if (w->kind == PF_WINDOW_POPUP)
	{
		const pf_window* owner = w->owner;
		if (owner == NULL || owner->closing || owner->ui == NULL)
		{
			return PF_HIT_CLIENT;
		}
		dialog_hit = ui_window_dialog_hit(owner->ui, w->popup_id, at);
		if (dialog_hit == UI_DIALOG_HIT_INACTIVE)
		{
			return PF_HIT_CLIENT;
		}
	}
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(w->native, &state);
	if ((w->flags & PF_WINDOW_FIXED_SIZE) == 0 && !state.maximised && !state.fullscreen)
	{
		const pf_hit edge = resize_hit(w->client, at, w->scale);
		if (edge != PF_HIT_CLIENT)
		{
			return edge;
		}
	}
	if (dialog_hit == UI_DIALOG_HIT_BACKGROUND)
	{
		return PF_HIT_CAPTION;
	}
	return w->ui != NULL ? pf_ui_hit(w, at) : PF_HIT_CLIENT;
}

pf_hit pf_window_hit(uint64_t key, ld_point at)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	const pf_window* w = pf_window_find(key);
	return w != NULL ? window_hit(w, at) : PF_HIT_CLIENT;
}

pf_hit pf_core_hit(struct pf_window* window, ld_point client)
{
	return window != NULL && !window->closing ? window_hit(window, client) : PF_HIT_CLIENT;
}

uint64_t pf_core_window_key(const struct pf_window* window)
{
	return window != NULL ? window->key : 0;
}

ld_point pf_core_surface_origin(struct pf_window* window, uint32_t surface)
{
	ld_point at;
	at.x = 0;
	at.y = 0;
	const pf_window* popup = window != NULL && surface != 0 ? pf_popup_find(window, surface) : NULL;
	if (popup != NULL)
	{
		at.x = popup->bounds_in_owner.left;
		at.y = popup->bounds_in_owner.top;
	}
	return at;
}

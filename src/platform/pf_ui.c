// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the seam between a window and its ui. Each application window's block holds its ui_window, made here over a
// host table the platform fills - the text engine, the clock and frames, popups as native windows, the clipboard, the
// cursor and the input method, drags out, accessibility, times, textures, spelling and the drawn caption's buttons -
// and fed the window's input, size, theme and steps; posted work is offered to it, its snapshot is taken for the
// accessibility provider and what assistive technology asks is done through it. A popup has no ui of its own: it is a
// surface of its owner's, whose input it carries with its number.

#include "pf_internal.h"

#include <math.h>
#include <string.h>

/* The tables of an application that gave none: no strings, commands or menus, and the theme that follows the system. */
static const ui_app_def no_tables = {0};

void pf_ui_begin(void)
{
	pf.tables = pf.config.ui != NULL ? pf.config.ui : &no_tables;
	ui_theme_defaults(true, &pf.theme_dark);
	ui_theme_defaults(false, &pf.theme_light);
}

/* The window an input or a host call is for: the record itself, or a popup's owner. */
static pf_window* owner_of(pf_window* w)
{
	return w->kind == PF_WINDOW_POPUP ? w->owner : w;
}

/* The native window of a surface of w: w's own for 0, else its popup's; null where the popup is not open. */
static pf_window* surface_window(pf_window* w, uint32_t surface)
{
	return surface == 0 ? w : pf_popup_find(w, surface);
}

/* ---- The host ---------------------------------------------------------------------------------------------------- */

static dd_status host_font(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	(void)ctx;
	return pf_text_font(face, scale, zoom, out);
}

static double host_now(void* ctx)
{
	(void)ctx;
	return (double)pf_now_ns() / 1e9;
}

static void host_invalidate(void* ctx, ui_window* ui)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	w->needs_frame = true;
}

static void host_wake(void* ctx, ui_window* ui, double at)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	const double ns = at * 1e9;
	/* A time already gone is due at once; 0 is no wake, so the earliest is the clock's first nanosecond. */
	w->ui_wake_ns = ns >= 1.0 && ns < 1.8e19 ? (uint64_t)ns : 1;
}

static dd_status host_popup_open(void* ctx, ui_window* ui, uint32_t popup, const ui_popup_desc* desc)
{
	(void)ui;
	return pf_popup_open((pf_window*)ctx, popup, desc);
}

static void host_popup_move(void* ctx, ui_window* ui, uint32_t popup, ld_rect bounds)
{
	(void)ui;
	pf_window* p = pf_popup_find((pf_window*)ctx, popup);
	if (p != NULL)
	{
		pf_popup_move(p, bounds);
	}
}

static void host_popup_close(void* ctx, ui_window* ui, uint32_t popup)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	pf_window* p = pf_popup_find(w, popup);
	if (p != NULL)
	{
		pf_popup_close(p);
	}
	pf_layers_free_surface(w, popup);
}

static ld_rect host_work_area(void* ctx, ui_window* ui)
{
	(void)ui;
	const pf_window* w = (const pf_window*)ctx;
	ld_rect work;
	/* An offscreen window has no screen: its popups are kept inside the window itself. */
	if (!pf_window_work_area(w, &work))
	{
		work = pf_rect_of_size(w->client);
	}
	return work;
}

static dd_status host_clipboard_set(void* ctx, dd_string text)
{
	(void)ctx;
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = text;
	return pf_clipboard_set(&data);
}

static dd_status host_clipboard_get(void* ctx, dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	*len = 0;
	dd_pack pack = dd_pack_alloc(pf_alloc());
	const pf_text_block* block = NULL;
	const dd_status status = pf_clipboard_text(&pack, &block);
	if (status != DD_OK)
	{
		return status;
	}
	const dd_string text = pf_text_string(block);
	dd_status result = DD_OK;
	*len = text.len;
	if (text.len > out.len)
	{
		result = DD_TOO_SMALL;
	}
	else if (text.len != 0)
	{
		memcpy(out.p, text.p, text.len);
	}
	dd_block_free(&block->header, pf_alloc());
	return result;
}

static pf_cursor cursor_of(uint32_t cursor)
{
	switch ((ui_cursor)cursor)
	{
	case UI_CURSOR_ARROW: return PF_CURSOR_NORMAL;
	case UI_CURSOR_NONE: return PF_CURSOR_NONE;
	case UI_CURSOR_LINK: return PF_CURSOR_LINK;
	case UI_CURSOR_TEXT: return PF_CURSOR_TEXT;
	case UI_CURSOR_CROSS: return PF_CURSOR_SELECT;
	case UI_CURSOR_MOVE: return PF_CURSOR_SIZE_ALL;
	case UI_CURSOR_SIZE_H: return PF_CURSOR_SIZE_WE;
	case UI_CURSOR_SIZE_V: return PF_CURSOR_SIZE_NS;
	case UI_CURSOR_GRAB: return PF_CURSOR_HAND_UP;
	case UI_CURSOR_GRABBING: return PF_CURSOR_HAND_DOWN;
	case UI_CURSOR_ZOOM_IN:
	case UI_CURSOR_ZOOM_OUT: return PF_CURSOR_ZOOM;
	case UI_CURSOR_WAIT: return PF_CURSOR_WAIT;
	case UI_CURSOR_NO: return PF_CURSOR_NO;
	}
	return PF_CURSOR_NORMAL;
}

static void host_cursor(void* ctx, ui_window* ui, uint32_t cursor)
{
	(void)ui;
	pf_window_ask_cursor((pf_window*)ctx, cursor_of(cursor));
}

static void host_ime(void* ctx, ui_window* ui, uint32_t surface, ld_rect caret, bool on)
{
	(void)ui;
	pf_window* w = surface_window((pf_window*)ctx, surface);
	if (w != NULL)
	{
		pf_window_ask_ime(w, on, caret);
	}
}

static dd_status host_drag_out(void* ctx, ui_window* ui, dd_string text, dd_view_string paths, uint32_t effects)
{
	(void)ui;
	const pf_window* w = (const pf_window*)ctx;
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = text;
	data.files = paths;
	return pf_drag_start(w->key, &data, effects);
}

static void host_access(void* ctx, ui_window* ui, uint32_t change, uint32_t view, uint32_t id, uint64_t item)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	w->access_dirty = true;
	if (w->native != NULL && pf_native_accessibility_wanted(w->native))
	{
		pf_native_accessibility_changed(w->native, change, view, id, item);
	}
}

static dd_status host_format_time(void* ctx, int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	return pf_ui_format_time(seconds, style, out, len);
}

static pf_ui_texture* texture_find(pf_window* w, uint64_t key)
{
	for (uint32_t i = 0; i < w->texture_count; ++i)
	{
		if (w->textures[i].key == key)
		{
			return &w->textures[i];
		}
	}
	return NULL;
}

static dd_status host_texture_put(void* ctx, ui_window* ui, uint64_t key, const dd_image_view* image,
                                  draw_texture_ref* out)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	if (image == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_ui_texture* t = texture_find(w, key);
	if (t != NULL)
	{
		const dd_image_view* held = draw_textures_get(pf.textures, t->ref);
		/* A picture of the same size and format replaces the one there: its version rises and the GPU uploads it
		   again. */
		if (held != NULL && held->width == image->width && held->height == image->height &&
		    held->format == image->format && draw_textures_replace(pf.textures, t->ref, *image) == DD_OK)
		{
			*out = t->ref;
			return DD_OK;
		}
		draw_textures_remove(pf.textures, t->ref);
		const dd_status status = draw_textures_put(pf.textures, *image, &t->ref);
		if (status != DD_OK)
		{
			*t = w->textures[--w->texture_count];
			return status;
		}
		*out = t->ref;
		return DD_OK;
	}
	if (w->textures == NULL)
	{
		w->textures = (pf_ui_texture*)dd_alloc(pf_alloc(), PF_UI_TEXTURES * sizeof(pf_ui_texture));
		if (w->textures == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	if (w->texture_count >= PF_UI_TEXTURES)
	{
		return DD_LIMIT;
	}
	pf_ui_texture* made = &w->textures[w->texture_count];
	made->key = key;
	const dd_status status = draw_textures_put(pf.textures, *image, &made->ref);
	if (status != DD_OK)
	{
		return status;
	}
	++w->texture_count;
	*out = made->ref;
	return DD_OK;
}

static void host_texture_drop(void* ctx, ui_window* ui, uint64_t key)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	pf_ui_texture* t = texture_find(w, key);
	if (t != NULL)
	{
		draw_textures_remove(pf.textures, t->ref);
		*t = w->textures[--w->texture_count];
	}
}

/* The user's own spell checker, opened at its first use. */
static bool speller(pf_spell* out)
{
	if (!pf.spell_tried)
	{
		pf.spell_tried = true;
		if (pf_spell_open(dd_string_make(NULL, 0), &pf.spell) != DD_OK)
		{
			memset(&pf.spell, 0, sizeof pf.spell);
		}
	}
	*out = pf.spell;
	return pf.spell.native != 0;
}

static bool host_spelled(void* ctx, dd_string word)
{
	(void)ctx;
	pf_spell spell;
	return !speller(&spell) || pf_spell_check(spell, word);
}

static dd_status host_suggest(void* ctx, dd_string word, dd_slice_u8 out, size_t* count)
{
	(void)ctx;
	*count = 0;
	pf_spell spell;
	if (!speller(&spell))
	{
		return DD_UNSUPPORTED;
	}
	uint8_t storage[1024];
	dd_string words[PF_SPELL_SUGGESTIONS];
	dd_slice_string list;
	list.p = words;
	list.len = PF_SPELL_SUGGESTIONS;
	size_t found = 0;
	const dd_status status = pf_spell_suggest(spell, word, dd_slice_u8_make(storage, sizeof storage), list, &found);
	if (status != DD_OK)
	{
		return status;
	}
	/* Each followed by a zero byte, cut where out is short. */
	size_t used = 0;
	for (size_t i = 0; i < found && i < PF_SPELL_SUGGESTIONS; ++i)
	{
		if (words[i].len + 1 > out.len - used)
		{
			break;
		}
		if (words[i].len != 0)
		{
			memcpy(out.p + used, words[i].p, words[i].len);
		}
		used += words[i].len;
		out.p[used++] = 0;
		++*count;
	}
	return DD_OK;
}

static void host_window_command(void* ctx, ui_window* ui, uint32_t command)
{
	(void)ui;
	pf_window* w = (pf_window*)ctx;
	if (w->native == NULL || w->closing)
	{
		return;
	}
	if (command == UI_CMD_MINIMISE)
	{
		pf_native_command(w->native, PF_CMD_MINIMISE);
		w->native_dirty = true;
	}
	else if (command == UI_CMD_MAXIMISE)
	{
		pf_native_command(w->native, PF_CMD_MAXIMISE);
		w->native_dirty = true;
	}
	else if (command == UI_CMD_CLOSE)
	{
		pf_ui_close_requested(w);
	}
}

static uint32_t host_window_state(void* ctx, ui_window* ui)
{
	(void)ui;
	const pf_window* w = (const pf_window*)ctx;
	uint32_t state = 0;
	if (w->active || w->focused)
	{
		state |= UI_WINDOW_ACTIVE;
	}
	if (w->maximised_seen)
	{
		state |= UI_WINDOW_MAXIMISED;
	}
	if (w->fullscreen_seen)
	{
		state |= UI_WINDOW_FULLSCREEN;
	}
	return state;
}

static void host_fill(ui_host* host, pf_window* w)
{
	memset(host, 0, sizeof *host);
	host->ctx = w;
	host->text = pf.cache;
	host->font = host_font;
	host->now = host_now;
	host->invalidate = host_invalidate;
	host->wake = host_wake;
	host->popup_open = host_popup_open;
	host->popup_move = host_popup_move;
	host->popup_close = host_popup_close;
	host->work_area = host_work_area;
	host->clipboard_set = host_clipboard_set;
	host->clipboard_get = host_clipboard_get;
	host->cursor = host_cursor;
	host->ime = host_ime;
	host->drag_out = (pf_capabilities() & PF_CAP_DRAG_OUT) != 0 ? host_drag_out : NULL;
	host->access = host_access;
	host->format_time = host_format_time;
	host->texture_put = host_texture_put;
	host->texture_drop = host_texture_drop;
	host->spelled = (pf_capabilities() & PF_CAP_SPELLING) != 0 ? host_spelled : NULL;
	host->suggest = (pf_capabilities() & PF_CAP_SPELLING) != 0 ? host_suggest : NULL;
	host->window_command = host_window_command;
	host->window_state = host_window_state;
}

/* ---- The window's ui --------------------------------------------------------------------------------------------- */

static void window_config(pf_window* w, const ui_host* host, ui_window_config* out)
{
	memset(out, 0, sizeof *out);
	out->host = host;
	out->tables = pf.tables;
	out->scratch = w != NULL ? &w->ui_scratch : NULL;
	out->key = w != NULL ? w->key : 0;
	if (w != NULL)
	{
		out->size = w->client;
	}
	out->scale = w != NULL && w->scale > 0.0 ? (float)w->scale : 1.0f;
}

size_t pf_ui_size(uint32_t kind)
{
	if (kind == PF_WINDOW_POPUP)
	{
		return 0;
	}
	ui_host host;
	host_fill(&host, NULL);
	ui_window_config config;
	window_config(NULL, &host, &config);
	const size_t size = ui_window_size(&config);
	size_t aligned = 0;
	return size != 0 && dd_align_size(size, 16, &aligned) ? aligned : 0;
}

/* The theme a window is drawn in: its tables' where they name one, else the one that follows the system's
   appearance. */
static void apply_theme(pf_window* w)
{
	if (pf.tables->theme != NULL)
	{
		pf_native_set_dark_caption(w->native, pf.tables->theme->dark != 0);
		return;
	}
	ui_window_set_theme(w->ui, pf.appearance.dark ? &pf.theme_dark : &pf.theme_light);
	pf_native_set_dark_caption(w->native, pf.appearance.dark);
}

dd_status pf_ui_open(pf_window* w)
{
	if (w->ui_block.len == 0)
	{
		w->ui = NULL;
		return DD_OK;
	}
	host_fill(&w->host, w);
	dd_arena_init_growable(&w->ui_scratch, pf_alloc(), PF_UI_CHUNK);
	ui_window_config config;
	window_config(w, &w->host, &config);
	ui_window* ui = NULL;
	const dd_status status = ui_window_init(w->ui_block, &config, &ui);
	if (status != DD_OK)
	{
		dd_arena_free(&w->ui_scratch);
		return status;
	}
	w->ui = ui;
	apply_theme(w);
	w->needs_frame = true;
	w->access_dirty = true;
	return DD_OK;
}

void pf_ui_close(pf_window* w)
{
	if (w->ui != NULL)
	{
		ui_window_close(w->ui);
		w->ui = NULL;
	}
	for (uint32_t i = 0; i < w->texture_count; ++i)
	{
		draw_textures_remove(pf.textures, w->textures[i].ref);
	}
	if (w->textures != NULL)
	{
		dd_free(pf_alloc(), w->textures, PF_UI_TEXTURES * sizeof(pf_ui_texture));
	}
	w->textures = NULL;
	w->texture_count = 0;
	pf_layers_free(w);
	dd_arena_free(&w->ui_scratch);
}

/* ---- Input ------------------------------------------------------------------------------------------------------- */

bool pf_ui_input(pf_window* w, const ui_input* in)
{
	pf_window* owner = owner_of(w);
	if (owner == NULL || owner->closing || owner->ui == NULL)
	{
		return false;
	}
	pf_track_input(w, in);
	pf_busy_enter();
	const bool handled = ui_window_input(owner->ui, in);
	pf_busy_leave();
	return handled;
}

bool pf_ui_route(pf_window* w, const pf_input* in)
{
	ui_input u;
	memset(&u, 0, sizeof u);
	u.surface = w->kind == PF_WINDOW_POPUP ? w->popup_id : 0;
	u.at.x = (float)in->at.x;
	u.at.y = (float)in->at.y;
	u.mods = in->mods;
	u.time = (double)in->time_ms / 1000.0;
	u.via = in->pointer == PF_POINTER_MOUSE ? (uint16_t)UI_VIA_POINTER : (uint16_t)UI_VIA_TOUCH;
	switch ((pf_input_kind)in->kind)
	{
	case PF_IN_NONE: return false;
	case PF_IN_POINTER_MOVE: u.kind = UI_IN_POINTER_MOVE; break;
	case PF_IN_POINTER_DOWN:
		u.kind = UI_IN_POINTER_DOWN;
		u.button = in->button;
		u.clicks = in->clicks != 0 ? in->clicks : 1;
		break;
	case PF_IN_POINTER_UP:
		u.kind = UI_IN_POINTER_UP;
		u.button = in->button;
		break;
	case PF_IN_POINTER_LEAVE: u.kind = UI_IN_POINTER_LEAVE; break;
	case PF_IN_WHEEL:
		/* The platform's wheel moves the content; ui's scrolls through it: the one is the other turned round. */
		u.kind = UI_IN_WHEEL;
		u.delta.x = (float)-in->dx;
		u.delta.y = (float)-in->dy;
		break;
	case PF_IN_KEY_DOWN:
	case PF_IN_KEY_UP:
		u.kind = in->kind == PF_IN_KEY_DOWN ? (uint16_t)UI_IN_KEY_DOWN : (uint16_t)UI_IN_KEY_UP;
		u.key = in->key;
		u.via = UI_VIA_KEY;
		break;
	case PF_IN_TEXT:
		u.kind = UI_IN_TEXT;
		u.text = in->text;
		u.via = UI_VIA_KEY;
		break;
	case PF_IN_COMPOSE:
		u.kind = UI_IN_COMPOSE;
		u.text = in->text;
		u.value = in->dx;
		u.via = UI_VIA_KEY;
		break;
	case PF_IN_FOCUS:
		u.kind = UI_IN_FOCUS;
		u.value = in->button != 0 ? 1 : 0;
		u.via = UI_VIA_NONE;
		break;
	case PF_IN_CAPTURE_LOST: u.kind = UI_IN_CAPTURE_LOST; break;
	}
	return pf_ui_input(w, &u);
}

void pf_ui_resize(pf_window* w)
{
	if (w->ui != NULL)
	{
		pf_busy_enter();
		ui_window_resize(w->ui, w->client, (float)w->scale);
		pf_busy_leave();
	}
}

void pf_ui_close_requested(pf_window* w)
{
	if (w->closing)
	{
		return;
	}
	if (w->kind == PF_WINDOW_POPUP)
	{
		/* A dialog's window closed by the system: its view hears it, and closes it through the host. */
		ui_input u;
		memset(&u, 0, sizeof u);
		u.kind = UI_IN_CLOSED;
		u.surface = w->popup_id;
		(void)pf_ui_input(w, &u);
		return;
	}
	if (w->ui == NULL)
	{
		pf_window_mark_closing(w);
		return;
	}
	pf_busy_enter();
	const bool may = ui_window_may_close(w->ui);
	pf_busy_leave();
	if (may)
	{
		pf_window_mark_closing(w);
	}
}

/* What a drop or a drag's entering carries, as the window's ui hears it: files as paths, anything else as its first
   text. The list is in the pass's arena, which the caller restores. */
static void carried(ui_input* u, uint32_t kind, dd_view_string items)
{
	if (kind == PF_PATHS_FILES || kind == 0)
	{
		u->paths = items;
	}
	else if (items.len != 0)
	{
		u->text = items.p[0];
	}
}

static uint32_t window_drop_effect(pf_window* w)
{
	const pf_window* owner = owner_of(w);
	return owner != NULL && owner->ui != NULL ? ui_window_drop_effect(owner->ui) : 0;
}

uint32_t pf_ui_drop(pf_window* w, const pf_event* e, uint32_t effects, const pf_paths_block* paths)
{
	const size_t count = pf_paths_count(paths);
	ui_input u;
	memset(&u, 0, sizeof u);
	u.kind = UI_IN_DROP;
	u.drop_image = e->image;
	u.via = UI_VIA_POINTER;
	u.mods = e->input.mods;
	u.effects = effects;
	u.surface = w->kind == PF_WINDOW_POPUP ? w->popup_id : 0;
	u.at.x = (float)e->at.x;
	u.at.y = (float)e->at.y;
	const dd_arena_mark mark = dd_arena_save(&pf.pass);
	dd_string* list = (dd_string*)dd_arena_array(&pf.pass, count != 0 ? count : 1, sizeof(dd_string), 8);
	if (list == NULL)
	{
		/* Without room to name what was dropped, the drop is refused, as a drop that could not be packed is: the source
		   acts on the effect it is given, so it must not be offered one for files the ui never hears of. */
		dd_arena_restore(&pf.pass, mark);
		return 0;
	}
	for (size_t i = 0; i < count; ++i)
	{
		list[i] = pf_paths_at(paths, i);
	}
	dd_view_string items;
	items.p = list;
	items.len = count;
	carried(&u, paths->kind, items);
	(void)pf_ui_input(w, &u);
	dd_arena_restore(&pf.pass, mark);
	/* What the drop did, as the ui keeps it until the next drag comes: the control's answer, or the view's to
	   UI_EV_DROP, else what the last drag over agreed - 0 where nothing took it. */
	return window_drop_effect(w) & effects;
}

uint32_t pf_ui_drag(pf_window* w, const pf_event* e, uint32_t effects)
{
	const pf_window* owner = owner_of(w);
	if (owner == NULL || owner->closing || owner->ui == NULL || (owner->flags & PF_WINDOW_ACCEPTS_DROPS) == 0)
	{
		return 0;
	}
	ui_input u;
	memset(&u, 0, sizeof u);
	u.via = UI_VIA_POINTER;
	u.mods = e->input.mods;
	u.surface = w->kind == PF_WINDOW_POPUP ? w->popup_id : 0;
	u.at.x = (float)e->at.x;
	u.at.y = (float)e->at.y;
	u.drop_image = e->image;
	switch ((pf_drag_phase)e->value)
	{
	case PF_DRAG_ENTER:
		u.kind = UI_IN_DRAG_ENTER;
		u.effects = effects;
		carried(&u, e->paths_kind, e->items);
		break;
	case PF_DRAG_OVER:
		u.kind = UI_IN_DRAG_OVER;
		u.effects = effects;
		carried(&u, e->paths_kind, e->items);
		break;
	case PF_DRAG_LEAVE: u.kind = UI_IN_DRAG_LEAVE; break;
	}
	if (u.kind == 0)
	{
		return 0;
	}
	(void)pf_ui_input(w, &u);
	return u.kind == UI_IN_DRAG_LEAVE ? 0u : window_drop_effect(w) & effects;
}

void pf_ui_drag_done(pf_window* w, uint32_t effect)
{
	ui_input u;
	memset(&u, 0, sizeof u);
	u.kind = UI_IN_DRAG_DONE;
	u.value = effect;
	(void)pf_ui_input(w, &u);
}

void pf_ui_appearance(pf_window* w)
{
	if (w->ui != NULL)
	{
		pf_busy_enter();
		apply_theme(w);
		pf_busy_leave();
	}
}

void pf_ui_menu_chosen(pf_window* w, uint32_t command)
{
	if (w->ui != NULL)
	{
		pf_busy_enter();
		(void)ui_command_run(w->ui, command, 0, UI_VIA_POINTER);
		pf_busy_leave();
	}
}

void pf_ui_act(pf_window* w, const ui_action* action)
{
	if (action->kind == UI_DO_FOCUS && action->view == 0 && action->id == 0 && action->key == 0 && action->command == 0)
	{
		(void)pf_window_command(w->key, PF_CMD_FOCUS);
		return;
	}
	if (w->ui != NULL)
	{
		ui_action a = *action;
		a.via = UI_VIA_ACCESS;
		pf_busy_enter();
		(void)ui_window_act(w->ui, &a);
		pf_busy_leave();
	}
}

bool pf_ui_post(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload)
{
	/* Each window's ui compares the view with those it shows: a view is shown in one window, so the first that shows it
	   hears it, and the rest are not asked. */
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && !w->closing && w->ui != NULL)
		{
			pf_busy_enter();
			const bool heard = ui_window_post(w->ui, view, token, payload, generation);
			pf_busy_leave();
			if (heard)
			{
				return true;
			}
		}
	}
	return false;
}

void pf_ui_step(void)
{
	const double now = (double)pf_now_ns() / 1e9;
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w != NULL && !w->closing && w->ui != NULL)
		{
			pf_busy_enter();
			ui_window_step(w->ui, now);
			pf_busy_leave();
		}
	}
}

dd_status pf_ui_snapshot(pf_window* w, const ui_snapshot** out)
{
	*out = NULL;
	if (w->ui == NULL)
	{
		return DD_NOT_FOUND;
	}
	dd_pack pack = dd_pack_alloc(pf_alloc());
	pf_busy_enter();
	const dd_status status = ui_window_snapshot(w->ui, &pack, out);
	pf_busy_leave();
	return status;
}

pf_hit pf_ui_hit(const pf_window* w, ld_point at)
{
	if (w->ui == NULL)
	{
		return PF_HIT_CLIENT;
	}
	switch (ui_window_hit(w->ui, at))
	{
	case UI_HIT_CAPTION: return PF_HIT_CAPTION;
	case UI_HIT_MAXIMISE: return PF_HIT_MAXIMISE;
	case UI_HIT_CLIENT:
	case UI_HIT_MINIMISE:
	case UI_HIT_CLOSE: return PF_HIT_CLIENT;
	}
	return PF_HIT_CLIENT;
}

/* ---- The system's menu bar --------------------------------------------------------------------------------------- */

enum
{
	MENU_ENTRIES = 1024, /* the entries a menu bar shows the system, at most */
	MENU_DEPTH = 8
};

typedef struct menu_build
{
	pf_menu_entry* entries;
	size_t count;
	dd_arena* arena;
} menu_build;

static pf_menu_entry* menu_put(menu_build* b, uint32_t kind, uint32_t flags, uint32_t command, uint16_t chord,
                               dd_string text)
{
	if (b->count >= MENU_ENTRIES)
	{
		return NULL;
	}
	pf_menu_entry* e = &b->entries[b->count++];
	memset(e, 0, sizeof *e);
	e->kind = kind;
	e->flags = flags;
	e->command = command;
	e->key = (uint16_t)(chord & UI_KEY_MASK);
	e->mods = (uint16_t)(chord & UI_MOD_MASK);
	/* The system's menu shows no mnemonic: the & that marks one is left out. */
	if (text.len != 0)
	{
		uint8_t* storage = (uint8_t*)dd_arena_alloc_uninit(b->arena, text.len + 1, 1);
		if (storage != NULL)
		{
			const ui_mnemonic m = ui_mnemonic_parse(text, dd_slice_u8_make(storage, text.len + 1));
			e->text = m.text;
		}
	}
	return e;
}

/* A row's words: its own label or text, else its command's. */
static dd_string entry_text(const ui_menu_entry* entry, const ui_command* command)
{
	if (entry->label != 0)
	{
		return ui_app_string(pf.tables, entry->label);
	}
	if (entry->text.len != 0)
	{
		return entry->text;
	}
	if (command != NULL)
	{
		return command->label != 0 ? ui_app_string(pf.tables, command->label) : command->text;
	}
	return dd_string_make(NULL, 0);
}

static dd_string menu_text(const ui_menu* menu)
{
	return menu->label != 0 ? ui_app_string(pf.tables, menu->label) : menu->text;
}

static void menu_entries(menu_build* b, const ui_menu* menu, uint32_t depth)
{
	for (uint32_t i = 0; i < menu->entry_count; ++i)
	{
		const ui_menu_entry* entry = &menu->entries[i];
		switch ((ui_menu_entry_kind)entry->kind)
		{
		case UI_MENU_COMMAND:
		{
			const ui_command* command = ui_app_command(pf.tables, entry->command);
			const uint8_t state = ui_app_command_state(pf.tables, entry->command);
			if ((state & UI_COMMAND_HIDDEN) != 0)
			{
				break;
			}
			uint32_t flags = 0;
			if ((state & UI_COMMAND_DISABLED) != 0)
			{
				flags |= PF_MENU_DISABLED;
			}
			if ((state & UI_COMMAND_CHECKED) != 0)
			{
				flags |= PF_MENU_CHECKED;
			}
			if (command != NULL && (command->flags & UI_COMMAND_NO_REPEAT) != 0)
			{
				flags |= PF_MENU_NO_REPEAT;
			}
			const uint16_t chord = command != NULL && command->chord == 0 ? command->keys[0] : 0;
			pf_menu_entry* e = menu_put(b, PF_MENU_ITEM, flags, entry->command, chord, entry_text(entry, command));
			if (e != NULL && command != NULL)
			{
				e->role = command->role;
			}
			break;
		}
		case UI_MENU_SEPARATOR: (void)menu_put(b, PF_MENU_SEPARATOR, 0, 0, 0, dd_string_make(NULL, 0)); break;
		case UI_MENU_SUBMENU:
		{
			const ui_menu* sub = ui_app_menu(pf.tables, entry->menu);
			if (sub == NULL || depth >= MENU_DEPTH)
			{
				break;
			}
			const dd_string text = entry->label != 0 || entry->text.len != 0 ? entry_text(entry, NULL) : menu_text(sub);
			(void)menu_put(b, PF_MENU_SUBMENU, 0, 0, 0, text);
			menu_entries(b, sub, depth + 1);
			(void)menu_put(b, PF_MENU_END, 0, 0, 0, dd_string_make(NULL, 0));
			break;
		}
		case UI_MENU_DYNAMIC:
			/* Rows a view answers by query are its window's menu bar's, not the system's. */
			break;
		case UI_MENU_HEADING: (void)menu_put(b, PF_MENU_ITEM, PF_MENU_DISABLED, 0, 0, entry_text(entry, NULL)); break;
		}
	}
}

/* Whether a modal dialog of w's is open, which holds its commands until it closes. */
static bool menu_held(const pf_window* w)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		const pf_window* p = pf.windows[i];
		if (p != NULL && !p->closing && p->owner == w && p->owner_disabled)
		{
			return true;
		}
	}
	return false;
}

void pf_ui_menu_bar(pf_window* w, dd_arena* arena, pf_menu_bar* out)
{
	memset(out, 0, sizeof *out);
	const ui_menu* bar = pf.tables->menu_bar != 0 ? ui_app_menu(pf.tables, pf.tables->menu_bar) : NULL;
	if (bar == NULL)
	{
		return;
	}
	menu_build b;
	b.entries = (pf_menu_entry*)dd_arena_array(arena, MENU_ENTRIES, sizeof(pf_menu_entry), 8);
	b.count = 0;
	b.arena = arena;
	if (b.entries == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < bar->entry_count; ++i)
	{
		const ui_menu_entry* entry = &bar->entries[i];
		const ui_menu* title = entry->kind == UI_MENU_SUBMENU ? ui_app_menu(pf.tables, entry->menu) : NULL;
		if (title == NULL)
		{
			continue;
		}
		const dd_string text = entry->label != 0 || entry->text.len != 0 ? entry_text(entry, NULL) : menu_text(title);
		(void)menu_put(&b, PF_MENU_TITLE, 0, 0, 0, text);
		menu_entries(&b, title, 1);
	}
	/* The bar's structure is static: what changes is the commands' states, which its version follows. */
	uint64_t version = UINT64_C(1469598103934665603);
	for (uint32_t i = 0; i < pf.tables->command_count && pf.tables->command_states != NULL; ++i)
	{
		version = (version ^ pf.tables->command_states[i]) * UINT64_C(1099511628211);
	}
	out->held = menu_held(w);
	out->p = b.entries;
	out->len = b.count;
	out->version = (version ^ (uint64_t)pf.tables->menu_bar) + (out->held ? 1u : 0u);
}

/* ---- Times ------------------------------------------------------------------------------------------------------- */

static dd_status put_text(dd_string text, dd_slice_u8 out, size_t* len)
{
	*len = text.len;
	if (text.len > out.len)
	{
		return DD_TOO_SMALL;
	}
	if (text.len != 0)
	{
		memcpy(out.p, text.p, text.len);
	}
	return DD_OK;
}

/* The civil date of days since 1970-01-01, by Howard Hinnant's algorithm. */
static void civil_from_days(int64_t z, int64_t* year, uint32_t* month, uint32_t* day)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const uint64_t doe = (uint64_t)(z - era * 146097);
	const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t y = (int64_t)yoe + era * 400;
	const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const uint64_t mp = (5 * doy + 2) / 153;
	*day = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
	*month = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
	*year = y + (*month <= 2 ? 1 : 0);
}

static void put_digits(ld_string_buf* b, int64_t value, uint32_t width)
{
	uint8_t digits[24];
	uint32_t n = 0;
	uint64_t v = value < 0 ? (uint64_t)-value : (uint64_t)value;
	do
	{
		digits[n++] = (uint8_t)('0' + v % 10);
		v /= 10;
	} while (v != 0 && n < sizeof digits);
	while (n < width && n < sizeof digits)
	{
		digits[n++] = '0';
	}
	if (value < 0)
	{
		ld_string_buf_add(b, pf_str("-"));
	}
	while (n > 0)
	{
		--n;
		ld_string_buf_add(b, dd_string_make(&digits[n], 1));
	}
}

/* 16/12/2026 10:00 in the system's time zone, from sys's local time: what a backend with no locale's own writes. */
static dd_status local_time(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	/* sys's instants are 100-nanosecond intervals since 1601. */
	const int64_t epoch_1601 = INT64_C(11644473600);
	int64_t local = 0;
	if (seconds > INT64_MAX / 10000000 - epoch_1601 || seconds < -epoch_1601 ||
	    sys_utc_to_local((seconds + epoch_1601) * 10000000, &local) != DD_OK)
	{
		return put_text(dd_string_make(NULL, 0), out, len);
	}
	const int64_t local_seconds = local / 10000000 - epoch_1601;
	int64_t days = local_seconds / 86400;
	int64_t in_day = local_seconds % 86400;
	if (in_day < 0)
	{
		in_day += 86400;
		--days;
	}
	int64_t year = 0;
	uint32_t month = 0;
	uint32_t day = 0;
	civil_from_days(days, &year, &month, &day);
	uint8_t storage[64];
	ld_string_buf b = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	if (style != UI_TIME_TIME)
	{
		put_digits(&b, day, 2);
		ld_string_buf_add(&b, pf_str("/"));
		put_digits(&b, month, 2);
		ld_string_buf_add(&b, pf_str("/"));
		put_digits(&b, year, 4);
	}
	if (style == UI_TIME_DATE_TIME)
	{
		ld_string_buf_add(&b, pf_str(" "));
	}
	if (style != UI_TIME_DATE)
	{
		put_digits(&b, in_day / 3600, 2);
		ld_string_buf_add(&b, pf_str(":"));
		put_digits(&b, (in_day / 60) % 60, 2);
	}
	return put_text(ld_string_buf_text(&b), out, len);
}

/* How long ago a time was, in words: what UI_TIME_RELATIVE writes for a time within the last week; the date before. */
static dd_status relative_time(int64_t seconds, dd_slice_u8 out, size_t* len)
{
	const int64_t now = (sys_utc_now() / 10000000) - INT64_C(11644473600);
	const int64_t ago = now - seconds;
	if (ago < 0 || ago >= 7 * 86400)
	{
		return pf_ui_format_time(seconds, UI_TIME_DATE, out, len);
	}
	uint8_t storage[64];
	ld_string_buf b = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	int64_t count = 0;
	const char* unit = NULL;
	if (ago < 60)
	{
		return put_text(pf_str("just now"), out, len);
	}
	if (ago < 3600)
	{
		count = ago / 60;
		unit = count == 1 ? " minute ago" : " minutes ago";
	}
	else if (ago < 86400)
	{
		count = ago / 3600;
		unit = count == 1 ? " hour ago" : " hours ago";
	}
	else if (ago < 2 * 86400)
	{
		return put_text(pf_str("yesterday"), out, len);
	}
	else
	{
		count = ago / 86400;
		unit = " days ago";
	}
	put_digits(&b, count, 1);
	ld_string_buf_add(&b, pf_str(unit));
	return put_text(ld_string_buf_text(&b), out, len);
}

dd_status pf_ui_format_time(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	if (style == UI_TIME_RELATIVE)
	{
		return relative_time(seconds, out, len);
	}
	if (pf.format_time != NULL)
	{
		const dd_status status = pf.format_time(seconds, style, out, len);
		if (status != DD_UNSUPPORTED)
		{
			return status;
		}
	}
	return local_time(seconds, style, out, len);
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drops on windows over SDL. SDL reports a drop as its begin, the pointer's positions, each item and its end,
// with the window it is over. The positions are the drag's coming over and moving on the window that accepts drops, as
// its ui hears them (PF_EV_DRAG) - SDL says nothing of what is carried until the drop, nor what its source allows, and
// tells the system no effect - and an end with nothing dropped its leaving. The items are gathered from the begin to
// the end and reported as PF_EV_DROP - one event for each kind of item, which the loop packs and hands to the window's
// ui, at the last client point the pointer had - to the window that accepts drops. SDL's file and text drops are
// enabled only while a window accepts them. A drop with windowID 0 - Finder's and the Dock's - goes to the
// application's first window that accepts drops. Dragging out is sdl_os_drag_start's: Linux has none, macOS has its
// dragging session. It is fenced: it calls the system.

#include "services_sdl.h"

#include <string.h>

enum
{
	DRAG_MAX_ITEMS = 4096, /* the files or texts one drop holds */
	DRAG_MAX_WINDOWS = 64  /* the windows that accept drops at once */
};

typedef struct drag_item
{
	dd_string text;
	uint32_t kind; /* pf_paths_kind */
} drag_item;

static pf_native* drop_windows[DRAG_MAX_WINDOWS];
static size_t drop_window_count;

static bool drop_open;
static pf_native* drop_target; /* null where the window takes no drops: the items are passed over */
static bool drop_located;
static bool drop_entered; /* the target's ui has heard the drag come over it */
static ld_point drop_at;
static drag_item drop_items[DRAG_MAX_ITEMS];
static size_t drop_item_count;
static dd_arena drop_arena;
static bool drop_arena_ready;

static void log_drop(const char* message)
{
	sdl_log("drop", message);
}

static void set_drop_events(const bool enabled)
{
	SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, enabled);
	SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, enabled);
}

static bool takes_drops(const pf_native* native)
{
	return native != NULL && !native->dead && native->accepts_drops && native->disable_count == 0;
}

static void drop_discard(void)
{
	drop_open = false;
	drop_target = NULL;
	drop_located = false;
	drop_entered = false;
	drop_item_count = 0;
	if (drop_arena_ready)
	{
		dd_arena_free(&drop_arena);
		drop_arena_ready = false;
	}
}

/* The drag's phase over the target, as its ui hears it: SDL says nothing of what a drag carries until it is dropped,
   nor what its source allows - all three, to the ui - and cannot tell the system the effect the ui answers. */
static void drag_report(pf_native* target, uint32_t phase)
{
	if (target == NULL || target->dead)
	{
		return;
	}
	pf_event event;
	memset(&event, 0, sizeof event);
	event.kind = PF_EV_DRAG;
	event.value = phase;
	event.at = drop_at;
	(void)sdl_report(target, &event);
}

/* The drag left the window it was over - for another, for nowhere, or abandoned. */
static void drag_leave(void)
{
	if (drop_entered)
	{
		drag_report(drop_target, PF_DRAG_LEAVE);
	}
	drop_entered = false;
}

static void drop_start(pf_native* target)
{
	drag_leave();
	drop_discard();
	drop_open = true;
	drop_target = target;
}

static pf_native* window_for_drop(const SDL_WindowID id)
{
	if (id != 0)
	{
		return sdl_native_of(id);
	}
	for (size_t i = 0; i < drop_window_count; ++i)
	{
		if (drop_windows[i]->kind == PF_WINDOW_APP && takes_drops(drop_windows[i]))
		{
			return drop_windows[i];
		}
	}
	return NULL;
}

static void drop_add(const uint32_t kind, const dd_string text)
{
	if (drop_item_count == DRAG_MAX_ITEMS)
	{
		log_drop("A drop holds more items than it can take, so the rest are left out");
		return;
	}
	if (!drop_arena_ready)
	{
		sdl_arena(&drop_arena, 4096);
		drop_arena_ready = true;
	}
	const dd_string copy = dd_arena_string(&drop_arena, text);
	if (copy.p == NULL)
	{
		log_drop("A dropped item could not be kept, so it is left out");
		return;
	}
	drop_items[drop_item_count].text = copy;
	drop_items[drop_item_count].kind = kind;
	++drop_item_count;
}

static void drop_add_file(const char* data)
{
	dd_string path;
	if (!sdl_path_from_native(dd_string_cstr(data), &path))
	{
		log_drop("A dropped path is not one this reads");
		return;
	}
	drop_add(PF_PATHS_FILES, path);
}

static void drop_report(pf_native* target)
{
	static const uint32_t kinds[] = {PF_PATHS_FILES, PF_PATHS_TEXT};

	for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; ++k)
	{
		size_t count = 0;
		for (size_t i = 0; i < drop_item_count; ++i)
		{
			if (drop_items[i].kind == kinds[k])
			{
				++count;
			}
		}
		if (count == 0)
		{
			continue;
		}

		dd_string* const list = (dd_string*)dd_arena_array(&drop_arena, count, sizeof(dd_string), _Alignof(dd_string));
		if (list == NULL)
		{
			log_drop("A drop could not be reported: its items could not be listed");
			return;
		}

		count = 0;
		for (size_t i = 0; i < drop_item_count; ++i)
		{
			if (drop_items[i].kind == kinds[k])
			{
				list[count++] = drop_items[i].text;
			}
		}

		pf_event event;
		memset(&event, 0, sizeof event);
		event.kind = PF_EV_DROP;
		event.paths_kind = kinds[k];
		event.at = drop_at;
		event.items.p = list;
		event.items.len = count;
		(void)sdl_report(target, &event);
	}
}

static void drop_complete(const SDL_DropEvent* drop)
{
	if (!drop_open)
	{
		return;
	}

	pf_native* const target = drop_target;
	if (target != NULL && !drop_located)
	{
		drop_at = sdl_client_from_points(target, drop->x, drop->y);
		drop_located = true;
	}
	drop_open = false;

	if (target != NULL && drop_item_count != 0)
	{
		/* The drop ends the drag in the window's ui. */
		drop_entered = false;
		pf_note_input();
		drop_report(target);
	}
	/* A drag that ends with nothing dropped - it left the window, or was abandoned - leaves the ui it was over. */
	drag_leave();
	drop_discard();
}

bool sdl_drag_event(const SDL_Event* event)
{
	switch (event->type)
	{
	case SDL_EVENT_DROP_BEGIN:
	case SDL_EVENT_DROP_POSITION:
	case SDL_EVENT_DROP_FILE:
	case SDL_EVENT_DROP_TEXT:
	case SDL_EVENT_DROP_COMPLETE: break;
	default: return false;
	}

	pf_native* const window = window_for_drop(event->drop.windowID);
	pf_native* const routed = takes_drops(window) ? window : NULL;

	if (event->type == SDL_EVENT_DROP_COMPLETE)
	{
		drop_complete(&event->drop);
		return true;
	}
	if (event->type == SDL_EVENT_DROP_BEGIN || !drop_open || routed != drop_target)
	{
		drop_start(routed);
	}

	switch (event->type)
	{
	case SDL_EVENT_DROP_POSITION:
		if (drop_target != NULL)
		{
			drop_at = sdl_client_from_points(drop_target, event->drop.x, event->drop.y);
			drop_located = true;
			drag_report(drop_target, drop_entered ? (uint32_t)PF_DRAG_OVER : (uint32_t)PF_DRAG_ENTER);
			drop_entered = true;
		}
		pf_note_input();
		break;
	case SDL_EVENT_DROP_FILE:
		if (drop_target != NULL && event->drop.data != NULL)
		{
			drop_add_file(event->drop.data);
		}
		break;
	case SDL_EVENT_DROP_TEXT:
		if (drop_target != NULL && event->drop.data != NULL && event->drop.data[0] != '\0')
		{
			drop_add(PF_PATHS_TEXT, dd_string_cstr(event->drop.data));
		}
		break;
	default: break;
	}
	return true;
}

void sdl_drag_attach(pf_native* native)
{
	for (size_t i = 0; i < drop_window_count; ++i)
	{
		if (drop_windows[i] == native)
		{
			return;
		}
	}
	if (drop_window_count == DRAG_MAX_WINDOWS)
	{
		log_drop("More windows accept drops than can be tracked, so this one takes none");
		return;
	}
	drop_windows[drop_window_count++] = native;
	if (drop_window_count == 1)
	{
		set_drop_events(true);
	}
}

void sdl_drag_detach(pf_native* native)
{
	if (drop_target == native)
	{
		drop_discard();
	}

	for (size_t i = 0; i < drop_window_count; ++i)
	{
		if (drop_windows[i] != native)
		{
			continue;
		}
		for (size_t j = i + 1; j < drop_window_count; ++j)
		{
			drop_windows[j - 1] = drop_windows[j];
		}
		--drop_window_count;
		if (drop_window_count == 0)
		{
			set_drop_events(false);
		}
		return;
	}
}

static bool has_drag_data(const pf_clip_data* data)
{
	return data->text.len != 0 || data->files.len != 0 || data->png.len != 0 || data->image.pixels != NULL ||
	       data->html.len != 0;
}

dd_status pf_drag_start(uint64_t window, const pf_clip_data* data, uint32_t effects)
{
	if (data == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	if (!has_drag_data(data))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video || sdl.headless)
	{
		return DD_UNSUPPORTED;
	}
	return sdl_os_drag_start((SDL_Window*)pf_window_native(window), data, effects);
}

uint32_t sdl_drag_caps(void)
{
	return PF_CAP_DRAG_IN;
}

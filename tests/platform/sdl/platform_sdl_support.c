// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SDL answers to what the shared suites ask of the system (platform_tests.h) - the keyboard coming and
// going, a close asked for, what the clipboard holds, a stand-in for the file dialogs - and the events the SDL suites
// give a window (platform_sdl.h), each handed to the backend as SDL hands it: synchronously, on the loop's thread.

#include "platform_sdl.h"

#include "services_sdl.h"

#include <string.h>

SDL_Window* pt_sdl_window_of(uint64_t key)
{
	return (SDL_Window*)pf_window_native(key);
}

pf_native* pt_sdl_native_of(uint64_t key)
{
	SDL_Window* window = pt_sdl_window_of(key);
	return window != NULL ? sdl_native_of(SDL_GetWindowID(window)) : NULL;
}

void pt_sdl_deliver(const SDL_Event* event)
{
	sdl_handle_event(event);
}

static SDL_WindowID id_of(uint64_t key)
{
	SDL_Window* window = pt_sdl_window_of(key);
	return window != NULL ? SDL_GetWindowID(window) : 0;
}

/* SDL's point for a client pixel: the window's pixels over its density. */
static float point_of(uint64_t key, int32_t pixels)
{
	const pf_native* native = pt_sdl_native_of(key);
	const float density = native != NULL && native->density > 0.0f ? native->density : 1.0f;
	return (float)pixels / density;
}

void pt_sdl_window_event(uint64_t key, SDL_EventType type)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = (Uint32)type;
	event.window.windowID = id_of(key);
	pt_sdl_deliver(&event);
}

void pt_sdl_move(uint64_t key, ld_point client)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = SDL_EVENT_MOUSE_MOTION;
	event.motion.windowID = id_of(key);
	event.motion.x = point_of(key, client.x);
	event.motion.y = point_of(key, client.y);
	pt_sdl_deliver(&event);
}

void pt_sdl_button(uint64_t key, uint8_t button, bool down, ld_point client, uint8_t clicks)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
	event.button.windowID = id_of(key);
	event.button.button = button;
	event.button.down = down;
	event.button.clicks = clicks;
	event.button.x = point_of(key, client.x);
	event.button.y = point_of(key, client.y);
	pt_sdl_deliver(&event);
}

void pt_sdl_click(uint64_t key, ld_point client)
{
	pt_sdl_move(key, client);
	pt_sdl_button(key, SDL_BUTTON_LEFT, true, client, 1);
	pt_sdl_button(key, SDL_BUTTON_LEFT, false, client, 1);
}

void pt_sdl_key(uint64_t key, SDL_Keycode code, SDL_Scancode scancode, bool down, SDL_Keymod mods, bool repeat)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
	event.key.windowID = id_of(key);
	event.key.key = code;
	event.key.scancode = scancode;
	event.key.mod = mods;
	event.key.down = down;
	event.key.repeat = repeat;
	pt_sdl_deliver(&event);
}

void pt_sdl_text(uint64_t key, const char* utf8)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = SDL_EVENT_TEXT_INPUT;
	event.text.windowID = id_of(key);
	event.text.text = utf8;
	pt_sdl_deliver(&event);
}

void pt_sdl_editing(uint64_t key, const char* utf8, int start, int length)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = SDL_EVENT_TEXT_EDITING;
	event.edit.windowID = id_of(key);
	event.edit.text = utf8;
	event.edit.start = start;
	event.edit.length = length;
	pt_sdl_deliver(&event);
}

void pt_sdl_wheel(uint64_t key, float x, float y, ld_point client, SDL_MouseWheelDirection direction)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = SDL_EVENT_MOUSE_WHEEL;
	event.wheel.windowID = id_of(key);
	event.wheel.x = x;
	event.wheel.y = y;
	event.wheel.direction = direction;
	event.wheel.mouse_x = point_of(key, client.x);
	event.wheel.mouse_y = point_of(key, client.y);
	pt_sdl_deliver(&event);
}

void pt_sdl_finger(uint64_t key, SDL_EventType type, SDL_FingerID finger, ld_point client)
{
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(key, &info);
	SDL_Event event;
	SDL_zero(event);
	event.type = (Uint32)type;
	event.tfinger.windowID = id_of(key);
	event.tfinger.touchID = 1;
	event.tfinger.fingerID = finger;
	/* SDL gives a finger's place as a fraction of the window. */
	event.tfinger.x = info.size.width > 0 ? (float)client.x / (float)info.size.width : 0.0f;
	event.tfinger.y = info.size.height > 0 ? (float)client.y / (float)info.size.height : 0.0f;
	event.tfinger.pressure = 1.0f;
	pt_sdl_deliver(&event);
}

void pt_sdl_drop(uint64_t key, SDL_EventType type, ld_point client, const char* data)
{
	SDL_Event event;
	SDL_zero(event);
	event.type = (Uint32)type;
	event.drop.windowID = id_of(key);
	event.drop.x = point_of(key, client.x);
	event.drop.y = point_of(key, client.y);
	event.drop.data = data;
	pt_sdl_deliver(&event);
}

/* ---- What the shared suites ask of the system ------------------------------------------------------------------- */

void pt_os_focus(uint64_t key, bool gained)
{
	pt_sdl_window_event(key, gained ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST);
}

void pt_os_close_request(uint64_t key)
{
	pt_sdl_window_event(key, SDL_EVENT_WINDOW_CLOSE_REQUESTED);
}

static bool is_text_type(const char* type)
{
	return strncmp(type, "text/plain", 10) == 0 || strcmp(type, "UTF8_STRING") == 0 || strcmp(type, "STRING") == 0 ||
	       strcmp(type, "TEXT") == 0;
}

bool pt_os_clipboard_holds_more_than_text(void)
{
	if (pt_os_clipboard_private() || pt_opted_in("LD_TEST_CLIPBOARD_TAKEOVER"))
	{
		return false;
	}
	size_t count = 0;
	char** types = SDL_GetClipboardMimeTypes(&count);
	bool more = false;
	for (size_t i = 0; types != NULL && i < count; ++i)
	{
		if (types[i] != NULL && !is_text_type(types[i]))
		{
			more = true;
		}
	}
	SDL_free((void*)types);
	return more;
}

/* SDL's offscreen and dummy drivers keep the clipboard inside the process: nobody else's to lose. */
bool pt_os_clipboard_private(void)
{
	return sdl.headless || strcmp(sdl.driver, "offscreen") == 0 || strcmp(sdl.driver, "dummy") == 0;
}

bool pt_os_caption_is_the_applications(void)
{
	return false;
}

static const dd_string sample_files[] = {DD_STR("/services/first file.png"), DD_STR("/services/\xC3\xA9t\xC3\xA9.txt")};

dd_view_string pt_os_sample_files(void)
{
	return dd_view_string_make(sample_files, sizeof sample_files / sizeof sample_files[0]);
}

void pt_os_dialog_stand_in(bool on, dd_view_string paths, uint32_t filter)
{
	const int outcome = !on              ? SDL_TEST_DIALOG_NONE
	                    : paths.len != 0 ? SDL_TEST_DIALOG_CHOSEN
	                                     : SDL_TEST_DIALOG_CANCELLED;
	sdl_test_dialog_stand_in(outcome, paths, (int)filter);
}

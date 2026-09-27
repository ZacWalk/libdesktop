// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what each event SDL makes means to the loop. Keys and typed text, the pointer and the wheel, touch and the
// pinch of a trackpad, the input method's composition, focus and activation, size, state and scale, closing, and what
// the session reports - the theme, the locale, the displays. Every report goes through sdl_report to pf_core_event. It
// is fenced: it calls the system.

#include "sdl_internal.h"

#include <math.h>
#include <string.h>

/* ---- Reports ----------------------------------------------------------------------------------------------------- */

static uint32_t report_input(pf_native* n, const pf_input* in)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input = *in;
	return sdl_report(n, &e);
}

static uint32_t report_pointer(pf_native* n, uint8_t kind, uint8_t button, uint8_t clicks, ld_point at, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.button = button;
	in.clicks = clicks;
	in.at = at;
	in.mods = mods;
	n->pointer = at;
	return report_input(n, &in);
}

static void report_wheel(pf_native* n, ld_point at, int32_t dx, int32_t dy, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_WHEEL;
	in.at = at;
	in.dx = dx;
	in.dy = dy;
	in.mods = mods;
	(void)report_input(n, &in);
}

static void report_compose(pf_native* n, const dd_string text, int32_t caret, int32_t clause)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input.kind = PF_IN_COMPOSE;
	e.input.text = text;
	e.input.dx = caret;
	e.input.dy = clause;
	n->composing = text.len != 0;
	(void)sdl_report(n, &e);
}

/* ---- Keys and typed text ----------------------------------------------------------------------------------------- */

/* The one key a test says the menu takes - the menu bar of Linux is in the window, and takes none - beside the system's
   answer. */
static struct
{
	uint16_t key;
	uint16_t mods;
} menu_test_key;

static bool menu_takes_key(const pf_native* n, uint16_t key, uint16_t mods)
{
	if (menu_test_key.key != 0 && menu_test_key.key == key && menu_test_key.mods == mods)
	{
		return true;
	}
	return sdl_os_menu_takes_key(n, key, mods);
}

void sdl_test_menu_takes_key(uint16_t key, uint16_t mods)
{
	menu_test_key.key = key;
	menu_test_key.mods = mods;
}

static void handle_key(pf_native* n, const SDL_KeyboardEvent* k)
{
	if (n->disable_count != 0)
	{
		return;
	}
	const uint16_t key = sdl_key_of(k->key, k->scancode);
	if (key == 0)
	{
		return;
	}
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = k->down ? PF_IN_KEY_DOWN : PF_IN_KEY_UP;
	in.key = key;
	in.mods = sdl_mods_of(k->mod);
	if (k->repeat)
	{
		in.mods |= PF_MOD_REPEAT;
	}
	n->suppress_text = false;
	/* AppKit runs an enabled menu entry's key equivalent after SDL has reported the key-down, so the menu runs the
	   command: the key-down is withheld from the window's ui, repeats included, and the text the shortcut would type
	   too. */
	if (k->down && menu_takes_key(n, key, in.mods & (PF_MOD_SHIFT | PF_MOD_CTRL | PF_MOD_ALT | PF_MOD_META)))
	{
		n->suppress_text = true;
		return;
	}
	if (k->down)
	{
		/* The layout's AltGr types text, which arrives as a text event and is no shortcut. */
		if ((k->mod & SDL_KMOD_MODE) != 0)
		{
			in.mods |= PF_MOD_ALTGR;
		}
	}
	const uint32_t result = report_input(n, &in);
	/* A key the window took types nothing, as Windows has it: the text SDL makes of the key is not heard. */
	n->suppress_text = k->down && (result & PF_INPUT_HANDLED) != 0;
}

static void handle_text(pf_native* n, const SDL_TextInputEvent* t)
{
	if (n->disable_count != 0 || t->text == NULL)
	{
		return;
	}
	if (n->suppress_text)
	{
		n->suppress_text = false;
		return;
	}
	const size_t len = strlen(t->text);
	if (len == 0)
	{
		return;
	}
	/* What the input method commits ends its composition, whether or not it said so. */
	if (n->composing)
	{
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
	}
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_TEXT;
	in.text.p = (const uint8_t*)t->text;
	in.text.len = len;
	(void)report_input(n, &in);
}

/* The byte offset in UTF-8 text of the character that is chars from its start: past its end where there are fewer. */
static size_t utf8_offset(const dd_string text, int32_t chars)
{
	size_t at = 0;
	while (chars > 0 && at < text.len)
	{
		++at;
		while (at < text.len && (text.p[at] & 0xc0u) == 0x80u)
		{
			++at;
		}
		--chars;
	}
	return at;
}

static size_t utf8_chars(const dd_string text)
{
	size_t count = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if ((text.p[i] & 0xc0u) != 0x80u)
		{
			++count;
		}
	}
	return count;
}

/* The input method's uncommitted text, with the caret and the clause it is converting - SDL counts them in characters,
   ui in bytes. Empty text ends the composition. */
static void handle_editing(pf_native* n, const SDL_TextEditingEvent* e)
{
	if (n->disable_count != 0)
	{
		return;
	}
	const dd_string text = dd_string_cstr(e->text != NULL ? e->text : "");
	if (text.len == 0)
	{
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
		return;
	}
	/* Not set - -1 - the caret is at the end and nothing is being converted. */
	const int32_t start = e->start < 0 ? (int32_t)utf8_chars(text) : e->start;
	const int32_t length = e->length < 0 ? 0 : e->length;
	const size_t from = utf8_offset(text, start);
	const size_t to = utf8_offset(text, start + length);
	report_compose(n, text, (int32_t)from, (int32_t)(to - from));
}

/* ---- The pointer ------------------------------------------------------------------------------------------------- */

static void handle_motion(pf_native* n, const SDL_MouseMotionEvent* m)
{
	if (n->disable_count != 0 || (m->which == SDL_TOUCH_MOUSEID && n->gesture))
	{
		return;
	}
	n->inside = true;
	(void)report_pointer(n, PF_IN_POINTER_MOVE, 0, 0, sdl_client_from_points(n, m->x, m->y),
	                     sdl_mods_of(SDL_GetModState()));
}

static void handle_button(pf_native* n, const SDL_MouseButtonEvent* b)
{
	if (n->disable_count != 0 || (b->which == SDL_TOUCH_MOUSEID && n->gesture))
	{
		return;
	}
	/* ui knows three buttons: the side buttons of a mouse are the browser keys of a keyboard - Back and Forward - down
	   with the button and up with it, which is how an application that wants them reads them. */
	if (b->button == SDL_BUTTON_X1 || b->button == SDL_BUTTON_X2)
	{
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = b->down ? PF_IN_KEY_DOWN : PF_IN_KEY_UP;
		in.key = b->button == SDL_BUTTON_X1 ? sdl_key_of(SDLK_AC_BACK, SDL_SCANCODE_AC_BACK)
		                                    : sdl_key_of(SDLK_AC_FORWARD, SDL_SCANCODE_AC_FORWARD);
		in.mods = sdl_mods_of(SDL_GetModState());
		(void)report_input(n, &in);
		return;
	}
	uint8_t button = 0;
	switch (b->button)
	{
	case SDL_BUTTON_LEFT: button = PF_BUTTON_LEFT; break;
	case SDL_BUTTON_MIDDLE: button = PF_BUTTON_MIDDLE; break;
	case SDL_BUTTON_RIGHT: button = PF_BUTTON_RIGHT; break;
	default: return;
	}
	const ld_point at = sdl_client_from_points(n, b->x, b->y);
	const uint16_t mods = sdl_mods_of(SDL_GetModState());
	if (!b->down)
	{
		n->buttons &= ~(UINT32_C(1) << button);
		(void)report_pointer(n, PF_IN_POINTER_UP, button, 0, at, mods);
		return;
	}
	n->buttons |= UINT32_C(1) << button;
	/* SDL counts clicks on: the second is a double click, and the third a first again, as Windows sends them. */
	const uint8_t clicks = b->clicks >= 2 ? (uint8_t)(((b->clicks - 1) % 2) + 1) : 1;
	(void)report_pointer(n, PF_IN_POINTER_DOWN, button, clicks, at, mods);
}

static void handle_wheel(pf_native* n, const SDL_MouseWheelEvent* w)
{
	if (n->disable_count != 0)
	{
		return;
	}
	/* A wheel turned for natural scrolling comes flipped: macOS's user chose that, Linux's wheel goes back to its own
	   turn. */
	const double flip = w->direction == SDL_MOUSEWHEEL_FLIPPED && !sdl_os_wheel_follows_system() ? -1.0 : 1.0;
	const ld_point at = sdl_client_from_points(n, w->mouse_x, w->mouse_y);
	const uint16_t mods = sdl_mods_of(SDL_GetModState());
	/* A wheel turned away from the user moves the content down; one tilted to the right shows what is right of it, so
	   moves the content left. */
	const int32_t dy = pf_wheel_pixels(n->window, (double)w->y * flip);
	const int32_t dx = -pf_wheel_pixels(n->window, (double)w->x * flip);
	if (dy != 0)
	{
		report_wheel(n, at, 0, dy, mods);
	}
	if (dx != 0)
	{
		report_wheel(n, at, dx, 0, mods);
	}
}

/* A trackpad's pinch is the wheel with Ctrl, as a notch of the wheel is a fifth of a doubling. */
static void handle_pinch(pf_native* n, const SDL_PinchFingerEvent* p)
{
	if (n->disable_count != 0)
	{
		return;
	}
	if (p->type == SDL_EVENT_PINCH_BEGIN || p->type == SDL_EVENT_PINCH_END)
	{
		n->pinch_pending = 0.0;
		return;
	}
	n->pinch_pending += ((double)p->scale - 1.0) * 120.0;
	const double whole = trunc(n->pinch_pending);
	n->pinch_pending -= whole;
	if (whole == 0.0)
	{
		return;
	}
	report_wheel(n, n->pointer, 0, pf_wheel_pixels(n->window, whole / 120.0), PF_MOD_CTRL);
}

/* ---- Touch ------------------------------------------------------------------------------------------------------- */

static sdl_finger* find_finger(pf_native* n, SDL_FingerID id)
{
	for (uint32_t i = 0; i < n->finger_count; ++i)
	{
		if (n->fingers[i].id == id)
		{
			return &n->fingers[i];
		}
	}
	return NULL;
}

/* One finger is the pointer's: SDL makes mouse events of it, so a tap is a click. Two are a gesture: their centre
   moving is the wheel, and their distance changing the wheel with Ctrl, as a notch of it is a fifth of a doubling. */
static void handle_finger(pf_native* n, const SDL_TouchFingerEvent* f)
{
	if (n->disable_count != 0)
	{
		return;
	}
	const ld_size client = sdl_client_size(n);
	const float x = f->x * (float)client.width;
	const float y = f->y * (float)client.height;
	if (f->type == SDL_EVENT_FINGER_DOWN)
	{
		if (find_finger(n, f->fingerID) != NULL || n->finger_count >= SDLB_MAX_FINGERS)
		{
			return;
		}
		sdl_finger* added = &n->fingers[n->finger_count++];
		added->id = f->fingerID;
		added->x = x;
		added->y = y;
		if (n->finger_count == 2)
		{
			/* The first finger's press is not a click any more: it ends without being performed. */
			n->gesture = true;
			pf_input lost;
			memset(&lost, 0, sizeof lost);
			lost.kind = PF_IN_CAPTURE_LOST;
			(void)report_input(n, &lost);
			n->pan_last.x = (int32_t)lroundf((n->fingers[0].x + n->fingers[1].x) / 2.0f);
			n->pan_last.y = (int32_t)lroundf((n->fingers[0].y + n->fingers[1].y) / 2.0f);
			n->zoom_distance = hypot((double)(n->fingers[1].x - n->fingers[0].x),
			                         (double)(n->fingers[1].y - n->fingers[0].y));
		}
		return;
	}
	sdl_finger* finger = find_finger(n, f->fingerID);
	if (finger == NULL)
	{
		return;
	}
	if (f->type == SDL_EVENT_FINGER_UP || f->type == SDL_EVENT_FINGER_CANCELED)
	{
		const uint32_t index = (uint32_t)(finger - n->fingers);
		for (uint32_t i = index; i + 1 < n->finger_count; ++i)
		{
			n->fingers[i] = n->fingers[i + 1];
		}
		--n->finger_count;
		if (n->finger_count < 2)
		{
			n->gesture = false;
		}
		n->zoom_distance = 0.0;
		return;
	}
	finger->x = x;
	finger->y = y;
	if (!n->gesture || n->finger_count < 2)
	{
		return;
	}
	ld_point centre;
	centre.x = (int32_t)lroundf((n->fingers[0].x + n->fingers[1].x) / 2.0f);
	centre.y = (int32_t)lroundf((n->fingers[0].y + n->fingers[1].y) / 2.0f);
	const int32_t dx = centre.x - n->pan_last.x;
	const int32_t dy = centre.y - n->pan_last.y;
	n->pan_last = centre;
	if (dx != 0 || dy != 0)
	{
		report_wheel(n, centre, dx, dy, 0);
	}
	const double distance = hypot((double)(n->fingers[1].x - n->fingers[0].x),
	                              (double)(n->fingers[1].y - n->fingers[0].y));
	if (n->zoom_distance > 0.0 && distance > 0.0)
	{
		const double units = floor(log(distance / n->zoom_distance) * 480.0 + 0.5);
		if (units != 0.0)
		{
			report_wheel(n, centre, 0, pf_wheel_pixels(n->window, units / 120.0), PF_MOD_CTRL);
			n->zoom_distance = distance;
		}
	}
}

/* ---- Windows ----------------------------------------------------------------------------------------------------- */

/* The keyboard moved to this window or left it. A popup holds it for its owner: the window system makes a window of it,
   and ui knows one keyboard. */
static void handle_focus(pf_native* n, bool gained)
{
	if (n->kind == PF_WINDOW_POPUP)
	{
		return;
	}
	n->focused = gained;
	if (gained)
	{
		n->active = true;
		(void)sdl_report_simple(n, PF_EV_ACTIVE, true);
		(void)sdl_report_simple(n, PF_EV_FOCUS, true);
		/* The input method was asked for before the keyboard came: it is made ready now. */
		sdl_apply_ime(n);
		sdl_apply_cursor(n);
		return;
	}
	/* A press that held the pointer ends without being performed. */
	if (n->capturing)
	{
		n->capturing = false;
		pf_input lost;
		memset(&lost, 0, sizeof lost);
		lost.kind = PF_IN_CAPTURE_LOST;
		(void)report_input(n, &lost);
	}
	n->active = false;
	n->suppress_text = false;
	if (n->composing)
	{
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
	}
	(void)sdl_report_simple(n, PF_EV_ACTIVE, false);
	(void)sdl_report_simple(n, PF_EV_FOCUS, false);
}

static void handle_window(const SDL_Event* e)
{
	pf_native* n = sdl_native_of(e->window.windowID);
	if (n == NULL || n->dead)
	{
		return;
	}
	switch (e->type)
	{
	case SDL_EVENT_WINDOW_SHOWN:
		if (n->managed)
		{
			n->visible = true;
			sdl_report_size(n);
			sdl_report_expose(n);
		}
		break;
	case SDL_EVENT_WINDOW_HIDDEN:
		if (n->managed)
		{
			n->visible = false;
		}
		sdl_report_size(n);
		break;
	case SDL_EVENT_WINDOW_EXPOSED: sdl_report_expose(n); break;
	case SDL_EVENT_WINDOW_OCCLUDED: sdl_report_size(n); break;
	case SDL_EVENT_WINDOW_RESIZED:
	case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
	case SDL_EVENT_WINDOW_METAL_VIEW_RESIZED:
	case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
	case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
		/* The size or the screen changed: so may the window's pixel density, and the scale the interface draws at. */
		if (sdl_update_metrics(n) || e->type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
		{
			sdl_apply_min_size(n);
		}
		sdl_report_size(n);
		break;
	case SDL_EVENT_WINDOW_MINIMIZED:
	case SDL_EVENT_WINDOW_MAXIMIZED:
	case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
	case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: sdl_report_size(n); break;
	case SDL_EVENT_WINDOW_RESTORED:
		sdl_report_size(n);
		sdl_report_expose(n);
		break;
	case SDL_EVENT_WINDOW_MOUSE_ENTER:
		n->inside = true;
		sdl_apply_cursor(n);
		break;
	case SDL_EVENT_WINDOW_MOUSE_LEAVE:
		n->inside = false;
		/* While a press holds the pointer, the press goes on wherever it is. */
		if (!n->capturing)
		{
			(void)report_pointer(n, PF_IN_POINTER_LEAVE, 0, 0, n->pointer, sdl_mods_of(SDL_GetModState()));
		}
		break;
	case SDL_EVENT_WINDOW_FOCUS_GAINED: handle_focus(n, true); break;
	case SDL_EVENT_WINDOW_FOCUS_LOST: handle_focus(n, false); break;
	case SDL_EVENT_WINDOW_CLOSE_REQUESTED: (void)sdl_report_simple(n, PF_EV_CLOSE, false); break;
	case SDL_EVENT_WINDOW_DESTROYED:
		/* Something other than this backend destroyed it - SDL ending, the window system dismissing a popup: it is
		   gone. */
		if (n->handle != NULL && SDL_GetWindowID(n->handle) == e->window.windowID)
		{
			n->handle = NULL;
			n->id = 0;
		}
		break;
	default: break;
	}
}

/* ---- The session ------------------------------------------------------------------------------------------------- */

/* The system asks the application to end - Cmd+Q, a signal, the session closing: the application decides, as it does
   for a close box. Each of its windows is asked to close; with none to ask, the run ends. */
static void handle_quit(void)
{
	int count = 0;
	SDL_Window** all = SDL_GetWindows(&count);
	bool asked = false;
	for (int i = 0; all != NULL && i < count; ++i)
	{
		pf_native* n = (pf_native*)SDL_GetPointerProperty(SDL_GetWindowProperties(all[i]), SDLB_PROP_NATIVE, NULL);
		if (n == NULL || n->dead || n->kind != PF_WINDOW_APP)
		{
			continue;
		}
		(void)sdl_report_simple(n, PF_EV_CLOSE, false);
		asked = true;
	}
	SDL_free(all);
	if (!asked)
	{
		pf_quit(0);
	}
}

static void handle_appearance(void)
{
	const pf_appearance now = pf_system_appearance();
	/* One report for what changed: a theme switch may be reported more than once. */
	if (sdl.appearance_known && sdl.appearance.dark == now.dark && sdl.appearance.high_contrast == now.high_contrast &&
	    sdl.appearance.accent == now.accent)
	{
		return;
	}
	sdl.appearance = now;
	sdl.appearance_known = true;
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = PF_SYS_APPEARANCE_CHANGED;
	(void)sdl_report(NULL, &e);
}

void sdl_handle_event(const SDL_Event* e)
{
	const uint32_t wake_event = sys_atomic_load_u32(&sdl_waker.event);
	if (wake_event != 0 && e->type == wake_event)
	{
		/* Cleared as the loop takes it, before the pass that reads what made the wake. */
		sys_atomic_store_u32(&sdl_waker.pending, 0);
		return;
	}
	if (e->type >= SDL_EVENT_WINDOW_FIRST && e->type <= SDL_EVENT_WINDOW_LAST)
	{
		handle_window(e);
		return;
	}
	switch (e->type)
	{
	case SDL_EVENT_QUIT: handle_quit(); break;
	case SDL_EVENT_TERMINATING:
		sdl_report_system(PF_SYS_SESSION_ENDING);
		handle_quit();
		break;
	case SDL_EVENT_WILL_ENTER_BACKGROUND: sdl_report_system(PF_SYS_SUSPENDING); break;
	case SDL_EVENT_DID_ENTER_FOREGROUND: sdl_report_system(PF_SYS_RESUMED); break;
	case SDL_EVENT_SYSTEM_THEME_CHANGED: handle_appearance(); break;
	case SDL_EVENT_LOCALE_CHANGED: sdl_report_system(PF_SYS_OPTIONS_CHANGED); break;
	case SDL_EVENT_DISPLAY_ORIENTATION:
	case SDL_EVENT_DISPLAY_ADDED:
	case SDL_EVENT_DISPLAY_REMOVED:
	case SDL_EVENT_DISPLAY_MOVED:
	case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
	case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
	case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
	case SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED:
		sdl_primary_hz_refresh();
		sdl_report_system(PF_SYS_SCREENS_CHANGED);
		break;
	case SDL_EVENT_AUDIO_DEVICE_REMOVED:
		sdl_audio_device_removed(e->adevice.which);
		sdl_report_system(PF_SYS_DEVICES_CHANGED);
		break;
	case SDL_EVENT_AUDIO_DEVICE_ADDED:
	case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED: sdl_report_system(PF_SYS_DEVICES_CHANGED); break;
	case SDL_EVENT_CLIPBOARD_UPDATE: (void)sdl_clipboard_event(e); break;
	case SDL_EVENT_DROP_FILE:
	case SDL_EVENT_DROP_TEXT:
	case SDL_EVENT_DROP_BEGIN:
	case SDL_EVENT_DROP_COMPLETE:
	case SDL_EVENT_DROP_POSITION: (void)sdl_drag_event(e); break;
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
	{
		pf_native* n = sdl_native_of(e->key.windowID);
		if (n != NULL && !n->dead)
		{
			handle_key(n, &e->key);
		}
		break;
	}
	case SDL_EVENT_TEXT_INPUT:
	{
		pf_native* n = sdl_native_of(e->text.windowID);
		if (n != NULL && !n->dead)
		{
			handle_text(n, &e->text);
		}
		break;
	}
	case SDL_EVENT_TEXT_EDITING:
	{
		pf_native* n = sdl_native_of(e->edit.windowID);
		if (n != NULL && !n->dead)
		{
			handle_editing(n, &e->edit);
		}
		break;
	}
	case SDL_EVENT_MOUSE_MOTION:
	{
		pf_native* n = sdl_native_of(e->motion.windowID);
		if (n != NULL && !n->dead)
		{
			handle_motion(n, &e->motion);
		}
		break;
	}
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_BUTTON_UP:
	{
		pf_native* n = sdl_native_of(e->button.windowID);
		if (n != NULL && !n->dead)
		{
			handle_button(n, &e->button);
		}
		break;
	}
	case SDL_EVENT_MOUSE_WHEEL:
	{
		pf_native* n = sdl_native_of(e->wheel.windowID);
		if (n != NULL && !n->dead)
		{
			handle_wheel(n, &e->wheel);
		}
		break;
	}
	case SDL_EVENT_FINGER_DOWN:
	case SDL_EVENT_FINGER_UP:
	case SDL_EVENT_FINGER_MOTION:
	case SDL_EVENT_FINGER_CANCELED:
	{
		pf_native* n = sdl_native_of(e->tfinger.windowID);
		if (n != NULL && !n->dead)
		{
			handle_finger(n, &e->tfinger);
		}
		break;
	}
	case SDL_EVENT_PINCH_BEGIN:
	case SDL_EVENT_PINCH_UPDATE:
	case SDL_EVENT_PINCH_END:
	{
		/* macOS names no window: the pinch is for the one under the pointer. */
		pf_native* n = sdl_native_of(e->pinch.windowID != 0 ? e->pinch.windowID : SDL_GetWindowID(SDL_GetMouseFocus()));
		if (n != NULL && !n->dead)
		{
			handle_pinch(n, &e->pinch);
		}
		break;
	}
	default: break;
	}
}

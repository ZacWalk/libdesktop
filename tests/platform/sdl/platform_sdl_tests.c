// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SDL backend's own suite, in SDL's words: the events SDL makes - the pointer and its side buttons, the
// keyboard coming and going, keys and their names, typed and composed text, the wheel in either direction, two fingers
// and a trackpad's pinch, drags and drops, the system's request to quit - reach the window's ui as a person's input
// does; events of a window that has gone are dropped; the screen's scale, the drawn caption's hit test, the window's
// icon and the menu bar's keys are SDL's answers; and the file dialogs' stand-in and an output's audio stream are what
// the services hand SDL. The windows are over SDL's offscreen driver - its dummy one on macOS - which keeps every
// window, its clipboard and its drops inside the process.

#include "platform_sdl.h"

#include "pf_internal.h"
#include "platform_image_fixtures.h"
#include "services_sdl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static ld_point point_of(int32_t x, int32_t y)
{
	ld_point p;
	p.x = x;
	p.y = y;
	return p;
}

static pf_window_info info_of(uint64_t key)
{
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(key, &info);
	return info;
}

static bool open_main(dd_test* t, pt_fixture* f, uint32_t flags)
{
	pt_init(f, t);
	if (!DD_EXPECT_OK(t, pt_begin(f, NULL)))
	{
		return false;
	}
	if (!DD_EXPECT_OK(t, pt_open(f, PT_MAIN, flags, size_of(480, 320))))
	{
		(void)pt_end(f);
		return false;
	}
	pt_settle(f);
	pt_forget(f);
	return true;
}

static void close_main(dd_test* t, pt_fixture* f)
{
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(f);
}

static uint32_t keys_heard(const pt_fixture* f, uint16_t key, int64_t kind)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < f->heard_count; ++i)
	{
		const pt_heard* h = &f->heard[i];
		if (h->type == UI_EV_KEY && h->value == kind && (h->item & 0xFFFF) == key)
		{
			++n;
		}
	}
	return n;
}

/* ---- The pointer ------------------------------------------------------------------------------------------------ */

static void test_the_pointer_presses_a_button_and_holds_the_pointer(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	ld_point button;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &button));
	pt_sdl_move(PT_MAIN, button);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, true, button, 1);
	/* A press holds the pointer, as SDL's capture does, until it is let go. */
	DD_EXPECT(t, pt_sdl_native_of(PT_MAIN)->capturing);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, false, button, 1);
	DD_EXPECT(t, !pt_sdl_native_of(PT_MAIN)->capturing);
	const pt_heard* press = pt_last(&f, UI_EV_PRESS);
	DD_EXPECT(t, press != NULL && press->id == PT_ID_BUTTON && press->via == UI_VIA_POINTER);
	/* SDL counts clicks on: its second is a double click, and its third a first again. */
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_forget(&f);
	for (uint8_t clicks = 1; clicks <= 3; ++clicks)
	{
		pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, true, canvas, clicks);
		pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, false, canvas, clicks);
	}
	uint32_t seen[3] = {0, 0, 0};
	uint32_t downs = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type == UI_EV_POINTER && h->value == UI_IN_POINTER_DOWN && downs < 3)
		{
			seen[downs++] = (uint32_t)((h->item >> 40) & 0xFF);
		}
	}
	DD_EXPECT_EQ_U64(t, 3, downs);
	DD_EXPECT(t, seen[0] == 1 && seen[1] == 2 && seen[2] == 1);
	close_main(t, &f);
}

/* The side buttons are the keyboard's browser keys, Back and Forward, down with the button and up with it. */
static void test_the_side_buttons_are_the_browser_keys(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	v->canvas.wants |= UI_CANVAS_KEYS;
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_CANVAS));
	pt_os_focus(PT_MAIN, true);
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_forget(&f);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_X1, true, canvas, 1);
	DD_EXPECT(t, pf_key_down(PF_KEY_BROWSER_BACK));
	pt_sdl_button(PT_MAIN, SDL_BUTTON_X1, false, canvas, 1);
	DD_EXPECT(t, !pf_key_down(PF_KEY_BROWSER_BACK));
	pt_sdl_button(PT_MAIN, SDL_BUTTON_X2, true, canvas, 1);
	DD_EXPECT(t, pf_key_down(PF_KEY_BROWSER_FORWARD));
	pt_sdl_button(PT_MAIN, SDL_BUTTON_X2, false, canvas, 1);
	DD_EXPECT_EQ_U64(t, 1, keys_heard(&f, PF_KEY_BROWSER_BACK, UI_IN_KEY_DOWN));
	DD_EXPECT_EQ_U64(t, 1, keys_heard(&f, PF_KEY_BROWSER_FORWARD, UI_IN_KEY_DOWN));
	/* No button of the pointer's was pressed. */
	DD_EXPECT_EQ_U64(t, 0, pt_sdl_native_of(PT_MAIN)->buttons);
	close_main(t, &f);
}

/* The keyboard leaving the window ends the press it held the pointer for, and lets go of the keys. */
static void test_losing_the_keyboard_ends_the_press(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pt_os_focus(PT_MAIN, true);
	ld_point button;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &button));
	pt_sdl_key(PT_MAIN, SDLK_A, SDL_SCANCODE_A, true, SDL_KMOD_NONE, false);
	DD_EXPECT(t, pf_key_down('A'));
	pt_sdl_move(PT_MAIN, button);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, true, button, 1);
	pt_os_focus(PT_MAIN, false);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, false, button, 1);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_PRESS));
	DD_EXPECT(t, !pf_key_down('A'));
	DD_EXPECT(t, !info_of(PT_MAIN).focused);
	close_main(t, &f);
}

static void test_the_pointer_is_polled(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	const ld_point at = point_of(33, 44);
	pt_sdl_move(PT_MAIN, at);
	pf_pointer pointer;
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT(t, abs(pointer.at.x - 33) <= 1 && abs(pointer.at.y - 44) <= 1 && pointer.inside);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, true, at, 1);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_RIGHT, true, at, 1);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 5, pointer.buttons);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_LEFT, false, at, 1);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 4, pointer.buttons);
	pt_sdl_button(PT_MAIN, SDL_BUTTON_RIGHT, false, at, 1);
	pt_sdl_window_event(PT_MAIN, SDL_EVENT_WINDOW_MOUSE_LEAVE);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 0, pointer.buttons);
	DD_EXPECT(t, !pointer.inside);
	close_main(t, &f);
}

/* ---- Keys and text ---------------------------------------------------------------------------------------------- */

static void test_keys_and_text_reach_the_edit(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	pt_sdl_key(PT_MAIN, SDLK_LEFT, SDL_SCANCODE_LEFT, true, SDL_KMOD_NONE, false);
	DD_EXPECT(t, pf_key_down(PF_KEY_LEFT));
	pt_sdl_key(PT_MAIN, SDLK_LEFT, SDL_SCANCODE_LEFT, false, SDL_KMOD_NONE, false);
	DD_EXPECT(t, !pf_key_down(PF_KEY_LEFT));
	pt_sdl_text(PT_MAIN, "h\xC3\xA9llo \xE6\x97\xA5");
	DD_EXPECT_STR(t, "h\xC3\xA9llo \xE6\x97\xA5", dd_string_cstr(v->edit_text));
	/* A key held down repeats, and says so; Alt and F10 are keys for the ui. */
	v->canvas.wants |= UI_CANVAS_KEYS;
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_CANVAS));
	pt_forget(&f);
	pt_sdl_key(PT_MAIN, SDLK_Q, SDL_SCANCODE_Q, true, SDL_KMOD_NONE, false);
	pt_sdl_key(PT_MAIN, SDLK_Q, SDL_SCANCODE_Q, true, SDL_KMOD_NONE, true);
	pt_sdl_key(PT_MAIN, SDLK_Q, SDL_SCANCODE_Q, false, SDL_KMOD_NONE, false);
	uint32_t repeated = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type == UI_EV_KEY && h->value == UI_IN_KEY_DOWN && (h->item & 0xFFFF) == 'Q' &&
		    ((h->item >> 16) & PF_MOD_REPEAT) != 0)
		{
			++repeated;
		}
	}
	DD_EXPECT_EQ_U64(t, 2, keys_heard(&f, 'Q', UI_IN_KEY_DOWN));
	DD_EXPECT_EQ_U64(t, 1, repeated);
	pt_sdl_key(PT_MAIN, SDLK_LALT, SDL_SCANCODE_LALT, true, SDL_KMOD_LALT, false);
	DD_EXPECT(t, pf_key_down(PF_KEY_ALT));
	pt_sdl_key(PT_MAIN, SDLK_LALT, SDL_SCANCODE_LALT, false, SDL_KMOD_NONE, false);
	pt_sdl_key(PT_MAIN, SDLK_F10, SDL_SCANCODE_F10, true, SDL_KMOD_NONE, false);
	pt_sdl_key(PT_MAIN, SDLK_F10, SDL_SCANCODE_F10, false, SDL_KMOD_NONE, false);
	DD_EXPECT_EQ_U64(t, 1, keys_heard(&f, PF_KEY_ALT, UI_IN_KEY_DOWN));
	DD_EXPECT_EQ_U64(t, 1, keys_heard(&f, PF_KEY_F10, UI_IN_KEY_DOWN));
	close_main(t, &f);
}

/* ui's keys are Windows' codes: what the key types where it is a Latin letter, a digit or a mark, else where it sits on
   a US keyboard, so a shortcut is the same key on every layout. */
static void test_keys_are_named_as_ui_names_them(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 'A', sdl_key_of(SDLK_A, SDL_SCANCODE_A));
	DD_EXPECT_EQ_U64(t, '7', sdl_key_of(SDLK_7, SDL_SCANCODE_7));
	DD_EXPECT_EQ_U64(t, PF_KEY_F10, sdl_key_of(SDLK_F10, SDL_SCANCODE_F10));
	DD_EXPECT_EQ_U64(t, PF_KEY_LEFT, sdl_key_of(SDLK_LEFT, SDL_SCANCODE_LEFT));
	DD_EXPECT_EQ_U64(t, PF_KEY_ENTER, sdl_key_of(SDLK_RETURN, SDL_SCANCODE_RETURN));
	DD_EXPECT_EQ_U64(t, PF_KEY_ENTER, sdl_key_of(SDLK_KP_ENTER, SDL_SCANCODE_KP_ENTER));
	DD_EXPECT_EQ_U64(t, PF_KEY_ESCAPE, sdl_key_of(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE));
	DD_EXPECT_EQ_U64(t, PF_KEY_ALT, sdl_key_of(SDLK_RALT, SDL_SCANCODE_RALT));
	DD_EXPECT_EQ_U64(t, PF_KEY_BROWSER_BACK, sdl_key_of(SDLK_AC_BACK, SDL_SCANCODE_AC_BACK));
	/* A Cyrillic layout's key is the one at its place on a US keyboard. */
	DD_EXPECT_EQ_U64(t, 'C', sdl_key_of((SDL_Keycode)0x0441, SDL_SCANCODE_C));
	DD_EXPECT_EQ_U64(t, 0xE2, sdl_key_of(SDLK_LESS, SDL_SCANCODE_NONUSBACKSLASH));
	DD_EXPECT_EQ_U64(t, 0, sdl_key_of(SDLK_UNKNOWN, SDL_SCANCODE_UNKNOWN));
	DD_EXPECT_EQ_U64(t, PF_MOD_SHIFT | PF_MOD_CTRL, sdl_mods_of((SDL_Keymod)(SDL_KMOD_LSHIFT | SDL_KMOD_RCTRL)));
	DD_EXPECT_EQ_U64(t, PF_MOD_META | PF_MOD_ALT, sdl_mods_of((SDL_Keymod)(SDL_KMOD_LGUI | SDL_KMOD_LALT)));
}

/* A key the system's menu bar takes runs the menu's entry: the window's ui hears neither it nor the text it would
   type. */
static void test_a_key_the_menu_takes_is_not_heard(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	sdl_test_menu_takes_key('S', PF_MOD_CTRL);
	pt_forget(&f);
	pt_sdl_key(PT_MAIN, SDLK_S, SDL_SCANCODE_S, true, SDL_KMOD_LCTRL, false);
	pt_sdl_text(PT_MAIN, "s");
	pt_sdl_key(PT_MAIN, SDLK_S, SDL_SCANCODE_S, false, SDL_KMOD_LCTRL, false);
	DD_EXPECT(t, !pf_key_down('S'));
	DD_EXPECT_STR(t, "", dd_string_cstr(v->edit_text));
	/* Without the menu's entry, the key is the ui's again, and so is what it types. */
	sdl_test_menu_takes_key(0, 0);
	pt_sdl_key(PT_MAIN, SDLK_S, SDL_SCANCODE_S, true, SDL_KMOD_NONE, false);
	pt_sdl_text(PT_MAIN, "s");
	pt_sdl_key(PT_MAIN, SDLK_S, SDL_SCANCODE_S, false, SDL_KMOD_NONE, false);
	DD_EXPECT_STR(t, "s", dd_string_cstr(v->edit_text));
	close_main(t, &f);
}

/* The input method's composition, in characters as SDL counts them, reaches the edit in bytes, and its commit is the
   text. */
static void test_a_composition_reaches_the_edit(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	pt_sdl_editing(PT_MAIN, "\xE3\x81\x8B\xE3\x81\xAA", 1, 1);
	DD_EXPECT(t, pt_sdl_native_of(PT_MAIN)->composing);
	DD_EXPECT_EQ_U64(t, 6, v->edit.line.compose_len);
	pt_sdl_text(PT_MAIN, "\xE4\xBB\xAE\xE5\x90\x8D");
	DD_EXPECT(t, !pt_sdl_native_of(PT_MAIN)->composing);
	DD_EXPECT_EQ_U64(t, 0, v->edit.line.compose_len);
	DD_EXPECT_STR(t, "\xE4\xBB\xAE\xE5\x90\x8D", dd_string_cstr(v->edit_text));
	close_main(t, &f);
}

/* ---- The wheel and touch ---------------------------------------------------------------------------------------- */

static const pt_heard* last_wheel(const pt_fixture* f)
{
	const pt_heard* wheel = NULL;
	for (uint32_t i = 0; i < f->heard_count; ++i)
	{
		if (f->heard[i].type == UI_EV_POINTER && f->heard[i].value == UI_IN_WHEEL)
		{
			wheel = &f->heard[i];
		}
	}
	return wheel;
}

static uint32_t wheels_with(const pt_fixture* f, uint16_t mods)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < f->heard_count; ++i)
	{
		const pt_heard* h = &f->heard[i];
		if (h->type == UI_EV_POINTER && h->value == UI_IN_WHEEL && ((h->item >> 16) & 0xFFFF & mods) == mods)
		{
			++n;
		}
	}
	return n;
}

/* A notch away from the user scrolls the content up - 48 pixels at the window's scale - and a wheel SDL reports flipped
   for natural scrolling goes back to its own turn where the system's scrolling does not follow it. */
static void test_the_wheel_scrolls_by_notches(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	/* So many whole pixels, which the canvas hears in its dips. */
	const double scale = info_of(PT_MAIN).scale;
	const double notch = floor(48.0 * scale + 0.5) / scale;
	pt_sdl_wheel(PT_MAIN, 0.0f, 1.0f, canvas, SDL_MOUSEWHEEL_NORMAL);
	const pt_heard* wheel = last_wheel(&f);
	if (DD_EXPECT(t, wheel != NULL))
	{
		DD_EXPECT_NEAR(t, -notch, wheel->number, 0.5);
	}
	pt_forget(&f);
	pt_sdl_wheel(PT_MAIN, 0.0f, 1.0f, canvas, SDL_MOUSEWHEEL_FLIPPED);
	wheel = last_wheel(&f);
	if (DD_EXPECT(t, wheel != NULL))
	{
		DD_EXPECT_NEAR(t, sdl_os_wheel_follows_system() ? -notch : notch, wheel->number, 0.5);
	}
	close_main(t, &f);
}

/* Two fingers are a gesture: the press of the first ends unperformed, their moving together is the wheel, and their
   spreading apart the wheel with Ctrl. A trackpad's pinch is the wheel with Ctrl too. */
static void test_two_fingers_and_a_pinch_are_the_wheel(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_DOWN, 1, point_of(canvas.x - 20, canvas.y));
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_DOWN, 2, point_of(canvas.x + 20, canvas.y));
	DD_EXPECT(t, pt_sdl_native_of(PT_MAIN)->gesture);
	pt_forget(&f);
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_MOTION, 1, point_of(canvas.x - 20, canvas.y + 10));
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_MOTION, 2, point_of(canvas.x + 20, canvas.y + 10));
	DD_EXPECT(t, last_wheel(&f) != NULL);
	pt_forget(&f);
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_MOTION, 1, point_of(canvas.x - 60, canvas.y + 10));
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_MOTION, 2, point_of(canvas.x + 60, canvas.y + 10));
	DD_EXPECT(t, wheels_with(&f, PF_MOD_CTRL) >= 1);
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_UP, 2, point_of(canvas.x + 60, canvas.y + 10));
	pt_sdl_finger(PT_MAIN, SDL_EVENT_FINGER_UP, 1, point_of(canvas.x - 60, canvas.y + 10));
	DD_EXPECT(t, !pt_sdl_native_of(PT_MAIN)->gesture);
	/* The trackpad: half a doubling is a notch's worth, with Ctrl. */
	pt_sdl_move(PT_MAIN, canvas);
	pt_forget(&f);
	SDL_Event pinch;
	SDL_zero(pinch);
	pinch.pinch.windowID = SDL_GetWindowID(pt_sdl_window_of(PT_MAIN));
	pinch.type = SDL_EVENT_PINCH_BEGIN;
	pinch.pinch.scale = 1.0f;
	pt_sdl_deliver(&pinch);
	pinch.type = SDL_EVENT_PINCH_UPDATE;
	pinch.pinch.scale = 2.0f;
	pt_sdl_deliver(&pinch);
	pinch.type = SDL_EVENT_PINCH_END;
	pt_sdl_deliver(&pinch);
	DD_EXPECT_EQ_U64(t, 1, wheels_with(&f, PF_MOD_CTRL));
	/* macOS names no window in a pinch: it is for the one the pointer is in. */
	(void)SDL_ShowWindow(pt_sdl_window_of(PT_MAIN));
	DD_EXPECT(t, SDL_GetMouseFocus() == pt_sdl_window_of(PT_MAIN));
	pt_forget(&f);
	pinch.pinch.windowID = 0;
	pinch.type = SDL_EVENT_PINCH_UPDATE;
	pt_sdl_deliver(&pinch);
	DD_EXPECT_EQ_U64(t, 1, wheels_with(&f, PF_MOD_CTRL));
	close_main(t, &f);
}

/* ---- Drags and drops -------------------------------------------------------------------------------------------- */

static void test_a_drop_reaches_the_window_that_takes_it(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, PF_WINDOW_ACCEPTS_DROPS))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_BEGIN, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_POSITION, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_FILE, canvas, "/tmp/one.txt");
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_FILE, canvas, "/tmp/two.txt");
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_COMPLETE, canvas, NULL);
	pt_pump_for(&f, 10);
	const pt_heard* drop = pt_last(&f, UI_EV_DROP);
	if (DD_EXPECT(t, drop != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_CANVAS, drop->id);
		DD_EXPECT_EQ_I64(t, 2, drop->value);
		DD_EXPECT_STR(t, "/tmp/one.txt", dd_string_cstr(drop->text));
		/* SDL says nothing of what the source allows: all three are offered. */
		DD_EXPECT_NEAR(t, (double)(PF_DROP_COPY | PF_DROP_MOVE | PF_DROP_LINK), drop->number, 0.0);
	}
	/* A drag that comes over and ends with nothing dropped leaves the ui it was over: a later drop is heard as ever. */
	pt_forget(&f);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_BEGIN, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_POSITION, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_COMPLETE, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_BEGIN, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_TEXT, canvas, "dropped words");
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_COMPLETE, canvas, NULL);
	pt_pump_for(&f, 10);
	drop = pt_last(&f, UI_EV_DROP);
	if (DD_EXPECT(t, drop != NULL))
	{
		DD_EXPECT_STR(t, "dropped words", dd_string_cstr(drop->text));
	}
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_DROP));
	close_main(t, &f);
}

static void test_a_window_that_refuses_drops_hears_none(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_BEGIN, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_POSITION, canvas, NULL);
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_FILE, canvas, "/tmp/one.txt");
	pt_sdl_drop(PT_MAIN, SDL_EVENT_DROP_COMPLETE, canvas, NULL);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_DROP));
	close_main(t, &f);
}

/* ---- Windows ---------------------------------------------------------------------------------------------------- */

/* The system's request to quit asks each window to close, as its close box does: the views decide. */
static void test_a_request_to_quit_asks_each_window(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	f.may_close = false;
	SDL_Event quit;
	SDL_zero(quit);
	quit.type = SDL_EVENT_QUIT;
	pt_sdl_deliver(&quit);
	pt_pump_for(&f, 20);
	DD_EXPECT(t, pf_window_exists(PT_MAIN) && pf_window_exists(2));
	f.may_close = true;
	pt_sdl_deliver(&quit);
	pt_pump_for(&f, 50);
	DD_EXPECT(t, !pf_window_exists(PT_MAIN) && !pf_window_exists(2));
	(void)pt_end(&f);
}

/* An event SDL still holds for a window that has gone - its id no longer names one - is dropped. */
static void test_the_events_of_a_window_that_went_are_dropped(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	const SDL_WindowID gone = SDL_GetWindowID(pt_sdl_window_of(2));
	DD_EXPECT_OK(t, pf_window_close(2));
	pt_pump_for(&f, 20);
	DD_EXPECT(t, sdl_native_of(gone) == NULL);
	pt_forget(&f);
	SDL_Event e;
	SDL_zero(e);
	e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	e.button.windowID = gone;
	e.button.button = SDL_BUTTON_LEFT;
	e.button.down = true;
	e.button.clicks = 1;
	pt_sdl_deliver(&e);
	SDL_zero(e);
	e.type = SDL_EVENT_KEY_DOWN;
	e.key.windowID = gone;
	e.key.key = SDLK_A;
	e.key.scancode = SDL_SCANCODE_A;
	e.key.down = true;
	pt_sdl_deliver(&e);
	SDL_zero(e);
	e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
	e.window.windowID = gone;
	pt_sdl_deliver(&e);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, f.heard_count);
	DD_EXPECT(t, !pf_key_down('A'));
	DD_EXPECT(t, pf_window_exists(PT_MAIN));
	close_main(t, &f);
}

static bool scale_is(pt_fixture* f, void* ctx)
{
	(void)f;
	return fabs(info_of(PT_MAIN).scale - *(const double*)ctx) < 1e-6;
}

/* The window comes to a screen of another scale - SDL's offscreen driver has one screen, so the test says so - and its
   ui is laid out again at it. */
static void test_a_scale_change_reaches_the_ui(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	sdl_test_set_scale(pt_sdl_native_of(PT_MAIN), 2.0);
	double wanted = 2.0;
	DD_EXPECT(t, pt_pump_until(&f, scale_is, &wanted, PT_PATIENCE_MS));
	const pt_heard* told = pt_last(&f, UI_EV_SCALE);
	if (DD_EXPECT(t, told != NULL))
	{
		DD_EXPECT_NEAR(t, 2.0, told->number, 1e-6);
	}
	DD_EXPECT_NEAR(t, 2.0, (double)pt_view_of(&f, PT_MAIN)->view.scale, 1e-6);
	sdl_test_set_scale(pt_sdl_native_of(PT_MAIN), 0.0);
	wanted = 1.0;
	DD_EXPECT(t, pt_pump_until(&f, scale_is, &wanted, PT_PATIENCE_MS));
	close_main(t, &f);
}

static SDL_Point sdl_point(uint64_t key, ld_point client)
{
	const pf_native* native = pt_sdl_native_of(key);
	const float density = native != NULL && native->density > 0.0f ? native->density : 1.0f;
	SDL_Point p;
	p.x = (int)lroundf((float)client.x / density);
	p.y = (int)lroundf((float)client.y / density);
	return p;
}

/* SDL's hit test of a drawn caption: its title drags the window, its edges resize it, and its buttons - the maximise
   button too, which SDL offers no snap layouts for - are the pointer's. */
static void test_the_caption_answers_sdls_hit_test(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	pf_native* native = pt_sdl_native_of(PT_MAIN);
	ld_point title;
	ld_point maximise;
	ld_point close_box;
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_TITLE, &title));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_CLOSE, &close_box));
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_DRAGGABLE, sdl_test_hit(native, sdl_point(PT_MAIN, title)));
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_NORMAL, sdl_test_hit(native, sdl_point(PT_MAIN, maximise)));
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_NORMAL, sdl_test_hit(native, sdl_point(PT_MAIN, close_box)));
	const pf_window_info info = info_of(PT_MAIN);
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_RESIZE_LEFT,
	                 sdl_test_hit(native, sdl_point(PT_MAIN, point_of(1, info.size.height / 2))));
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_RESIZE_BOTTOMRIGHT,
	                 sdl_test_hit(native, sdl_point(PT_MAIN, point_of(info.size.width - 2, info.size.height - 2))));
	DD_EXPECT_EQ_I64(t, SDL_HITTEST_NORMAL,
	                 sdl_test_hit(native, sdl_point(PT_MAIN, point_of(info.size.width / 2, info.size.height - 60))));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The icon an application window is given is the BMP registered under its name; one not registered is no icon and no
   complaint. Where the system takes no window icons - macOS's is its bundle's - there is none. */
static uint8_t icon_bmp[FIXTURE_BMP_BYTES];

static void test_the_window_icon_is_the_registered_bmp(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	static bool registered = false;
	if (!registered)
	{
		(void)fixture_bmp_with_alpha(icon_bmp);
		static sys_resource icon[1];
		icon[0].name = dd_string_cstr("platform-test-icon.bmp");
		icon[0].bytes = dd_view_u8_make(icon_bmp, sizeof icon_bmp);
		sys_resource_list list;
		list.p = icon;
		list.len = 1;
		registered = sys_resources_register(list) == DD_OK;
	}
	pf_native* native = pt_sdl_native_of(PT_MAIN);
	DD_EXPECT(t, !sdl_test_set_icon(native, "platform-test-no-such-icon.bmp"));
	DD_EXPECT(t, sdl_test_set_icon(native, "platform-test-icon.bmp") == (registered && sdl_os_window_icons()));
	close_main(t, &f);
}

/* ---- What the services hand SDL --------------------------------------------------------------------------------- */

typedef struct dialog_answer
{
	uint32_t heard;
	uint32_t count;
	uint32_t flags;
	uint32_t filter;
	char first[256];
} dialog_answer;

static uint32_t read_the_answer(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)window;
	(void)view;
	(void)reply;
	dialog_answer* a = (dialog_answer*)f->user;
	if (e->type == UI_EV_POSTED && e->in.posted.token == 5150)
	{
		const pf_paths_block* paths = pf_paths_check(e->in.posted.payload);
		++a->heard;
		if (paths != NULL)
		{
			a->count = (uint32_t)pf_paths_count(paths);
			a->flags = paths->flags;
			a->filter = paths->filter;
			const dd_string first = pf_paths_at(paths, 0);
			(void)snprintf(a->first, sizeof a->first, "%.*s", (int)first.len, (const char*)first.p);
		}
	}
	return UI_DEFAULT;
}

static bool answered(pt_fixture* f, void* ctx)
{
	(void)ctx;
	return ((const dialog_answer*)f->user)->heard != 0;
}

/* A dialog shown while a stand-in is in place of the desktop's is answered as the stand-in says - the paths chosen and
   their filter, or nothing and a cancel - posted to the view that asked, on the loop's thread; one the desktop will not
   show is refused. */
static void test_the_file_dialogs_answer_through_the_loop(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	dialog_answer answer;
	memset(&answer, 0, sizeof answer);
	f.user = &answer;
	f.on_event = read_the_answer;
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.flags = PF_DIALOG_MULTIPLE;
	dialog.window = PT_MAIN;
	dialog.view = &v->view;
	dialog.token = 5150;
	dialog.generation = v->view.generation;
	static const dd_string chosen[] = {DD_STR("/tmp/first.png"), DD_STR("/tmp/second.png")};
	sdl_test_dialog_stand_in(SDL_TEST_DIALOG_CHOSEN, dd_view_string_make(chosen, 2), 1);
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	DD_EXPECT(t, pt_pump_until(&f, answered, NULL, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 2, answer.count);
	DD_EXPECT_EQ_U64(t, 1, answer.filter);
	DD_EXPECT_EQ_U64(t, 0, answer.flags & PF_PATHS_CANCELLED);
	DD_EXPECT(t, strcmp(answer.first, "/tmp/first.png") == 0);
	memset(&answer, 0, sizeof answer);
	sdl_test_dialog_stand_in(SDL_TEST_DIALOG_CANCELLED, dd_view_string_make(NULL, 0), 0);
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	DD_EXPECT(t, pt_pump_until(&f, answered, NULL, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 0, answer.count);
	DD_EXPECT(t, (answer.flags & PF_PATHS_CANCELLED) != 0);
	sdl_test_dialog_stand_in(SDL_TEST_DIALOG_REFUSED, dd_view_string_make(NULL, 0), 0);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_file_dialog_show(&dialog));
	sdl_test_dialog_stand_in(SDL_TEST_DIALOG_NONE, dd_view_string_make(NULL, 0), 0);
	/* A dialog for no view is no dialog. */
	pf_file_dialog nobody = dialog;
	nobody.view = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_file_dialog_show(&nobody));
	close_main(t, &f);
}

/* An output's samples are queued into SDL's audio stream for it, as written, frame by whole frame. */
static void test_an_outputs_samples_are_queued_to_sdl(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	const dd_status status = pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &locked.alloc, &out);
	if (status == DD_UNSUPPORTED)
	{
		dd_test_skip(t, "SDL has no audio device here: its dummy driver is not in use");
		return;
	}
	if (!DD_EXPECT_OK(t, status))
	{
		return;
	}
	SDL_AudioStream* stream = sdl_test_audio_stream(&out);
	DD_EXPECT(t, stream != NULL);
	const pf_audio_format format = pf_audio_output_format(&out);
	const size_t frame = (format.sample_format == PF_SAMPLE_S16 ? 2u : 4u) * format.channels;
	static uint8_t samples[4800 * 8];
	const size_t want = frame * 480 <= sizeof samples ? frame * 480 : sizeof samples;
	memset(samples, 0, want);
	const size_t taken = pf_audio_output_write(&out, dd_view_u8_make(samples, want));
	DD_EXPECT(t, taken > 0 && taken % frame == 0);
	DD_EXPECT(t, stream != NULL && SDL_GetAudioStreamQueued(stream) > 0);
	pf_audio_output_close(&out);
	DD_EXPECT_EQ_U64(t, 0, out.native);
}

static void open_and_close_an_output(void* context)
{
	pt_locked* const locked = context;
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	(void)pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &locked->alloc, &out);
	pf_audio_output_close(&out);
}

/* A player opens its output on a thread of its own, which leaves nothing of SDL's behind when it ends: what it leaves is
   LeakSanitizer's to report. */
static void test_an_outputs_thread_leaves_nothing_behind(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	for (int i = 0; i < 3; ++i)
	{
		sys_thread thread;
		memset(&thread, 0, sizeof thread);
		if (!DD_EXPECT_OK(t, sys_thread_start(&thread, open_and_close_an_output, &locked, NULL)))
		{
			return;
		}
		sys_thread_join(&thread);
	}
}

/* SDL's word that a device has gone loses the output open on it, and no other. */
static void test_a_device_that_goes_loses_its_output(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	const dd_status status = pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &f.locked.alloc, &out);
	if (status == DD_UNSUPPORTED)
	{
		close_main(t, &f);
		dd_test_skip(t, "SDL has no audio device here: its dummy driver is not in use");
		return;
	}
	if (DD_EXPECT_OK(t, status))
	{
		const SDL_AudioDeviceID device = SDL_GetAudioStreamDevice(sdl_test_audio_stream(&out));
		SDL_Event event;
		SDL_zero(event);
		event.type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
		event.adevice.which = device + 1000;
		pt_sdl_deliver(&event);
		DD_EXPECT(t, !pf_audio_output_lost(&out));
		event.adevice.which = device;
		pt_sdl_deliver(&event);
		DD_EXPECT(t, pf_audio_output_lost(&out));
		pf_audio_output_close(&out);
	}
	close_main(t, &f);
}

/* ---- Displays and the loop's timer ------------------------------------------------------------------------------ */

/* A display whose desktop mode has a density, as macOS and Wayland give one, is that many times its points in pixels. */
static void test_a_displays_density_scales_it(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, 0))
	{
		return;
	}
	sdl_display before;
	sdl_display after;
	memset(&before, 0, sizeof before);
	memset(&after, 0, sizeof after);
	if (DD_EXPECT_EQ_U64(t, 1, sdl_displays_get((sdl_display_slice){&before, 1})))
	{
		/* The mode is SDL's own record of the display, which its headless drivers give a density of 1. */
		SDL_DisplayMode* mode = (SDL_DisplayMode*)(uintptr_t)SDL_GetDesktopDisplayMode(before.id);
		const float density = mode->pixel_density;
		mode->pixel_density = density * 2.0f;
		DD_EXPECT_EQ_U64(t, 1, sdl_displays_get((sdl_display_slice){&after, 1}));
		mode->pixel_density = density;
		DD_EXPECT(t, fabsf(after.pixel_scale - before.pixel_scale * 2.0f) < 0.001f);
		DD_EXPECT(t, fabsf(after.scale - before.scale * 2.0f) < 0.001f);
		DD_EXPECT_EQ_I64(t, (int64_t)(before.screen.right - before.screen.left) * 2,
		                 after.screen.right - after.screen.left);
	}
	close_main(t, &f);
}

static dd_status start_with_a_window(pt_fixture* f, const pf_start* start)
{
	(void)start;
	/* pt_open waits for a frame, which none comes for until the start has returned. */
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = size_of(200, 120);
	desc.min_size = desc.size;
	return pt_open_desc(f, PT_MAIN, &desc);
}

/* The first tick leaves the loop's timer as one that fired before its id was stored: named as armed, its time past, and
   no longer SDL's. The next tick comes only if the loop arms another. */
static uint32_t lose_the_timer(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)reply;
	if (e->type == UI_EV_OPENED)
	{
		(void)ui_view_timer(view, 9, 40);
	}
	if (e->type == UI_EV_TIMER && e->id == 9)
	{
		if (e->in.value >= 3)
		{
			pf_quit(7);
			return UI_DEFAULT;
		}
		if (sdl.timer != 0)
		{
			(void)SDL_RemoveTimer(sdl.timer);
		}
		sdl.timer = 0x7FFFFFFF;
		sdl.timer_deadline_ns = 1;
		sys_atomic_store_u32(&sdl_waker.active_timer, 0x7FFFFFFF);
	}
	return UI_DEFAULT;
}

/* Ends a run that has stopped waking, so that it is a failure and not a hang. */
static void end_a_stuck_run(void* ctx)
{
	if (sys_event_wait((sys_event*)ctx, 10000) != DD_OK)
	{
		pf_quit(1);
	}
}

static void test_a_timer_that_fired_early_is_armed_again(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.on_start = start_with_a_window;
	f.on_event = lose_the_timer;
	sys_event done;
	memset(&done, 0, sizeof done);
	if (!DD_EXPECT_OK(t, sys_event_init(&done, true, false, NULL)))
	{
		return;
	}
	sys_thread watchdog;
	memset(&watchdog, 0, sizeof watchdog);
	if (DD_EXPECT_OK(t, sys_thread_start(&watchdog, end_a_stuck_run, &done, NULL)))
	{
		const pf_config config = pt_config(&f);
		DD_EXPECT_EQ_I64(t, 7, pf_run(&config, &f.app));
		sys_event_set(&done);
		sys_thread_join(&watchdog);
	}
	sys_event_destroy(&done);
}

static const dd_test_case cases[] = {
	{"pointer", test_the_pointer_presses_a_button_and_holds_the_pointer},
	{"side_buttons", test_the_side_buttons_are_the_browser_keys},
	{"keyboard_lost", test_losing_the_keyboard_ends_the_press},
	{"pointer_polling", test_the_pointer_is_polled},
	{"keys_and_text", test_keys_and_text_reach_the_edit},
	{"key_names", test_keys_are_named_as_ui_names_them},
	{"menu_key", test_a_key_the_menu_takes_is_not_heard},
	{"composition", test_a_composition_reaches_the_edit},
	{"wheel", test_the_wheel_scrolls_by_notches},
	{"touch_and_pinch", test_two_fingers_and_a_pinch_are_the_wheel},
	{"drop", test_a_drop_reaches_the_window_that_takes_it},
	{"drop_refused", test_a_window_that_refuses_drops_hears_none},
	{"quit", test_a_request_to_quit_asks_each_window},
	{"stale_events", test_the_events_of_a_window_that_went_are_dropped},
	{"scale", test_a_scale_change_reaches_the_ui},
	{"caption_hit", test_the_caption_answers_sdls_hit_test},
	{"icon", test_the_window_icon_is_the_registered_bmp},
	{"dialogs", test_the_file_dialogs_answer_through_the_loop},
	{"audio_stream", test_an_outputs_samples_are_queued_to_sdl},
	{"audio_thread", test_an_outputs_thread_leaves_nothing_behind},
	{"audio_device_gone", test_a_device_that_goes_loses_its_output},
	{"display_density", test_a_displays_density_scales_it},
	{"timer_fired_early", test_a_timer_that_fired_early_is_armed_again},
};

const dd_test_suite pt_backend_suite = {"platform_sdl", cases, sizeof cases / sizeof cases[0]};

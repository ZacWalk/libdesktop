// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suite of the ui's wiring, through the test view: input reaches its controls as a person gives it; the
// keyboard, typed text and Enter reach the control that has it; the cursor and the input method's caret the ui asks for
// are what the window asks of the system; the wheel, drops, timers and the fixed step reach a canvas; the appearance
// reaches the theme; and what the platform fills the ui's host with - its faces, its clock, its times, its textures,
// its caption's hit test and buttons, its snapshot and the actions an assistive technology posts.

#include "platform_tests.h"

#include "libdesktop/text/date.h"
#include "pf_internal.h"

#include <math.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static bool open_main(dd_test* t, pt_fixture* f, const pf_config* config)
{
	pt_init(f, t);
	if (!DD_EXPECT_OK(t, pt_begin(f, config)))
	{
		return false;
	}
	if (!DD_EXPECT_OK(t, pt_open(f, PT_MAIN, PF_WINDOW_ACCEPTS_DROPS, size_of(480, 320))))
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

/* ---- Input ------------------------------------------------------------------------------------------------------ */

static void test_a_click_presses_the_button(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point at;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &at));
	(void)pt_move(PT_MAIN, at);
	DD_EXPECT_EQ_U64(t, PF_INPUT_HANDLED, pt_press(PT_MAIN, at, PF_BUTTON_LEFT) & PF_INPUT_HANDLED);
	(void)pt_release(PT_MAIN, at, PF_BUTTON_LEFT);
	const pt_heard* press = pt_last(&f, UI_EV_PRESS);
	if (DD_EXPECT(t, press != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_BUTTON, press->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_POINTER, press->via);
		DD_EXPECT_EQ_U64(t, PT_MAIN, press->window);
	}
	/* The pointer as the window last saw it. */
	pf_pointer pointer;
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_I64(t, at.x, pointer.at.x);
	DD_EXPECT_EQ_I64(t, at.y, pointer.at.y);
	DD_EXPECT_EQ_U64(t, 0, pointer.buttons);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_pointer(99, &pointer));
	/* A press elsewhere presses nothing. */
	pt_forget(&f);
	ld_point corner;
	corner.x = 2;
	corner.y = 2;
	pt_click_at(PT_MAIN, corner);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_PRESS));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_input(99, NULL, NULL));
	close_main(t, &f);
}

static void test_the_keyboard_reaches_the_focused_control(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	(void)pt_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_CHECK));
	(void)pt_key(PT_MAIN, PF_KEY_SPACE, true, 0);
	(void)pt_key(PT_MAIN, PF_KEY_SPACE, false, 0);
	const pt_heard* toggle = pt_last(&f, UI_EV_TOGGLE);
	if (DD_EXPECT(t, toggle != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_CHECK, toggle->id);
		DD_EXPECT_EQ_I64(t, 1, toggle->value);
		DD_EXPECT_EQ_U64(t, UI_VIA_KEY, toggle->via);
	}
	/* Tab moves the keyboard on, to the edit. */
	(void)pt_key(PT_MAIN, PF_KEY_TAB, true, 0);
	(void)pt_key(PT_MAIN, PF_KEY_TAB, false, 0);
	DD_EXPECT_EQ_U64(t, PT_ID_EDIT, v->view.focus);
	/* What the loop has seen of the keyboard. */
	(void)pt_key(PT_MAIN, 'Q', true, 0);
	DD_EXPECT(t, pf_key_down('Q'));
	(void)pt_key(PT_MAIN, 'Q', false, 0);
	DD_EXPECT(t, !pf_key_down('Q'));
	(void)pt_key(PT_MAIN, PF_KEY_SHIFT, true, PF_MOD_SHIFT);
	DD_EXPECT(t, pf_key_down(PF_KEY_SHIFT));
	/* The keyboard leaving the window lets go of every key. */
	(void)pt_focus(PT_MAIN, false);
	DD_EXPECT(t, !pf_key_down(PF_KEY_SHIFT));
	DD_EXPECT_EQ_U64(t, 0, pf_modifiers());
	close_main(t, &f);
}

static void test_typed_text_reaches_the_edit(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	(void)pt_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	(void)pt_text(PT_MAIN, "abc");
	(void)pt_text(PT_MAIN, "\xC3\xA9\xE6\x97\xA5");
	const pt_heard* change = pt_last(&f, UI_EV_CHANGE);
	if (DD_EXPECT(t, change != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_EDIT, change->id);
		DD_EXPECT_STR(t, "abc\xC3\xA9\xE6\x97\xA5", dd_string_cstr(change->text));
	}
	DD_EXPECT_STR(t, "abc\xC3\xA9\xE6\x97\xA5", dd_string_cstr(v->edit_text));
	(void)pt_key(PT_MAIN, PF_KEY_ENTER, true, 0);
	(void)pt_key(PT_MAIN, PF_KEY_ENTER, false, 0);
	const pt_heard* commit = pt_last(&f, UI_EV_COMMIT);
	if (DD_EXPECT(t, commit != NULL))
	{
		DD_EXPECT_STR(t, "abc\xC3\xA9\xE6\x97\xA5", dd_string_cstr(commit->text));
	}
	/* A composition shows in the edit and commits as text. */
	pf_input compose;
	memset(&compose, 0, sizeof compose);
	compose.kind = PF_IN_COMPOSE;
	compose.text = dd_string_cstr("\xE3\x81\x8B");
	compose.dx = 3;
	DD_EXPECT_EQ_U64(t, PF_INPUT_HANDLED, pt_input(PT_MAIN, &compose) & PF_INPUT_HANDLED);
	compose.text = dd_string_make(NULL, 0);
	compose.dx = 0;
	(void)pt_input(PT_MAIN, &compose);
	(void)pt_text(PT_MAIN, "\xE3\x81\x8B");
	DD_EXPECT(t, pt_holds(dd_string_cstr(v->edit_text), "\xE3\x81\x8B"));
	close_main(t, &f);
}

static void test_the_input_method_follows_the_edit(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pf_requests requests;
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, !requests.ime_active);
	(void)pt_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	pt_pump_for(&f, 20);
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, requests.ime_active);
	ld_point edit;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_EDIT, &edit));
	/* The caret is in the edit, in the window's pixels. */
	DD_EXPECT(t, requests.ime_caret.top <= edit.y && requests.ime_caret.bottom >= edit.y);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_BUTTON));
	pt_pump_for(&f, 20);
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, !requests.ime_active);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_requests(99, &requests));
	close_main(t, &f);
}

static void test_the_cursor_is_the_uis(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	ld_point canvas;
	ld_point label;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_LABEL, &label));
	static const uint32_t ui_cursors[] = {UI_CURSOR_TEXT,     UI_CURSOR_LINK,   UI_CURSOR_ZOOM_IN, UI_CURSOR_GRAB,
	                                      UI_CURSOR_GRABBING, UI_CURSOR_SIZE_H, UI_CURSOR_SIZE_V,  UI_CURSOR_WAIT,
	                                      UI_CURSOR_NO,       UI_CURSOR_NONE};
	static const uint32_t pf_cursors[] = {PF_CURSOR_TEXT,      PF_CURSOR_LINK,    PF_CURSOR_ZOOM,    PF_CURSOR_HAND_UP,
	                                      PF_CURSOR_HAND_DOWN, PF_CURSOR_SIZE_WE, PF_CURSOR_SIZE_NS, PF_CURSOR_WAIT,
	                                      PF_CURSOR_NO,        PF_CURSOR_NONE};
	v->canvas.wants |= UI_CANVAS_HOVER;
	for (size_t i = 0; i < sizeof ui_cursors / sizeof ui_cursors[0]; ++i)
	{
		v->canvas.cursor = ui_cursors[i];
		ui_update(&v->view, PT_ID_CANVAS);
		(void)pt_move(PT_MAIN, label);
		(void)pt_move(PT_MAIN, canvas);
		pt_pump_for(&f, 5);
		pf_requests requests;
		DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
		DD_EXPECT_EQ_U64(t, pf_cursors[i], requests.cursor);
	}
	(void)pt_move(PT_MAIN, label);
	pt_pump_for(&f, 5);
	pf_requests requests;
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT_EQ_U64(t, PF_CURSOR_NORMAL, requests.cursor);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_set_cursor(99, PF_CURSOR_ZOOM));
	close_main(t, &f);
}

static void test_the_wheel_reaches_a_canvas(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	(void)pt_move(PT_MAIN, canvas);
	for (uint32_t deferred = 0; deferred < 2; ++deferred)
	{
		pt_forget(&f);
		if (deferred != 0)
		{
			pf_busy_enter();
		}
		const uint32_t result = pt_wheel(PT_MAIN, canvas, 48);
		if (deferred != 0)
		{
			DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_POINTER));
			const pf_input move = {.kind = PF_IN_POINTER_MOVE, .at = canvas};
			for (uint32_t i = 1; i < PF_DEFERRED_CAP; ++i)
			{
				DD_EXPECT_OK(t, pf_window_input(PT_MAIN, &move, NULL));
			}
			DD_EXPECT_STATUS(t, DD_LIMIT, pf_window_input(PT_MAIN, &move, NULL));
			pf_busy_leave();
		}
		/* The fixture observes the wheel but does not handle it. */
		DD_EXPECT_EQ_U64(t, deferred != 0 ? PF_INPUT_DEFERRED : 0u, result);
		const pt_heard* wheel = NULL;
		for (uint32_t i = 0; i < f.heard_count; ++i)
		{
			if (f.heard[i].type == UI_EV_POINTER && f.heard[i].value == UI_IN_WHEEL)
			{
				wheel = &f.heard[i];
			}
		}
		if (DD_EXPECT(t, wheel != NULL))
		{
			pf_window_info info;
			DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
			DD_EXPECT_NEAR(t, -48.0 / info.scale, wheel->number, 0.001);
			DD_EXPECT_EQ_U64(t, PT_ID_CANVAS, wheel->id);
		}
	}
	close_main(t, &f);
}

static void test_a_drop_reaches_the_control_under_it(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	static const dd_string paths[] = {DD_STR("C:\\one.txt"), DD_STR("C:\\two.txt")};
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_DROP;
	e.at = canvas;
	e.paths_kind = PF_PATHS_FILES;
	e.effect = PF_DROP_COPY;
	e.items.p = paths;
	e.items.len = 2;
	/* The answer is the effect the drop did: a copy, where the view says nothing else, of the copy the source
	   allows. */
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, pf_core_event(pf_window_find(PT_MAIN), &e));
	pt_pump_for(&f, 10);
	const pt_heard* drop = pt_last(&f, UI_EV_DROP);
	if (DD_EXPECT(t, drop != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_CANVAS, drop->id);
		DD_EXPECT_EQ_I64(t, 2, drop->value);
		DD_EXPECT_STR(t, "C:\\one.txt", dd_string_cstr(drop->text));
		DD_EXPECT_NEAR(t, (double)PF_DROP_COPY, drop->number, 0.0);
	}
	/* Text dropped arrives as text. */
	static const dd_string words[] = {DD_STR("dropped words")};
	e.paths_kind = PF_PATHS_TEXT;
	e.items.p = words;
	e.items.len = 1;
	pt_forget(&f);
	(void)pf_core_event(pf_window_find(PT_MAIN), &e);
	pt_pump_for(&f, 10);
	drop = pt_last(&f, UI_EV_DROP);
	if (DD_EXPECT(t, drop != NULL))
	{
		DD_EXPECT_EQ_I64(t, 0, drop->value);
		DD_EXPECT_STR(t, "dropped words", dd_string_cstr(drop->text));
	}
	/* A window that takes no drops hears none, and did nothing. */
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(480, 320)));
	pt_forget(&f);
	e.items.p = paths;
	e.items.len = 2;
	e.paths_kind = PF_PATHS_FILES;
	DD_EXPECT_EQ_U64(t, 0, pf_core_event(pf_window_find(2), &e));
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_DROP));
	DD_EXPECT_OK(t, pf_window_close(2));
	close_main(t, &f);
}

/* What the view says a drop may do: a copy or a move. */
static uint32_t take_moves(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)view;
	if (e->type == UI_Q_DROP)
	{
		ui_reply_effect(reply, UI_EFFECT_COPY | UI_EFFECT_MOVE);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static uint32_t drag(uint64_t key, uint32_t phase, ld_point at, uint32_t allowed, uint16_t mods)
{
	static const dd_string paths[] = {DD_STR("C:\\dragged.txt")};
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_DRAG;
	e.value = phase;
	e.at = at;
	e.paths_kind = PF_PATHS_FILES;
	e.items.p = paths;
	e.items.len = phase == PF_DRAG_ENTER ? 1u : 0u;
	e.effect = allowed;
	e.input.mods = mods;
	return pf_core_event(pf_window_find(key), &e);
}

/* A drag from outside, as it comes over the window, moves and goes: the answer is what a drop where it is would do -
   what the view under it says, of what the source allows and the keys ask for - and nothing where nothing would take
   it. */
static void test_a_drag_over_the_window_is_answered_by_its_ui(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point canvas;
	ld_point label;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_LABEL, &label));
	const uint32_t both = PF_DROP_COPY | PF_DROP_MOVE;
	/* A view that says nothing takes a copy, or what the keys ask for where the source allows it: Shift a move. */
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_ENTER, canvas, both, 0));
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, drag(PT_MAIN, PF_DRAG_OVER, canvas, both, PF_MOD_SHIFT));
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_OVER, canvas, both, PF_MOD_CTRL));
	/* Over what takes no drop, nothing. */
	DD_EXPECT_EQ_U64(t, 0, drag(PT_MAIN, PF_DRAG_OVER, label, both, 0));
	DD_EXPECT_EQ_U64(t, 0, drag(PT_MAIN, PF_DRAG_LEAVE, label, both, 0));
	/* A view that takes copies and moves: Shift moves; Ctrl and Shift ask for a link the source does not allow, so the
	   view's first, a copy; a source that allows only a move moves. */
	f.on_event = take_moves;
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_ENTER, canvas, both, 0));
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, drag(PT_MAIN, PF_DRAG_OVER, canvas, both, PF_MOD_SHIFT));
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_OVER, canvas, both, PF_MOD_SHIFT | PF_MOD_CTRL));
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, drag(PT_MAIN, PF_DRAG_OVER, canvas, PF_DROP_MOVE, 0));
	/* A source that allows only a link, which the view does not take: nothing. */
	DD_EXPECT_EQ_U64(t, 0, drag(PT_MAIN, PF_DRAG_OVER, canvas, PF_DROP_LINK, 0));
	/* A source that says nothing allows all three: Ctrl and Shift ask for a link, which the view does not take -
	   nothing - and Shift a move. */
	DD_EXPECT_EQ_U64(t, 0, drag(PT_MAIN, PF_DRAG_OVER, canvas, 0, PF_MOD_SHIFT | PF_MOD_CTRL));
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, drag(PT_MAIN, PF_DRAG_OVER, canvas, 0, PF_MOD_SHIFT));
	/* The drop that ends it did what the keys asked for, and the view heard it with the effects it was offered. */
	static const dd_string paths[] = {DD_STR("C:\\dragged.txt")};
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_DROP;
	e.at = canvas;
	e.paths_kind = PF_PATHS_FILES;
	e.items.p = paths;
	e.items.len = 1;
	e.effect = both;
	e.input.mods = PF_MOD_SHIFT;
	pt_forget(&f);
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, pf_core_event(pf_window_find(PT_MAIN), &e));
	DD_EXPECT_EQ_U64(t, 1, pt_count_id(&f, UI_EV_DROP, PT_ID_CANVAS));
	const pt_heard* drop = pt_last(&f, UI_EV_DROP);
	if (DD_EXPECT(t, drop != NULL))
	{
		DD_EXPECT_NEAR(t, (double)PF_DROP_MOVE, drop->number, 0.0);
	}
	/* A window that takes no drops answers nothing. */
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(480, 320)));
	DD_EXPECT_EQ_U64(t, 0, drag(2, PF_DRAG_ENTER, canvas, both, 0));
	DD_EXPECT_OK(t, pf_window_close(2));
	close_main(t, &f);
}

/* What the view says a drop did as it lands: a move, though the drag over it agreed a copy. */
static uint32_t moves_as_it_lands(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)view;
	if (e->type == UI_EV_DROP)
	{
		ui_reply_effect(reply, UI_EFFECT_MOVE);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

/* The source is told what the drop did as the window's ui keeps it once the drop has been heard: the view's answer to
   the drop, where it gives one the source allows, over what the drag agreed as it came; nothing for one the source does
   not. */
static void test_the_source_is_told_what_the_drop_did(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	const uint32_t both = PF_DROP_COPY | PF_DROP_MOVE;
	f.on_event = moves_as_it_lands;
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_ENTER, canvas, both, 0));
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_OVER, canvas, both, 0));
	static const dd_string paths[] = {DD_STR("C:\\dragged.txt")};
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_DROP;
	e.at = canvas;
	e.paths_kind = PF_PATHS_FILES;
	e.items.p = paths;
	e.items.len = 1;
	e.effect = both;
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, pf_core_event(pf_window_find(PT_MAIN), &e));
	/* A source that allows only a copy cannot be told of a move: the drop did nothing it allows. */
	DD_EXPECT_EQ_U64(t, PF_DROP_COPY, drag(PT_MAIN, PF_DRAG_ENTER, canvas, PF_DROP_COPY, 0));
	e.effect = PF_DROP_COPY;
	DD_EXPECT_EQ_U64(t, 0, pf_core_event(pf_window_find(PT_MAIN), &e));
	DD_EXPECT_EQ_U64(t, 2, pt_count_id(&f, UI_EV_DROP, PT_ID_CANVAS));
	close_main(t, &f);
}

/* A press the system takes from the window ends unperformed. */
static void test_a_press_the_system_takes_is_not_performed(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	ld_point at;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &at));
	(void)pt_move(PT_MAIN, at);
	(void)pt_press(PT_MAIN, at, PF_BUTTON_LEFT);
	/* A press holds the pointer, as the system's controls do. */
	pf_requests requests;
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, requests.capture);
	pf_input lost;
	memset(&lost, 0, sizeof lost);
	lost.kind = PF_IN_CAPTURE_LOST;
	(void)pt_input(PT_MAIN, &lost);
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, !requests.capture);
	(void)pt_release(PT_MAIN, at, PF_BUTTON_LEFT);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_PRESS));
	/* The next press asks again, and its release lets go. */
	(void)pt_press(PT_MAIN, at, PF_BUTTON_LEFT);
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, requests.capture);
	(void)pt_release(PT_MAIN, at, PF_BUTTON_LEFT);
	DD_EXPECT_OK(t, pf_window_requests(PT_MAIN, &requests));
	DD_EXPECT(t, !requests.capture);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_PRESS));
	close_main(t, &f);
}

/* ---- Time ------------------------------------------------------------------------------------------------------- */

static uint32_t start_a_timer(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)reply;
	if (e->type == UI_EV_TIMER && e->in.value >= 5)
	{
		(void)ui_view_timer(view, e->id, 0);
	}
	return UI_DEFAULT;
}

static bool timers_reach(pt_fixture* f, void* ctx)
{
	return pt_count(f, UI_EV_TIMER) >= *(const uint32_t*)ctx;
}

static void test_a_views_timer_is_the_windows(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	f.on_event = start_a_timer;
	pt_view* v = pt_view_of(&f, PT_MAIN);
	const uint64_t start = sys_monotonic_ns();
	DD_EXPECT_OK(t, ui_view_timer(&v->view, 11, 20));
	uint32_t five = 5;
	DD_EXPECT(t, pt_pump_until(&f, timers_reach, &five, PT_PATIENCE_MS));
	const uint64_t ms = (sys_monotonic_ns() - start) / 1000000u;
	DD_EXPECT(t, ms >= 90);
	const pt_heard* last = pt_last(&f, UI_EV_TIMER);
	if (DD_EXPECT(t, last != NULL))
	{
		DD_EXPECT_EQ_U64(t, 11, last->id);
		DD_EXPECT_EQ_I64(t, 5, last->value);
	}
	/* Stopped by its fifth, it fires no more. */
	pt_pump_for(&f, 80);
	DD_EXPECT_EQ_U64(t, 5, pt_count(&f, UI_EV_TIMER));
	close_main(t, &f);
}

static void test_a_views_timer_runs_while_the_window_is_hidden(dd_test* t)
{
	pt_fixture f;
	uint32_t three = 3;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	f.on_event = start_a_timer;
	pt_view* v = pt_view_of(&f, PT_MAIN);
	DD_EXPECT_OK(t, ui_view_timer(&v->view, 11, 20));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MINIMISE));
	const uint64_t frames = pt_frames(PT_MAIN);
	DD_EXPECT(t, pt_pump_until(&f, timers_reach, &three, PT_PATIENCE_MS));
	pf_window_info hidden;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &hidden));
	DD_EXPECT(t, hidden.minimised);
	DD_EXPECT_EQ_U64(t, frames, pt_frames(PT_MAIN));
	DD_EXPECT_OK(t, ui_view_timer(&v->view, 11, 0));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_RESTORE));
	ui_update(&v->view, PT_ID_CANVAS);
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	close_main(t, &f);
}

static void test_the_step_reaches_a_canvas(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.steps_per_second = 50;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 240)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	v->canvas.wants |= UI_CANVAS_STEP;
	ui_update(&v->view, PT_ID_CANVAS);
	pt_forget(&f);
	const uint32_t paints = f.paints;
	pt_pump_for(&f, 200);
	const uint32_t steps = pt_count(&f, UI_EV_STEP);
	DD_EXPECT(t, steps >= 3);
	/* Each step is the application's first, then the canvas's, which draws it again. */
	DD_EXPECT(t, f.steps >= steps);
	DD_EXPECT(t, f.paints > paints);
	const pt_heard* last = pt_last(&f, UI_EV_STEP);
	if (DD_EXPECT(t, last != NULL))
	{
		DD_EXPECT(t, last->value >= 3);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The appearance --------------------------------------------------------------------------------------------- */

static void test_the_appearance_reaches_the_theme(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = PF_SYS_APPEARANCE_CHANGED;
	(void)pf_core_event(NULL, &e);
	pt_pump_for(&f, 20);
	DD_EXPECT(t, pt_count(&f, UI_EV_THEME) >= 1);
	/* And the window draws again in it. */
	const uint64_t frames = pt_frames(PT_MAIN);
	(void)pf_core_event(NULL, &e);
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	close_main(t, &f);
}

/* An application's tables that name a theme keep it, whatever the system's appearance. */
static void test_the_tables_theme_is_kept(dd_test* t)
{
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	theme.ground = 0xFF204060u;
	ui_app_def tables;
	memset(&tables, 0, sizeof tables);
	tables.name = dd_string_cstr("Themed");
	tables.theme = &theme;
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.ui = &tables;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_forget(&f);
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = PF_SYS_APPEARANCE_CHANGED;
	(void)pf_core_event(NULL, &e);
	pt_pump_for(&f, 20);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_THEME));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- What the host gives the ui --------------------------------------------------------------------------------- */

static void test_the_host_makes_every_face(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pf_window* w = pf_window_find(PT_MAIN);
	const ui_host* host = &w->host;
	DD_EXPECT(t, host->text != NULL);
	int32_t heights[UI_FACE_COUNT];
	for (uint32_t face = 0; face < UI_FACE_COUNT; ++face)
	{
		draw_font font = 0;
		heights[face] = 0;
		if (DD_EXPECT_OK(t, host->font(host->ctx, face, 1.0f, 100, &font)))
		{
			draw_font_info info;
			DD_EXPECT_OK(t, draw_font_metrics(host->text, font, &info));
			heights[face] = info.height;
			DD_EXPECT(t, info.height > 0);
		}
	}
	draw_font none = 0;
	DD_EXPECT(t, host->font(host->ctx, UI_FACE_COUNT, 1.0f, 100, &none) != DD_OK);
	DD_EXPECT(t, heights[UI_FACE_HEADING_1] > heights[UI_FACE_HEADING_2]);
	DD_EXPECT(t, heights[UI_FACE_HEADING_2] > heights[UI_FACE_HEADING_3]);
	DD_EXPECT(t, heights[UI_FACE_MEGA] > heights[UI_FACE_BODY]);
	DD_EXPECT(t, heights[UI_FACE_SMALL] <= heights[UI_FACE_BODY]);
	/* A zoom of 200 makes the face twice the size, and a scale of 2 as much. */
	draw_font zoomed = 0;
	draw_font scaled = 0;
	draw_font_info zi;
	draw_font_info si;
	DD_EXPECT_OK(t, host->font(host->ctx, UI_FACE_BODY, 1.0f, 200, &zoomed));
	DD_EXPECT_OK(t, host->font(host->ctx, UI_FACE_BODY, 2.0f, 100, &scaled));
	DD_EXPECT_OK(t, draw_font_metrics(host->text, zoomed, &zi));
	DD_EXPECT_OK(t, draw_font_metrics(host->text, scaled, &si));
	const double ratio = (double)zi.height / (double)(heights[UI_FACE_BODY] > 0 ? heights[UI_FACE_BODY] : 1);
	DD_EXPECT(t, ratio >= 1.7 && ratio <= 2.3);
	DD_EXPECT_EQ_I64(t, zi.height, si.height);
	close_main(t, &f);
}

static void test_the_host_tells_the_time(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	const ui_host* host = &pf_window_find(PT_MAIN)->host;
	const double a = host->now(host->ctx);
	sys_sleep_ms(20);
	const double b = host->now(host->ctx);
	DD_EXPECT(t, b - a >= 0.015);
	/* 2024-06-15 12:00 UTC, in the user's own words: some text, which holds the year. */
	const int64_t midday = 1718452800;
	uint8_t storage[128];
	size_t len = 0;
	DD_EXPECT_OK(t,
	             host->format_time(host->ctx, midday, UI_TIME_DATE, dd_slice_u8_make(storage, sizeof storage), &len));
	DD_EXPECT(t, len > 0 && len <= sizeof storage);
	DD_EXPECT(t, pt_holds(dd_string_make(storage, len), "24"));
	DD_EXPECT_OK(t, host->format_time(host->ctx, midday, UI_TIME_DATE_TIME, dd_slice_u8_make(storage, sizeof storage),
	                                  &len));
	const size_t whole = len;
	DD_EXPECT(t, whole > 0);
	/* Storage too small says what it needs. */
	uint8_t tiny[2];
	size_t needed = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 host->format_time(host->ctx, midday, UI_TIME_DATE_TIME, dd_slice_u8_make(tiny, sizeof tiny),
	                                   &needed));
	DD_EXPECT_EQ_U64(t, whole, needed);
	/* A time a moment ago is relative: five minutes before now, in seconds since 1970 as format_time takes them. sys's
	   instants are 100-nanosecond intervals since 1601. */
	const int64_t now_1970 = sys_utc_now() / 10000000 - INT64_C(11644473600);
	DD_EXPECT_OK(t, host->format_time(host->ctx, now_1970 - 300, UI_TIME_RELATIVE,
	                                  dd_slice_u8_make(storage, sizeof storage), &len));
	DD_EXPECT(t, len > 0);
	DD_EXPECT(t, pt_holds(dd_string_make(storage, len), "minutes ago"));
	close_main(t, &f);
}

static void test_a_calendar_day_does_not_shift(dd_test* t)
{
	const int64_t midnight = (int64_t)txt_date_from_day((txt_day){.year = 2024, .month = 6, .day = 15}).intervals;
	const int64_t next = midnight + (int64_t)TXT_DATE_INTERVALS_PER_DAY;
	uint8_t first[128];
	uint8_t last[128];
	size_t first_len = 0;
	size_t last_len = 0;
	if (!DD_EXPECT_OK(t, pf_format_calendar_day(midnight, dd_slice_of(first, sizeof first), &first_len)) ||
	    !DD_EXPECT_OK(t, pf_format_calendar_day(next - 1, dd_slice_of(last, sizeof last), &last_len)))
	{
		return;
	}
	DD_EXPECT(t, first_len > 0);
	DD_EXPECT(t, dd_string_eq(dd_string_make(first, first_len), dd_string_make(last, last_len)));
	DD_EXPECT_OK(t, pf_format_calendar_day(next, dd_slice_of(last, sizeof last), &last_len));
	DD_EXPECT(t, !dd_string_eq(dd_string_make(first, first_len), dd_string_make(last, last_len)));
}

static void test_the_host_keeps_textures(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pf_window* w = pf_window_find(PT_MAIN);
	const ui_host* host = &w->host;
	uint32_t pixels[16];
	for (size_t i = 0; i < 16; ++i)
	{
		pixels[i] = 0xFF0000FFu;
	}
	dd_image_view image;
	memset(&image, 0, sizeof image);
	image.pixels = (const uint8_t*)pixels;
	image.stride = 16;
	image.width = 4;
	image.height = 4;
	image.format = DD_PIXEL_BGRA8;
	draw_texture_ref ref;
	memset(&ref, 0, sizeof ref);
	DD_EXPECT_OK(t, host->texture_put(host->ctx, w->ui, 77, &image, &ref));
	DD_EXPECT(t, ref.generation != 0);
	/* The same key again replaces the pixels. */
	draw_texture_ref again;
	memset(&again, 0, sizeof again);
	DD_EXPECT_OK(t, host->texture_put(host->ctx, w->ui, 77, &image, &again));
	DD_EXPECT_EQ_U64(t, ref.index, again.index);
	host->texture_drop(host->ctx, w->ui, 77);
	host->texture_drop(host->ctx, w->ui, 78);
	/* What a window leaves in the table goes with it. */
	DD_EXPECT_OK(t, host->texture_put(host->ctx, w->ui, 79, &image, &ref));
	close_main(t, &f);
}

/* ---- The drawn caption ------------------------------------------------------------------------------------------ */

static void test_the_drawn_caption_is_the_uis(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	ld_point title;
	ld_point maximise;
	ld_point close;
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_TITLE, &title));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_CLOSE, &close));
	DD_EXPECT_EQ_U64(t, PF_HIT_CAPTION, pf_window_hit(PT_MAIN, title));
	DD_EXPECT_EQ_U64(t, PF_HIT_MAXIMISE, pf_window_hit(PT_MAIN, maximise));
	DD_EXPECT_EQ_U64(t, PF_HIT_CLIENT, pf_window_hit(PT_MAIN, close));
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	ld_point body;
	body.x = info.size.width / 2;
	body.y = info.size.height - 40;
	DD_EXPECT_EQ_U64(t, PF_HIT_CLIENT, pf_window_hit(PT_MAIN, body));
	const ld_point bottom = {body.x, (int32_t)((double)info.size.height - 6.0 * info.scale + 0.5)};
	const ld_point above_bottom = {body.x, bottom.y - 1};
	const ld_point bottom_corner = {(int32_t)(20.0 * info.scale), bottom.y};
	DD_EXPECT_EQ_U64(t, PF_HIT_RESIZE_BOTTOM, pf_window_hit(PT_MAIN, bottom));
	DD_EXPECT_EQ_U64(t, PF_HIT_CLIENT, pf_window_hit(PT_MAIN, above_bottom));
	DD_EXPECT_EQ_U64(t, PF_HIT_RESIZE_BOTTOM_LEFT, pf_window_hit(PT_MAIN, bottom_corner));
	/* Its maximise button maximises the window, as the system's would, and again restores it. */
	pt_click_at(PT_MAIN, maximise);
	pt_pump_for(&f, 40);
	pf_window_info now;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &now));
	DD_EXPECT(t, now.maximised);
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	pt_click_at(PT_MAIN, maximise);
	pt_pump_for(&f, 40);
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &now));
	DD_EXPECT(t, !now.maximised);
	/* Its close button asks the window to close, which nothing refuses. */
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_CLOSE, &close));
	pt_click_at(PT_MAIN, close);
	pt_pump_for(&f, 40);
	DD_EXPECT(t, !pf_window_exists(PT_MAIN));
	(void)pt_end(&f);
}
/* ---- Accessibility ---------------------------------------------------------------------------------------------- */

static const ui_snapshot_node* node_named(const ui_snapshot* s, uint32_t role, const char* name)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].role == role && pt_is(ui_snapshot_string(s, nodes.p[i].name), name))
		{
			return &nodes.p[i];
		}
	}
	return NULL;
}

static void test_the_snapshot_is_the_uis(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pf_window* w = pf_window_find(PT_MAIN);
	const ui_snapshot* s = NULL;
	DD_EXPECT_OK(t, pf_ui_snapshot(w, &s));
	if (DD_EXPECT(t, s != NULL))
	{
		const ui_snapshot_node* button = node_named(s, UI_ROLE_BUTTON, "Press");
		const ui_snapshot_node* check = node_named(s, UI_ROLE_CHECK_BOX, "Check");
		DD_EXPECT(t, button != NULL);
		DD_EXPECT(t, check != NULL);
		if (button != NULL)
		{
			ld_point at;
			DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &at));
			DD_EXPECT(t, at.x >= button->x && at.x < button->x + button->width);
			DD_EXPECT(t, at.y >= button->y && at.y < button->y + button->height);
			DD_EXPECT_EQ_U64(t, PT_ID_BUTTON, button->id);
		}
		dd_block_free(&s->block, pf_core_alloc());
	}
	close_main(t, &f);
}

static void test_an_assistive_technologys_actions_arrive(dd_test* t)
{
	pt_fixture f;
	if (!open_main(t, &f, NULL))
	{
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	ui_action press;
	memset(&press, 0, sizeof press);
	press.kind = UI_DO_PRESS;
	press.view = v->view.index;
	press.id = PT_ID_BUTTON;
	DD_EXPECT_OK(t, pf_access_post(PT_MAIN, &press));
	ui_action toggle = press;
	toggle.kind = UI_DO_TOGGLE;
	toggle.id = PT_ID_CHECK;
	toggle.number = -1.0;
	DD_EXPECT_OK(t, pf_access_post(PT_MAIN, &toggle));
	ui_action focus = press;
	focus.kind = UI_DO_FOCUS;
	focus.id = PT_ID_EDIT;
	DD_EXPECT_OK(t, pf_access_post(PT_MAIN, &focus));
	ui_action text = press;
	text.kind = UI_DO_SET_TEXT;
	text.id = PT_ID_EDIT;
	text.text = dd_string_cstr("set by a reader");
	DD_EXPECT_OK(t, pf_access_post(PT_MAIN, &text));
	pt_pump_for(&f, 20);
	const pt_heard* pressed = pt_last(&f, UI_EV_PRESS);
	if (DD_EXPECT(t, pressed != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_BUTTON, pressed->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_ACCESS, pressed->via);
	}
	const pt_heard* toggled = pt_last(&f, UI_EV_TOGGLE);
	if (DD_EXPECT(t, toggled != NULL))
	{
		DD_EXPECT_EQ_I64(t, 1, toggled->value);
	}
	DD_EXPECT_EQ_U64(t, PT_ID_EDIT, v->view.focus);
	DD_EXPECT_STR(t, "set by a reader", dd_string_cstr(v->edit_text));
	/* A node that is gone does nothing; what is no action, or no window, is refused. */
	ui_action stale = press;
	stale.id = 0x7FFF0001u;
	DD_EXPECT_OK(t, pf_access_post(PT_MAIN, &stale));
	ui_action nothing = press;
	nothing.kind = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_access_post(PT_MAIN, &nothing));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_access_post(PF_NO_WINDOW, &press));
	pt_pump_for(&f, 10);
	close_main(t, &f);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_access_post(PT_MAIN, &press));
}

static const dd_test_case cases[] = {
	{"click_presses", test_a_click_presses_the_button},
	{"keyboard_focus", test_the_keyboard_reaches_the_focused_control},
	{"typed_text", test_typed_text_reaches_the_edit},
	{"input_method", test_the_input_method_follows_the_edit},
	{"cursor", test_the_cursor_is_the_uis},
	{"wheel", test_the_wheel_reaches_a_canvas},
	{"drop", test_a_drop_reaches_the_control_under_it},
	{"drag_over", test_a_drag_over_the_window_is_answered_by_its_ui},
	{"drop_effect_told", test_the_source_is_told_what_the_drop_did},
	{"capture_lost", test_a_press_the_system_takes_is_not_performed},
	{"view_timer", test_a_views_timer_is_the_windows},
	{"hidden_view_timer", test_a_views_timer_runs_while_the_window_is_hidden},
	{"step", test_the_step_reaches_a_canvas},
	{"appearance", test_the_appearance_reaches_the_theme},
	{"tables_theme", test_the_tables_theme_is_kept},
	{"host_faces", test_the_host_makes_every_face},
	{"host_time", test_the_host_tells_the_time},
	{"calendar_day", test_a_calendar_day_does_not_shift},
	{"host_textures", test_the_host_keeps_textures},
	{"drawn_caption", test_the_drawn_caption_is_the_uis},
	{"snapshot", test_the_snapshot_is_the_uis},
	{"access_actions", test_an_assistive_technologys_actions_arrive},
};

const dd_test_suite pt_ui_suite = {"platform_ui", cases, sizeof cases / sizeof cases[0]};

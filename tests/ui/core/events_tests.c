// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the events suite - a reply's bounded writers, the callback rules (a view whose callback runs is not asked,
// what is told waits and its text is kept whole, life events are never dropped, a closed view's block is not touched,
// a close and a blur's commit wait to be asked), timers that follow a view to another window, events posted from
// phases that may not call a view, and focus heard - and the commands suite: keys and chords, disabled commands, a
// button's command, a context menu worked by keys, the next view, ui's own commands run by the focused control, a
// command run while a callback runs, and popups that close leaving nothing behind.

#include "core_tests.h"

enum
{
	ID_BUTTON = 1,
	ID_EDIT = 2,
	CMD_SAVE = 1,
	CMD_OPEN = 2,
	CMD_QUIT = 3,
	MENU_FILE = 10
};

static const ui_def plain_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_BUTTON,
     .id = ID_BUTTON,
     .text = DD_STR("Save"),
     .command = CMD_SAVE,
     .state = offsetof(core_view, button)},
	{.kind = UI_EDIT,
     .id = ID_EDIT,
     .width = 200,
     .state = offsetof(core_view, edit),
     .buffer = offsetof(core_view, edit_text),
     .capacity = sizeof(((core_view*)0)->edit_text),
     .extra = offsetof(core_view, edit_undo),
     .extra_capacity = sizeof(((core_view*)0)->edit_undo)},
};

static const ui_def press_def[] = {
	{.kind = UI_COLUMN, .children = 1, .pad = 8, .state = offsetof(core_view, root)},
	{.kind = UI_BUTTON, .id = ID_BUTTON, .text = DD_STR("Close"), .state = offsetof(core_view, button)},
};

static const ui_command commands[] = {
	{.id = CMD_SAVE, .text = DD_STR("&Save"), .name = DD_STR("save"), .keys = {UI_MOD_CTRL | 'S'}},
	{.id = CMD_OPEN,
     .text = DD_STR("&Open"),
     .name = DD_STR("open"),
     .keys = {UI_MOD_CTRL | 'O'},
     .chord = UI_MOD_CTRL | 'K'},
	{.id = CMD_QUIT, .text = DD_STR("&Quit"), .name = DD_STR("quit")},
};

static const ui_menu_entry file_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_SAVE},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = CMD_QUIT},
};

static const ui_menu menus[] = {
	{.id = MENU_FILE, .text = DD_STR("&File"), .entries = file_entries, .entry_count = 3},
};

static void tables_init(ui_app_def* tables, uint8_t* states)
{
	memset(tables, 0, sizeof *tables);
	memset(states, 0, 3);
	tables->name = dd_string_cstr("core test");
	tables->commands = commands;
	tables->command_count = 3;
	tables->command_states = states;
	tables->menus = menus;
	tables->menu_count = 1;
}

/* ---- Events --------------------------------------------------------------------------------------------------- */

static void test_reply_limits(dd_test* t)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 200, 100);
	ui_reply* r;
	ui_choice choice;
	uint8_t* big;
	size_t room;
	uint32_t i;
	dd_status last = DD_OK;
	if (fx == NULL)
	{
		return;
	}
	r = ui_core_reply(fx->window.w, (uint16_t)UI_Q_TOOLTIP);
	room = ui_reply_room(r);
	big = (uint8_t*)dd_alloc(t->alloc, room + 64);
	if (!DD_EXPECT(t, big != NULL))
	{
		ui_test_end(fx);
		return;
	}
	/* Two-byte characters all the way, so the cut must fall between them. */
	for (i = 0; i + 1 < room + 64; i += 2)
	{
		big[i] = 0xC3;
		big[i + 1] = 0xA9;
	}
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, ui_reply_text(r, dd_string_make(big, (room + 64) & ~(size_t)1)));
	DD_EXPECT(t, ui_answer_text(r).len <= room && ui_answer_text(r).len % 2 == 0);
	dd_free(t->alloc, big, room + 64);
	r = ui_core_reply(fx->window.w, (uint16_t)UI_Q_MENU);
	memset(&choice, 0, sizeof choice);
	choice.text = dd_string_cstr("row");
	for (i = 0; i < 100000 && last == DD_OK; ++i)
	{
		last = ui_reply_choice(r, &choice);
	}
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, last);
	DD_EXPECT(t, ui_answer_choices(r) > 0);
	DD_EXPECT(t, dd_string_eq(ui_answer_choice(r, 0).text, dd_string_cstr("row")));
	ui_test_end(fx);
}

static void test_callback_rules(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	ui_window* w;
	ui_event e;
	char text[16] = "typed";
	core_view_init(&v, ui_def_list_make(plain_def, 3), "rules");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	ui_test_recorder_clear(&fx->heard);
	/* While its own callback runs, a view is not asked; what is told waits, its text kept. */
	w->call_depth = 1;
	v.view.depth = 1;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_Q_TOOLTIP;
	DD_EXPECT_EQ_U64(t, UI_DEFAULT, ui_core_call(w, &v.view, &e, ui_core_reply(w, e.type)));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_Q_TOOLTIP));
	/* While another's runs, it is asked. */
	v.view.depth = 0;
	(void)ui_core_call(w, &v.view, &e, ui_core_reply(w, e.type));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_Q_TOOLTIP));
	ui_test_recorder_clear(&fx->heard);
	e.type = (uint16_t)UI_EV_CHANGE;
	e.id = ID_EDIT;
	e.in.text = dd_string_cstr(text);
	DD_EXPECT_EQ_U64(t, UI_DEFAULT, ui_core_call(w, &v.view, &e, NULL));
	DD_EXPECT_EQ_U64(t, 0, fx->heard.count);
	memcpy(text, "XXXXX", 5);
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_Q_TOOLTIP));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CHANGE));
	if (ui_test_last(&fx->heard, UI_EV_CHANGE) != NULL)
	{
		DD_EXPECT(t, dd_string_eq(ui_test_last(&fx->heard, UI_EV_CHANGE)->text, dd_string_cstr("typed")));
	}
	ui_test_end(fx);
}

static void test_posts_coalesce(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	ui_window* w;
	ui_ctx c;
	ui_event e;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "posted");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	ui_test_recorder_clear(&fx->heard);
	ui_core_begin(w);
	ui_core_ctx(w, &v.view, 1, ui_core_block(&v.view), 0, &c);
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_TOGGLE;
	e.in.value = 1;
	ui_ctx_post(&c, &e);
	e.in.value = 2;
	ui_ctx_post(&c, &e);
	DD_EXPECT_EQ_U64(t, 0, fx->heard.count);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	if (ui_test_last(&fx->heard, UI_EV_TOGGLE) != NULL)
	{
		DD_EXPECT_EQ_U64(t, ID_BUTTON, ui_test_last(&fx->heard, UI_EV_TOGGLE)->id);
		DD_EXPECT_EQ_I64(t, 2, ui_test_last(&fx->heard, UI_EV_TOGGLE)->value);
	}
	ui_test_end(fx);
}

static void test_focus_heard(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "focus");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_focus(&v.view, ID_EDIT));
	h = ui_test_last(&fx->heard, UI_EV_FOCUS);
	DD_EXPECT(t, h != NULL && h->id == ID_EDIT && h->value == 1);
	DD_EXPECT(t, (v.edit.control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &v.view);
	DD_EXPECT(t, ui_focus(&v.view, ID_BUTTON));
	DD_EXPECT(t, (v.edit.control.live & UI_FOCUSED) == 0);
	DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) != 0);
	ui_show(&v.view, ID_EDIT, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, !ui_focus(&v.view, ID_EDIT));
	ui_test_end(fx);
}

/* Closes its own view as it hears a press, and as it hears it closed gives its block back: nothing of ui's may touch it
   after. */
static uint32_t poison_on_close(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	uint32_t* closed = (uint32_t*)app;
	(void)reply;
	if (e->type == (uint16_t)UI_EV_PRESS)
	{
		ui_view_close(view);
	}
	if (e->type == (uint16_t)UI_EV_CLOSED)
	{
		*closed += 1;
		memset(view, 0xA5, sizeof(core_view));
	}
	return UI_DEFAULT;
}

static bool all_bytes(const void* p, size_t n, uint8_t b)
{
	const uint8_t* at = (const uint8_t*)p;
	size_t i;
	for (i = 0; i < n; ++i)
	{
		if (at[i] != b)
		{
			return false;
		}
	}
	return true;
}

static void test_closed_block_untouched(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	uint32_t closed = 0;
	fx = core_begin(t, NULL, NULL, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_window_set_slots(fx->window.w, core_one_slot());
	/* Closed from outside any callback. */
	core_view_init(&v, ui_def_list_make(plain_def, 3), "closed");
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, poison_on_close, &closed));
	(void)ui_test_frame(&fx->window);
	ui_view_close(&v.view);
	DD_EXPECT_EQ_U64(t, 1, closed);
	DD_EXPECT(t, all_bytes(&v, sizeof v, 0xA5));
	/* Closed from its own callback: its closed event waits, and is the last of it ui touches. */
	core_view_init(&v, ui_def_list_make(press_def, 2), "closed");
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, poison_on_close, &closed));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_click_control(&fx->window, &v.view, ID_BUTTON));
	DD_EXPECT_EQ_U64(t, 2, closed);
	DD_EXPECT(t, all_bytes(&v, sizeof v, 0xA5));
	ui_test_end(fx);
}

static void test_life_events_kept(dd_test* t)
{
	core_view a;
	core_view b;
	ui_test_fixture* fx;
	ui_window* w;
	ui_event e;
	uint32_t i;
	core_view_init(&a, ui_def_list_make(plain_def, 3), "a");
	core_view_init(&b, ui_def_list_make(plain_def, 3), "b");
	fx = core_begin(t, NULL, &a.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	ui_test_recorder_clear(&fx->heard);
	ui_test_recorder_clear(&fx->window_heard);
	w->call_depth = 1;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_CHANGE;
	for (i = 0; i < UI_DEFERRED + 8u; ++i)
	{
		e.id = 100 + i;
		(void)ui_core_call_window(w, &e, NULL);
	}
	/* The notices fill what may wait, and more are dropped and counted; a view closed and one shown are still heard. */
	DD_EXPECT_EQ_U64(t, 8, w->deferred_dropped);
	DD_EXPECT_OK(t, ui_window_set_view(w, 0, &b.view, ui_test_record, &fx->heard));
	DD_EXPECT_EQ_U64(t, 0, fx->heard.count);
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, UI_DEFERRED, ui_test_count(&fx->window_heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CLOSED));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_OPENED));
	DD_EXPECT(t, !ui_core_has_deferred(w));
	ui_test_end(fx);
}

static void test_deferred_text_whole(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	ui_window* w;
	ui_event e;
	uint8_t text[601];
	const ui_test_heard* h;
	uint32_t i;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "text");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	ui_test_recorder_clear(&fx->heard);
	/* Two-byte characters, longer than a line of the old fixed room: kept whole. */
	for (i = 0; i + 1 < sizeof text; i += 2)
	{
		text[i] = 0xC3;
		text[i + 1] = 0xA9;
	}
	text[600] = 0;
	w->call_depth = 1;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_CHANGE;
	e.id = ID_EDIT;
	e.in.text = dd_string_make(text, 600);
	(void)ui_core_call(w, &v.view, &e, NULL);
	memset(text, 'X', 600);
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	h = ui_test_last(&fx->heard, UI_EV_CHANGE);
	DD_EXPECT(t, h != NULL && h->text.len == 600 && h->text.p[0] == 0xC3 && h->text.p[599] == 0xA9);
	ui_test_end(fx);
}

static void test_close_waits_to_be_asked(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	ui_window* w;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "close");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	ui_test_recorder_clear(&fx->heard);
	/* Asked for inside the view's callback, the close waits for it to return, and is then asked - and refused. */
	fx->heard.refuse_close = true;
	w->call_depth = 1;
	v.view.depth = 1;
	DD_EXPECT_OK(t, ui_command_run(w, UI_CMD_CLOSE, 0, (uint16_t)UI_VIA_NONE));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_Q_CLOSE));
	v.view.depth = 0;
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_Q_CLOSE));
	DD_EXPECT_EQ_U64(t, 0, fx->host.window_command_count);
	/* Agreed to, it closes. */
	fx->heard.refuse_close = false;
	w->call_depth = 1;
	DD_EXPECT_OK(t, ui_command_run(w, UI_CMD_CLOSE, 0, (uint16_t)UI_VIA_NONE));
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, 1, fx->host.window_command_count);
	DD_EXPECT_EQ_U64(t, UI_CMD_CLOSE, fx->host.window_commands[0]);
	ui_test_end(fx);
}

static void test_blur_commit_waits(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	ui_window* w;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "blur");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	DD_EXPECT(t, ui_focus(&v.view, ID_EDIT));
	DD_EXPECT(t, ui_test_type(&fx->window, "bad"));
	ui_test_recorder_clear(&fx->heard);
	fx->heard.refuse_text = true;
	/* The edit loses the keyboard inside the view's callback: its commit waits until the view can be asked. */
	w->call_depth = 1;
	v.view.depth = 1;
	DD_EXPECT(t, ui_focus(&v.view, ID_BUTTON));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_Q_VALIDATE));
	v.view.depth = 0;
	w->call_depth = 0;
	ui_core_begin(w);
	ui_core_end(w);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_Q_VALIDATE));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT(t, (v.edit.control.live & UI_INVALID) != 0);
	ui_test_end(fx);
}

static void test_timers_follow_the_view(dd_test* t)
{
	core_view v;
	ui_test_fixture* one;
	ui_test_fixture* two;
	core_view_init(&v, ui_def_list_make(plain_def, 3), "timer");
	one = core_begin(t, NULL, &v.view, 300, 200);
	if (one == NULL)
	{
		return;
	}
	two = core_begin(t, NULL, NULL, 300, 200);
	if (two == NULL)
	{
		ui_test_end(one);
		return;
	}
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 7, 100));
	ui_window_set_slots(two->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(two->window.w, 0, &v.view, ui_test_record, &two->heard));
	ui_test_recorder_clear(&one->heard);
	ui_test_recorder_clear(&two->heard);
	/* The window it left no longer ticks it; the one it went to does. */
	ui_test_advance(&one->window, 0.5);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&one->heard, UI_EV_TIMER) + ui_test_count(&two->heard, UI_EV_TIMER));
	ui_test_advance(&two->window, 0.5);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&two->heard, UI_EV_TIMER));
	ui_test_end(two);
	ui_test_end(one);
}

static const dd_test_case events_cases[] = {
	{"reply_limits", test_reply_limits},
	{"callback_rules", test_callback_rules},
	{"posts_coalesce", test_posts_coalesce},
	{"focus_heard", test_focus_heard},
	{"closed_block_untouched", test_closed_block_untouched},
	{"life_events_kept", test_life_events_kept},
	{"deferred_text_whole", test_deferred_text_whole},
	{"close_waits_to_be_asked", test_close_waits_to_be_asked},
	{"blur_commit_waits", test_blur_commit_waits},
	{"timers_follow_the_view", test_timers_follow_the_view},
};

const dd_test_suite ui_core_events_suite = {"core_events", events_cases, sizeof events_cases / sizeof events_cases[0]};

/* ---- Commands ------------------------------------------------------------------------------------------------- */

static void test_keys_and_chords(dd_test* t)
{
	ui_app_def tables;
	uint8_t states[3];
	core_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "keys");
	fx = core_begin(t, &tables, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_test_key(&fx->window, 'S', UI_MOD_CTRL));
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == CMD_SAVE && h->via == UI_VIA_KEY);
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_test_chord(&fx->window, "ctrl+K"));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT(t, ui_test_chord(&fx->window, "ctrl+O"));
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == CMD_OPEN);
	/* Ctrl+O alone begins no chord and finishes none. */
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_chord(&fx->window, "ctrl+O");
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	ui_test_end(fx);
}

static void test_disabled_commands(dd_test* t)
{
	ui_app_def tables;
	uint8_t states[3];
	core_view v;
	ui_test_fixture* fx;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "disabled");
	fx = core_begin(t, &tables, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	states[0] = UI_COMMAND_DISABLED;
	ui_commands_changed(fx->window.w);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, 'S', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_command_run(fx->window.w, CMD_SAVE, 0, UI_VIA_TEST));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_command_run(fx->window.w, 999, 0, UI_VIA_TEST));
	states[0] = 0;
	ui_commands_changed(fx->window.w);
	DD_EXPECT_OK(t, ui_command_run(fx->window.w, CMD_SAVE, 42, UI_VIA_TEST));
	DD_EXPECT(t,
	          ui_test_last(&fx->heard, UI_EV_COMMAND) != NULL && ui_test_last(&fx->heard, UI_EV_COMMAND)->item == 42);
	ui_test_end(fx);
}

static void test_button_runs_its_command(dd_test* t)
{
	ui_app_def tables;
	uint8_t states[3];
	core_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "button");
	fx = core_begin(t, &tables, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_test_click_control(&fx->window, &v.view, ID_BUTTON));
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == CMD_SAVE && h->value == ID_BUTTON && h->via == UI_VIA_POINTER);
	ui_test_end(fx);
}

static uint32_t open_popups(const ui_test_host* h)
{
	uint32_t n = 0;
	uint32_t i;
	for (i = 0; i < UI_TEST_POPUPS; ++i)
	{
		n += h->popups[i].open ? 1u : 0u;
	}
	return n;
}

static void test_context_menu_by_keys(dd_test* t)
{
	ui_app_def tables;
	uint8_t states[3];
	core_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "menu");
	fx = core_begin(t, &tables, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_menu_show(&v.view, 99, 0, 0, ui_pointf(10.0f, 10.0f)));
	DD_EXPECT_OK(t, ui_menu_show(&v.view, MENU_FILE, ID_BUTTON, 77, ui_pointf(20.0f, 20.0f)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, open_popups(&fx->host));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == CMD_SAVE && h->item == 77);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, open_popups(&fx->host));
	/* Escape closes it with nothing run. */
	DD_EXPECT_OK(t, ui_menu_show(&v.view, MENU_FILE, 0, 0, ui_pointf(20.0f, 20.0f)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, open_popups(&fx->host));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, open_popups(&fx->host));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	ui_test_end(fx);
}

static void test_next_view_and_own_commands(dd_test* t)
{
	static const ui_slot slots[2] = {
		{1, UI_LEFT, {150, 0, 0, 0}, 0, 0, 0},
		{2, UI_FILL, {0, 0, 0, 0}, 0, 0, 0},
	};
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 400, 200);
	core_view a;
	core_view b;
	ui_window* w;
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	core_view_init(&a, ui_def_list_make(plain_def, 3), "a");
	core_view_init(&b, ui_def_list_make(plain_def, 3), "b");
	ui_window_set_slots(w, (ui_slot_list){slots, 2});
	DD_EXPECT_OK(t, ui_window_set_view(w, 1, &a.view, ui_test_record, &fx->heard));
	DD_EXPECT_OK(t, ui_window_set_view(w, 2, &b.view, ui_test_record, &fx->heard));
	(void)ui_test_frame(&fx->window);
	ui_window_set_focus(w, &a.view);
	DD_EXPECT(t, ui_window_focus(w) == &a.view);
	(void)ui_test_key(&fx->window, UI_KEY_F1 + 5, 0);
	DD_EXPECT(t, ui_window_focus(w) == &b.view);
	/* Copy, run by the edit with the keyboard. */
	DD_EXPECT_OK(t, ui_set_text(&b.view, ID_EDIT, dd_string_cstr("hello")));
	DD_EXPECT(t, ui_focus(&b.view, ID_EDIT));
	DD_EXPECT_OK(t, ui_command_run(w, UI_CMD_SELECT_ALL, 0, UI_VIA_TEST));
	DD_EXPECT_OK(t, ui_command_run(w, UI_CMD_COPY, 0, UI_VIA_TEST));
	DD_EXPECT(t, fx->host.clipboard_has);
	DD_EXPECT(t, fx->host.clipboard_len == 5 && memcmp(fx->host.clipboard, "hello", 5) == 0);
	ui_test_end(fx);
}

/* Behind a modal dialog the window takes no keys: the dialog hears a keyed command, the window neither the command nor
   the key, and the keyboard stays in the dialog. Once it closes, the keys reach the window again. */
static void test_modal_dialog_keeps_the_keys(dd_test* t)
{
	ui_app_def tables;
	uint8_t states[3];
	core_view v;
	core_view d;
	ui_test_fixture* fx;
	ui_window* w;
	ui_dialog_desc desc;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "main");
	core_view_init(&d, ui_def_list_make(plain_def, 3), "dialog");
	fx = core_begin(t, &tables, &v.view, 400, 300);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	memset(&desc, 0, sizeof desc);
	desc.flags = UI_DIALOG_MODAL;
	if (!DD_EXPECT_OK(t, ui_dialog_show(w, &d.view, ui_test_record, &fx->heard, &desc)))
	{
		ui_test_end(fx);
		return;
	}
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_window_focus(w) == &d.view);
	DD_EXPECT(t, ui_focus(&d.view, ID_BUTTON));
	ui_test_recorder_clear(&fx->heard);
	ui_test_recorder_clear(&fx->window_heard);
	(void)ui_test_key(&fx->window, 'S', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, '3', 0);
	(void)ui_test_key(&fx->window, UI_KEY_F1 + 5, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->window_heard, UI_EV_COMMAND));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->window_heard, UI_EV_KEY));
	DD_EXPECT(t, ui_window_focus(w) == &d.view);
	ui_view_close(&d.view);
	(void)ui_test_frame(&fx->window);
	ui_window_set_focus(w, &v.view);
	ui_test_recorder_clear(&fx->window_heard);
	(void)ui_test_key(&fx->window, 'S', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, '3', 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->window_heard, UI_EV_COMMAND));
	DD_EXPECT(t, ui_test_count(&fx->window_heard, UI_EV_KEY) >= 1);
	ui_test_end(fx);
}

static void test_messages_translation(dd_test* t)
{
	uint8_t buf[64];
	const dd_slice_u8 storage = dd_slice_of(buf, sizeof buf);

	ui_messages_install(NULL);
	DD_EXPECT_STR(t, "ctrl+shift+O", ui_key_text(UI_MOD_CTRL | UI_MOD_SHIFT | 'O', storage));
	DD_EXPECT_STR(t, "F5", ui_key_text(UI_KEY_F1 + 4, storage));
	DD_EXPECT_STR(t, "del", ui_key_text(UI_KEY_DELETE, storage));
	DD_EXPECT_STR(t, "Copy", ui_messages_text()->menu_copy);

	static const ui_messages de = {
		.keyboard_control = DD_STR("Strg"),
		.keyboard_shift = DD_STR("Umschalt"),
		.keyboard_del = DD_STR("Entf"),
		.keyboard_f5 = DD_STR("F5"),
		.menu_copy = DD_STR("Kopieren"),
	};
	ui_messages_install(&de);
	DD_EXPECT_STR(t, "Strg+Umschalt+O", ui_key_text(UI_MOD_CTRL | UI_MOD_SHIFT | 'O', storage));
	DD_EXPECT_STR(t, "Entf", ui_key_text(UI_KEY_DELETE, storage));
	DD_EXPECT_STR(t, "Kopieren", ui_messages_text()->menu_copy);

	ui_messages_install(NULL);
	DD_EXPECT_STR(t, "ctrl+shift+O", ui_key_text(UI_MOD_CTRL | UI_MOD_SHIFT | 'O', storage));
	DD_EXPECT_STR(t, "del", ui_key_text(UI_KEY_DELETE, storage));
	DD_EXPECT_STR(t, "Copy", ui_messages_text()->menu_copy);
}

/* A command run while a callback runs is offered to the window only where the view, asked once it returns, leaves it. */
static void test_command_inside_a_callback(dd_test* t)
{
	core_view v;
	ui_app_def tables;
	uint8_t states[3];
	ui_test_fixture* fx;
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "nested");
	fx = core_begin(t, &tables, &v.view, 400, 300);
	if (fx == NULL)
	{
		return;
	}
	ui_window* const w = fx->window.w;
	ui_window_set_focus(w, &v.view);
	for (uint32_t taken = 0; taken < 3; ++taken)
	{
		ui_test_recorder_clear(&fx->heard);
		ui_test_recorder_clear(&fx->window_heard);
		fx->heard.notify = taken == 1 ? UI_DONE : UI_DEFAULT;
		w->call_depth = 1;
		v.view.depth = 1;
		DD_EXPECT_OK(t, ui_command_run(w, CMD_SAVE, 0, UI_VIA_KEY));
		DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->window_heard, UI_EV_COMMAND));
		if (taken == 2)
		{
			/* The view is gone before it could be asked: the window hears it. */
			ui_view_close(&v.view);
		}
		w->call_depth = 0;
		v.view.depth = 0;
		ui_core_begin(w);
		ui_core_end(w);
		DD_EXPECT_EQ_U64(t, taken == 2 ? 0 : 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
		DD_EXPECT_EQ_U64(t, taken == 1 ? 0 : 1, ui_test_count(&fx->window_heard, UI_EV_COMMAND));
	}
	ui_test_end(fx);
}

static uint32_t shown_popup_views(const ui_window* w)
{
	uint32_t n = 0;
	for (uint32_t i = w->config.slots; i < w->view_cap; ++i)
	{
		n += w->views[i] != NULL ? 1u : 0u;
	}
	return n;
}

static void test_a_closed_popup_leaves_nothing(dd_test* t)
{
	core_view v;
	ui_app_def tables;
	uint8_t states[3];
	ui_test_fixture* fx;
	ui_input_ctx ic;
	const ui_choice choice = {.text = DD_STR("row")};
	tables_init(&tables, states);
	core_view_init(&v, ui_def_list_make(plain_def, 3), "popups");
	fx = core_begin(t, &tables, &v.view, 400, 300);
	if (fx == NULL)
	{
		return;
	}
	ui_window* const w = fx->window.w;
	DD_EXPECT_OK(t, ui_menu_show(&v.view, MENU_FILE, ID_BUTTON, 0, ui_pointf(20.0f, 20.0f)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, shown_popup_views(w));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, shown_popup_views(w));
	/* A list filled again closes the one before it, and its control still has one open. */
	ui_core_input_ctx(w, &v.view, 2, ui_core_block(&v.view), 0, (uint16_t)UI_VIA_KEY, &ic);
	for (uint32_t round = 0; round < 2; ++round)
	{
		ui_core_begin(w);
		DD_EXPECT_OK(t, ui_popup_list(&ic, core_bounds(&v.edit), 0));
		DD_EXPECT_OK(t, ui_popup_add(&ic, &choice));
		ui_core_end(w);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, (v.edit.control.live & UI_OPEN) != 0);
		DD_EXPECT_EQ_U64(t, 1, shown_popup_views(w));
	}
	ui_core_popups_dismiss(w);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, (v.edit.control.live & UI_OPEN) == 0);
	DD_EXPECT_EQ_U64(t, 0, shown_popup_views(w));
	ui_test_end(fx);
}

static const dd_test_case commands_cases[] = {
	{"keys_and_chords", test_keys_and_chords},
	{"disabled_commands", test_disabled_commands},
	{"button_runs_its_command", test_button_runs_its_command},
	{"context_menu_by_keys", test_context_menu_by_keys},
	{"next_view_and_own_commands", test_next_view_and_own_commands},
	{"modal_dialog_keeps_the_keys", test_modal_dialog_keeps_the_keys},
	{"command_inside_a_callback", test_command_inside_a_callback},
	{"a_closed_popup_leaves_nothing", test_a_closed_popup_leaves_nothing},
	{"messages_translation", test_messages_translation},
};

const dd_test_suite ui_core_commands_suite = {"core_commands", commands_cases,
                                              sizeof commands_cases / sizeof commands_cases[0]};

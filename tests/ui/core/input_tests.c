// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the input suite - a press focusing and held by its control, Tab's order, a view's default buttons,
// mnemonics, the context menu's ask, a drop, a drawn caption's hit test, a tooltip shown and hidden, the effects a drag
// may have and the one its drop had, a press's pointer reaching the surface it is over, and a view closed, or the
// keyboard moved, by what hears the keyboard go.

#include "core_tests.h"
#include "ui_popup.h"

enum
{
	ID_FIRST = 1,
	ID_SECOND,
	ID_EDIT,
	ID_OK,
	ID_CANCEL,
	ID_LABEL,
	ID_DROP,
	ID_CAPTION,
	ID_CLOSE,
	ID_BACKGROUND
};

static const ui_def buttons_def[] = {
	{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_BUTTON,
     .id = ID_FIRST,
     .text = DD_STR("&First"),
     .flags = UI_TOOLTIP,
     .state = offsetof(core_view, button)},
	{.kind = UI_BUTTON,
     .id = ID_SECOND,
     .text = DD_STR("&Second"),
     .state = offsetof(core_view, button) + 1 * sizeof(ui_button_state)},
	{.kind = UI_EDIT,
     .id = ID_EDIT,
     .width = 200,
     .state = offsetof(core_view, edit),
     .buffer = offsetof(core_view, edit_text),
     .capacity = sizeof(((core_view*)0)->edit_text)},
};

static const ui_def dialog_def[] = {
	{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_LABEL, .id = ID_LABEL, .text = DD_STR("Are you sure?"), .state = offsetof(core_view, label)},
	{.kind = UI_BUTTON,
     .id = ID_OK,
     .text = DD_STR("&OK"),
     .flags = UI_PRIMARY | UI_NO_FOCUS,
     .state = offsetof(core_view, button)},
	{.kind = UI_BUTTON,
     .id = ID_CANCEL,
     .text = DD_STR("&Cancel"),
     .flags = UI_CANCEL | UI_NO_FOCUS,
     .state = offsetof(core_view, button) + 1 * sizeof(ui_button_state)},
};

static const ui_def surface_def[] = {
	{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
	{.kind = UI_ROW,
     .children = 2,
     .id = ID_CAPTION,
     .height = 32,
     .flags = UI_CAPTION,
     .state = offsetof(core_view, box)},
	{.kind = UI_LABEL, .id = ID_LABEL, .grow = 1, .text = DD_STR("Title"), .state = offsetof(core_view, label)},
	{.kind = UI_BUTTON,
     .id = ID_CLOSE,
     .style = UI_BUTTON_ICON,
     .width = 40,
     .icon = 0xE711,
     .command = UI_CMD_CLOSE,
     .state = offsetof(core_view, button)},
	{.kind = UI_COLUMN,
     .id = ID_DROP,
     .grow = 1,
     .flags = UI_DROP,
     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
};

static const ui_def dialog_chrome_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 12, .state = offsetof(core_view, root)},
	{.kind = UI_ROW, .children = 2, .height = 32, .flags = UI_CAPTION, .state = offsetof(core_view, box)},
	{.kind = UI_BUTTON,
     .id = ID_CLOSE,
     .style = UI_BUTTON_ICON,
     .width = 32,
     .icon = 0xE711,
     .text = DD_STR("Close"),
     .state = offsetof(core_view, button)},
	{.kind = UI_ROW, .id = ID_BACKGROUND, .grow = 1, .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
	{.kind = UI_COLUMN, .id = ID_DROP, .grow = 1, .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
};

static ui_test_fixture* begin(dd_test* t, core_view* v, ui_def_list defs)
{
	core_view_init(v, defs, "input");
	return core_begin(t, NULL, &v->view, 400, 300);
}

static void test_press_focuses_and_holds(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(buttons_def, 4));
	ld_pointf c;
	if (fx == NULL)
	{
		return;
	}
	c = ui_test_centre(&v.view, ID_FIRST);
	ui_test_recorder_clear(&fx->heard);
	/* A press held by the button and let go outside it presses nothing. */
	DD_EXPECT(t, ui_test_down(&fx->window, c.x, c.y, UI_POINTER_LEFT, 1));
	DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, ui_test_move(&fx->window, 390.0f, 290.0f));
	DD_EXPECT(t, ui_test_up(&fx->window, 390.0f, 290.0f, UI_POINTER_LEFT));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, ui_test_click_control(&fx->window, &v.view, ID_SECOND));
	DD_EXPECT(t,
	          ui_test_last(&fx->heard, UI_EV_PRESS) != NULL && ui_test_last(&fx->heard, UI_EV_PRESS)->id == ID_SECOND);
	DD_EXPECT(t, (v.button[1].control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) == 0);
	ui_test_end(fx);
}

/* A press on a toolbar's button, enabled or not, leaves the keyboard in the view that has it. */
static void test_press_without_focus_leaves_the_keyboard(dd_test* t)
{
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_TOP, .split = {.initial = 60}}, {.dock = UI_FILL}};
	static const ui_def bar_def[] = {
		{.kind = UI_ROW, .children = 2, .gap = 8, .state = offsetof(core_view, root)},
		{.kind = UI_EDIT,
	     .id = ID_EDIT,
	     .width = 200,
	     .state = offsetof(core_view, edit),
	     .buffer = offsetof(core_view, edit_text),
	     .capacity = sizeof(((core_view*)0)->edit_text)},
		{.kind = UI_BUTTON,
	     .id = ID_OK,
	     .text = DD_STR("Next"),
	     .flags = UI_NO_FOCUS,
	     .state = offsetof(core_view, button)},
	};
	core_view bar;
	core_view body;
	ui_test_fixture* fx = begin(t, &body, ui_def_list_make(buttons_def, 4));
	if (fx == NULL)
	{
		return;
	}
	ui_window_set_slots(fx->window.w, (ui_slot_list){slots, 2});
	core_view_init(&bar, ui_def_list_make(bar_def, 3), "bar");
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 1, &bar.view, ui_test_record, &fx->heard));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_focus(&body.view, ID_SECOND));
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_test_click_control(&fx->window, &bar.view, ID_OK));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &body.view);
	DD_EXPECT_EQ_U64(t, ID_SECOND, body.view.focus);
	ui_enable(&bar.view, ID_OK, false);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_click_control(&fx->window, &bar.view, ID_OK);
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &body.view);
	/* The field beside it still takes the keyboard. */
	(void)ui_test_click_control(&fx->window, &bar.view, ID_EDIT);
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &bar.view);
	ui_test_end(fx);
}

static void test_tab_order(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(buttons_def, 4));
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_FIRST));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, ID_SECOND, v.view.focus);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, ID_EDIT, v.view.focus);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, ID_FIRST, v.view.focus);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, ID_EDIT, v.view.focus);
	/* A disabled control is passed over. */
	ui_enable(&v.view, ID_FIRST, false);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, ID_SECOND, v.view.focus);
	ui_test_end(fx);
}

static void test_default_buttons_and_mnemonics(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(dialog_def, 4));
	if (fx == NULL)
	{
		return;
	}
	ui_window_set_focus(fx->window.w, &v.view);
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &v.view);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_PRESS) != NULL && ui_test_last(&fx->heard, UI_EV_PRESS)->id == ID_OK);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT(t,
	          ui_test_last(&fx->heard, UI_EV_PRESS) != NULL && ui_test_last(&fx->heard, UI_EV_PRESS)->id == ID_CANCEL);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, 'O', UI_MOD_ALT);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_PRESS) != NULL && ui_test_last(&fx->heard, UI_EV_PRESS)->id == ID_OK);
	ui_test_end(fx);
}

static void test_context_drop_and_caption(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(surface_def, 5));
	const ui_test_heard* h;
	ui_input in;
	dd_string paths[1];
	ld_pointf c;
	ld_point px;
	if (fx == NULL)
	{
		return;
	}
	c = ui_test_centre(&v.view, ID_DROP);
	ui_test_recorder_clear(&fx->heard);
	DD_EXPECT(t, ui_test_right_click(&fx->window, c.x, c.y));
	h = ui_test_last(&fx->heard, UI_EV_CONTEXT);
	DD_EXPECT(t, h != NULL && h->id == ID_DROP);
	/* A drag from outside over a control that takes drops, and the drop. */
	paths[0] = dd_string_cstr("C:/pictures/a.jpg");
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_DRAG_ENTER;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.at = c;
	in.paths = ld_view_string_make(paths, 1);
	DD_EXPECT(t, ui_test_input(&fx->window, &in));
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, ui_window_drop_effect(fx->window.w));
	in.kind = (uint16_t)UI_IN_DROP;
	DD_EXPECT(t, ui_test_input(&fx->window, &in));
	h = ui_test_last(&fx->heard, UI_EV_DROP);
	DD_EXPECT(t, h != NULL && h->id == ID_DROP);
	/* The caption, and its close button. */
	c = ui_test_centre(&v.view, ID_LABEL);
	px.x = (int32_t)c.x;
	px.y = (int32_t)c.y;
	DD_EXPECT_EQ_U64(t, UI_HIT_CAPTION, ui_window_hit(fx->window.w, px));
	c = ui_test_centre(&v.view, ID_CLOSE);
	px.x = (int32_t)c.x;
	px.y = (int32_t)c.y;
	DD_EXPECT_EQ_U64(t, UI_HIT_CLOSE, ui_window_hit(fx->window.w, px));
	c = ui_test_centre(&v.view, ID_DROP);
	px.x = (int32_t)c.x;
	px.y = (int32_t)c.y;
	DD_EXPECT_EQ_U64(t, UI_HIT_CLIENT, ui_window_hit(fx->window.w, px));
	ui_test_end(fx);
}

static uint32_t tooltips_open(const ui_test_host* h)
{
	uint32_t n = 0;
	uint32_t i;
	for (i = 0; i < UI_TEST_POPUPS; ++i)
	{
		n += h->popups[i].open && h->popups[i].kind == (uint32_t)UI_POPUP_TOOLTIP ? 1u : 0u;
	}
	return n;
}

static void test_tooltip(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(buttons_def, 4));
	if (fx == NULL)
	{
		return;
	}
	fx->heard.tooltip = dd_string_cstr("Does the first thing");
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 0.1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_test_advance(&fx->window, 0.6);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_TOOLTIP) >= 1);
	/* Moving to a control that has no tooltip takes it away. */
	(void)ui_test_hover_control(&fx->window, &v.view, ID_EDIT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_test_end(fx);
}

static const ui_def tipped_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_BUTTON,
     .id = ID_FIRST,
     .text = DD_STR("&First"),
     .flags = UI_TOOLTIP,
     .state = offsetof(core_view, button)},
	{.kind = UI_BUTTON,
     .id = ID_SECOND,
     .text = DD_STR("&Second"),
     .flags = UI_TOOLTIP,
     .state = offsetof(core_view, button) + 1 * sizeof(ui_button_state)},
};

/* While a bubble is up, moving onto the next control that has one brings its bubble at once, as a toolbar's do; the wait
   is for the first only. */
static void test_tooltip_follows_the_pointer(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(tipped_def, 3));
	if (fx == NULL)
	{
		return;
	}
	fx->heard.tooltip = dd_string_cstr("Says what it does");
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 0.6);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));
	(void)ui_test_hover_control(&fx->window, &v.view, ID_SECOND);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));
	/* Off every control, it goes. */
	(void)ui_test_move(&fx->window, 1.0f, 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_test_end(fx);
}

/* What the view answers a drag over it, and its drop. */
typedef struct drop_answers
{
	uint32_t over;    /* UI_Q_DROP's effect; UINT32_MAX: unanswered */
	uint32_t dropped; /* UI_EV_DROP's; UINT32_MAX: unanswered */
	uint32_t offered; /* the effects the last of them said the source allows */
} drop_answers;

static uint32_t answer_drop(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	drop_answers* d = (drop_answers*)ctx;
	uint32_t effect = e->type == (uint16_t)UI_EV_DROP ? d->dropped : d->over;
	(void)view;
	if (e->type != (uint16_t)UI_Q_DROP && e->type != (uint16_t)UI_EV_DROP)
	{
		return UI_DEFAULT;
	}
	d->offered = e->in.drop.effects;
	if (effect == UINT32_MAX)
	{
		return UI_DEFAULT;
	}
	ui_reply_effect(reply, effect);
	return UI_ANSWERED;
}

static void test_drop_effects(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(surface_def, 5));
	drop_answers d;
	ui_input in;
	dd_string paths[1];
	if (fx == NULL)
	{
		return;
	}
	d.over = UINT32_MAX;
	d.dropped = UINT32_MAX;
	d.offered = 0;
	fx->heard.answer = answer_drop;
	fx->heard.answer_ctx = &d;
	paths[0] = dd_string_cstr("C:/pictures/a.jpg");
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_DRAG_ENTER;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.at = ui_test_centre(&v.view, ID_DROP);
	in.paths = ld_view_string_make(paths, 1);
	in.effects = UI_EFFECT_MOVE | UI_EFFECT_LINK;
	/* Unanswered, the first the source allows: it allows no copy. */
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE | UI_EFFECT_LINK, d.offered);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE, ui_window_drop_effect(fx->window.w));
	/* What the view answers, held to what the source allows; the drag's entering says it for what follows. */
	in.kind = (uint16_t)UI_IN_DRAG_OVER;
	in.effects = 0;
	d.over = UI_EFFECT_LINK;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE | UI_EFFECT_LINK, d.offered);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_LINK, ui_window_drop_effect(fx->window.w));
	d.over = UI_EFFECT_COPY;
	DD_EXPECT(t, !ui_test_input(&fx->window, &in));
	DD_EXPECT_EQ_U64(t, UI_EFFECT_NONE, ui_window_drop_effect(fx->window.w));
	d.over = UI_EFFECT_COPY | UI_EFFECT_MOVE;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE, ui_window_drop_effect(fx->window.w));
	/* The drop's own answer is what it did, and holds after it. */
	in.kind = (uint16_t)UI_IN_DROP;
	d.dropped = UI_EFFECT_LINK;
	DD_EXPECT(t, ui_test_input(&fx->window, &in));
	DD_EXPECT_EQ_U64(t, UI_EFFECT_LINK, ui_window_drop_effect(fx->window.w));
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_DROP) != NULL);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_LINK, ui_window_drop_effect(fx->window.w));
	/* Unanswered, the drop has what the last drag over it agreed. */
	in.kind = (uint16_t)UI_IN_DRAG_ENTER;
	in.effects = 0;
	d.over = UI_EFFECT_MOVE;
	d.dropped = UINT32_MAX;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY | UI_EFFECT_MOVE | UI_EFFECT_LINK, d.offered);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE, ui_window_drop_effect(fx->window.w));
	in.kind = (uint16_t)UI_IN_DROP;
	DD_EXPECT(t, ui_test_input(&fx->window, &in));
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE, ui_window_drop_effect(fx->window.w));
	/* Over nothing that takes drops, it may not land. */
	in.kind = (uint16_t)UI_IN_DRAG_ENTER;
	in.at = ui_test_centre(&v.view, ID_LABEL);
	DD_EXPECT(t, !ui_test_input(&fx->window, &in));
	DD_EXPECT_EQ_U64(t, UI_EFFECT_NONE, ui_window_drop_effect(fx->window.w));
	ui_test_end(fx);
}

enum
{
	MENU_CONTEXT = 1,
	CMD_ONE = 1,
	CMD_TWO
};

static const ui_command menu_commands[] = {
	{.id = CMD_ONE, .text = DD_STR("&One"), .name = DD_STR("one")},
	{.id = CMD_TWO, .text = DD_STR("&Two"), .name = DD_STR("two")},
};

static const ui_menu_entry context_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_ONE},
	{.kind = UI_MENU_COMMAND, .command = CMD_TWO},
};

static const ui_menu menus[] = {
	{.id = MENU_CONTEXT, .text = DD_STR("Context"), .entries = context_entries, .entry_count = 2},
};

/* The popup the host was asked to open of a kind, or null. */
static const ui_test_popup* open_popup(const ui_test_host* h, uint32_t kind)
{
	uint32_t i;
	for (i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (h->popups[i].open && h->popups[i].kind == kind)
		{
			return &h->popups[i];
		}
	}
	return NULL;
}

static ld_point control_pixel(const ui_view* view, uint32_t id)
{
	const ld_pointf at = ui_test_centre(view, id);
	return (ld_point){(int32_t)at.x, (int32_t)at.y};
}

static void test_dialog_caret_blinks(dd_test* t)
{
	core_view owner;
	core_view dialog;
	const ui_def_list controls = ui_def_list_make(buttons_def, 4);
	ui_test_fixture* fx = begin(t, &owner, controls);
	if (fx == NULL)
	{
		return;
	}
	core_view_init(&dialog, controls, "dialog");
	const ui_dialog_desc desc = {.title = DD_STR("Search"), .size = {280, 200}, .flags = UI_DIALOG_MODAL};
	if (DD_EXPECT_OK(t, ui_dialog_show(fx->window.w, &dialog.view, ui_test_record, &fx->heard, &desc)))
	{
		(void)ui_focus(&dialog.view, ID_EDIT);
		ui_test_activate(&fx->window, false);
		const uint32_t surface = dialog.view.surface;
		ui_input focus = {.kind = UI_IN_FOCUS, .surface = surface, .value = 1};
		(void)ui_test_input(&fx->window, &focus);
		ui_test_advance(&fx->window, 0.3);
		(void)ui_test_frame(&fx->window);
		const uint64_t first = ui_test_image_hash(ui_test_pixels(&fx->window, surface));
		ui_test_advance(&fx->window, 0.53);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, first != ui_test_image_hash(ui_test_pixels(&fx->window, surface)));
		focus.value = 0;
		(void)ui_test_input(&fx->window, &focus);
		(void)ui_test_frame(&fx->window);
		const uint64_t inactive = ui_test_image_hash(ui_test_pixels(&fx->window, surface));
		ui_test_advance(&fx->window, 0.53);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, inactive == ui_test_image_hash(ui_test_pixels(&fx->window, surface)));
		ui_view_close(&dialog.view);
	}
	ui_test_end(fx);
}

static void test_drawn_dialog_caption(dd_test* t)
{
	core_view owner;
	core_view dialog;
	core_view other;
	ui_test_fixture* fx = begin(t, &owner, ui_def_list_make(buttons_def, 4));
	if (fx == NULL)
	{
		return;
	}
	ui_window* w = fx->window.w;
	ui_window_set_focus(w, &owner.view);
	const ui_def_list chrome = ui_def_list_make(dialog_chrome_def,
	                                            sizeof dialog_chrome_def / sizeof *dialog_chrome_def);
	core_view_init(&dialog, chrome, "dialog");
	core_log log = {.close_on_press = &dialog.view};
	ui_dialog_desc desc = {.title = DD_STR("Example"),
	                       .size = {240.0f, 160.0f},
	                       .flags = UI_DIALOG_MODAL | UI_DIALOG_RESIZABLE | UI_DIALOG_DRAWN_CAPTION};
	if (!DD_EXPECT_OK(t, ui_dialog_show(w, &dialog.view, core_logged, &log, &desc)))
	{
		ui_test_end(fx);
		return;
	}
	(void)ui_test_frame(&fx->window);
	const ui_test_popup* popup = open_popup(&fx->host, UI_POPUP_DIALOG);
	if (DD_EXPECT(t, popup != NULL))
	{
		DD_EXPECT_EQ_U64(t, UI_POPUP_MODAL | UI_POPUP_FOCUS | UI_POPUP_RESIZABLE | UI_POPUP_DRAWN_CAPTION,
		                 popup->flags);
	}
	const uint32_t surface = dialog.view.surface;
	const ld_point background = control_pixel(&dialog.view, ID_BACKGROUND);
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_BACKGROUND, ui_window_dialog_hit(w, surface, background));
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_CLIENT, ui_window_dialog_hit(w, surface, control_pixel(&dialog.view, ID_CLOSE)));
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_CLIENT, ui_window_dialog_hit(w, surface, control_pixel(&dialog.view, ID_DROP)));
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_INACTIVE, ui_window_dialog_hit(w, 0, background));

	core_view_init(&other, chrome, "bubble");
	if (DD_EXPECT_OK(t, ui_bubble_show(&dialog.view, ID_CLOSE, &other.view, ui_test_record, &fx->heard)))
	{
		(void)ui_test_frame(&fx->window);
		popup = open_popup(&fx->host, UI_POPUP_BUBBLE);
		DD_EXPECT(t, popup != NULL && (popup->flags & UI_POPUP_DRAWN_CAPTION) == 0);
		DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_INACTIVE,
		                 ui_window_dialog_hit(w, other.view.surface, control_pixel(&other.view, ID_BACKGROUND)));
		ui_view_close(&other.view);
	}

	core_view_init(&other, chrome, "native caption");
	desc.flags = UI_DIALOG_MODAL;
	if (DD_EXPECT_OK(t, ui_dialog_show(w, &other.view, ui_test_record, &fx->heard, &desc)))
	{
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_INACTIVE, ui_window_dialog_hit(w, surface, background));
		DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_INACTIVE, ui_window_dialog_hit(w, other.view.surface, background));
		ui_view_close(&other.view);
	}
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_BACKGROUND, ui_window_dialog_hit(w, surface, background));
	DD_EXPECT(t, ui_test_click_control(&fx->window, &dialog.view, ID_CLOSE));
	DD_EXPECT(t, !ui_view_shown(&dialog.view));
	DD_EXPECT(t, ui_window_focus(w) == &owner.view);
	DD_EXPECT_EQ_U64(t, UI_DIALOG_HIT_INACTIVE, ui_window_dialog_hit(w, surface, background));
	ui_test_end(fx);
}

typedef struct preview_tip
{
	draw_texture_ref picture;
	ld_rectf anchor;
	dd_string title;
	dd_string detail;
	bool pending;
} preview_tip;

static uint32_t answer_preview_tip(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	const preview_tip* tip = ctx;
	(void)view;
	if (e->type != UI_Q_TOOLTIP)
	{
		return UI_DEFAULT;
	}
	(void)ui_reply_text(reply, tip->title.len != 0 ? tip->title : dd_string_cstr("Calendar"));
	ui_reply_tooltip_anchor(reply, tip->anchor);
	(void)ui_reply_detail(reply, tip->detail);
	if (tip->picture.generation != 0)
	{
		ui_reply_picture(reply, tip->picture, (ld_size){64, 64});
	}
	else if (tip->pending)
	{
		ui_reply_pending(reply);
	}
	return UI_ANSWERED;
}

static ld_rect narrow_work_area(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return (ld_rect){0, 0, 180, 800};
}

/* A monitor narrower than the preferred wrap width must gain height, not lose lines. */
static void test_tooltip_reflow(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(tipped_def, sizeof tipped_def / sizeof tipped_def[0]));
	if (fx == NULL) return;
	preview_tip tip = {
		.detail = DD_STR(
			"A long description of the pictures in this folder and its children, with several more words to wrap.\nPictures\t123456")};
	fx->heard.answer = answer_preview_tip;
	fx->heard.answer_ctx = &tip;
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 1.0);
	(void)ui_test_frame(&fx->window);
	const ui_test_popup* p = open_popup(&fx->host, UI_POPUP_TOOLTIP);
	if (DD_EXPECT(t, p != NULL))
	{
		const int32_t height = p->bounds.bottom - p->bounds.top;
		fx->host.host.work_area = narrow_work_area;
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		p = open_popup(&fx->host, UI_POPUP_TOOLTIP);
		if (DD_EXPECT(t, p != NULL))
		{
			DD_EXPECT(t, p->bounds.right - p->bounds.left <= 180);
			DD_EXPECT(t, p->bounds.bottom - p->bounds.top > height);
		}
	}
	ui_test_end(fx);
}

static void test_tooltip_columns(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(tipped_def, sizeof tipped_def / sizeof tipped_def[0]));
	if (fx == NULL)
	{
		return;
	}
	preview_tip tip = {.detail = DD_STR("Pictures\t1\nA\t12345678")};
	fx->heard.answer = answer_preview_tip;
	fx->heard.answer_ctx = &tip;
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 1.0);
	(void)ui_test_frame(&fx->window);
	const ui_test_popup* popup = open_popup(&fx->host, UI_POPUP_TOOLTIP);
	if (DD_EXPECT(t, popup != NULL))
	{
		const int32_t width = popup->bounds.right - popup->bounds.left;
		/* Swapping values between rows cannot change the width of either column. */
		tip.detail = dd_string_cstr("Pictures\t12345678\nA\t1");
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		popup = open_popup(&fx->host, UI_POPUP_TOOLTIP);
		if (DD_EXPECT(t, popup != NULL))
		{
			DD_EXPECT_EQ_I64(t, width, popup->bounds.right - popup->bounds.left);
		}
	}
	ui_test_end(fx);
}

static void test_tooltip_refreshes_with_a_picture(dd_test* t)
{
	core_view v;
	ui_def defs[sizeof tipped_def / sizeof tipped_def[0]];
	memcpy(defs, tipped_def, sizeof defs);
	defs[1].tooltip_delay = 150;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(defs, sizeof defs / sizeof defs[0]));
	if (fx == NULL)
	{
		return;
	}
	preview_tip tip = {.anchor = {100, 40, 20, 20}};
	fx->heard.answer = answer_preview_tip;
	fx->heard.answer_ctx = &tip;
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 0.10);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_test_advance(&fx->window, 0.10);
	(void)ui_test_frame(&fx->window);
	const ui_test_popup* popup = open_popup(&fx->host, UI_POPUP_TOOLTIP);
	if (DD_EXPECT(t, popup != NULL))
	{
		const uint32_t number = popup->popup;
		const int32_t height = popup->bounds.bottom - popup->bounds.top;
		tip.anchor.x += 50;
		tip.picture = ui_test_texture(&fx->host, 64, 64, UINT32_C(0xFF00FF00));
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		popup = open_popup(&fx->host, UI_POPUP_TOOLTIP);
		if (DD_EXPECT(t, popup != NULL))
		{
			DD_EXPECT_EQ_U64(t, number, popup->popup);
			DD_EXPECT(t, (popup->flags & UI_POPUP_LAYERED) != 0);
			const int32_t tip_x = 170 - popup->bounds.left;
			const int32_t tip_y = 50 - popup->bounds.top;
			DD_EXPECT(t, tip_x > 0);
			DD_EXPECT_EQ_U64(t, 0, ui_test_pixel(&fx->window, popup->popup, 0, 0) >> 24);
			DD_EXPECT_EQ_U64(t, 255, ui_test_pixel(&fx->window, popup->popup, tip_x + 2, tip_y) >> 24);
			DD_EXPECT(t, popup->bounds.bottom - popup->bounds.top > height);
		}
	}
	ui_test_end(fx);
}

static ld_rect preview_work_area(void* ctx, ui_window* window)
{
	(void)ctx;
	(void)window;
	return (ld_rect){0, 0, 600, 400};
}

static void expect_timeline_preview(dd_test* t, const ui_test_window* window, const ui_test_popup* popup,
                                    float anchor_y, bool above)
{
	const int32_t width = popup->bounds.right - popup->bounds.left;
	const draw_list* list = NULL;
	for (size_t i = 0; i < window->last.layer_count; ++i)
	{
		if (window->last.layers[i].surface == popup->popup)
		{
			list = window->last.layers[i].list;
			break;
		}
	}
	if (!DD_EXPECT(t, list != NULL))
	{
		return;
	}
	const draw_cmd_view commands = draw_list_commands(list);
	uint32_t images = 0;
	uint32_t headings = 0;
	uint32_t arrows = 0;
	for (size_t i = 0; i < commands.len; ++i)
	{
		const draw_cmd* cmd = &commands.p[i];
		if (cmd->op == DRAW_OP_TEXT)
		{
			const draw_text_layout* text = draw_text_layouts_get(&list->texts, cmd->p.text.layout);
			if (DD_EXPECT(t, text != NULL && text->lines.len == 1 && text->glyphs.len > 0))
			{
				const float centre = (float)cmd->p.text.origin.x + text->glyphs.p[0].x + text->lines.p[0].width * 0.5f;
				DD_EXPECT_NEAR(t, (double)width * 0.5, (double)centre, 1.0);
			}
			headings += 1;
		}
		else if (cmd->op == DRAW_OP_IMAGE)
		{
			const ld_rect dst = cmd->p.image.dst;
			DD_EXPECT_EQ_I64(t, 135, dst.right - dst.left);
			DD_EXPECT_EQ_I64(t, 135, dst.bottom - dst.top);
			DD_EXPECT_NEAR(t, (double)width * 0.5, ((double)dst.left + dst.right) * 0.5, 1.0);
			DD_EXPECT_EQ_U64(t, UINT32_C(0xFF00FF00),
			                 ui_test_pixel(window, popup->popup, (dst.left + dst.right) / 2,
			                               (dst.top + dst.bottom) / 2));
			images += 1;
		}
		else if (cmd->op == DRAW_OP_FILL_TRIANGLE)
		{
			const draw_triangle_op arrow = cmd->p.triangle;
			const float tip = (float)popup->bounds.top + arrow.b.y;
			const float base = (float)popup->bounds.top + arrow.a.y;
			DD_EXPECT_NEAR(t, (double)anchor_y, (double)tip, 1.0);
			DD_EXPECT(t, above ? base < tip : base > tip);
			arrows += 1;
		}
	}
	DD_EXPECT_EQ_U64(t, 1, headings);
	DD_EXPECT_EQ_U64(t, 1, images);
	DD_EXPECT_EQ_U64(t, 1, arrows);
}

static void test_timeline_tooltip(dd_test* t)
{
	typedef struct timeline_view
	{
		ui_view view;
		ui_slider_state slider;
	} timeline_view;
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .pad = 16},
		{.kind = UI_SPACER, .height = 130},
		{.kind = UI_SLIDER,
	     .id = ID_FIRST,
	     .style = UI_SLIDER_TIMELINE,
	     .flags = UI_TOOLTIP,
	     .tooltip_delay = -1,
	     .state = offsetof(timeline_view, slider)},
	};
	const float scale = 1.5f;
	ui_test_fixture* fx = ui_test_begin(t, NULL, core_size(600, 400), scale);
	if (fx == NULL)
	{
		return;
	}
	fx->host.host.work_area = preview_work_area;
	timeline_view v = {
		.view = {.def = defs, .count = sizeof defs / sizeof defs[0], .size = sizeof v, .name = DD_STR("timeline")}};
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	const ld_rectf slider = v.slider.control.bounds;
	preview_tip tip = {.anchor = {200, slider.y, 2, slider.height}, .title = DD_STR("0:05")};
	fx->heard.answer = answer_preview_tip;
	fx->heard.answer_ctx = &tip;
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_test_advance(&fx->window, 0.01);
	(void)ui_test_frame(&fx->window);
	const ui_test_popup* popup = open_popup(&fx->host, UI_POPUP_TOOLTIP);
	if (DD_EXPECT(t, popup != NULL))
	{
		const uint32_t number = popup->popup;
		const int32_t text_width = popup->bounds.right - popup->bounds.left;
		tip.pending = true;
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		const ld_rect loading = popup->bounds;
		DD_EXPECT(t, loading.right - loading.left > text_width);
		const int32_t mid_x = (loading.right - loading.left) / 2;
		const int32_t mid_y = (loading.bottom - loading.top) / 2;
		const uint32_t placeholder = ui_test_pixel(&fx->window, number, mid_x, mid_y);
		DD_EXPECT(t, placeholder != ui_test_pixel(&fx->window, number, mid_x - 122, mid_y));
		tip.pending = false;
		tip.picture = ui_test_texture(&fx->host, 64, 64, UINT32_C(0xFF00FF00));
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		const int32_t preview_width = popup->bounds.right - popup->bounds.left;
		DD_EXPECT_EQ_U64(t, number, popup->popup);
		DD_EXPECT(t, loading.left == popup->bounds.left && loading.top == popup->bounds.top &&
		                 loading.right == popup->bounds.right && loading.bottom == popup->bounds.bottom);
		DD_EXPECT_NEAR(t, 201.0 * (double)scale, ((double)popup->bounds.left + popup->bounds.right) * 0.5, 1.0);
		expect_timeline_preview(t, &fx->window, popup, slider.y * scale, true);

		const draw_texture_ref ready = tip.picture;
		tip.picture = (draw_texture_ref){0};
		tip.pending = true;
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, placeholder, ui_test_pixel(&fx->window, number, mid_x, mid_y));
		DD_EXPECT_EQ_I64(t, loading.top, popup->bounds.top);
		tip.picture = ready;
		tip.pending = false;
		tip.title = dd_string_cstr("\xD7\x90\xD7\x91\xD7\x92");
		tip.anchor.x = 393.0f;
		tip.anchor.y = 2.0f;
		ui_tooltip_refresh(&v.view, ID_FIRST);
		ui_test_advance(&fx->window, 0.01);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, number, popup->popup);
		DD_EXPECT_EQ_I64(t, preview_width, popup->bounds.right - popup->bounds.left);
		DD_EXPECT_EQ_I64(t, 600, popup->bounds.right);
		DD_EXPECT(t, popup->bounds.top >= 0 && popup->bounds.bottom <= 400);
		expect_timeline_preview(t, &fx->window, popup, (tip.anchor.y + tip.anchor.height) * scale, false);
	}
	ui_test_end(fx);
}

static void test_tooltip_retarget_uses_the_parts_dwell(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(tipped_def, sizeof tipped_def / sizeof tipped_def[0]));
	if (fx == NULL)
	{
		return;
	}
	fx->heard.tooltip = dd_string_cstr("Says what it does");
	(void)ui_test_hover_control(&fx->window, &v.view, ID_FIRST);
	ui_tooltip_retarget(&v.view, ID_FIRST, -1);
	ui_test_advance(&fx->window, 0.0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));

	ui_tooltip_retarget(&v.view, ID_FIRST, 0);
	ui_test_advance(&fx->window, 0.10);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_test_advance(&fx->window, 0.50);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));

	ui_tooltip_retarget(&v.view, ID_FIRST, 0);
	ui_tooltip_retarget(&v.view, ID_FIRST, -1);
	ui_test_advance(&fx->window, 0.0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));

	ui_view_set_tooltips_enabled(&v.view, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, tooltips_open(&fx->host));
	ui_view_set_tooltips_enabled(&v.view, true);
	ui_test_advance(&fx->window, 0.0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, tooltips_open(&fx->host));
	ui_test_end(fx);
}

static void test_captured_pointer_crosses_surfaces(dd_test* t)
{
	static const ui_app_def tables = {
		.name = DD_STR("Menus"),
		.command_count = 2,
		.commands = menu_commands,
		.menus = menus,
		.menu_count = 1,
	};
	core_view v;
	ui_test_fixture* fx;
	const ui_test_popup* popup;
	const ui_popup_rt* p;
	ui_window* w;
	float x;
	float y;
	core_view_init(&v, ui_def_list_make(buttons_def, 4), "input");
	fx = core_begin(t, &tables, &v.view, 400, 300);
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	DD_EXPECT_OK(t, ui_menu_show(&v.view, MENU_CONTEXT, ID_FIRST, 0, ui_pointf(20.0f, 20.0f)));
	(void)ui_test_frame(&fx->window);
	popup = open_popup(&fx->host, (uint32_t)UI_POPUP_MENU);
	if (!DD_EXPECT(t, popup != NULL))
	{
		ui_test_end(fx);
		return;
	}
	p = ui_core_popup(w, popup->popup);
	/* A press's pointer comes in the pixels of the surface it began on; over the menu, it is the menu's. */
	x = (float)(popup->bounds.left + popup->bounds.right) * 0.5f;
	y = (float)(popup->bounds.top + popup->bounds.bottom) * 0.5f;
	(void)ui_test_move(&fx->window, x, y);
	DD_EXPECT_EQ_U64(t, popup->popup, w->pointer_surface);
	DD_EXPECT(t, p != NULL && w->hot == p->view);
	/* And from the menu's surface, over the window beyond it, the window's. */
	DD_EXPECT(t, popup->bounds.right < 390 || popup->bounds.bottom < 290);
	(void)ui_test_move_on(&fx->window, popup->popup, 390.0f - (float)popup->bounds.left,
	                      290.0f - (float)popup->bounds.top);
	DD_EXPECT_EQ_U64(t, 0, w->pointer_surface);
	DD_EXPECT(t, p == NULL || w->hot != p->view);
	ui_test_end(fx);
}

/* What a view does as it hears an edit's commit, which its loss of the keyboard brings. */
typedef struct commit_answer
{
	bool close;
	uint32_t focus; /* the control to focus; 0: none */
	uint32_t commits;
	char text[64];
} commit_answer;

static uint32_t on_commit(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	commit_answer* a = (commit_answer*)app;
	(void)reply;
	if (e->type != (uint16_t)UI_EV_COMMIT)
	{
		return UI_DEFAULT;
	}
	a->commits += 1;
	if (e->in.text.len < sizeof a->text)
	{
		memset(a->text, 0, sizeof a->text);
		if (e->in.text.len != 0)
		{
			memcpy(a->text, e->in.text.p, e->in.text.len);
		}
	}
	if (a->focus != 0)
	{
		(void)ui_focus(view, a->focus);
	}
	if (a->close)
	{
		ui_view_close(view);
	}
	return UI_DONE;
}

/* A window showing v's buttons and its edit, which has the keyboard and text typed into it. */
static ui_test_fixture* begin_typed(dd_test* t, core_view* v, commit_answer* a)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 400, 300);
	if (fx == NULL)
	{
		return NULL;
	}
	memset(a, 0, sizeof *a);
	core_view_init(v, ui_def_list_make(buttons_def, 4), "typed");
	ui_window_set_slots(fx->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v->view, on_commit, a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_focus(&v->view, ID_EDIT));
	(void)ui_test_type(&fx->window, "a");
	return fx;
}

static void test_commit_closes_the_view(dd_test* t)
{
	for (uint32_t pressed = 0; pressed < 2; ++pressed)
	{
		core_view v;
		commit_answer a;
		ui_test_fixture* fx = begin_typed(t, &v, &a);
		if (fx == NULL)
		{
			return;
		}
		const ui_window* w = fx->window.w;
		a.close = true;
		if (pressed != 0)
		{
			const ld_pointf at = ui_test_centre(&v.view, ID_FIRST);
			(void)ui_test_down(&fx->window, at.x, at.y, UI_POINTER_LEFT, 1);
		}
		else
		{
			DD_EXPECT(t, !ui_focus(&v.view, ID_FIRST));
		}
		DD_EXPECT_EQ_U64(t, 1, a.commits);
		DD_EXPECT(t, !ui_view_shown(&v.view));
		DD_EXPECT(t, w->focus == NULL && w->hot == NULL && w->capture == NULL && w->pointer_view == NULL);
		DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) == 0);
		(void)ui_test_frame(&fx->window);
		ui_test_end(fx);
	}
}

static void test_commit_moves_the_keyboard(dd_test* t)
{
	core_view v;
	commit_answer a;
	ui_test_fixture* fx = begin_typed(t, &v, &a);
	if (fx == NULL)
	{
		return;
	}
	a.focus = ID_SECOND;
	(void)ui_focus(&v.view, ID_FIRST);
	DD_EXPECT_EQ_U64(t, 1, a.commits);
	DD_EXPECT(t, (v.button[1].control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) == 0);
	ui_test_end(fx);
}

/* Hiding the control with the keyboard commits it; a view closed by that lives until the call is done. */
static uint32_t on_commit_wipe(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (e->type == (uint16_t)UI_EV_CLOSED)
	{
		memset(view, 0, view->size);
		return UI_DONE;
	}
	return on_commit(app, view, e, reply);
}

static void test_commit_closes_the_view_hidden_from(dd_test* t)
{
	core_view v;
	commit_answer a;
	ui_test_fixture* fx = begin_typed(t, &v, &a);
	if (fx == NULL)
	{
		return;
	}
	a.close = true;
	v.view.fn = on_commit_wipe;
	ui_show(&v.view, ID_EDIT, false);
	DD_EXPECT_EQ_U64(t, 1, a.commits);
	DD_EXPECT(t, v.view.def == NULL);
	ui_test_end(fx);
}

static void test_blur_keeps_a_composition(dd_test* t)
{
	static ui_def lines_def[4];
	memcpy(lines_def, buttons_def, sizeof lines_def);
	lines_def[3].style = UI_EDIT_MULTILINE;
	lines_def[3].height = 60;
	for (uint32_t lines = 0; lines < 2; ++lines)
	{
		core_view v;
		commit_answer a;
		ui_input in;
		ui_test_fixture* fx = begin_typed(t, &v, &a);
		if (fx == NULL)
		{
			return;
		}
		if (lines != 0)
		{
			ui_view_close(&v.view);
			core_view_init(&v, ui_def_list_make(lines_def, 4), "lines");
			DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, on_commit, &a));
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, ui_focus(&v.view, ID_EDIT));
			(void)ui_test_type(&fx->window, "a");
		}
		memset(&in, 0, sizeof in);
		in.kind = UI_IN_COMPOSE;
		in.text = dd_string_cstr("xy");
		in.value = 2;
		(void)ui_test_input(&fx->window, &in);
		DD_EXPECT(t, ui_focus(&v.view, ID_FIRST));
		DD_EXPECT(t, strcmp(a.text, "axy") == 0);
		DD_EXPECT(t, ui_focus(&v.view, ID_EDIT));
		(void)ui_test_type(&fx->window, "b");
		/* What was committed stays, and what is typed next comes after it. */
		DD_EXPECT_STR(t, "axyb", dd_string_make((const uint8_t*)v.edit_text, v.edit.line.len));
		ui_test_end(fx);
	}
}

static const dd_test_case input_cases[] = {
	{"press_focuses_and_holds", test_press_focuses_and_holds},
	{"press_without_focus_leaves_the_keyboard", test_press_without_focus_leaves_the_keyboard},
	{"tab_order", test_tab_order},
	{"default_buttons_and_mnemonics", test_default_buttons_and_mnemonics},
	{"context_drop_and_caption", test_context_drop_and_caption},
	{"drawn_dialog_caption", test_drawn_dialog_caption},
	{"dialog_caret_blinks", test_dialog_caret_blinks},
	{"tooltip", test_tooltip},
	{"tooltip_columns", test_tooltip_columns},
	{"tooltip_reflow", test_tooltip_reflow},
	{"tooltip_follows_the_pointer", test_tooltip_follows_the_pointer},
	{"tooltip_refreshes_with_a_picture", test_tooltip_refreshes_with_a_picture},
	{"timeline_tooltip", test_timeline_tooltip},
	{"tooltip_retarget_uses_the_parts_dwell", test_tooltip_retarget_uses_the_parts_dwell},
	{"drop_effects", test_drop_effects},
	{"captured_pointer_crosses_surfaces", test_captured_pointer_crosses_surfaces},
	{"commit_closes_the_view", test_commit_closes_the_view},
	{"commit_moves_the_keyboard", test_commit_moves_the_keyboard},
	{"commit_closes_the_view_hidden_from", test_commit_closes_the_view_hidden_from},
	{"blur_keeps_a_composition", test_blur_keeps_a_composition},
};

const dd_test_suite ui_core_input_suite = {"core_input", input_cases, sizeof input_cases / sizeof input_cases[0]};

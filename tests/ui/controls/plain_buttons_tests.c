// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 1's buttons suite: buttons in every style - push, primary, a command's, toggle, split, menu, icon,
// flat and link - checks, radios, switches and sliders, by the pointer, the keys, their letters and the agent, and
// their snapshot.

#include "ui_tests.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_plain_buttons_suite;

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

typedef struct buttons_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
} buttons_node;

static buttons_node buttons_find(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	buttons_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = name != NULL ? ui_test_node(s, role, name) : ui_test_node_of(s, view->index, id);
	if (n != NULL)
	{
		dd_string text = ui_snapshot_string(s, n->name);
		size_t len = text.len < sizeof out.name - 1 ? text.len : sizeof out.name - 1;
		out.found = true;
		out.node = *n;
		if (len != 0)
		{
			memcpy(out.name, text.p, len);
		}
		out.name[len] = '\0';
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static bool buttons_click_node(ui_test_fixture* fx, const buttons_node* n)
{
	if (!n->found)
	{
		return false;
	}
	return ui_test_click_on(&fx->window, n->node.surface, (float)n->node.x + (float)n->node.width * 0.5f,
	                        (float)n->node.y + (float)n->node.height * 0.5f);
}

static ui_action buttons_action(const ui_view* view, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	return a;
}

/* An open popup of the host's of a kind, or null. */
static const ui_test_popup* buttons_popup(const ui_test_fixture* fx, uint32_t kind)
{
	for (size_t i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (fx->host.popups[i].open && fx->host.popups[i].kind == kind)
		{
			return &fx->host.popups[i];
		}
	}
	return NULL;
}

/* What the last event of a type held, or what no event holds where none was heard. */
static int64_t buttons_last_value(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->value : INT64_MIN;
}

static double buttons_last_number(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->number : -1.0e300;
}

static uint32_t buttons_last_via(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->via : UINT32_MAX;
}

/* ---- The tables and the view ---------------------------------------------------------------------------------- */

enum
{
	CMD_SAVE = 100,
	CMD_BOLD,
	CMD_OFF,
	MENU_MORE = 10
};

enum
{
	ID_PUSH = 1,
	ID_PRIMARY,
	ID_SAVE,
	ID_TOGGLE,
	ID_SPLIT,
	ID_MENU,
	ID_ICON_BUTTON,
	ID_FLAT,
	ID_LINK_BUTTON,
	ID_CHECK,
	ID_RADIO,
	ID_ONE,
	ID_TWO,
	ID_THREE,
	ID_ONOFF,
	ID_SLIDER,
	ID_STEPPED,
	ID_COMPACT_MENU
};

static const ui_command buttons_commands[] = {
	{.id = CMD_SAVE, .text = DD_STR("&Save"), .name = DD_STR("file_save"), .keys = {UI_MOD_CTRL | 'S'}},
	{.id = CMD_BOLD, .text = DD_STR("&Bold"), .name = DD_STR("bold"), .flags = UI_COMMAND_CHECKABLE},
	{.id = CMD_OFF, .text = DD_STR("Off"), .name = DD_STR("off")},
};

static const ui_menu_entry more_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_SAVE},
	{.kind = UI_MENU_COMMAND, .command = CMD_BOLD},
};

static const ui_menu buttons_menus[] = {
	{.id = MENU_MORE, .text = DD_STR("More"), .entries = more_entries, .entry_count = 2},
};

/* The tables, their command states in states. */
static ui_app_def buttons_tables(dd_slice_u8 states)
{
	ui_app_def tables;
	memset(&tables, 0, sizeof tables);
	tables.name = dd_string_cstr("Buttons");
	tables.commands = buttons_commands;
	tables.command_count = (uint32_t)(sizeof buttons_commands / sizeof buttons_commands[0]);
	tables.command_states = states.len >= tables.command_count ? states.p : NULL;
	tables.menus = buttons_menus;
	tables.menu_count = 1;
	return tables;
}

typedef struct buttons_view
{
	ui_view view;
	ui_box_state caption;
	ui_button_state push;
	ui_button_state primary;
	ui_button_state save;
	ui_button_state toggle;
	ui_button_state split;
	ui_button_state menu;
	ui_button_state compact_menu;
	ui_button_state icon;
	ui_button_state flat;
	ui_button_state link;
	ui_check_state check;
	ui_radio_state radio;
	ui_check_state onoff;
	ui_slider_state slider;
	ui_slider_state stepped;
} buttons_view;

static const ui_def buttons_defs[] = {
	{.kind = UI_COLUMN, .children = 14, .pad = 8, .gap = 6},
	{.kind = UI_BUTTON,
     .id = ID_PUSH,
     .state = offsetof(buttons_view, push),
     .align = UI_ALIGN_START,
     .text = DD_STR("&Push")},
	{.kind = UI_BUTTON,
     .id = ID_PRIMARY,
     .state = offsetof(buttons_view, primary),
     .align = UI_ALIGN_START,
     .flags = UI_PRIMARY,
     .text = DD_STR("OK")},
	{.kind = UI_BUTTON,
     .id = ID_SAVE,
     .state = offsetof(buttons_view, save),
     .align = UI_ALIGN_START,
     .command = CMD_SAVE},
	{.kind = UI_BUTTON,
     .id = ID_TOGGLE,
     .state = offsetof(buttons_view, toggle),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_TOGGLE,
     .text = DD_STR("Toggle")},
	{.kind = UI_BUTTON,
     .id = ID_SPLIT,
     .state = offsetof(buttons_view, split),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_SPLIT,
     .group = MENU_MORE,
     .text = DD_STR("Split")},
	{.kind = UI_BUTTON,
     .id = ID_MENU,
     .state = offsetof(buttons_view, menu),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_MENU,
     .group = MENU_MORE,
     .text = DD_STR("Menu")},
	{.kind = UI_BUTTON,
     .id = ID_ICON_BUTTON,
     .state = offsetof(buttons_view, icon),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_ICON,
     .icon = 0xE002,
     .text = DD_STR("Icon")},
	{.kind = UI_BUTTON,
     .id = ID_FLAT,
     .state = offsetof(buttons_view, flat),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_FLAT,
     .text = DD_STR("Flat")},
	{.kind = UI_BUTTON,
     .id = ID_LINK_BUTTON,
     .state = offsetof(buttons_view, link),
     .align = UI_ALIGN_START,
     .style = UI_BUTTON_LINK,
     .text = DD_STR("Link")},
	{.kind = UI_CHECK,
     .id = ID_CHECK,
     .state = offsetof(buttons_view, check),
     .align = UI_ALIGN_START,
     .text = DD_STR("&Remember")},
	{.kind = UI_RADIO, .id = ID_RADIO, .children = 3, .state = offsetof(buttons_view, radio), .align = UI_ALIGN_START},
	{.kind = UI_LABEL, .id = ID_ONE, .text = DD_STR("One")},
	{.kind = UI_LABEL, .id = ID_TWO, .text = DD_STR("Two"), .flags = UI_DISABLED},
	{.kind = UI_LABEL, .id = ID_THREE, .text = DD_STR("&Three")},
	{.kind = UI_CHECK,
     .id = ID_ONOFF,
     .style = UI_CHECK_SWITCH,
     .state = offsetof(buttons_view, onoff),
     .align = UI_ALIGN_START,
     .text = DD_STR("&Wi-Fi")},
	{.kind = UI_SLIDER,
     .id = ID_SLIDER,
     .state = offsetof(buttons_view, slider),
     .align = UI_ALIGN_START,
     .width = 200},
	{.kind = UI_SLIDER,
     .id = ID_STEPPED,
     .state = offsetof(buttons_view, stepped),
     .align = UI_ALIGN_START,
     .width = 200,
     .min = 0.0,
     .max = 10.0,
     .step = 2.5},
};

static void buttons_init(buttons_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = buttons_defs;
	v->view.count = (uint32_t)(sizeof buttons_defs / sizeof buttons_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("buttons");
	v->radio.value = ID_ONE;
}

/* A fixture tall enough for the whole view, active, its tables tables, showing view. */
static ui_test_fixture* buttons_begin(dd_test* t, const ui_app_def* tables, ui_view* view)
{
	ld_size size = {640, 800};
	ui_test_fixture* fx = ui_test_begin(t, tables, size, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	ui_test_activate(&fx->window, true);
	if (!DD_EXPECT_OK(t, ui_test_show(fx, view)))
	{
		ui_test_end(fx);
		return NULL;
	}
	return fx;
}

/* ---- Buttons -------------------------------------------------------------------------------------------------- */

/* A disabled status command must not disappear when the theme's disabled ink matches the bar. */
static void test_button_contrast(dd_test* t)
{
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 1, .flags = UI_CHROME, .state = offsetof(buttons_view, caption)},
		{.kind = UI_BUTTON,
	     .id = ID_PUSH,
	     .style = UI_BUTTON_FLAT,
	     .flags = UI_DISABLED,
	     .state = offsetof(buttons_view, push),
	     .text = DD_STR("Save")},
	};
	buttons_view v;
	buttons_init(&v);
	v.view.def = defs;
	v.view.count = 2;
	ui_test_fixture* fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL) return;
	for (int i = 0; i < 2; ++i)
	{
		ui_theme theme;
		ui_theme_defaults(i == 0, &theme);
		theme.chrome = theme.text_disabled = i == 0 ? 0xFF202020u : 0xFFE0E0E0u;
		ui_window_set_theme(fx->window.w, &theme);
		(void)ui_test_frame(&fx->window);
		bool visible = false;
		for (int y = 0; y < (int)v.push.control.bounds.height; ++y)
		{
			for (int x = 0; x < 640; ++x)
			{
				const uint32_t channel = ui_test_pixel(&fx->window, 0, x, y) & 255u;
				if (i == 0 ? channel > 96u : channel < 160u) visible = true;
			}
		}
		DD_EXPECT(t, visible);
	}
	ui_test_end(fx);
}

static void test_button_press(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_PUSH);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	h = ui_test_last(&fx->heard, UI_EV_PRESS);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_PUSH, h->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_POINTER, h->via);
	}
	ui_test_end(fx);
}

static void test_button_press_let_go_outside(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ld_pointf p;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	p = ui_test_centre(&v.view, ID_PUSH);
	(void)ui_test_move(&fx->window, p.x, p.y);
	(void)ui_test_down(&fx->window, p.x, p.y, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, (v.push.control.live & UI_PRESSED) != 0);
	(void)ui_test_move(&fx->window, 600.0f, p.y);
	(void)ui_test_up(&fx->window, 600.0f, p.y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, (v.push.control.live & UI_PRESSED) == 0);
	ui_test_end(fx);
}

static void test_button_keys(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_PUSH));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_PRESS));
	/* A key held down does not press again. */
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, UI_MOD_REPEAT);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_PRESS));
	ui_test_end(fx);
}

static void test_button_runs_its_command(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_SAVE);
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, CMD_SAVE, h->id);
	}
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PRESS));
	n = buttons_find(fx, &v.view, ID_SAVE, 0, NULL);
	DD_EXPECT_STR(t, "Save", dd_string_cstr(n.name));
	DD_EXPECT_EQ_U64(t, CMD_SAVE, n.node.command);
	ui_test_end(fx);
}

static void test_button_follows_its_command_state(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	ui_action a;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	states[0] = UI_COMMAND_DISABLED;
	ui_commands_changed(fx->window.w);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_click_control(&fx->window, &v.view, ID_SAVE);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	n = buttons_find(fx, &v.view, ID_SAVE, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_DISABLED) != 0);
	a = buttons_action(&v.view, UI_DO_PRESS, ID_SAVE);
	DD_EXPECT(t, ui_window_act(fx->window.w, &a) != DD_OK);
	states[0] = 0;
	ui_commands_changed(fx->window.w);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	ui_test_end(fx);
}

static void test_toggle_button(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	ui_action a;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_TOGGLE);
	h = ui_test_last(&fx->heard, UI_EV_TOGGLE);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_I64(t, 1, h->value);
	}
	DD_EXPECT_EQ_U64(t, 1, v.toggle.checked);
	n = buttons_find(fx, &v.view, ID_TOGGLE, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_TOGGLE_BUTTON, n.node.role);
	DD_EXPECT(t, (n.node.state & UI_STATE_CHECKED) != 0);
	(void)ui_test_click_control(&fx->window, &v.view, ID_TOGGLE);
	DD_EXPECT_EQ_U64(t, 0, v.toggle.checked);
	a = buttons_action(&v.view, UI_DO_TOGGLE, ID_TOGGLE);
	a.number = 1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, v.toggle.checked);
	/* Asked for the state it has, it stays. */
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 3, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	ui_test_end(fx);
}

static void test_split_button(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	buttons_init(&v);
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_SPLIT);
	(void)ui_test_click(&fx->window, r.x + r.width - 6.0f, r.y + r.height * 0.5f);
	DD_EXPECT(t, buttons_popup(fx, UI_POPUP_MENU) != NULL);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PRESS));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, buttons_popup(fx, UI_POPUP_MENU) == NULL);
	(void)ui_test_click(&fx->window, r.x + 10.0f, r.y + r.height * 0.5f);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	ui_test_end(fx);
}

static void test_menu_button_opens_its_menu(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_MENU);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, buttons_popup(fx, UI_POPUP_MENU) != NULL);
	n = buttons_find(fx, &v.view, ID_MENU, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_MENU_BUTTON, n.node.role);
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDED) != 0);
	/* Its menu's rows run their commands for the view the button is in. */
	n = buttons_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Save");
	DD_EXPECT(t, buttons_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT(t, buttons_popup(fx, UI_POPUP_MENU) == NULL);
	ui_test_end(fx);
}

static void test_compact_menu_keeps_name_and_action(dd_test* t)
{
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 6},
		{.kind = UI_BUTTON,
	     .id = ID_MENU,
	     .state = offsetof(buttons_view, menu),
	     .align = UI_ALIGN_START,
	     .style = UI_BUTTON_MENU,
	     .group = MENU_MORE,
	     .icon = 0xE002,
	     .text = DD_STR("Menu")},
		{.kind = UI_BUTTON,
	     .id = ID_COMPACT_MENU,
	     .state = offsetof(buttons_view, compact_menu),
	     .align = UI_ALIGN_START,
	     .style = UI_BUTTON_MENU,
	     .group = MENU_MORE,
	     .icon = 0xE002,
	     .flags = UI_BUTTON_ICON_ONLY,
	     .text = DD_STR("Menu")},
	};
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	buttons_init(&v);
	v.view.def = defs;
	v.view.count = (uint32_t)(sizeof defs / sizeof defs[0]);
	ui_test_fixture* fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, v.compact_menu.control.bounds.width < v.menu.control.bounds.width);
	(void)ui_test_click_control(&fx->window, &v.view, ID_COMPACT_MENU);
	(void)ui_test_frame(&fx->window);
	buttons_node n = buttons_find(fx, &v.view, ID_COMPACT_MENU, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_MENU_BUTTON, n.node.role);
	DD_EXPECT(t, strcmp(n.name, "Menu") == 0);
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDED) != 0);
	n = buttons_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Save");
	DD_EXPECT(t, buttons_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	ui_test_end(fx);
}

static void test_button_roles(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = buttons_find(fx, &v.view, ID_PRIMARY, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_BUTTON, n.node.role);
	DD_EXPECT(t, (n.node.state & UI_STATE_PRIMARY) != 0);
	n = buttons_find(fx, &v.view, ID_SPLIT, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_SPLIT_BUTTON, n.node.role);
	n = buttons_find(fx, &v.view, ID_LINK_BUTTON, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_LINK, n.node.role);
	n = buttons_find(fx, &v.view, ID_ICON_BUTTON, 0, NULL);
	DD_EXPECT_STR(t, "Icon", dd_string_cstr(n.name));
	/* An icon button is square, as tall as a control. */
	DD_EXPECT_NEAR(t, 28.0, (double)ui_test_rect(&v.view, ID_ICON_BUTTON).width, 0.5);
	ui_test_end(fx);
}

/* ---- Checks, radios and switches ------------------------------------------------------------------------------ */

static void test_wrapped_choices(dd_test* t)
{
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .gap = 4},
		{.kind = UI_CHECK,
	     .id = ID_CHECK,
	     .max_width = 110,
	     .state = offsetof(buttons_view, check),
	     .text = DD_STR("Remember this choice when opening another folder")},
		{.kind = UI_RADIO, .id = ID_RADIO, .max_width = 110, .children = 2, .state = offsetof(buttons_view, radio)},
		{.kind = UI_LABEL, .id = ID_ONE, .text = DD_STR("Remember this choice when opening another folder")},
		{.kind = UI_LABEL, .id = ID_TWO, .text = DD_STR("Never")},
	};
	buttons_view v;
	buttons_init(&v);
	v.view.def = defs;
	v.view.count = (uint32_t)(sizeof defs / sizeof defs[0]);
	ui_test_fixture* fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_frame(&fx->window);
	const ld_rectf check = v.check.control.bounds;
	const ld_rectf radio = v.radio.control.bounds;
	DD_EXPECT(t, check.height > 32.0f && radio.height > check.height);
	(void)ui_test_click(&fx->window, check.x + 40.0f, check.y + check.height - 2.0f);
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	const buttons_node last = buttons_find(fx, &v.view, 0, UI_ROLE_RADIO, "Never");
	DD_EXPECT(t, last.found && (float)last.node.y >= radio.y + check.height);
	DD_EXPECT(t, buttons_click_node(fx, &last));
	DD_EXPECT_EQ_U64(t, ID_TWO, v.radio.value);
	ui_test_end(fx);
}

static void test_check_toggles(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_CHECK);
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	h = ui_test_last(&fx->heard, UI_EV_TOGGLE);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_I64(t, UI_CHECK_ON, h->value);
		DD_EXPECT_EQ_U64(t, ID_CHECK, h->id);
	}
	n = buttons_find(fx, &v.view, ID_CHECK, 0, NULL);
	DD_EXPECT_STR(t, "Remember", dd_string_cstr(n.name));
	DD_EXPECT(t, (n.node.state & (UI_STATE_CHECKABLE | UI_STATE_CHECKED)) == (UI_STATE_CHECKABLE | UI_STATE_CHECKED));
	DD_EXPECT(t, ui_focus(&v.view, ID_CHECK));
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
	DD_EXPECT_EQ_U64(t, UI_CHECK_OFF, v.check.value);
	v.check.value = UI_CHECK_MIXED;
	ui_update(&v.view, ID_CHECK);
	(void)ui_test_frame(&fx->window);
	n = buttons_find(fx, &v.view, ID_CHECK, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_MIXED) != 0);
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	ui_test_end(fx);
}

static void test_check_by_the_agent(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ui_action a;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = buttons_action(&v.view, UI_DO_TOGGLE, ID_CHECK);
	a.number = 1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	a.number = -1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, UI_CHECK_OFF, v.check.value);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	DD_EXPECT_EQ_U64(t, UI_VIA_TEST, buttons_last_via(&fx->heard, UI_EV_TOGGLE));
	ui_test_end(fx);
}

/* Sources that are rows of their own, one of them chosen: three of a repeat, then one after it. */
typedef struct sources_view
{
	ui_view view;
	ui_repeat_state repeat;
	ui_check_state sources[3];
	ui_check_state other;
	ui_check_state apart; /* a group of its own */
	ui_button_state before;
	ui_button_state after;
	ui_test_recorder* heard;
} sources_view;

enum
{
	ID_BEFORE = 1,
	ID_SOURCES,
	ID_SOURCE,
	ID_OTHER,
	ID_APART,
	ID_AFTER,
	SOURCES_GROUP = 1
};

static const ui_def sources_defs[] = {
	{.kind = UI_COLUMN, .children = 5, .gap = 4},
	{.kind = UI_BUTTON, .id = ID_BEFORE, .text = DD_STR("Before"), .state = offsetof(sources_view, before)},
	{.kind = UI_REPEAT,
     .id = ID_SOURCES,
     .children = 1,
     .state = offsetof(sources_view, repeat),
     .extra = offsetof(sources_view, sources),
     .extra_capacity = sizeof(((sources_view*)0)->sources),
     .stride = sizeof(ui_check_state)},
	{.kind = UI_CHECK,
     .id = ID_SOURCE,
     .style = UI_CHECK_RADIO,
     .group = SOURCES_GROUP,
     .text = DD_STR("Source"),
     .state = offsetof(sources_view, sources)},
	{.kind = UI_CHECK,
     .id = ID_OTHER,
     .style = UI_CHECK_RADIO,
     .group = SOURCES_GROUP,
     .text = DD_STR("Other"),
     .state = offsetof(sources_view, other)},
	{.kind = UI_CHECK,
     .id = ID_APART,
     .style = UI_CHECK_RADIO,
     .group = SOURCES_GROUP + 1,
     .text = DD_STR("Apart"),
     .state = offsetof(sources_view, apart)},
	{.kind = UI_BUTTON, .id = ID_AFTER, .text = DD_STR("After"), .state = offsetof(sources_view, after)},
};

static uint32_t sources_event(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	sources_view* v = (sources_view*)app;
	if (e->type == UI_EV_TOGGLE && e->id != ID_APART)
	{
		for (uint32_t i = 0; i < 3; ++i)
		{
			v->sources[i].value = e->id == ID_SOURCE && e->item == i ? UI_CHECK_ON : UI_CHECK_OFF;
		}
		v->other.value = e->id == ID_OTHER ? UI_CHECK_ON : UI_CHECK_OFF;
		ui_update_view(view);
	}
	return ui_test_record(v->heard, view, e, reply);
}

static ui_test_fixture* sources_begin(dd_test* t, sources_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = sources_defs;
	v->view.count = (uint32_t)(sizeof sources_defs / sizeof sources_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("sources");
	v->repeat.count = 3;
	v->sources[1].value = UI_CHECK_ON;
	ui_test_fixture* fx = buttons_begin(t, NULL, &v->view);
	if (fx == NULL)
	{
		return NULL;
	}
	v->heard = &fx->heard;
	if (!DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v->view, sources_event, v)))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

/* The one that is chosen, 3 the one after the repeat; UINT32_MAX for none, or more than one. */
static uint32_t sources_chosen(const sources_view* v)
{
	uint32_t chosen = UINT32_MAX;
	uint32_t count = 0;
	for (uint32_t i = 0; i < 4; ++i)
	{
		if ((i < 3 ? v->sources[i].value : v->other.value) == UI_CHECK_ON)
		{
			chosen = i;
			count += 1;
		}
	}
	return count == 1 ? chosen : UINT32_MAX;
}

static bool sources_focused(const ui_control* c)
{
	return (c->live & UI_FOCUSED) != 0;
}

/* A press chooses, and pressing what is chosen leaves it so, with nothing to hear. */
static void test_radio_check_presses(dd_test* t)
{
	sources_view v;
	ui_test_fixture* fx = sources_begin(t, &v);
	if (fx == NULL)
	{
		return;
	}
	for (int i = 0; i < 2; ++i)
	{
		(void)ui_test_click_control(&fx->window, &v.view, ID_OTHER);
		DD_EXPECT_EQ_U64(t, 3, sources_chosen(&v));
		DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	}
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
	DD_EXPECT_EQ_U64(t, 3, sources_chosen(&v));
	(void)ui_test_frame(&fx->window);
	const buttons_node n = buttons_find(fx, &v.view, ID_OTHER, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_RADIO, n.node.role);
	DD_EXPECT(t, (n.node.state & UI_STATE_CHECKED) != 0);
	ui_action a = buttons_action(&v.view, UI_DO_TOGGLE, ID_OTHER);
	a.number = 0.0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a.number = -1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 3, sources_chosen(&v));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	ui_test_end(fx);
}

/* The arrows choose through the repeat and what follows it, round its ends, past one that is disabled, and never into
   the next group. */
static void test_radio_check_arrows(dd_test* t)
{
	sources_view v;
	ui_test_fixture* fx = sources_begin(t, &v);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_OTHER);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 0, sources_chosen(&v));
	DD_EXPECT(t, sources_focused(&v.sources[0].control));
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 1, sources_chosen(&v));
	(void)ui_test_key(&fx->window, UI_KEY_LEFT, 0);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, 3, sources_chosen(&v));
	DD_EXPECT(t, sources_focused(&v.other.control));
	v.sources[2].control.flags |= UI_DISABLED;
	ui_update_view(&v.view);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, 1, sources_chosen(&v));
	DD_EXPECT_EQ_U64(t, UI_CHECK_OFF, v.apart.value);
	/* A group of one has nowhere to go, but is chosen. */
	DD_EXPECT(t, ui_focus(&v.view, ID_APART));
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.apart.value);
	DD_EXPECT(t, sources_focused(&v.apart.control));
	DD_EXPECT_EQ_U64(t, 1, sources_chosen(&v));
	ui_test_end(fx);
}

/* Tab comes to a group once, at what is chosen or else its first, and leaves it whole. */
static void test_radio_check_tab(dd_test* t)
{
	sources_view v;
	ui_test_fixture* fx = sources_begin(t, &v);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_BEFORE));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT(t, sources_focused(&v.sources[1].control));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT(t, sources_focused(&v.apart.control));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT(t, sources_focused(&v.after.control));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_SHIFT);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_SHIFT);
	DD_EXPECT(t, sources_focused(&v.sources[1].control));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_SHIFT);
	DD_EXPECT(t, sources_focused(&v.before.control));
	v.sources[1].value = UI_CHECK_OFF;
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT(t, sources_focused(&v.sources[0].control));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	ui_test_end(fx);
}

static void test_radio_chooses(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = buttons_find(fx, &v.view, 0, UI_ROLE_RADIO, "One");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_CHECKED) != 0);
	n = buttons_find(fx, &v.view, 0, UI_ROLE_RADIO, "Three");
	DD_EXPECT(t, buttons_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_I64(t, ID_THREE, h->value);
		DD_EXPECT_EQ_U64(t, ID_RADIO, h->id);
	}
	/* A choice that is disabled is not chosen. */
	n = buttons_find(fx, &v.view, 0, UI_ROLE_RADIO, "Two");
	DD_EXPECT(t, (n.node.state & UI_STATE_DISABLED) != 0);
	(void)buttons_click_node(fx, &n);
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_SELECT));
	ui_test_end(fx);
}

static void test_radio_keys(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_RADIO));
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, ID_ONE, v.radio.value);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	DD_EXPECT_EQ_U64(t, 3, ui_test_count(&fx->heard, UI_EV_SELECT));
	ui_test_end(fx);
}

static void test_radio_by_the_agent(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ui_action a;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = buttons_action(&v.view, UI_DO_SELECT, ID_RADIO);
	a.key = ID_THREE;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	a.key = ID_TWO;
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	a.key = 99;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	ui_test_end(fx);
}

static void test_onoff(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ui_action a;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_ONOFF);
	DD_EXPECT_EQ_U64(t, 1, v.onoff.value);
	DD_EXPECT_EQ_I64(t, 1, buttons_last_value(&fx->heard, UI_EV_TOGGLE));
	ui_test_advance(&fx->window, 0.5);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 1.0, (double)v.onoff.knob, 1e-3);
	DD_EXPECT(t, ui_focus(&v.view, ID_ONOFF));
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TOGGLE));
	(void)ui_test_key(&fx->window, UI_KEY_LEFT, 0);
	DD_EXPECT_EQ_U64(t, 0, v.onoff.value);
	a = buttons_action(&v.view, UI_DO_TOGGLE, ID_ONOFF);
	a.number = -1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, v.onoff.value);
	n = buttons_find(fx, &v.view, ID_ONOFF, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_SWITCH, n.node.role);
	DD_EXPECT(t, (n.node.state & UI_STATE_CHECKED) != 0);
	ui_test_end(fx);
}

/* ---- Sliders -------------------------------------------------------------------------------------------------- */

static void test_slider_drags(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	ld_pointf from;
	ld_pointf to;
	const ui_test_heard* h;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_SLIDER);
	/* The thumb's centre runs from half a thumb in from either end. */
	from.x = r.x + 8.0f;
	from.y = r.y + r.height * 0.5f;
	to.x = r.x + r.width + 40.0f;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 5);
	DD_EXPECT_NEAR(t, 1.0, v.slider.value, 1e-9);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 1);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	h = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_NEAR(t, 1.0, h->number, 1e-9);
	}
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_click(&fx->window, r.x + r.width * 0.5f, from.y);
	DD_EXPECT_NEAR(t, 0.5, v.slider.value, 0.02);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static uint32_t slider_update_on_change(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	ui_test_fixture* fx = (ui_test_fixture*)ctx;
	if (e->type == UI_EV_CHANGE && e->id == ID_SLIDER)
	{
		ui_update(view, 0);
	}
	return ui_test_record(&fx->heard, view, e, reply);
}

static void test_slider_drag_keeps_tracking_across_ui_update(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	ld_pointf from;
	ld_pointf to;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.view.fn = slider_update_on_change;
	v.view.app = fx;
	r = ui_test_rect(&v.view, ID_SLIDER);
	from.x = r.x + 8.0f;
	from.y = r.y + r.height * 0.5f;
	to.x = r.x + r.width - 8.0f;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 6);
	DD_EXPECT_NEAR(t, 1.0, v.slider.value, 1e-9);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 2);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static void test_slider_keys_take_its_steps(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_STEPPED));
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_NEAR(t, 2.5, v.stepped.value, 1e-9);
	DD_EXPECT_NEAR(t, 2.5, buttons_last_number(&fx->heard, UI_EV_COMMIT), 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_NEAR(t, 10.0, v.stepped.value, 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_HOME, 0);
	DD_EXPECT_NEAR(t, 0.0, v.stepped.value, 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_PAGE_UP, 0);
	DD_EXPECT_NEAR(t, 10.0, v.stepped.value, 1e-9);
	ui_test_end(fx);
}

static void test_slider_by_the_agent(dd_test* t)
{
	buttons_view v;
	ui_test_fixture* fx;
	ui_action a;
	buttons_node n;
	buttons_init(&v);
	fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = buttons_action(&v.view, UI_DO_SET_VALUE, ID_STEPPED);
	a.number = 3.3;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 2.5, v.stepped.value, 1e-9);
	a.number = nan("");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	n = buttons_find(fx, &v.view, ID_STEPPED, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_SLIDER, n.node.role);
	DD_EXPECT_NEAR(t, 2.5, n.node.value, 1e-9);
	DD_EXPECT_NEAR(t, 10.0, n.node.max, 1e-9);
	DD_EXPECT(t, (n.node.actions & UI_CAN_SET_VALUE) != 0);
	ui_test_end(fx);
}

/* ---- Letters -------------------------------------------------------------------------------------------------- */

static void test_buttons_mnemonics(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	buttons_init(&v);
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* Alt and the letter a label marks: a button is pressed, a command's button runs it, a check and a switch turn
	   over, and a radio's choice is taken. */
	(void)ui_test_key(&fx->window, 'P', UI_MOD_ALT);
	h = ui_test_last(&fx->heard, UI_EV_PRESS);
	DD_EXPECT(t, h != NULL && h->id == ID_PUSH);
	(void)ui_test_key(&fx->window, 'S', UI_MOD_ALT);
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == CMD_SAVE);
	(void)ui_test_key(&fx->window, 'R', UI_MOD_ALT);
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	(void)ui_test_key(&fx->window, 'W', UI_MOD_ALT);
	DD_EXPECT_EQ_U64(t, 1, v.onoff.value);
	(void)ui_test_key(&fx->window, 'T', UI_MOD_ALT);
	DD_EXPECT_EQ_U64(t, ID_THREE, v.radio.value);
	ui_test_end(fx);
}

static void test_button_icon_override(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	buttons_init(&v);
	ui_test_fixture* fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	const uint64_t original = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	v.icon.icon = 'X';
	ui_update(&v.view, ID_ICON_BUTTON);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, original != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	v.icon.icon = 0;
	ui_update(&v.view, ID_ICON_BUTTON);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, original, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	ui_test_end(fx);
}

/* A label with no room to be read gives way to its icon alone; one with room is painted. */
static void test_narrow_button_paints_only_its_icon(dd_test* t)
{
	for (int narrow = 0; narrow < 2; ++narrow)
	{
		const ui_def defs[] = {
			{.kind = UI_COLUMN, .children = 1, .pad = 8},
			{.kind = UI_BUTTON,
		     .id = ID_FLAT,
		     .state = offsetof(buttons_view, flat),
		     .align = UI_ALIGN_START,
		     .style = UI_BUTTON_FLAT,
		     .width = narrow != 0 ? 40 : 160,
		     .icon = 0xE002,
		     .text = DD_STR("Go to file")},
		};
		uint8_t states[3] = {0, 0, 0};
		ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
		buttons_view v;
		buttons_init(&v);
		v.view.def = defs;
		v.view.count = (uint32_t)(sizeof defs / sizeof defs[0]);
		ui_test_fixture* fx = buttons_begin(t, &tables, &v.view);
		if (fx == NULL)
		{
			return;
		}
		const uint64_t labelled = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
		v.flat.control.flags |= UI_BUTTON_ICON_ONLY;
		ui_update(&v.view, ID_FLAT);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, (labelled == ui_test_image_hash(ui_test_pixels(&fx->window, 0))) == (narrow != 0));
		ui_test_end(fx);
	}
}

static void test_caption_button_follows_window_state(dd_test* t)
{
	static const ui_def caption[] = {
		{.kind = UI_ROW, .children = 1, .state = offsetof(buttons_view, caption), .flags = UI_CAPTION},
		{.kind = UI_BUTTON,
	     .id = ID_ICON_BUTTON,
	     .state = offsetof(buttons_view, icon),
	     .icon = 'M',
	     .command = UI_CMD_MAXIMISE,
	     .style = UI_BUTTON_ICON,
	     .flags = UI_NO_FOCUS,
	     .restore_icon = 'R'},
	};
	buttons_view v;
	buttons_init(&v);
	v.view.def = caption;
	v.view.count = (uint32_t)(sizeof caption / sizeof caption[0]);
	ui_test_fixture* fx = buttons_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	const uint64_t original = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	const ld_pointf centre = ui_test_centre(&v.view, ID_ICON_BUTTON);
	const ld_point at = {(int32_t)centre.x, (int32_t)centre.y};
	buttons_node node = buttons_find(fx, &v.view, ID_ICON_BUTTON, 0, NULL);
	DD_EXPECT(t, node.found && strcmp(node.name, "Maximise") == 0);
	fx->host.window_state |= UI_WINDOW_MAXIMISED;
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, original != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	node = buttons_find(fx, &v.view, ID_ICON_BUTTON, 0, NULL);
	DD_EXPECT(t, node.found && strcmp(node.name, "Restore") == 0);
	DD_EXPECT_EQ_U64(t, UI_HIT_MAXIMISE, ui_window_hit(fx->window.w, at));
	fx->host.window_state &= ~(uint32_t)UI_WINDOW_MAXIMISED;
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, original, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	node = buttons_find(fx, &v.view, ID_ICON_BUTTON, 0, NULL);
	DD_EXPECT(t, node.found && strcmp(node.name, "Maximise") == 0);
	ui_test_end(fx);
}

static void test_buttons_golden(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables = buttons_tables(dd_slice_of(states, sizeof states));
	buttons_view v;
	ui_test_fixture* fx;
	ui_theme light;
	buttons_init(&v);
	v.check.value = UI_CHECK_ON;
	v.onoff.value = 1;
	v.slider.value = 0.3;
	v.toggle.checked = 1;
	fx = buttons_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_golden(t, "plain_buttons_dark", ui_test_pixels(&fx->window, 0));
	ui_theme_defaults(false, &light);
	ui_window_set_theme(fx->window.w, &light);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_golden(t, "plain_buttons_light", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case buttons_cases[] = {
	{"button_contrast", test_button_contrast},
	{"button_press", test_button_press},
	{"button_press_let_go_outside", test_button_press_let_go_outside},
	{"button_keys", test_button_keys},
	{"button_runs_its_command", test_button_runs_its_command},
	{"button_follows_its_command_state", test_button_follows_its_command_state},
	{"toggle_button", test_toggle_button},
	{"split_button", test_split_button},
	{"menu_button_opens_its_menu", test_menu_button_opens_its_menu},
	{"compact_menu_keeps_name_and_action", test_compact_menu_keeps_name_and_action},
	{"button_roles", test_button_roles},
	{"button_icon_override", test_button_icon_override},
	{"narrow_button_paints_only_its_icon", test_narrow_button_paints_only_its_icon},
	{"caption_button_follows_window_state", test_caption_button_follows_window_state},
	{"wrapped_choices", test_wrapped_choices},
	{"check_toggles", test_check_toggles},
	{"check_by_the_agent", test_check_by_the_agent},
	{"radio_check_presses", test_radio_check_presses},
	{"radio_check_arrows", test_radio_check_arrows},
	{"radio_check_tab", test_radio_check_tab},
	{"radio_chooses", test_radio_chooses},
	{"radio_keys", test_radio_keys},
	{"radio_by_the_agent", test_radio_by_the_agent},
	{"onoff", test_onoff},
	{"slider_drags", test_slider_drags},
	{"slider_drag_keeps_tracking_across_ui_update", test_slider_drag_keeps_tracking_across_ui_update},
	{"slider_keys_take_its_steps", test_slider_keys_take_its_steps},
	{"slider_by_the_agent", test_slider_by_the_agent},
	{"buttons_mnemonics", test_buttons_mnemonics},
	{"buttons_golden", test_buttons_golden},
};

const dd_test_suite ui_plain_buttons_suite = {"plain_buttons", buttons_cases,
                                              sizeof buttons_cases / sizeof buttons_cases[0]};

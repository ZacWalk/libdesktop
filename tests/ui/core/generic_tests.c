// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the generic suite - every kind's operations hold to the kind interface and to its state struct in
// controls.h; and a walk over every definition a window shows, a view of many kinds and Diffractor's, that focuses,
// presses and toggles every node its snapshot says can be, and runs every command, the application's and ui's own,
// with nothing refused that the snapshot offered and the window whole after.

#include "core_tests.h"
#include "diffractor_tests.h"

/* ---- The kinds ------------------------------------------------------------------------------------------------ */

/* sizeof the state struct controls.h names for a kind. */
static size_t state_struct_size(ui_kind kind)
{
	switch (kind)
	{
	case UI_ROW:
	case UI_COLUMN:
	case UI_GRID:
	case UI_DOCK: return sizeof(ui_box_state);
	case UI_SPLIT: return sizeof(ui_split_state);
	case UI_SWITCH: return sizeof(ui_switch_state);
	case UI_SCROLL: return sizeof(ui_scroll_state);
	case UI_REPEAT: return sizeof(ui_repeat_state);
	case UI_LABEL: return sizeof(ui_label_state);
	case UI_MARKDOWN: return sizeof(ui_markdown_state);
	case UI_ICON: return sizeof(ui_icon_state);
	case UI_PICTURE: return sizeof(ui_picture_state);
	case UI_SEPARATOR: return sizeof(ui_separator_state);
	case UI_SPACER: return sizeof(ui_spacer_state);
	case UI_BUTTON: return sizeof(ui_button_state);
	case UI_CHECK: return sizeof(ui_check_state);
	case UI_RADIO: return sizeof(ui_radio_state);
	case UI_ONOFF: return sizeof(ui_onoff_state);
	case UI_SLIDER: return sizeof(ui_slider_state);
	case UI_PROGRESS: return sizeof(ui_progress_state);
	case UI_EDIT: return sizeof(ui_edit_state);
	case UI_TEXT_AREA: return sizeof(ui_text_area_state);
	case UI_NUMBER: return sizeof(ui_number_state);
	case UI_DROPDOWN: return sizeof(ui_dropdown_state);
	case UI_COLOR: return sizeof(ui_color_state);
	case UI_TABS: return sizeof(ui_tabs_state);
	case UI_BREADCRUMB: return sizeof(ui_breadcrumb_state);
	case UI_COMMANDS: return sizeof(ui_commands_state);
	case UI_MENU_BAR: return sizeof(ui_menu_bar_state);
	case UI_MENU: return sizeof(ui_menu_state);
	case UI_LIST: return sizeof(ui_list_state);
	case UI_TABLE: return sizeof(ui_table_state);
	case UI_TILES: return sizeof(ui_tiles_state);
	case UI_TREE: return sizeof(ui_tree_state);
	case UI_PROPERTIES: return sizeof(ui_properties_state);
	case UI_TRANSCRIPT: return sizeof(ui_transcript_state);
	case UI_CODE: return sizeof(ui_code_state);
	case UI_DIFF: return sizeof(ui_diff_state);
	case UI_HEX: return sizeof(ui_hex_state);
	case UI_CELLS: return sizeof(ui_cells_state);
	case UI_VIEWER: return sizeof(ui_viewer_state);
	case UI_VIDEO: return sizeof(ui_video_state);
	case UI_FRAMEBUFFER: return sizeof(ui_framebuffer_state);
	case UI_CHART: return sizeof(ui_chart_state);
	case UI_FORM: return sizeof(ui_form_state);
	case UI_CANVAS: return sizeof(ui_canvas_state);
	}
	return 0;
}

static bool layout_kind(ui_kind kind)
{
	return kind >= UI_ROW && kind <= UI_REPEAT;
}

static void test_every_kind_has_ops(dd_test* t)
{
	uint16_t value;
	ui_kind none = UI_ROW;
	for (value = (uint16_t)UI_ROW; value < (uint16_t)UI_KIND_COUNT; ++value)
	{
		ui_kind kind;
		const ui_kind_ops* ops;
		ui_kind expected;
		char what[64];
		uint32_t before = t->failures;
		if (!DD_EXPECT(t, ui_kind_from_u16(value, &kind)))
		{
			continue;
		}
		ops = ui_kind_ops_of(kind);
		(void)snprintf(what, sizeof what, "kind %" PRIu16, value);
		if (!DD_EXPECT(t, ops != NULL))
		{
			continue;
		}
		expected = kind == UI_COLUMN || kind == UI_GRID || kind == UI_DOCK ? UI_ROW : kind;
		DD_EXPECT_EQ_U64(t, (uint64_t)expected, ops->kind);
		/* A state is the struct controls.h names, aligned as it is. */
		if (ops->state_size != 0)
		{
			DD_EXPECT_EQ_U64(t, state_struct_size(kind), ops->state_size);
			DD_EXPECT(t, ops->state_align != 0 && (ops->state_align & (ops->state_align - 1)) == 0);
			DD_EXPECT(t, ops->state_align != 0 && ops->state_align <= 16 && ops->state_size % ops->state_align == 0);
		}
		DD_EXPECT(t, (ops->flags & UI_KIND_STATE) == 0 || ops->state_size != 0);
		DD_EXPECT(t, ops->role < UI_ROLE_COUNT);
		DD_EXPECT(t, (ops->flags & ~0x0FFFu) == 0);
		/* Only the layout kinds are laid out by the core; choices are read, not laid out. */
		DD_EXPECT(t, (ops->flags & UI_KIND_CONTAINER) == 0 || layout_kind(kind));
		DD_EXPECT(t, (ops->flags & (UI_KIND_CONTAINER | UI_KIND_CHOICES)) != (UI_KIND_CONTAINER | UI_KIND_CHOICES));
		/* What takes the keyboard's text takes the keyboard, and input; what binds has a bind. */
		DD_EXPECT(t, (ops->flags & UI_KIND_TEXT_INPUT) == 0 ||
		                 ((ops->flags & UI_KIND_FOCUSABLE) != 0 && ops->input != NULL));
		DD_EXPECT(t, (ops->flags & UI_KIND_ALL_KEYS) == 0 || ops->input != NULL);
		DD_EXPECT(t, (ops->flags & UI_KIND_BINDS) == 0 || ops->bind != NULL);
		DD_EXPECT(t, (ops->flags & UI_KIND_WHEEL) == 0 || ops->input != NULL);
		DD_EXPECT(t, (ops->popup_paint == NULL) == (ops->popup_input == NULL));
		if (t->failures != before)
		{
			dd_test_note(t, what);
		}
	}
	DD_EXPECT(t, !ui_kind_from_u16(0, &none));
	DD_EXPECT(t, !ui_kind_from_u16((uint16_t)UI_KIND_COUNT, &none));
}

/* ---- A view of many kinds ------------------------------------------------------------------------------------- */

enum
{
	SINK_CMD_ONE = 1,
	SINK_CMD_TWO,
	SINK_CMD_OFF,
	SINK_GROUP = 1,
	SINK_LABEL = 1,
	SINK_ICON,
	SINK_SEPARATOR,
	SINK_PUSH,
	SINK_TOGGLE,
	SINK_FLAT,
	SINK_CHECK,
	SINK_RADIO,
	SINK_ONOFF,
	SINK_SLIDER,
	SINK_PROGRESS,
	SINK_EDIT,
	SINK_NUMBER,
	SINK_DROPDOWN,
	SINK_TABS,
	SINK_COMMANDS,
	SINK_TABLE,
	SINK_SCROLL,
	SINK_FAR,
	SINK_CHOICE_ONE = 81,
	SINK_CHOICE_TWO,
	SINK_RED = 141,
	SINK_BLUE,
	SINK_FIRST = 151,
	SINK_SECOND
};

typedef struct sink_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state row;
	ui_label_state label;
	ui_icon_state icon;
	ui_separator_state separator;
	ui_button_state push;
	ui_button_state toggle;
	ui_button_state flat;
	ui_check_state check;
	ui_radio_state radio;
	ui_onoff_state onoff;
	ui_slider_state slider;
	ui_progress_state progress;
	ui_edit_state edit;
	char edit_text[64];
	ui_number_state number;
	ui_dropdown_state dropdown;
	ui_tabs_state tabs;
	ui_commands_state commands;
	ui_table_state table;
	ui_scroll_state scroll;
	ui_box_state inner;
	ui_label_state far;
} sink_view;

static const ui_def sink_def[] = {
	{.kind = UI_COLUMN, .children = 16, .pad = 8, .gap = 4, .state = offsetof(sink_view, root)},
	{.kind = UI_ROW, .children = 3, .gap = 8, .state = offsetof(sink_view, row)},
	{.kind = UI_LABEL, .id = SINK_LABEL, .state = offsetof(sink_view, label), .text = DD_STR("&Label")},
	{.kind = UI_ICON, .id = SINK_ICON, .state = offsetof(sink_view, icon), .icon = 0xE700},
	{.kind = UI_SEPARATOR, .id = SINK_SEPARATOR, .state = offsetof(sink_view, separator)},
	{.kind = UI_BUTTON, .id = SINK_PUSH, .state = offsetof(sink_view, push), .text = DD_STR("&Push")},
	{.kind = UI_BUTTON,
     .id = SINK_TOGGLE,
     .state = offsetof(sink_view, toggle),
     .text = DD_STR("&Toggle"),
     .style = UI_BUTTON_TOGGLE},
	{.kind = UI_BUTTON,
     .id = SINK_FLAT,
     .state = offsetof(sink_view, flat),
     .command = SINK_CMD_ONE,
     .style = UI_BUTTON_FLAT},
	{.kind = UI_CHECK, .id = SINK_CHECK, .state = offsetof(sink_view, check), .text = DD_STR("&Check")},
	{.kind = UI_RADIO, .children = 2, .id = SINK_RADIO, .state = offsetof(sink_view, radio)},
	{.kind = UI_LABEL, .id = SINK_CHOICE_ONE, .text = DD_STR("One")},
	{.kind = UI_LABEL, .id = SINK_CHOICE_TWO, .text = DD_STR("Two")},
	{.kind = UI_ONOFF, .id = SINK_ONOFF, .state = offsetof(sink_view, onoff), .text = DD_STR("Switch")},
	{.kind = UI_SLIDER,
     .id = SINK_SLIDER,
     .width = 200,
     .state = offsetof(sink_view, slider),
     .min = 0.0,
     .max = 10.0,
     .step = 1.0},
	{.kind = UI_PROGRESS, .id = SINK_PROGRESS, .width = 200, .state = offsetof(sink_view, progress), .max = 1.0},
	{.kind = UI_EDIT,
     .id = SINK_EDIT,
     .width = 200,
     .state = offsetof(sink_view, edit),
     .buffer = offsetof(sink_view, edit_text),
     .capacity = sizeof(((sink_view*)0)->edit_text)},
	{.kind = UI_NUMBER,
     .id = SINK_NUMBER,
     .width = 120,
     .state = offsetof(sink_view, number),
     .min = 0.0,
     .max = 99.0,
     .step = 1.0},
	{.kind = UI_DROPDOWN, .children = 2, .id = SINK_DROPDOWN, .width = 160, .state = offsetof(sink_view, dropdown)},
	{.kind = UI_LABEL, .id = SINK_RED, .text = DD_STR("Red")},
	{.kind = UI_LABEL, .id = SINK_BLUE, .text = DD_STR("Blue")},
	{.kind = UI_TABS, .children = 2, .id = SINK_TABS, .state = offsetof(sink_view, tabs)},
	{.kind = UI_LABEL, .id = SINK_FIRST, .text = DD_STR("First")},
	{.kind = UI_LABEL, .id = SINK_SECOND, .text = DD_STR("Second")},
	{.kind = UI_COMMANDS, .id = SINK_COMMANDS, .state = offsetof(sink_view, commands), .group = SINK_GROUP},
	{.kind = UI_TABLE, .id = SINK_TABLE, .height = 120, .state = offsetof(sink_view, table)},
	{.kind = UI_SCROLL, .children = 1, .id = SINK_SCROLL, .height = 60, .state = offsetof(sink_view, scroll)},
	{.kind = UI_COLUMN, .children = 1, .height = 400, .state = offsetof(sink_view, inner)},
	{.kind = UI_LABEL, .id = SINK_FAR, .state = offsetof(sink_view, far), .text = DD_STR("Far below")},
};

static const ui_command sink_commands[] = {
	{.id = SINK_CMD_ONE,
     .text = DD_STR("&One"),
     .name = DD_STR("one"),
     .icon = 0xE710,
     .group = SINK_GROUP,
     .flags = UI_COMMAND_TEXT},
	{.id = SINK_CMD_TWO,
     .text = DD_STR("T&wo"),
     .name = DD_STR("two"),
     .icon = 0xE711,
     .group = SINK_GROUP,
     .flags = UI_COMMAND_CHECKABLE},
	{.id = SINK_CMD_OFF, .text = DD_STR("O&ff"), .name = DD_STR("off"), .icon = 0xE712, .group = SINK_GROUP},
};

/* ---- The walk ------------------------------------------------------------------------------------------------- */

/* Closes whatever popup a press or a command opened, so that the next acts on the window. */
static void close_popups(ui_window* w)
{
	uint32_t top;
	uint32_t guard = 0;
	ui_core_begin(w);
	while ((top = ui_core_popup_top(w)) != 0 && guard < 32)
	{
		ui_core_popup_close(w, top);
		guard += 1;
	}
	ui_core_end(w);
}

/* What an act may answer for a node the snapshot offered it on, the window having moved on since: done; or the node
   gone, or a dialog over it. Never "it does not take that", nor a value refused. */
static bool fair(dd_status st)
{
	return st == DD_OK || st == DD_NOT_FOUND || st == DD_ACCESS_DENIED;
}

/* Focuses, presses and toggles every node of the window's snapshot that says it can be; then runs every command of
   the tables and every command of ui's own. How many acts were done. */
static uint32_t walk_window(dd_test* t, ui_test_fixture* fx)
{
	ui_window* w = fx->window.w;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	ui_snapshot_node_list nodes;
	const ui_app_def* tables = ui_window_tables(w);
	size_t i;
	uint32_t done = 0;
	uint32_t views;
	uint32_t command;
	if (s == NULL)
	{
		return 0;
	}
	views = s->views;
	nodes = ui_snapshot_nodes(s);
	for (i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		ui_action a;
		dd_status st;
		if (n->id == 0 || (n->state & (UI_STATE_DISABLED | UI_STATE_BLOCKED)) != 0)
		{
			continue;
		}
		memset(&a, 0, sizeof a);
		a.via = UI_VIA_TEST;
		a.view = n->view;
		a.id = n->id;
		a.key = n->key;
		if ((n->actions & UI_CAN_FOCUS) != 0 && n->key == 0)
		{
			a.kind = UI_DO_FOCUS;
			st = ui_window_act(w, &a);
			DD_EXPECT(t, fair(st));
			done += st == DD_OK ? 1u : 0u;
		}
		if ((n->actions & UI_CAN_PRESS) != 0)
		{
			a.kind = UI_DO_PRESS;
			a.command = n->command;
			st = ui_window_act(w, &a);
			if (!DD_EXPECT(t, fair(st)))
			{
				dd_test_note(t, "a press the snapshot offered was refused");
			}
			done += st == DD_OK ? 1u : 0u;
			a.command = 0;
			(void)ui_test_frame(&fx->window);
			close_popups(w);
		}
		if ((n->actions & UI_CAN_TOGGLE) != 0)
		{
			a.kind = UI_DO_TOGGLE;
			a.number = -1.0;
			st = ui_window_act(w, &a);
			DD_EXPECT(t, fair(st));
			done += st == DD_OK ? 1u : 0u;
			a.number = 0.0;
		}
		(void)ui_test_frame(&fx->window);
	}
	dd_block_free(&s->block, t->alloc);
	/* Every command: the application's run unless its state says not; ui's own run for what has the keyboard. */
	for (i = 0; i < tables->command_count; ++i)
	{
		const ui_command* c = &tables->commands[i];
		uint8_t state = ui_app_command_state(tables, c->id);
		dd_status st = ui_command_run(w, c->id, 0, UI_VIA_TEST);
		DD_EXPECT_STATUS(t, (state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0 ? DD_ACCESS_DENIED : DD_OK, st);
		done += st == DD_OK ? 1u : 0u;
		(void)ui_test_frame(&fx->window);
		close_popups(w);
	}
	for (command = UI_CMD_FIRST; command <= UI_CMD_LAST; ++command)
	{
		dd_status st;
		if (command == UI_CMD_CLOSE)
		{
			continue;
		}
		st = ui_command_run(w, command, 0, UI_VIA_TEST);
		DD_EXPECT(t, st == DD_OK || st == DD_ACCESS_DENIED);
		(void)ui_test_frame(&fx->window);
		close_popups(w);
	}
	/* The window is whole: every view still shown, and read again. */
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		DD_EXPECT_EQ_U64(t, views, s->views);
		dd_block_free(&s->block, t->alloc);
	}
	return done;
}

static void test_walk_many_kinds(dd_test* t)
{
	static uint8_t states[3] = {0, 0, UI_COMMAND_DISABLED};
	static const ui_app_def tables = {
		.name = DD_STR("Sink"),
		.command_count = (uint32_t)(sizeof sink_commands / sizeof sink_commands[0]),
		.commands = sink_commands,
		.command_states = states,
	};
	sink_view v;
	ui_test_fixture* fx;
	uint32_t done;
	memset(&v, 0, sizeof v);
	v.view.def = sink_def;
	v.view.count = (uint32_t)(sizeof sink_def / sizeof sink_def[0]);
	v.view.size = (uint32_t)sizeof v;
	v.view.name = dd_string_cstr("sink");
	v.radio.value = SINK_CHOICE_ONE;
	v.dropdown.value = SINK_RED;
	v.tabs.selected = SINK_FIRST;
	v.slider.value = 5.0;
	v.progress.value = 0.5;
	fx = ui_test_begin(t, &tables, core_size(800, 1000), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	if (!DD_EXPECT_OK(t, ui_test_show(fx, &v.view)))
	{
		ui_test_end(fx);
		return;
	}
	done = walk_window(t, fx);
	DD_EXPECT(t, done >= 10);
	/* The presses were heard as the kinds say: a push, a toggle, a check, a command. */
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_PRESS) > 0);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_TOGGLE) > 0);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_COMMAND) > 0);
	/* What the disabled command's state holds back never ran. */
	{
		uint32_t k;
		for (k = 0; k < fx->heard.count; ++k)
		{
			DD_EXPECT(t, !(fx->heard.heard[k].type == UI_EV_COMMAND && fx->heard.heard[k].id == SINK_CMD_OFF));
		}
	}
	ui_test_end(fx);
}

static void test_walk_diffractor(dd_test* t)
{
	dfx_app* a = dfx_begin(t, true);
	if (a == NULL)
	{
		return;
	}
	DD_EXPECT(t, walk_window(t, a->fx) >= 5);
	DD_EXPECT(t, ui_view_shown(&a->nav.view) && ui_view_shown(&a->items.view) && ui_view_shown(&a->status.view));
	dfx_end(a);
}

static const dd_test_case generic_cases[] = {
	{"every_kind_has_ops", test_every_kind_has_ops},
	{"walk_many_kinds", test_walk_many_kinds},
	{"walk_diffractor", test_walk_diffractor},
};

const dd_test_suite ui_core_generic_suite = {"core_generic", generic_cases,
                                             sizeof generic_cases / sizeof generic_cases[0]};

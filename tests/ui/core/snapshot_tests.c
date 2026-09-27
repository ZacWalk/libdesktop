// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the snapshot suite - a view's nodes in tree order with their roles, names, states and actions, hidden
// controls left out, the node with the keyboard, the elements of a repeat, a pack that is too small, the roles'
// names, and ui_window_act pressing, focusing, setting and toggling what a node names, refusing what it may not.

#include "core_tests.h"

enum
{
	ID_NAME = 1,
	ID_EDIT,
	ID_SAVE,
	ID_REMEMBER,
	ID_GONE,
	ID_OFF,
	ID_REPEAT = 20,
	ID_ITEM
};

static const ui_def form_def[] = {
	{.kind = UI_COLUMN, .children = 6, .pad = 8, .gap = 6, .state = offsetof(core_view, root)},
	{.kind = UI_LABEL, .id = ID_NAME, .state = offsetof(core_view, label), .text = DD_STR("Name")},
	{.kind = UI_EDIT,
     .id = ID_EDIT,
     .width = 200,
     .state = offsetof(core_view, edit),
     .buffer = offsetof(core_view, edit_text),
     .capacity = sizeof(((core_view*)0)->edit_text)},
	{.kind = UI_BUTTON,
     .id = ID_SAVE,
     .state = offsetof(core_view, button),
     .text = DD_STR("&Save"),
     .flags = UI_PRIMARY},
	{.kind = UI_CHECK, .id = ID_REMEMBER, .state = offsetof(core_view, check), .text = DD_STR("Remember")},
	{.kind = UI_BUTTON,
     .id = ID_GONE,
     .state = offsetof(core_view, button) + 1 * sizeof(ui_button_state),
     .text = DD_STR("Gone"),
     .flags = UI_HIDDEN},
	{.kind = UI_BUTTON,
     .id = ID_OFF,
     .state = offsetof(core_view, button) + 2 * sizeof(ui_button_state),
     .text = DD_STR("Off"),
     .flags = UI_DISABLED},
};

static const ui_def repeat_def[] = {
	{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
	{.kind = UI_REPEAT,
     .children = 1,
     .id = ID_REPEAT,
     .state = offsetof(core_view, repeat),
     .extra = offsetof(core_view, element),
     .extra_capacity = sizeof(((core_view*)0)->element),
     .stride = sizeof(core_element)},
	{.kind = UI_LABEL,
     .id = ID_ITEM,
     .state = offsetof(core_view, element) + offsetof(core_element, label),
     .buffer = offsetof(core_view, element) + offsetof(core_element, text),
     .capacity = sizeof(((core_element*)0)->text)},
};

static ui_test_fixture* begin(dd_test* t, core_view* v)
{
	core_view_init(v, ui_def_list_make(form_def, 7), "snap");
	return core_begin(t, NULL, &v->view, 400, 300);
}

static ui_action action_of(const core_view* v, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = v->view.index;
	a.id = id;
	return a;
}

static void test_nodes_and_roles(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	const ui_snapshot* s;
	ui_snapshot_node_list nodes;
	const ui_snapshot_node* n;
	if (fx == NULL)
	{
		return;
	}
	s = ui_test_snapshot(&fx->window);
	if (s == NULL)
	{
		ui_test_end(fx);
		return;
	}
	nodes = ui_snapshot_nodes(s);
	DD_EXPECT_EQ_U64(t, 1, s->views);
	if (DD_EXPECT(t, nodes.p != NULL && nodes.len >= 6))
	{
		/* The view is the root, and every other node lies below it. */
		DD_EXPECT_EQ_U64(t, UI_ROLE_PANE, nodes.p[0].role);
		DD_EXPECT_STR(t, "snap", ui_snapshot_string(s, nodes.p[0].name));
		DD_EXPECT_EQ_U64(t, UINT32_MAX, nodes.p[0].parent);
		DD_EXPECT_EQ_U64(t, nodes.len - 1, nodes.p[0].children);
		DD_EXPECT_EQ_I64(t, 400, nodes.p[0].width);
	}
	n = ui_test_node(s, UI_ROLE_BUTTON, "Save");
	if (DD_EXPECT(t, n != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_SAVE, n->id);
		DD_EXPECT_EQ_U64(t, v.view.index, n->view);
		DD_EXPECT_EQ_U64(t, 0, n->parent);
		DD_EXPECT(t, (n->state & UI_STATE_FOCUSABLE) != 0);
		DD_EXPECT(t, (n->state & UI_STATE_PRIMARY) != 0);
		DD_EXPECT(t, (n->actions & UI_CAN_PRESS) != 0);
		DD_EXPECT(t, n->width > 0 && n->height > 0);
	}
	n = ui_test_node_of(s, v.view.index, ID_NAME);
	if (DD_EXPECT(t, n != NULL))
	{
		DD_EXPECT_EQ_U64(t, UI_ROLE_TEXT, n->role);
		DD_EXPECT(t, (n->state & UI_STATE_FOCUSABLE) == 0);
	}
	n = ui_test_node_of(s, v.view.index, ID_EDIT);
	DD_EXPECT(t, n != NULL && n->role == UI_ROLE_EDIT && (n->actions & UI_CAN_FOCUS) != 0);
	n = ui_test_node_of(s, v.view.index, ID_REMEMBER);
	DD_EXPECT(t, n != NULL && n->role == UI_ROLE_CHECK_BOX);
	n = ui_test_node_of(s, v.view.index, ID_OFF);
	DD_EXPECT(t, n != NULL && (n->state & UI_STATE_DISABLED) != 0);
	/* What is hidden is left out. */
	DD_EXPECT(t, ui_test_node_of(s, v.view.index, ID_GONE) == NULL);
	/* Tree order is the definition's. */
	DD_EXPECT(t, ui_test_node_of(s, v.view.index, ID_EDIT) < ui_test_node_of(s, v.view.index, ID_SAVE));
	dd_block_free(&s->block, t->alloc);
	ui_test_end(fx);
}

static void test_focus_index(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	const ui_snapshot* s;
	ui_snapshot_node_list nodes;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_EDIT));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s == NULL)
	{
		ui_test_end(fx);
		return;
	}
	nodes = ui_snapshot_nodes(s);
	if (DD_EXPECT(t, s->focus < nodes.len))
	{
		DD_EXPECT_EQ_U64(t, ID_EDIT, nodes.p[s->focus].id);
		DD_EXPECT(t, (nodes.p[s->focus].state & UI_STATE_FOCUSED) != 0);
	}
	dd_block_free(&s->block, t->alloc);
	/* A control that cannot take the keyboard is not given it. */
	DD_EXPECT(t, !ui_focus(&v.view, ID_OFF));
	DD_EXPECT(t, !ui_focus(&v.view, ID_GONE));
	DD_EXPECT(t, !ui_focus(&v.view, ID_NAME));
	ui_test_end(fx);
}

static void test_repeat_elements(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	const ui_snapshot* s;
	ui_snapshot_node_list nodes;
	size_t i;
	uint32_t items = 0;
	core_view_init(&v, ui_def_list_make(repeat_def, 3), "rows");
	v.repeat.count = 3;
	(void)snprintf(v.element[0].text, sizeof v.element[0].text, "Alpha");
	(void)snprintf(v.element[1].text, sizeof v.element[1].text, "Beta");
	(void)snprintf(v.element[2].text, sizeof v.element[2].text, "Gamma");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	s = ui_test_snapshot(&fx->window);
	if (s == NULL)
	{
		ui_test_end(fx);
		return;
	}
	nodes = ui_snapshot_nodes(s);
	for (i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].id == ID_ITEM)
		{
			/* Each element's node carries its index as its key. */
			DD_EXPECT_EQ_U64(t, items, nodes.p[i].key);
			items += 1;
		}
	}
	DD_EXPECT_EQ_U64(t, 3, items);
	DD_EXPECT(t, ui_test_node(s, UI_ROLE_TEXT, "Beta") != NULL);
	dd_block_free(&s->block, t->alloc);
	ui_test_end(fx);
}

static void test_pack_too_small(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	uint64_t small[4];
	dd_pack pack;
	const ui_snapshot* s = NULL;
	uint8_t* room;
	if (fx == NULL)
	{
		return;
	}
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, ui_window_snapshot(fx->window.w, &pack, &s));
	DD_EXPECT(t, pack.needed > sizeof small);
	room = (uint8_t*)dd_alloc(t->alloc, pack.needed + 8);
	if (DD_EXPECT(t, room != NULL))
	{
		size_t needed = pack.needed;
		uint8_t* aligned = room + ((8u - ((uintptr_t)room & 7u)) & 7u);
		pack = dd_pack_into(dd_slice_u8_make(aligned, needed));
		if (DD_EXPECT_OK(t, ui_window_snapshot(fx->window.w, &pack, &s)))
		{
			DD_EXPECT(t, !pack.allocated);
			DD_EXPECT(t, (const uint8_t*)s == aligned);
			DD_EXPECT(t, ui_test_node(s, UI_ROLE_BUTTON, "Save") != NULL);
		}
		dd_free(t->alloc, room, needed + 8);
	}
	ui_test_end(fx);
}

static void test_role_names(dd_test* t)
{
	uint32_t role;
	DD_EXPECT_STR(t, "button", ui_role_name(UI_ROLE_BUTTON));
	DD_EXPECT_STR(t, "pane", ui_role_name(UI_ROLE_PANE));
	DD_EXPECT_STR(t, "menu_item", ui_role_name(UI_ROLE_MENU_ITEM));
	DD_EXPECT_EQ_U64(t, 0, ui_role_name(UI_ROLE_COUNT + 5).len);
	/* Every role has a name of its own, of one lower-case word. */
	for (role = 1; role < UI_ROLE_COUNT; ++role)
	{
		dd_string name = ui_role_name(role);
		size_t i;
		DD_EXPECT(t, name.len != 0);
		for (i = 0; i < name.len; ++i)
		{
			uint8_t ch = name.p[i];
			DD_EXPECT(t, (ch >= 'a' && ch <= 'z') || ch == '_');
		}
	}
}

static void test_act_press_and_refusals(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	ui_action a;
	const ui_test_heard* heard;
	if (fx == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&fx->heard);
	a = action_of(&v, UI_DO_PRESS, ID_SAVE);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	heard = ui_test_last(&fx->heard, UI_EV_PRESS);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_SAVE, heard->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_TEST, heard->via);
	}
	a.id = 999;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	a = action_of(&v, UI_DO_PRESS, ID_SAVE);
	a.view = 999;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	a = action_of(&v, UI_DO_PRESS, ID_OFF);
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	a = action_of(&v, UI_DO_PRESS, ID_GONE);
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	/* A press that no kind takes is refused, not faked. */
	a = action_of(&v, UI_DO_SET_TEXT, ID_SAVE);
	a.text = dd_string_cstr("x");
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	ui_test_end(fx);
}

static void test_act_focus_set_and_toggle(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	ui_action a;
	const ui_test_heard* heard;
	if (fx == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&fx->heard);
	a = action_of(&v, UI_DO_FOCUS, ID_EDIT);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, (v.edit.control.live & UI_FOCUSED) != 0);
	a = action_of(&v, UI_DO_SET_TEXT, ID_EDIT);
	a.text = dd_string_cstr("Ada");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "Ada", dd_string_cstr(v.edit_text));
	heard = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_EDIT, heard->id);
		DD_EXPECT_STR(t, "Ada", heard->text);
	}
	/* A refused text stays, marked, and the action says so. */
	fx->heard.refuse_text = true;
	a.text = dd_string_cstr("Bad");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	fx->heard.refuse_text = false;
	a = action_of(&v, UI_DO_TOGGLE, ID_REMEMBER);
	a.number = -1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, UI_CHECK_ON, v.check.value);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, UI_CHECK_OFF, v.check.value);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_TOGGLE) >= 2);
	/* Focus by action moves the keyboard as Tab would. */
	a = action_of(&v, UI_DO_FOCUS, ID_SAVE);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, (v.button[0].control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, (v.edit.control.live & UI_FOCUSED) == 0);
	ui_test_end(fx);
}

/* Boxes with no label of their own, each after a caption or something that is none. */
typedef struct caption_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state row[2];
	ui_label_state label[4];
	char clock[16];
	ui_check_state check;
	ui_slider_state slider[4];
	ui_edit_state edit[4];
	char text[4][16];
} caption_view;

#define CAPTION_SLIDER(n)                                                                                              \
	{.kind = UI_SLIDER,                                                                                                \
	 .id = 100 + (n),                                                                                                  \
	 .width = 80,                                                                                                      \
	 .state = offsetof(caption_view, slider) + (n) * sizeof(ui_slider_state),                                          \
	 .max = 10}
#define CAPTION_EDIT(n)                                                                                                \
	{.kind = UI_EDIT,                                                                                                  \
	 .id = 200 + (n),                                                                                                  \
	 .width = 80,                                                                                                      \
	 .state = offsetof(caption_view, edit) + (n) * sizeof(ui_edit_state),                                              \
	 .buffer = offsetof(caption_view, text) + (n) * 16,                                                                \
	 .capacity = 16}
#define CAPTION_LABEL(n) .kind = UI_LABEL, .state = offsetof(caption_view, label) + (n) * sizeof(ui_label_state)

static const ui_def caption_def[] = {
	{.kind = UI_COLUMN, .children = 11, .state = offsetof(caption_view, root)},
	CAPTION_SLIDER(0),
	{CAPTION_LABEL(0), .text = DD_STR("S&traighten")},
	{.kind = UI_ROW, .children = 2, .state = offsetof(caption_view, row)},
	CAPTION_SLIDER(1),
	CAPTION_EDIT(0),
	{.kind = UI_CHECK, .id = 1, .state = offsetof(caption_view, check), .text = DD_STR("Artist")},
	CAPTION_EDIT(1),
	{CAPTION_LABEL(1), .buffer = offsetof(caption_view, clock), .capacity = 16},
	CAPTION_SLIDER(2),
	{.kind = UI_ROW, .children = 2, .state = offsetof(caption_view, row) + sizeof(ui_box_state)},
	{CAPTION_LABEL(2), .text = DD_STR("Inner")},
	CAPTION_EDIT(2),
	CAPTION_SLIDER(3),
	{CAPTION_LABEL(3), .text = DD_STR("Gone"), .id = 2, .flags = UI_HIDDEN},
	CAPTION_EDIT(3),
};

static void test_captions_name_the_boxes_after_them(dd_test* t)
{
	static const struct
	{
		uint32_t id;
		const char* name;
	} want[] = {{100, ""}, {101, "Straighten"}, {200, "Straighten"}, {201, "Artist"},
	            {102, ""}, {202, "Inner"},      {103, ""},           {203, ""}};
	caption_view v;
	ui_test_fixture* fx;
	const ui_snapshot* s;
	memset(&v, 0, sizeof v);
	memcpy(v.clock, "12:30", 6);
	v.view.def = caption_def;
	v.view.count = (uint32_t)(sizeof caption_def / sizeof caption_def[0]);
	v.view.size = (uint32_t)sizeof v;
	v.view.name = dd_string_cstr("captions");
	fx = core_begin(t, NULL, &v.view, 400, 500);
	if (fx == NULL)
	{
		return;
	}
	s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		for (size_t i = 0; i < sizeof want / sizeof want[0]; ++i)
		{
			const ui_snapshot_node* n = ui_test_node_of(s, v.view.index, want[i].id);
			if (DD_EXPECT(t, n != NULL))
			{
				DD_EXPECT_STR(t, want[i].name, ui_snapshot_string(s, n->name));
			}
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
}

static const dd_test_case snapshot_cases[] = {
	{"captions_name_the_boxes_after_them", test_captions_name_the_boxes_after_them},
	{"nodes_and_roles", test_nodes_and_roles},
	{"focus_index", test_focus_index},
	{"repeat_elements", test_repeat_elements},
	{"pack_too_small", test_pack_too_small},
	{"role_names", test_role_names},
	{"act_press_and_refusals", test_act_press_and_refusals},
	{"act_focus_set_and_toggle", test_act_focus_set_and_toggle},
};

const dd_test_suite ui_core_snapshot_suite = {"core_snapshot", snapshot_cases,
                                              sizeof snapshot_cases / sizeof snapshot_cases[0]};

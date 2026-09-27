// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 1's navigation and menu suites: tabs - a strip that scrolls, documents' tabs that close and are
// dragged, segments - a breadcrumb's segments, children, overflow and typed path, a command bar and its "More", the
// menu bar by the pointer, Alt, F10 and its letters, and the rows of ui's own menus: from the tables, with their
// separators, submenus and dynamic sections, by the pointer, the keys, their letters and the agent.

#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_plain_navigation_suite;
extern const dd_test_suite ui_plain_menu_suite;

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

typedef struct nav_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[256];
	char hint[128];
} nav_node;

static void nav_keep(const ui_snapshot* s, dd_ref ref, dd_slice_u8 out)
{
	dd_string text = ui_snapshot_string(s, ref);
	size_t n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

static nav_node nav_copy(const ui_snapshot* s, const ui_snapshot_node* n)
{
	nav_node out;
	memset(&out, 0, sizeof out);
	if (n != NULL)
	{
		out.found = true;
		out.node = *n;
		nav_keep(s, n->name, dd_slice_of(out.name, sizeof out.name));
		nav_keep(s, n->text, dd_slice_of(out.text, sizeof out.text));
		nav_keep(s, n->hint, dd_slice_of(out.hint, sizeof out.hint));
	}
	return out;
}

/* The node of control id of view, or the first of a role named name where name is not null. */
static nav_node nav_find(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	nav_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	out = nav_copy(s, name != NULL ? ui_test_node(s, role, name) : ui_test_node_of(s, view->index, id));
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

/* The first node of a role named name below the node of control id of view. */
static nav_node nav_find_in(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	nav_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* holder;
	ui_snapshot_node_list nodes;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	nodes = ui_snapshot_nodes(s);
	holder = ui_test_node_of(s, view->index, id);
	if (holder != NULL)
	{
		size_t first = (size_t)(holder - nodes.p) + 1;
		size_t end = first + holder->children;
		for (size_t i = first; i < end && i < nodes.len; ++i)
		{
			if (nodes.p[i].role == role && dd_string_eq(ui_snapshot_string(s, nodes.p[i].name), dd_string_cstr(name)))
			{
				out = nav_copy(s, &nodes.p[i]);
				break;
			}
		}
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

/* How many nodes of a role the snapshot holds on a surface: 0 the window, else a popup's. */
static uint32_t nav_count_role(ui_test_fixture* fx, uint32_t role, bool popups)
{
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	ui_snapshot_node_list nodes;
	uint32_t n = 0;
	if (s == NULL)
	{
		return 0;
	}
	nodes = ui_snapshot_nodes(s);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].role == role && (nodes.p[i].surface != 0) == popups)
		{
			n += 1;
		}
	}
	dd_block_free(&s->block, fx->t->alloc);
	return n;
}

static bool nav_click_node(ui_test_fixture* fx, const nav_node* n)
{
	if (!n->found)
	{
		return false;
	}
	return ui_test_click_on(&fx->window, n->node.surface, (float)n->node.x + (float)n->node.width * 0.5f,
	                        (float)n->node.y + (float)n->node.height * 0.5f);
}

static bool nav_hover_node(ui_test_fixture* fx, const nav_node* n)
{
	if (!n->found)
	{
		return false;
	}
	return ui_test_move_on(&fx->window, n->node.surface, (float)n->node.x + (float)n->node.width * 0.5f,
	                       (float)n->node.y + (float)n->node.height * 0.5f);
}

static uint32_t nav_open_popups(const ui_test_fixture* fx, uint32_t kind)
{
	uint32_t n = 0;
	for (size_t i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (fx->host.popups[i].open && fx->host.popups[i].kind == kind)
		{
			n += 1;
		}
	}
	return n;
}

static ui_action nav_action(const ui_view* view, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	return a;
}

static const ui_test_heard* nav_last(const ui_test_recorder* r, uint16_t type)
{
	static const ui_test_heard none = {0, 0, 0, 0, INT64_MIN, 0.0, {NULL, 0}};
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h : &none;
}

static void nav_chars(dd_slice_u8 out, const char* text)
{
	size_t n = strlen(text);
	if (n >= out.len)
	{
		n = out.len - 1;
	}
	memcpy(out.p, text, n);
	out.p[n] = 0;
}

/* ---- The tables ----------------------------------------------------------------------------------------------- */

enum
{
	CMD_NEW = 200,
	CMD_OPEN,
	CMD_SAVE,
	CMD_PRINT,
	CMD_SHARE,
	CMD_EXIT,
	CMD_COPY_PATH,
	CMD_RECENT,
	CMD_ABOUT,
	GROUP_BAR = 1,
	MENU_BAR = 50,
	MENU_FILE,
	MENU_EDIT,
	MENU_HELP,
	MENU_CONTEXT,
	MENU_SHARE,
	SECTION_RECENT = 7,
	NAV_COMMANDS = 9
};

static const ui_command nav_commands[NAV_COMMANDS] = {
	{.id = CMD_NEW,
     .text = DD_STR("&New"),
     .name = DD_STR("file_new"),
     .icon = 0xE010,
     .group = GROUP_BAR,
     .keys = {UI_MOD_CTRL | 'N'}},
	{.id = CMD_OPEN,
     .text = DD_STR("&Open..."),
     .name = DD_STR("file_open"),
     .icon = 0xE011,
     .group = GROUP_BAR,
     .keys = {UI_MOD_CTRL | 'O'}},
	{.id = CMD_SAVE,
     .text = DD_STR("&Save"),
     .name = DD_STR("file_save"),
     .icon = 0xE012,
     .group = GROUP_BAR,
     .flags = UI_COMMAND_TEXT},
	{.id = CMD_PRINT,
     .text = DD_STR("&Print"),
     .name = DD_STR("file_print"),
     .icon = 0xE013,
     .group = GROUP_BAR,
     .flags = UI_COMMAND_OVERFLOW},
	{.id = CMD_SHARE, .text = DD_STR("S&hare"), .name = DD_STR("share"), .icon = 0xE014, .group = GROUP_BAR},
	{.id = CMD_EXIT, .text = DD_STR("E&xit"), .name = DD_STR("exit")},
	{.id = CMD_COPY_PATH, .text = DD_STR("Copy &path"), .name = DD_STR("copy_path"), .flags = UI_COMMAND_CHECKABLE},
	{.id = CMD_RECENT, .text = DD_STR("Recent"), .name = DD_STR("recent")},
	{.id = CMD_ABOUT, .text = DD_STR("&About"), .name = DD_STR("about")},
};

static const ui_menu_entry nav_file_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_NEW},
	{.kind = UI_MENU_COMMAND, .command = CMD_OPEN},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = CMD_SAVE},
	{.kind = UI_MENU_SUBMENU, .menu = MENU_SHARE},
	{.kind = UI_MENU_DYNAMIC, .command = SECTION_RECENT},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = CMD_EXIT},
};

static const ui_menu_entry nav_share_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_COPY_PATH},
};

static const ui_menu_entry nav_edit_entries[] = {
	{.kind = UI_MENU_HEADING, .text = DD_STR("Clipboard")},
	{.kind = UI_MENU_COMMAND, .command = CMD_COPY_PATH},
};

static const ui_menu_entry nav_help_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_ABOUT},
};

static const ui_menu_entry nav_bar_entries[] = {
	{.kind = UI_MENU_SUBMENU, .menu = MENU_FILE},
	{.kind = UI_MENU_SUBMENU, .menu = MENU_EDIT},
	{.kind = UI_MENU_SUBMENU, .menu = MENU_HELP},
};

static const ui_menu_entry nav_context_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_OPEN},
	{.kind = UI_MENU_COMMAND, .command = CMD_SAVE},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = CMD_EXIT},
};

static const ui_menu nav_menus[] = {
	{.id = MENU_BAR, .text = DD_STR("Menu bar"), .entries = nav_bar_entries, .entry_count = 3},
	{.id = MENU_FILE, .text = DD_STR("&File"), .entries = nav_file_entries, .entry_count = 9},
	{.id = MENU_EDIT, .text = DD_STR("&Edit"), .entries = nav_edit_entries, .entry_count = 2},
	{.id = MENU_HELP, .text = DD_STR("&Help"), .entries = nav_help_entries, .entry_count = 1},
	{.id = MENU_CONTEXT, .text = DD_STR("Context"), .entries = nav_context_entries, .entry_count = 4},
	{.id = MENU_SHARE, .text = DD_STR("S&hare to"), .entries = nav_share_entries, .entry_count = 1},
};

static ui_app_def nav_tables(dd_slice_u8 states)
{
	ui_app_def tables;
	memset(&tables, 0, sizeof tables);
	tables.name = dd_string_cstr("Navigation");
	tables.commands = nav_commands;
	tables.command_count = NAV_COMMANDS;
	tables.command_states = states.len >= NAV_COMMANDS ? states.p : NULL;
	tables.menus = nav_menus;
	tables.menu_count = (uint32_t)(sizeof nav_menus / sizeof nav_menus[0]);
	tables.menu_bar = MENU_BAR;
	return tables;
}

/* ---- The view ------------------------------------------------------------------------------------------------- */

enum
{
	ID_BAR = 1,
	ID_TABS,
	ID_GENERAL,
	ID_COLOURS,
	ID_ADVANCED,
	ID_DOCS,
	ID_SEGMENTS,
	ID_DAY,
	ID_WEEK,
	ID_CRUMBS,
	ID_NARROW_CRUMBS,
	ID_COMMANDS,
	ID_NARROW
};

typedef struct nav_view
{
	ui_view view;
	ui_menu_bar_state bar;
	ui_tabs_state tabs;
	ui_tabs_state docs;
	ui_tabs_state segments;
	ui_breadcrumb_state crumbs;
	ui_breadcrumb_state narrow_crumbs;
	ui_commands_state commands;
	ui_commands_state narrow;
	ui_tab_item doc_items[4];
	ui_crumb_item crumb_items[3];
	ui_crumb_item narrow_items[3];
	char crumb_path[128];
} nav_view;

static const ui_def nav_defs[] = {
	{.kind = UI_COLUMN, .children = 8, .pad = 8, .gap = 6},
	{.kind = UI_MENU_BAR, .id = ID_BAR, .state = offsetof(nav_view, bar), .group = MENU_BAR},
	{.kind = UI_TABS,
     .id = ID_TABS,
     .children = 3,
     .state = offsetof(nav_view, tabs),
     .align = UI_ALIGN_START,
     .width = 120},
	{.kind = UI_LABEL, .id = ID_GENERAL, .text = DD_STR("General")},
	{.kind = UI_LABEL, .id = ID_COLOURS, .text = DD_STR("Colours")},
	{.kind = UI_LABEL, .id = ID_ADVANCED, .text = DD_STR("Advanced")},
	{.kind = UI_TABS,
     .id = ID_DOCS,
     .style = UI_TABS_DOCUMENT,
     .state = offsetof(nav_view, docs),
     .align = UI_ALIGN_START,
     .width = 400,
     .extra = offsetof(nav_view, doc_items),
     .extra_capacity = sizeof(((nav_view*)0)->doc_items)},
	{.kind = UI_TABS,
     .id = ID_SEGMENTS,
     .style = UI_TABS_SEGMENTED,
     .children = 2,
     .state = offsetof(nav_view, segments),
     .align = UI_ALIGN_START},
	{.kind = UI_LABEL, .id = ID_DAY, .text = DD_STR("Day")},
	{.kind = UI_LABEL, .id = ID_WEEK, .text = DD_STR("Week")},
	{.kind = UI_BREADCRUMB,
     .id = ID_CRUMBS,
     .state = offsetof(nav_view, crumbs),
     .align = UI_ALIGN_START,
     .width = 400,
     .extra = offsetof(nav_view, crumb_items),
     .extra_capacity = sizeof(((nav_view*)0)->crumb_items),
     .buffer = offsetof(nav_view, crumb_path),
     .capacity = sizeof(((nav_view*)0)->crumb_path),
     .text = DD_STR("Address")},
	{.kind = UI_BREADCRUMB,
     .id = ID_NARROW_CRUMBS,
     .state = offsetof(nav_view, narrow_crumbs),
     .align = UI_ALIGN_START,
     .width = 120,
     .extra = offsetof(nav_view, narrow_items),
     .extra_capacity = sizeof(((nav_view*)0)->narrow_items)},
	{.kind = UI_COMMANDS,
     .id = ID_COMMANDS,
     .state = offsetof(nav_view, commands),
     .align = UI_ALIGN_START,
     .width = 400,
     .group = GROUP_BAR},
	{.kind = UI_COMMANDS,
     .id = ID_NARROW,
     .state = offsetof(nav_view, narrow),
     .align = UI_ALIGN_START,
     .width = 100,
     .group = GROUP_BAR},
};

static void nav_item(ui_tab_item* item, uint64_t key, const char* text, uint32_t flags)
{
	item->key = key;
	item->flags = flags;
	nav_chars(dd_slice_of(item->text, sizeof item->text), text);
}

static void nav_crumb(ui_crumb_item* item, uint64_t key, const char* text, uint32_t flags)
{
	item->key = key;
	item->flags = flags;
	nav_chars(dd_slice_of(item->text, sizeof item->text), text);
}

static void nav_init(nav_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = nav_defs;
	v->view.count = (uint32_t)(sizeof nav_defs / sizeof nav_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("navigation");
	v->tabs.selected = ID_GENERAL;
	v->segments.selected = ID_DAY;
	nav_item(&v->doc_items[0], 1000, "Readme", 0);
	nav_item(&v->doc_items[1], 1001, "Main.c", UI_TAB_MODIFIED);
	nav_item(&v->doc_items[2], 1002, "Notes", 0);
	v->docs.count = 3;
	nav_crumb(&v->crumb_items[0], 1, "This PC", 0);
	nav_crumb(&v->crumb_items[1], 2, "Pictures", UI_CRUMB_CHILDREN);
	nav_crumb(&v->crumb_items[2], 3, "2026", UI_CRUMB_CHILDREN);
	v->crumbs.count = 3;
	memcpy(v->narrow_items, v->crumb_items, sizeof v->narrow_items);
	v->narrow_crumbs.count = 3;
	nav_chars(dd_slice_of(v->crumb_path, sizeof v->crumb_path), "C:\\Pictures\\2026");
}

static ui_test_fixture* nav_begin(dd_test* t, const ui_app_def* tables, ui_view* view)
{
	ld_size size = {640, 480};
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

/* ---- Tabs ----------------------------------------------------------------------------------------------------- */

static void test_tabs_select_by_pointer(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "General");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_SELECTED) != 0);
	n = nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "Colours");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, ID_COLOURS, v.tabs.selected);
	DD_EXPECT_EQ_I64(t, ID_COLOURS, nav_last(&fx->heard, UI_EV_SELECT)->value);
	DD_EXPECT_EQ_U64(t, ID_TABS, nav_last(&fx->heard, UI_EV_SELECT)->id);
	/* The strip is narrower than its tabs: the one selected is scrolled into view. */
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tabs.scroll > 0.0f);
	n = nav_find(fx, &v.view, ID_TABS, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_SCROLLABLE) != 0);
	ui_test_end(fx);
}

static void test_tabs_keys(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TABS));
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, ID_COLOURS, v.tabs.selected);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, ID_GENERAL, v.tabs.selected);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_CTRL | UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	(void)ui_test_key(&fx->window, UI_KEY_HOME, 0);
	DD_EXPECT_EQ_U64(t, ID_GENERAL, v.tabs.selected);
	DD_EXPECT_EQ_U64(t, 5, ui_test_count(&fx->heard, UI_EV_SELECT));
	ui_test_end(fx);
}

static void test_tabs_documents_close_and_select(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_DOCS, UI_ROLE_TAB, "Main.c");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, 1, v.docs.selected);
	DD_EXPECT_EQ_U64(t, 1001, nav_last(&fx->heard, UI_EV_SELECT)->item);
	DD_EXPECT_EQ_I64(t, 1, nav_last(&fx->heard, UI_EV_SELECT)->value);
	DD_EXPECT(t, (n.node.actions & UI_CAN_DISMISS) != 0);
	/* Its close button: an icon, half a pad in from the tab's right. */
	n = nav_find_in(fx, &v.view, ID_DOCS, UI_ROLE_TAB, "Readme");
	(void)ui_test_click_on(&fx->window, n.node.surface, (float)(n.node.x + n.node.width) - 13.0f,
	                       (float)n.node.y + (float)n.node.height * 0.5f);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CLOSE));
	DD_EXPECT_EQ_U64(t, 1000, nav_last(&fx->heard, UI_EV_CLOSE)->item);
	DD_EXPECT_EQ_U64(t, 1, v.docs.selected);
	/* A middle click closes a tab too. */
	n = nav_find_in(fx, &v.view, ID_DOCS, UI_ROLE_TAB, "Notes");
	{
		ui_input in;
		memset(&in, 0, sizeof in);
		in.kind = UI_IN_POINTER_DOWN;
		in.via = UI_VIA_POINTER;
		in.button = UI_POINTER_MIDDLE;
		in.clicks = 1;
		in.surface = n.node.surface;
		in.at.x = (float)n.node.x + 10.0f;
		in.at.y = (float)n.node.y + (float)n.node.height * 0.5f;
		(void)ui_test_input(&fx->window, &in);
		in.kind = UI_IN_POINTER_UP;
		(void)ui_test_input(&fx->window, &in);
	}
	DD_EXPECT_EQ_U64(t, 1002, nav_last(&fx->heard, UI_EV_CLOSE)->item);
	ui_test_end(fx);
}

static void test_tabs_drag_reorders(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node first;
	nav_node last;
	ld_pointf from;
	ld_pointf to;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	first = nav_find_in(fx, &v.view, ID_DOCS, UI_ROLE_TAB, "Readme");
	last = nav_find_in(fx, &v.view, ID_DOCS, UI_ROLE_TAB, "Notes");
	if (!DD_EXPECT(t, first.found && last.found))
	{
		ui_test_end(fx);
		return;
	}
	from.x = (float)first.node.x + 12.0f;
	from.y = (float)first.node.y + (float)first.node.height * 0.5f;
	to.x = (float)last.node.x + (float)last.node.width * 0.5f + 12.0f;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 8);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_MOVE));
	DD_EXPECT_EQ_U64(t, 1000, nav_last(&fx->heard, UI_EV_MOVE)->item);
	DD_EXPECT_EQ_I64(t, 2, nav_last(&fx->heard, UI_EV_MOVE)->value);
	DD_EXPECT_EQ_U64(t, 0, v.docs.dragging);
	ui_test_end(fx);
}

static void test_tabs_segments_and_wheel(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	ld_pointf p;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_SEGMENTS, UI_ROLE_TAB, "Week");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, ID_WEEK, v.segments.selected);
	p = ui_test_centre(&v.view, ID_TABS);
	(void)ui_test_wheel(&fx->window, p.x, p.y, 0.0f, 40.0f);
	DD_EXPECT(t, v.tabs.scroll > 0.0f);
	ui_test_end(fx);
}

static void test_tabs_by_the_agent(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	ui_action a;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = nav_action(&v.view, UI_DO_SELECT, ID_TABS);
	a.key = ID_ADVANCED;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	a = nav_action(&v.view, UI_DO_DISMISS, ID_DOCS);
	a.key = 1001;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1001, nav_last(&fx->heard, UI_EV_CLOSE)->item);
	a = nav_action(&v.view, UI_DO_DISMISS, ID_TABS);
	a.key = ID_GENERAL;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	a = nav_action(&v.view, UI_DO_SELECT, ID_DOCS);
	a.key = 4242;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

static void test_tabs_hidden(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	ui_action a;
	nav_init(&v);
	v.tabs.hidden = 1u << 1;
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* Colours, the strip's second row, is neither shown nor reached; Advanced takes its place. */
	DD_EXPECT(t, !nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "Colours").found);
	n = nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "Advanced");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	DD_EXPECT(t, ui_focus(&v.view, ID_TABS));
	(void)ui_test_key(&fx->window, UI_KEY_LEFT, 0);
	DD_EXPECT_EQ_U64(t, ID_GENERAL, v.tabs.selected);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	a = nav_action(&v.view, UI_DO_SELECT, ID_TABS);
	a.key = ID_COLOURS;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	/* Shown again once the application clears its bit. */
	v.tabs.hidden = 0;
	ui_update(&v.view, ID_TABS);
	DD_EXPECT(t, nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "Colours").found);
	ui_test_end(fx);
}

/* ---- The breadcrumb ------------------------------------------------------------------------------------------- */

static const ui_choice nav_months[] = {
	{.text = DD_STR("January"), .item = 101},
	{.text = DD_STR("February"), .item = 102},
};

static void test_crumbs_select_and_children(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	const ui_test_heard* h;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_CRUMBS, UI_ROLE_BUTTON, "Pictures");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_I64(t, 1, nav_last(&fx->heard, UI_EV_SELECT)->value);
	DD_EXPECT_EQ_U64(t, 2, nav_last(&fx->heard, UI_EV_SELECT)->item);
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDABLE) != 0);
	/* Its chevron, after it, lists its children, which the view answers. */
	fx->heard.choices = nav_months;
	fx->heard.choice_count = 2;
	(void)ui_test_click_on(&fx->window, n.node.surface, (float)(n.node.x + n.node.width) + 8.0f,
	                       (float)n.node.y + (float)n.node.height * 0.5f);
	(void)ui_test_frame(&fx->window);
	h = ui_test_last(&fx->heard, UI_Q_MENU);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, 2, h->item);
		DD_EXPECT_EQ_U64(t, ID_CRUMBS, h->id);
	}
	DD_EXPECT_EQ_U64(t, 2, v.crumbs.open);
	fx->heard.choice_count = 0;
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "February");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, 102, nav_last(&fx->heard, UI_EV_OPEN)->item);
	DD_EXPECT_EQ_I64(t, 1, nav_last(&fx->heard, UI_EV_OPEN)->value);
	DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
	ui_test_end(fx);
}

/* Opens "Pictures"'s children by its chevron, or as an agent does, with the keyboard on another control. */
static void crumbs_open_unfocused(dd_test* t, ui_test_fixture* fx, nav_view* v, bool by_agent)
{
	nav_node n = nav_find_in(fx, &v->view, ID_CRUMBS, UI_ROLE_BUTTON, "Pictures");
	fx->heard.choices = nav_months;
	fx->heard.choice_count = 2;
	if (by_agent)
	{
		ui_action a = nav_action(&v->view, UI_DO_EXPAND, ID_CRUMBS);
		a.key = 2;
		DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	}
	else
	{
		(void)ui_test_click_on(&fx->window, n.node.surface, (float)(n.node.x + n.node.width) + 8.0f,
		                       (float)n.node.y + (float)n.node.height * 0.5f);
	}
	DD_EXPECT(t, ui_focus(&v->view, ID_TABS));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v->crumbs.open);
	DD_EXPECT(t, nav_find(fx, &v->view, 0, UI_ROLE_MENU_ITEM, "February").found);
}

/* The list is worked and closed by the keyboard, which stays where it is. */
static void test_crumbs_children_by_the_keyboard(dd_test* t)
{
	for (uint32_t by_agent = 0; by_agent < 2; ++by_agent)
	{
		nav_view v;
		ui_test_fixture* fx;
		nav_init(&v);
		fx = nav_begin(t, NULL, &v.view);
		if (fx == NULL)
		{
			return;
		}
		crumbs_open_unfocused(t, fx, &v, by_agent != 0);
		(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
		DD_EXPECT(t, !nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "February").found);
		crumbs_open_unfocused(t, fx, &v, by_agent != 0);
		(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
		(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
		(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 102, nav_last(&fx->heard, UI_EV_OPEN)->item);
		DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
		/* Any other key closes it and goes on to the control with the keyboard. */
		crumbs_open_unfocused(t, fx, &v, by_agent != 0);
		v.tabs.selected = ID_GENERAL;
		(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
		DD_EXPECT_EQ_U64(t, ID_COLOURS, v.tabs.selected);
		/* With the keyboard on the breadcrumb itself, the same. */
		crumbs_open_unfocused(t, fx, &v, by_agent != 0);
		DD_EXPECT(t, ui_focus(&v.view, ID_CRUMBS));
		(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
		DD_EXPECT(t, !nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "February").found);
		/* It closes as the path changes under it, and only then. */
		crumbs_open_unfocused(t, fx, &v, by_agent != 0);
		ui_update(&v.view, ID_CRUMBS);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 2, v.crumbs.open);
		v.crumbs.count = 2;
		ui_update(&v.view, ID_CRUMBS);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 0, v.crumbs.open);
		DD_EXPECT(t, !nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "February").found);
		ui_test_end(fx);
	}
}

static void test_crumbs_overflow(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	ld_rectf r;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_NARROW_CRUMBS, UI_ROLE_BUTTON, "This PC");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_OFFSCREEN) != 0);
	n = nav_find_in(fx, &v.view, ID_NARROW_CRUMBS, UI_ROLE_BUTTON, "2026");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_OFFSCREEN) == 0);
	/* The overflow button is first, at the left. */
	r = ui_test_rect(&v.view, ID_NARROW_CRUMBS);
	(void)ui_test_click(&fx->window, r.x + 10.0f, r.y + r.height * 0.5f);
	(void)ui_test_frame(&fx->window);
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Pictures");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, 2, nav_last(&fx->heard, UI_EV_SELECT)->item);
	DD_EXPECT_EQ_U64(t, ID_NARROW_CRUMBS, nav_last(&fx->heard, UI_EV_SELECT)->id);
	ui_test_end(fx);
}

static void test_crumbs_typed_path(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_CRUMBS);
	(void)ui_test_click(&fx->window, r.x + r.width - 20.0f, r.y + r.height * 0.5f);
	DD_EXPECT_EQ_U64(t, 1, v.crumbs.editing);
	DD_EXPECT_EQ_U64(t, 0, v.crumbs.line.anchor);
	DD_EXPECT_EQ_U64(t, strlen("C:\\Pictures\\2026"), v.crumbs.line.caret);
	(void)ui_test_type(&fx->window, "D:\\x");
	DD_EXPECT_STR(t, "D:\\x", nav_last(&fx->heard, UI_EV_CHANGE)->text);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_STR(t, "D:\\x", nav_last(&fx->heard, UI_EV_COMMIT)->text);
	DD_EXPECT_EQ_U64(t, 0, v.crumbs.editing);
	(void)ui_test_key(&fx->window, UI_KEY_F1 + 3, 0);
	DD_EXPECT_EQ_U64(t, 1, v.crumbs.editing);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 0, v.crumbs.editing);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CANCEL));
	ui_test_end(fx);
}

static void test_crumbs_by_the_agent(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	ui_action a;
	nav_init(&v);
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = nav_action(&v.view, UI_DO_SET_TEXT, ID_CRUMBS);
	a.text = dd_string_cstr("E:\\");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "E:\\", nav_last(&fx->heard, UI_EV_COMMIT)->text);
	a = nav_action(&v.view, UI_DO_SELECT, ID_CRUMBS);
	a.key = 3;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_I64(t, 2, nav_last(&fx->heard, UI_EV_SELECT)->value);
	a = nav_action(&v.view, UI_DO_EXPAND, ID_CRUMBS);
	a.key = 1;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	a.key = 3;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 3, nav_last(&fx->heard, UI_Q_MENU)->item);
	ui_test_end(fx);
}

static void test_crumbs_passive_dividers(dd_test* t)
{
	nav_view v;
	ui_test_fixture* fx;
	nav_node first;
	nav_node second;
	nav_init(&v);
	v.crumb_items[0].flags = UI_CRUMB_DIVIDER;
	v.crumb_items[1].flags = UI_CRUMB_DIVIDER;
	v.crumb_items[2].flags = UI_CRUMB_DIVIDER;
	fx = nav_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	first = nav_find_in(fx, &v.view, ID_CRUMBS, UI_ROLE_BUTTON, "This PC");
	second = nav_find_in(fx, &v.view, ID_CRUMBS, UI_ROLE_BUTTON, "Pictures");
	DD_EXPECT(t, first.found && second.found);
	DD_EXPECT(t, second.node.x > first.node.x + first.node.width + 8);
	DD_EXPECT(t, (first.node.state & UI_STATE_EXPANDABLE) == 0);
	ui_test_end(fx);
}

/* ---- The command bar ------------------------------------------------------------------------------------------ */

static void test_commands_fit_and_run(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 5, v.commands.shown);
	n = nav_find_in(fx, &v.view, ID_COMMANDS, UI_ROLE_BUTTON, "Open...");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_OFFSCREEN) == 0);
	DD_EXPECT_EQ_U64(t, CMD_OPEN, n.node.command);
	DD_EXPECT(t, n.hint[0] != '\0');
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, CMD_OPEN, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	states[1] = UI_COMMAND_DISABLED;
	ui_commands_changed(fx->window.w);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	n = nav_find_in(fx, &v.view, ID_COMMANDS, UI_ROLE_BUTTON, "Open...");
	DD_EXPECT(t, (n.node.state & UI_STATE_DISABLED) != 0);
	/* A command hidden leaves the bar. */
	states[4] = UI_COMMAND_HIDDEN;
	ui_commands_changed(fx->window.w);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 4, v.commands.shown);
	ui_test_end(fx);
}

static void test_commands_overflow_into_more(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	ld_rectf r;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* 100 dips hold New and Open, 28 each, and More; Print goes first, then the last. */
	DD_EXPECT_EQ_U64(t, 2, v.narrow.shown);
	n = nav_find_in(fx, &v.view, ID_NARROW, UI_ROLE_BUTTON, "Print");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_OFFSCREEN) != 0);
	n = nav_find_in(fx, &v.view, ID_NARROW, UI_ROLE_BUTTON, "New");
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_OFFSCREEN) == 0);
	r = ui_test_rect(&v.view, ID_NARROW);
	(void)ui_test_click(&fx->window, r.x + 74.0f, r.y + r.height * 0.5f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_LIST));
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Print");
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, CMD_PRINT, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_LIST));
	ui_test_end(fx);
}

static void test_commands_keys_and_agent(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	ui_action a;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_COMMANDS));
	DD_EXPECT_EQ_U64(t, CMD_NEW, v.commands.focus);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, CMD_OPEN, v.commands.focus);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, CMD_OPEN, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, CMD_SHARE, v.commands.focus);
	/* The agent presses a command under More as one that shows. */
	a = nav_action(&v.view, UI_DO_PRESS, ID_NARROW);
	a.command = CMD_SHARE;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, CMD_SHARE, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	a.command = CMD_ABOUT;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

/* ---- The menu bar --------------------------------------------------------------------------------------------- */

static void test_navigation_overflow(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_def defs[sizeof nav_defs / sizeof nav_defs[0]];
	nav_init(&v);
	memcpy(defs, nav_defs, sizeof defs);
	defs[2].width = 0;
	defs[2].align = UI_ALIGN_STRETCH;
	v.view.def = defs;
	ui_test_fixture* fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	ui_test_resize(&fx->window, (ld_size){112, 480}, 1.0f);
	(void)ui_test_frame(&fx->window);
	nav_node n = nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "More");
	DD_EXPECT(t, n.found && n.node.x + n.node.width <= 112);
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_MENU));
	DD_EXPECT(t, nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Help").found);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_key(&fx->window, 'H', UI_MOD_ALT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.bar.open);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	n = nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_BUTTON, "More");
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Advanced");
	DD_EXPECT(t, nav_click_node(fx, &n));
	DD_EXPECT_EQ_U64(t, ID_ADVANCED, v.tabs.selected);
	(void)ui_test_frame(&fx->window);
	n = nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_TAB, "Advanced");
	DD_EXPECT(t, n.found && n.node.width > 0 && (n.node.state & UI_STATE_OFFSCREEN) == 0);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, UI_MOD_ALT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_LIST));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	ui_test_resize(&fx->window, (ld_size){640, 480}, 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, !nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "More").found);
	DD_EXPECT(t, !nav_find_in(fx, &v.view, ID_TABS, UI_ROLE_BUTTON, "More").found);
	DD_EXPECT(t, nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "Help").found);
	DD_EXPECT(t, v.tabs.scroll == 0.0f);
	ui_test_end(fx);
}

static void test_menu_bar_by_pointer(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "File");
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.bar.open);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_MENU));
	n = nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "File");
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDED) != 0);
	/* With a menu open, the pointer moving to another title opens its menu instead. */
	n = nav_find_in(fx, &v.view, ID_BAR, UI_ROLE_MENU_ITEM, "Edit");
	DD_EXPECT(t, nav_hover_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.bar.open);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_MENU));
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Copy path");
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, CMD_COPY_PATH, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	DD_EXPECT_EQ_U64(t, 0, v.bar.open);
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	ui_test_end(fx);
}

static void test_menu_bar_by_keys(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* Alt let go alone puts the bar in menu mode, its letters underlined. */
	(void)ui_test_key(&fx->window, UI_KEY_ALT, UI_MOD_ALT);
	DD_EXPECT_EQ_U64(t, 1, v.bar.keyboard);
	DD_EXPECT_EQ_U64(t, 1, v.bar.mnemonics);
	DD_EXPECT_EQ_U64(t, 1, v.bar.hot);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 2, v.bar.hot);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.bar.open);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.bar.open);
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 0, v.bar.keyboard);
	/* Alt and a title's letter open its menu; F10 is menu mode too. */
	(void)ui_test_key(&fx->window, 'H', UI_MOD_ALT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.bar.open);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_key(&fx->window, UI_KEY_F1 + 9, 0);
	DD_EXPECT_EQ_U64(t, 1, v.bar.keyboard);
	ui_test_end(fx);
}

static void test_menu_bar_by_the_agent(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	ui_action a;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = nav_action(&v.view, UI_DO_EXPAND, ID_BAR);
	a.key = MENU_HELP;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.bar.open);
	a.kind = UI_DO_COLLAPSE;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.bar.open);
	a.kind = UI_DO_EXPAND;
	a.key = 4242;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

static void test_navigation_golden(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_golden(t, "plain_navigation_dark", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case navigation_cases[] = {
	{"tabs_select_by_pointer", test_tabs_select_by_pointer},
	{"tabs_keys", test_tabs_keys},
	{"tabs_documents_close_and_select", test_tabs_documents_close_and_select},
	{"tabs_drag_reorders", test_tabs_drag_reorders},
	{"tabs_segments_and_wheel", test_tabs_segments_and_wheel},
	{"tabs_by_the_agent", test_tabs_by_the_agent},
	{"tabs_hidden", test_tabs_hidden},
	{"crumbs_select_and_children", test_crumbs_select_and_children},
	{"crumbs_children_by_the_keyboard", test_crumbs_children_by_the_keyboard},
	{"crumbs_overflow", test_crumbs_overflow},
	{"crumbs_typed_path", test_crumbs_typed_path},
	{"crumbs_by_the_agent", test_crumbs_by_the_agent},
	{"crumbs_passive_dividers", test_crumbs_passive_dividers},
	{"commands_fit_and_run", test_commands_fit_and_run},
	{"commands_overflow_into_more", test_commands_overflow_into_more},
	{"commands_keys_and_agent", test_commands_keys_and_agent},
	{"navigation_overflow", test_navigation_overflow},
	{"menu_bar_by_pointer", test_menu_bar_by_pointer},
	{"menu_bar_by_keys", test_menu_bar_by_keys},
	{"menu_bar_by_the_agent", test_menu_bar_by_the_agent},
	{"navigation_golden", test_navigation_golden},
};

const dd_test_suite ui_plain_navigation_suite = {"plain_navigation", navigation_cases,
                                                 sizeof navigation_cases / sizeof navigation_cases[0]};

/* ---- Menus ---------------------------------------------------------------------------------------------------- */

static const ui_choice nav_recent[] = {
	{.text = DD_STR("&Recent one"), .command = CMD_RECENT, .item = 5},
};

/* Opens a menu of the tables as a context menu over the view, for record item. */
static bool nav_context(ui_test_fixture* fx, nav_view* v, uint32_t menu, uint64_t item)
{
	ld_pointf at = {100.0f, 100.0f};
	dd_status status = ui_menu_show(&v->view, menu, ID_COMMANDS, item, at);
	(void)ui_test_frame(&fx->window);
	return DD_EXPECT_OK(fx->t, status) && DD_EXPECT_EQ_U64(fx->t, 1, nav_open_popups(fx, UI_POPUP_MENU));
}

static void test_menu_rows_from_the_tables(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	const ui_test_heard* h;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.choices = nav_recent;
	fx->heard.choice_count = 1;
	if (!nav_context(fx, &v, MENU_FILE, 77))
	{
		ui_test_end(fx);
		return;
	}
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "New");
	DD_EXPECT(t, n.found);
	DD_EXPECT_EQ_U64(t, CMD_NEW, n.node.command);
	DD_EXPECT(t, n.hint[0] != '\0');
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Share to");
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDABLE) != 0);
	/* Two separators in a row are one. */
	DD_EXPECT_EQ_U64(t, 2, nav_count_role(fx, UI_ROLE_SEPARATOR, true));
	/* The dynamic section's rows are the view's answer, asked by the menu and the section. */
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Recent one");
	DD_EXPECT(t, n.found);
	h = ui_test_last(&fx->heard, UI_Q_MENU);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, MENU_FILE, h->id);
		DD_EXPECT_EQ_I64(t, SECTION_RECENT, h->value);
		DD_EXPECT_EQ_U64(t, 77, h->item);
	}
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, CMD_RECENT, h->id);
		DD_EXPECT_EQ_U64(t, 5, h->item);
	}
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	ui_test_end(fx);
}

static void test_menu_keys_choose(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL || !nav_context(fx, &v, MENU_CONTEXT, 77))
	{
		ui_test_end(fx);
		return;
	}
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_frame(&fx->window);
	h = ui_test_last(&fx->heard, UI_EV_COMMAND);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, CMD_SAVE, h->id);
		DD_EXPECT_EQ_U64(t, 77, h->item);
	}
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	/* A row's letter chooses it where no other row has it. */
	if (nav_context(fx, &v, MENU_CONTEXT, 78))
	{
		(void)ui_test_key(&fx->window, 'X', 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, CMD_EXIT, nav_last(&fx->heard, UI_EV_COMMAND)->id);
		DD_EXPECT_EQ_U64(t, 78, nav_last(&fx->heard, UI_EV_COMMAND)->item);
	}
	ui_test_end(fx);
}

static void test_menu_escape_and_disabled(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	states[2] = UI_COMMAND_DISABLED;
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL || !nav_context(fx, &v, MENU_CONTEXT, 0))
	{
		ui_test_end(fx);
		return;
	}
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Save");
	DD_EXPECT(t, (n.node.state & UI_STATE_DISABLED) != 0);
	(void)nav_click_node(fx, &n);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_MENU));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMAND));
	ui_test_end(fx);
}

static void test_menu_hidden_rows(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_init(&v);
	/* Exit, the context menu's last row, is hidden: the rule above it has nothing to part, and goes too. */
	states[5] = UI_COMMAND_HIDDEN;
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL || !nav_context(fx, &v, MENU_CONTEXT, 0))
	{
		ui_test_end(fx);
		return;
	}
	DD_EXPECT(t, nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Save").found);
	DD_EXPECT(t, !nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Exit").found);
	DD_EXPECT_EQ_U64(t, 0, nav_count_role(fx, UI_ROLE_SEPARATOR, true));
	/* The keys never land on what is not there: End is Save. */
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, CMD_SAVE, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	ui_test_end(fx);
}

static void test_menu_submenu(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node n;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL || !nav_context(fx, &v, MENU_FILE, 9))
	{
		ui_test_end(fx);
		return;
	}
	/* The pointer coming to a submenu's row opens it beside the row. */
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Share to");
	DD_EXPECT(t, nav_hover_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, nav_open_popups(fx, UI_POPUP_MENU));
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Share to");
	DD_EXPECT(t, (n.node.state & UI_STATE_EXPANDED) != 0);
	/* Left in the submenu closes it alone. */
	(void)ui_test_key(&fx->window, UI_KEY_LEFT, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, nav_open_popups(fx, UI_POPUP_MENU));
	/* Right on its row opens it again, and its row runs with the menu's record. */
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, nav_open_popups(fx, UI_POPUP_MENU));
	n = nav_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Copy path");
	DD_EXPECT(t, nav_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, CMD_COPY_PATH, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	DD_EXPECT_EQ_U64(t, 9, nav_last(&fx->heard, UI_EV_COMMAND)->item);
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	ui_test_end(fx);
}

static void test_menu_by_the_agent(dd_test* t)
{
	uint8_t states[NAV_COMMANDS] = {0};
	ui_app_def tables = nav_tables(dd_slice_of(states, sizeof states));
	nav_view v;
	ui_test_fixture* fx;
	nav_node menu;
	ui_action a;
	nav_init(&v);
	fx = nav_begin(t, &tables, &v.view);
	if (fx == NULL || !nav_context(fx, &v, MENU_CONTEXT, 3))
	{
		ui_test_end(fx);
		return;
	}
	menu = nav_find(fx, &v.view, 0, UI_ROLE_MENU, "");
	if (!menu.found)
	{
		const ui_snapshot* s = ui_test_snapshot(&fx->window);
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			if (nodes.p[i].role == UI_ROLE_MENU)
			{
				menu = nav_copy(s, &nodes.p[i]);
				break;
			}
		}
		if (s != NULL)
		{
			dd_block_free(&s->block, fx->t->alloc);
		}
	}
	if (!DD_EXPECT(t, menu.found))
	{
		ui_test_end(fx);
		return;
	}
	memset(&a, 0, sizeof a);
	a.kind = UI_DO_PRESS;
	a.via = UI_VIA_TEST;
	a.view = menu.node.view;
	a.id = menu.node.id;
	a.command = CMD_OPEN;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, CMD_OPEN, nav_last(&fx->heard, UI_EV_COMMAND)->id);
	DD_EXPECT_EQ_U64(t, 3, nav_last(&fx->heard, UI_EV_COMMAND)->item);
	DD_EXPECT_EQ_U64(t, UI_VIA_TEST, nav_last(&fx->heard, UI_EV_COMMAND)->via);
	DD_EXPECT_EQ_U64(t, 0, nav_open_popups(fx, UI_POPUP_MENU));
	ui_test_end(fx);
}

static const dd_test_case menu_cases[] = {
	{"menu_rows_from_the_tables", test_menu_rows_from_the_tables},
	{"menu_keys_choose", test_menu_keys_choose},
	{"menu_escape_and_disabled", test_menu_escape_and_disabled},
	{"menu_hidden_rows", test_menu_hidden_rows},
	{"menu_submenu", test_menu_submenu},
	{"menu_by_the_agent", test_menu_by_the_agent},
};

const dd_test_suite ui_plain_menu_suite = {"plain_menu", menu_cases, sizeof menu_cases / sizeof menu_cases[0]};

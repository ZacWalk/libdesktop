// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's window as the views design builds it - a navigation bar of icon buttons, a breadcrumb, a search
// edit and a command bar in the top slot; 100,000 synthetic records in tiles, in sections, with a minimap, filling the
// window; a status bar of labels, a progress bar and a zoom slider at the bottom - laid out, scrolled, read, pressed and
// drawn, with only what shows laid out and only what changed drawn again.

#include "core_tests.h"
#include "diffractor_tests.h"

#include <inttypes.h>

/* ---- The views ------------------------------------------------------------------------------------------------ */

static const ui_command dfx_commands[] = {
	{.id = DFX_CMD_BACK,
     .text = DD_STR("&Back"),
     .name = DD_STR("back"),
     .icon = 0xE72B,
     .tooltip = DD_STR("Back"),
     .keys = {UI_MOD_ALT | UI_KEY_LEFT}},
	{.id = DFX_CMD_FORWARD,
     .text = DD_STR("&Forward"),
     .name = DD_STR("forward"),
     .icon = 0xE72A,
     .tooltip = DD_STR("Forward"),
     .keys = {UI_MOD_ALT | UI_KEY_RIGHT}},
	{.id = DFX_CMD_UP,
     .text = DD_STR("&Up"),
     .name = DD_STR("up"),
     .icon = 0xE74A,
     .tooltip = DD_STR("Up a folder"),
     .keys = {UI_MOD_ALT | UI_KEY_UP}},
	{.id = DFX_CMD_SORT,
     .text = DD_STR("&Sort"),
     .name = DD_STR("sort"),
     .icon = 0xE8CB,
     .flags = UI_COMMAND_TEXT,
     .group = DFX_GROUP_VIEW},
	{.id = DFX_CMD_MINIMAP,
     .text = DD_STR("&Minimap"),
     .name = DD_STR("minimap"),
     .icon = 0xE80A,
     .flags = UI_COMMAND_CHECKABLE,
     .group = DFX_GROUP_VIEW},
};

const ui_app_def dfx_tables = {
	.name = DD_STR("Diffractor"),
	.command_count = (uint32_t)(sizeof dfx_commands / sizeof dfx_commands[0]),
	.commands = dfx_commands,
};

static const ui_def nav_def[] = {
	{.kind = UI_ROW,
     .children = 6,
     .id = DFX_ID_NAV,
     .height = 40,
     .pad = 4,
     .gap = 4,
     .align = UI_ALIGN_CENTRE,
     .state = offsetof(dfx_nav, row)},
	{.kind = UI_BUTTON,
     .id = DFX_ID_BACK,
     .width = 32,
     .state = offsetof(dfx_nav, back),
     .command = DFX_CMD_BACK,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = DFX_ID_FORWARD,
     .width = 32,
     .state = offsetof(dfx_nav, forward),
     .command = DFX_CMD_FORWARD,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = DFX_ID_UP,
     .width = 32,
     .state = offsetof(dfx_nav, up),
     .command = DFX_CMD_UP,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BREADCRUMB,
     .id = DFX_ID_PATH,
     .grow = 1,
     .state = offsetof(dfx_nav, path),
     .buffer = offsetof(dfx_nav, path_text),
     .capacity = sizeof(((dfx_nav*)0)->path_text),
     .extra = offsetof(dfx_nav, crumbs),
     .extra_capacity = sizeof(((dfx_nav*)0)->crumbs)},
	{.kind = UI_EDIT,
     .id = DFX_ID_SEARCH,
     .width = 180,
     .state = offsetof(dfx_nav, search),
     .buffer = offsetof(dfx_nav, search_text),
     .capacity = sizeof(((dfx_nav*)0)->search_text),
     .text = DD_STR("Search")},
	{.kind = UI_COMMANDS, .id = DFX_ID_COMMANDS, .state = offsetof(dfx_nav, commands), .group = DFX_GROUP_VIEW},
};

static const ui_def items_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_TILES,
     .id = DFX_ID_TILES,
     .grow = 1,
     .state = offsetof(dfx_items, tiles),
     .buffer = offsetof(dfx_items, rename),
     .capacity = sizeof(((dfx_items*)0)->rename),
     .extra = offsetof(dfx_items, undo),
     .extra_capacity = sizeof(((dfx_items*)0)->undo)},
};

static const ui_def status_def[] = {
	{.kind = UI_ROW,
     .children = 4,
     .id = DFX_ID_STATUS,
     .height = 28,
     .pad_x = 8,
     .gap = 12,
     .align = UI_ALIGN_CENTRE,
     .state = offsetof(dfx_status, row)},
	{.kind = UI_LABEL,
     .id = DFX_ID_COUNT,
     .state = offsetof(dfx_status, count),
     .buffer = offsetof(dfx_status, count_text),
     .capacity = sizeof(((dfx_status*)0)->count_text)},
	{.kind = UI_LABEL,
     .id = DFX_ID_SELECTION,
     .grow = 1,
     .state = offsetof(dfx_status, selection),
     .buffer = offsetof(dfx_status, selection_text),
     .capacity = sizeof(((dfx_status*)0)->selection_text)},
	{.kind = UI_PROGRESS, .id = DFX_ID_PROGRESS, .width = 120, .state = offsetof(dfx_status, progress), .max = 1.0},
	{.kind = UI_SLIDER,
     .id = DFX_ID_ZOOM,
     .width = 120,
     .state = offsetof(dfx_status, zoom),
     .min = 50.0,
     .max = 400.0,
     .step = 10.0},
};

static const ui_field dfx_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(dfx_item, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(dfx_item, name), .size = 24, .flags = UI_FIELD_EDIT},
	{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(dfx_item, width)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(dfx_item, state)},
};

/* The items view's callback: a selection is told to the status bar, as Diffractor's is. */
static uint32_t items_heard(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	dfx_app* a = (dfx_app*)app;
	(void)view;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_SELECT:
	{
		char text[64];
		a->selects += 1;
		a->selected = e->in.selection.count;
		(void)snprintf(text, sizeof text, "%" PRIu32 " selected", e->in.selection.count);
		(void)ui_set_text(&a->status.view, DFX_ID_SELECTION, dd_string_cstr(text));
		return UI_DONE;
	}
	case UI_EV_RANGE: a->ranges += 1; return UI_DONE;
	case UI_EV_OPEN: a->opened = e->item; return UI_DONE;
	default: return UI_DEFAULT;
	}
}

dfx_app* dfx_begin(dd_test* t, bool minimap)
{
	static const ui_slot slots[3] = {
		{DFX_SLOT_NAV, UI_TOP, {0, 0, 0, 0}, 0, 0, 0},
		{DFX_SLOT_ITEMS, UI_FILL, {0, 0, 0, 0}, 0, 0, 0},
		{DFX_SLOT_STATUS, UI_BOTTOM, {0, 0, 0, 0}, 0, 0, 0},
	};
	dfx_app* a = (dfx_app*)dd_alloc(t->alloc, sizeof *a);
	ui_binding b;
	ui_window* w;
	uint32_t i;
	if (!DD_EXPECT(t, a != NULL))
	{
		return NULL;
	}
	memset(a, 0, sizeof *a);
	a->t = t;
	a->records = (dfx_item*)dd_alloc(t->alloc, sizeof(dfx_item) * DFX_RECORDS);
	if (!DD_EXPECT(t, a->records != NULL))
	{
		dd_free(t->alloc, a, sizeof *a);
		return NULL;
	}
	memset(a->records, 0, sizeof(dfx_item) * DFX_RECORDS);
	for (i = 0; i < DFX_RECORDS; ++i)
	{
		dfx_item* r = &a->records[i];
		bool portrait = i % 7 == 3;
		r->key = (uint64_t)i + 1;
		r->width = portrait ? 3000u : 4000u;
		r->height = portrait ? 4000u : 3000u;
		(void)snprintf(r->name, sizeof r->name, "IMG_%06" PRIu32 ".jpg", i);
	}
	for (i = 0; i < DFX_SECTIONS; ++i)
	{
		(void)snprintf(a->section_titles[i], sizeof a->section_titles[i], "Folder %02" PRIu32, i);
		a->sections[i].first = i * (DFX_RECORDS / DFX_SECTIONS);
		a->sections[i].count = DFX_RECORDS / DFX_SECTIONS;
		a->sections[i].title = dd_string_cstr(a->section_titles[i]);
		a->sections[i].key = 1000000u + i;
	}
	a->fx = ui_test_begin(t, &dfx_tables, core_size(1280, 800), 1.0f);
	if (a->fx == NULL)
	{
		dfx_end(a);
		return NULL;
	}
	w = a->fx->window.w;
	a->nav.view.def = nav_def;
	a->nav.view.count = (uint32_t)(sizeof nav_def / sizeof nav_def[0]);
	a->nav.view.size = (uint32_t)sizeof a->nav;
	a->nav.view.name = dd_string_cstr("navigation");
	a->nav.path.count = 3;
	(void)snprintf(a->nav.crumbs[0].text, sizeof a->nav.crumbs[0].text, "C:");
	(void)snprintf(a->nav.crumbs[1].text, sizeof a->nav.crumbs[1].text, "Photos");
	(void)snprintf(a->nav.crumbs[2].text, sizeof a->nav.crumbs[2].text, "2024");
	a->nav.crumbs[0].key = 1;
	a->nav.crumbs[1].key = 2;
	a->nav.crumbs[2].key = 3;
	a->items.view.def = items_def;
	a->items.view.count = (uint32_t)(sizeof items_def / sizeof items_def[0]);
	a->items.view.size = (uint32_t)sizeof a->items;
	a->items.view.name = dd_string_cstr("items");
	a->items.tiles.minimap = minimap ? 1u : 0u;
	a->status.view.def = status_def;
	a->status.view.count = (uint32_t)(sizeof status_def / sizeof status_def[0]);
	a->status.view.size = (uint32_t)sizeof a->status;
	a->status.view.name = dd_string_cstr("status");
	(void)snprintf(a->status.count_text, sizeof a->status.count_text, "100,000 items");
	a->status.zoom.value = 100.0;
	ui_window_set_slots(w, (ui_slot_list){slots, 3});
	if (!DD_EXPECT_OK(t, ui_window_set_view(w, DFX_SLOT_NAV, &a->nav.view, ui_test_record, &a->nav_heard)) ||
	    !DD_EXPECT_OK(t, ui_window_set_view(w, DFX_SLOT_ITEMS, &a->items.view, items_heard, a)) ||
	    !DD_EXPECT_OK(t, ui_window_set_view(w, DFX_SLOT_STATUS, &a->status.view, ui_test_record, &a->fx->heard)))
	{
		dfx_end(a);
		return NULL;
	}
	memset(&b, 0, sizeof b);
	b.fields = dfx_fields;
	b.field_count = (uint32_t)(sizeof dfx_fields / sizeof dfx_fields[0]);
	b.records = a->records;
	b.count = DFX_RECORDS;
	b.stride = (uint32_t)sizeof(dfx_item);
	b.sections = a->sections;
	b.section_count = DFX_SECTIONS;
	if (!DD_EXPECT_OK(t, ui_bind(&a->items.view, DFX_ID_TILES, b)))
	{
		dfx_end(a);
		return NULL;
	}
	(void)ui_test_frame(&a->fx->window);
	return a;
}

void dfx_end(dfx_app* a)
{
	dd_test* t;
	if (a == NULL)
	{
		return;
	}
	t = a->t;
	if (a->fx != NULL)
	{
		ui_test_end(a->fx);
	}
	if (a->records != NULL)
	{
		dd_free(t->alloc, a->records, sizeof(dfx_item) * DFX_RECORDS);
	}
	dd_free(t->alloc, a, sizeof *a);
}

/* ---- The tests ------------------------------------------------------------------------------------------------ */

static ld_rectf tiles_bounds(const dfx_app* a)
{
	ld_rectf r = a->items.tiles.control.bounds;
	r.x += a->items.view.bounds.x;
	r.y += a->items.view.bounds.y;
	return r;
}

/* The centre of the first record the tiles show, in the window's pixels, found as the agent finds it: through the
   snapshot; and its key. False where none shows. */
static bool first_record(dd_test* t, dfx_app* a, ld_pointf* at, uint64_t* key)
{
	const ui_snapshot* s = ui_test_snapshot(&a->fx->window);
	ui_snapshot_node_list nodes;
	size_t i;
	bool found = false;
	if (s == NULL)
	{
		return false;
	}
	nodes = ui_snapshot_nodes(s);
	for (i = 0; i < nodes.len && !found; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		/* A record, not a section's heading, whose keys lie past the records'. */
		if (n->view == a->items.view.index && n->id == DFX_ID_TILES && n->key != 0 && n->key <= DFX_RECORDS &&
		    n->role != UI_ROLE_SECTION && n->width > 0 && n->height > 0 && (n->state & UI_STATE_OFFSCREEN) == 0)
		{
			at->x = (float)n->x + (float)n->width * 0.5f;
			at->y = (float)n->y + (float)n->height * 0.5f;
			*key = n->key;
			found = true;
		}
	}
	dd_block_free(&s->block, t->alloc);
	return found;
}

static void test_slots_and_what_shows(dd_test* t)
{
	dfx_app* a = dfx_begin(t, false);
	const ui_items* it;
	if (a == NULL)
	{
		return;
	}
	it = &a->items.tiles.items;
	/* The bars take what they ask at the top and the bottom; the tiles fill what is left. */
	DD_EXPECT_NEAR(t, 0.0, (double)a->nav.view.bounds.y, 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)a->nav.view.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 1280.0, (double)a->nav.view.bounds.width, 0.01);
	DD_EXPECT_NEAR(t, 800.0 - 28.0, (double)a->status.view.bounds.y, 0.01);
	DD_EXPECT_NEAR(t, 28.0, (double)a->status.view.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)a->items.view.bounds.y, 0.01);
	DD_EXPECT_NEAR(t, 800.0 - 40.0 - 28.0, (double)a->items.view.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 1280.0, (double)a->items.tiles.control.bounds.width, 0.5);
	/* The breadcrumb takes the room the buttons, the search and the commands leave. */
	DD_EXPECT(t, a->nav.path.control.bounds.width > 400.0f);
	DD_EXPECT_NEAR(t, 180.0, (double)a->nav.search.control.bounds.width, 0.01);
	DD_EXPECT(t, a->nav.commands.control.bounds.width > 0.0f);
	/* Of 100,000 records only those that show are laid out. */
	DD_EXPECT(t, a->items.tiles.columns > 1);
	DD_EXPECT(t, it->shown > 0 && it->shown < 1000);
	DD_EXPECT_EQ_U64(t, 0, it->first);
	DD_EXPECT_EQ_U64(t, DFX_RECORDS, it->binding.count);
	DD_EXPECT(t, it->scroll.content.height > (double)it->scroll.viewport.height * 100.0);
	DD_EXPECT_STR(t, "100,000 items", dd_string_cstr(a->status.count_text));
	dfx_end(a);
}

static void test_scrolling_and_reveal(dd_test* t)
{
	dfx_app* a = dfx_begin(t, false);
	ld_rectf r;
	const ui_items* it;
	if (a == NULL)
	{
		return;
	}
	it = &a->items.tiles.items;
	r = tiles_bounds(a);
	a->ranges = 0;
	DD_EXPECT(t, ui_test_wheel(&a->fx->window, r.x + r.width * 0.5f, r.y + r.height * 0.5f, 0.0f, 600.0f));
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT(t, it->scroll.offset.y > 0.0);
	DD_EXPECT(t, it->first > 0);
	DD_EXPECT(t, a->ranges > 0);
	/* The last record, far below, is scrolled to. */
	ui_reveal(&a->items.view, DFX_ID_TILES, DFX_RECORDS);
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT(t, it->first + it->shown >= DFX_RECORDS - a->items.tiles.columns);
	DD_EXPECT(t, it->shown < 1000);
	DD_EXPECT_NEAR(t, (double)(it->scroll.content.height - (double)it->scroll.viewport.height),
	               (double)it->scroll.offset.y, 1.0);
	/* And the first again. */
	ui_reveal(&a->items.view, DFX_ID_TILES, 1);
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT_EQ_U64(t, 0, it->first);
	dfx_end(a);
}

static void test_minimap(dd_test* t)
{
	dfx_app* with = dfx_begin(t, true);
	dfx_app* without;
	ld_rectf r;
	uint32_t columns;
	if (with == NULL)
	{
		return;
	}
	columns = with->items.tiles.columns;
	r = tiles_bounds(with);
	/* A press low on the minimap scrolls far down. */
	DD_EXPECT(t, ui_test_click(&with->fx->window, r.x + r.width - 6.0f, r.y + r.height * 0.75f));
	(void)ui_test_frame(&with->fx->window);
	DD_EXPECT(t, with->items.tiles.items.scroll.offset.y > with->items.tiles.items.scroll.content.height * 0.5 -
	                                                           (double)with->items.tiles.items.scroll.viewport.height);
	dfx_end(with);
	without = dfx_begin(t, false);
	if (without == NULL)
	{
		return;
	}
	/* The minimap takes room from the tiles. */
	DD_EXPECT(t, without->items.tiles.columns >= columns);
	dfx_end(without);
}

static void test_selection_reaches_status(dd_test* t)
{
	dfx_app* a = dfx_begin(t, false);
	ld_rect label;
	ld_pointf at = {0.0f, 0.0f};
	uint64_t key = 0;
	const ui_items* it;
	if (a == NULL)
	{
		return;
	}
	it = &a->items.tiles.items;
	if (!DD_EXPECT(t, first_record(t, a, &at, &key)))
	{
		dfx_end(a);
		return;
	}
	DD_EXPECT(t, ui_test_click(&a->fx->window, at.x, at.y));
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT(t, a->selects > 0);
	DD_EXPECT_EQ_U64(t, 1, a->selected);
	DD_EXPECT_EQ_U64(t, key, it->focus);
	if (DD_EXPECT(t, key != 0 && key <= DFX_RECORDS))
	{
		DD_EXPECT(t, (a->records[key - 1].state & UI_ITEM_SELECTED) != 0);
	}
	DD_EXPECT_STR(t, "1 selected", dd_string_cstr(a->status.selection_text));
	/* The status bar's label was drawn again where it lies. */
	label.left = (int32_t)(a->status.view.bounds.x + a->status.selection.control.bounds.x);
	label.top = (int32_t)(a->status.view.bounds.y + a->status.selection.control.bounds.y);
	label.right = label.left + (int32_t)a->status.selection.control.bounds.width;
	label.bottom = label.top + (int32_t)a->status.selection.control.bounds.height;
	DD_EXPECT(t, !ld_rect_is_empty(ld_rect_intersect(a->fx->window.last.damage, label)));
	/* Ctrl+A selects every record, and the status says so. */
	DD_EXPECT(t, ui_test_chord(&a->fx->window, "ctrl+A"));
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT_EQ_U64(t, DFX_RECORDS, a->selected);
	DD_EXPECT_STR(t, "100000 selected", dd_string_cstr(a->status.selection_text));
	dfx_end(a);
}

static void test_changed_record_damages_its_tile(dd_test* t)
{
	dfx_app* a = dfx_begin(t, false);
	ld_rectf r;
	ld_rect damage;
	int64_t area;
	if (a == NULL)
	{
		return;
	}
	r = tiles_bounds(a);
	(void)ui_test_frame(&a->fx->window);
	/* A record that shows is renamed: its tile alone is drawn again. */
	(void)snprintf(a->records[2].name, sizeof a->records[2].name, "renamed.jpg");
	ui_changed(&a->items.view, DFX_ID_TILES, a->records[2].key);
	DD_EXPECT(t, ui_test_frame(&a->fx->window));
	damage = a->fx->window.last.damage;
	DD_EXPECT(t, !ld_rect_is_empty(damage));
	area = (int64_t)(damage.right - damage.left) * (int64_t)(damage.bottom - damage.top);
	DD_EXPECT(t, (double)area < (double)(r.width * r.height) * 0.1);
	/* One that does not show draws nothing. */
	ui_changed(&a->items.view, DFX_ID_TILES, a->records[DFX_RECORDS - 1].key);
	(void)ui_test_frame(&a->fx->window);
	DD_EXPECT(t, ld_rect_is_empty(a->fx->window.last.damage));
	dfx_end(a);
}

static void test_navigation_presses(dd_test* t)
{
	dfx_app* a = dfx_begin(t, false);
	const ui_test_heard* heard;
	const ui_snapshot* s;
	if (a == NULL)
	{
		return;
	}
	ui_test_recorder_clear(&a->nav_heard);
	DD_EXPECT(t, ui_test_click_control(&a->fx->window, &a->nav.view, DFX_ID_BACK));
	heard = ui_test_last(&a->nav_heard, UI_EV_COMMAND);
	DD_EXPECT(t, heard != NULL && heard->id == DFX_CMD_BACK);
	/* A command's key runs it for the focused view, and then the window. */
	DD_EXPECT(t, ui_test_chord(&a->fx->window, "alt+up"));
	DD_EXPECT(t, ui_test_last(&a->fx->window_heard, UI_EV_COMMAND) != NULL ||
	                 (ui_test_last(&a->nav_heard, UI_EV_COMMAND) != NULL &&
	                  ui_test_last(&a->nav_heard, UI_EV_COMMAND)->id == DFX_CMD_UP));
	/* The snapshot names every part of the bars, and the records that show. */
	s = ui_test_snapshot(&a->fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* tiles = ui_test_node_of(s, a->items.view.index, DFX_ID_TILES);
		DD_EXPECT(t, ui_test_node_of(s, a->nav.view.index, DFX_ID_PATH) != NULL);
		DD_EXPECT(t, ui_test_node_of(s, a->nav.view.index, DFX_ID_SEARCH) != NULL);
		DD_EXPECT(t, ui_test_node_of(s, a->status.view.index, DFX_ID_ZOOM) != NULL);
		DD_EXPECT(t, tiles != NULL);
		DD_EXPECT(t, ui_snapshot_nodes(s).len < 3000);
		DD_EXPECT_EQ_U64(t, 3, s->views);
		dd_block_free(&s->block, t->alloc);
	}
	dfx_end(a);
}

static const dd_test_case diffractor_cases[] = {
	{"slots_and_what_shows", test_slots_and_what_shows},
	{"scrolling_and_reveal", test_scrolling_and_reveal},
	{"minimap", test_minimap},
	{"selection_reaches_status", test_selection_reaches_status},
	{"changed_record_damages_its_tile", test_changed_record_damages_its_tile},
	{"navigation_presses", test_navigation_presses},
};

const dd_test_suite ui_core_diffractor_suite = {"core_diffractor", diffractor_cases,
                                                sizeof diffractor_cases / sizeof diffractor_cases[0]};

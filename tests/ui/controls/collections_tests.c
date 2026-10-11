// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the tests of the bound collections - UI_LIST (rows and trees), UI_TABLE, UI_TILES, and UI_PROPERTIES,
// over the engine of src/ui/controls/items.c - on the offscreen ui of ui_test_support.h: bindings checked, a hundred
// thousand records laid out and scrolled while only what shows is drawn, the selection and its anchors through a
// sort, the keyboard, a band, renaming in place, drops, sections and the minimap's proportions, pictures pending and
// then changed, trees opening, tables' columns, properties straight off a packed block, a template for each record,
// the snapshot's rows and the agent's actions.

#include "ui_tests.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum
{
	ID_ITEMS = 1,
	ID_RAIL_PAGES = 10,
	TEST_ITEM_ASPECT_FIELD = 3,
	TEST_MAGIC = 0x53505254, /* "TRPS": the packed properties' */
	TEST_VERSION = 1
};

/* ---- Records -------------------------------------------------------------------------------------------------- */

typedef struct test_item
{
	uint64_t key;
	uint32_t width; /* its picture's */
	uint32_t height;
	char name[24];
	uint8_t state; /* the control's */
	uint8_t done;  /* a task's check */
	uint8_t kind;  /* which template draws it */
	uint8_t pad[5];
} test_item;

/* The test's records, and how many of them. */
typedef struct test_item_slice
{
	test_item* p;
	size_t len;
} test_item_slice;

static const ui_field item_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24, .flags = UI_FIELD_EDIT},
	[TEST_ITEM_ASPECT_FIELD - 1] = {.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(test_item, width)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(test_item, state)},
};

/* n records keyed 1 to n, named "item 00000" on, their pictures 4 by 3; from the test's tally. None, with the test
   failed, where it refuses. */
static test_item_slice make_items(dd_test* t, uint32_t n)
{
	test_item_slice items;
	uint32_t i;
	items.p = (test_item*)dd_alloc(t->alloc, sizeof(test_item) * n);
	items.len = items.p != NULL ? n : 0;
	if (!DD_EXPECT(t, items.p != NULL))
	{
		return items;
	}
	memset(items.p, 0, sizeof(test_item) * n);
	for (i = 0; i < n; ++i)
	{
		items.p[i].key = (uint64_t)i + 1;
		items.p[i].width = 4000;
		items.p[i].height = 3000;
		(void)snprintf(items.p[i].name, sizeof items.p[i].name, "item %05" PRIu32, i);
	}
	return items;
}

static void free_items(dd_test* t, test_item_slice items)
{
	if (items.p != NULL)
	{
		dd_free(t->alloc, items.p, sizeof(test_item) * items.len);
	}
}

static const dd_view_u32 no_order = {NULL, 0};

static ui_binding bind_items(test_item_slice items, dd_view_u32 order)
{
	ui_binding b;
	LD_CHECK(items.len <= UINT32_MAX && order.len <= UINT32_MAX);
	memset(&b, 0, sizeof b);
	b.fields = item_fields;
	b.field_count = (uint32_t)(sizeof item_fields / sizeof item_fields[0]);
	b.records = items.p;
	b.count = (uint32_t)items.len;
	b.stride = (uint32_t)sizeof(test_item);
	b.order = order.p;
	b.order_count = (uint32_t)order.len;
	return b;
}

static void name_item(test_item* item, const char* name)
{
	(void)snprintf(item->name, sizeof item->name, "%s", name);
}

static uint32_t count_selected(test_item_slice items)
{
	size_t i;
	uint32_t selected = 0;
	for (i = 0; i < items.len; ++i)
	{
		selected += (items.p[i].state & UI_ITEM_SELECTED) != 0 ? 1u : 0u;
	}
	return selected;
}

/* ---- Views ---------------------------------------------------------------------------------------------------- */

typedef struct tiles_view
{
	ui_view view;
	ui_tiles_state tiles;
	char rename[64];
	char undo[256];
} tiles_view;

static const ui_def tiles_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_TILES,
     .id = ID_ITEMS,
     .grow = 1,
     .state = offsetof(tiles_view, tiles),
     .buffer = offsetof(tiles_view, rename),
     .capacity = sizeof(((tiles_view*)0)->rename),
     .extra = offsetof(tiles_view, undo),
     .extra_capacity = sizeof(((tiles_view*)0)->undo),
     .flags = UI_DROP},
};

static void tiles_view_init(tiles_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = tiles_def;
	v->view.count = (uint32_t)(sizeof tiles_def / sizeof tiles_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("items");
}

typedef struct list_view
{
	ui_view view;
	ui_list_state list;
	char rename[64];
	char undo[256];
} list_view;

static const ui_def list_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_LIST,
     .id = ID_ITEMS,
     .grow = 1,
     .state = offsetof(list_view, list),
     .buffer = offsetof(list_view, rename),
     .capacity = sizeof(((list_view*)0)->rename),
     .extra = offsetof(list_view, undo),
     .extra_capacity = sizeof(((list_view*)0)->undo)},
};

static void list_view_init(list_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = list_def;
	v->view.count = (uint32_t)(sizeof list_def / sizeof list_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("list");
}

typedef struct table_view
{
	ui_view view;
	ui_table_state table;
} table_view;

static const ui_def table_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_TABLE, .id = ID_ITEMS, .grow = 1, .state = offsetof(table_view, table)},
};

typedef struct tree_view
{
	ui_view view;
	ui_list_state tree;
} tree_view;

static const ui_def tree_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_LIST, .id = ID_ITEMS, .style = UI_LIST_TREE, .grow = 1, .state = offsetof(tree_view, tree)},
};

typedef struct props_view
{
	ui_view view;
	ui_properties_state props;
} props_view;

static const ui_def props_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_PROPERTIES, .id = ID_ITEMS, .grow = 1, .state = offsetof(props_view, props)},
};

/* A view's definition: its rows, and how many. */
typedef struct def_list
{
	const ui_def* p;
	size_t len;
} def_list;

/* A view's header made for a definition. */
static void view_init(ui_view* view, def_list defs, uint32_t size, const char* name)
{
	LD_CHECK(defs.len <= UINT32_MAX);
	view->def = defs.p;
	view->count = (uint32_t)defs.len;
	view->size = size;
	view->name = dd_string_cstr(name);
}

/* ---- Input and geometry --------------------------------------------------------------------------------------- */

static ld_size window_size(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static ld_pointf point(float x, float y)
{
	ld_pointf p;
	p.x = x;
	p.y = y;
	return p;
}

static ui_input pointer(uint16_t kind, ld_pointf at, uint16_t button, uint16_t clicks, uint16_t mods)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.button = button;
	in.clicks = clicks;
	in.mods = mods;
	in.at = at;
	return in;
}

/* A click with modifiers held. */
static void click_with(ui_test_window* tw, ld_pointf at, uint16_t mods)
{
	ui_input in = pointer((uint16_t)UI_IN_POINTER_MOVE, at, (uint16_t)UI_POINTER_LEFT, 1, mods);
	(void)ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_DOWN;
	(void)ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_UP;
	(void)ui_test_input(tw, &in);
}

static ui_metrics metrics(void)
{
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	return theme.metrics;
}

/* The centre of a tile's picture, in the window's pixels at scale 1, for a binding with no sections. */
static ld_pointf tile_centre(const tiles_view* v, uint32_t position)
{
	const ui_metrics m = metrics();
	const float gap = (float)m.tile_gap;
	const uint32_t columns = v->tiles.columns != 0 ? v->tiles.columns : 1;
	const float x = v->tiles.control.bounds.x + gap + (float)(position % columns) * (v->tiles.tile.width + gap);
	const float y = v->tiles.control.bounds.y + gap + (float)(position / columns) * (v->tiles.tile.height + gap) -
	                (float)v->tiles.items.scroll.offset.y;
	return point(x + v->tiles.tile.width * 0.5f, y + v->tiles.tile.height * 0.25f);
}

/* The centre of row row of rows the theme's height, top dips below the control's top. */
static ld_pointf row_centre(ld_rectf bounds, float top, uint32_t row, float scroll)
{
	const ui_metrics m = metrics();
	return point(bounds.x + 40.0f, bounds.y + top + ((float)row + 0.5f) * (float)m.row - scroll);
}

/* The IME is on at a caret - a pixel or two wide - in the row about centre, at scale 1. */
static void expect_ime_in_row(dd_test* t, const ui_test_fixture* fx, ld_pointf centre)
{
	const float half = (float)metrics().row * 0.5f;
	const ld_rect ime = fx->host.ime;
	DD_EXPECT(t, fx->host.ime_on);
	DD_EXPECT(t, ime.right - ime.left <= 2);
	DD_EXPECT(t, (float)ime.top >= centre.y - half - 1.0f && (float)ime.bottom <= centre.y + half + 1.0f);
}

/* An answer to the picture queries that counts them, answering pending. */
typedef struct picture_count
{
	uint32_t asked;
	uint64_t last;
} picture_count;

static uint32_t count_pictures(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	picture_count* pc = (picture_count*)ctx;
	(void)view;
	if (e->type != UI_Q_PICTURE)
	{
		return UI_DEFAULT;
	}
	pc->asked += 1;
	pc->last = e->item;
	ui_reply_pending(reply);
	return UI_ANSWERED;
}

/* Lets nothing land. */
static uint32_t refuse_drops(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)view;
	if (e->type != UI_Q_DROP)
	{
		return UI_DEFAULT;
	}
	ui_reply_effect(reply, UI_EFFECT_NONE);
	return UI_ANSWERED;
}

static uint32_t refuse_drop_on_release(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)view;
	if (e->type == UI_Q_DROP)
	{
		ui_reply_effect(reply, (e->in.drop.mods & UI_MOD_SHIFT) != 0 ? UI_EFFECT_MOVE : UI_EFFECT_COPY);
		return UI_ANSWERED;
	}
	if (e->type == UI_EV_DROP)
	{
		ui_reply_effect(reply, UI_EFFECT_NONE);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static ui_action action_of(const ui_view* view, uint32_t kind, uint64_t key)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = (uint32_t)UI_VIA_TEST;
	a.view = view->index;
	a.id = ID_ITEMS;
	a.key = key;
	return a;
}

/* The selection's focus a UI_EV_SELECT carried, as the recorder kept the first bytes of its in. */
static uint64_t heard_focus(const ui_test_heard* h)
{
	ui_selection s;
	memset(&s, 0, sizeof s);
	memcpy(&s, &h->value, sizeof h->value);
	return s.focus;
}

/* The first position and the count a UI_EV_RANGE carried, as the recorder kept them. */
static ui_range heard_range(const ui_test_heard* h)
{
	ui_range r;
	memset(&r, 0, sizeof r);
	memcpy(&r, &h->value, sizeof h->value);
	return r;
}

static bool contains(dd_string text, const char* part)
{
	const size_t n = strlen(part);
	size_t i;
	for (i = 0; n <= text.len && i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, part, n) == 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- The engine ----------------------------------------------------------------------------------------------- */

/* What a binding must be: a key, fields inside the stride, an order inside the records, sections that cover the
   order, templates whose rows check; a refusal and unbinding let go of everything. */
static void bind_checks(dd_test* t)
{
	static const ui_field keyless[] = {
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(test_item, state)},
	};
	static const ui_field beyond[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = sizeof(test_item), .size = 24},
	};
	static const ui_def bad_rows[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_LABEL, .field = 9},
	};
	static const ui_template bad_template = {bad_rows, 2, 0, 0};
	static const uint32_t bad_order[] = {0, 1, 8};
	ui_section gappy[2];
	test_item_slice items = make_items(t, 8);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tiles_view v;
	ui_binding b;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	memset(gappy, 0, sizeof gappy);
	gappy[0].first = 0;
	gappy[0].count = 3;
	gappy[1].first = 4;
	gappy[1].count = 4;
	tiles_view_init(&v);
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	/* A refusal lets go of the records bound before: the application may have freed them to rebuild. */
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	DD_EXPECT(t, v.tiles.items.binding.records != NULL);
	b = bind_items(items, no_order);
	b.fields = keyless;
	b.field_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, v.tiles.items.binding.records == NULL);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	b = bind_items(items, no_order);
	b.templates = &bad_template;
	b.template_count = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, v.tiles.items.binding.records == NULL);
	b = bind_items(items, no_order);
	b.fields = keyless;
	b.field_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	b = bind_items(items, no_order);
	b.fields = beyond;
	b.field_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_bind(&v.view, ID_ITEMS, bind_items(items, dd_view_u32_make(bad_order, 3))));
	b = bind_items(items, no_order);
	b.sections = gappy;
	b.section_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	b = bind_items(items, no_order);
	b.templates = &bad_template;
	b.template_count = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, v.tiles.items.binding.records == NULL);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_bind(&v.view, 99, bind_items(items, no_order)));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	DD_EXPECT_EQ_U64(t, 8, v.tiles.items.binding.count);
	items.p[3].state = UI_ITEM_SELECTED | UI_ITEM_DROP;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.selected);
	DD_EXPECT_EQ_U64(t, UI_ITEM_SELECTED, items.p[3].state);
	ui_unbind(&v.view, ID_ITEMS);
	DD_EXPECT(t, v.tiles.items.binding.records == NULL);
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.selected);
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.focus);
	(void)ui_test_frame(&fx->window);
	ui_test_end(fx);
	free_items(t, items);
}

/* A rebuild frees the records before it binds again: binding the new, unbinding, and ending a band in progress read
   nothing of what each kind held once its tag has died; a binding whose tag has died is refused, leaving none. */
static void bind_over_freed_records(dd_test* t)
{
	test_item_slice first = make_items(t, 8);
	test_item_slice second = make_items(t, 5);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tiles_view tiles;
	list_view list;
	table_view table;
	tree_view tree;
	ui_view* views[4];
	ui_items* items[4];
	uint32_t generation = 1;
	uint32_t i;
	ui_binding b;
	if (fx == NULL || first.p == NULL || second.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, first);
		free_items(t, second);
		return;
	}
	tiles_view_init(&tiles);
	list_view_init(&list);
	memset(&table, 0, sizeof table);
	view_init(&table.view, (def_list){table_def, 2}, (uint32_t)sizeof table, "table");
	memset(&tree, 0, sizeof tree);
	view_init(&tree.view, (def_list){tree_def, 2}, (uint32_t)sizeof tree, "tree");
	views[0] = &tiles.view;
	items[0] = &tiles.tiles.items;
	views[1] = &list.view;
	items[1] = &list.list.items;
	views[2] = &table.view;
	items[2] = &table.table.items;
	views[3] = &tree.view;
	items[3] = &tree.tree.items;
	for (i = 0; i < 4; ++i)
	{
		DD_EXPECT_OK(t, ui_test_show(fx, views[i]));
		b = bind_items(first, no_order);
		b.tags[0] = (ui_binding_tag){&generation, generation};
		DD_EXPECT_OK(t, ui_bind(views[i], ID_ITEMS, b));
		(void)ui_test_frame(&fx->window);
		generation += 1;
		b = bind_items(second, no_order);
		b.tags[0] = (ui_binding_tag){&generation, generation};
		DD_EXPECT_OK(t, ui_bind(views[i], ID_ITEMS, b));
		DD_EXPECT_EQ_U64(t, 5, items[i]->binding.count);
		(void)ui_test_frame(&fx->window);
		generation += 1;
		ui_unbind(views[i], ID_ITEMS);
		DD_EXPECT(t, items[i]->binding.records == NULL);
		(void)ui_test_frame(&fx->window);
		b.tags[0].value = generation - 1;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(views[i], ID_ITEMS, b));
		DD_EXPECT(t, items[i]->binding.records == NULL);
	}
	/* A Ctrl band holds each record's selection in its transient bit, and ending it clears them: not in records that
	   died under it. */
	DD_EXPECT_OK(t, ui_test_show(fx, &tiles.view));
	ui_test_activate(&fx->window, true);
	b = bind_items(first, no_order);
	b.tags[0] = (ui_binding_tag){&generation, generation};
	DD_EXPECT_OK(t, ui_bind(&tiles.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	{
		const ld_pointf from = point(tiles.tiles.control.bounds.x + 2.0f, tiles.tiles.control.bounds.y + 2.0f);
		const ld_pointf to = tile_centre(&tiles, 1);
		ui_input in = pointer((uint16_t)UI_IN_POINTER_MOVE, from, (uint16_t)UI_POINTER_LEFT, 1, (uint16_t)UI_MOD_CTRL);
		(void)ui_test_input(&fx->window, &in);
		in.kind = (uint16_t)UI_IN_POINTER_DOWN;
		(void)ui_test_input(&fx->window, &in);
		in.kind = (uint16_t)UI_IN_POINTER_MOVE;
		in.at = to;
		(void)ui_test_input(&fx->window, &in);
	}
	DD_EXPECT_EQ_U64(t, UI_DRAG_BAND, tiles.tiles.items.drag);
	generation += 1;
	b = bind_items(second, no_order);
	b.tags[0] = (ui_binding_tag){&generation, generation};
	DD_EXPECT_OK(t, ui_bind(&tiles.view, ID_ITEMS, b));
	DD_EXPECT_EQ_U64(t, UI_DRAG_NONE, tiles.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 5, tiles.tiles.items.binding.count);
	(void)ui_test_frame(&fx->window);
	ui_test_end(fx);
	free_items(t, first);
	free_items(t, second);
}

/* A hundred thousand records in tiles: laid out by arithmetic, and only what shows is drawn - the pictures asked for
   are a screenful's - at the top, at the end the keyboard goes to, and back up the wheel. */
static void tiles_hundred_thousand(dd_test* t)
{
	const uint32_t n = 100000;
	const ui_metrics m = metrics();
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	picture_count pc;
	const ui_test_heard* h;
	uint32_t first;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	memset(&pc, 0, sizeof pc);
	fx->heard.answer = count_pictures;
	fx->heard.answer_ctx = &pc;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tiles.columns >= 2);
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.first);
	DD_EXPECT(t, v.tiles.items.shown > 0 && v.tiles.items.shown < 200);
	DD_EXPECT(t, pc.asked > 0 && pc.asked < 400);
	h = ui_test_last(&fx->heard, UI_EV_RANGE);
	DD_EXPECT(t, h != NULL && h->id == (uint32_t)ID_ITEMS);
	if (h != NULL)
	{
		const ui_range r = heard_range(h);
		DD_EXPECT_EQ_U64(t, 0, r.first);
		DD_EXPECT_EQ_U64(t, v.tiles.items.shown, r.count);
	}
	if (v.tiles.columns != 0)
	{
		const uint32_t rows = n / v.tiles.columns + (n % v.tiles.columns != 0 ? 1u : 0u);
		const float pitch = v.tiles.tile.height + (float)m.tile_gap;
		DD_EXPECT_NEAR(t, (double)((float)rows * pitch + 2.0f * (float)m.tile_gap),
		               (double)v.tiles.items.scroll.content.height, 4.0);
	}
	click_with(&fx->window, tile_centre(&v, 0), 0);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, n, v.tiles.items.focus);
	DD_EXPECT(t, v.tiles.items.first > n - 200);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_RANGE) != NULL);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	DD_EXPECT(t, (items.p[n - 1].state & (UI_ITEM_SELECTED | UI_ITEM_FOCUSED)) == (UI_ITEM_SELECTED | UI_ITEM_FOCUSED));
	pc.asked = 0;
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, pc.asked > 0 && pc.asked < 400);
	DD_EXPECT(t, pc.last > (uint64_t)(n - 400));
	first = v.tiles.items.first;
	(void)ui_test_wheel(&fx->window, 400.0f, 300.0f, 0.0f, -3000.0f);
	DD_EXPECT(t, v.tiles.items.first < first);
	pc.asked = 0;
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, pc.asked > 0 && pc.asked < 400);
	fx->heard.answer = NULL;
	ui_test_end(fx);
	free_items(t, items);
}

/* The selection is in the records and its cursor and anchor are keys: a range survives the order sorted the other way,
   and a range taken after runs from the anchor in the new order. */
static void selection_through_sort(dd_test* t)
{
	enum
	{
		N = 10
	};
	uint32_t order[N];
	test_item_slice items = make_items(t, N);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	list_view v;
	const ui_test_heard* h;
	uint32_t i;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	for (i = 0; i < N; ++i)
	{
		order[i] = i;
	}
	list_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, dd_view_u32_make(order, N))));
	(void)ui_test_frame(&fx->window);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 2, 0.0f), 0);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 5, 0.0f), (uint16_t)UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 4, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 3, v.list.items.anchor);
	DD_EXPECT_EQ_U64(t, 6, v.list.items.focus);
	DD_EXPECT_EQ_U64(t, 4, count_selected(items));
	DD_EXPECT(t, (items.p[1].state & UI_ITEM_SELECTED) == 0 && (items.p[2].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT(t, (items.p[5].state & UI_ITEM_SELECTED) != 0 && (items.p[6].state & UI_ITEM_SELECTED) == 0);
	DD_EXPECT(t, (items.p[5].state & UI_ITEM_FOCUSED) != 0);
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	DD_EXPECT(t, h != NULL && heard_focus(h) == 6);
	for (i = 0; i < N; ++i)
	{
		order[i] = N - 1 - i;
	}
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, dd_view_u32_make(order, N))));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 4, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 3, v.list.items.anchor);
	DD_EXPECT_EQ_U64(t, 6, v.list.items.focus);
	DD_EXPECT_EQ_U64(t, 4, v.list.items.focus_at);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 0, 0.0f), (uint16_t)UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 8, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 10, v.list.items.focus);
	DD_EXPECT_EQ_U64(t, 3, v.list.items.anchor);
	DD_EXPECT(t, (items.p[1].state & UI_ITEM_SELECTED) == 0 && (items.p[9].state & UI_ITEM_SELECTED) != 0);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 3, 0.0f), (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 7, v.list.items.selected);
	DD_EXPECT(t, (items.p[6].state & UI_ITEM_SELECTED) == 0);
	DD_EXPECT_EQ_U64(t, 7, v.list.items.anchor);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 9, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 1, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	ui_test_end(fx);
	free_items(t, items);
}

/* Selected records a filter hides stay counted apart and are let go when a click takes one row; the application's own
   change to the selection is read back without the records being bound again. */
static void selection_hidden_by_filter(dd_test* t)
{
	enum
	{
		N = 8,
		SHOWN = 5
	};
	uint32_t order[SHOWN];
	test_item_slice items = make_items(t, N);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	list_view v;
	uint32_t i;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	for (i = 0; i < SHOWN; ++i)
	{
		order[i] = i;
	}
	list_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, dd_view_u32_make(order, SHOWN))));
	(void)ui_test_frame(&fx->window);
	items.p[1].state |= UI_ITEM_SELECTED;
	items.p[6].state |= UI_ITEM_SELECTED;
	ui_changed_selection(&v.view, ID_ITEMS);
	DD_EXPECT_EQ_U64(t, 1, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 1, v.list.items.hidden_selected);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 3, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 1, v.list.items.selected);
	DD_EXPECT_EQ_U64(t, 0, v.list.items.hidden_selected);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	DD_EXPECT(t, (items.p[3].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT(t, (items.p[6].state & UI_ITEM_SELECTED) == 0);
	ui_test_end(fx);
	free_items(t, items);
}

/* The keys across and down a grid, Shift extending, Ctrl moving the cursor alone and Ctrl+Space taking it, Home and
   End, select all, Enter opening, and type-ahead: a prefix, then one letter cycling. */
static void tiles_keyboard(dd_test* t)
{
	const uint32_t n = 30;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	uint32_t columns;
	const ui_test_heard* h;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	name_item(&items.p[7], "gamma");
	name_item(&items.p[12], "golf");
	name_item(&items.p[20], "alpha");
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	columns = v.tiles.columns;
	if (!DD_EXPECT(t, columns >= 3))
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	click_with(&fx->window, tile_centre(&v, 0), 0);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 2 + columns, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.selected);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, (uint16_t)UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 3 + columns, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 2 + columns, v.tiles.items.anchor);
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.selected);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_DOWN, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 3 + 2 * columns, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.selected);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_SPACE, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 3, v.tiles.items.selected);
	DD_EXPECT(t, (items.p[2 + 2 * columns].state & UI_ITEM_SELECTED) != 0);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_HOME, 0);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.selected);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, n, v.tiles.items.focus);
	(void)ui_test_chord(&fx->window, "ctrl+A");
	DD_EXPECT_EQ_U64(t, n, v.tiles.items.selected);
	DD_EXPECT_EQ_U64(t, n, count_selected(items));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ENTER, 0);
	h = ui_test_last(&fx->heard, UI_EV_OPEN);
	DD_EXPECT(t, h != NULL && h->item == n);
	(void)ui_test_type(&fx->window, "g");
	DD_EXPECT_EQ_U64(t, 8, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.selected);
	(void)ui_test_type(&fx->window, "o");
	DD_EXPECT_EQ_U64(t, 13, v.tiles.items.focus);
	ui_test_advance(&fx->window, 2.0);
	(void)ui_test_type(&fx->window, "g");
	(void)ui_test_type(&fx->window, "g");
	DD_EXPECT_EQ_U64(t, 13, v.tiles.items.focus);
	ui_test_advance(&fx->window, 2.0);
	(void)ui_test_type(&fx->window, "A");
	DD_EXPECT_EQ_U64(t, 21, v.tiles.items.focus);
	ui_test_end(fx);
	free_items(t, items);
}

/* A band dragged from the room between tiles selects what it covers; with Ctrl it turns what it covers over, and lets
   go of every transient bit. */
static void tiles_band(dd_test* t)
{
	const uint32_t n = 20;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	uint32_t columns;
	uint32_t i;
	bool held = false;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	columns = v.tiles.columns;
	if (!DD_EXPECT(t, columns >= 4))
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	(void)ui_test_drag(&fx->window, point(v.tiles.control.bounds.x + 2.0f, v.tiles.control.bounds.y + 2.0f),
	                   tile_centre(&v, columns + 2), 6);
	DD_EXPECT_EQ_U64(t, 6, v.tiles.items.selected);
	DD_EXPECT(t, (items.p[0].state & UI_ITEM_SELECTED) != 0 && (items.p[2].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT(t, (items.p[columns + 2].state & UI_ITEM_SELECTED) != 0 && (items.p[3].state & UI_ITEM_SELECTED) == 0);
	DD_EXPECT_EQ_U64(t, UI_DRAG_NONE, v.tiles.items.drag);
	{
		const ld_pointf from = point(v.tiles.control.bounds.x + 2.0f, tile_centre(&v, 0).y - 10.0f);
		const ld_pointf to = tile_centre(&v, 1);
		ui_input in = pointer((uint16_t)UI_IN_POINTER_MOVE, from, (uint16_t)UI_POINTER_LEFT, 1, (uint16_t)UI_MOD_CTRL);
		(void)ui_test_input(&fx->window, &in);
		in.kind = (uint16_t)UI_IN_POINTER_DOWN;
		(void)ui_test_input(&fx->window, &in);
		for (i = 1; i <= 4; ++i)
		{
			in.kind = (uint16_t)UI_IN_POINTER_MOVE;
			in.at = point(from.x + (to.x - from.x) * (float)i / 4.0f, from.y + (to.y - from.y) * (float)i / 4.0f);
			(void)ui_test_input(&fx->window, &in);
		}
		in.kind = (uint16_t)UI_IN_POINTER_UP;
		(void)ui_test_input(&fx->window, &in);
	}
	DD_EXPECT_EQ_U64(t, 4, v.tiles.items.selected);
	DD_EXPECT(t, (items.p[0].state & UI_ITEM_SELECTED) == 0 && (items.p[1].state & UI_ITEM_SELECTED) == 0);
	DD_EXPECT(t, (items.p[2].state & UI_ITEM_SELECTED) != 0);
	for (i = 0; i < n; ++i)
	{
		held = held || (items.p[i].state & UI_ITEM_TRANSIENT) != 0;
	}
	DD_EXPECT(t, !held);
	ui_test_end(fx);
	free_items(t, items);
}

static uint32_t gallery_drag(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)view;
	if (e->type == UI_Q_DRAG)
	{
		for (uint32_t i = 0; i < e->in.selection.count; ++i)
		{
			if (ui_reply_path(reply, dd_string_cstr("selected tile")) != DD_OK)
			{
				return UI_DEFAULT;
			}
		}
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static void tiles_gallery_selection(dd_test* t)
{
	test_item_slice items = make_items(t, 80);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	v.tiles.gallery_selection = true;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	const uint32_t columns = v.tiles.columns;
	if (!DD_EXPECT(t, columns >= 4 && columns + 3 < 20))
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}

	click_with(&fx->window, tile_centre(&v, 0), 0);
	click_with(&fx->window, tile_centre(&v, 3), 0);
	click_with(&fx->window, tile_centre(&v, 3), UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 0, count_selected(items));
	DD_EXPECT_EQ_U64(t, 4, v.tiles.items.anchor);
	click_with(&fx->window, tile_centre(&v, 1), UI_MOD_SHIFT);
	click_with(&fx->window, tile_centre(&v, 2), UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT_EQ_U64(t, 4, v.tiles.items.anchor);
	DD_EXPECT(t, (items.p[1].state & UI_ITEM_SELECTED) == 0);
	click_with(&fx->window, tile_centre(&v, columns + 2), UI_MOD_CTRL | UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, columns + 1, count_selected(items));

	const ld_pointf blank = point(v.tiles.control.bounds.x + 2.0f, v.tiles.control.bounds.y + 2.0f);
	const uint64_t anchor = v.tiles.items.anchor;
	const uint64_t focus = v.tiles.items.focus;
	ui_test_recorder_clear(&fx->heard);
	click_with(&fx->window, blank, 0);
	DD_EXPECT_EQ_U64(t, columns + 1, count_selected(items));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, columns + 1, count_selected(items));
	(void)ui_test_drag(&fx->window, blank, point(blank.x + 12.0f, blank.y), 3);
	DD_EXPECT_EQ_U64(t, columns + 1, count_selected(items));
	DD_EXPECT_EQ_U64(t, anchor, v.tiles.items.anchor);
	DD_EXPECT_EQ_U64(t, focus, v.tiles.items.focus);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_SELECT) == NULL);

	click_with(&fx->window, tile_centre(&v, 2), 0);
	const ld_pointf second = tile_centre(&v, 1);
	ui_input in = pointer(UI_IN_POINTER_DOWN, second, UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	in = pointer(UI_IN_POINTER_MOVE, point(second.x + 4.0f, second.y), UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_DRAG_PENDING, v.tiles.items.drag);
	in.at.x += 1.0f;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_DRAG_BAND, v.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	DD_EXPECT(t, (items.p[1].state & UI_ITEM_SELECTED) != 0);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	DD_EXPECT(t, (items.p[2].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT_EQ_U64(t, 3, v.tiles.items.anchor);

	(void)ui_test_drag(&fx->window, blank, tile_centre(&v, 1), 5);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.anchor);

	v.tiles.control.flags |= UI_DRAG;
	fx->heard.answer = gallery_drag;
	const ld_pointf first = tile_centre(&v, 0);
	in = pointer(UI_IN_POINTER_DOWN, first, UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	in = pointer(UI_IN_POINTER_MOVE, point(first.x + 5.0f, first.y), UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 1, fx->host.drags);
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));

	click_with(&fx->window, first, 0);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	in = pointer(UI_IN_POINTER_DOWN, first, UI_POINTER_LEFT, 1, UI_MOD_CTRL);
	(void)ui_test_input(&fx->window, &in);
	in = pointer(UI_IN_POINTER_MOVE, point(first.x + 5.0f, first.y), UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_DRAG_BAND, v.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 0, count_selected(items));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));

	const ld_pointf check = point(second.x - v.tiles.tile.width * 0.5f + 8.0f,
	                              second.y - v.tiles.tile.height * 0.25f + 8.0f);
	in = pointer(UI_IN_POINTER_DOWN, check, UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_DRAG_PENDING, v.tiles.items.drag);
	DD_EXPECT(t, (items.p[0].state & UI_ITEM_SELECTED) != 0);
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	DD_EXPECT(t, (items.p[1].state & UI_ITEM_SELECTED) != 0);

	const ld_pointf third = tile_centre(&v, 2);
	const int32_t box_x = (int32_t)(third.x - v.tiles.tile.width * 0.5f + 8.0f);
	const int32_t box_y = (int32_t)check.y;
	(void)ui_test_frame(&fx->window);
	const uint32_t hidden = ui_test_pixel(&fx->window, 0, box_x, box_y);
	click_with(&fx->window, first, UI_MOD_CTRL);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, box_x, box_y) != hidden);

	in = pointer(UI_IN_POINTER_DOWN, check, UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, hidden, ui_test_pixel(&fx->window, 0, box_x, box_y));
	ui_test_recorder_clear(&fx->heard);
	in = pointer(UI_IN_POINTER_DOWN, check, UI_POINTER_LEFT, 2, 0);
	(void)ui_test_input(&fx->window, &in);
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_OPEN) == NULL);

	click_with(&fx->window, second, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.anchor);
	v.tiles.selection_pin = 1;
	v.tiles.selection_pin_icon = 'P';
	const ld_pointf badge = point(first.x + v.tiles.tile.width * 0.5f - 8.0f,
	                              first.y - v.tiles.tile.height * 0.25f + 8.0f);
	ui_test_recorder_clear(&fx->heard);
	click_with(&fx->window, badge, 0);
	const ui_test_heard* pin = ui_test_last(&fx->heard, UI_EV_PRESS);
	DD_EXPECT(t, pin != NULL && pin->item == 1);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));

	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_OPEN) == NULL && ui_test_last(&fx->heard, UI_EV_SELECT) == NULL);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, UI_MOD_CTRL);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_SELECT) != NULL);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));

	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_META);
	DD_EXPECT_EQ_U64(t, 3, v.tiles.items.focus);
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.anchor);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));

	in = pointer(UI_IN_POINTER_DOWN, third, UI_POINTER_LEFT, 1, UI_MOD_SHIFT);
	(void)ui_test_input(&fx->window, &in);
	in = pointer(UI_IN_POINTER_MOVE, point(third.x + 5.0f, third.y), UI_POINTER_LEFT, 1, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT(t, (items.p[0].state & UI_ITEM_SELECTED) != 0 && (items.p[2].state & UI_ITEM_SELECTED) != 0);
	const ld_pointf origin = v.tiles.items.drag_from;
	in.at.y = v.tiles.control.bounds.y + v.tiles.control.bounds.height - 4.0f;
	(void)ui_test_input(&fx->window, &in);
	const double offset = v.tiles.items.scroll.offset.y;
	const float previous_end = v.tiles.items.drag_to.y;
	ui_test_advance(&fx->window, 0.032);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tiles.items.scroll.offset.y > offset);
	DD_EXPECT_NEAR(t, (double)origin.y, (double)v.tiles.items.drag_from.y, 0.01);
	DD_EXPECT_NEAR(t, v.tiles.items.scroll.offset.y - offset, (double)(v.tiles.items.drag_to.y - previous_end), 0.01);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 1, count_selected(items));
	ui_test_end(fx);
	free_items(t, items);
}

/* Another button in the middle of a band neither replaces it nor loses its answer: any release ends the capture, so the
   band ends there with what it selected; and a press not yet a drag is given up. */
static void tiles_band_second_button(dd_test* t)
{
	test_item_slice items = make_items(t, 80);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	v.tiles.gallery_selection = true;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);

	const ld_pointf from = tile_centre(&v, 0);
	const ld_pointf to = tile_centre(&v, 1);
	(void)ui_test_move(&fx->window, from.x, from.y);
	(void)ui_test_down(&fx->window, from.x, from.y, UI_POINTER_LEFT, 1);
	(void)ui_test_move(&fx->window, to.x, to.y);
	DD_EXPECT_EQ_U64(t, UI_DRAG_BAND, v.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_down(&fx->window, to.x, to.y, UI_POINTER_RIGHT, 1);
	DD_EXPECT_EQ_U64(t, UI_DRAG_BAND, v.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	(void)ui_test_up(&fx->window, to.x, to.y, UI_POINTER_RIGHT);
	(void)ui_test_up(&fx->window, to.x, to.y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_DRAG_NONE, v.tiles.items.drag);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_SELECT));

	(void)ui_test_down(&fx->window, from.x, from.y, UI_POINTER_LEFT, 1);
	DD_EXPECT_EQ_U64(t, UI_DRAG_PENDING, v.tiles.items.drag);
	(void)ui_test_up(&fx->window, from.x, from.y, UI_POINTER_MIDDLE);
	DD_EXPECT_EQ_U64(t, UI_DRAG_NONE, v.tiles.items.drag);
	(void)ui_test_up(&fx->window, from.x, from.y, UI_POINTER_LEFT);
	ui_test_end(fx);
	free_items(t, items);
}

/* A band held at the edge scrolls with no input at all, and the records it brings into view are asked for. */
static void tiles_band_scroll_range(dd_test* t)
{
	test_item_slice items = make_items(t, 2000);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	v.tiles.gallery_selection = true;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);

	const ld_pointf from = tile_centre(&v, 0);
	(void)ui_test_move(&fx->window, from.x, from.y);
	(void)ui_test_down(&fx->window, from.x, from.y, UI_POINTER_LEFT, 1);
	(void)ui_test_move(&fx->window, from.x, v.tiles.control.bounds.y + v.tiles.control.bounds.height - 1.0f);
	(void)ui_test_frame(&fx->window);
	ui_range range = {0};
	for (int i = 0; i < 120; ++i)
	{
		ui_test_recorder_clear(&fx->heard); /* it keeps the first events only, and each picture asked for is one */
		ui_test_advance(&fx->window, 0.032);
		(void)ui_test_frame(&fx->window);
		const ui_test_heard* asked = ui_test_last(&fx->heard, UI_EV_RANGE);
		if (asked != NULL)
		{
			range = heard_range(asked);
		}
	}
	const double row = v.tiles.items.scroll.offset.y / (double)(v.tiles.tile.height + (float)metrics().tile_gap);
	DD_EXPECT(t, v.tiles.items.scroll.offset.y > (double)v.tiles.control.bounds.height);
	DD_EXPECT_NEAR(t, floor(row) * (double)v.tiles.columns, (double)range.first, (double)v.tiles.columns);
	DD_EXPECT(t, range.count != 0);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	ui_test_end(fx);
	free_items(t, items);
}

/* Text longer than the letters kept, with nothing typed before it, looks for nothing: the selection stays. */
static void list_type_ahead_too_long(dd_test* t)
{
	test_item_slice items = make_items(t, 5);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	list_view v;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	list_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 1, 0.0f), 0);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 3, 0.0f), UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 4, v.list.items.focus);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_type(&fx->window, "item 00003 and more than thirty-two letters");
	DD_EXPECT_EQ_U64(t, 4, v.list.items.focus);
	DD_EXPECT_EQ_U64(t, 2, count_selected(items));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_SELECT));
	ui_test_end(fx);
	free_items(t, items);
}

/* Any one allocation refused while a tree first lays out leaves a tree that still shows its rows, and what was
   allocated beside it is freed by its size: the tally fails a wrong one. */
static void tree_layout_refused(dd_test* t)
{
	dd_tally* tally = (dd_tally*)t->alloc->ctx;
	for (uint64_t nth = 1; nth <= 24; ++nth)
	{
		test_item_slice items = make_items(t, 600);
		ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
		tree_view v;
		if (fx == NULL || items.p == NULL)
		{
			ui_test_end(fx);
			free_items(t, items);
			return;
		}
		memset(&v, 0, sizeof v);
		view_init(&v.view, (def_list){tree_def, sizeof tree_def / sizeof tree_def[0]}, (uint32_t)sizeof v, "tree");
		(void)ui_test_show(fx, &v.view);
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
		dd_tally_refuse_nth(tally, nth);
		(void)ui_test_frame(&fx->window);
		dd_tally_refuse_nth(tally, 0);
		ui_update(&v.view, ID_ITEMS);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, v.tree.items.scroll.content.height > 600.0 * 8.0);
		ui_test_end(fx);
		free_items(t, items);
	}
}

/* F2 renames the cursor's record in place, its name before the extension selected; Enter commits what was typed,
   Escape gives it up; and a slow second click on the title of the record selected alone renames it once a double
   click's time has passed. */
static void list_rename(dd_test* t)
{
	const uint32_t n = 5;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	list_view v;
	const ui_test_heard* h;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	name_item(&items.p[1], "photo.jpg");
	list_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 1, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 2, v.list.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 1), 0);
	DD_EXPECT_EQ_U64(t, 2, v.list.items.renaming);
	DD_EXPECT_STR(t, "photo.jpg", dd_string_cstr(v.rename));
	DD_EXPECT_EQ_U64(t, 0, v.list.items.rename.anchor);
	DD_EXPECT_EQ_U64(t, 5, v.list.items.rename.caret);
	expect_ime_in_row(t, fx, row_centre(v.list.control.bounds, 0.0f, 1, 0.0f));
	(void)ui_test_frame(&fx->window);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_type(&fx->window, "new");
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ENTER, 0);
	h = ui_test_last(&fx->heard, UI_EV_RENAME);
	DD_EXPECT(t, h != NULL && h->item == 2);
	if (h != NULL)
	{
		DD_EXPECT_STR(t, "new.jpg", h->text);
	}
	DD_EXPECT_EQ_U64(t, 0, v.list.items.renaming);
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 1), 0);
	DD_EXPECT_EQ_U64(t, 2, v.list.items.renaming);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ESCAPE, 0);
	h = ui_test_last(&fx->heard, UI_EV_CANCEL);
	DD_EXPECT(t, h != NULL && h->item == 2);
	DD_EXPECT_EQ_U64(t, 0, v.list.items.renaming);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_RENAME));
	ui_test_advance(&fx->window, 1.0);
	click_with(&fx->window, row_centre(v.list.control.bounds, 0.0f, 1, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 0, v.list.items.renaming);
	fx->host.ime_on = false;
	ui_test_advance(&fx->window, 0.7);
	DD_EXPECT_EQ_U64(t, 2, v.list.items.renaming);
	{
		const ld_pointf away = row_centre(v.list.control.bounds, 0.0f, 3, 0.0f);
		(void)ui_test_move(&fx->window, away.x, away.y);
	}
	expect_ime_in_row(t, fx, row_centre(v.list.control.bounds, 0.0f, 1, 0.0f));
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ESCAPE, 0);
	ui_test_end(fx);
	free_items(t, items);
}

/* A drag from outside over the tiles marks the record under it as what it would land on, asking the view, and tells
   the platform what the view lets it do; what the view refuses marks nothing and does not land; the drop tells the
   view which record it fell on, and leaves no mark. */
static void tiles_drop(dd_test* t)
{
	const uint32_t n = 6;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	ui_input in;
	const ui_test_heard* h;
	uint32_t i;
	bool marked = false;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	ui_test_recorder_clear(&fx->heard);
	in = pointer((uint16_t)UI_IN_DRAG_ENTER, tile_centre(&v, 2), 0, 0, 0);
	in.text = dd_string_cstr("dropped");
	(void)ui_test_input(&fx->window, &in);
	h = ui_test_last(&fx->heard, UI_Q_DROP);
	DD_EXPECT(t, h != NULL && h->item == 3);
	DD_EXPECT(t, (items.p[2].state & UI_ITEM_DROP) != 0);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, ui_window_drop_effect(fx->window.w));
	in.kind = (uint16_t)UI_IN_DRAG_OVER;
	in.at = tile_centre(&v, 4);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT(t, (items.p[2].state & UI_ITEM_DROP) == 0 && (items.p[4].state & UI_ITEM_DROP) != 0);
	DD_EXPECT_EQ_U64(t, 5, v.tiles.items.drop);
	fx->heard.answer = refuse_drops;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 0, ui_window_drop_effect(fx->window.w));
	DD_EXPECT(t, (items.p[4].state & UI_ITEM_DROP) == 0);
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.drop);
	in.kind = (uint16_t)UI_IN_DROP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_DROP) == NULL);
	fx->heard.answer = NULL;
	in.kind = (uint16_t)UI_IN_DRAG_ENTER;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 5, v.tiles.items.drop);
	in.kind = (uint16_t)UI_IN_DROP;
	(void)ui_test_input(&fx->window, &in);
	h = ui_test_last(&fx->heard, UI_EV_DROP);
	DD_EXPECT(t, h != NULL && h->item == 5);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, ui_window_drop_effect(fx->window.w));
	for (i = 0; i < n; ++i)
	{
		marked = marked || (items.p[i].state & UI_ITEM_DROP) != 0;
	}
	DD_EXPECT(t, !marked);
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.drop);

	fx->heard.answer = refuse_drop_on_release;
	in.effects = UI_EFFECT_MOVE;
	in.kind = UI_IN_DRAG_ENTER;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 0, ui_window_drop_effect(fx->window.w));
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.drop);
	in.kind = UI_IN_DRAG_OVER;
	in.mods = UI_MOD_SHIFT;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, UI_EFFECT_MOVE, ui_window_drop_effect(fx->window.w));
	DD_EXPECT_EQ_U64(t, 5, v.tiles.items.drop);
	in.kind = UI_IN_DROP;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 0, ui_window_drop_effect(fx->window.w));
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.drop);
	ui_test_end(fx);
	free_items(t, items);
}

/* ---- Tiles ---------------------------------------------------------------------------------------------------- */

/* Sections head their runs of tiles, a press on a heading asks the view to close its section, and the minimap is a
   compact guide at the right: half the theme's bar wide, the content at its true proportion, so a short list's map
   ends early and draws nothing below. */
static void tiles_sections_minimap(dd_test* t)
{
	const uint32_t n = 17;
	const ui_metrics m = metrics();
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	ui_section sections[3];
	const ui_snapshot* s;
	tiles_view v;
	ui_binding b;
	const ui_test_heard* h;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	memset(sections, 0, sizeof sections);
	sections[0].first = 0;
	sections[0].count = 5;
	sections[0].title = dd_string_cstr("First");
	sections[0].key = 101;
	sections[1].first = 5;
	sections[1].count = 0;
	sections[1].title = dd_string_cstr("Empty");
	sections[1].key = 102;
	sections[2].first = 5;
	sections[2].count = 12;
	sections[2].title = dd_string_cstr("Third");
	sections[2].key = 103;
	tiles_view_init(&v);
	v.tiles.minimap = 1;
	(void)ui_test_show(fx, &v.view);
	b = bind_items(items, no_order);
	b.sections = sections;
	b.section_count = 3;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* first = ui_test_node(s, UI_ROLE_SECTION, "First");
		DD_EXPECT(t, first != NULL && first->value == 5.0);
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_SECTION, "Third") != NULL);
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_click(&fx->window, v.tiles.control.bounds.x + 100.0f,
	                    v.tiles.control.bounds.y + (float)m.tile_gap + (float)m.section * 0.5f);
	h = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
	DD_EXPECT(t, h != NULL && h->item == 101);
	{
		const float map_width = (float)(m.minimap / 2);
		const float content = (float)v.tiles.items.scroll.content.height;
		const float across = (float)v.tiles.items.scroll.content.width;
		const float map_height = across > 0.0f ? content * map_width / across : 0.0f;
		const int32_t right = (int32_t)(v.tiles.control.bounds.x + v.tiles.control.bounds.width);
		const int32_t left = right - (int32_t)map_width;
		const int32_t bottom = (int32_t)(v.tiles.control.bounds.y + v.tiles.control.bounds.height);
		const uint32_t ground = ui_test_pixel(&fx->window, 0, right - 2, bottom - 2);
		uint32_t drawn = 0;
		uint32_t stray = 0;
		int32_t x;
		int32_t y;
		DD_EXPECT_NEAR(t, (double)(v.tiles.control.bounds.width - map_width), (double)across, 0.5);
		DD_EXPECT(t, map_height > 8.0f && map_height < v.tiles.control.bounds.height * 0.5f);
		for (y = 1; y < (int32_t)map_height - 1; ++y)
		{
			for (x = left + 1; x < right - 1; ++x)
			{
				drawn += ui_test_pixel(&fx->window, 0, x, y) != ground ? 1u : 0u;
			}
		}
		for (y = (int32_t)map_height + 3; y < bottom - 1; ++y)
		{
			for (x = left + 1; x < right - 1; ++x)
			{
				stray += ui_test_pixel(&fx->window, 0, x, y) != ground ? 1u : 0u;
			}
		}
		DD_EXPECT(t, drawn > 0);
		DD_EXPECT_EQ_U64(t, 0, stray);
	}
	ui_test_end(fx);
	free_items(t, items);
}

/* A tile's picture is asked of the view by key: pending, its ground shows; once the view calls ui_changed, the
   texture it answers is drawn in its place. */
static void tiles_pictures(dd_test* t)
{
	const uint32_t n = 4;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tiles_view v;
	draw_texture_ref red;
	ld_pointf at;
	uint32_t before;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	fx->heard.pending = true;
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_PICTURE) >= n);
	at = tile_centre(&v, 0);
	before = ui_test_pixel(&fx->window, 0, (int32_t)at.x, (int32_t)at.y);
	red = ui_test_texture(&fx->host, 40, 30, 0xFFFF0000u);
	fx->heard.pending = false;
	fx->heard.picture = red;
	fx->heard.picture_size = window_size(40, 30);
	ui_changed(&v.view, ID_ITEMS, 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, (int32_t)at.x, (int32_t)at.y));
	DD_EXPECT(t, before != 0xFFFF0000u);
	ui_test_end(fx);
	free_items(t, items);
}

/* ---- Rows ----------------------------------------------------------------------------------------------------- */

typedef struct tree_rec
{
	uint64_t key;
	uint32_t parent; /* its parent's index; UINT32_MAX for a root */
	uint8_t state;
	uint8_t opens; /* it has children, though they may not be bound yet */
	uint8_t pad[2];
	char name[16];
} tree_rec;

static const ui_field tree_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(tree_rec, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(tree_rec, name), .size = 16},
	{.use = UI_USE_PARENT, .type = UI_TYPE_U32, .at = offsetof(tree_rec, parent)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(tree_rec, state)},
	{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(tree_rec, opens)},
};

static void tree_set(tree_rec* r, uint64_t key, uint32_t parent, uint8_t opens, const char* name)
{
	memset(r, 0, sizeof *r);
	r->key = key;
	r->parent = parent;
	r->opens = opens;
	(void)snprintf(r->name, sizeof r->name, "%s", name);
}

/* A tree's records, and how many of them it binds. */
typedef struct tree_rec_slice
{
	tree_rec* p;
	size_t len;
} tree_rec_slice;

static ui_binding bind_tree(tree_rec_slice recs, uint32_t fields)
{
	ui_binding b;
	LD_CHECK(recs.len <= UINT32_MAX);
	memset(&b, 0, sizeof b);
	b.fields = tree_fields;
	b.field_count = fields;
	b.records = recs.p;
	b.count = (uint32_t)recs.len;
	b.stride = (uint32_t)sizeof(tree_rec);
	return b;
}

typedef struct tree_rail_view
{
	ui_view view;
	ui_box_state root;
	ui_switch_state pages;
	ui_list_state long_page;
	ui_list_state short_page;
} tree_rail_view;

static void tree_shares_the_slot_rail(dd_test* t)
{
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_LEFT, .split = {.initial = 180, .min = 64, .max = 300}}};
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(tree_rail_view, root)},
		{.kind = UI_SPACER, .height = 40},
		{.kind = UI_SWITCH, .children = 2, .id = ID_RAIL_PAGES, .grow = 1, .state = offsetof(tree_rail_view, pages)},
		{.kind = UI_LIST,
	     .id = ID_ITEMS,
	     .style = UI_LIST_TREE,
	     .flags = UI_SCROLL_SPLIT_RAIL,
	     .state = offsetof(tree_rail_view, long_page)},
		{.kind = UI_LIST,
	     .id = ID_ITEMS + 1,
	     .style = UI_LIST_TREE,
	     .flags = UI_SCROLL_SPLIT_RAIL,
	     .state = offsetof(tree_rail_view, short_page)},
	};
	tree_rec recs[40];
	tree_rail_view v = {0};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 400), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < sizeof recs / sizeof recs[0]; ++i)
	{
		tree_set(&recs[i], (uint64_t)i + 1, UINT32_MAX, 0, "Item");
	}
	const uint32_t fields = (uint32_t)(sizeof tree_fields / sizeof tree_fields[0]);
	view_init(&v.view, (def_list){defs, sizeof defs / sizeof defs[0]}, (uint32_t)sizeof v, "tree rail");
	ui_window_set_slots(fx->window.w, (ui_slot_list){slots, 1});
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 1, &v.view, ui_test_record, &fx->heard));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_tree((tree_rec_slice){recs, 40}, fields)));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS + 1, bind_tree((tree_rec_slice){recs, 1}, fields)));
	(void)ui_test_frame(&fx->window);
	const float x = 180.0f + (v.view.bounds.width - 180.0f) * 0.5f;
	DD_EXPECT(t, ui_test_drag(&fx->window, point(x, 100), point(x + 30, 100), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 210.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);
	DD_EXPECT(t, ui_test_click(&fx->window, x + 30, 380));
	DD_EXPECT(t, v.long_page.items.scroll.offset.y > 0.0);
	DD_EXPECT_NEAR(t, 210.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);

	v.pages.shown = 1;
	ui_update(&v.view, ID_RAIL_PAGES);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_drag(&fx->window, point(x + 30, 380), point(x + 50, 380), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 230.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);
	ui_test_end(fx);
}

/* Long metadata values expand in place and move the next leaf down. */
static void tree_value_expanding(dd_test* t)
{
	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_LIST,
	     .id = ID_ITEMS,
	     .style = UI_LIST_TREE,
	     .flags = UI_WRAP | UI_SCROLL_CONTENT,
	     .state = offsetof(tree_view, tree)},
	};
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(tree_rec, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(tree_rec, name), .size = 16},
		{.use = UI_USE_COLUMN, .type = UI_TYPE_CHARS, .at = offsetof(tree_rec, name), .size = 16},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(tree_rec, state)},
		{.use = UI_USE_DEPTH, .type = UI_TYPE_U32, .at = offsetof(tree_rec, parent)},
	};
	tree_rec recs[2];
	tree_set(&recs[0], 1, 0, 0, "one\ntwo\nthree");
	tree_set(&recs[1], 2, 0, 0, "next\n  ");
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(300, 480), 1.0f);
	if (fx == NULL) return;
	tree_view v = {0};
	view_init(&v.view, (def_list){defs, 2}, (uint32_t)sizeof v, "tree");
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	ui_binding b = bind_tree((tree_rec_slice){recs, 2}, 5);
	b.fields = fields;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	const float closed = v.tree.control.bounds.height;
	const ui_snapshot* snap = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, snap != NULL))
	{
		const ui_snapshot_node* leaf = ui_test_node(snap, UI_ROLE_TREE_ITEM, "next\n  ");
		DD_EXPECT(t, leaf != NULL && (leaf->state & UI_STATE_EXPANDABLE) == 0 && (leaf->actions & UI_CAN_EXPAND) == 0);
		dd_block_free(&snap->block, t->alloc);
	}
	click_with(&fx->window, row_centre(v.tree.control.bounds, 0.0f, 0, 0.0f), 0);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tree.control.bounds.height > closed);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tree.control.bounds.height == closed);
	ui_test_end(fx);
}

/* A tree shows what is open: Right opens and goes in, Left goes up and closes, the chevron opens, the view hears each,
   and a record whose children are not bound yet has them bound as it opens. */
static void tree_expanding(dd_test* t)
{
	static const ui_field stateless[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(tree_rec, key)},
		{.use = UI_USE_PARENT, .type = UI_TYPE_U32, .at = offsetof(tree_rec, parent)},
	};
	tree_rec recs[5];
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tree_view v;
	ui_action a;
	ui_binding b;
	const ui_test_heard* h;
	const uint32_t fields = (uint32_t)(sizeof tree_fields / sizeof tree_fields[0]);
	if (fx == NULL)
	{
		return;
	}
	tree_set(&recs[0], 1, UINT32_MAX, 1, "A");
	tree_set(&recs[1], 2, 0, 0, "A1");
	tree_set(&recs[2], 3, 0, 0, "A2");
	tree_set(&recs[3], 4, UINT32_MAX, 1, "B");
	tree_set(&recs[4], 5, 3, 0, "B1");
	memset(&v, 0, sizeof v);
	view_init(&v.view, (def_list){tree_def, 2}, (uint32_t)sizeof v, "tree");
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	b = bind_tree((tree_rec_slice){recs, 4}, fields);
	b.fields = stateless;
	b.field_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_tree((tree_rec_slice){recs, 4}, fields)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.tree.items.shown);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_LOADED) != 0 && (recs[3].state & UI_ITEM_LOADED) == 0);
	click_with(&fx->window, row_centre(v.tree.control.bounds, 0.0f, 0, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 1, v.tree.items.focus);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) != 0);
	h = ui_test_last(&fx->heard, UI_EV_EXPAND);
	DD_EXPECT(t, h != NULL && h->item == 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 4, v.tree.items.shown);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 2, v.tree.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 3, v.tree.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
	DD_EXPECT_EQ_U64(t, 1, v.tree.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) == 0);
	h = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
	DD_EXPECT(t, h != NULL && h->item == 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.tree.items.shown);
	{
		const ui_metrics m = metrics();
		const ld_pointf row = row_centre(v.tree.control.bounds, 0.0f, 1, 0.0f);
		const float chevron = v.tree.control.bounds.x + (float)m.pad_x * 0.5f + (float)m.icon * 0.5f;
		ui_test_recorder_clear(&fx->heard);
		(void)ui_test_click(&fx->window, chevron, row.y);
	}
	DD_EXPECT(t, (recs[3].state & UI_ITEM_EXPANDED) != 0);
	h = ui_test_last(&fx->heard, UI_EV_EXPAND);
	DD_EXPECT(t, h != NULL && h->item == 4);
	DD_EXPECT_EQ_U64(t, 1, v.tree.items.focus);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_tree((tree_rec_slice){recs, 5}, fields)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.tree.items.shown);
	DD_EXPECT(t, (recs[3].state & UI_ITEM_LOADED) != 0);
	a = action_of(&v.view, UI_DO_COLLAPSE, 4);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, (recs[3].state & UI_ITEM_EXPANDED) == 0);
	a = action_of(&v.view, UI_DO_EXPAND, 2);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

typedef struct file_rec
{
	uint64_t key;
	uint64_t bytes;
	int64_t modified;
	char name[24];
	int32_t trend;
	uint8_t state;
} file_rec;

static const ui_field file_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(file_rec, key)},
	{.use = UI_USE_TITLE,
     .type = UI_TYPE_CHARS,
     .at = offsetof(file_rec, name),
     .text = DD_STR("Name"),
     .flags = UI_FIELD_SORT,
     .size = 24},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_BYTES,
     .at = offsetof(file_rec, bytes),
     .text = DD_STR("Size"),
     .width = 90,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT | UI_FIELD_TREND},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_TIME,
     .at = offsetof(file_rec, modified),
     .text = DD_STR("Modified"),
     .width = 140,
     .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_U64,
     .at = offsetof(file_rec, key),
     .text = DD_STR("Id"),
     .flags = UI_FIELD_HIDDEN},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(file_rec, state)},
	{.use = UI_USE_TREND, .type = UI_TYPE_I32, .at = offsetof(file_rec, trend)},
};

static bool row_has_color(const ui_test_window* window, const ui_snapshot_node* row, const ui_snapshot_node* column,
                          uint32_t color)
{
	for (int32_t y = row->y; y < row->y + row->height; ++y)
	{
		for (int32_t x = column->x; x < column->x + column->width; ++x)
		{
			if (ui_test_pixel(window, 0, x, y) == color)
			{
				return true;
			}
		}
	}
	return false;
}

static void table_section_icons(dd_test* t)
{
	enum
	{
		SECTION_ICON = 0xE8B7
	};
	file_rec records[] = {{.key = 1, .name = "one"}, {.key = 2, .name = "two"}, {.key = 3, .name = "three"}};
	const ui_section sections[] = {
		{.count = 1, .title = DD_STR("A"), .icon = SECTION_ICON},
		{.first = 1, .count = 1, .title = DD_STR("B")},
		{.first = 2, .count = 1, .title = DD_STR("C"), .icon = SECTION_ICON, .key = 77},
	};
	const ui_binding binding = {
		.fields = file_fields,
		.field_count = sizeof file_fields / sizeof file_fields[0],
		.records = records,
		.count = sizeof records / sizeof records[0],
		.stride = sizeof records[0],
		.sections = sections,
		.section_count = sizeof sections / sizeof sections[0],
	};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 360), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	table_view v = {0};
	view_init(&v.view, (def_list){table_def, 2}, (uint32_t)sizeof v, "files");
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, binding));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	ld_point text_at[3] = {0};
	uint32_t icons = 0;
	ld_point icon_at = {0};
	for (size_t i = 0; i < fx->window.last.layer_count; ++i)
	{
		const ui_layer* layer = &fx->window.last.layers[i];
		if (layer->key != v.view.layer || layer->list == NULL)
		{
			continue;
		}
		const draw_cmd_view commands = draw_list_commands(layer->list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op != DRAW_OP_TEXT)
			{
				continue;
			}
			const draw_text_layout* text = draw_text_layouts_get(&layer->list->texts, cmd->p.text.layout);
			if (text != NULL && text->glyphs.len == 1)
			{
				const uint32_t glyph = text->glyphs.p[0].glyph;
				const ld_point at = cmd->p.text.origin;
				if (glyph >= 'A' && glyph <= 'C')
				{
					text_at[glyph - 'A'] = at;
				}
				else if (glyph == SECTION_ICON)
				{
					icons += 1;
					icon_at = at;
				}
			}
		}
	}
	DD_EXPECT_EQ_U64(t, 1, icons);
	DD_EXPECT(t, icon_at.x < text_at[0].x && icon_at.y < text_at[1].y);
	DD_EXPECT(t, text_at[1].x > 0 && text_at[1].x < text_at[0].x && text_at[0].x == text_at[2].x);
	(void)ui_test_click(&fx->window, (float)icon_at.x, (float)text_at[0].y + 1.0f);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_COLLAPSE) == NULL);
	(void)ui_test_click(&fx->window, (float)text_at[2].x, (float)text_at[2].y + 1.0f);
	const ui_test_heard* collapse = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
	DD_EXPECT(t, collapse != NULL && collapse->item == 77);
	ui_test_end(fx);
}

typedef struct action_rec
{
	uint64_t key;
	uint32_t icon;
	char action[4];
	char path[4];
} action_rec;

/* A table without a title draws a row's icon before its first column's text, and in no other column; a row without one
   keeps its text in line. */
static void table_first_column_icon(dd_test* t)
{
	enum
	{
		ROW_ICON = 0xE8B7
	};
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(action_rec, key)},
		{.use = UI_USE_COLUMN, .type = UI_TYPE_CHARS, .at = offsetof(action_rec, action), .size = 4, .width = 100},
		{.use = UI_USE_COLUMN, .type = UI_TYPE_CHARS, .at = offsetof(action_rec, path), .size = 4, .width = 100},
		{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(action_rec, icon)},
	};
	action_rec records[] = {{.key = 1, .icon = ROW_ICON, .action = "A", .path = "P"},
	                        {.key = 2, .action = "B", .path = "Q"}};
	const ui_binding binding = {.fields = fields,
	                            .field_count = sizeof fields / sizeof fields[0],
	                            .records = records,
	                            .count = 2,
	                            .stride = sizeof records[0]};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 360), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	table_view v = {0};
	view_init(&v.view, (def_list){table_def, 2}, (uint32_t)sizeof v, "actions");
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, binding));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	ld_point at['Q' + 1] = {0};
	ld_point icon_at = {0};
	uint32_t icons = 0;
	for (size_t i = 0; i < fx->window.last.layer_count; ++i)
	{
		const ui_layer* layer = &fx->window.last.layers[i];
		if (layer->key != v.view.layer || layer->list == NULL)
		{
			continue;
		}
		const draw_cmd_view commands = draw_list_commands(layer->list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			if (commands.p[j].op != DRAW_OP_TEXT)
			{
				continue;
			}
			const draw_text_layout* text = draw_text_layouts_get(&layer->list->texts, commands.p[j].p.text.layout);
			if (text == NULL || text->glyphs.len != 1)
			{
				continue;
			}
			const uint32_t glyph = text->glyphs.p[0].glyph;
			if (glyph == ROW_ICON)
			{
				icons += 1;
				icon_at = commands.p[j].p.text.origin;
			}
			else if (glyph <= 'Q')
			{
				at[glyph] = commands.p[j].p.text.origin;
			}
		}
	}
	DD_EXPECT_EQ_U64(t, 1, icons);
	DD_EXPECT(t, icon_at.x > 0 && icon_at.x < at['A'].x && at['A'].x < at['P'].x);
	DD_EXPECT(t, at['A'].x == at['B'].x && at['P'].x == at['Q'].x);
	DD_EXPECT(t, icon_at.y < at['B'].y);
	ui_test_end(fx);
}

/* A table's columns are its title and its column fields but the hidden one; a heading that sorts asks the view to
   sort, the same heading again the other way; a column's edge dragged sizes it; the rows read out their cells. */
static void table_columns(dd_test* t)
{
	file_rec recs[3];
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	table_view v;
	ui_binding b;
	ui_theme theme;
	const ui_snapshot* s;
	const ui_test_heard* h;
	ld_rectf size_heading;
	uint32_t i;
	if (fx == NULL)
	{
		return;
	}
	memset(recs, 0, sizeof recs);
	memset(&size_heading, 0, sizeof size_heading);
	ui_theme_defaults(true, &theme);
	theme.chart_up = 0xFF00FF00u;
	theme.chart_down = 0xFF0000FFu;
	ui_window_set_theme(fx->window.w, &theme);
	for (i = 0; i < 3; ++i)
	{
		recs[i].key = (uint64_t)i + 1;
		recs[i].bytes = (uint64_t)(i + 1) * 1000000u;
		recs[i].modified = 1700000000 + (int64_t)i * 86400;
		recs[i].trend = 1 - (int32_t)i;
		(void)snprintf(recs[i].name, sizeof recs[i].name, "file %" PRIu32 ".txt", i);
	}
	memset(&v, 0, sizeof v);
	view_init(&v.view, (def_list){table_def, 2}, (uint32_t)sizeof v, "files");
	(void)ui_test_show(fx, &v.view);
	memset(&b, 0, sizeof b);
	b.fields = file_fields;
	b.field_count = (uint32_t)(sizeof file_fields / sizeof file_fields[0]);
	b.records = recs;
	b.count = 3;
	b.stride = (uint32_t)sizeof(file_rec);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* size = ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Size");
		const ui_snapshot_node* name = ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Name");
		const ui_snapshot_node* up = ui_test_node(s, UI_ROLE_ROW, "file 0.txt");
		const ui_snapshot_node* row = ui_test_node(s, UI_ROLE_ROW, "file 1.txt");
		const ui_snapshot_node* down = ui_test_node(s, UI_ROLE_ROW, "file 2.txt");
		DD_EXPECT(t, name != NULL);
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Modified") != NULL);
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Id") == NULL);
		DD_EXPECT(t, size != NULL && row != NULL);
		if (DD_EXPECT(t, up != NULL && row != NULL && down != NULL && size != NULL && name != NULL))
		{
			DD_EXPECT(t, row_has_color(&fx->window, up, size, 0xFF00FF00u));
			DD_EXPECT(t, row_has_color(&fx->window, down, size, 0xFFFF0000u));
			DD_EXPECT(t, !row_has_color(&fx->window, row, size, 0xFF00FF00u));
			DD_EXPECT(t, !row_has_color(&fx->window, row, size, 0xFFFF0000u));
			DD_EXPECT(t, !row_has_color(&fx->window, up, name, 0xFF00FF00u));
		}
		if (size != NULL)
		{
			size_heading.x = (float)size->x;
			size_heading.y = (float)size->y;
			size_heading.width = (float)size->width;
			size_heading.height = (float)size->height;
			DD_EXPECT_NEAR(t, 90.0, (double)size->width, 1.0);
		}
		if (row != NULL)
		{
			DD_EXPECT(t, contains(ui_snapshot_string(s, row->text), "Size: "));
			DD_EXPECT_EQ_U64(t, 2, row->key);
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_click(&fx->window, size_heading.x + size_heading.width * 0.5f,
	                    size_heading.y + size_heading.height * 0.5f);
	h = ui_test_last(&fx->heard, UI_EV_SORT);
	DD_EXPECT(t, h != NULL);
	if (h != NULL)
	{
		ui_sort sort;
		memcpy(&sort, &h->value, sizeof sort);
		DD_EXPECT_EQ_U64(t, 2, sort.field);
		DD_EXPECT_EQ_U64(t, 0, sort.descending);
	}
	(void)ui_test_click(&fx->window, size_heading.x + size_heading.width * 0.5f,
	                    size_heading.y + size_heading.height * 0.5f);
	h = ui_test_last(&fx->heard, UI_EV_SORT);
	if (DD_EXPECT(t, h != NULL))
	{
		ui_sort sort;
		memcpy(&sort, &h->value, sizeof sort);
		DD_EXPECT_EQ_U64(t, 2, sort.field);
		DD_EXPECT_EQ_U64(t, 1, sort.descending);
	}
	DD_EXPECT_EQ_U64(t, offsetof(file_rec, bytes) + 1u, v.table.sorted_by);
	DD_EXPECT_EQ_U64(t, 1, v.table.descending);
	{
		const float edge = size_heading.x + size_heading.width;
		const float y = size_heading.y + size_heading.height * 0.5f;
		(void)ui_test_drag(&fx->window, point(edge - 1.0f, y), point(edge + 39.0f, y), 4);
	}
	{
		const ui_table_column* user = ui_table_column_of(&v.table, (uint32_t)offsetof(file_rec, bytes));
		if (DD_EXPECT(t, user != NULL))
		{
			DD_EXPECT_NEAR(t, 130.0, (double)user->width, 1.5);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, v.table.resizing);
	{
		/* Bound again with a column before Size, Size keeps the width the user gave it and the sort, by its field. */
		ui_field fields[sizeof file_fields / sizeof file_fields[0] + 1];
		const ui_field added = {.use = UI_USE_COLUMN,
		                        .type = UI_TYPE_I32,
		                        .at = offsetof(file_rec, trend),
		                        .text = DD_STR("Rating"),
		                        .width = 60};
		fields[0] = file_fields[0];
		fields[1] = file_fields[1];
		fields[2] = added;
		memcpy(&fields[3], &file_fields[2], sizeof file_fields - 2u * sizeof file_fields[0]);
		b.fields = fields;
		b.field_count = (uint32_t)(sizeof fields / sizeof fields[0]);
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		(void)ui_test_frame(&fx->window);
		s = ui_test_snapshot(&fx->window);
		if (DD_EXPECT(t, s != NULL))
		{
			const ui_snapshot_node* size = ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Size");
			const ui_snapshot_node* rating = ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Rating");
			if (DD_EXPECT(t, size != NULL && rating != NULL))
			{
				DD_EXPECT_NEAR(t, 130.0, (double)size->width, 1.5);
				DD_EXPECT_NEAR(t, 60.0, (double)rating->width, 1.5);
				DD_EXPECT(t, (size->state & UI_STATE_SELECTED) != 0);
				DD_EXPECT(t, (rating->state & UI_STATE_SELECTED) == 0);
			}
			dd_block_free(&s->block, t->alloc);
		}
		b.fields = file_fields;
		b.field_count = (uint32_t)(sizeof file_fields / sizeof file_fields[0]);
	}
	ui_test_end(fx);
}

/* A table's record with a depth: a row of a table's tree. */
typedef struct node_rec
{
	uint64_t key;
	uint64_t bytes;
	uint8_t depth;
	uint8_t state;
	uint8_t pad[6];
	char name[16];
} node_rec;

static const ui_field node_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(node_rec, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(node_rec, name), .text = DD_STR("Name"), .size = 16},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_BYTES,
     .at = offsetof(node_rec, bytes),
     .text = DD_STR("Size"),
     .width = 90,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_DEPTH, .type = UI_TYPE_U8, .at = offsetof(node_rec, depth)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(node_rec, state)},
};

static void node_set(node_rec* r, uint64_t key, uint8_t depth, const char* name)
{
	memset(r, 0, sizeof *r);
	r->key = key;
	r->bytes = key * 1000u;
	r->depth = depth;
	(void)snprintf(r->name, sizeof r->name, "%s", name);
}

/* A table whose records have depths is a tree's: what shows is what is open, Right opens and goes in, Left goes up and
   closes, the chevron in the first column opens, an agent opens and closes, the rows say whether they open, and a
   heading still sorts. */
static void table_tree(dd_test* t)
{
	const uint32_t fields = (uint32_t)(sizeof node_fields / sizeof node_fields[0]);
	const ui_metrics m = metrics();
	node_rec recs[5];
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	table_view v;
	ui_binding b;
	ui_action a;
	const ui_test_heard* h;
	const ui_snapshot* s;
	if (fx == NULL)
	{
		return;
	}
	node_set(&recs[0], 1, 0, "A");
	node_set(&recs[1], 2, 1, "A1");
	node_set(&recs[2], 3, 1, "A2");
	node_set(&recs[3], 4, 0, "B");
	node_set(&recs[4], 5, 1, "B1");
	memset(&v, 0, sizeof v);
	view_init(&v.view, (def_list){table_def, 2}, (uint32_t)sizeof v, "nodes");
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	memset(&b, 0, sizeof b);
	b.fields = node_fields;
	b.field_count = fields - 1; /* without the state byte a record opens by */
	b.records = recs;
	b.count = 5;
	b.stride = (uint32_t)sizeof(node_rec);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	b.field_count = fields;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.table.items.shown);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_LOADED) != 0 && (recs[1].state & UI_ITEM_LOADED) == 0);
	click_with(&fx->window, row_centre(v.table.control.bounds, (float)m.header, 0, 0.0f), 0);
	DD_EXPECT_EQ_U64(t, 1, v.table.items.focus);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) == 0);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) != 0);
	h = ui_test_last(&fx->heard, UI_EV_EXPAND);
	DD_EXPECT(t, h != NULL && h->item == 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 4, v.table.items.shown);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 2, v.table.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
	DD_EXPECT_EQ_U64(t, 1, v.table.items.focus);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) == 0);
	h = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
	DD_EXPECT(t, h != NULL && h->item == 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.table.items.shown);
	{
		const ld_pointf row = row_centre(v.table.control.bounds, (float)m.header, 1, 0.0f);
		const float chevron = v.table.control.bounds.x + (float)m.pad_x * 0.5f + (float)m.icon * 0.5f;
		ui_test_recorder_clear(&fx->heard);
		(void)ui_test_click(&fx->window, chevron, row.y);
	}
	DD_EXPECT(t, (recs[3].state & UI_ITEM_EXPANDED) != 0);
	h = ui_test_last(&fx->heard, UI_EV_EXPAND);
	DD_EXPECT(t, h != NULL && h->item == 4);
	DD_EXPECT_EQ_U64(t, 1, v.table.items.focus);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.table.items.shown);
	s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		const uint64_t opens = (uint64_t)UI_STATE_EXPANDABLE | (uint64_t)UI_STATE_EXPANDED;
		const ui_snapshot_node* open = ui_test_node(s, UI_ROLE_ROW, "B");
		const ui_snapshot_node* closed = ui_test_node(s, UI_ROLE_ROW, "A");
		const ui_snapshot_node* leaf = ui_test_node(s, UI_ROLE_ROW, "B1");
		const ui_snapshot_node* size = ui_test_node(s, UI_ROLE_COLUMN_HEADER, "Size");
		DD_EXPECT(t, open != NULL && (open->state & opens) == opens && (open->actions & UI_CAN_COLLAPSE) != 0);
		DD_EXPECT(t, closed != NULL && (closed->state & opens) == (uint64_t)UI_STATE_EXPANDABLE &&
		                 (closed->actions & UI_CAN_EXPAND) != 0);
		DD_EXPECT(t, leaf != NULL && (leaf->state & opens) == 0);
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_ROW, "A1") == NULL);
		if (DD_EXPECT(t, size != NULL))
		{
			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_click(&fx->window, (float)size->x + (float)size->width * 0.5f,
			                    (float)size->y + (float)size->height * 0.5f);
			DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_SORT) != NULL);
		}
		dd_block_free(&s->block, t->alloc);
	}
	a = action_of(&v.view, UI_DO_COLLAPSE, 4);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, (recs[3].state & UI_ITEM_EXPANDED) == 0);
	a = action_of(&v.view, UI_DO_EXPAND, 1);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, (recs[0].state & UI_ITEM_EXPANDED) != 0);
	a = action_of(&v.view, UI_DO_EXPAND, 2);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

/* Properties read straight off a packed block - names, values and groups as refs into it, records inside it, no state
   byte - under their groups' headings, which the user closes; the agent reads each row's name and value, and a copy
   takes the one with the cursor. */
typedef struct prop_rec
{
	dd_ref name;
	dd_ref value;
	dd_ref group;
	uint64_t key;
} prop_rec;

typedef struct prop_block
{
	dd_block block;
	dd_span rows; /* prop_rec */
} prop_block;

typedef struct prop_draft
{
	const char* const* text; /* a group, a name and a value for each row */
	uint32_t count;
} prop_draft;

static void prop_layout(dd_packer* p, const void* draft)
{
	const prop_draft* d = (const prop_draft*)draft;
	const dd_ref head = dd_pack_space(p, sizeof(prop_block), 8);
	const dd_span rows = dd_pack_array(p, d->count, sizeof(prop_rec), 8);
	prop_block* block = (prop_block*)dd_packer_at(p, head);
	prop_rec* recs = (prop_rec*)dd_packer_records(p, rows);
	uint32_t i;
	for (i = 0; i < d->count; ++i)
	{
		const dd_ref group = dd_pack_string(p, dd_string_cstr(d->text[i * 3]));
		const dd_ref name = dd_pack_string(p, dd_string_cstr(d->text[i * 3 + 1]));
		const dd_ref value = dd_pack_string(p, dd_string_cstr(d->text[i * 3 + 2]));
		if (recs != NULL)
		{
			recs[i].group = group;
			recs[i].name = name;
			recs[i].value = value;
			recs[i].key = (uint64_t)i + 1;
		}
	}
	if (block != NULL)
	{
		block->rows = rows;
	}
}

static const ui_field prop_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(prop_rec, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_REF, .at = offsetof(prop_rec, name)},
	{.use = UI_USE_BODY, .type = UI_TYPE_REF, .at = offsetof(prop_rec, value)},
	{.use = UI_USE_GROUP, .type = UI_TYPE_REF, .at = offsetof(prop_rec, group)},
};

static void properties_packed(dd_test* t)
{
	static const char* const text[] = {
		"Camera",      "Make", "Canon", "Camera", "Model", "EOS R5", "Camera",       "Lens",
		"RF 24-105mm", "File", "Size",  "24 MB",  "File",  "Name",   "IMG_0001.CR3",
	};
	uint64_t storage[256];
	ui_test_fixture* fx;
	const dd_block* block = NULL;
	const prop_block* pb;
	props_view v;
	prop_draft draft;
	dd_pack pack;
	ui_binding b;
	const ui_snapshot* s;
	const ui_metrics m = metrics();
	draft.text = text;
	draft.count = 5;
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	if (!DD_EXPECT_OK(t, dd_pack_make(prop_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &block)))
	{
		return;
	}
	pb = (const prop_block*)block;
	fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	memset(&v, 0, sizeof v);
	view_init(&v.view, (def_list){props_def, 2}, (uint32_t)sizeof v, "properties");
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	memset(&b, 0, sizeof b);
	b.fields = prop_fields;
	b.field_count = (uint32_t)(sizeof prop_fields / sizeof prop_fields[0]);
	b.records = (uint8_t*)storage + pb->rows.off;
	b.count = pb->rows.count;
	b.stride = (uint32_t)sizeof(prop_rec);
	b.base = block;
	b.generation = block->tag;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 5, v.props.items.shown);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* make = ui_test_node(s, UI_ROLE_ROW, "Make");
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_SECTION, "Camera") != NULL);
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_SECTION, "File") != NULL);
		DD_EXPECT(t, make != NULL);
		if (make != NULL)
		{
			DD_EXPECT_STR(t, "Canon", ui_snapshot_string(s, make->text));
		}
		dd_block_free(&s->block, t->alloc);
	}
	(void)ui_test_click(&fx->window, 200.0f, (float)m.section + (float)m.row * 0.5f);
	DD_EXPECT_EQ_U64(t, 1, v.props.items.focus);
	(void)ui_test_chord(&fx->window, "ctrl+C");
	DD_EXPECT_STR(t, "Make: Canon", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	(void)ui_test_click(&fx->window, 200.0f, (float)m.section + 3.0f * (float)m.row + (float)m.section * 0.5f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0x2, v.props.collapsed);
	DD_EXPECT_EQ_U64(t, 3, v.props.items.shown);
	ui_test_end(fx);
}

/* The inline facts' cells, in the window's pixels; found is false when any is missing. */
typedef struct inline_cells
{
	bool found;
	ui_snapshot_node width;
	ui_snapshot_node height;
	ui_snapshot_node camera;
} inline_cells;

static inline_cells inline_find(ui_test_fixture* fx)
{
	inline_cells out = {.found = false};
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (s == NULL)
	{
		return out;
	}
	const ui_snapshot_node* width = ui_test_node(s, UI_ROLE_ROW, "Width");
	const ui_snapshot_node* height = ui_test_node(s, UI_ROLE_LINK, "Height");
	const ui_snapshot_node* camera = ui_test_node(s, UI_ROLE_ROW, "Camera");
	if (width != NULL && height != NULL && camera != NULL)
	{
		out = (inline_cells){.found = true, .width = *width, .height = *height, .camera = *camera};
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

/* Bullets share a line while they fit, a gap apart. One that does not fit starts the next line at the left, and one
   longer than its line wraps under its own text, past its icon. */
static void properties_inline(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_PROPERTIES, .id = ID_ITEMS, .style = UI_PROPERTIES_INLINE, .state = offsetof(props_view, props)},
	};
	typedef struct fact
	{
		uint64_t key;
		dd_string name;
		dd_string value;
		uint32_t icon;
		uint32_t group;
		uint8_t link;
		uint8_t state;
	} fact;
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(fact, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(fact, name)},
		{.use = UI_USE_BODY, .type = UI_TYPE_STRING, .at = offsetof(fact, value)},
		{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(fact, icon)},
		{.use = UI_USE_GROUP, .type = UI_TYPE_U32, .at = offsetof(fact, group), .flags = UI_FIELD_HIDDEN},
		{.use = UI_USE_LINK, .type = UI_TYPE_BOOL, .at = offsetof(fact, link)},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(fact, state)},
	};
	fact facts[] =
		{{.key = 1, .name = DD_STR("Width"), .value = DD_STR("A fairly long first value"), .icon = '*', .group = 1},
	     {.key = 2,
	      .name = DD_STR("Height"),
	      .value = DD_STR("Another fairly long value"),
	      .icon = '*',
	      .group = 1,
	      .link = 1},
	     {.key = 3, .name = DD_STR("Camera"), .value = DD_STR("Example"), .icon = '*', .group = 2}};
	const ui_metrics m = metrics();
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	props_view v = {0};
	view_init(&v.view, (def_list){def, 2}, (uint32_t)sizeof v, "inline facts");
	const ui_binding b = {.fields = fields, .field_count = 7, .records = facts, .count = 3, .stride = sizeof(fact)};
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	ui_unbind(&v.view, ID_ITEMS);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	(void)ui_test_frame(&fx->window);
	const float one_row = v.props.control.bounds.height;
	const int32_t frame = 640 - (int32_t)v.props.control.bounds.width;
	inline_cells c = inline_find(fx);
	if (!DD_EXPECT(t, c.found && one_row > 0.0f))
	{
		ui_test_end(fx);
		return;
	}
	DD_EXPECT_EQ_I64(t, c.width.y, c.height.y);
	DD_EXPECT_EQ_I64(t, c.width.y, c.camera.y);
	DD_EXPECT(t, c.width.x < c.height.x);
	DD_EXPECT(t, c.camera.x > c.height.x + c.height.width);
	(void)ui_test_click(&fx->window, (float)c.height.x + 2.0f, (float)c.height.y + 2.0f);
	const ui_test_heard* opened = ui_test_last(&fx->heard, UI_EV_OPEN);
	if (DD_EXPECT(t, opened != NULL))
	{
		DD_EXPECT_EQ_U64(t, 2, opened->item);
	}
	(void)ui_test_chord(&fx->window, "ctrl+C");
	DD_EXPECT_STR(t, "Height: Another fairly long value", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));

	const int32_t left = c.width.x;
	const int32_t lead = c.height.x - left;
	ui_test_resize(&fx->window, window_size(frame + c.height.x + c.height.width - left + 2, 480), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)(2.0f * one_row), (double)v.props.control.bounds.height, 0.01);
	c = inline_find(fx);
	if (DD_EXPECT(t, c.found))
	{
		DD_EXPECT_EQ_I64(t, c.width.y, c.height.y);
		DD_EXPECT(t, c.camera.y > c.height.y);
		DD_EXPECT_EQ_I64(t, left, c.camera.x);
	}

	ui_test_resize(&fx->window, window_size(frame + lead + 2, 480), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)(3.0f * one_row), (double)v.props.control.bounds.height, 0.01);
	c = inline_find(fx);
	if (DD_EXPECT(t, c.found))
	{
		DD_EXPECT(t, c.height.y > c.width.y);
		DD_EXPECT_NEAR(t, (double)m.icon + (double)m.unit, (double)(c.height.x - left), 1.0);
		DD_EXPECT(t, c.camera.y > c.height.y);
		DD_EXPECT_EQ_I64(t, left, c.camera.x);
	}
	ui_test_end(fx);
}

/* Each record's template field chooses its template - a mail's two lines, a task's check and title - and
   each row is as tall as its template says. */
static void list_templates(dd_test* t)
{
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(test_item, state)},
		{.use = UI_USE_TEMPLATE, .type = UI_TYPE_U8, .at = offsetof(test_item, kind)},
		{.use = UI_USE_CHECK, .type = UI_TYPE_BOOL, .at = offsetof(test_item, done)},
	};
	static const ui_def mail_rows[] = {
		{.kind = UI_COLUMN, .children = 2, .pad_x = 6, .pad_y = 4},
		{.kind = UI_LABEL, .field = 2},
		{.kind = UI_LABEL, .style = UI_TEXT_MUTED, .text = DD_STR("mail")},
	};
	static const ui_def task_rows[] = {
		{.kind = UI_ROW, .children = 2, .pad_x = 6, .gap = 6, .align = UI_ALIGN_CENTRE},
		{.kind = UI_CHECK, .field = 5},
		{.kind = UI_LABEL, .grow = 1, .field = 2},
	};
	static const ui_template templates[] = {{mail_rows, 3, 0, 48}, {task_rows, 3, 0, 24}};
	const uint32_t n = 4;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	list_view v;
	ui_binding b;
	ui_action a;
	const ui_snapshot* s;
	const ui_test_heard* h;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	items.p[1].kind = 1;
	items.p[3].kind = 1;
	items.p[3].done = 1;
	list_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	b = bind_items(items, no_order);
	b.fields = fields;
	b.field_count = (uint32_t)(sizeof fields / sizeof fields[0]);
	b.templates = templates;
	b.template_count = 2;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* r0 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node* r1 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00001");
		const ui_snapshot_node* r2 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00002");
		const ui_snapshot_node* r3 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00003");
		if (DD_EXPECT(t, r0 != NULL && r1 != NULL && r2 != NULL && r3 != NULL))
		{
			DD_EXPECT_EQ_I64(t, 0, r0->y);
			DD_EXPECT_EQ_I64(t, 48, r0->height);
			DD_EXPECT_EQ_I64(t, 48, r1->y);
			DD_EXPECT_EQ_I64(t, 24, r1->height);
			DD_EXPECT_EQ_I64(t, 72, r2->y);
			DD_EXPECT_EQ_I64(t, 120, r3->y);
			DD_EXPECT(t, (r3->state & UI_STATE_CHECKED) != 0 && (r1->state & UI_STATE_CHECKED) == 0);
		}
		dd_block_free(&s->block, t->alloc);
	}
	(void)ui_test_click(&fx->window, 100.0f, 60.0f);
	DD_EXPECT_EQ_U64(t, 2, v.list.items.focus);
	(void)ui_test_click(&fx->window, 100.0f, 130.0f);
	DD_EXPECT_EQ_U64(t, 4, v.list.items.focus);
	ui_test_recorder_clear(&fx->heard);
	a = action_of(&v.view, UI_DO_TOGGLE, 4);
	a.number = -1.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_TOGGLE);
	DD_EXPECT(t, h != NULL && h->item == 4 && h->value == 0);
	ui_test_end(fx);
	free_items(t, items);
}

/* A custom template with height == 0 lets UI_LIST measure the template itself (including its padding and gap)
   rather than falling back to the unpadded default detail template. */
static void list_template_auto_height(dd_test* t)
{
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(test_item, state)},
	};
	static const ui_def padded_rows[] = {
		{.kind = UI_COLUMN, .children = 2, .pad_x = 8, .pad_y = 8, .gap = 4},
		{.kind = UI_LABEL, .field = 2},
		{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .text = DD_STR("subtitle")},
	};
	static const ui_template tpl = {padded_rows, 3, 0, 0};
	test_item_slice items = make_items(t, 2);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(400, 300), 1.0f);
	list_view plain;
	list_view padded;
	ui_binding b;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	list_view_init(&plain);
	(void)ui_test_show(fx, &plain.view);
	b = bind_items(items, no_order);
	b.fields = fields;
	b.field_count = (uint32_t)(sizeof fields / sizeof fields[0]);
	DD_EXPECT_OK(t, ui_bind(&plain.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	const float default_row = plain.list.row;

	list_view_init(&padded);
	(void)ui_test_show(fx, &padded.view);
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_bind(&padded.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, padded.list.row >= default_row + 16.0f);
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		const ui_snapshot_node* r0 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node* r1 = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00001");
		if (DD_EXPECT(t, r0 != NULL && r1 != NULL))
		{
			DD_EXPECT_EQ_I64(t, (int64_t)padded.list.row, r0->height);
			DD_EXPECT_EQ_I64(t, (int64_t)padded.list.row, r1->y);
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

static void list_links(dd_test* t)
{
	static const ui_section sections[] = {
		{.first = 0, .count = 1, .flags = UI_SECTION_NO_HEADING},
		{.first = 1, .title = DD_STR("Empty")},
		{.first = 1, .count = 1, .title = DD_STR("Next")},
		{.first = 2, .title = DD_STR("Last")},
	};
	test_item_slice items = make_items(t, 2);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(400, 300), 1.0f);
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	list_view v;
	list_view_init(&v);
	ui_def defs[sizeof list_def / sizeof list_def[0]];
	memcpy(defs, list_def, sizeof defs);
	defs[1].flags = UI_LIST_LINKS | UI_TOOLTIP;
	defs[1].tooltip_delay = 150;
	v.view.def = defs;
	(void)ui_test_show(fx, &v.view);
	ui_binding b = bind_items(items, no_order);
	b.sections = sections;
	b.section_count = sizeof sections / sizeof sections[0];
	items.p[0].state = UI_ITEM_SELECTED;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	const ui_snapshot* snap = ui_test_snapshot(&fx->window);
	if (snap != NULL)
	{
		const ui_snapshot_node* first = ui_test_node(snap, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node* next = ui_test_node(snap, UI_ROLE_LIST_ITEM, "item 00001");
		const ui_snapshot_node* empty = ui_test_node(snap, UI_ROLE_SECTION, "Empty");
		const ui_snapshot_node* group = ui_test_node(snap, UI_ROLE_SECTION, "Next");
		const ui_snapshot_node* last = ui_test_node(snap, UI_ROLE_SECTION, "Last");
		if (DD_EXPECT(t, empty != NULL && group != NULL && last != NULL && next != NULL))
		{
			DD_EXPECT_EQ_I64(t, empty->y + empty->height, group->y);
			DD_EXPECT_EQ_I64(t, group->y + group->height, next->y);
			DD_EXPECT_EQ_I64(t, next->y + next->height, last->y);
			DD_EXPECT_EQ_U64(t, 0, empty->actions | group->actions | last->actions);
		}
		if (DD_EXPECT(t, first != NULL && next != NULL))
		{
			const int32_t heading = metrics().section;
			DD_EXPECT_EQ_I64(t, first->y + first->height + 2 * heading, next->y);
			DD_EXPECT(t, v.list.items.scroll.content.height >= (double)(next->y + next->height + heading));
			const float x = (float)next->x + 10.0f;
			const float y = (float)next->y + 5.0f;
			fx->heard.tooltip = dd_string_cstr("Search");
			(void)ui_test_move(&fx->window, x, (float)first->y + 5.0f);
			ui_test_advance(&fx->window, 0.2);
			const ui_test_heard* tip = ui_test_last(&fx->heard, UI_Q_TOOLTIP);
			DD_EXPECT(t, tip != NULL && tip->item == 1);
			(void)ui_test_move(&fx->window, x, y);
			ui_test_advance(&fx->window, 0.01);
			tip = ui_test_last(&fx->heard, UI_Q_TOOLTIP);
			DD_EXPECT(t, tip != NULL && tip->item == 2);
			(void)ui_test_click(&fx->window, x, y - (float)heading);
			(void)ui_test_right_click(&fx->window, x, y);
			const ui_test_heard* context = ui_test_last(&fx->heard, UI_EV_CONTEXT);
			DD_EXPECT(t, context != NULL && context->item == 2);
			(void)ui_test_down(&fx->window, x, y, UI_POINTER_LEFT, 1);
			DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_OPEN));
			(void)ui_test_up(&fx->window, x, y - (float)heading, UI_POINTER_LEFT);
			DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_OPEN));
			(void)ui_test_click(&fx->window, x, y);
			const ui_test_heard* open = ui_test_last(&fx->heard, UI_EV_OPEN);
			DD_EXPECT(t, open != NULL && open->item == 2);
			(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
			(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
			DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_OPEN));
			(void)ui_test_key(&fx->window, UI_KEY_SPACE, 0);
			open = ui_test_last(&fx->heard, UI_EV_OPEN);
			DD_EXPECT(t, open != NULL && open->item == 2);
			DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_OPEN));
			DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_SELECT));
			DD_EXPECT(t, (items.p[0].state & UI_ITEM_SELECTED) != 0 && (items.p[1].state & UI_ITEM_SELECTED) == 0);
		}
		dd_block_free(&snap->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

/* ---- The snapshot and the agent ------------------------------------------------------------------------------- */

/* The snapshot lists the records that show and those about them - not all thousand - with the count in the control's
   node; the agent selects, extends, scrolls to, opens, asks the context menu of and renames records through the
   events input makes, and is refused for what is not there. */
static void snapshot_and_agent(dd_test* t)
{
	const uint32_t n = 1000;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	ui_action a;
	const ui_snapshot* s;
	const ui_test_heard* h;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view_init(&v);
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* control = ui_test_node_of(s, v.view.index, ID_ITEMS);
		const ui_snapshot_node* first = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
		size_t i;
		uint32_t rows = 0;
		uint32_t offscreen = 0;
		DD_EXPECT(t, control != NULL && control->value == (double)n);
		DD_EXPECT(t, first != NULL && first->key == 1);
		if (first != NULL)
		{
			DD_EXPECT(t, contains(ui_snapshot_string(s, first->text), "4000"));
			DD_EXPECT(t, (first->actions & UI_CAN_RENAME) != 0 && (first->actions & UI_CAN_SELECT) != 0);
		}
		for (i = 0; i < nodes.len; ++i)
		{
			if (nodes.p[i].role == UI_ROLE_LIST_ITEM)
			{
				rows += 1;
				offscreen += (nodes.p[i].state & UI_STATE_OFFSCREEN) != 0 ? 1u : 0u;
			}
		}
		DD_EXPECT(t, rows > v.tiles.items.shown && rows < n);
		DD_EXPECT(t, offscreen > 0);
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_recorder_clear(&fx->heard);
	a = action_of(&v.view, UI_DO_SELECT, 500);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 500, v.tiles.items.focus);
	DD_EXPECT(t, (items.p[499].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT(t, v.tiles.items.first <= 499 && 499 < v.tiles.items.first + v.tiles.items.shown);
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	DD_EXPECT(t, h != NULL && h->via == UI_VIA_TEST && heard_focus(h) == 500);
	a = action_of(&v.view, UI_DO_SELECT, 501);
	a.extend = 1;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 2, v.tiles.items.selected);
	a = action_of(&v.view, UI_DO_SELECT, 5000);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	a = action_of(&v.view, UI_DO_SCROLL, 1);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 0, v.tiles.items.first);
	a = action_of(&v.view, UI_DO_OPEN, 7);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_OPEN);
	DD_EXPECT(t, h != NULL && h->item == 7);
	a = action_of(&v.view, UI_DO_CONTEXT, 3);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_CONTEXT);
	DD_EXPECT(t, h != NULL && h->item == 3);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.selected);
	DD_EXPECT(t, (items.p[2].state & UI_ITEM_SELECTED) != 0);
	a = action_of(&v.view, UI_DO_RENAME, 3);
	a.text = dd_string_cstr("renamed");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_RENAME);
	if (DD_EXPECT(t, h != NULL && h->item == 3))
	{
		DD_EXPECT_STR(t, "renamed", h->text);
	}
	a.text = dd_string_cstr("");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a = action_of(&v.view, UI_DO_TOGGLE, 3);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* third = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00002");
		DD_EXPECT(t, third != NULL && (third->state & UI_STATE_SELECTED) != 0);
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

static void justified_tiles_view_init(tiles_view* v, ui_def* tile_def, uint16_t gap)
{
	static const ui_def jtiles_def[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_TILES,
	     .id = ID_ITEMS,
	     .style = UI_TILES_JUSTIFIED,
	     .grow = 1,
	     .flags = UI_DROP | UI_DRAG,
	     .state = offsetof(tiles_view, tiles),
	     .buffer = offsetof(tiles_view, rename),
	     .capacity = sizeof(((tiles_view*)0)->rename),
	     .extra = offsetof(tiles_view, undo),
	     .extra_capacity = sizeof(((tiles_view*)0)->undo)},
	};
	memcpy(tile_def, jtiles_def, sizeof jtiles_def);
	tile_def[1].gap = gap;
	memset(v, 0, sizeof *v);
	v->view.def = tile_def;
	v->view.count = (uint32_t)(sizeof jtiles_def / sizeof jtiles_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("items");
}

static void tiles_section_actions_and_details(dd_test* t)
{
	test_item_slice items = make_items(t, 4);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tiles_view v;
	ui_def def[2];
	const ui_def label[] = {{.kind = UI_ROW, .children = 1}, {.kind = UI_LABEL, .field = 2}};
	const ui_template templates[] = {{.def = label, .count = 2}, {.def = label, .count = 2, .height = 26}};
	ui_section groups[] = {
		{.count = 2,
	     .title = DD_STR("Pictures"),
	     .actions = {{.key = 31, .name = DD_STR("Pictures")}, {.key = 32, .name = DD_STR("Details"), .icon = 1}}},
		{.first = 2,
	     .count = 2,
	     .title = DD_STR("Other"),
	     .detail_template = 2,
	     .actions = {{.key = 33, .name = DD_STR("Unavailable"), .icon = 1, .flags = UI_SECTION_ACTION_DISABLED}}},
	};
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	justified_tiles_view_init(&v, def, 3);
	def[1].flags |= UI_TILE_TITLE_HEADINGS;
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	ui_binding b = bind_items(items, no_order);
	b.sections = groups;
	b.section_count = 2;
	b.templates = templates;
	b.template_count = 1;
	DD_EXPECT(t, ui_bind(&v.view, ID_ITEMS, b) == DD_INVALID_ARGUMENT);
	b.template_count = 2;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* heading = ui_test_node(s, UI_ROLE_SECTION, "Pictures");
		const ui_snapshot_node* link = ui_test_node(s, UI_ROLE_LINK, "Pictures");
		const ui_snapshot_node* button = ui_test_node(s, UI_ROLE_BUTTON, "Details");
		const ui_snapshot_node* a = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node* b_row = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00001");
		const ui_snapshot_node* c = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00002");
		const ui_snapshot_node* d = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00003");
		if (DD_EXPECT(t, a != NULL && b_row != NULL && c != NULL && d != NULL))
		{
			DD_EXPECT_EQ_I64(t, a->y, b_row->y);
			DD_EXPECT(t, c->width > a->width);
			DD_EXPECT_EQ_I64(t, 26, c->height);
			DD_EXPECT_EQ_I64(t, c->y + c->height, d->y);
		}
		if (DD_EXPECT(t, button != NULL && button->width > 0))
		{
			if (DD_EXPECT(t, heading != NULL && link != NULL && a != NULL))
			{
				DD_EXPECT(t, button->height * 2 < heading->height);
				DD_EXPECT_EQ_I64(t, heading->y * 2 + heading->height, button->y * 2 + button->height);
				DD_EXPECT(t, link->x > heading->x && link->x + link->width <= button->x);
				DD_EXPECT(t, a->y >= heading->y + heading->height);
			}
			const ld_pointf at = {(float)button->x + (float)button->width * 0.5f,
			                      (float)button->y + (float)button->height * 0.5f};
			ui_test_recorder_clear(&fx->heard);
			ui_input in = pointer((uint16_t)UI_IN_POINTER_DOWN, at, UI_POINTER_LEFT, 0, 0);
			(void)ui_test_input(&fx->window, &in);
			in.kind = UI_IN_POINTER_UP;
			in.at.x -= (float)button->width * 2.0f;
			(void)ui_test_input(&fx->window, &in);
			DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_PRESS) == NULL);
			(void)ui_test_click(&fx->window, at.x, at.y);
			const ui_test_heard* h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 32);
			DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_COLLAPSE) == NULL);
			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_key(&fx->window, UI_KEY_DOWN, UI_MOD_ALT);
			(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 31);
			ui_action act = {.kind = UI_DO_PRESS, .view = button->view, .id = button->id, .key = 33};
			DD_EXPECT(t, ui_window_act(fx->window.w, &act) == DD_ACCESS_DENIED);
			act.key = button->key;
			DD_EXPECT_OK(t, ui_window_act(fx->window.w, &act));
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 32);
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

typedef struct detail_events
{
	uint64_t section;
	ui_sort sort;
	ui_column_resize resize;
	uint32_t sorts;
	uint32_t sizes;
	uint32_t contexts;
	ld_pointf point;
} detail_events;

static uint32_t record_detail_event(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	detail_events* heard = ctx;
	(void)view;
	(void)reply;
	if (e->type == UI_EV_SORT)
	{
		heard->sorts += 1;
		heard->section = e->item;
		heard->sort = e->in.sort;
	}
	else if (e->type == UI_EV_CONTEXT)
	{
		heard->contexts += 1;
		heard->section = e->item;
		heard->point = e->in.point;
	}
	else if (e->type == UI_EV_COLUMN_RESIZE)
	{
		heard->sizes += 1;
		heard->section = e->item;
		heard->resize = e->in.column_resize;
	}
	return UI_DEFAULT;
}

static ui_snapshot_node detail_node(ui_test_fixture* fx, uint32_t role, uint64_t key)
{
	ui_snapshot_node out = {0};
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			if (nodes.p[i].role == role && nodes.p[i].key == key)
			{
				out = nodes.p[i];
				break;
			}
		}
		dd_block_free(&s->block, fx->t->alloc);
	}
	return out;
}

static bool detail_row_right_edge(const ui_test_window* w, const ui_view* view, const ui_snapshot_node* row,
                                  const ui_snapshot_node* col)
{
	for (size_t l = 0; l < w->last.layer_count; ++l)
	{
		if (w->last.layers[l].key != view->layer)
		{
			continue;
		}
		const draw_list* list = w->last.layers[l].list;
		const draw_cmd_view commands = draw_list_commands(list);
		for (size_t i = 0; i < commands.len; ++i)
		{
			const draw_cmd* cmd = &commands.p[i];
			if (cmd->op == DRAW_OP_TEXT && cmd->p.text.origin.x >= col->x && cmd->p.text.origin.y >= row->y &&
			    cmd->p.text.origin.y < row->y + row->height)
			{
				const draw_text_layout* text = draw_text_layouts_get(&list->texts, cmd->p.text.layout);
				if (text == NULL || text->glyphs.len == 0)
				{
					return false;
				}
				const draw_glyph glyph = text->glyphs.p[text->glyphs.len - 1];
				const float end = (float)cmd->p.text.origin.x + glyph.x + glyph.advance;
				return cmd->p.text.origin.x == col->x + 4 && fabsf(end - (float)(col->x + col->width - 4)) <= 1.0f;
			}
		}
	}
	return false;
}

static void tiles_detail_columns(dd_test* t)
{
	test_item_slice items = make_items(t, 13);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(420, 162), 1.0f);
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	tiles_view v;
	ui_def def[2];
	justified_tiles_view_init(&v, def, 3);
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	theme.header = 0xFF125612u;
	ui_window_set_theme(fx->window.w, &theme);
	detail_events heard = {0};
	static const ui_def row[] = {
		{.kind = UI_ROW, .children = 3, .pad_x = 4, .gap = 8},
		{.kind = UI_PICTURE, .field = TEST_ITEM_ASPECT_FIELD, .width = 24, .height = 20},
		{.kind = UI_LABEL, .field = 2, .grow = 1},
		{.kind = UI_LABEL, .field = 5, .align = UI_JUSTIFY_END},
	};
	static const ui_template tpl = {.def = row, .count = 4, .width = 100, .height = 28};
	ui_tiles_detail_column fixed[] = {
		{.key = 31, .field = 2, .children = 2, .min_width = 60, .flags = UI_TILES_DETAIL_SORT | UI_TILES_DETAIL_FILL},
		{.key = 32,
	     .field = 5,
	     .children = 1,
	     .min_width = 24,
	     .width = 72,
	     .flags = UI_TILES_DETAIL_SORT | UI_TILES_DETAIL_FIRST_DESCENDING | UI_TILES_DETAIL_RESIZE},
	};
	const ui_tiles_detail_column weighted[] = {
		{.key = 41, .field = 2, .children = 2, .min_width = 80, .weight = 2, .flags = UI_TILES_DETAIL_SORT},
		{.key = 42, .field = 5, .children = 1, .min_width = 48, .weight = 1, .flags = UI_TILES_DETAIL_SORT},
	};
	ui_tiles_details pinned = {.columns = fixed, .count = 2, .height = 28, .flags = UI_TILES_DETAILS_PINNED};
	const ui_tiles_details inline_details = {.columns = weighted,
	                                         .count = 2,
	                                         .height = 28,
	                                         .sort_field = 2,
	                                         .flags = UI_TILES_DETAILS_WEIGHTED};
	const ui_tiles_detail_column closed = {.key = 51, .field = 2, .children = 3, .weight = 1};
	const ui_tiles_details closed_details = {.columns = &closed, .count = 1, .flags = UI_TILES_DETAILS_WEIGHTED};
	ui_section groups[] = {
		{.count = 7, .key = 21, .title = DD_STR("Pinned"), .detail_template = 1, .details = &pinned},
		{.first = 7,
	     .count = 4,
	     .key = 22,
	     .title = DD_STR("Inline"),
	     .detail_template = 1,
	     .details = &inline_details},
		{.first = 11, .count = 1, .key = 23, .title = DD_STR("Tiles")},
		{.first = 12,
	     .count = 1,
	     .key = 24,
	     .title = DD_STR("Closed"),
	     .flags = UI_SECTION_COLLAPSED,
	     .detail_template = 1,
	     .details = &closed_details},
	};
	ui_field fields[5];
	memcpy(fields, item_fields, sizeof item_fields);
	fields[1].text = dd_string_cstr("Name");
	fields[4] = (ui_field){.type = UI_TYPE_U32,
	                       .at = offsetof(test_item, width),
	                       .text = DD_STR("Size"),
	                       .flags = UI_FIELD_RIGHT};
	ui_binding b = bind_items(items, no_order);
	b.fields = fields;
	b.field_count = 5;
	b.sections = groups;
	b.section_count = 4;
	b.templates = &tpl;
	b.template_count = 1;
	static const ui_slot slot = {.dock = UI_FILL};
	ui_window_set_slots(fx->window.w, (ui_slot_list){&slot, 1});
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, record_detail_event, &heard));
	pinned.count = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, ID_ITEMS, b));
	pinned.count = 2;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	const ui_snapshot_node name = detail_node(fx, UI_ROLE_COLUMN_HEADER, 31);
	const ui_snapshot_node size = detail_node(fx, UI_ROLE_COLUMN_HEADER, 32);
	const ui_snapshot_node first = detail_node(fx, UI_ROLE_LIST_ITEM, 1);
	if (DD_EXPECT(t, name.key != 0 && size.key != 0 && first.key != 0))
	{
		const float edge = (float)size.x;
		const float y = (float)size.y + 14.0f;
		DD_EXPECT_EQ_I64(t, 28, size.height);
		DD_EXPECT_EQ_I64(t, 72, size.width);
		DD_EXPECT_EQ_I64(t, name.x + name.width, size.x);
		DD_EXPECT_EQ_I64(t, first.y, size.y + size.height);
		DD_EXPECT_EQ_U64(t, theme.header, ui_test_pixel(&fx->window, 0, size.x + 10, size.y + 1));
		DD_EXPECT(t, detail_row_right_edge(&fx->window, &v.view, &first, &size));
		(void)ui_test_move(&fx->window, edge + 25.0f, y);
		DD_EXPECT(t, ui_test_down(&fx->window, edge + 25.0f, y, UI_POINTER_RIGHT, 1));
		DD_EXPECT(t, ui_test_up(&fx->window, edge + 25.0f, y, UI_POINTER_RIGHT));
		DD_EXPECT_EQ_U64(t, 1, heard.contexts);
		DD_EXPECT_EQ_U64(t, 21, heard.section);
		DD_EXPECT(t, heard.point.x == edge + 25.0f && heard.point.y == y);
		DD_EXPECT_EQ_U64(t, 0, heard.sorts);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);
		DD_EXPECT(t, ui_test_down(&fx->window, edge + 25.0f, y, UI_POINTER_LEFT, 1));
		DD_EXPECT(t, v.view.capture != 0);
		DD_EXPECT(t, ui_test_up(&fx->window, edge + 25.0f, y, UI_POINTER_LEFT));
		DD_EXPECT_EQ_U64(t, 1, heard.sorts);
		DD_EXPECT_EQ_U64(t, 21, heard.section);
		DD_EXPECT_EQ_U64(t, 4, heard.sort.field);
		DD_EXPECT_EQ_U64(t, 1, heard.sort.descending);

		pinned.sort_field = 5;
		pinned.descending = 1;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		(void)ui_test_frame(&fx->window);
		const ui_action press = {.kind = UI_DO_PRESS,
		                         .view = size.view,
		                         .id = size.id,
		                         .key = size.key,
		                         .number = -1.0};
		DD_EXPECT_OK(t, ui_window_act(fx->window.w, &press));
		DD_EXPECT_EQ_U64(t, 2, heard.sorts);
		DD_EXPECT_EQ_U64(t, 0, heard.sort.descending);

		(void)ui_test_move(&fx->window, edge, y);
		DD_EXPECT_EQ_U64(t, UI_CURSOR_SIZE_H, fx->host.cursor);
		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 1);
		(void)ui_test_move(&fx->window, edge - 28.0f, y);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 100, detail_node(fx, UI_ROLE_COLUMN_HEADER, 32).width);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);
		(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 72, detail_node(fx, UI_ROLE_COLUMN_HEADER, 32).width);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);

		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 1);
		(void)ui_test_move(&fx->window, edge - 28.0f, y);
		DD_EXPECT(t, v.view.capture != 0);
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		DD_EXPECT_EQ_U64(t, 0, v.view.capture);
		(void)ui_test_up(&fx->window, edge - 28.0f, y, UI_POINTER_LEFT);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);
		DD_EXPECT_EQ_U64(t, 2, heard.sorts);

		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 1);
		(void)ui_test_move(&fx->window, edge - 28.0f, y);
		DD_EXPECT(t, v.view.capture != 0);
		ui_test_resize(&fx->window, window_size(400, 162), 1.0f);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, 0, v.view.capture);
		(void)ui_test_up(&fx->window, edge - 28.0f, y, UI_POINTER_LEFT);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);
		ui_test_resize(&fx->window, window_size(420, 162), 1.0f);
		(void)ui_test_frame(&fx->window);

		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 1);
		(void)ui_test_move(&fx->window, -150.0f, y);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 60, detail_node(fx, UI_ROLE_COLUMN_HEADER, 31).width);
		(void)ui_test_input(&fx->window, &(ui_input){.kind = UI_IN_CAPTURE_LOST});
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 72, detail_node(fx, UI_ROLE_COLUMN_HEADER, 32).width);
		DD_EXPECT_EQ_U64(t, 0, heard.sizes);

		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 1);
		(void)ui_test_move(&fx->window, edge - 28.0f, y);
		(void)ui_test_up(&fx->window, edge - 28.0f, y, UI_POINTER_LEFT);
		DD_EXPECT_EQ_U64(t, 1, heard.sizes);
		DD_EXPECT_EQ_U64(t, 21, heard.section);
		DD_EXPECT_EQ_U64(t, 4, heard.resize.field);
		DD_EXPECT_EQ_U64(t, 100, heard.resize.width);
		(void)ui_test_down(&fx->window, edge, y, UI_POINTER_LEFT, 2);
		(void)ui_test_up(&fx->window, edge, y, UI_POINTER_LEFT);
		DD_EXPECT_EQ_U64(t, 2, heard.sizes);
		DD_EXPECT_EQ_U64(t, 0, heard.resize.width);
		(void)ui_test_click(&fx->window, (float)name.x - 2.0f, y);
		DD_EXPECT_EQ_U64(t, 2, heard.sorts);
		DD_EXPECT_EQ_U64(t, 0, count_selected(items));
		fixed[1].width = 0;
		items.p[2].width = UINT32_MAX;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, detail_node(fx, UI_ROLE_COLUMN_HEADER, 32).width > 72);

		ui_action scroll = {.kind = UI_DO_SCROLL, .view = size.view, .id = size.id, .delta = {.y = (float)size.y + 20}};
		DD_EXPECT_OK(t, ui_window_act(fx->window.w, &scroll));
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 0, detail_node(fx, UI_ROLE_COLUMN_HEADER, 32).y);
		const ui_snapshot_node covered = detail_node(fx, UI_ROLE_LIST_ITEM, 1);
		DD_EXPECT(t, covered.height == 0 || covered.y >= 28);
		const float group_end = (float)first.y + (float)groups[0].count * (float)tpl.height;
		scroll.delta.y = group_end - 10.0f - (float)v.tiles.items.scroll.offset.y;
		DD_EXPECT_OK(t, ui_window_act(fx->window.w, &scroll));
		(void)ui_test_frame(&fx->window);
		const ui_snapshot_node exiting = detail_node(fx, UI_ROLE_COLUMN_HEADER, 32);
		DD_EXPECT_EQ_I64(t, 10, exiting.height);
		const ui_snapshot_node inline_name = detail_node(fx, UI_ROLE_COLUMN_HEADER, 41);
		const ui_snapshot_node inline_size = detail_node(fx, UI_ROLE_COLUMN_HEADER, 42);
		if (DD_EXPECT(t, inline_name.key != 0 && inline_size.key != 0))
		{
			DD_EXPECT(t, (inline_name.state & UI_STATE_SELECTED) != 0);
			DD_EXPECT_NEAR(t, (double)inline_size.width * 2.0, (double)inline_name.width, 2.0);
			(void)ui_test_move(&fx->window, (float)inline_size.x, (float)inline_size.y + 10.0f);
			DD_EXPECT_EQ_U64(t, UI_CURSOR_ARROW, fx->host.cursor);
			(void)ui_test_click(&fx->window, (float)inline_name.x + 10.0f, (float)inline_name.y + 10.0f);
			DD_EXPECT_EQ_U64(t, 3, heard.sorts);
			DD_EXPECT_EQ_U64(t, 22, heard.section);
			DD_EXPECT_EQ_U64(t, 1, heard.sort.field);
			DD_EXPECT_EQ_U64(t, 1, heard.sort.descending);
			scroll.delta.y = 12.0f;
			DD_EXPECT_OK(t, ui_window_act(fx->window.w, &scroll));
			(void)ui_test_frame(&fx->window);
			DD_EXPECT_EQ_I64(t, inline_name.y - 12, detail_node(fx, UI_ROLE_COLUMN_HEADER, 41).y);
			ui_test_resize(&fx->window, window_size(137, 162), 1.0f);
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, detail_node(fx, UI_ROLE_COLUMN_HEADER, 41).key != 0);
			DD_EXPECT_EQ_U64(t, 0, detail_node(fx, UI_ROLE_COLUMN_HEADER, 42).key);
			scroll.delta.y = 1000.0f;
			DD_EXPECT_OK(t, ui_window_act(fx->window.w, &scroll));
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, detail_node(fx, UI_ROLE_SECTION, 24).key != 0);
			DD_EXPECT_EQ_U64(t, 0, detail_node(fx, UI_ROLE_COLUMN_HEADER, 51).key);
		}
	}
	ui_test_end(fx);
	free_items(t, items);
}

typedef struct tiles_heading_sample
{
	uint64_t paint;
	ld_rect link;
	ld_rect button;
} tiles_heading_sample;

static ld_rect heading_action_bounds(const ui_snapshot_node* n)
{
	return (ld_rect){n->x, n->y, n->x + n->width, n->y + n->height};
}

/* A heading action's press says where its menu belongs: at the action's lower left corner. */
static void expect_press_below(dd_test* t, const ui_test_heard* h, const ui_snapshot_node* n)
{
	if (h != NULL)
	{
		ld_pointf at;
		memcpy(&at, &h->value, sizeof at);
		DD_EXPECT_NEAR(t, (double)n->x, (double)at.x, 1.0);
		DD_EXPECT_NEAR(t, (double)(n->y + n->height), (double)at.y, 1.0);
	}
}

static tiles_heading_sample tiles_heading_sample_run(dd_test* t, uint16_t style, bool title, uint64_t key,
                                                     uint32_t flags)
{
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(480, 420), 1.0f);
	tiles_heading_sample result = {0};
	if (fx == NULL)
	{
		return result;
	}
	tiles_view v;
	ui_def def[2];
	justified_tiles_view_init(&v, def, 3);
	def[1].style = style;
	if (title)
	{
		def[1].flags |= UI_TILE_TITLE_HEADINGS;
	}
	v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
	test_item item = {.key = 1, .width = 40, .height = 40, .name = "Photo"};
	ui_section group = {.count = 1,
	                    .title = DD_STR("Pictures"),
	                    .key = key,
	                    .flags = flags,
	                    .actions = {{.key = 31, .name = DD_STR("Pictures")},
	                                {.key = 32, .name = DD_STR("Details"), .icon = 1}}};
	ui_binding b = bind_items((test_item_slice){&item, 1}, no_order);
	b.sections = &group;
	b.section_count = 1;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	DD_EXPECT_NEAR(t, (double)v.tiles.control.bounds.width, (double)v.tiles.items.scroll.viewport.width, 0.01);
	result.paint = ui_test_image_hash(ui_test_pixels(&fx->window, 0));

	const bool expands = key != 0 && flags == 0;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		DD_EXPECT(t, ui_test_node(s, UI_ROLE_LIST_ITEM, "Photo") != NULL);
		const ui_snapshot_node* heading = ui_test_node(s, UI_ROLE_SECTION, "Pictures");
		const ui_snapshot_node* link = ui_test_node(s, UI_ROLE_LINK, "Pictures");
		const ui_snapshot_node* button = ui_test_node(s, UI_ROLE_BUTTON, "Details");
		if (DD_EXPECT(t, heading != NULL && link != NULL && button != NULL))
		{
			const uint32_t expansion = UI_STATE_EXPANDABLE | UI_STATE_EXPANDED;
			DD_EXPECT_EQ_U64(t, expands ? key : 0, heading->key);
			DD_EXPECT_EQ_U64(t, expands ? expansion : 0, heading->state & expansion);
			DD_EXPECT_EQ_U64(t, expands ? UI_CAN_COLLAPSE : 0, heading->actions & (UI_CAN_COLLAPSE | UI_CAN_EXPAND));
			DD_EXPECT_EQ_U64(t, UI_CAN_PRESS, link->actions);
			DD_EXPECT_EQ_U64(t, UI_CAN_PRESS, button->actions);
			result.link = heading_action_bounds(link);
			result.button = heading_action_bounds(button);
			const float x = (float)(link->x + link->width + button->x) * 0.5f;
			const float y = (float)heading->y + (float)heading->height * 0.5f;
			DD_EXPECT(t, link->x + link->width < button->x);
			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_click(&fx->window, x, y);
			const ui_test_heard* h = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
			DD_EXPECT(t, expands ? h != NULL && h->item == key : h == NULL);
			DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_PRESS) == NULL);

			const uint32_t verbs[] = {UI_DO_EXPAND, UI_DO_COLLAPSE};
			const uint16_t events[] = {UI_EV_EXPAND, UI_EV_COLLAPSE};
			for (size_t i = 0; i < sizeof verbs / sizeof verbs[0]; ++i)
			{
				const ui_action act = action_of(&v.view, verbs[i], 71);
				ui_test_recorder_clear(&fx->heard);
				DD_EXPECT_STATUS(t, expands ? DD_OK : DD_NOT_FOUND, ui_window_act(fx->window.w, &act));
				h = ui_test_last(&fx->heard, events[i]);
				DD_EXPECT(t, expands ? h != NULL && h->item == key : h == NULL);
			}

			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_click(&fx->window, (float)link->x + 1.0f, (float)link->y + (float)link->height * 0.5f);
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 31);
			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_click(&fx->window, (float)button->x + (float)button->width * 0.5f,
			                    (float)button->y + (float)button->height * 0.5f);
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 32);
			expect_press_below(t, h, button);
			ui_test_recorder_clear(&fx->heard);
			(void)ui_test_key(&fx->window, UI_KEY_DOWN, UI_MOD_ALT);
			(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 31);
			expect_press_below(t, h, link);
			ui_test_recorder_clear(&fx->heard);
			const ui_action act = action_of(&v.view, UI_DO_PRESS, 32);
			DD_EXPECT_OK(t, ui_window_act(fx->window.w, &act));
			h = ui_test_last(&fx->heard, UI_EV_PRESS);
			DD_EXPECT(t, h != NULL && h->item == 32);
			expect_press_below(t, h, button);
		}
		dd_block_free(&s->block, t->alloc);
	}
	if (flags != 0)
	{
		group.flags |= UI_SECTION_COLLAPSED;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		(void)ui_test_frame(&fx->window);
		s = ui_test_snapshot(&fx->window);
		if (DD_EXPECT(t, s != NULL))
		{
			DD_EXPECT(t, ui_test_node(s, UI_ROLE_SECTION, "Pictures") != NULL);
			DD_EXPECT(t, ui_test_node(s, UI_ROLE_LIST_ITEM, "Photo") == NULL);
			dd_block_free(&s->block, t->alloc);
		}
	}
	ui_test_end(fx);
	return result;
}

static void tiles_static_heading(dd_test* t)
{
	static const uint16_t styles[] = {UI_TILES_JUSTIFIED, UI_TILES_JUSTIFIED | UI_TILES_MINIMAP_TOOLTIP};
	for (size_t i = 0; i < sizeof styles / sizeof styles[0]; ++i)
	{
		for (int title = 0; title < 2; ++title)
		{
			const tiles_heading_sample unkeyed = tiles_heading_sample_run(t, styles[i], title != 0, 0, 0);
			const tiles_heading_sample fixed = tiles_heading_sample_run(t, styles[i], title != 0, 71,
			                                                            UI_SECTION_STATIC_HEADING);
			const tiles_heading_sample expandable = tiles_heading_sample_run(t, styles[i], title != 0, 71, 0);
			DD_EXPECT_EQ_U64(t, unkeyed.paint, fixed.paint);
			DD_EXPECT(t, fixed.paint != expandable.paint);
			DD_EXPECT(t, memcmp(&unkeyed.link, &fixed.link, sizeof fixed.link) == 0);
			DD_EXPECT(t, memcmp(&unkeyed.button, &fixed.button, sizeof fixed.button) == 0);
			DD_EXPECT_EQ_I64(t, fixed.link.left + metrics().icon + metrics().gap, expandable.link.left);
		}
	}
}

static void tiles_adaptive_minimap(dd_test* t)
{
	test_item_slice items = make_items(t, 16);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 300), 1.0f);
	tiles_view v;
	ui_def def[2];
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	justified_tiles_view_init(&v, def, 2);
	v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	const ui_scroller* scroll = &v.tiles.items.scroll;
	const ld_rectf r = v.tiles.control.bounds;
	const float map = r.width - scroll->viewport.width;
	DD_EXPECT(t, scroll->content.height > (double)r.height);
	DD_EXPECT(t, map >= r.width / 20.0f);
	(void)ui_test_click(&fx->window, r.x + r.width - map * 0.5f, r.y + r.height - 2.0f);
	DD_EXPECT(t, scroll->offset.y > 0.0);

	ui_test_resize(&fx->window, window_size(640, 1200), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)r.width, (double)scroll->viewport.width, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)scroll->offset.y, 0.01);
	ui_test_resize(&fx->window, window_size(640, 300), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)map, (double)(r.width - scroll->viewport.width), 0.01);
	ui_test_end(fx);
	free_items(t, items);
}

typedef struct minimap_tip
{
	draw_texture_ref picture;
	uint64_t picture_key;
	uint64_t key;
	int64_t subject;
	uint32_t map_queries;
	const ui_binding* replace_binding;
	dd_status replace_status;
} minimap_tip;

static uint32_t answer_minimap_tip(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	minimap_tip* tip = ctx;
	if (e->type != UI_Q_TOOLTIP || e->id != ID_ITEMS || e->item == 0)
	{
		return UI_DEFAULT;
	}
	tip->key = e->item;
	tip->subject = e->in.value;
	if (e->in.value == UI_TOOLTIP_MINIMAP_SECTION)
	{
		++tip->map_queries;
		(void)ui_reply_text(reply, dd_string_cstr("Date band"));
		if (e->item == tip->picture_key && tip->picture.generation != 0)
		{
			ui_reply_picture(reply, tip->picture, window_size(64, 64));
		}
		if (tip->replace_binding != NULL)
		{
			const ui_binding* replacement = tip->replace_binding;
			tip->replace_binding = NULL;
			tip->replace_status = ui_bind(view, e->id, *replacement);
		}
	}
	else
	{
		(void)ui_reply_text(reply, dd_string_cstr("Heading action"));
	}
	return UI_ANSWERED;
}

static const ui_test_popup* minimap_tip_popup(const ui_test_host* host)
{
	for (size_t i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (host->popups[i].open && host->popups[i].kind == UI_POPUP_TOOLTIP)
		{
			return &host->popups[i];
		}
	}
	return NULL;
}

static void minimap_tip_wait(ui_test_fixture* fx, double seconds)
{
	ui_test_advance(&fx->window, seconds);
	(void)ui_test_frame(&fx->window);
}

static void expect_minimap_tip(dd_test* t, const ui_test_fixture* fx, const minimap_tip* tip, uint64_t key,
                               int64_t subject)
{
	DD_EXPECT_EQ_U64(t, key, tip->key);
	DD_EXPECT_EQ_I64(t, subject, tip->subject);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) != NULL);
}

static void tiles_minimap_tip_run(dd_test* t, uint16_t style)
{
	test_item_slice items = make_items(t, 60);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 300), 1.0f);
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	ui_section groups[] = {
		{.key = 71,
	     .count = 20,
	     .title = DD_STR("First day"),
	     .flags = UI_SECTION_STATIC_HEADING,
	     .actions = {{.key = 71, .name = DD_STR("First action"), .icon = 1}}},
		{.key = 72, .first = 20, .count = 20, .title = DD_STR("Second day")},
		{.first = 40, .count = 20, .title = DD_STR("No key")},
	};
	tiles_view v;
	ui_def def[2];
	justified_tiles_view_init(&v, def, 2);
	def[1].style = style;
	def[1].flags |= UI_TOOLTIP | UI_TILE_TITLE_HEADINGS;
	def[1].tooltip_delay = 100;
	v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
	minimap_tip tip = {0};
	fx->heard.answer = answer_minimap_tip;
	fx->heard.answer_ctx = &tip;
	ui_binding b = bind_items(items, no_order);
	b.sections = groups;
	b.section_count = 3;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	const ui_scroller* scroll = &v.tiles.items.scroll;
	const ld_rectf r = v.tiles.control.bounds;
	DD_EXPECT(t, scroll->viewport.width < r.width);
	const float x = r.x + (scroll->viewport.width + r.width) * 0.5f;
	const float map_height = fminf(r.height, (float)scroll->content.height * (r.width - scroll->viewport.width) /
	                                             scroll->viewport.width);
	const float first = r.y + map_height / 6.0f;
	const float second = r.y + map_height * 0.5f;
	const float tail = r.y + map_height * (5.0f / 6.0f);

	/* A heading and a minimap section can have the same key without being the same subject. */
	const ui_snapshot* snapshot = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, snapshot != NULL))
	{
		const ui_snapshot_node* action = ui_test_node(snapshot, UI_ROLE_BUTTON, "First action");
		if (DD_EXPECT(t, action != NULL))
		{
			(void)ui_test_move(&fx->window, (float)action->x + (float)action->width * 0.5f,
			                   (float)action->y + (float)action->height * 0.5f);
			minimap_tip_wait(fx, 0.11);
			expect_minimap_tip(t, fx, &tip, groups[0].key, 0);
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	(void)ui_test_move(&fx->window, x, first);
	minimap_tip_wait(fx, 0.05);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	DD_EXPECT_EQ_U64(t, 0, tip.map_queries);
	minimap_tip_wait(fx, 0.06);
	if ((style & UI_TILES_MINIMAP_TOOLTIP) == 0)
	{
		DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
		DD_EXPECT_EQ_U64(t, 0, tip.map_queries);
		(void)ui_test_drag(&fx->window, point(x, first), point(x, tail), 3);
		DD_EXPECT(t, scroll->offset.y > scroll->content.height * 0.4);
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	expect_minimap_tip(t, fx, &tip, groups[0].key, UI_TOOLTIP_MINIMAP_SECTION);
	DD_EXPECT_EQ_U64(t, 1, tip.map_queries);
	const ui_test_popup* popup = minimap_tip_popup(&fx->host);
	if (popup != NULL)
	{
		const uint32_t number = popup->popup;
		const int32_t height = popup->bounds.bottom - popup->bounds.top;
		tip.picture_key = groups[0].key;
		tip.picture = ui_test_texture(&fx->host, 64, 64, 0xFF228833u);
		ui_changed(&v.view, ID_ITEMS, items.p[0].key);
		ui_tooltip_refresh(&v.view, ID_ITEMS);
		minimap_tip_wait(fx, 0.0);
		popup = minimap_tip_popup(&fx->host);
		DD_EXPECT(t, popup != NULL);
		if (popup != NULL)
		{
			DD_EXPECT_EQ_U64(t, number, popup->popup);
			DD_EXPECT(t, popup->bounds.bottom - popup->bounds.top > height);
			DD_EXPECT(t, popup->bounds.left > (int32_t)x);
		}
	}
	DD_EXPECT_EQ_U64(t, 2, tip.map_queries);
	(void)ui_test_move(&fx->window, x, second);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.05);
	DD_EXPECT_EQ_U64(t, 2, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	minimap_tip_wait(fx, 0.06);
	expect_minimap_tip(t, fx, &tip, groups[1].key, UI_TOOLTIP_MINIMAP_SECTION);
	DD_EXPECT_EQ_U64(t, 3, tip.map_queries);
	(void)ui_test_move(&fx->window, x, tail);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 3, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);

	/* Enter, then press before dwell. No async refresh may reopen it during or after the drag. */
	(void)ui_test_move(&fx->window, x, first);
	DD_EXPECT(t, ui_test_down(&fx->window, x, first, UI_POINTER_LEFT, 1));
	(void)ui_test_move(&fx->window, x, tail);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 3, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	DD_EXPECT(t, scroll->offset.y > scroll->content.height * 0.4);
	DD_EXPECT(t, ui_test_up(&fx->window, x, tail, UI_POINTER_LEFT));
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 3, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);

	(void)ui_test_move(&fx->window, x, second);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, groups[1].key, UI_TOOLTIP_MINIMAP_SECTION);
	(void)ui_test_wheel(&fx->window, x, second, 0.0f, -120.0f);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 4, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);

	(void)ui_test_move(&fx->window, x, first);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, groups[0].key, UI_TOOLTIP_MINIMAP_SECTION);
	groups[0].key = 81;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 5, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	(void)ui_test_move(&fx->window, x, first);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, 81, UI_TOOLTIP_MINIMAP_SECTION);
	ui_test_resize(&fx->window, window_size(500, 400), 1.0f);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 6, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	const float new_x = v.tiles.control.bounds.x + (v.tiles.control.bounds.width + scroll->viewport.width) * 0.5f;
	(void)ui_test_move(&fx->window, new_x, first);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, 81, UI_TOOLTIP_MINIMAP_SECTION);
	groups[0].key = 82;
	ui_changed(&v.view, ID_ITEMS, 0);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 7, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	(void)ui_test_move(&fx->window, new_x, first);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, 82, UI_TOOLTIP_MINIMAP_SECTION);
	(void)ui_test_move(&fx->window, 60.0f, 240.0f);
	ui_tooltip_refresh(&v.view, ID_ITEMS);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_EQ_U64(t, 8, tip.map_queries);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);

	/* Rebinding in a query must not show the answer for the section the new binding replaced. */
	ui_section replacement_groups[3];
	memcpy(replacement_groups, groups, sizeof replacement_groups);
	replacement_groups[0].key = 83;
	ui_binding replacement = b;
	replacement.sections = replacement_groups;
	tip.replace_binding = &replacement;
	tip.replace_status = DD_REFUSED;
	const uint32_t opens = fx->host.popup_opens;
	(void)ui_test_move(&fx->window, new_x, first);
	minimap_tip_wait(fx, 0.11);
	DD_EXPECT_OK(t, tip.replace_status);
	DD_EXPECT_EQ_U64(t, 9, tip.map_queries);
	DD_EXPECT_EQ_U64(t, opens, fx->host.popup_opens);
	DD_EXPECT(t, minimap_tip_popup(&fx->host) == NULL);
	(void)ui_test_move(&fx->window, new_x, first);
	minimap_tip_wait(fx, 0.11);
	expect_minimap_tip(t, fx, &tip, 83, UI_TOOLTIP_MINIMAP_SECTION);
	ui_test_end(fx);
	free_items(t, items);
}

static void tiles_minimap_tooltip(dd_test* t)
{
	tiles_minimap_tip_run(t, UI_TILES_JUSTIFIED | UI_TILES_MINIMAP_TOOLTIP);
	tiles_minimap_tip_run(t, UI_TILES_GRID | UI_TILES_MINIMAP_TOOLTIP);
	tiles_minimap_tip_run(t, UI_TILES_JUSTIFIED);
}

static uint32_t tiles_unbind_on_close(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	if (e->type == UI_EV_CLOSED)
	{
		dd_test* t = ctx;
		DD_EXPECT(t, !ui_view_shown(view));
		ui_unbind(view, ID_ITEMS);
	}
	return UI_DEFAULT;
}

static void tiles_detached_binding(dd_test* t)
{
	static const ui_slot slots[] = {{.dock = UI_FILL}};
	static const uint16_t styles[] = {UI_TILES_JUSTIFIED, UI_TILES_JUSTIFIED | UI_TILES_MINIMAP_TOOLTIP};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(320, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	test_item item = {.key = 17, .width = 40, .height = 40};
	const ui_binding b = bind_items((test_item_slice){&item, 1}, no_order);
	ui_window_set_slots(fx->window.w, (ui_slot_list){slots, 1});
	for (size_t i = 0; i < sizeof styles / sizeof styles[0]; ++i)
	{
		tiles_view v;
		ui_def def[2];
		justified_tiles_view_init(&v, def, 2);
		def[1].style = styles[i];
		v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		DD_EXPECT_EQ_U64(t, 1, v.tiles.items.binding.count);
		DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, tiles_unbind_on_close, t));
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, NULL, NULL, NULL));
		DD_EXPECT_EQ_U64(t, 0, v.tiles.items.binding.count);
	}
	ui_test_end(fx);
}

static void tiles_dense_minimap(dd_test* t)
{
	test_item_slice items = make_items(t, 2000);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 300), 1.0f);
	tiles_view v;
	ui_def def[2];
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	justified_tiles_view_init(&v, def, 2);
	v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	const ld_rectf r = v.tiles.control.bounds;
	const float width = v.tiles.items.scroll.viewport.width;
	DD_EXPECT(t, width < r.width);
	const int32_t x = (int32_t)(r.x + (width + r.width) * 0.5f);
	const int32_t y = (int32_t)(r.y + r.height * 0.5f);
	const uint32_t a = ui_test_pixel(&fx->window, 0, x, y);
	const uint32_t b = ui_test_pixel(&fx->window, 0, x, y + 1);
	DD_EXPECT(t, a != b);
	DD_EXPECT_EQ_U64(t, a, ui_test_pixel(&fx->window, 0, x, y + 2));
	DD_EXPECT_EQ_U64(t, b, ui_test_pixel(&fx->window, 0, x, y + 3));
	ui_test_end(fx);
	free_items(t, items);
}

/* A justified row takes as many narrow pictures as fit across a wide window, past a hundred. */
static void tiles_justified_wide_row(dd_test* t)
{
	const uint32_t n = 300;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(3200, 600), 1.0f);
	tiles_view v;
	ui_def def[2];
	const ui_snapshot* s;
	uint32_t i;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	for (i = 0; i < n; ++i)
	{
		items.p[i].width = 10;
		items.p[i].height = 1000;
	}
	justified_tiles_view_init(&v, def, 3);
	v.tiles.zoom = 100.0f;
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		const ui_snapshot_node_list all = ui_snapshot_nodes(s);
		int32_t top = INT32_MIN;
		uint32_t in_row = 0;
		for (i = 0; i < (uint32_t)all.len; ++i)
		{
			if (all.p[i].role == UI_ROLE_LIST_ITEM)
			{
				if (top == INT32_MIN)
				{
					top = all.p[i].y;
				}
				in_row += all.p[i].y == top ? 1u : 0u;
			}
		}
		DD_EXPECT(t, in_row > 100u);
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

static void tiles_justified_layout(dd_test* t)
{
	const uint32_t n = 7;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 600), 1.0f);
	tiles_view v;
	ui_def def[2];
	const ui_snapshot* s;
	const ui_snapshot_node* nodes[7] = {0};
	uint32_t i;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	/* Row 0 candidates: 3:2, 2:3, 4:3, 3:2; trailing row: 1:1, 0:0 (unknown), 4:3 */
	items.p[0].width = 3000;
	items.p[0].height = 2000;
	items.p[1].width = 2000;
	items.p[1].height = 3000;
	items.p[2].width = 4000;
	items.p[2].height = 3000;
	items.p[3].width = 3000;
	items.p[3].height = 2000;
	items.p[4].width = 1000;
	items.p[4].height = 1000;
	items.p[5].width = 0;
	items.p[5].height = 0;
	items.p[6].width = 4000;
	items.p[6].height = 3000;

	justified_tiles_view_init(&v, def, 3);
	v.tiles.zoom = 100.0f;
	(void)ui_test_show(fx, &v.view);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);

	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node_list all = ui_snapshot_nodes(s);
		size_t found = 0;
		int32_t row0_y;
		int32_t row0_h;
		int32_t row1_h = 0;
		for (i = 0; i < (uint32_t)all.len; ++i)
		{
			if (all.p[i].role == UI_ROLE_LIST_ITEM && found < n)
			{
				nodes[found++] = &all.p[i];
			}
		}
		if (!DD_EXPECT_EQ_U64(t, n, found))
		{
			dd_block_free(&s->block, t->alloc);
			ui_test_end(fx);
			free_items(t, items);
			return;
		}
		row0_y = nodes[0]->y;
		row0_h = nodes[0]->height;
		DD_EXPECT_EQ_I64(t, 3, nodes[0]->x);
		DD_EXPECT_EQ_I64(t, 3, row0_y);
		DD_EXPECT_EQ_I64(t, 3, nodes[1]->x - nodes[0]->x - nodes[0]->width);
		/* Every known-aspect item keeps its aspect within tolerance, and row 0 shares one height. */
		for (i = 0; i < n; ++i)
		{
			if (nodes[i]->y == row0_y)
			{
				DD_EXPECT_EQ_I64(t, row0_h, nodes[i]->height);
			}
			else
			{
				row1_h = nodes[i]->height;
			}
			if (items.p[i].width > 0 && items.p[i].height > 0)
			{
				const double img_a = (double)items.p[i].width / (double)items.p[i].height;
				const double cell_a = (double)nodes[i]->width / (double)nodes[i]->height;
				const double max_a = img_a > cell_a ? img_a : cell_a;
				const double min_a = img_a < cell_a ? img_a : cell_a;
				DD_EXPECT(t, (1.0 - min_a / max_a) <= 0.06);
			}
		}
		/* Row 0 fills the width (800 - scroll_bar - gap). */
		{
			uint32_t last_row0 = 0;
			for (i = 0; i < n; ++i)
			{
				if (nodes[i]->y == row0_y)
				{
					last_row0 = i;
				}
			}
			DD_EXPECT(t, last_row0 >= 2);
			DD_EXPECT(t, nodes[last_row0]->x + nodes[last_row0]->width >= 740);
		}
		/* Trailing row is not taller than the row above it. */
		DD_EXPECT(t, row1_h > 0 && row1_h <= row0_h);
		/* Unknown-aspect item keeps nominal width (~160), not stretched to fill the row. */
		DD_EXPECT(t, nodes[5]->width >= 140 && nodes[5]->width <= 180);
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

typedef enum picture_reply_kind
{
	PICTURE_EMPTY,
	PICTURE_PENDING,
	PICTURE_DECLINED,
	PICTURE_NO_TEXTURE,
	PICTURE_NO_SIZE,
	PICTURE_READY,
} picture_reply_kind;

typedef struct picture_fallback_reply
{
	picture_reply_kind kind;
	uint32_t icon;
	draw_texture_ref thumbnail;
	ld_size wanted;
	uint64_t item;
	uint32_t control;
	uint32_t queries;
} picture_fallback_reply;

static uint32_t answer_picture_fallback(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	picture_fallback_reply* r = ctx;
	(void)view;
	if (e->type != UI_Q_PICTURE)
	{
		return UI_DEFAULT;
	}
	++r->queries;
	r->wanted = e->in.pixels;
	r->item = e->item;
	r->control = e->id;
	if (r->icon != 0)
	{
		ui_reply_picture_fallback_icon(reply, r->icon);
	}
	switch (r->kind)
	{
	case PICTURE_EMPTY: break;
	case PICTURE_PENDING: ui_reply_pending(reply); break;
	case PICTURE_DECLINED: return UI_DEFAULT;
	case PICTURE_NO_TEXTURE: ui_reply_picture(reply, (draw_texture_ref){0}, window_size(40, 20)); break;
	case PICTURE_NO_SIZE: ui_reply_picture(reply, r->thumbnail, window_size(40, 0)); break;
	case PICTURE_READY: ui_reply_picture(reply, r->thumbnail, window_size(40, 20)); break;
	}
	return UI_ANSWERED;
}

static void expect_picture_commands(dd_test* t, const ui_test_window* w, const ui_view* view,
                                    const picture_fallback_reply* r, draw_op expected, bool cut)
{
	const draw_list* list = NULL;
	for (size_t i = 0; i < w->last.layer_count; ++i)
	{
		if (w->last.layers[i].key == view->layer)
		{
			list = w->last.layers[i].list;
			break;
		}
	}
	if (!DD_EXPECT(t, list != NULL))
	{
		return;
	}
	const draw_cmd_view commands = draw_list_commands(list);
	uint32_t text = 0;
	uint32_t images = 0;
	uint32_t placeholders = 0;
	for (size_t i = 0; i < commands.len; ++i)
	{
		const draw_cmd* cmd = &commands.p[i];
		if (cmd->op == DRAW_OP_TEXT)
		{
			++text;
			const draw_text_layout* glyph = draw_text_layouts_get(&list->texts, cmd->p.text.layout);
			if (DD_EXPECT(t, glyph != NULL && glyph->glyphs.len == 1))
			{
				DD_EXPECT_EQ_U64(t, r->icon, glyph->glyphs.p[0].glyph);
				DD_EXPECT_NEAR(t, 1.0, (double)cmd->p.text.colour.r, 0.001);
				DD_EXPECT_NEAR(t, cut ? 128.0 / 255.0 : 1.0, (double)cmd->p.text.colour.a, 0.001);
				if (DD_EXPECT(t, i > 0 && i + 1 < commands.len && commands.p[i - 1].op == DRAW_OP_CLIP_PUSH &&
				                     commands.p[i + 1].op == DRAW_OP_CLIP_POP))
				{
					const ld_rect clip = commands.p[i - 1].p.clip.rect;
					DD_EXPECT_EQ_I64(t, 24, clip.right - clip.left);
					DD_EXPECT_EQ_I64(t, 22, clip.bottom - clip.top);
					DD_EXPECT_EQ_I64(t, clip.left + (24 - glyph->extent.width) / 2, cmd->p.text.origin.x);
					DD_EXPECT_EQ_I64(t, clip.top + (22 - glyph->extent.height) / 2, cmd->p.text.origin.y);
				}
			}
		}
		else if (cmd->op == DRAW_OP_IMAGE)
		{
			const draw_image_op image = cmd->p.image;
			++images;
			DD_EXPECT_EQ_U64(t, r->thumbnail.index, image.texture.index);
			DD_EXPECT_EQ_U64(t, r->thumbnail.generation, image.texture.generation);
			DD_EXPECT_EQ_I64(t, 24, image.dst.right - image.dst.left);
			DD_EXPECT_EQ_I64(t, 12, image.dst.bottom - image.dst.top);
			DD_EXPECT_NEAR(t, cut ? 0.45 : 1.0, (double)image.alpha, 0.001);
			DD_EXPECT_EQ_U64(t, DRAW_SAMPLER_BILINEAR, cmd->sampler);
		}
		else if (cmd->op == DRAW_OP_FILL_RECT && cmd->p.rect.colour.b == 1.0f && cmd->p.rect.colour.r == 0.0f &&
		         cmd->p.rect.colour.g == 0.0f)
		{
			const ld_rect rect = cmd->p.rect.rect;
			++placeholders;
			DD_EXPECT_EQ_I64(t, 22, rect.right - rect.left);
			DD_EXPECT_EQ_I64(t, 22, rect.bottom - rect.top);
			DD_EXPECT_NEAR(t, r->kind == PICTURE_PENDING ? 0.6 : 1.0, (double)cmd->p.rect.colour.a, 0.001);
		}
	}
	DD_EXPECT_EQ_U64(t, expected == DRAW_OP_TEXT ? 1 : 0, text);
	DD_EXPECT_EQ_U64(t, expected == DRAW_OP_IMAGE ? 1 : 0, images);
	DD_EXPECT_EQ_U64(t, expected == DRAW_OP_FILL_RECT ? 1 : 0, placeholders);
}

static void tiles_picture_fallback(dd_test* t)
{
	static const struct
	{
		picture_reply_kind kind;
		uint32_t icon;
		draw_op expected;
		bool cut;
		uint16_t style;
	} cases[] = {
		{PICTURE_EMPTY, 0xE101u, DRAW_OP_TEXT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_PENDING, 0xE102u, DRAW_OP_TEXT, true, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_NO_TEXTURE, 0xE103u, DRAW_OP_TEXT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_NO_SIZE, 0xE104u, DRAW_OP_TEXT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_READY, 0xE105u, DRAW_OP_IMAGE, true, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_PENDING, 0, DRAW_OP_FILL_RECT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_EMPTY, 0, DRAW_OP_FILL_RECT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_DECLINED, 0xE106u, DRAW_OP_FILL_RECT, false, UI_PICTURE_ICON_FALLBACK},
		{PICTURE_PENDING, 0xE107u, DRAW_OP_FILL_RECT, false, 0},
		{PICTURE_EMPTY, 0xE108u, DRAW_OP_FILL_RECT, false, 0},
	};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(320, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	tiles_view v;
	tiles_view_init(&v);
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	theme.raised = 0xFFFF0000u;
	theme.text_muted = 0xFF0000FFu;
	ui_window_set_theme(fx->window.w, &theme);
	picture_fallback_reply reply = {.thumbnail = ui_test_texture(&fx->host, 40, 20, 0xFF005500u)};
	fx->heard.answer = answer_picture_fallback;
	fx->heard.answer_ctx = &reply;
	ui_def rows[] = {
		{.kind = UI_ROW, .children = 1, .align = UI_ALIGN_CENTRE},
		{.kind = UI_PICTURE, .field = TEST_ITEM_ASPECT_FIELD, .width = 24, .height = 22},
	};
	const ui_template tpl = {rows, 2, 80, 34};
	test_item item = {.key = 1, .width = 40, .height = 40};
	ui_binding b = bind_items((test_item_slice){&item, 1}, no_order);
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		rows[1].style = cases[i].style;
		item.state = cases[i].cut ? UI_ITEM_CUT : 0;
		reply.kind = cases[i].kind;
		reply.icon = cases[i].icon;
		reply.queries = 0;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		DD_EXPECT(t, ui_test_frame(&fx->window));
		DD_EXPECT_EQ_U64(t, 1, reply.queries);
		DD_EXPECT_EQ_U64(t, ID_ITEMS, reply.control);
		DD_EXPECT_EQ_U64(t, item.key, reply.item);
		DD_EXPECT_EQ_I64(t, 24, reply.wanted.width);
		DD_EXPECT_EQ_I64(t, 22, reply.wanted.height);
		expect_picture_commands(t, &fx->window, &v.view, &reply, cases[i].expected, cases[i].cut);
	}
	ui_test_end(fx);
}

static uint32_t answer_stack(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	if (e->type != UI_Q_PICTURE)
	{
		return UI_DEFAULT;
	}
	picture_fallback_reply* r = ctx;
	r->queries = r->queries * 10 + e->in.stack.index + 1;
	r->wanted = e->in.stack.pixels;
	r->item = e->item;
	ui_reply_picture(reply, r->thumbnail, window_size(40, 40));
	return UI_ANSWERED;
}

static void list_picture_stack(dd_test* t)
{
	static const ui_def rows[] = {
		{.kind = UI_ROW, .children = 2, .pad = 4, .gap = 8, .align = UI_ALIGN_CENTRE},
		{.kind = UI_PICTURE, .style = UI_PICTURE_STACK, .field = 3, .height = 40},
		{.kind = UI_LABEL, .field = 2, .grow = 1},
	};
	static const ui_template tpl = {rows, 3, 0, 48};
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24},
		{.use = UI_USE_VALUE, .type = UI_TYPE_U32, .at = offsetof(test_item, width)},
	};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(208, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	list_view v;
	list_view_init(&v);
	picture_fallback_reply reply = {.thumbnail = ui_test_texture(&fx->host, 40, 40, 0xFF005500u)};
	fx->heard.answer = answer_stack;
	fx->heard.answer_ctx = &reply;
	ui_def defs[sizeof list_def / sizeof list_def[0]];
	memcpy(defs, list_def, sizeof defs);
	defs[1].style = UI_LIST_ROUNDED;
	v.view.def = defs;
	test_item item = {.key = 17, .name = "A very long sample name"};
	ui_binding b = bind_items((test_item_slice){&item, 1}, no_order);
	b.fields = fields;
	b.field_count = 3;
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	for (uint32_t n = 0; n <= 4; ++n)
	{
		item.width = n;
		reply.queries = 0;
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
		DD_EXPECT(t, ui_test_frame(&fx->window));
		DD_EXPECT_EQ_U64(t, n == 0 ? 0 : n == 1 ? 1 : n == 2 ? 12 : 123, reply.queries);
		if (n > 0)
		{
			DD_EXPECT_EQ_U64(t, 17, reply.item);
			DD_EXPECT_EQ_I64(t, 40, reply.wanted.width);
			DD_EXPECT_EQ_I64(t, 40, reply.wanted.height);
		}
		int32_t images = 0;
		bool ellipsis = false;
		for (size_t i = 0; i < fx->window.last.layer_count; ++i)
		{
			const draw_cmd_view cmds = draw_list_commands(fx->window.last.layers[i].list);
			for (size_t j = 0; j < cmds.len; ++j)
			{
				if (cmds.p[j].op == DRAW_OP_IMAGE)
				{
					const draw_image_op image = cmds.p[j].p.image;
					DD_EXPECT_EQ_I64(t, 4 + images * 20, image.dst.left);
					DD_EXPECT_EQ_I64(t, 40, image.dst.right - image.dst.left);
					DD_EXPECT_EQ_I64(t, 6, image.radius);
					++images;
				}
				else if (cmds.p[j].op == DRAW_OP_TEXT)
				{
					const draw_list* list = fx->window.last.layers[i].list;
					const draw_text_layout* layout = draw_text_layouts_get(&list->texts, cmds.p[j].p.text.layout);
					ellipsis = layout != NULL && layout->glyphs.len != 0 &&
					           layout->glyphs.p[layout->glyphs.len - 1].glyph == 0x2026;
				}
			}
		}
		DD_EXPECT_EQ_I64(t, n > 3 ? 3 : (int32_t)n, images);
		if (n == 3)
		{
			DD_EXPECT(t, ellipsis);
		}
	}
	ui_test_end(fx);
}

typedef struct titled_item
{
	uint64_t key;
	char title[8];
	char name[8];
} titled_item;

/* A centred column centres what a record has: a blank title takes no line, so the name stands in the middle. */
static void list_centred_blank_label(dd_test* t)
{
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(titled_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(titled_item, name), .size = 8},
		{.use = UI_USE_SUBTITLE, .type = UI_TYPE_CHARS, .at = offsetof(titled_item, title), .size = 8},
	};
	static const ui_def rows[] = {
		{.kind = UI_COLUMN, .children = 2, .align = UI_JUSTIFY_CENTRE},
		{.kind = UI_LABEL, .field = 3},
		{.kind = UI_LABEL, .field = 2},
	};
	static const ui_template tpl = {rows, 3, 0, 48};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(208, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	list_view v;
	list_view_init(&v);
	titled_item items[] = {{.key = 1, .name = "a"}, {.key = 2, .title = "T", .name = "b"}};
	ui_binding b = bind_items((test_item_slice){0}, no_order);
	b.records = items;
	b.count = 2;
	b.stride = sizeof items[0];
	b.fields = fields;
	b.field_count = 3;
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	double y[3] = {0};
	size_t count = 0;
	for (size_t i = 0; i < fx->window.last.layer_count; ++i)
	{
		const draw_cmd_view cmds = draw_list_commands(fx->window.last.layers[i].list);
		for (size_t j = 0; j < cmds.len; ++j)
		{
			if (cmds.p[j].op == DRAW_OP_TEXT)
			{
				if (count < 3)
				{
					y[count] = (double)cmds.p[j].p.text.origin.y;
				}
				++count;
			}
		}
	}
	DD_EXPECT_EQ_U64(t, 3, count);
	DD_EXPECT(t, y[1] < y[2]);
	DD_EXPECT_NEAR(t, y[0] + 48.0, (y[1] + y[2]) * 0.5, 1.0);
	ui_test_end(fx);
}

static void list_disclosure(dd_test* t)
{
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(test_item, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(test_item, name), .size = 24},
		{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(test_item, width)},
		{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(test_item, done)},
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(test_item, state)},
	};
	static const ui_def rows[] = {
		{.kind = UI_ROW, .children = 2, .pad_x = 4, .gap = 8},
		{.kind = UI_ICON, .field = 3},
		{.kind = UI_LABEL, .field = 2, .grow = 1},
	};
	static const ui_template tpl = {rows, 3, 0, 32};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(208, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	list_view v;
	list_view_init(&v);
	ui_def defs[sizeof list_def / sizeof list_def[0]];
	memcpy(defs, list_def, sizeof defs);
	defs[1].style = UI_LIST_ROUNDED | UI_LIST_DISCLOSURE;
	v.view.def = defs;
	test_item item = {.key = 17, .name = "Family", .width = 0xE101u, .done = 1, .state = UI_ITEM_EXPANDED};
	ui_binding b = bind_items((test_item_slice){&item, 1}, no_order);
	b.fields = fields;
	b.field_count = sizeof fields / sizeof fields[0];
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	(void)ui_test_click(&fx->window, 12, 16);
	const ui_test_heard* collapse = ui_test_last(&fx->heard, UI_EV_COLLAPSE);
	DD_EXPECT(t, collapse != NULL && collapse->item == item.key);
	item.state = 0;
	ui_changed(&v.view, ID_ITEMS, item.key);
	(void)ui_test_click(&fx->window, 12, 16);
	const ui_test_heard* expand = ui_test_last(&fx->heard, UI_EV_EXPAND);
	DD_EXPECT(t, expand != NULL && expand->item == item.key);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_SELECT) == NULL);
	(void)ui_test_click(&fx->window, 60, 16);
	DD_EXPECT(t, (item.state & UI_ITEM_SELECTED) != 0);
	ui_test_end(fx);
}

static void tiles_overlay_captions(dd_test* t)
{
	static const ui_def picture_rows[] = {
		{.kind = UI_COLUMN, .children = 1, .align = UI_ALIGN_STRETCH},
		{.kind = UI_PICTURE, .grow = 1, .field = TEST_ITEM_ASPECT_FIELD},
	};
	static const ui_template picture = {picture_rows, 2, 100, 100};
	test_item_slice items = make_items(t, 2);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 480), 1.0f);
	tiles_view v;
	ui_def def[2];
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}

	items.p[0].width = items.p[0].height = 40;
	items.p[1].width = items.p[1].height = 0;
	justified_tiles_view_init(&v, def, 3);
	def[1].flags |= UI_TILE_CAPTIONS;
	ui_binding b = bind_items(items, no_order);
	b.templates = &picture;
	b.template_count = 1;
	fx->heard.picture = ui_test_texture(&fx->host, 40, 40, 0xFFFF0000u);
	fx->heard.picture_size = window_size(40, 40);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);

	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, s != NULL))
	{
		const ui_snapshot_node* photo = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00000");
		const ui_snapshot_node* other = ui_test_node(s, UI_ROLE_LIST_ITEM, "item 00001");
		if (DD_EXPECT(t, photo != NULL && other != NULL))
		{
			const int32_t x = photo->x + 4;
			const int32_t y = photo->y + photo->height - 5;
			const int32_t top = photo->y + 6;
			const int32_t edge = photo->x + photo->width / 2;
			const int32_t other_x = other->x + other->width / 2;
			const int32_t other_y = other->y + other->height - 5;
			DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, x, y));
			DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, edge, photo->y));
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, other_x, other_y) != 0xFFFF0000u);

			(void)ui_test_move(&fx->window, (float)x, (float)top);
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, x, y) != 0xFFFF0000u);
			DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, x, top));

			(void)ui_test_click(&fx->window, (float)x, (float)top);
			(void)ui_test_move(&fx->window, 620.0f, 450.0f);
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, x, y) != 0xFFFF0000u);
			DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, x, top));
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, edge, photo->y) != 0xFFFF0000u);

			ui_test_activate(&fx->window, false);
			(void)ui_test_frame(&fx->window);
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, edge, photo->y) != 0xFFFF0000u);
			DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, edge, top));
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

static void tiles_justified_navigation(dd_test* t)
{
	const uint32_t n = 24;
	test_item_slice items = make_items(t, n);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, 400), 1.0f);
	tiles_view v;
	ui_def def[2];
	const ui_snapshot* s;
	const ui_snapshot_node* row0_first = NULL;
	const ui_snapshot_node* row1_first = NULL;
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	for (uint32_t i = 0; i < n; ++i)
	{
		items.p[i].width = (i % 2u == 0) ? 3000u : 2000u;
		items.p[i].height = (i % 2u == 0) ? 2000u : 3000u;
	}
	justified_tiles_view_init(&v, def, 0);
	v.tiles.zoom = 100.0f;
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);

	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node_list all = ui_snapshot_nodes(s);
		for (size_t i = 0; i < all.len; ++i)
		{
			if (all.p[i].role == UI_ROLE_LIST_ITEM)
			{
				if (row0_first == NULL)
				{
					row0_first = &all.p[i];
				}
				else if (all.p[i].y > row0_first->y && row1_first == NULL)
				{
					row1_first = &all.p[i];
					break;
				}
			}
		}
		if (DD_EXPECT(t, row0_first != NULL && row1_first != NULL))
		{
			click_with(&fx->window,
			           (ld_pointf){(float)row0_first->x + (float)row0_first->width * 0.5f,
			                       (float)row0_first->y + (float)row0_first->height * 0.5f},
			           0);
			DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0);
			DD_EXPECT_EQ_U64(t, 2, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0);
			DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_DOWN, 0);
			DD_EXPECT_EQ_U64(t, row1_first->key, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_UP, 0);
			DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_END, 0);
			DD_EXPECT_EQ_U64(t, n, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_HOME, 0);
			DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_PAGE_DOWN, 0);
			DD_EXPECT(t, v.tiles.items.focus > 1);
			(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_PAGE_UP, 0);
			DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

/* Pictures that fit beside the scroll bar and overflow without it: the bar stays, and the layout is the same from one
   frame to the next, whatever asks for it. */
static void tiles_justified_bar_settles(dd_test* t)
{
	uint32_t held = 0;
	for (int32_t height = 560; height <= 800; height += 4)
	{
		test_item_slice items = make_items(t, 10);
		ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(800, height), 1.0f);
		tiles_view v;
		ui_def def[2];
		if (fx == NULL || items.p == NULL)
		{
			ui_test_end(fx);
			free_items(t, items);
			return;
		}
		for (size_t i = 0; i < items.len; ++i)
		{
			items.p[i].width = 3000;
			items.p[i].height = 2000;
		}
		justified_tiles_view_init(&v, def, 4);
		v.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;
		(void)ui_test_show(fx, &v.view);
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
		(void)ui_test_frame(&fx->window);
		const double extent = v.tiles.items.scroll.content.height;
		const float width = v.tiles.rows_width;
		const bool fits = width < v.tiles.rows_full_width && extent <= (double)v.tiles.rows_area_height;
		held += fits ? 1u : 0u;
		for (int i = 0; i < 4; ++i)
		{
			(void)ui_test_move(&fx->window, 100.0f + (float)i * 40.0f, 100.0f);
			DD_EXPECT_NEAR(t, (double)width, (double)v.tiles.rows_width, 0.01);
			ui_update(&v.view, ID_ITEMS);
			(void)ui_test_frame(&fx->window);
			DD_EXPECT_NEAR(t, (double)width, (double)v.tiles.rows_width, 0.01);
			DD_EXPECT_NEAR(t, extent, v.tiles.items.scroll.content.height, 0.01);
		}
		ui_test_end(fx);
		free_items(t, items);
	}
	DD_EXPECT(t, held != 0);
}

/* A row brought into view upwards comes to rest under the headings pinned over its section, not behind them. */
static void tiles_reveal_under_pinned(dd_test* t)
{
	test_item_slice items = make_items(t, 60);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(420, 300), 1.0f);
	tiles_view v;
	ui_def def[2];
	static const ui_def row[] = {{.kind = UI_ROW, .children = 1}, {.kind = UI_LABEL, .field = 2, .grow = 1}};
	static const ui_template tpl = {.def = row, .count = 2, .width = 100, .height = 28};
	static const ui_tiles_detail_column name = {.key = 31, .field = 2, .children = 1, .min_width = 60, .weight = 1};
	static const ui_tiles_details pinned = {.columns = &name,
	                                        .count = 1,
	                                        .height = 28,
	                                        .flags = UI_TILES_DETAILS_PINNED | UI_TILES_DETAILS_WEIGHTED};
	const ui_section group = {.count = 60,
	                          .key = 21,
	                          .title = DD_STR("Pinned"),
	                          .detail_template = 1,
	                          .details = &pinned};
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	justified_tiles_view_init(&v, def, 3);
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	ui_binding b = bind_items(items, no_order);
	ui_field fields[4];
	memcpy(fields, item_fields, sizeof fields);
	fields[1].text = dd_string_cstr("Name");
	b.fields = fields;
	b.sections = &group;
	b.section_count = 1;
	b.templates = &tpl;
	b.template_count = 1;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, b));
	(void)ui_test_frame(&fx->window);
	ui_focus(&v.view, ID_ITEMS);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	ui_test_advance(&fx->window, 1.0);
	(void)ui_test_frame(&fx->window);
	for (int i = 0; i < 20; ++i)
	{
		(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
		ui_test_advance(&fx->window, 1.0);
		(void)ui_test_frame(&fx->window);
	}
	DD_EXPECT_EQ_U64(t, 40, v.tiles.items.focus);
	const ui_snapshot_node heading = detail_node(fx, UI_ROLE_COLUMN_HEADER, 31);
	const ui_snapshot_node at = detail_node(fx, UI_ROLE_LIST_ITEM, 40);
	DD_EXPECT(t, heading.key != 0 && at.key != 0);
	DD_EXPECT(t, at.y >= heading.y + heading.height);
	ui_test_end(fx);
	free_items(t, items);
}

typedef struct spin_view
{
	ui_view view;
	ui_number_state number;
} spin_view;

/* The application's update while a spin button is held - an answer to the change itself - neither stops the repeat nor
   loses the commit. */
static void number_update_while_held(dd_test* t)
{
	static const ui_def spin_def[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_NUMBER,
	     .id = ID_ITEMS,
	     .state = offsetof(spin_view, number),
	     .align = UI_ALIGN_START,
	     .width = 120,
	     .min = 0,
	     .max = 100,
	     .step = 1,
	     .text = DD_STR("Count")},
	};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(320, 200), 1.0f);
	spin_view v;
	if (fx == NULL)
	{
		return;
	}
	memset(&v, 0, sizeof v);
	view_init(&v.view, (def_list){spin_def, sizeof spin_def / sizeof spin_def[0]}, (uint32_t)sizeof v, "spin");
	(void)ui_test_show(fx, &v.view);
	ui_test_activate(&fx->window, true);
	(void)ui_test_frame(&fx->window);
	const ld_rectf r = ui_test_rect(&v.view, ID_ITEMS);
	const ld_pointf up = point(r.x + r.width - 8.0f, r.y + r.height * 0.25f);
	(void)ui_test_move(&fx->window, up.x, up.y);
	(void)ui_test_down(&fx->window, up.x, up.y, UI_POINTER_LEFT, 1);
	DD_EXPECT_NEAR(t, 1.0, v.number.value, 0.001);
	ui_update(&v.view, ID_ITEMS);
	ui_test_advance(&fx->window, 0.5);
	ui_test_advance(&fx->window, 0.1);
	DD_EXPECT(t, v.number.value >= 3.0);
	(void)ui_test_up(&fx->window, up.x, up.y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

/* ---- The suites ----------------------------------------------------------------------------------------------- */

static const dd_test_case items_cases[] = {
	{"bind_checks", bind_checks},
	{"bind_over_freed_records", bind_over_freed_records},
	{"selection_through_sort", selection_through_sort},
	{"selection_hidden_by_filter", selection_hidden_by_filter},
	{"rename", list_rename},
	{"type_ahead_too_long", list_type_ahead_too_long},
	{"tree_layout_refused", tree_layout_refused},
	{"number_update_while_held", number_update_while_held},
	{"snapshot_and_agent", snapshot_and_agent},
};

static void tiles_strip_center(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_TILES, .id = ID_ITEMS, .style = UI_TILES_STRIP, .gap = 3, .state = offsetof(tiles_view, tiles)},
	};
	tiles_view v = {0};
	test_item_slice items = make_items(t, 40);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(420, 80), 1.0f);
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	view_init(&v.view, (def_list){def, sizeof def / sizeof def[0]}, (uint32_t)sizeof v, "filmstrip");
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	ui_test_activate(&fx->window, true);
	(void)ui_test_frame(&fx->window);
	const uint32_t small = v.tiles.items.shown;
	const float width = v.tiles.tile.width;
	/* The fourth tile would leave only a sliver in the right margin. */
	DD_EXPECT_EQ_U64(t, 3, small);
	click_with(&fx->window, (ld_pointf){415.0f, 40.0f}, 0);
	DD_EXPECT(t, v.tiles.items.focus != 4);
	click_with(&fx->window, (ld_pointf){210.0f, 40.0f}, 0);
	DD_EXPECT_EQ_U64(t, 1, v.tiles.items.focus);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, 40, v.tiles.items.focus);
	(void)ui_test_key(&fx->window, UI_KEY_LEFT, 0);
	DD_EXPECT_EQ_U64(t, 39, v.tiles.items.focus);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 40, v.tiles.items.focus);

	ui_window_resize(fx->window.w, window_size(420, 156), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.tiles.tile.width > width && v.tiles.items.shown < small);
	const ui_snapshot* snap = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, snap != NULL))
	{
		const ui_snapshot_node* last = ui_test_node(snap, UI_ROLE_LIST_ITEM, "item 00039");
		const ui_snapshot_node* prev = ui_test_node(snap, UI_ROLE_LIST_ITEM, "item 00038");
		if (DD_EXPECT(t, last != NULL && prev != NULL && (last->state & UI_STATE_OFFSCREEN) == 0 &&
		                     (prev->state & UI_STATE_OFFSCREEN) == 0))
		{
			DD_EXPECT_NEAR(t, 210.0, last->x + 0.5 * last->width, 1.0);
			DD_EXPECT(t, prev->x < last->x && prev->y == last->y && prev->height == last->height);
		}
		dd_block_free(&snap->block, t->alloc);
	}
	ui_test_end(fx);
	free_items(t, items);
}

static const dd_test_case tiles_cases[] = {
	{"hundred_thousand", tiles_hundred_thousand},
	{"keyboard", tiles_keyboard},
	{"band", tiles_band},
	{"gallery_selection", tiles_gallery_selection},
	{"band_second_button", tiles_band_second_button},
	{"band_scroll_range", tiles_band_scroll_range},
	{"justified_bar_settles", tiles_justified_bar_settles},
	{"reveal_under_pinned", tiles_reveal_under_pinned},
	{"drop", tiles_drop},
	{"sections_minimap", tiles_sections_minimap},
	{"pictures", tiles_pictures},
	{"overlay_captions", tiles_overlay_captions},
	{"picture_fallback", tiles_picture_fallback},
	{"justified_layout", tiles_justified_layout},
	{"justified_wide_row", tiles_justified_wide_row},
	{"adaptive_minimap", tiles_adaptive_minimap},
	{"minimap_tooltip", tiles_minimap_tooltip},
	{"detached_binding", tiles_detached_binding},
	{"dense_minimap", tiles_dense_minimap},
	{"section_actions_and_details", tiles_section_actions_and_details},
	{"detail_columns", tiles_detail_columns},
	{"static_heading", tiles_static_heading},
	{"justified_navigation", tiles_justified_navigation},
	{"strip_center", tiles_strip_center},
};

static void list_shared_rail(dd_test* t)
{
	typedef struct
	{
		ui_view view;
		ui_split_state split;
		ui_list_state list;
		ui_box_state right;
	} rail_view;
	static const ui_def def[] = {
		{.kind = UI_SPLIT, .children = 2, .state = offsetof(rail_view, split)},
		{.kind = UI_COLUMN, .children = 2, .pad = 8},
		{.kind = UI_SPACER, .height = 20},
		{.kind = UI_LIST, .id = ID_ITEMS, .grow = 1, .flags = UI_SCROLL_SPLIT_RAIL, .state = offsetof(rail_view, list)},
		{.kind = UI_COLUMN, .state = offsetof(rail_view, right)},
	};
	rail_view v = {0};
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(500, 200), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	test_item_slice items = make_items(t, 40);
	v.view.def = def;
	v.view.count = (uint32_t)(sizeof def / sizeof def[0]);
	v.view.size = (uint32_t)sizeof v;
	v.view.name = dd_string_cstr("list rail");
	v.split.position = 160.0f;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	const float half = (v.right.control.bounds.x - 160.0f) * 0.5f;
	DD_EXPECT(t, ui_test_drag(&fx->window, point(160.0f + half, 65), point(190.0f + half, 65), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 190.0 + (double)half * 2.0, (double)v.right.control.bounds.x, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.list.items.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_click(&fx->window, 190.0f + half, 190));
	DD_EXPECT_NEAR(t, (200.0 - 28.0) * 0.9, (double)v.list.items.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 50, 140, 0, -180));
	DD_EXPECT_NEAR(t, 0.0, (double)v.list.items.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, point(190.0f + half, 105), point(235.0f + half, 220), 3));
	DD_EXPECT_NEAR(t, (double)(v.list.items.scroll.content.height - (double)v.list.items.scroll.viewport.height),
	               (double)v.list.items.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 190.0, (double)v.split.position, 0.01);
	ui_unbind(&v.view, ID_ITEMS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_drag(&fx->window, point(190.0f + half, 190), point(215.0f + half, 190), 3));
	DD_EXPECT_NEAR(t, 215.0, (double)v.split.position, 0.01);
	ui_test_end(fx);
	free_items(t, items);
}

static void table_and_history_rails(dd_test* t)
{
	typedef struct
	{
		ui_view view;
		ui_split_state split;
		ui_box_state root;
		ui_box_state footer;
		ui_table_state table;
		ui_list_state list;
	} rail_view;
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_LEFT, .split = {.initial = 180, .min = 64}}};
	static const ui_def table[] = {
		{.kind = UI_SPLIT, .children = 2, .state = offsetof(rail_view, split)},
		{.kind = UI_TABLE, .id = ID_ITEMS, .flags = UI_SCROLL_SPLIT_RAIL, .state = offsetof(rail_view, table)},
		{.kind = UI_COLUMN},
	};
	static const ui_def list[] = {
		{.kind = UI_COLUMN, .children = 3, .state = offsetof(rail_view, root)},
		{.kind = UI_SPACER, .height = 40},
		{.kind = UI_LIST, .id = ID_ITEMS, .grow = 1, .flags = UI_SCROLL_SPLIT_RAIL, .state = offsetof(rail_view, list)},
		{.kind = UI_COLUMN, .height = 36, .state = offsetof(rail_view, footer)},
	};
	static const ui_def covered[] = {
		{.kind = UI_SPLIT, .children = 2, .state = offsetof(rail_view, split)},
		{.kind = UI_DOCK, .children = 2},
		{.kind = UI_TABLE,
	     .id = ID_ITEMS,
	     .dock = UI_FILL,
	     .flags = UI_SCROLL_SPLIT_RAIL,
	     .state = offsetof(rail_view, table)},
		{.kind = UI_COLUMN, .dock = UI_OVER, .flags = UI_HIDDEN, .state = offsetof(rail_view, footer)},
		{.kind = UI_COLUMN},
	};
	for (int kind = 0; kind < 3; ++kind)
	{
		const bool docked = kind == 1;
		rail_view v = {0};
		ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(640, 400), 1.0f);
		if (fx == NULL)
		{
			return;
		}
		test_item_slice items = make_items(t, 60);
		view_init(&v.view,
		          docked      ? (def_list){list, 4}
		          : kind == 2 ? (def_list){covered, 5}
		                      : (def_list){table, 3},
		          (uint32_t)sizeof v, "shared rail");
		if (docked)
		{
			ui_window_set_slots(fx->window.w, (ui_slot_list){slots, 1});
			DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 1, &v.view, ui_test_record, &fx->heard));
		}
		else
		{
			v.split.position = 180.0f;
			DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
		}
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
		(void)ui_test_frame(&fx->window);
		const ui_scroller* scroll = docked ? &v.list.items.scroll : &v.table.items.scroll;
		DD_EXPECT(t, ui_test_drag(&fx->window, point(186, 159), point(216, 159), 3));
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_NEAR(t, 210.0, (double)(docked ? ui_window_slot_size(fx->window.w, 1) : v.split.position), 0.01);
		DD_EXPECT_NEAR(t, 0.0, (double)scroll->offset.y, 0.01);
		if (docked)
		{
			DD_EXPECT_NEAR(t, 364.0, (double)v.footer.control.bounds.y, 0.01);
			DD_EXPECT_NEAR(t, 324.0, (double)v.list.control.bounds.height, 0.01);
		}
		DD_EXPECT(t, ui_test_down(&fx->window, 216, 172, UI_POINTER_LEFT, 1));
		DD_EXPECT(t, ui_test_input(&fx->window, &(ui_input){.kind = UI_IN_CAPTURE_LOST}));
		(void)ui_test_move(&fx->window, 216, 290);
		DD_EXPECT_NEAR(t, 0.0, (double)scroll->offset.y, 0.01);
		DD_EXPECT(t, ui_test_drag(&fx->window, point(216, 161), point(260, 450), 3));
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, scroll->offset.y > 0.0);
		DD_EXPECT_NEAR(t, (double)(scroll->content.height - (double)scroll->viewport.height), (double)scroll->offset.y,
		               0.01);
		DD_EXPECT_NEAR(t, 210.0, (double)(docked ? ui_window_slot_size(fx->window.w, 1) : v.split.position), 0.01);
		ui_unbind(&v.view, ID_ITEMS);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, ui_test_drag(&fx->window, point(216, 350), point(236, 350), 3));
		DD_EXPECT_NEAR(t, 230.0, (double)(docked ? ui_window_slot_size(fx->window.w, 1) : v.split.position), 0.01);
		ui_test_end(fx);
		free_items(t, items);
	}
}

static void list_scrolls_with_its_parent(dd_test* t)
{
	typedef struct nested_list_view
	{
		ui_view view;
		ui_scroll_state scroll;
		ui_list_state list;
	} nested_list_view;
	static const ui_def def[] = {
		{.kind = UI_SCROLL, .children = 1, .state = offsetof(nested_list_view, scroll)},
		{.kind = UI_COLUMN, .children = 3},
		{.kind = UI_SPACER, .height = 40},
		{.kind = UI_LIST, .id = ID_ITEMS, .flags = UI_SCROLL_CONTENT, .state = offsetof(nested_list_view, list)},
		{.kind = UI_SPACER, .height = 60},
	};
	nested_list_view v = {0};
	test_item_slice items = make_items(t, 40);
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(300, 180), 1.0f);
	if (fx == NULL || items.p == NULL)
	{
		ui_test_end(fx);
		free_items(t, items);
		return;
	}
	v.view.def = def;
	v.view.count = (uint32_t)(sizeof def / sizeof def[0]);
	v.view.size = (uint32_t)sizeof v;
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_items(items, no_order)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.list.control.bounds.height > 180.0f);
	DD_EXPECT_NEAR(t, (double)(v.list.control.bounds.height + 100.0f), (double)v.scroll.scroll.content.height, 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 50.0f, 100.0f, 0.0f, 80.0f));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 80.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.list.items.scroll.offset.y, 0.01);
	ui_reveal(&v.view, ID_ITEMS, 40);
	(void)ui_test_frame(&fx->window);
	const ui_snapshot* snap = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, snap != NULL))
	{
		const ui_snapshot_node* last = ui_test_node(snap, UI_ROLE_LIST_ITEM, "item 00039");
		DD_EXPECT(t, last != NULL && (last->state & UI_STATE_OFFSCREEN) == 0);
		dd_block_free(&snap->block, t->alloc);
	}
	ui_unbind(&v.view, ID_ITEMS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.list.control.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_test_end(fx);
	free_items(t, items);
}

static void tree_scrolls_with_its_parent(dd_test* t)
{
	typedef struct nested_tree_view
	{
		ui_view view;
		ui_scroll_state scroll;
		ui_list_state tree;
	} nested_tree_view;
	static const ui_def def[] = {
		{.kind = UI_SCROLL, .children = 1, .state = offsetof(nested_tree_view, scroll)},
		{.kind = UI_COLUMN, .children = 3},
		{.kind = UI_SPACER, .height = 40},
		{.kind = UI_LIST,
	     .id = ID_ITEMS,
	     .style = UI_LIST_TREE,
	     .flags = UI_SCROLL_CONTENT,
	     .state = offsetof(nested_tree_view, tree)},
		{.kind = UI_SPACER, .height = 60},
	};
	nested_tree_view v = {0};
	tree_rec recs[40];
	ui_test_fixture* fx = ui_test_begin(t, NULL, window_size(300, 180), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	tree_set(&recs[0], 1, UINT32_MAX, 1, "Metadata");
	for (uint32_t i = 1; i < 40; ++i)
	{
		tree_set(&recs[i], (uint64_t)i + 1, 0, 0, i == 39 ? "Last field" : "Field");
	}
	view_init(&v.view, (def_list){def, sizeof def / sizeof def[0]}, (uint32_t)sizeof v, "nested tree");
	DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
	const uint32_t fields = (uint32_t)(sizeof tree_fields / sizeof tree_fields[0]);
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_ITEMS, bind_tree((tree_rec_slice){recs, 40}, fields)));
	(void)ui_test_frame(&fx->window);
	const float row = v.tree.control.bounds.height;
	DD_EXPECT(t, row > 0 && row < 180);
	ui_action action = {.kind = UI_DO_EXPAND, .view = v.view.index, .id = ID_ITEMS, .key = 1};
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &action));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)(row * 40.0f + 100.0f), (double)v.scroll.scroll.content.height, 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 50.0f, 100.0f, 0.0f, 80.0f));
	DD_EXPECT_NEAR(t, 80.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.tree.items.scroll.offset.y, 0.01);
	ui_reveal(&v.view, ID_ITEMS, 40);
	const ui_snapshot* snap = ui_test_snapshot(&fx->window);
	if (DD_EXPECT(t, snap != NULL))
	{
		const ui_snapshot_node* last = ui_test_node(snap, UI_ROLE_TREE_ITEM, "Last field");
		DD_EXPECT(t, last != NULL && (last->state & UI_STATE_OFFSCREEN) == 0);
		dd_block_free(&snap->block, t->alloc);
	}
	action.kind = UI_DO_COLLAPSE;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &action));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_test_end(fx);
}

static const dd_test_case rows_cases[] = {
	{"tree_expanding", tree_expanding},
	{"tree_value_expanding", tree_value_expanding},
	{"table_section_icons", table_section_icons},
	{"table_first_column_icon", table_first_column_icon},
	{"table_columns", table_columns},
	{"table_tree", table_tree},
	{"tree_shares_the_slot_rail", tree_shares_the_slot_rail},
	{"properties_packed", properties_packed},
	{"properties_inline", properties_inline},
	{"list_templates", list_templates},
	{"list_picture_stack", list_picture_stack},
	{"list_centred_blank_label", list_centred_blank_label},
	{"list_disclosure", list_disclosure},
	{"list_template_auto_height", list_template_auto_height},
	{"list_links", list_links},
	{"list_shared_rail", list_shared_rail},
	{"table_and_history_rails", table_and_history_rails},
	{"list_scrolls_with_its_parent", list_scrolls_with_its_parent},
	{"tree_scrolls_with_its_parent", tree_scrolls_with_its_parent},
};

static const dd_test_suite items_suite = {"collections", items_cases, sizeof items_cases / sizeof items_cases[0]};
static const dd_test_suite tiles_suite = {"collections_tiles", tiles_cases, sizeof tiles_cases / sizeof tiles_cases[0]};
static const dd_test_suite rows_suite = {"collections_rows", rows_cases, sizeof rows_cases / sizeof rows_cases[0]};

const dd_test_suite* const* ui_family_collections_suites(size_t* count)
{
	static const dd_test_suite* const suites[] = {&items_suite, &tiles_suite, &rows_suite};
	*count = sizeof suites / sizeof suites[0];
	return suites;
}

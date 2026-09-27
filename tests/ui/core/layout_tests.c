// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the layout suite - rows that grow, gap and align, columns that justify, grids, docks, splits, switches,
// scrolls the wheel moves and reveal, repeats over a block's array, and a hidden control giving up its room.

#include "core_tests.h"

enum
{
	ID_ROW = 10,
	ID_B1,
	ID_B2,
	ID_B3,
	ID_B4,
	ID_B5,
	ID_B6,
	ID_B7,
	ID_SPLIT = 30,
	ID_SWITCH,
	ID_SCROLL,
	ID_REPEAT,
	ID_ELEMENT,
	ID_ELEMENT_LABEL,
	ID_L1,
	ID_L2
};

static ui_test_fixture* begin(dd_test* t, core_view* v, ui_def_list defs, int32_t w, int32_t h)
{
	core_view_init(v, defs, "layout");
	return core_begin(t, NULL, &v->view, w, h);
}

static void test_row_grow_and_gap(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_ROW,
	     .children = 3,
	     .id = ID_ROW,
	     .height = 50,
	     .pad = 5,
	     .gap = 10,
	     .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .height = 20,
	     .grow = 1,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 50,
	     .align = UI_ALIGN_STRETCH,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 5), 600, 400);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 600.0, (double)(core_bounds(&v.box[0]).width), 0.01);
	DD_EXPECT_NEAR(t, 50.0, (double)(core_bounds(&v.box[0]).height), 0.01);
	DD_EXPECT_NEAR(t, 5.0, (double)(core_bounds(&v.box[1]).x), 0.01);
	DD_EXPECT_NEAR(t, 100.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, 115.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	DD_EXPECT_NEAR(t, 600.0 - 10.0 - 150.0 - 20.0, (double)(core_bounds(&v.box[2]).width), 0.01);
	DD_EXPECT_NEAR(t, 600.0 - 5.0 - 50.0, (double)(core_bounds(&v.box[3]).x), 0.01);
	/* Across a row a child is centred, unless it stretches. */
	DD_EXPECT_NEAR(t, 15.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	DD_EXPECT_NEAR(t, 5.0, (double)(core_bounds(&v.box[3]).y), 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)(core_bounds(&v.box[3]).height), 0.01);
	/* A hidden child gives up its room: the one that grows takes it. */
	ui_show(&v.view, ID_B1, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, 5.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	DD_EXPECT_NEAR(t, 600.0 - 10.0 - 50.0 - 10.0, (double)(core_bounds(&v.box[2]).width), 0.01);
	ui_show(&v.view, ID_B1, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 115.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	ui_test_end(fx);
}

/* A stretched child fills the room across its parent up to its own greatest size there: a row's height, a column's
   width. */
static void test_stretch_stops_at_the_greatest_size(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_ROW, .children = 1, .id = ID_ROW, .height = 50, .pad = 5, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 50,
	     .max_height = 12,
	     .align = UI_ALIGN_STRETCH,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .height = 20,
	     .max_width = 30,
	     .align = UI_ALIGN_STRETCH,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 4), 400, 300);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 12.0, (double)(core_bounds(&v.box[1]).height), 0.01);
	DD_EXPECT_NEAR(t, 5.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	DD_EXPECT_NEAR(t, 30.0, (double)(core_bounds(&v.box[2]).width), 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	ui_test_end(fx);
}

/* A row that wraps justifies each of its lines on its own: centred, two that fit share the first line, the third has
   the second to itself. */
static void test_wrapped_lines_justify(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_ROW,
	     .children = 3,
	     .id = ID_ROW,
	     .gap = 10,
	     .flags = UI_WRAP,
	     .align = UI_JUSTIFY_CENTRE,
	     .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 5), 250, 300);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 20.0, (double)(core_bounds(&v.box[1]).x), 0.01);
	DD_EXPECT_NEAR(t, 130.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	DD_EXPECT_NEAR(t, 75.0, (double)(core_bounds(&v.box[3]).x), 0.01);
	DD_EXPECT(t, core_bounds(&v.box[3]).y > core_bounds(&v.box[1]).y);
	ui_test_end(fx);
}

static void test_wrapped_lines_justify_between(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_ROW, .children = 3, .gap = 10, .flags = UI_WRAP, .align = UI_JUSTIFY_BETWEEN},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .width = 25,
	     .height = 20,
	     .flags = UI_HIDDEN,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 5), 250, 300);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[1]).x), 0.01);
	DD_EXPECT_NEAR(t, 150.0, (double)(core_bounds(&v.box[3]).x), 0.01);
	DD_EXPECT_NEAR(t, (double)(core_bounds(&v.box[1]).y), (double)(core_bounds(&v.box[3]).y), 0.01);
	ui_test_resize(&fx->window, core_size(200, 300), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[3]).x), 0.01);
	DD_EXPECT_NEAR(t, (double)(core_bounds(&v.box[1]).y + 30.0f), (double)(core_bounds(&v.box[3]).y), 0.01);
	ui_test_end(fx);
}

/* A wrapped labelled-control row keeps the controls together: beside the label while they fit, then on a full-width
   line below it. A growing child takes the line's remaining width in either layout. */
static void test_wrapped_line_grows_control_group(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_ROW, .children = 2, .id = ID_ROW, .gap = 10, .flags = UI_WRAP, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 100,
	     .height = 20,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_ROW,
	     .id = ID_B2,
	     .children = 2,
	     .gap = 10,
	     .grow = 1,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 40,
	     .height = 20,
	     .grow = 1,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B4,
	     .width = 40,
	     .height = 20,
	     .state = offsetof(core_view, box) + 4 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 6), 320, 300);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 0.0, (double)core_bounds(&v.box[1]).x, 0.01);
	DD_EXPECT_NEAR(t, 110.0, (double)core_bounds(&v.box[2]).x, 0.01);
	DD_EXPECT_NEAR(t, 210.0, (double)core_bounds(&v.box[2]).width, 0.01);
	DD_EXPECT_NEAR(t, 160.0, (double)core_bounds(&v.box[3]).width, 0.01);

	ui_test_resize(&fx->window, core_size(180, 300), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)core_bounds(&v.box[2]).x, 0.01);
	DD_EXPECT_NEAR(t, 180.0, (double)core_bounds(&v.box[2]).width, 0.01);
	DD_EXPECT(t, core_bounds(&v.box[2]).y > core_bounds(&v.box[1]).y);
	DD_EXPECT_NEAR(t, 130.0, (double)core_bounds(&v.box[3]).width, 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)core_bounds(&v.box[4]).width, 0.01);
	ui_test_end(fx);
}

static void test_wrapped_columns(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_ROW, .children = 2, .gap = 10, .flags = UI_WRAP, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .children = 1,
	     .min_width = 150,
	     .grow = 1,
	     .align = UI_ALIGN_START,
	     .state = offsetof(core_view, box) + sizeof(ui_box_state)},
		{.kind = UI_LABEL,
	     .flags = UI_WRAP,
	     .text = DD_STR("A long caption that takes several lines in the narrow column"),
	     .state = offsetof(core_view, label)},
		{.kind = UI_COLUMN,
	     .min_width = 200,
	     .grow = 2,
	     .height = 20,
	     .align = UI_ALIGN_START,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .height = 20, .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 6), 510, 400);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 200.0, (double)core_bounds(&v.box[1]).width, 0.01);
	DD_EXPECT_NEAR(t, 210.0, (double)core_bounds(&v.box[2]).x, 0.01);
	DD_EXPECT_NEAR(t, 300.0, (double)core_bounds(&v.box[2]).width, 0.01);
	DD_EXPECT_NEAR(t, (double)v.label[0].control.bounds.height, (double)core_bounds(&v.box[3]).y, 0.01);
	ui_test_resize(&fx->window, core_size(310, 400), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 310.0, (double)core_bounds(&v.box[1]).width, 0.01);
	DD_EXPECT_NEAR(t, 310.0, (double)core_bounds(&v.box[2]).width, 0.01);
	DD_EXPECT_NEAR(t, (double)v.label[0].control.bounds.height + 10.0, (double)core_bounds(&v.box[2]).y, 0.01);
	DD_EXPECT_NEAR(t, (double)core_bounds(&v.box[2]).y + 20.0, (double)core_bounds(&v.box[3]).y, 0.01);
	ui_test_end(fx);
}

static void test_column_justify_and_align(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 3, .gap = 4, .align = UI_JUSTIFY_END, .state = offsetof(core_view, root)},
		{.kind = UI_COLUMN, .id = ID_B1, .height = 30, .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .width = 80,
	     .height = 30,
	     .align = UI_ALIGN_END,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 80,
	     .height = 30,
	     .align = UI_ALIGN_CENTRE,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 4), 400, 300);
	if (fx == NULL)
	{
		return;
	}
	/* Down a column a child stretches across it, unless it aligns. */
	DD_EXPECT_NEAR(t, 400.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, 320.0, (double)(core_bounds(&v.box[2]).x), 0.01);
	DD_EXPECT_NEAR(t, 160.0, (double)(core_bounds(&v.box[3]).x), 0.01);
	/* Justified to the end: the room left is above them. */
	DD_EXPECT_NEAR(t, 300.0 - 30.0, (double)(core_bounds(&v.box[3]).y), 0.01);
	DD_EXPECT_NEAR(t, 300.0 - 30.0 * 3.0 - 4.0 * 2.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	ui_test_end(fx);
}

static void test_grid_and_dock(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_DOCK, .children = 3, .state = offsetof(core_view, root)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .height = 30,
	     .dock = UI_TOP,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .width = 100,
	     .dock = UI_LEFT,
	     .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_GRID,
	     .children = 5,
	     .id = ID_ROW,
	     .columns = 3,
	     .gap = 4,
	     .dock = UI_FILL,
	     .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN, .id = ID_B3, .height = 20, .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B4, .height = 20, .state = offsetof(core_view, box) + 4 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B5, .height = 20, .state = offsetof(core_view, box) + 5 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B6, .height = 20, .state = offsetof(core_view, box) + 6 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B7, .height = 20, .state = offsetof(core_view, box) + 7 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 9), 400, 300);
	float cell = (300.0f - 8.0f) / 3.0f;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 400.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, 30.0, (double)(core_bounds(&v.box[2]).y), 0.01);
	DD_EXPECT_NEAR(t, 270.0, (double)(core_bounds(&v.box[2]).height), 0.01);
	DD_EXPECT_NEAR(t, 100.0, (double)(core_bounds(&v.box[0]).x), 0.01);
	DD_EXPECT_NEAR(t, 300.0, (double)(core_bounds(&v.box[0]).width), 0.01);
	DD_EXPECT_NEAR(t, (double)cell, (double)(core_bounds(&v.box[3]).width), 0.01);
	DD_EXPECT_NEAR(t, 100.0 + (double)(cell + 4.0f), (double)(core_bounds(&v.box[4]).x), 0.01);
	/* The fourth cell starts the second line. */
	DD_EXPECT_NEAR(t, 100.0, (double)(core_bounds(&v.box[6]).x), 0.01);
	DD_EXPECT_NEAR(t, 30.0 + 24.0, (double)(core_bounds(&v.box[6]).y), 0.01);
	ui_test_end(fx);
}

/* A child over the dock lies on what the others take and moves none of them as it shows and hides. */
static void test_dock_over(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_DOCK, .children = 3, .state = offsetof(core_view, root)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .height = 30,
	     .dock = UI_BOTTOM,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B2, .dock = UI_FILL, .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_ROW, .children = 1, .dock = UI_OVER, .align = UI_JUSTIFY_END},
		{.kind = UI_COLUMN,
	     .id = ID_B3,
	     .width = 36,
	     .height = 36,
	     .align = UI_ALIGN_START,
	     .flags = UI_HIDDEN,
	     .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 5), 400, 300);
	if (fx == NULL)
	{
		return;
	}
	const ld_rectf fill = core_bounds(&v.box[2]);
	DD_EXPECT_NEAR(t, 270.0, (double)fill.height, 0.01);

	ui_show(&v.view, ID_B3, true);
	(void)ui_test_frame(&fx->window);
	const ld_rectf over = core_bounds(&v.box[3]);
	DD_EXPECT_NEAR(t, 400.0 - 36.0, (double)over.x, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)over.y, 0.01);
	DD_EXPECT_NEAR(t, 36.0, (double)over.width, 0.01);
	DD_EXPECT_NEAR(t, (double)fill.y, (double)(core_bounds(&v.box[2]).y), 0.01);
	DD_EXPECT_NEAR(t, (double)fill.height, (double)(core_bounds(&v.box[2]).height), 0.01);
	DD_EXPECT_NEAR(t, 270.0, (double)(core_bounds(&v.box[1]).y), 0.01);

	/* The pointer finds it over the fill it lies on, and the fill beside it. */
	uint32_t hit_row = 0;
	uint32_t hit_element = 0;
	uint8_t* hit_base = NULL;
	DD_EXPECT(t,
	          ui_core_hit(fx->window.w, &v.view, ui_pointf(over.x + 18.0f, 18.0f), &hit_row, &hit_element, &hit_base));
	DD_EXPECT_EQ_U64(t, 4, hit_row);
	DD_EXPECT(t, ui_core_hit(fx->window.w, &v.view, ui_pointf(18.0f, 18.0f), &hit_row, &hit_element, &hit_base));
	DD_EXPECT_EQ_U64(t, 2, hit_row);

	ui_show(&v.view, ID_B3, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)fill.y, (double)(core_bounds(&v.box[2]).y), 0.01);
	DD_EXPECT_NEAR(t, (double)fill.height, (double)(core_bounds(&v.box[2]).height), 0.01);
	ui_test_end(fx);
}

static void test_split_and_switch(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_SPLIT, .children = 2, .id = ID_SPLIT, .height = 200, .state = offsetof(core_view, split)},
		{.kind = UI_COLUMN, .id = ID_B1, .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B2, .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_SWITCH, .children = 3, .id = ID_SWITCH, .grow = 1, .state = offsetof(core_view, sw)},
		{.kind = UI_COLUMN, .id = ID_B3, .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B4, .state = offsetof(core_view, box) + 4 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B5, .state = offsetof(core_view, box) + 5 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx;
	float bar;
	core_view_init(&v, ui_def_list_make(def, 8), "layout");
	v.sw.shown = 1;
	fx = core_begin(t, NULL, &v.view, 405, 400);
	if (fx == NULL)
	{
		return;
	}
	bar = (float)fx->window.w->theme.metrics.splitter;
	/* With no position, the panes share the room. */
	DD_EXPECT_NEAR(t, (405.0 - (double)bar) / 2.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, (405.0 - (double)bar) / 2.0 + (double)bar, (double)(core_bounds(&v.box[2]).x), 0.01);
	v.split.position = 150.0f;
	ui_update(&v.view, ID_SPLIT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 150.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	DD_EXPECT_NEAR(t, 405.0 - 150.0 - (double)bar, (double)(core_bounds(&v.box[2]).width), 0.01);
	/* Its bar drags. */
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(150.0f + bar * 0.5f, 100.0f),
	                          ui_pointf(200.0f + bar * 0.5f, 100.0f), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 200.0, (double)(core_bounds(&v.box[1]).width), 1.0);
	ui_show(&v.view, ID_B2, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 405.0, (double)(core_bounds(&v.box[1]).width), 0.01);
	ui_show(&v.view, ID_B1, false);
	ui_show(&v.view, ID_B2, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 405.0, (double)(core_bounds(&v.box[2]).width), 0.01);
	ui_show(&v.view, ID_B1, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 200.0, (double)(core_bounds(&v.box[1]).width), 1.0);
	/* One child of a switch shows. */
	DD_EXPECT(t, core_bounds(&v.box[4]).height > 0.0f);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[3]).height), 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[5]).height), 0.01);
	v.sw.shown = 2;
	ui_update(&v.view, ID_SWITCH);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, core_bounds(&v.box[5]).height > 0.0f);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[4]).height), 0.01);
	ui_test_end(fx);
}

typedef struct split_result
{
	unsigned commits;
	double ratio;
} split_result;

static uint32_t split_heard(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	split_result* result = app;
	(void)view;
	(void)reply;
	if (e->id == ID_SPLIT && e->type == UI_EV_COMMIT)
	{
		++result->commits;
		result->ratio = e->in.number;
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static void test_split_ratio(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_SPLIT, .children = 2, .id = ID_SPLIT, .flags = UI_SPLIT_RATIO, .state = offsetof(core_view, split)},
		{.kind = UI_COLUMN, .id = ID_B1, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN},
	};
	core_view v;
	split_result result = {0};
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 640, 400);
	if (fx == NULL)
	{
		return;
	}
	core_view_init(&v, ui_def_list_make(def, 3), "split");
	v.split.position = 0.4f;
	ui_window_set_slots(fx->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, split_heard, &result));
	(void)ui_test_frame(&fx->window);
	const float bar = (float)fx->window.w->theme.metrics.splitter;
	const float room = 640.0f - bar;
	const float grab = bar * 0.5f;
	DD_EXPECT_NEAR(t, (double)room * 0.4, (double)(core_bounds(&v.box[0]).width), 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(room * 0.4f + grab, 200), ui_pointf(room * 0.65f + grab, 200), 3));
	DD_EXPECT(t, result.commits == 1);
	DD_EXPECT_NEAR(t, 0.65, result.ratio, 0.005);
	ui_test_resize(&fx->window, core_size(800, 400), 1.0f);
	(void)ui_test_frame(&fx->window);
	const float resized = (800.0f - bar) * (float)result.ratio;
	DD_EXPECT_NEAR(t, (double)resized, (double)(core_bounds(&v.box[0]).width), 0.01);
	DD_EXPECT(t, ui_test_down(&fx->window, resized + grab, 200, UI_POINTER_LEFT, 1));
	DD_EXPECT(t, ui_test_move(&fx->window, resized - 100.0f, 200));
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)resized, (double)(core_bounds(&v.box[0]).width), 0.01);
	DD_EXPECT(t, result.commits == 1);
	ui_test_end(fx);
}

static void test_split_overlay_hit(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_DOCK, .children = 2},
		{.kind = UI_BUTTON, .id = ID_B1, .dock = UI_FILL, .state = offsetof(core_view, button)},
		{.kind = UI_SPLIT,
	     .children = 2,
	     .id = ID_SPLIT,
	     .dock = UI_OVER,
	     .style = UI_SPLIT_COLUMN,
	     .state = offsetof(core_view, split)},
		{.kind = UI_COLUMN},
		{.kind = UI_BUTTON, .id = ID_B2, .state = offsetof(core_view, button) + sizeof(ui_button_state)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 5), 400, 300);
	if (fx == NULL)
	{
		return;
	}
	v.split.position = 96.0f;
	ui_update(&v.view, ID_SPLIT);
	(void)ui_test_frame(&fx->window);
	ui_test_recorder_clear(&fx->heard);

	/* The empty pane lies over the first button; the second pane has a button of its own. */
	DD_EXPECT(t, ui_test_click(&fx->window, 60.0f, 40.0f));
	const ui_test_heard* press = ui_test_last(&fx->heard, UI_EV_PRESS);
	DD_EXPECT(t, press != NULL && press->id == ID_B1);
	DD_EXPECT(t, ui_test_click_control(&fx->window, &v.view, ID_B2));
	press = ui_test_last(&fx->heard, UI_EV_PRESS);
	DD_EXPECT(t, press != NULL && press->id == ID_B2);

	const float rail = 96.0f + (float)fx->window.w->theme.metrics.splitter * 0.5f;
	DD_EXPECT(t, ui_test_down(&fx->window, 60.0f, rail, UI_POINTER_LEFT, 1));
	DD_EXPECT(t, ui_test_move(&fx->window, 60.0f, rail + 50.0f));
	DD_EXPECT_NEAR(t, 146.0, (double)v.split.position, 0.01);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	DD_EXPECT_NEAR(t, 96.0, (double)v.split.position, 0.01);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(60.0f, rail), ui_pointf(60.0f, rail + 30.0f), 3));
	DD_EXPECT_NEAR(t, 126.0, (double)v.split.position, 0.01);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static void check_rail_mark(dd_test* t, ui_test_window* window, int32_t line, int32_t y, int32_t half)
{
	const uint32_t ground = ui_test_pixel(window, 0, line - half - 1, y);
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(window, 0, line + half + 1, y));
	for (int32_t dx = 1; dx <= half; ++dx)
	{
		const uint32_t left = ui_test_pixel(window, 0, line - dx, y);
		DD_EXPECT(t, left != ground);
		DD_EXPECT_EQ_U64(t, left, ui_test_pixel(window, 0, line + dx, y));
	}
}

static void check_shared_scroll_rail(dd_test* t, bool docked)
{
	static const ui_slot slots[] = {
		{.slot = 1, .dock = UI_LEFT, .split = {.initial = 180, .min = 64, .max = 300}},
	};
	static const ui_def def[] = {
		{.kind = UI_SPLIT, .children = 2, .id = ID_SPLIT, .state = offsetof(core_view, split)},
		{.kind = UI_SCROLL,
	     .children = 1,
	     .id = ID_SCROLL,
	     .flags = UI_SCROLL_SPLIT_RAIL,
	     .state = offsetof(core_view, scroll)},
		{.kind = UI_COLUMN, .height = 800, .state = offsetof(core_view, root)},
		{.kind = UI_COLUMN},
	};
	core_view v;
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 1000, 400);
	if (fx == NULL)
	{
		return;
	}
	core_view_init(&v, docked ? ui_def_list_make(def + 1, 2) : ui_def_list_make(def, 4), "shared rail");
	v.split.position = 180.0f;
	ui_window_set_slots(fx->window.w, docked ? (ui_slot_list){slots, 1} : core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, docked ? 1 : 0, &v.view, ui_test_record, &fx->heard));
	const float bar = (float)fx->window.w->theme.metrics.scroll_bar;
	static const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
	static const int32_t idle[] = {1, 1, 2, 3};
	static const int32_t grip[] = {2, 2, 3, 4};
	static const int32_t scroll[] = {3, 4, 5, 7};
	for (size_t i = 0; i < 4; ++i)
	{
		const float scale = scales[i];
		ui_test_resize(&fx->window, core_size(1000, 400), scale);
		(void)ui_test_frame(&fx->window);
		const int32_t axis = (int32_t)((180.0f + bar * 0.5f) * scale + 0.5f);
		check_rail_mark(t, &fx->window, axis, 83, idle[i]);
		check_rail_mark(t, &fx->window, axis, 185, idle[i]);
		(void)ui_test_move(&fx->window, (float)axis, 83.0f);
		(void)ui_test_frame(&fx->window);
		check_rail_mark(t, &fx->window, axis, 83, grip[i]);
		(void)ui_test_move(&fx->window, (float)axis, 185.0f);
		(void)ui_test_frame(&fx->window);
		check_rail_mark(t, &fx->window, axis, 185, scroll[i]);
		(void)ui_test_move(&fx->window, 10.0f, 10.0f);
		(void)ui_test_frame(&fx->window);
		if (docked)
		{
			ui_window_set_slot_size(fx->window.w, 1, 180.0f + 1.0f / scale);
			(void)ui_test_frame(&fx->window);
			check_rail_mark(t, &fx->window, axis + 1, 83, idle[i]);
			check_rail_mark(t, &fx->window, axis + 1, 185, idle[i]);
			ui_window_set_slot_size(fx->window.w, 1, 180.0f);
			(void)ui_test_frame(&fx->window);
		}
	}
	const float x = 360.0f + bar;
	DD_EXPECT_NEAR(t, 180.0, (double)v.root.control.bounds.width, 0.01);
	const int32_t line = (int32_t)x;
	const uint32_t ground = ui_test_pixel(&fx->window, 0, line, 5);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, line, 13) != ground);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, line, 153) != ground);
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, line, 155));
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, line, 165));
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, line, 170) != ground);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, line, 387) != ground);
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, line, 389));
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(x, 100), ui_pointf(x + 60, 100), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 210.0, (double)v.root.control.bounds.width, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_click(&fx->window, x + 60, 370));
	DD_EXPECT_NEAR(t, 180.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 60, 120, 0, -360));
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(x + 60, 212), ui_pointf(x + 130, 460), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 600.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 210.0, (double)v.root.control.bounds.width, 0.01);
	DD_EXPECT(t, ui_test_down(&fx->window, x + 60, 100, UI_POINTER_LEFT, 1));
	DD_EXPECT(t, ui_test_move(&fx->window, x + 120, 120));
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 210.0, (double)v.root.control.bounds.width, 0.01);
	ui_test_resize(&fx->window, core_size(1000, 1700), 2.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(x + 60, 1400), ui_pointf(x + 100, 1400), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 230.0, (double)v.root.control.bounds.width, 0.01);
	ui_test_end(fx);
}

static void test_shared_scroll_rails(dd_test* t)
{
	check_shared_scroll_rail(t, false);
	check_shared_scroll_rail(t, true);
}

static void test_scroll_page_shares_the_slot_rail(dd_test* t)
{
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_LEFT, .split = {.initial = 180, .min = 64, .max = 300}}};
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_COLUMN, .id = ID_B1, .height = 40, .state = offsetof(core_view, box)},
		{.kind = UI_SWITCH, .children = 2, .id = ID_SWITCH, .grow = 1, .state = offsetof(core_view, sw)},
		{.kind = UI_SCROLL,
	     .children = 1,
	     .id = ID_SCROLL,
	     .flags = UI_SCROLL_SPLIT_RAIL,
	     .state = offsetof(core_view, scroll)},
		{.kind = UI_SPACER, .height = 800},
		{.kind = UI_COLUMN},
	};
	core_view v;
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 640, 400);
	if (fx == NULL)
	{
		return;
	}
	core_view_init(&v, ui_def_list_make(def, sizeof def / sizeof def[0]), "scroll page");
	ui_window_set_slots(fx->window.w, (ui_slot_list){slots, 1});
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 1, &v.view, ui_test_record, &fx->heard));
	(void)ui_test_frame(&fx->window);
	const float rail_middle = (float)fx->window.w->theme.metrics.scroll_bar * 0.5f;
	DD_EXPECT_NEAR(t, 360.0, (double)v.scroll.scroll.viewport.height, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(180.0f + rail_middle, 183.0f),
	                          ui_pointf(210.0f + rail_middle, 183.0f), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 210.0, (double)(v.box[0].control.bounds.width), 0.01);
	DD_EXPECT_NEAR(t, 210.0, (double)v.scroll.scroll.viewport.width, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(210.0f + rail_middle, 185.0f),
	                          ui_pointf(250.0f + rail_middle, 440.0f), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 440.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 210.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)(v.box[0].control.bounds.y), 0.01);

	v.sw.shown = 1;
	ui_update(&v.view, ID_SWITCH);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(210.0f + rail_middle, 380.0f),
	                          ui_pointf(230.0f + rail_middle, 380.0f), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 230.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);

	v.sw.shown = 0;
	ui_update(&v.view, ID_SWITCH);
	ui_test_resize(&fx->window, core_size(640, 900), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(230.0f + rail_middle, 850.0f),
	                          ui_pointf(250.0f + rail_middle, 850.0f), 3));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 250.0, (double)(ui_window_slot_size(fx->window.w, 1)), 0.01);
	ui_test_end(fx);
}

static void test_scroll_fits_primary_before_detail(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_SCROLL, .children = 1, .id = ID_SCROLL, .state = offsetof(core_view, scroll)},
		{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8, .align = UI_JUSTIFY_CENTRE},
		{.kind = UI_COLUMN, .id = ID_B1, .height = 300, .flags = UI_SCROLL_FIT, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN, .height = 132},
		{.kind = UI_COLUMN,
	     .id = ID_B2,
	     .height = 100,
	     .flags = UI_SCROLL_DETAIL | UI_HIDDEN,
	     .state = offsetof(core_view, box) + sizeof(ui_box_state)},
	};
	core_view v;
	core_view_init(&v, ui_def_list_make(def, sizeof def / sizeof *def), "fitting column");
	ui_test_fixture* fx = core_begin(t, NULL, &v.view, 500, 400);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 244.0, (double)(core_bounds(&v.box[0]).height), 0.01);
	ui_show(&v.view, ID_B2, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 244.0, (double)(core_bounds(&v.box[0]).height), 0.01);
	DD_EXPECT_NEAR(t, 400.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	DD_EXPECT_NEAR(t, 100.0, (double)(core_bounds(&v.box[1]).height), 0.01);
	ui_test_resize(&fx->window, core_size(500, 220), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 110.0, (double)(core_bounds(&v.box[0]).height), 0.01);
	ui_test_resize(&fx->window, core_size(500, 600), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 300.0, (double)(core_bounds(&v.box[0]).height), 0.01);
	DD_EXPECT_NEAR(t, 26.0, (double)(core_bounds(&v.box[0]).y), 0.01);
	ui_test_end(fx);
}

static void test_scroll_wheel_and_reveal(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_SCROLL, .children = 1, .id = ID_SCROLL, .height = 100, .state = offsetof(core_view, scroll)},
		{.kind = UI_COLUMN, .children = 7, .id = ID_ROW, .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN, .id = ID_B1, .height = 40, .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B2, .height = 40, .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B3, .height = 40, .state = offsetof(core_view, box) + 3 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B4, .height = 40, .state = offsetof(core_view, box) + 4 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B5, .height = 40, .state = offsetof(core_view, box) + 5 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B6, .height = 40, .state = offsetof(core_view, box) + 6 * sizeof(ui_box_state)},
		{.kind = UI_COLUMN, .id = ID_B7, .height = 40, .state = offsetof(core_view, box) + 7 * sizeof(ui_box_state)},
	};
	core_view v;
	ui_test_fixture* fx;
	core_view_init(&v, ui_def_list_make(def, 10), "layout");
	fx = core_begin(t, NULL, &v.view, 300, 300);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 100.0, (double)(core_bounds(&v.scroll).height), 0.01);
	DD_EXPECT_NEAR(t, 280.0, (double)v.scroll.scroll.content.height, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 100.0f, 50.0f, 0.0f, 60.0f));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 60.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, -60.0, (double)(core_bounds(&v.box[1]).y), 0.01);
	ui_reveal(&v.view, ID_B7, 0);
	DD_EXPECT_NEAR(t, 280.0 - 100.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_reveal(&v.view, ID_B1, 0);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_test_end(fx);
}

static void test_pointer_focus_keeps_scroll_position(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_SCROLL, .children = 1, .id = ID_SCROLL, .height = 100, .state = offsetof(core_view, scroll)},
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_SPACER, .height = 75},
		{.kind = UI_BUTTON, .id = ID_B1, .height = 80, .text = DD_STR("Select"), .state = offsetof(core_view, button)},
	};
	core_view v;
	ui_test_fixture* fx = begin(t, &v, ui_def_list_make(def, 4), 300, 100);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_test_click(&fx->window, 20.0f, 90.0f));
	DD_EXPECT(t, v.view.focus == ID_B1);
	DD_EXPECT_NEAR(t, 0.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_reveal(&v.view, ID_B1, 0);
	DD_EXPECT_NEAR(t, 55.0, (double)v.scroll.scroll.offset.y, 0.01);
	ui_test_end(fx);
}

static void test_repeat_elements(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_REPEAT,
	     .children = 1,
	     .id = ID_REPEAT,
	     .gap = 2,
	     .state = offsetof(core_view, repeat),
	     .extra = offsetof(core_view, element),
	     .extra_capacity = sizeof(((core_view*)0)->element),
	     .stride = sizeof(core_element)},
		{.kind = UI_COLUMN,
	     .children = 1,
	     .id = ID_ELEMENT,
	     .height = 20,
	     .state = offsetof(core_view, element) + offsetof(core_element, box)},
		{.kind = UI_LABEL,
	     .id = ID_ELEMENT_LABEL,
	     .state = offsetof(core_view, element) + offsetof(core_element, label),
	     .buffer = offsetof(core_view, element) + offsetof(core_element, text),
	     .capacity = sizeof(((core_element*)0)->text)},
	};
	core_view v;
	ui_test_fixture* fx;
	uint32_t i;
	core_view_init(&v, ui_def_list_make(def, 4), "layout");
	v.repeat.count = 3;
	for (i = 0; i < CORE_ELEMENTS; ++i)
	{
		(void)snprintf(v.element[i].text, sizeof v.element[i].text, "element %" PRIu32, i);
	}
	fx = core_begin(t, NULL, &v.view, 300, 300);
	if (fx == NULL)
	{
		return;
	}
	for (i = 0; i < 3; ++i)
	{
		DD_EXPECT_NEAR(t, (double)i * 22.0, (double)(v.element[i].box.control.bounds.y), 0.01);
		DD_EXPECT_NEAR(t, 20.0, (double)(v.element[i].box.control.bounds.height), 0.01);
		DD_EXPECT(t, (v.element[i].label.control.live & UI_SHOWN) != 0);
	}
	DD_EXPECT_NEAR(t, 0.0, (double)(v.element[3].box.control.bounds.height), 0.01);
	v.repeat.count = 5;
	ui_update(&v.view, ID_REPEAT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 4.0 * 22.0, (double)(v.element[4].box.control.bounds.y), 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)(v.element[5].box.control.bounds.height), 0.01);
	/* Where its elements lie is kept as they are placed: a hit test finds the last, and passes the repeat by below it. */
	{
		const ld_rectf* united = ui_core_repeat_united(fx->window.w, &v.view, 1, 0);
		uint32_t row = 0;
		uint32_t element = 0;
		uint8_t* base = NULL;
		if (DD_EXPECT(t, united != NULL))
		{
			DD_EXPECT_NEAR(t, 5.0 * 22.0 - 2.0, (double)united->height, 0.01);
		}
		DD_EXPECT(t, ui_core_hit(fx->window.w, &v.view, ui_pointf(5.0f, 4.0f * 22.0f + 10.0f), &row, &element, &base));
		DD_EXPECT_EQ_U64(t, 5, element);
		DD_EXPECT(t, ui_core_hit(fx->window.w, &v.view, ui_pointf(5.0f, 200.0f), &row, &element, &base));
		DD_EXPECT_EQ_U64(t, 0, element);
		DD_EXPECT_EQ_U64(t, 0, row);
	}
	/* Fewer, more, and the whole repeat hidden: just the elements it has are shown. */
	static const uint32_t counts[] = {2, 4, 0, CORE_ELEMENTS, 1, 3};
	for (uint32_t k = 0; k < sizeof counts / sizeof counts[0]; ++k)
	{
		v.repeat.count = counts[k];
		ui_show(&v.view, ID_REPEAT, k != 3);
		ui_update(&v.view, ID_REPEAT);
		(void)ui_test_frame(&fx->window);
		for (i = 0; i < CORE_ELEMENTS; ++i)
		{
			const bool shown = k != 3 && i < counts[k];
			DD_EXPECT(t, ((v.element[i].label.control.live & UI_SHOWN) != 0) == shown);
			DD_EXPECT_NEAR(t, shown ? 20.0 : 0.0, (double)(v.element[i].box.control.bounds.height), 0.01);
		}
	}
	ui_test_end(fx);
}

/* A wrapping repeat in a wrapping row is placed at just the width it measured, at an offset that is not a whole dip, and
   its elements' widths are not whole dips either: placing must find the lines measuring found, or an element wraps onto
   a line the row never made room for and covers what follows it. */
static void test_wrapping_repeat_keeps_its_measured_lines(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(core_view, root)},
		{.kind = UI_ROW,
	     .children = 2,
	     .id = ID_ROW,
	     .gap = 4,
	     .align = UI_ALIGN_CENTRE,
	     .flags = UI_WRAP,
	     .state = offsetof(core_view, box)},
		{.kind = UI_COLUMN,
	     .id = ID_B1,
	     .width = 95,
	     .height = 20,
	     .state = offsetof(core_view, box) + 1 * sizeof(ui_box_state)},
		{.kind = UI_REPEAT,
	     .children = 1,
	     .id = ID_REPEAT,
	     .style = UI_REPEAT_ROW,
	     .gap = 2,
	     .flags = UI_WRAP,
	     .state = offsetof(core_view, repeat),
	     .extra = offsetof(core_view, element),
	     .extra_capacity = sizeof(((core_view*)0)->element),
	     .stride = sizeof(core_element)},
		{.kind = UI_COLUMN,
	     .children = 1,
	     .id = ID_ELEMENT,
	     .state = offsetof(core_view, element) + offsetof(core_element, box)},
		{.kind = UI_LABEL,
	     .id = ID_ELEMENT_LABEL,
	     .state = offsetof(core_view, element) + offsetof(core_element, label),
	     .buffer = offsetof(core_view, element) + offsetof(core_element, text),
	     .capacity = sizeof(((core_element*)0)->text)},
		{.kind = UI_COLUMN, .id = ID_B2, .height = 4, .state = offsetof(core_view, box) + 2 * sizeof(ui_box_state)},
	};
	static const char* const words[CORE_ELEMENTS] = {"Rotate left", "Rotate right", "Edit", "Open", "Tools", "Share"};
	core_view v;
	ui_test_fixture* fx;
	core_view_init(&v, ui_def_list_make(def, 7), "layout");
	v.repeat.count = CORE_ELEMENTS;
	for (uint32_t i = 0; i < CORE_ELEMENTS; ++i)
	{
		(void)snprintf(v.element[i].text, sizeof v.element[i].text, "%s", words[i]);
	}
	fx = core_begin(t, NULL, &v.view, 400, 200);
	if (fx == NULL)
	{
		return;
	}
	static const float scales[] = {1.1f, 1.15f, 1.3f};
	uint32_t covered = 0;
	for (uint32_t k = 0; k < sizeof scales / sizeof scales[0]; ++k)
	{
		for (int32_t width = 200; width < 1000; ++width)
		{
			ui_test_resize(&fx->window, core_size(width, 400), scales[k]);
			(void)ui_test_frame(&fx->window);
			const float below = core_bounds(&v.box[2]).y;
			for (uint32_t i = 0; i < CORE_ELEMENTS; ++i)
			{
				const ld_rectf b = v.element[i].box.control.bounds;
				if (b.y + b.height > below + 0.01f)
				{
					covered += 1;
				}
			}
		}
	}
	DD_EXPECT_EQ_U64(t, 0, covered);
	ui_test_end(fx);
}

/* A control changed that measures as it did is arranged again in its own bounds: its view is not laid out whole - a
   video's frame or a value bound each frame costs that control alone - while one whose size changed moves the rest. */
static void test_update_lays_out_what_changed(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_ROW, .children = 2, .id = ID_ROW, .gap = 4, .state = offsetof(core_view, box)},
		{.kind = UI_LABEL,
	     .id = ID_L1,
	     .state = offsetof(core_view, label),
	     .buffer = offsetof(core_view, text),
	     .capacity = sizeof(((core_view*)0)->text[0])},
		{.kind = UI_LABEL,
	     .id = ID_L2,
	     .state = offsetof(core_view, label) + sizeof(ui_label_state),
	     .buffer = offsetof(core_view, text) + sizeof(((core_view*)0)->text[0]),
	     .capacity = sizeof(((core_view*)0)->text[0])},
	};
	core_view v;
	ui_test_fixture* fx;
	core_view_init(&v, ui_def_list_make(def, 4), "layout");
	(void)snprintf(v.text[0], sizeof v.text[0], "%s", "first");
	(void)snprintf(v.text[1], sizeof v.text[1], "%s", "second");
	fx = core_begin(t, NULL, &v.view, 400, 200);
	if (fx == NULL)
	{
		return;
	}
	/* The first change of a control lays its view out, learning how the control is measured. */
	ui_update(&v.view, ID_L1);
	DD_EXPECT(t, (v.view.flags & UI_VIEW_LAYOUT) != 0);
	(void)ui_test_frame(&fx->window);
	const ld_rectf second = v.label[1].control.bounds;
	/* A frame that changes nothing tells accessibility nothing; a value changed is told of, as itself. */
	const uint32_t told = fx->host.access_count;
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, told, fx->host.access_count);
	ui_update(&v.view, ID_L1);
	DD_EXPECT_EQ_U64(t, told + 1, fx->host.access_count);
	DD_EXPECT_EQ_U64(t, UI_ACCESS_VALUE, fx->host.access_change);
	DD_EXPECT_EQ_U64(t, ID_L1, fx->host.access_id);
	DD_EXPECT(t, (v.view.flags & UI_VIEW_LAYOUT) == 0);
	DD_EXPECT(t, (v.view.flags & UI_VIEW_PARTIAL) != 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, (v.view.flags & UI_VIEW_PARTIAL) == 0);
	DD_EXPECT(t, (v.label[0].control.live & UI_RELAYOUT) == 0);
	DD_EXPECT_NEAR(t, (double)second.x, (double)v.label[1].control.bounds.x, 0.01);
	/* Longer, it measures wider: the view is laid out whole and its neighbour moves along. */
	(void)snprintf(v.text[0], sizeof v.text[0], "%s", "a much longer first label");
	ui_update(&v.view, ID_L1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, (v.view.flags & ((uint32_t)UI_VIEW_LAYOUT | (uint32_t)UI_VIEW_PARTIAL)) == 0);
	DD_EXPECT(t, v.label[1].control.bounds.x > second.x + 10.0f);
	DD_EXPECT(t, (v.label[0].control.live & UI_RELAYOUT) == 0);
	ui_test_end(fx);
}

static const dd_test_case layout_cases[] = {
	{"row_grow_and_gap", test_row_grow_and_gap},
	{"stretch_stops_at_the_greatest_size", test_stretch_stops_at_the_greatest_size},
	{"wrapped_lines_justify", test_wrapped_lines_justify},
	{"wrapped_lines_justify_between", test_wrapped_lines_justify_between},
	{"wrapped_line_grows_control_group", test_wrapped_line_grows_control_group},
	{"wrapped_columns", test_wrapped_columns},
	{"column_justify_and_align", test_column_justify_and_align},
	{"grid_and_dock", test_grid_and_dock},
	{"dock_over", test_dock_over},
	{"split_and_switch", test_split_and_switch},
	{"split_ratio", test_split_ratio},
	{"split_overlay_hit", test_split_overlay_hit},
	{"shared_scroll_rails", test_shared_scroll_rails},
	{"scroll_page_shares_the_slot_rail", test_scroll_page_shares_the_slot_rail},
	{"scroll_fit_primary", test_scroll_fits_primary_before_detail},
	{"scroll_wheel_and_reveal", test_scroll_wheel_and_reveal},
	{"pointer_focus_keeps_scroll_position", test_pointer_focus_keeps_scroll_position},
	{"repeat_elements", test_repeat_elements},
	{"wrapping_repeat_keeps_its_measured_lines", test_wrapping_repeat_keeps_its_measured_lines},
	{"update_lays_out_what_changed", test_update_lays_out_what_changed},
};

const dd_test_suite ui_core_layout_suite = {"core_layout", layout_cases, sizeof layout_cases / sizeof layout_cases[0]};

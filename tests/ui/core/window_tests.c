// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the window's suite - its block, views shown and swapped in slots and the order their life events come in,
// a view closed or swapped during its own callback, slots docked with a splitter dragged, a view moved between slots, a
// slot hidden, timers, posts and a close asked for.

#include "core_tests.h"

enum
{
	ID_BUTTON = 1,
	ID_TOP = 2
};

/* A column holding one button. */
static const ui_def button_def[] = {
	{.kind = UI_COLUMN, .children = 1, .pad = 8, .state = offsetof(core_view, root)},
	{.kind = UI_BUTTON, .id = ID_BUTTON, .text = DD_STR("Go"), .state = offsetof(core_view, button)},
};

/* A box of a fixed height, for a slot that takes what its view asks. */
static const ui_def strip_def[] = {
	{.kind = UI_COLUMN, .id = ID_TOP, .height = 40, .state = offsetof(core_view, root)},
};

static void test_size_and_init(dd_test* t)
{
	ui_test_fixture* fx = ui_test_begin(t, NULL, core_size(320, 200), 1.0f);
	ui_window_config c;
	size_t size;
	uint8_t* block;
	ui_window* w = NULL;
	if (fx == NULL)
	{
		return;
	}
	memset(&c, 0, sizeof c);
	DD_EXPECT_EQ_U64(t, 0, ui_window_size(&c));
	c.host = &fx->host.host;
	c.tables = &fx->window.tables;
	c.scratch = &fx->window.scratch;
	c.size = core_size(320, 200);
	size = ui_window_size(&c);
	DD_EXPECT(t, size > sizeof(ui_window));
	block = (uint8_t*)dd_alloc(t->alloc, size + 8);
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_init(dd_slice_u8_make(block, size - 1), &c, &w));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_init(dd_slice_u8_make(block + 4, size), &c, &w));
		c.scratch = NULL;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_init(dd_slice_u8_make(block, size), &c, &w));
		c.scratch = &fx->window.scratch;
		if (DD_EXPECT_OK(t, ui_window_init(dd_slice_u8_make(block, size), &c, &w)))
		{
			DD_EXPECT(t, ui_window_tables(w) == &fx->window.tables);
			ui_window_close(w);
		}
		dd_free(t->alloc, block, size + 8);
	}
	ui_test_end(fx);
}

static void test_opened_and_closed(dd_test* t)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 320, 200);
	core_view a;
	core_view b;
	core_log log;
	ui_window* w;
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	memset(&log, 0, sizeof log);
	core_view_init(&a, ui_def_list_make(button_def, 2), "a");
	core_view_init(&b, ui_def_list_make(button_def, 2), "b");
	ui_window_set_slots(w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(w, 0, &a.view, core_logged, &log));
	DD_EXPECT(t, ui_view_shown(&a.view));
	DD_EXPECT(t, core_find(&log, 'a', UI_EV_OPENED, 0) < CORE_LOG);
	DD_EXPECT_OK(t, ui_window_set_view(w, 0, &b.view, core_logged, &log));
	DD_EXPECT(t, !ui_view_shown(&a.view));
	DD_EXPECT(t, core_find(&log, 'a', UI_EV_CLOSED, 0) < CORE_LOG);
	DD_EXPECT(t, core_find(&log, 'b', UI_EV_OPENED, 0) < CORE_LOG);
	DD_EXPECT(t, ui_window_view(w, 0) == &b.view);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_set_view(w, 9, &a.view, core_logged, &log));
	DD_EXPECT_OK(t, ui_window_set_view(w, 0, NULL, NULL, NULL));
	DD_EXPECT(t, core_find(&log, 'b', UI_EV_CLOSED, 0) < CORE_LOG);
	DD_EXPECT(t, ui_window_view(w, 0) == NULL);
	ui_test_end(fx);
}

static void test_close_inside_callback(dd_test* t)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 320, 200);
	core_view a;
	core_log log;
	uint32_t press;
	uint32_t closed;
	if (fx == NULL)
	{
		return;
	}
	memset(&log, 0, sizeof log);
	core_view_init(&a, ui_def_list_make(button_def, 2), "a");
	ui_window_set_slots(fx->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &a.view, core_logged, &log));
	(void)ui_test_frame(&fx->window);
	log.close_on_press = &a.view;
	DD_EXPECT(t, ui_test_click_control(&fx->window, &a.view, ID_BUTTON));
	press = core_find(&log, 'a', UI_EV_PRESS, 0);
	closed = core_find(&log, 'a', UI_EV_CLOSED, 0);
	DD_EXPECT(t, press < CORE_LOG);
	DD_EXPECT(t, closed < CORE_LOG && closed > press);
	DD_EXPECT(t, log.closed_inside);
	DD_EXPECT(t, ui_window_view(fx->window.w, 0) == NULL);
	(void)ui_test_frame(&fx->window);
	ui_test_end(fx);
}

static void test_swap_inside_callback(dd_test* t)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 320, 200);
	core_view a;
	core_view b;
	core_log log;
	uint32_t press;
	if (fx == NULL)
	{
		return;
	}
	memset(&log, 0, sizeof log);
	core_view_init(&a, ui_def_list_make(button_def, 2), "a");
	core_view_init(&b, ui_def_list_make(button_def, 2), "b");
	ui_window_set_slots(fx->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &a.view, core_logged, &log));
	(void)ui_test_frame(&fx->window);
	log.swap_in = &b.view;
	log.swap_slot = 0;
	DD_EXPECT(t, ui_test_click_control(&fx->window, &a.view, ID_BUTTON));
	press = core_find(&log, 'a', UI_EV_PRESS, 0);
	DD_EXPECT(t, press < CORE_LOG);
	/* What the swap made is heard after the callback that made it returned. */
	DD_EXPECT(t, core_find(&log, 'a', UI_EV_CLOSED, 0) > press);
	DD_EXPECT(t, core_find(&log, 'b', UI_EV_OPENED, 0) > press && core_find(&log, 'b', UI_EV_OPENED, 0) < CORE_LOG);
	DD_EXPECT(t, ui_window_view(fx->window.w, 0) == &b.view);
	(void)ui_test_frame(&fx->window);
	ui_test_end(fx);
}

static void test_slots_and_splitter(dd_test* t)
{
	static const ui_slot slots[3] = {
		{1, UI_TOP, {0, 0, 0, 0}, 0, 0, 0},
		{2, UI_LEFT, {200, 50, 600, 3}, 0, 0, 0},
		{3, UI_FILL, {0, 0, 0, 0}, 0, 0, 0},
	};
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 800, 600);
	core_view top;
	core_view left;
	core_view fill;
	core_log log;
	ui_window* w;
	float bar;
	if (fx == NULL)
	{
		return;
	}
	w = fx->window.w;
	bar = (float)w->theme.metrics.splitter;
	memset(&log, 0, sizeof log);
	core_view_init(&top, ui_def_list_make(strip_def, 1), "top");
	core_view_init(&left, ui_def_list_make(button_def, 2), "left");
	core_view_init(&fill, ui_def_list_make(button_def, 2), "fill");
	ui_window_set_slots(w, (ui_slot_list){slots, 3});
	DD_EXPECT_OK(t, ui_window_set_view(w, 1, &top.view, core_logged, &log));
	DD_EXPECT_OK(t, ui_window_set_view(w, 2, &left.view, core_logged, &log));
	DD_EXPECT_OK(t, ui_window_set_view(w, 3, &fill.view, core_logged, &log));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)top.view.bounds.y, 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)top.view.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 800.0, (double)top.view.bounds.width, 0.01);
	DD_EXPECT_NEAR(t, 40.0, (double)left.view.bounds.y, 0.01);
	DD_EXPECT_NEAR(t, 200.0, (double)left.view.bounds.width, 0.01);
	DD_EXPECT_NEAR(t, 560.0, (double)left.view.bounds.height, 0.01);
	DD_EXPECT_NEAR(t, 200.0 + (double)bar, (double)fill.view.bounds.x, 0.01);
	DD_EXPECT_NEAR(t, 800.0 - 200.0 - (double)bar, (double)fill.view.bounds.width, 0.01);
	const int32_t line = 200 + (int32_t)(bar * 0.5f + 0.5f);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, line, 150) != ui_test_pixel(&fx->window, 0, line - 1, 150));
	DD_EXPECT_EQ_U64(t, ui_test_pixel(&fx->window, 0, line - 1, 150), ui_test_pixel(&fx->window, 0, line + 1, 150));
	const uint32_t background = ui_test_pixel(&fx->window, 0, line - 1, 150);
	DD_EXPECT_EQ_U64(t, background, ui_test_pixel(&fx->window, 0, line, 55));
	DD_EXPECT(t, background != ui_test_pixel(&fx->window, 0, line, 60));
	DD_EXPECT(t, background != ui_test_pixel(&fx->window, 0, line, 580));
	DD_EXPECT_EQ_U64(t, background, ui_test_pixel(&fx->window, 0, line, 585));
	for (int32_t y = 314; y <= 326; y += 6)
	{
		DD_EXPECT(t, background != ui_test_pixel(&fx->window, 0, line - 1, y));
		DD_EXPECT_EQ_U64(t, background, ui_test_pixel(&fx->window, 0, line - 1, y + 3));
	}
	/* The bar between them drags the slot's size. */
	DD_EXPECT(t, ui_test_drag(&fx->window, ui_pointf(200.0f + bar * 0.5f, 300.0f),
	                          ui_pointf(250.0f + bar * 0.5f, 300.0f), 4));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 250.0, (double)(ui_window_slot_size(w, 2)), 1.0);
	DD_EXPECT_NEAR(t, 250.0, (double)left.view.bounds.width, 1.0);
	DD_EXPECT(t, ui_test_down(&fx->window, 250.0f + bar * 0.5f, 300.0f, UI_POINTER_LEFT, 1));
	DD_EXPECT(t, ui_test_move(&fx->window, 540.0f, 300.0f));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 800.0 / 3.0, (double)left.view.bounds.width, 0.01);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 250.0, (double)left.view.bounds.width, 1.0);
	ui_test_resize(&fx->window, core_size(600, 600), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 200.0, (double)left.view.bounds.width, 0.01);
	ui_test_resize(&fx->window, core_size(800, 600), 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 250.0, (double)left.view.bounds.width, 1.0);
	/* Held to its limits. */
	ui_window_set_slot_size(w, 2, 10.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 50.0, (double)left.view.bounds.width, 0.01);
	/* Hidden, it takes no room. */
	ui_window_show_slot(w, 2, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, !ui_window_slot_shown(w, 2));
	DD_EXPECT_NEAR(t, 0.0, (double)fill.view.bounds.x, 0.01);
	DD_EXPECT_NEAR(t, 800.0, (double)fill.view.bounds.width, 0.01);
	ui_window_show_slot(w, 2, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 50.0, (double)left.view.bounds.width, 0.01);
	ui_test_end(fx);
}

static void test_view_moves_and_slot_hides(dd_test* t)
{
	/* Two slots over the same room, so that hiding one changes the bounds of no other. */
	static const ui_slot slots[2] = {{1, UI_FILL, {0, 0, 0, 0}, 0, 0, 0}, {2, UI_FILL, {0, 0, 0, 0}, 0, 0, 0}};
	core_view v;
	core_log log;
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_window* const w = fx->window.w;
	memset(&log, 0, sizeof log);
	core_view_init(&v, ui_def_list_make(button_def, 2), "moved");
	ui_window_set_slots(w, (ui_slot_list){slots, 2});
	DD_EXPECT_OK(t, ui_window_set_view(w, 1, &v.view, core_logged, &log));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_OK(t, ui_window_set_view(w, 2, &v.view, core_logged, &log));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_window_view(w, 1) == NULL);
	DD_EXPECT(t, ui_window_view(w, 2) == &v.view);
	DD_EXPECT_NEAR(t, 320.0, (double)v.view.bounds.width, 0.01);
	DD_EXPECT_EQ_U64(t, CORE_LOG, core_find(&log, 'm', UI_EV_CLOSED, 0));
	const uint64_t drawn = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	/* What it already is asks for no frame. */
	const uint32_t asked = fx->host.invalidated;
	ui_enable(&v.view, button_def[1].id, true);
	DD_EXPECT_EQ_U64(t, asked, fx->host.invalidated);
	DD_EXPECT(t, !ui_test_frame(&fx->window));
	/* A hidden slot's layer leaves the list, so the frame changed; shown again it is drawn whole. */
	const uint64_t paints = w->paints;
	ui_window_show_slot(w, 2, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, fx->window.last.layer_count);
	DD_EXPECT(t, w->paints != paints);
	ui_window_show_slot(w, 2, true);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, drawn, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	ui_test_end(fx);
}

static void test_hiding_the_focused_slot_moves_the_keyboard(dd_test* t)
{
	static const ui_slot slots[2] = {{1, UI_LEFT, {100, 0, 0, 0}, 0, 0, 0}, {2, UI_FILL, {0, 0, 0, 0}, 0, 0, 0}};
	core_view left;
	core_view fill;
	core_log log;
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_window* const w = fx->window.w;
	memset(&log, 0, sizeof log);
	core_view_init(&left, ui_def_list_make(button_def, 2), "left");
	core_view_init(&fill, ui_def_list_make(button_def, 2), "fill");
	ui_window_set_slots(w, (ui_slot_list){slots, 2});
	DD_EXPECT_OK(t, ui_window_set_view(w, 1, &left.view, core_logged, &log));
	DD_EXPECT_OK(t, ui_window_set_view(w, 2, &fill.view, core_logged, &log));
	DD_EXPECT(t, ui_focus(&fill.view, button_def[1].id));
	DD_EXPECT(t, ui_window_focus(w) == &fill.view);
	ui_window_show_slot(w, 2, false);
	DD_EXPECT(t, ui_window_focus(w) == &left.view);
	ui_window_show_slot(w, 1, false);
	DD_EXPECT(t, ui_window_focus(w) == NULL);
	ui_window_show_slot(w, 2, true);
	DD_EXPECT(t, ui_window_focus(w) == &fill.view);
	ui_window_show_slot(w, 1, true);
	DD_EXPECT(t, ui_window_focus(w) == &fill.view);
	ui_test_end(fx);
}

static void test_timers(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	core_view_init(&v, ui_def_list_make(button_def, 2), "timed");
	fx = core_begin(t, NULL, &v.view, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 7, 100));
	ui_test_advance(&fx->window, 0.11);
	ui_test_advance(&fx->window, 0.11);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_TIMER) >= 2);
	DD_EXPECT(t, ui_test_last(&fx->heard, UI_EV_TIMER) != NULL && ui_test_last(&fx->heard, UI_EV_TIMER)->id == 7);
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 7, 0));
	ui_test_recorder_clear(&fx->heard);
	ui_test_advance(&fx->window, 0.3);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_TIMER));
	/* A timer started after the window was quiet - its clock the last tick's - runs from the host's time, not from
	   that tick's: it does not fire at the next tick. */
	fx->host.now += 5.0;
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 8, 100));
	ui_test_advance(&fx->window, 0.05);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_TIMER));
	ui_test_advance(&fx->window, 0.06);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TIMER));
	ui_test_end(fx);
}

static void test_posts_and_closing(dd_test* t)
{
	core_view v;
	core_view other;
	ui_test_fixture* fx;
	uint8_t payload[3] = {1, 2, 3};
	core_view_init(&v, ui_def_list_make(button_def, 2), "posted");
	core_view_init(&other, ui_def_list_make(button_def, 2), "other");
	fx = core_begin(t, NULL, &v.view, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_window_post(fx->window.w, &v.view, 5, dd_view_u8_make(payload, 3), v.view.generation));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_POSTED));
	DD_EXPECT(t, !ui_window_post(fx->window.w, &other.view, 5, dd_view_u8_make(payload, 3), 0));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_POSTED));
	DD_EXPECT(t, ui_window_may_close(fx->window.w));
	fx->heard.refuse_close = true;
	DD_EXPECT(t, !ui_window_may_close(fx->window.w));
	fx->heard.refuse_close = false;
	ui_test_end(fx);
}

static const dd_test_case window_cases[] = {
	{"size_and_init", test_size_and_init},
	{"opened_and_closed", test_opened_and_closed},
	{"close_inside_callback", test_close_inside_callback},
	{"swap_inside_callback", test_swap_inside_callback},
	{"slots_and_splitter", test_slots_and_splitter},
	{"view_moves_and_slot_hides", test_view_moves_and_slot_hides},
	{"hiding_the_focused_slot_moves_the_keyboard", test_hiding_the_focused_slot_moves_the_keyboard},
	{"timers", test_timers},
	{"posts_and_closing", test_posts_and_closing},
};

const dd_test_suite ui_core_window_suite = {"core_window", window_cases, sizeof window_cases / sizeof window_cases[0]};

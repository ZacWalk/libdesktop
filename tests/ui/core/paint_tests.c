// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the paint suite - a view's layer drawn whole when it is new, nothing drawn when nothing changed, the damage
// of one label written again and of a control hidden, a theme that draws every view again, a frame the arena refuses
// left for the next, pictures fitted to a box, the transition curves, and a golden of a plain view.

#include "core_tests.h"

enum
{
	ID_ONE = 1,
	ID_TWO,
	ID_GO
};

static const ui_def labels_def[] = {
	{.kind = UI_COLUMN, .children = 3, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_LABEL,
     .id = ID_ONE,
     .state = offsetof(core_view, label),
     .buffer = offsetof(core_view, text),
     .capacity = sizeof(((core_view*)0)->text[0])},
	{.kind = UI_LABEL,
     .id = ID_TWO,
     .state = offsetof(core_view, label) + 1 * sizeof(ui_label_state),
     .buffer = offsetof(core_view, text) + 1 * sizeof(((core_view*)0)->text[0]),
     .capacity = sizeof(((core_view*)0)->text[1])},
	{.kind = UI_BUTTON, .id = ID_GO, .text = DD_STR("Go"), .state = offsetof(core_view, button)},
};

static ui_test_fixture* begin(dd_test* t, core_view* v)
{
	core_view_init(v, ui_def_list_make(labels_def, 4), "paint");
	(void)snprintf(v->text[0], sizeof v->text[0], "One");
	(void)snprintf(v->text[1], sizeof v->text[1], "Two");
	return core_begin(t, NULL, &v->view, 320, 200);
}

/* The window's layer for view, in the last frame; null where it was not listed. */
static const ui_layer* layer_of(const ui_test_window* tw, const ui_view* view)
{
	size_t i;
	for (i = 0; i < tw->last.layer_count; ++i)
	{
		if (tw->last.layers[i].key == view->layer)
		{
			return &tw->last.layers[i];
		}
	}
	return NULL;
}

static ld_rect pixels_of(ld_rectf r)
{
	ld_rect out;
	out.left = (int32_t)r.x;
	out.top = (int32_t)r.y;
	out.right = (int32_t)(r.x + r.width + 0.999f);
	out.bottom = (int32_t)(r.y + r.height + 0.999f);
	return out;
}

/* Whether inner lies within outer grown by slack pixels on every side. */
static bool within(ld_rect inner, ld_rect outer, int32_t slack)
{
	return inner.left >= outer.left - slack && inner.top >= outer.top - slack && inner.right <= outer.right + slack &&
	       inner.bottom <= outer.bottom + slack;
}

static bool overlaps(ld_rect a, ld_rect b)
{
	return !ld_rect_is_empty(ld_rect_intersect(a, b));
}

/* A colour of a theme (0xAABBGGRR) as a picture's pixel reads (0xAARRGGBB). */
static uint32_t argb_of(ui_color c)
{
	return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
}

static void test_new_layer_drawn_whole(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	const ui_layer* l;
	core_view_init(&v, ui_def_list_make(labels_def, 4), "paint");
	fx = ui_test_begin(t, NULL, core_size(320, 200), 1.0f);
	if (fx == NULL)
	{
		return;
	}
	ui_window_set_slots(fx->window.w, core_one_slot());
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, ui_test_record, &fx->heard));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	l = layer_of(&fx->window, &v.view);
	if (DD_EXPECT(t, l != NULL))
	{
		DD_EXPECT(t, (l->flags & UI_LAYER_NEW) != 0);
		DD_EXPECT(t, (l->flags & UI_LAYER_DRAWN) != 0);
		DD_EXPECT(t, l->list != NULL);
		DD_EXPECT_EQ_I64(t, 320, l->bounds.right - l->bounds.left);
		DD_EXPECT_EQ_I64(t, 200, l->bounds.bottom - l->bounds.top);
		DD_EXPECT_NEAR(t, 1.0, (double)l->opacity, 0.001);
	}
	DD_EXPECT_EQ_U64(t, 0, fx->window.last.surface_count);
	ui_test_end(fx);
}

static void test_still_frame_draws_nothing(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	uint64_t before;
	if (fx == NULL)
	{
		return;
	}
	before = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	DD_EXPECT(t, !ui_test_frame(&fx->window));
	DD_EXPECT(t, ld_rect_is_empty(fx->window.last.damage));
	DD_EXPECT_EQ_U64(t, before, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	/* An update that changes nothing that shows draws nothing either. */
	ui_update(&v.view, ID_ONE);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ld_rect_is_empty(fx->window.last.damage));
	DD_EXPECT_EQ_U64(t, before, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	ui_test_end(fx);
}

static void test_one_label_damaged(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	ld_rect one;
	ld_rect two;
	ld_rect go;
	ld_rect damage;
	const ui_layer* l;
	uint64_t before;
	if (fx == NULL)
	{
		return;
	}
	one = pixels_of(ui_test_rect(&v.view, ID_ONE));
	go = pixels_of(ui_test_rect(&v.view, ID_GO));
	before = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	DD_EXPECT_OK(t, ui_set_text(&v.view, ID_TWO, dd_string_cstr("Twenty")));
	DD_EXPECT(t, ui_test_frame(&fx->window));
	two = pixels_of(ui_test_rect(&v.view, ID_TWO));
	l = layer_of(&fx->window, &v.view);
	if (DD_EXPECT(t, l != NULL))
	{
		DD_EXPECT(t, (l->flags & UI_LAYER_NEW) == 0);
		DD_EXPECT(t, (l->flags & UI_LAYER_DRAWN) != 0);
	}
	damage = fx->window.last.damage;
	DD_EXPECT(t, !ld_rect_is_empty(damage));
	/* Only the label that changed is drawn again: not the label above it, nor the button below. */
	DD_EXPECT(t, within(damage, two, 2));
	DD_EXPECT(t, !overlaps(damage, one));
	DD_EXPECT(t, !overlaps(damage, go));
	DD_EXPECT(t, before != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	DD_EXPECT_STR(t, "Twenty", dd_string_cstr(v.text[1]));
	ui_test_end(fx);
}

/* A label's colour set at run time draws it again in that colour, and 0 gives it back its style's. */
static void test_label_colour_at_run_time(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	uint64_t before;
	if (fx == NULL)
	{
		return;
	}
	before = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	v.label[1].color = fx->window.w->theme.error;
	ui_update(&v.view, ID_TWO);
	DD_EXPECT(t, ui_test_frame(&fx->window));
	DD_EXPECT(t, within(fx->window.last.damage, pixels_of(ui_test_rect(&v.view, ID_TWO)), 2));
	DD_EXPECT(t, before != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	v.label[1].color = 0;
	ui_update(&v.view, ID_TWO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, before, ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	ui_test_end(fx);
}

static void test_hidden_control_damages(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	ld_rect go;
	ld_rect damage;
	if (fx == NULL)
	{
		return;
	}
	go = pixels_of(ui_test_rect(&v.view, ID_GO));
	ui_show(&v.view, ID_GO, false);
	DD_EXPECT(t, ui_test_frame(&fx->window));
	damage = fx->window.last.damage;
	/* Where it was is drawn again, as the ground. */
	DD_EXPECT(t, within(go, damage, 1));
	DD_EXPECT(t, ui_test_rect(&v.view, ID_GO).width <= 0.0f);
	DD_EXPECT_EQ_U64(t, argb_of(fx->window.w->theme.ground) | 0xFF000000u,
	                 ui_test_pixel(&fx->window, 0, (go.left + go.right) / 2, (go.top + go.bottom) / 2) | 0xFF000000u);
	ui_show(&v.view, ID_GO, true);
	DD_EXPECT(t, ui_test_frame(&fx->window));
	DD_EXPECT(t, within(go, fx->window.last.damage, 1));
	ui_test_end(fx);
}

static void test_theme_draws_again(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	ui_theme dark;
	const ui_layer* l;
	if (fx == NULL)
	{
		return;
	}
	ui_theme_defaults(true, &dark);
	ui_window_set_theme(fx->window.w, &dark);
	DD_EXPECT(t, ui_test_frame(&fx->window));
	l = layer_of(&fx->window, &v.view);
	if (DD_EXPECT(t, l != NULL))
	{
		DD_EXPECT(t, (l->flags & UI_LAYER_NEW) != 0);
	}
	DD_EXPECT_EQ_U64(t, argb_of(dark.ground) | 0xFF000000u, ui_test_pixel(&fx->window, 0, 2, 2) | 0xFF000000u);
	DD_EXPECT(t, !ui_test_frame(&fx->window));
	ui_test_end(fx);
}

static void test_chrome_band(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_DOCK, .children = 2},
		{.kind = UI_ROW, .height = 20, .dock = UI_TOP, .state = offsetof(core_view, box), .flags = UI_CHROME},
		{.kind = UI_ROW, .height = 20, .dock = UI_BOTTOM, .state = offsetof(core_view, root), .flags = UI_CHROME},
	};
	core_view v;
	core_view_init(&v, ui_def_list_make(def, 3), "chrome");
	ui_test_fixture* fx = core_begin(t, NULL, &v.view, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	for (int dark = 0; dark <= 1; ++dark)
	{
		ui_theme theme;
		ui_theme_defaults(dark != 0, &theme);
		ui_window_set_theme(fx->window.w, &theme);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_U64(t, argb_of(theme.chrome), ui_test_pixel(&fx->window, 0, 0, 0));
		DD_EXPECT_EQ_U64(t, argb_of(theme.chrome), ui_test_pixel(&fx->window, 0, 319, 199));
		DD_EXPECT_EQ_U64(t, argb_of(theme.ground), ui_test_pixel(&fx->window, 0, 0, 20));
	}
	ui_test_end(fx);
}

static void test_refused_frame_waits(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	uint8_t small[64];
	dd_arena tiny;
	ui_frame f;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, ui_set_text(&v.view, ID_ONE, dd_string_cstr("Changed")));
	dd_arena_init(&tiny, dd_slice_u8_make(small, sizeof small));
	DD_EXPECT(t, !ui_window_frame(fx->window.w, &tiny, &f));
	/* The view is still to be drawn: the next frame with room draws it. */
	DD_EXPECT(t, ui_test_frame(&fx->window));
	DD_EXPECT(t, overlaps(fx->window.last.damage, pixels_of(ui_test_rect(&v.view, ID_ONE))));
	ui_test_end(fx);
}

static void test_fit_rect(dd_test* t)
{
	ld_size wide = {200, 100};
	ld_size small = {40, 30};
	ld_rectf box = {0.0f, 0.0f, 100.0f, 100.0f};
	ld_rectf r = ui_fit_rect(wide, DD_ORIENTATION_TOP_LEFT, box, UI_FIT_CONTAIN);
	DD_EXPECT_NEAR(t, 100.0, (double)r.width, 0.01);
	DD_EXPECT_NEAR(t, 50.0, (double)r.height, 0.01);
	DD_EXPECT_NEAR(t, 25.0, (double)r.y, 0.01);
	r = ui_fit_rect(wide, DD_ORIENTATION_TOP_LEFT, box, UI_FIT_COVER);
	DD_EXPECT_NEAR(t, 200.0, (double)r.width, 0.01);
	DD_EXPECT_NEAR(t, -50.0, (double)r.x, 0.01);
	r = ui_fit_rect(wide, DD_ORIENTATION_TOP_LEFT, box, UI_FIT_STRETCH);
	DD_EXPECT_NEAR(t, 100.0, (double)r.width, 0.01);
	DD_EXPECT_NEAR(t, 100.0, (double)r.height, 0.01);
	r = ui_fit_rect(small, DD_ORIENTATION_TOP_LEFT, box, UI_FIT_INTEGER);
	DD_EXPECT_NEAR(t, 80.0, (double)r.width, 0.01);
	DD_EXPECT_NEAR(t, 60.0, (double)r.height, 0.01);
	DD_EXPECT_NEAR(t, 10.0, (double)r.x, 0.01);
	DD_EXPECT_NEAR(t, 20.0, (double)r.y, 0.01);
	/* Turned a quarter, a wide picture stands tall. */
	r = ui_fit_rect(wide, DD_ORIENTATION_RIGHT_TOP, box, UI_FIT_CONTAIN);
	DD_EXPECT_NEAR(t, 50.0, (double)r.width, 0.01);
	DD_EXPECT_NEAR(t, 100.0, (double)r.height, 0.01);
	r = ui_fit_rect(core_size(0, 0), DD_ORIENTATION_TOP_LEFT, box, UI_FIT_CONTAIN);
	DD_EXPECT_NEAR(t, 0.0, (double)r.width, 0.01);
}

static void test_curves(dd_test* t)
{
	static const uint32_t curves[] = {UI_CURVE_EASE_OUT, UI_CURVE_LINEAR, UI_CURVE_EASE_IN, UI_CURVE_EASE_IN_OUT};
	size_t i;
	for (i = 0; i < sizeof curves / sizeof curves[0]; ++i)
	{
		float last = 0.0f;
		int k;
		DD_EXPECT_NEAR(t, 0.0, (double)(ui_curve(curves[i], 0.0f)), 0.0001);
		DD_EXPECT_NEAR(t, 1.0, (double)(ui_curve(curves[i], 1.0f)), 0.0001);
		DD_EXPECT_NEAR(t, 1.0, (double)(ui_curve(curves[i], 2.0f)), 0.0001);
		DD_EXPECT_NEAR(t, 0.0, (double)(ui_curve(curves[i], -1.0f)), 0.0001);
		for (k = 1; k <= 10; ++k)
		{
			float v = ui_curve(curves[i], (float)k / 10.0f);
			DD_EXPECT(t, v >= last);
			last = v;
		}
	}
	DD_EXPECT_NEAR(t, 0.5, (double)(ui_curve(UI_CURVE_LINEAR, 0.5f)), 0.0001);
	DD_EXPECT(t, ui_curve(UI_CURVE_EASE_OUT, 0.5f) > 0.5f);
	DD_EXPECT(t, ui_curve(UI_CURVE_EASE_IN, 0.5f) < 0.5f);
	DD_EXPECT_NEAR(t, 0.5, (double)(ui_curve(UI_CURVE_EASE_IN_OUT, 0.5f)), 0.0001);
}

static const ui_def fading_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 8, .gap = 8, .state = offsetof(core_view, root)},
	{.kind = UI_LABEL,
     .id = ID_ONE,
     .state = offsetof(core_view, label),
     .buffer = offsetof(core_view, text),
     .capacity = sizeof(((core_view*)0)->text[0])},
	{.kind = UI_LABEL,
     .id = ID_TWO,
     .motion = UI_MOTION_FADE,
     .duration = 100,
     .state = offsetof(core_view, label) + 1 * sizeof(ui_label_state),
     .buffer = offsetof(core_view, text) + 1 * sizeof(((core_view*)0)->text[0]),
     .capacity = sizeof(((core_view*)0)->text[1])},
};

/* A control that fades is ticked from the window's list of what animates until it is done; then nothing more is drawn. */
static void test_fade_ticks_until_done(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx;
	uint32_t frames = 0;
	core_view_init(&v, ui_def_list_make(fading_def, 3), "fade");
	(void)snprintf(v.text[0], sizeof v.text[0], "One");
	(void)snprintf(v.text[1], sizeof v.text[1], "Two");
	fx = core_begin(t, NULL, &v.view, 320, 200);
	if (fx == NULL)
	{
		return;
	}
	ui_test_advance(&fx->window, 0.01);
	ui_show(&v.view, ID_TWO, false);
	DD_EXPECT(t, fx->window.w->animating_count == 1);
	while (frames < 32 && ui_test_frame(&fx->window))
	{
		ui_test_advance(&fx->window, 0.02);
		frames += 1;
	}
	DD_EXPECT(t, frames >= 3 && frames < 32);
	DD_EXPECT_EQ_U64(t, 0, fx->window.w->animating_count);
	DD_EXPECT(t, ui_test_rect(&v.view, ID_TWO).width <= 0.0f);
	ui_test_end(fx);
}

static void test_golden_basic(dd_test* t)
{
	core_view v;
	ui_test_fixture* fx = begin(t, &v);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_golden(t, "core_paint_basic", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case paint_cases[] = {
	{"new_layer_drawn_whole", test_new_layer_drawn_whole},
	{"still_frame_draws_nothing", test_still_frame_draws_nothing},
	{"one_label_damaged", test_one_label_damaged},
	{"label_colour_at_run_time", test_label_colour_at_run_time},
	{"hidden_control_damages", test_hidden_control_damages},
	{"theme_draws_again", test_theme_draws_again},
	{"chrome_band", test_chrome_band},
	{"refused_frame_waits", test_refused_frame_waits},
	{"fit_rect", test_fit_rect},
	{"curves", test_curves},
	{"fade_ticks_until_done", test_fade_ticks_until_done},
	{"golden_basic", test_golden_basic},
};

const dd_test_suite ui_core_paint_suite = {"core_paint", paint_cases, sizeof paint_cases / sizeof paint_cases[0]};

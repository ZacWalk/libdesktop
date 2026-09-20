// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the presenting suite: what a window shows is its ui's layers as the CPU rasteriser drew them, composited,
// and the screenshot is those pixels - a canvas's fills where it put them, its blends as the rasteriser blends, the
// views of two slots each in its place and a dialog's over its owner where it lies; a change draws the part it changed;
// a resize draws the whole; a window nobody can see draws nothing until it can be seen; and what a screenshot refuses.

#include "platform_tests.h"

#include "libdesktop/draw/test_host.h"
#include "libdesktop/platform/image.h"
#include "pf_internal.h"
#include "../../src/draw/video.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum
{
	SHOT_PIXELS = 1024 * 768
};

static uint32_t shot_pixels[SHOT_PIXELS];

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static ld_rect rect_of(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	ld_rect r;
	r.left = left;
	r.top = top;
	r.right = right;
	r.bottom = bottom;
	return r;
}

/* The window's screenshot into shot_pixels, as wide as its client area: its size, or zero where it failed. */
static ld_size screenshot(dd_test* t, uint64_t key)
{
	ld_size none = size_of(0, 0);
	pf_window_info info;
	if (!DD_EXPECT_OK(t, pf_window_get(key, &info)))
	{
		return none;
	}
	if ((size_t)info.size.width * (size_t)info.size.height > SHOT_PIXELS)
	{
		return none;
	}
	dd_image_slice out;
	memset(&out, 0, sizeof out);
	out.pixels = (uint8_t*)shot_pixels;
	out.stride = (ptrdiff_t)info.size.width * 4;
	out.width = info.size.width;
	out.height = info.size.height;
	out.format = DD_PIXEL_BGRA8;
	if (!DD_EXPECT_OK(t, pf_window_screenshot(key, out)))
	{
		return none;
	}
	return info.size;
}

/* The pixel at x, y of the last screenshot, as 0xRRGGBB. */
static uint32_t rgb_at(ld_size size, int32_t x, int32_t y)
{
	if (x < 0 || y < 0 || x >= size.width || y >= size.height)
	{
		return 0xFFFFFFFFu;
	}
	return shot_pixels[(size_t)y * (size_t)size.width + (size_t)x] & 0xFFFFFFu;
}

static bool near_rgb(uint32_t a, uint32_t b, uint32_t tolerance)
{
	for (uint32_t shift = 0; shift < 24; shift += 8)
	{
		const int32_t ca = (int32_t)((a >> shift) & 0xFFu);
		const int32_t cb = (int32_t)((b >> shift) & 0xFFu);
		if ((uint32_t)abs(ca - cb) > tolerance)
		{
			return false;
		}
	}
	return true;
}

static draw_color colour(uint32_t rgb)
{
	return draw_color_rgba8((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu, 255);
}

static ld_rect offset_rect(ld_rect r, ld_rect by)
{
	return rect_of(r.left + by.left, r.top + by.top, r.right + by.left, r.bottom + by.top);
}

/* ---- What a canvas draws ---------------------------------------------------------------------------------------- */

typedef struct strips
{
	uint32_t red; /* the red of the ground, which a test changes */
} strips;

/* A ground of (10, 20, 30) and three bars, red, green and blue, at fixed places from the canvas's corner. */
static void paint_bars(pt_fixture* f, uint64_t window, const ui_view* view, const ui_paint_event* paint)
{
	(void)window;
	(void)view;
	const strips* s = (const strips*)f->user;
	const uint32_t ground = ((s != NULL ? s->red : 10u) << 16) | 0x141Eu;
	draw_list_fill_rect(paint->rec, paint->pixels, colour(ground));
	draw_list_fill_rect(paint->rec, offset_rect(rect_of(10, 10, 60, 40), paint->pixels), colour(0xFA0000u));
	draw_list_fill_rect(paint->rec, offset_rect(rect_of(70, 10, 120, 40), paint->pixels), colour(0x00FA00u));
	draw_list_fill_rect(paint->rec, offset_rect(rect_of(130, 10, 180, 40), paint->pixels), colour(0x0000FAu));
}

static void test_the_screenshot_is_what_the_canvas_drew(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.paint = paint_bars;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_canvas(&f, PT_MAIN, 0, size_of(400, 240)));
	pt_settle(&f);
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, !info.gpu);
	const ld_size size = screenshot(t, PT_MAIN);
	DD_EXPECT_EQ_I64(t, info.size.width, size.width);
	DD_EXPECT_EQ_I64(t, info.size.height, size.height);
	DD_EXPECT_EQ_U64(t, 0x0A141Eu, rgb_at(size, 200, 100));
	DD_EXPECT_EQ_U64(t, 0x0A141Eu, rgb_at(size, 65, 20));
	DD_EXPECT_EQ_U64(t, 0xFA0000u, rgb_at(size, 30, 20));
	DD_EXPECT_EQ_U64(t, 0x00FA00u, rgb_at(size, 90, 20));
	DD_EXPECT_EQ_U64(t, 0x0000FAu, rgb_at(size, 150, 20));
	/* Opaque, as the window is. */
	DD_EXPECT_EQ_U64(t, 0xFF000000u, shot_pixels[0] & 0xFF000000u);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* White and black at rising alpha over a ground: the screenshot blends as the rasteriser does. */
static void paint_strips(pt_fixture* f, uint64_t window, const ui_view* view, const ui_paint_event* paint)
{
	(void)f;
	(void)window;
	(void)view;
	draw_list_fill_rect(paint->rec, paint->pixels, colour(0x604020u));
	for (uint32_t i = 0; i < 8; ++i)
	{
		const uint32_t alpha = 1u + 32u * i;
		const ld_rect white = offset_rect(rect_of((int32_t)i * 20, 0, (int32_t)i * 20 + 20, 20), paint->pixels);
		const ld_rect black = offset_rect(rect_of((int32_t)i * 20, 20, (int32_t)i * 20 + 20, 40), paint->pixels);
		draw_list_fill_rect(paint->rec, white, draw_color_rgba8(255, 255, 255, alpha));
		draw_list_fill_rect(paint->rec, black, draw_color_rgba8(0, 0, 0, alpha));
	}
}

static uint32_t blend(uint32_t under, uint32_t over, uint32_t alpha)
{
	uint32_t out = 0;
	for (uint32_t shift = 0; shift < 24; shift += 8)
	{
		const uint32_t u = (under >> shift) & 0xFFu;
		const uint32_t o = (over >> shift) & 0xFFu;
		out |= ((o * alpha + u * (255u - alpha) + 127u) / 255u) << shift;
	}
	return out;
}

static void test_the_screenshot_blends_as_the_rasteriser(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.paint = paint_strips;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_canvas(&f, PT_MAIN, 0, size_of(240, 120)));
	pt_settle(&f);
	const ld_size size = screenshot(t, PT_MAIN);
	uint32_t wrong = 0;
	for (uint32_t i = 0; i < 8; ++i)
	{
		const uint32_t alpha = 1u + 32u * i;
		if (!near_rgb(blend(0x604020u, 0xFFFFFFu, alpha), rgb_at(size, (int32_t)i * 20 + 10, 10), 2) ||
		    !near_rgb(blend(0x604020u, 0x000000u, alpha), rgb_at(size, (int32_t)i * 20 + 10, 30), 2))
		{
			++wrong;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, wrong);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The test view's window: the ground, text and controls make several colours. */
static void test_the_test_view_is_drawn(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(400, 240)));
	pt_settle(&f);
	const ld_size size = screenshot(t, PT_MAIN);
	uint32_t seen[16];
	uint32_t distinct = 0;
	for (int32_t y = 0; y < size.height && distinct < 16; y += 2)
	{
		for (int32_t x = 0; x < size.width && distinct < 16; x += 2)
		{
			const uint32_t c = rgb_at(size, x, y);
			bool known = false;
			for (uint32_t i = 0; i < distinct; ++i)
			{
				known = known || seen[i] == c;
			}
			if (!known)
			{
				seen[distinct++] = c;
			}
		}
	}
	DD_EXPECT(t, distinct >= 6);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- What a change draws ---------------------------------------------------------------------------------------- */

static void test_a_hover_draws_the_part_it_changed(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	const uint64_t frames = pt_frames(PT_MAIN);
	ld_point button;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &button));
	(void)pt_move(PT_MAIN, button);
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	const int64_t area = (int64_t)(info.damage.right - info.damage.left) * (info.damage.bottom - info.damage.top);
	const int64_t all = (int64_t)info.size.width * info.size.height;
	DD_EXPECT(t, area > 0 && area < all / 2);
	DD_EXPECT(t, button.x >= info.damage.left && button.x < info.damage.right && button.y >= info.damage.top &&
	                 button.y < info.damage.bottom);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_an_update_draws_the_canvas_again(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	strips s;
	s.red = 10;
	f.user = &s;
	f.paint = paint_bars;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_canvas(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_settle(&f);
	const uint64_t frames = pt_frames(PT_MAIN);
	s.red = 200;
	ui_update(&pt_canvas_of(&f, PT_MAIN)->view, PT_ID_CANVAS);
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, info.damage.left <= 50 && info.damage.right > 50 && info.damage.top <= 50 && info.damage.bottom > 50);
	const ld_size size = screenshot(t, PT_MAIN);
	DD_EXPECT_EQ_U64(t, 0xC8141Eu, rgb_at(size, 50, 50));
	/* Nothing changed: nothing more is drawn. */
	pt_settle(&f);
	const uint64_t settled = pt_frames(PT_MAIN);
	pt_pump_for(&f, 60);
	DD_EXPECT_EQ_U64(t, settled, pt_frames(PT_MAIN));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_resize_draws_the_whole(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.paint = paint_bars;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_canvas(&f, PT_MAIN, 0, size_of(400, 240)));
	pt_settle(&f);
	const uint64_t frames = pt_frames(PT_MAIN);
	DD_EXPECT_OK(t, pf_window_set_size(PT_MAIN, size_of(300, 200)));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	pt_settle(&f);
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT_EQ_I64(t, 0, info.damage.left);
	DD_EXPECT_EQ_I64(t, 0, info.damage.top);
	DD_EXPECT_EQ_I64(t, info.size.width, info.damage.right);
	DD_EXPECT_EQ_I64(t, info.size.height, info.damage.bottom);
	const ld_size size = screenshot(t, PT_MAIN);
	DD_EXPECT_EQ_I64(t, info.size.width, size.width);
	DD_EXPECT_EQ_U64(t, 0xFA0000u, rgb_at(size, 30, 20));
	DD_EXPECT_EQ_U64(t, 0x0A141Eu, rgb_at(size, size.width - 2, size.height - 2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_window_nobody_sees_draws_nothing(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	strips s;
	s.red = 10;
	f.user = &s;
	f.paint = paint_bars;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_canvas(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_settle(&f);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MINIMISE));
	pt_pump_for(&f, 30);
	const uint64_t frames = pt_frames(PT_MAIN);
	s.red = 0x60;
	ui_update(&pt_canvas_of(&f, PT_MAIN)->view, PT_ID_CANVAS);
	pt_pump_for(&f, 80);
	DD_EXPECT_EQ_U64(t, frames, pt_frames(PT_MAIN));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_RESTORE));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	pt_settle(&f);
	const ld_size size = screenshot(t, PT_MAIN);
	DD_EXPECT_EQ_U64(t, 0x60141Eu, rgb_at(size, size.width - 2, size.height - 2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_what_a_screenshot_refuses(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	dd_image_slice out;
	memset(&out, 0, sizeof out);
	out.pixels = (uint8_t*)shot_pixels;
	out.stride = 200 * 4;
	out.width = 200;
	out.height = 120;
	out.format = DD_PIXEL_BGRA8;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_screenshot(99, out));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, PF_WINDOW_HIDDEN, size_of(200, 120)));
	pt_pump_for(&f, 60);
	/* A window not shown yet owes a frame it cannot show: the loop waits rather than offering it pass after pass. */
	uint32_t passes = 0;
	const uint64_t start = sys_monotonic_ns();
	while ((sys_monotonic_ns() - start) / 1000000u < 200)
	{
		(void)pf_pump(50);
		++passes;
	}
	DD_EXPECT(t, passes <= 20);
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, !info.visible);
	DD_EXPECT_EQ_U64(t, 0, info.frames);
	out.width = info.size.width;
	out.height = info.size.height;
	out.stride = (ptrdiff_t)info.size.width * 4;
	/* Before a first frame there is nothing to show. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_screenshot(PT_MAIN, out));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_SHOW));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, 1));
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, info.visible);
	DD_EXPECT_OK(t, pf_window_screenshot(PT_MAIN, out));
	/* Pixels of another size or format are refused. */
	dd_image_slice wide = out;
	wide.width += 1;
	wide.stride += 4;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_screenshot(PT_MAIN, wide));
	dd_image_slice grey = out;
	grey.format = DD_PIXEL_BGRX8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_screenshot(PT_MAIN, grey));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Layers ----------------------------------------------------------------------------------------------------- */

/* The canvases fill with the colour their view asks for: the main window's canvas blue, a dialog's green. */
static void paint_by_view(pt_fixture* f, uint64_t window, const ui_view* view, const ui_paint_event* paint)
{
	(void)window;
	const ui_view* dialog = (const ui_view*)f->user;
	draw_list_fill_rect(paint->rec, paint->pixels, colour(view == dialog ? 0x00C000u : 0x0000C0u));
}

static void test_a_dialog_is_in_its_owners_screenshot(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.paint = paint_by_view;
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(640, 480)));
	pt_view* dialog = pt_show_dialog(&f, PT_MAIN, 0);
	if (!DD_EXPECT(t, dialog != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	f.user = &dialog->view;
	ui_update(&dialog->view, PT_ID_CANVAS);
	pt_pump_for(&f, 60);
	pt_settle(&f);
	const pf_window* popup = NULL;
	for (uint32_t i = 0;; ++i)
	{
		const pf_window* p = pf_window_at(i);
		if (p == NULL)
		{
			break;
		}
		if (p->kind == PF_WINDOW_POPUP && !p->closing && p->framed)
		{
			popup = p;
		}
	}
	const ui_control* canvas = (const ui_control*)ui_state(&dialog->view, PT_ID_CANVAS);
	if (DD_EXPECT(t, popup != NULL && canvas != NULL))
	{
		const float scale = dialog->view.scale > 0.0f ? dialog->view.scale : 1.0f;
		const int32_t x = popup->bounds_in_owner.left +
		                  (int32_t)((dialog->view.bounds.x + canvas->bounds.x + canvas->bounds.width * 0.5f) * scale);
		const int32_t y = popup->bounds_in_owner.top +
		                  (int32_t)((dialog->view.bounds.y + canvas->bounds.y + canvas->bounds.height * 0.5f) * scale);
		const ld_size size = screenshot(t, PT_MAIN);
		DD_EXPECT_EQ_U64(t, 0x00C000u, rgb_at(size, x, y));
		/* And the owner's own canvas where the dialog does not cover it: inside the canvas, which the view's padding
		   keeps off the window's edges, beside the dialog. */
		pt_view* owner = pt_view_of(&f, PT_MAIN);
		const ui_control* own = owner != NULL ? (const ui_control*)ui_state(&owner->view, PT_ID_CANVAS) : NULL;
		ld_point owner_canvas = {0, 0};
		if (DD_EXPECT(t, own != NULL && pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &owner_canvas)))
		{
			const float owner_scale = owner->view.scale > 0.0f ? owner->view.scale : 1.0f;
			const int32_t left = (int32_t)ceilf((owner->view.bounds.x + own->bounds.x) * owner_scale) + 2;
			const int32_t right = (int32_t)floorf((owner->view.bounds.x + own->bounds.x + own->bounds.width) *
			                                      owner_scale) -
			                      3;
			const int32_t edge = popup->bounds_in_owner.left > left + 4 ? left : right;
			DD_EXPECT_EQ_U64(t, 0x0000C0u, rgb_at(size, edge, owner_canvas.y));
		}
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* Two slots, two views, two layers: each is composited where its slot lies. */
static const ui_slot two_slots[] = {{.slot = 7, .dock = UI_TOP, .split = {.initial = 60}},
                                    {.slot = 8, .dock = UI_FILL}};

static uint32_t plain_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	pt_fixture* f = (pt_fixture*)app;
	if (e->type == UI_EV_PAINT)
	{
		const uint32_t rgb = view == (const ui_view*)f->user ? 0xC00000u : 0x00C0C0u;
		draw_list_fill_rect(e->in.paint.rec, e->in.paint.pixels, colour(rgb));
	}
	return UI_DEFAULT;
}

typedef struct slot_view
{
	ui_view view;
	ui_canvas_state canvas;
} slot_view;

static const ui_def slot_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_CANVAS,
     .id = 1,
     .grow = 1,
     .min_height = 20,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(slot_view, canvas)},
};

static void slot_view_init(slot_view* v, const char* name)
{
	memset(v, 0, sizeof *v);
	v->view.def = slot_defs;
	v->view.count = (uint32_t)(sizeof slot_defs / sizeof slot_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr(name);
}

typedef struct retry_state
{
	uint32_t paints;
	uint32_t rgb;
	bool again;
} retry_state;

static void retry_invalidate(void* ctx, ui_window* ui)
{
	(void)ui;
	((pf_window*)ctx)->needs_frame = true;
}

static uint32_t retry_canvas(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	if (e->type == UI_EV_PAINT)
	{
		retry_state* state = app;
		++state->paints;
		draw_list_fill_rect(e->in.paint.rec, e->in.paint.pixels, colour(state->rgb));
		if (state->again)
		{
			state->again = false;
			state->rgb = 0x1469B3u;
			ui_update_view(view);
		}
	}
	return UI_DEFAULT;
}

static void test_retained_layer_recovers(dd_test* t)
{
	const draw_text_cache_config tc = {.fonts = 4,
	                                   .entries = 16,
	                                   .arena_bytes = 4096,
	                                   .scratch_glyphs = 64,
	                                   .scratch_lines = 16};
	const draw_text_host engine = draw_test_host();
	const dd_slice_u8 text = dd_slice_u8_make(dd_alloc(t->alloc, draw_text_cache_size(&tc)), draw_text_cache_size(&tc));
	const draw_textures_config xc = {.slots = 1};
	static const ui_app_def tables = {0};
	static const ui_slot slot = {.dock = UI_FILL};
	const ld_size size = {32, 32};
	pf_window w = {.client = size, .needs_frame = true};
	w.host.ctx = &w;
	w.host.invalidate = retry_invalidate;
	const ui_window_config config = {.host = &w.host, .tables = &tables, .scratch = &w.ui_scratch, .size = size};
	const size_t block_bytes = ui_window_size(&config);
	w.ui_block = dd_slice_u8_make(dd_alloc(t->alloc, block_bytes), block_bytes);
	dd_arena_init_growable(&w.ui_scratch, t->alloc, 4096);
	dd_arena_init_growable(&w.frame_arena, t->alloc, 4096);
	dd_arena_init_growable(&pf.scratch, t->alloc, 4096);
	dd_arena_init_growable(&pf.task_arenas[0], t->alloc, 4096);
	dd_arena_init_growable(&pf.pass, t->alloc, 4096);
	pf.alloc = *t->alloc;
	slot_view v;
	slot_view_init(&v, "retry");
	retry_state state = {.rgb = 0xBB3211u};
	if (DD_EXPECT_OK(t, draw_text_cache_init(text, &engine, &tc, &w.host.text)) &&
	    DD_EXPECT_OK(t, draw_textures_create(&xc, t->alloc, &pf.textures)) &&
	    DD_EXPECT_OK(t, ui_window_init(w.ui_block, &config, &w.ui)))
	{
		const uint8_t pixel[4] = {0, 0, 0, 255};
		const dd_image_view picture = {.pixels = pixel, .stride = 4, .width = 1, .height = 1, .format = DD_PIXEL_BGRA8};
		draw_texture_ref held = {0};
		const dd_image_slice shot = {.pixels = (uint8_t*)shot_pixels,
		                             .stride = 4 * size.width,
		                             .width = size.width,
		                             .height = size.height,
		                             .format = DD_PIXEL_BGRA8};
		ui_window_set_slots(w.ui, (ui_slot_list){&slot, 1});
		if (DD_EXPECT_OK(t, ui_window_set_view(w.ui, 0, &v.view, retry_canvas, &state)) &&
		    DD_EXPECT_OK(t, draw_textures_borrow(pf.textures, picture, &held)))
		{
			pf_window_paint(&w, 1);
			DD_EXPECT_OK(t, pf_window_compose_shot(&w, shot));
			DD_EXPECT(t, rgb_at(size, 16, 16) != 0xBB3211u);
			w.damage = (ld_rect){0};
			const uint64_t first = pf_window_next_ns(&w);
			DD_EXPECT(t, first > 1 && first < UINT64_MAX);
			DD_EXPECT(t, !pf_window_wants_pass(&w, first - 1));
			DD_EXPECT(t, pf_window_wants_pass(&w, first));
			pf_window_paint(&w, first - 1);
			DD_EXPECT_EQ_U64(t, 1, state.paints);

			w.needs_frame = true;
			pf_window_paint(&w, first - 1);
			DD_EXPECT_EQ_U64(t, 1, state.paints);
			DD_EXPECT_EQ_U64(t, first, pf_window_next_ns(&w));

			pf_window_paint(&w, first);
			DD_EXPECT_EQ_U64(t, 2, state.paints);
			const uint64_t second = pf_window_next_ns(&w);
			DD_EXPECT(t, second > first && second < UINT64_MAX);
			draw_textures_remove(pf.textures, held);
			state.again = true;
			pf_window_paint(&w, second);
			DD_EXPECT_OK(t, pf_window_compose_shot(&w, shot));
			DD_EXPECT_EQ_U64(t, 0xBB3211u, rgb_at(size, 16, 16));
			DD_EXPECT_EQ_U64(t, UINT64_MAX, pf_window_next_ns(&w));
			DD_EXPECT(t, w.needs_frame);
			pf_window_paint(&w, second);
			DD_EXPECT_OK(t, pf_window_compose_shot(&w, shot));
			DD_EXPECT_EQ_U64(t, 0x1469B3u, rgb_at(size, 16, 16));
		}
		ui_window_close(w.ui);
	}
	pf_layers_free(&w);
	draw_textures_destroy(pf.textures, t->alloc);
	pf.textures = NULL;
	pf.alloc = (dd_allocator){0};
	dd_arena_free(&pf.pass);
	dd_arena_free(&pf.task_arenas[0]);
	dd_arena_free(&pf.scratch);
	dd_arena_free(&w.frame_arena);
	dd_arena_free(&w.ui_scratch);
	dd_free(t->alloc, w.ui_block.p, w.ui_block.len);
	dd_free(t->alloc, text.p, text.len);
}

static void test_two_slots_are_composited_in_place(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = size_of(320, 240);
	desc.min_size = size_of(64, 64);
	desc.flags = PF_WINDOW_OFFSCREEN;
	DD_EXPECT_OK(t, pf_window_open(PT_MAIN, &desc));
	ui_window* w = pf_window_ui(PT_MAIN);
	slot_view top;
	slot_view body;
	slot_view_init(&top, "top");
	slot_view_init(&body, "body");
	f.user = &top.view;
	ui_window_set_slots(w, (ui_slot_list){two_slots, sizeof two_slots / sizeof two_slots[0]});
	DD_EXPECT_OK(t, ui_window_set_view(w, 7, &top.view, plain_fn, &f));
	DD_EXPECT_OK(t, ui_window_set_view(w, 8, &body.view, plain_fn, &f));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, 1));
	pt_settle(&f);
	const ld_size size = screenshot(t, PT_MAIN);
	const float scale = top.view.scale > 0.0f ? top.view.scale : 1.0f;
	const int32_t top_y = (int32_t)((top.view.bounds.y + top.view.bounds.height * 0.5f) * scale);
	const int32_t body_y = (int32_t)((body.view.bounds.y + body.view.bounds.height * 0.5f) * scale);
	DD_EXPECT(t, top_y < body_y);
	DD_EXPECT_EQ_U64(t, 0xC00000u, rgb_at(size, size.width / 2, top_y));
	DD_EXPECT_EQ_U64(t, 0x00C0C0u, rgb_at(size, size.width / 2, body_y));
	/* A view changed is its layer drawn again; the other's pixels are kept, not drawn. */
	const uint64_t frames = pt_frames(PT_MAIN);
	ui_update(&body.view, 1);
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + 1));
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, info.damage.top >= (int32_t)(body.view.bounds.y * scale) - 1);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	pt_pump_for(&f, 10);
	(void)pt_end(&f);
}

/* The run's one texture table is there while the run goes. */
static void test_the_textures_are_the_runs(dd_test* t)
{
	DD_EXPECT(t, pf_textures() == NULL);
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT(t, pf_textures() != NULL);
	(void)pt_end(&f);
	DD_EXPECT(t, pf_textures() == NULL);
}

typedef struct test_picture
{
	dd_image_view view;
	draw_texture_ref texture;
	int reads;
	int* releases;
} test_picture;

static const dd_image_view* read_picture(void* ctx)
{
	test_picture* picture = ctx;
	++picture->reads;
	return &picture->view;
}

static void release_picture(const void* owner)
{
	const test_picture* picture = owner;
	++*picture->releases;
}

static uint32_t video_canvas(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	(void)reply;
	if (e->type == UI_EV_PAINT)
	{
		const test_picture* picture = app;
		draw_recorder* rec = e->in.paint.rec;
		draw_list_fill_rect(rec, e->in.paint.pixels, colour(0xBB3211u));
		draw_list_clip_push(rec, (ld_rect){20, 20, 100, 100});
		draw_list_image(rec, picture->texture, e->in.paint.pixels, (ld_rect){0}, 0, 1.0f, DRAW_SAMPLER_POINT);
		draw_list_clip_pop(rec);
		draw_list_fill_rect(rec, (ld_rect){40, 40, 60, 60}, colour(0x1469B3u));
	}
	return UI_DEFAULT;
}

static void test_video_overlay(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	static const ui_slot slot = {.dock = UI_FILL};
	const pf_window_desc desc = {.size = {320, 240}, .flags = PF_WINDOW_OFFSCREEN};
	DD_EXPECT_OK(t, pf_window_open(PT_MAIN, &desc));
	ui_window* w = pf_window_ui(PT_MAIN);
	slot_view body;
	slot_view_init(&body, "video");
	const uint8_t pixel[4] = {0, 255, 0, 255};
	int releases = 0;
	test_picture picture = {.view = {.pixels = pixel, .stride = 4, .width = 1, .height = 1, .format = DD_PIXEL_BGRX8},
	                        .releases = &releases};
	DD_EXPECT_OK(t, draw_textures_set_video(pf_textures(), &picture, 1, 1, read_picture, &picture, release_picture,
	                                        &picture.texture));
	DD_EXPECT(t, draw_textures_info(pf_textures(), picture.texture)->pixels == NULL && picture.reads == 0);
	ui_window_set_slots(w, (ui_slot_list){&slot, 1});
	DD_EXPECT_OK(t, ui_window_set_view(w, 0, &body.view, video_canvas, &picture));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, 1));
	const ld_size size = screenshot(t, PT_MAIN);
	DD_EXPECT_EQ_U64(t, 0xBB3211u, rgb_at(size, 10, 10));
	DD_EXPECT_EQ_U64(t, 0x00FF00u, rgb_at(size, 30, 30));
	DD_EXPECT_EQ_U64(t, 0x1469B3u, rgb_at(size, 50, 50));
	DD_EXPECT(t, picture.reads > 0);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
	DD_EXPECT(t, releases == 1);
}

static void test_gpu_cube(dd_test* t)
{
	pf_tone_mapper* mapper = NULL;
	const dd_status status = pf_tone_mapper_create(t->alloc, &mapper);
	if (status == DD_UNSUPPORTED)
	{
		dd_test_skip(t, "no compute device");
		return;
	}
	if (!DD_EXPECT_OK(t, status))
	{
		return;
	}
	/* The cube maps grey to red and its inverse to blue. The input spans studio black to white. */
	uint16_t cube[32] = {0};
	for (size_t i = 0; i < 8; ++i)
	{
		cube[i * 4] = (i & 1) != 0 ? UINT16_MAX : 0;
		cube[i * 4 + 2] = (i & 4) != 0 ? 0 : UINT16_MAX;
	}
	draw_tone_map map = {.size = 2, .samples = dd_view_u16_make(cube, 32)};
	uint16_t y[] = {64, 502, 940};
	uint16_t uv[] = {512, 512, 512, 512};
	pf_video_planes src = {.y = (const uint8_t*)y,
	                       .u = (const uint8_t*)uv,
	                       .v = (const uint8_t*)uv,
	                       .y_stride = 6,
	                       .u_stride = 4,
	                       .v_stride = 4,
	                       .matrix = DD_YUV_BT2020,
	                       .limited_range = true,
	                       .ten_bit = true};
	uint32_t pixels[4] = {0};
	dd_image_slice dst = {.pixels = (uint8_t*)pixels, .stride = 16, .width = 3, .height = 1, .format = DD_PIXEL_BGRX8};
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		DD_EXPECT_OK(t, pf_tone_mapper_apply(mapper, &src, &map, dst));
		/* GPU normalization may land one byte either side of an endpoint after the cube's floating interpolation. */
		DD_EXPECT(t, abs((int)(pixels[0] & 255) - 255) <= 1 && abs((int)((pixels[0] >> 8) & 255)) <= 1 &&
		                 abs((int)((pixels[0] >> 16) & 255)) <= 1 && (pixels[0] & 0xff000000u) == 0xff000000u);
		DD_EXPECT(t, abs((int)(pixels[2] & 255)) <= 1 && abs((int)((pixels[2] >> 8) & 255)) <= 1 &&
		                 abs((int)((pixels[2] >> 16) & 255) - 255) <= 1 && (pixels[2] & 0xff000000u) == 0xff000000u);
		DD_EXPECT_EQ_U64(t, 0, pixels[3]);
		DD_EXPECT(t, (pixels[1] & 0xff00ff00u) == 0xff000000u && abs((int)(pixels[1] & 255) - 128) <= 1 &&
		                 abs((int)((pixels[1] >> 16) & 255) - 128) <= 1);
		if (pass == 0)
		{
			for (size_t i = 0; i < 3; ++i)
			{
				y[i] = (uint16_t)(y[i] << 6);
				pixels[i] = 0;
			}
			for (size_t i = 0; i < 4; ++i)
			{
				uv[i] = 32768;
			}
			src.v = NULL;
			src.u_stride = 8;
		}
	}
	src.u_stride = 4;
	DD_EXPECT(t, pf_tone_mapper_apply(mapper, &src, &map, dst) == DD_INVALID_ARGUMENT);
	pf_tone_mapper_destroy(mapper);
}

static const dd_test_case cases[] = {
	{"gpu_cube", test_gpu_cube},
	{"canvas_pixels", test_the_screenshot_is_what_the_canvas_drew},
	{"blends", test_the_screenshot_blends_as_the_rasteriser},
	{"test_view", test_the_test_view_is_drawn},
	{"damage", test_a_hover_draws_the_part_it_changed},
	{"update", test_an_update_draws_the_canvas_again},
	{"resize", test_a_resize_draws_the_whole},
	{"unseen", test_a_window_nobody_sees_draws_nothing},
	{"screenshot_misuse", test_what_a_screenshot_refuses},
	{"dialog_in_screenshot", test_a_dialog_is_in_its_owners_screenshot},
	{"two_slots", test_two_slots_are_composited_in_place},
	{"retained_layer_recovers", test_retained_layer_recovers},
	{"textures", test_the_textures_are_the_runs},
	{"video_overlay", test_video_overlay},
};

const dd_test_suite pt_present_suite = {"platform_present", cases, sizeof cases / sizeof cases[0]};

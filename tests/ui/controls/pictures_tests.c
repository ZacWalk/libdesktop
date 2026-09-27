// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 4's suites - pictures, charts, forms and the canvas - over the offscreen ui of ui_test_support.h, and
// the list ui_tests_main.c gathers them by. This file holds the pictures: the viewer's fit, zoom ladder and anchors,
// pan held to what shows, orientation, compare side by side and split, panoramas, pictures bound and uploaded, its
// commands, keys and agent; the video surface and its frames replaced in place; the framebuffer's uploads and fits.

#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_pictures_viewer_suite;
extern const dd_test_suite ui_pictures_media_suite;
extern const dd_test_suite ui_pictures_chart_suite;
extern const dd_test_suite ui_pictures_form_suite;
extern const dd_test_suite ui_pictures_canvas_suite;

const dd_test_suite* const* ui_family_pictures_suites(size_t* count)
{
	static const dd_test_suite* const suites[] = {
		&ui_pictures_viewer_suite, &ui_pictures_media_suite,  &ui_pictures_chart_suite,
		&ui_pictures_form_suite,   &ui_pictures_canvas_suite,
	};
	*count = sizeof suites / sizeof suites[0];
	return suites;
}

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

/* Colours as ui_test_pixel gives them: 0xAARRGGBB. */
static const uint32_t pic_red = 0xFFFF0000u;
static const uint32_t pic_green = 0xFF00FF00u;
static const uint32_t pic_blue = 0xFF0000FFu;
static const uint32_t pic_white = 0xFFFFFFFFu;
static const uint32_t pic_orange = 0xFFFF8000u;

/* A node of the snapshot, copied with its strings, so the snapshot can be given back at once. */
typedef struct pic_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[256];
	char hint[128];
} pic_node;

static void pic_keep(const ui_snapshot* s, dd_ref ref, dd_slice_u8 out)
{
	const dd_string text = ui_snapshot_string(s, ref);
	const size_t n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

/* The node of control id of view. */
static pic_node pic_find(ui_test_fixture* fx, const ui_view* view, uint32_t id)
{
	pic_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = ui_test_node_of(s, view->index, id);
	if (n != NULL)
	{
		out.found = true;
		out.node = *n;
		pic_keep(s, n->name, dd_slice_of(out.name, sizeof out.name));
		pic_keep(s, n->text, dd_slice_of(out.text, sizeof out.text));
		pic_keep(s, n->hint, dd_slice_of(out.hint, sizeof out.hint));
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

/* A fixture of 640 by 480 at scale 1, the window active, showing view; null with the test failed. */
static ui_test_fixture* pic_begin(dd_test* t, ui_view* view)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx = ui_test_begin(t, NULL, size, 1.0f);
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

/* A picture of four quadrants of the colours given (0xAARRGGBB), in the host's textures. */
static draw_texture_ref pic_quadrants(ui_test_fixture* fx, int32_t width, int32_t height, uint32_t tl, uint32_t tr,
                                      uint32_t bl, uint32_t br)
{
	draw_texture_ref ref;
	dd_image_view view;
	const size_t bytes = (size_t)width * (size_t)height * 4;
	uint8_t* pixels = (uint8_t*)dd_alloc(fx->t->alloc, bytes);
	int32_t x;
	int32_t y;
	memset(&ref, 0, sizeof ref);
	if (!DD_EXPECT(fx->t, pixels != NULL))
	{
		return ref;
	}
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			const uint32_t c = y < height / 2 ? (x < width / 2 ? tl : tr) : (x < width / 2 ? bl : br);
			uint8_t* p = pixels + ((size_t)y * (size_t)width + (size_t)x) * 4;
			p[0] = (uint8_t)(c & 0xFFu);
			p[1] = (uint8_t)((c >> 8) & 0xFFu);
			p[2] = (uint8_t)((c >> 16) & 0xFFu);
			p[3] = (uint8_t)(c >> 24);
		}
	}
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = (ptrdiff_t)width * 4;
	view.width = width;
	view.height = height;
	view.format = DD_PIXEL_BGRA8;
	(void)DD_EXPECT_OK(fx->t, draw_textures_put(fx->host.textures, view, &ref));
	dd_free(fx->t->alloc, pixels, bytes);
	return ref;
}

/* Pixels of one colour the test owns, to bind: give them back with pic_pixels_free. */
typedef struct pic_pixels
{
	dd_slice_u8 bytes;
	dd_image_view image;
} pic_pixels;

static pic_pixels pic_pixels_make(dd_test* t, int32_t width, int32_t height, uint32_t colour)
{
	pic_pixels px;
	const size_t bytes = (size_t)width * (size_t)height * 4;
	uint8_t* p = (uint8_t*)dd_alloc(t->alloc, bytes);
	size_t i;
	memset(&px, 0, sizeof px);
	if (!DD_EXPECT(t, p != NULL))
	{
		return px;
	}
	px.bytes = dd_slice_u8_make(p, bytes);
	for (i = 0; i < bytes; i += 4)
	{
		p[i] = (uint8_t)(colour & 0xFFu);
		p[i + 1] = (uint8_t)((colour >> 8) & 0xFFu);
		p[i + 2] = (uint8_t)((colour >> 16) & 0xFFu);
		p[i + 3] = (uint8_t)(colour >> 24);
	}
	px.image.pixels = p;
	px.image.stride = (ptrdiff_t)width * 4;
	px.image.width = width;
	px.image.height = height;
	px.image.format = DD_PIXEL_BGRA8;
	return px;
}

static void pic_pixels_fill(pic_pixels* px, uint32_t colour)
{
	size_t i;
	for (i = 0; i + 3 < px->bytes.len; i += 4)
	{
		px->bytes.p[i] = (uint8_t)(colour & 0xFFu);
		px->bytes.p[i + 1] = (uint8_t)((colour >> 8) & 0xFFu);
		px->bytes.p[i + 2] = (uint8_t)((colour >> 16) & 0xFFu);
		px->bytes.p[i + 3] = (uint8_t)(colour >> 24);
	}
}

static void pic_pixels_free(dd_test* t, pic_pixels* px)
{
	if (px->bytes.p != NULL)
	{
		dd_free(t->alloc, px->bytes.p, px->bytes.len);
	}
	memset(px, 0, sizeof *px);
}

/* The wheel at a point of the window, with modifiers. */
static bool pic_wheel(ui_test_fixture* fx, float x, float y, float dy, uint16_t mods)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_WHEEL;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.at.x = x;
	in.at.y = y;
	in.delta.y = dy;
	in.mods = mods;
	return ui_test_input(&fx->window, &in);
}

/* An action of the agent's on control id of view. */
static dd_status pic_act(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t kind, double number, float dx,
                         float dy)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = (uint32_t)UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	a.number = number;
	a.delta.x = dx;
	a.delta.y = dy;
	return ui_window_act(fx->window.w, &a);
}

/* Whether the host holds a texture under key. */
static bool pic_host_holds(const ui_test_fixture* fx, uint64_t key)
{
	size_t i;
	for (i = 0; i < UI_TEST_TEXTURES; ++i)
	{
		if (fx->host.texture_keys[i] == key && fx->host.texture_refs[i].generation != 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- The viewer ----------------------------------------------------------------------------------------------- */

enum
{
	ID_VIEWER = 1
};

typedef struct viewer_view
{
	ui_view view;
	ui_viewer_state viewer;
} viewer_view;

static const ui_def viewer_def[] = {
	{.kind = UI_VIEWER, .id = ID_VIEWER, .state = offsetof(viewer_view, viewer)},
};

static const ui_def viewer_focusable_def[] = {
	{.kind = UI_VIEWER, .id = ID_VIEWER, .state = offsetof(viewer_view, viewer), .flags = UI_FOCUSABLE},
};

static const ui_def viewer_click_zoom_def[] = {
	{.kind = UI_VIEWER,
     .id = ID_VIEWER,
     .state = offsetof(viewer_view, viewer),
     .flags = UI_FOCUSABLE,
     .style = UI_VIEWER_CLICK_ZOOM},
};

static const ui_def viewer_wheel_zoom_def[] = {
	{.kind = UI_VIEWER,
     .id = ID_VIEWER,
     .state = offsetof(viewer_view, viewer),
     .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_ZOOM},
};

static const ui_def viewer_wheel_pass_def[] = {
	{.kind = UI_VIEWER,
     .id = ID_VIEWER,
     .state = offsetof(viewer_view, viewer),
     .flags = UI_FOCUSABLE,
     .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_PASS},
};

static const ui_def viewer_column_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_VIEWER, .id = ID_VIEWER, .state = offsetof(viewer_view, viewer)},
};

static void viewer_view_init(viewer_view* v, const ui_def* def)
{
	memset(v, 0, sizeof *v);
	v->view.def = def;
	v->view.count = 1;
	v->view.size = sizeof *v;
}

/* Fit shows the whole picture at no more than a pixel to a pixel; a double click goes to actual size about the
   point clicked, which stays under it. */
static void viewer_fit_and_actual(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	pic_node node;
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = pic_quadrants(fx, 1280, 960, pic_red, pic_green, pic_blue, pic_white);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 100, 100));
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 540, 100));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 100, 380));
	DD_EXPECT_EQ_U64(t, pic_white, ui_test_pixel(&fx->window, 0, 540, 380));
	node = pic_find(fx, &v.view, ID_VIEWER);
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_EQ_U64(t, UI_ROLE_IMAGE, node.node.role);
		DD_EXPECT_NEAR(t, 0.5, node.node.value, 1e-6);
		DD_EXPECT_STR(t, "fit", dd_string_cstr(node.text));
	}

	(void)ui_test_double_click(&fx->window, 160.0f, 120.0f);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	DD_EXPECT_NEAR(t, 480.0, (double)v.viewer.centre.x, 1e-3);
	DD_EXPECT_NEAR(t, 360.0, (double)v.viewer.centre.y, 1e-3);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_VIEW) >= 1);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_PRESS) >= 1);
	(void)ui_test_frame(&fx->window);
	/* The pixel at (x, y) shows the picture's (x + 160, y + 120). */
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 100, 100));
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 600, 100));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 100, 400));
	DD_EXPECT_EQ_U64(t, pic_white, ui_test_pixel(&fx->window, 0, 600, 400));

	(void)ui_test_double_click(&fx->window, 320.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_end(fx);
}

static void viewer_leaves_room_below_preview(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_column_def);
	v.view.count = sizeof viewer_column_def / sizeof viewer_column_def[0];
	v.viewer.size = (ld_size){1280, 960};
	v.viewer.measure_max_height = 200.0f;
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 320, 100));
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, 320, 201) != pic_red);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, 180, 100) != pic_red);
	ui_test_end(fx);
}

/* Control and the wheel step the ladder a notch at a time, fractions adding up; stepping out reaches Fit and stops;
   each step keeps the picture's point under the pointer. */
static void viewer_zoom_ladder(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);

	(void)pic_wheel(fx, 320.0f, 240.0f, -24.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	(void)pic_wheel(fx, 320.0f, 240.0f, -24.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.viewer.fit);
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT_NEAR(t, 640.0, (double)v.viewer.centre.x, 1e-3);
	(void)pic_wheel(fx, 320.0f, 240.0f, -48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 0.75, (double)v.viewer.zoom, 1e-6);
	(void)pic_wheel(fx, 320.0f, 240.0f, -48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	(void)pic_wheel(fx, 320.0f, 240.0f, -48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 1.5, (double)v.viewer.zoom, 1e-6);
	(void)pic_wheel(fx, 320.0f, 240.0f, 48.0f * 3.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	(void)pic_wheel(fx, 320.0f, 240.0f, 48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_recorder_clear(&fx->heard);
	(void)pic_wheel(fx, 320.0f, 240.0f, 48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_VIEW));

	/* Anchored at the top-left corner, the picture's corner stays there. */
	(void)pic_wheel(fx, 0.0f, 0.0f, -48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT_NEAR(t, 320.0 / 0.67, (double)v.viewer.centre.x, 0.01);
	DD_EXPECT_NEAR(t, 240.0 / 0.67, (double)v.viewer.centre.y, 0.01);
	ui_test_end(fx);
}

/* With UI_VIEWER_WHEEL_ZOOM the wheel alone steps the ladder about the pointer - a magnified picture's next notch
   zooms it further rather than panning it - and a tilt pans what is magnified. */
static void viewer_wheel_zoom(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_wheel_zoom_def);
	v.viewer.size = (ld_size){1280, 960};
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);

	DD_EXPECT(t, pic_wheel(fx, 0.0f, 0.0f, -48.0f, 0));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.viewer.fit);
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT_NEAR(t, 320.0 / 0.67, (double)v.viewer.centre.x, 0.01);
	DD_EXPECT_NEAR(t, 240.0 / 0.67, (double)v.viewer.centre.y, 0.01);
	DD_EXPECT(t, pic_wheel(fx, 0.0f, 0.0f, -48.0f, 0));
	DD_EXPECT_NEAR(t, 0.75, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT_NEAR(t, 320.0 / 0.75, (double)v.viewer.centre.x, 0.01);

	ui_input tilt;
	memset(&tilt, 0, sizeof tilt);
	tilt.kind = (uint16_t)UI_IN_WHEEL;
	tilt.via = (uint16_t)UI_VIA_POINTER;
	tilt.at = (ld_pointf){320.0f, 240.0f};
	tilt.delta = (ld_pointf){48.0f, 0.0f};
	const float before = v.viewer.centre.x;
	DD_EXPECT(t, ui_test_input(&fx->window, &tilt));
	DD_EXPECT_NEAR(t, 0.75, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT(t, v.viewer.centre.x > before + 1.0f);

	DD_EXPECT(t, pic_wheel(fx, 320.0f, 240.0f, 48.0f * 3.0f, 0));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_end(fx);
}

/* With UI_VIEWER_WHEEL_PASS the vertical wheel without Control is left to the view even over a magnified picture,
   which neither pans nor zooms; Control still zooms, a tilt still pans, and an inspect still takes the wheel. */
static void viewer_wheel_pass(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_wheel_pass_def);
	v.viewer.size = (ld_size){1280, 960};
	v.viewer.fit = UI_VIEWER_ACTUAL;
	v.viewer.centre = (ld_pointf){640.0f, 480.0f};
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);

	DD_EXPECT(t, !pic_wheel(fx, 320.0f, 240.0f, 48.0f, 0));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	DD_EXPECT_NEAR(t, 480.0, (double)v.viewer.centre.y, 1e-3);

	ui_input tilt;
	memset(&tilt, 0, sizeof tilt);
	tilt.kind = (uint16_t)UI_IN_WHEEL;
	tilt.via = (uint16_t)UI_VIA_POINTER;
	tilt.at = (ld_pointf){320.0f, 240.0f};
	tilt.delta = (ld_pointf){48.0f, 0.0f};
	DD_EXPECT(t, ui_test_input(&fx->window, &tilt));
	DD_EXPECT_NEAR(t, 688.0, (double)v.viewer.centre.x, 1e-3);

	DD_EXPECT(t, pic_wheel(fx, 320.0f, 240.0f, 48.0f * 4.0f, (uint16_t)UI_MOD_CTRL));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);

	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, pic_wheel(fx, 240.0f, 240.0f, -48.0f, 0));
	DD_EXPECT(t, pic_find(fx, &v.view, ID_VIEWER).node.value > 1.0);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	(void)ui_test_up(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT(t, !pic_wheel(fx, 320.0f, 240.0f, 48.0f, 0));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_end(fx);
}

static void viewer_click_and_inspect(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_click_zoom_def);
	v.viewer.size = (ld_size){1280, 640};
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 32, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_move(&fx->window, 240.0f, 20.0f);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_ARROW, fx->host.cursor);
	(void)ui_test_click(&fx->window, 240.0f, 20.0f);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	(void)ui_test_move(&fx->window, 240.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_ZOOM_IN, fx->host.cursor);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	DD_EXPECT_NEAR(t, 1.0, pic_find(fx, &v.view, ID_VIEWER).node.value, 1e-6);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	(void)ui_test_up(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	DD_EXPECT_NEAR(t, 560.0, (double)v.viewer.centre.x, 1e-3);
	(void)ui_test_click(&fx->window, 240.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);

	(void)ui_test_drag(&fx->window, (ld_pointf){240.0f, 240.0f}, (ld_pointf){500.0f, 250.0f}, 4);
	DD_EXPECT_NEAR(t, 0.5, pic_find(fx, &v.view, ID_VIEWER).node.value, 1e-6);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	(void)ui_test_move(&fx->window, 500.0f, 250.0f);
	(void)ui_test_input(&fx->window, &(ui_input){.kind = UI_IN_CAPTURE_LOST});
	DD_EXPECT_NEAR(t, 0.5, pic_find(fx, &v.view, ID_VIEWER).node.value, 1e-6);
	(void)ui_test_up(&fx->window, 500.0f, 250.0f, UI_POINTER_LEFT);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	(void)ui_test_move(&fx->window, 500.0f, 250.0f);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_SPACE, 0));
	(void)ui_test_up(&fx->window, 500.0f, 250.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	/* 320 dips cover the remaining 800 pixels across. The letterboxed axis keeps its Fit speed. */
	DD_EXPECT_NEAR(t, 950.0, (double)v.viewer.centre.x, 1e-3);
	DD_EXPECT_NEAR(t, 330.0, (double)v.viewer.centre.y, 1e-3);

	(void)ui_test_click(&fx->window, 240.0f, 240.0f);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	const ui_input wheel = {.kind = UI_IN_WHEEL, .at = {240.0f, 240.0f}, .delta = {0.0f, -24.0f}};
	DD_EXPECT(t, ui_test_input(&fx->window, &wheel));
	DD_EXPECT_NEAR(t, 1.0, pic_find(fx, &v.view, ID_VIEWER).node.value, 1e-6);
	DD_EXPECT(t, ui_test_input(&fx->window, &wheel));
	DD_EXPECT(t, pic_find(fx, &v.view, ID_VIEWER).node.value > 1.0);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	(void)ui_test_up(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT_NEAR(t, 0.5, pic_find(fx, &v.view, ID_VIEWER).node.value, 1e-6);
	ui_test_end(fx);
}

/* An inspect's picture follows the pointer from the point pressed. The view hears the inspect
   begin and end, however it ends: a click keeps what it showed; a drag, Escape or a lost capture let it go. */
static void viewer_inspect_follows_pointer(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_click_zoom_def);
	v.viewer.size = (ld_size){1280, 640};
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 32, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	ui_test_recorder_clear(&fx->heard);
	/* Fit is a half, the picture 80 to 400 down: (240, 240) presses its point (480, 320), shown a pixel to a pixel. */
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_VIEW));
	DD_EXPECT_NEAR(t, 0.375, (double)v.viewer.inspect_point.x, 1e-6);
	DD_EXPECT_NEAR(t, 0.5, (double)v.viewer.inspect_point.y, 1e-6);
	DD_EXPECT_NEAR(t, 560.0 / 1280.0, (double)v.viewer.inspect_centre.x, 1e-6);
	DD_EXPECT_NEAR(t, 0.5, (double)v.viewer.inspect_centre.y, 1e-6);
	/* Two dips cross five pixels: 485 lies under the pointer, 78 left of the middle. */
	(void)ui_test_move(&fx->window, 242.0f, 240.0f);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_NEAR(t, 563.0 / 1280.0, (double)v.viewer.inspect_centre.x, 1e-6);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_VIEW));
	(void)ui_test_up(&fx->window, 242.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	DD_EXPECT_NEAR(t, 563.0, (double)v.viewer.centre.x, 1e-3);
	DD_EXPECT_NEAR(t, 320.0, (double)v.viewer.centre.y, 1e-3);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));

	(void)ui_test_click(&fx->window, 240.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	(void)ui_test_move(&fx->window, 300.0f, 240.0f);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_VIEWER));
	(void)ui_test_up(&fx->window, 300.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));

	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, ui_test_key(&fx->window, UI_KEY_ESCAPE, 0));
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));
	(void)ui_test_up(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);

	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_down(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT, 1);
	(void)ui_test_input(&fx->window, &(ui_input){.kind = UI_IN_CAPTURE_LOST});
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));
	(void)ui_test_up(&fx->window, 240.0f, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_VIEW));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_end(fx);
}

/* What an inspect holds stays where it is on the screen while its view moves under it: with the panel beside it
   hidden, the picture's point pressed is still under the press. */
static void viewer_inspect_holds_when_view_moves(dd_test* t)
{
	static const ui_slot slots[2] = {
		{2, UI_LEFT, {100, 50, 600, 3}, 0, 0, 0},
		{3, UI_FILL, {0, 0, 0, 0}, 0, 0, 0},
	};
	viewer_view side;
	viewer_view v;
	viewer_view_init(&side, viewer_def);
	viewer_view_init(&v, viewer_click_zoom_def);
	v.viewer.size = (ld_size){1280, 640};
	ui_test_fixture* fx = ui_test_begin(t, NULL, (ld_size){640, 480}, 1.0f);
	if (fx == NULL)
	{
		return;
	}
	ui_window* w = fx->window.w;
	ui_test_activate(&fx->window, true);
	ui_window_set_slots(w, (ui_slot_list){slots, 2});
	if (!DD_EXPECT_OK(t, ui_window_set_view(w, 2, &side.view, ui_test_record, &fx->heard)) ||
	    !DD_EXPECT_OK(t, ui_window_set_view(w, 3, &v.view, ui_test_record, &fx->heard)))
	{
		ui_test_end(fx);
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 32, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.view.bounds.x > 100.0f);
	const float px = v.view.bounds.x + v.view.bounds.width * 0.5f;
	(void)ui_test_down(&fx->window, px, 240.0f, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_VIEWER));
	DD_EXPECT_NEAR(t, 0.5, (double)v.viewer.inspect_point.x, 1e-3);
	ui_window_show_slot(w, 2, false);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.view.bounds.x, 0.01);
	DD_EXPECT_NEAR(t, 640.0, (double)v.view.bounds.width, 0.01);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_VIEWER));
	/* Fit is now a half, so the point pressed lies px - 320 right of the middle, a pixel to a pixel. */
	const double under = (double)v.viewer.inspect_point.x * 1280.0;
	const double centre = under - ((double)px - 320.0);
	(void)ui_test_move(&fx->window, px, 240.0f);
	DD_EXPECT_NEAR(t, centre / 1280.0, (double)v.viewer.inspect_centre.x, 1e-4);
	(void)ui_test_up(&fx->window, px, 240.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.viewer.fit);
	DD_EXPECT_NEAR(t, centre, (double)v.viewer.centre.x, 0.01);
	DD_EXPECT_NEAR(t, 320.0, (double)v.viewer.centre.y, 0.01);
	ui_test_end(fx);
}

enum
{
	ID_PAIR_A = 1,
	ID_PAIR_B = 2
};

/* Two viewers of a picture: A small, B larger and hidden until it shows A's inspect. */
typedef struct pair_view
{
	ui_view view;
	ui_viewer_state a;
	ui_viewer_state b;
} pair_view;

static const ui_def pair_def[] = {
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_VIEWER,
     .id = ID_PAIR_A,
     .state = offsetof(pair_view, a),
     .flags = UI_FOCUSABLE,
     .style = UI_VIEWER_CLICK_ZOOM},
	{.kind = UI_VIEWER,
     .id = ID_PAIR_B,
     .state = offsetof(pair_view, b),
     .flags = UI_FOCUSABLE | UI_HIDDEN,
     .style = UI_VIEWER_CLICK_ZOOM},
};

/* Both 400 by 300: A held to 240 high fits at 0.8, B alone at 1. */
static void pair_view_init(pair_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = pair_def;
	v->view.count = sizeof pair_def / sizeof pair_def[0];
	v->view.size = sizeof *v;
	v->a.size = (ld_size){400, 300};
	v->b.size = (ld_size){400, 300};
	v->a.measure_max_height = 240.0f;
}

/* What a test's view does as it hears it, the fixture's recorder hearing it all. */
typedef struct viewer_app
{
	ui_test_recorder* heard;
	bool hand_over;   /* A's inspect goes to B as it begins */
	dd_status handed; /* what the hand-over said */
	uint32_t paints;
	ld_rect painted;   /* the pixels the last paint was given */
	uint32_t pointers; /* UI_EV_POINTER heard from the viewer, and the last one's kind and point */
	uint16_t pointer_kind;
	ld_pointf pointer_at;
	uint32_t hold_cursor; /* the UI_CURSOR_* it asks for over what it holds as it hears the pointer there */
} viewer_app;

static uint32_t viewer_app_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	viewer_app* a = app;
	const uint32_t heard = ui_test_record(a->heard, view, e, reply);
	if (e->type == (uint16_t)UI_EV_POINTER && e->id != 0)
	{
		ui_viewer_state* v = ui_state(view, e->id);
		a->pointers += 1;
		a->pointer_kind = e->in.input.kind;
		a->pointer_at = e->in.input.at;
		if (v != NULL)
		{
			v->hold_cursor = a->hold_cursor;
		}
		return UI_DONE;
	}
	if (e->type == (uint16_t)UI_EV_PAINT)
	{
		/* A square at the top right, as a navigator. */
		const ld_rect px = e->in.paint.pixels;
		a->paints += 1;
		a->painted = px;
		draw_list_fill_rect(e->in.paint.rec, (ld_rect){px.right - 20, px.top, px.right, px.top + 20},
		                    draw_color_rgba8(0, 0, 255, 255));
		return UI_DONE;
	}
	if (e->type == (uint16_t)UI_EV_VIEW && e->id == ID_PAIR_A && a->hand_over && ui_viewer_inspecting(view, ID_PAIR_A))
	{
		ui_show(view, ID_PAIR_B, true);
		a->handed = ui_viewer_hand_over(view, ID_PAIR_A, ID_PAIR_B);
		ui_show(view, ID_PAIR_A, false);
	}
	return heard;
}

/* A fixture of 640 by 480 at scale 1, the window active, showing view with the test's callback; null with the test
   failed. */
static ui_test_fixture* viewer_app_begin(dd_test* t, ui_view* view, viewer_app* a)
{
	static const ui_slot fill[] = {{.slot = 0, .dock = (uint16_t)UI_FILL}};
	ui_test_fixture* fx = ui_test_begin(t, NULL, (ld_size){640, 480}, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	a->heard = &fx->heard;
	ui_test_activate(&fx->window, true);
	ui_window_set_slots(fx->window.w, (ui_slot_list){fill, 1});
	if (!DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, view, viewer_app_fn, a)))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

/* A view hands an inspect to a larger viewer as it begins, and the press goes on there: the keyboard follows it, the
   pointer moves it, and its release keeps what it showed - the point pressed under the pointer, at B's own scale. */
static void viewer_hands_over_inspect(dd_test* t)
{
	pair_view v;
	viewer_app a;
	pair_view_init(&v);
	memset(&a, 0, sizeof a);
	a.hand_over = true;
	a.handed = DD_UNSUPPORTED;
	ui_test_fixture* fx = viewer_app_begin(t, &v.view, &a);
	if (fx == NULL)
	{
		return;
	}
	v.a.texture = ui_test_texture(&fx->host, 40, 30, pic_red);
	v.b.texture = ui_test_texture(&fx->host, 40, 30, pic_green);
	ui_update(&v.view, ID_PAIR_A);
	ui_update(&v.view, ID_PAIR_B);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.8, (double)v.a.part_scale, 1e-6);
	const ld_pointf at = ui_test_centre(&v.view, ID_PAIR_A);
	(void)ui_test_down(&fx->window, at.x, at.y, UI_POINTER_LEFT, 1);
	DD_EXPECT_OK(t, a.handed);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_PAIR_B));
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_PAIR_A));
	DD_EXPECT_EQ_U64(t, ID_PAIR_B, v.view.focus);
	DD_EXPECT_EQ_U64(t, ID_PAIR_B, v.view.capture);
	(void)ui_test_frame(&fx->window);
	/* Alone, B fits a pixel to a pixel: its inspect shows twice that. */
	DD_EXPECT_NEAR(t, 2.0, (double)v.b.part_scale, 1e-6);
	const ld_rectf rb = ui_test_rect(&v.view, ID_PAIR_B);
	const float half_x = rb.width / (4.0f * 400.0f);
	const float half_y = rb.height / (4.0f * 300.0f);
	(void)ui_test_move(&fx->window, rb.x + 0.1f * rb.width, rb.y + 0.1f * rb.height);
	DD_EXPECT_NEAR(t, (double)half_x, (double)v.b.inspect_centre.x, 1e-5);
	DD_EXPECT_NEAR(t, (double)half_y, (double)v.b.inspect_centre.y, 1e-5);
	(void)ui_test_move(&fx->window, rb.x + 0.9f * rb.width, rb.y + 0.9f * rb.height);
	DD_EXPECT_NEAR(t, 1.0 - (double)half_x, (double)v.b.inspect_centre.x, 1e-5);
	DD_EXPECT_NEAR(t, 1.0 - (double)half_y, (double)v.b.inspect_centre.y, 1e-5);
	(void)ui_test_up(&fx->window, rb.x + 0.9f * rb.width, rb.y + 0.9f * rb.height, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.b.fit);
	ui_show(&v.view, ID_PAIR_B, false);
	ui_show(&v.view, ID_PAIR_A, true);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_down(&fx->window, at.x, at.y, UI_POINTER_LEFT, 1);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_move(&fx->window, at.x + 2.0f, at.y);
	DD_EXPECT_NEAR(t, (double)at.x + 2.0, (double)v.b.inspect_pointer.x, 1e-4);
	(void)ui_test_move(&fx->window, at.x, at.y);
	(void)ui_test_up(&fx->window, at.x, at.y, UI_POINTER_LEFT);
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_PAIR_B));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.b.fit);
	DD_EXPECT_NEAR(t, 2.0, (double)v.b.zoom, 1e-6);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.a.fit);
	/* The picture's middle, pressed, lies under the pointer. */
	const ld_pointf mid = {rb.x + rb.width * 0.5f, rb.y + rb.height * 0.5f};
	DD_EXPECT_NEAR(t, 200.0, (double)(v.b.centre.x + (at.x - mid.x) * 0.5f), 1e-3);
	DD_EXPECT_NEAR(t, 150.0, (double)(v.b.centre.y + (at.y - mid.y) * 0.5f), 1e-3);
	const ui_test_heard* last = ui_test_last(&fx->heard, UI_EV_VIEW);
	DD_EXPECT(t, last != NULL && last->id == ID_PAIR_B);
	ui_test_end(fx);
}

/* Only an inspect is handed over, from one viewer to another of the view. */
static void viewer_hand_over_refused(dd_test* t)
{
	pair_view v;
	viewer_app a;
	pair_view_init(&v);
	memset(&a, 0, sizeof a);
	ui_test_fixture* fx = viewer_app_begin(t, &v.view, &a);
	if (fx == NULL)
	{
		return;
	}
	v.a.texture = ui_test_texture(&fx->host, 40, 30, pic_red);
	ui_update(&v.view, ID_PAIR_A);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, !ui_viewer_inspecting(NULL, ID_PAIR_A));
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, 9));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_viewer_hand_over(NULL, ID_PAIR_A, ID_PAIR_B));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_viewer_hand_over(&v.view, ID_PAIR_A, 9));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_viewer_hand_over(&v.view, 9, ID_PAIR_B));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_viewer_hand_over(&v.view, ID_PAIR_A, ID_PAIR_A));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_viewer_hand_over(&v.view, ID_PAIR_A, ID_PAIR_B));
	const ld_pointf at = ui_test_centre(&v.view, ID_PAIR_A);
	(void)ui_test_down(&fx->window, at.x, at.y, UI_POINTER_LEFT, 1);
	DD_EXPECT(t, ui_viewer_inspecting(&v.view, ID_PAIR_A));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_viewer_hand_over(&v.view, ID_PAIR_B, ID_PAIR_A));
	(void)ui_test_up(&fx->window, at.x, at.y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ACTUAL, v.a.fit);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_viewer_hand_over(&v.view, ID_PAIR_A, ID_PAIR_B));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.b.fit);
	ui_test_end(fx);
}

/* What of the picture shows, as fractions of it, and at what scale: what an application's navigator draws. */
static void viewer_part(dd_test* t)
{
	viewer_view v;
	viewer_view_init(&v, viewer_def);
	v.viewer.size = (ld_size){1280, 640};
	ui_test_fixture* fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 32, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.0, (double)v.viewer.part.x, 1e-6);
	DD_EXPECT_NEAR(t, 0.0, (double)v.viewer.part.y, 1e-6);
	DD_EXPECT_NEAR(t, 1.0, (double)v.viewer.part.width, 1e-6);
	DD_EXPECT_NEAR(t, 1.0, (double)v.viewer.part.height, 1e-6);
	DD_EXPECT_NEAR(t, 0.5, (double)v.viewer.part_scale, 1e-6);
	/* A pixel to a pixel about (560, 320): 240 to 880 across, 80 to 560 down. */
	v.viewer.fit = UI_VIEWER_ACTUAL;
	v.viewer.centre = (ld_pointf){560.0f, 320.0f};
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 0.1875, (double)v.viewer.part.x, 1e-6);
	DD_EXPECT_NEAR(t, 0.125, (double)v.viewer.part.y, 1e-6);
	DD_EXPECT_NEAR(t, 0.5, (double)v.viewer.part.width, 1e-6);
	DD_EXPECT_NEAR(t, 0.75, (double)v.viewer.part.height, 1e-6);
	DD_EXPECT_NEAR(t, 1.0, (double)v.viewer.part_scale, 1e-6);
	ui_test_end(fx);
}

/* The application draws over the picture - a navigator - where it asks to, and is not asked where it does not. */
static void viewer_overlay(dd_test* t)
{
	viewer_view v;
	viewer_app a;
	viewer_view_init(&v, viewer_def);
	memset(&a, 0, sizeof a);
	v.viewer.size = (ld_size){1280, 960};
	ui_test_fixture* fx = viewer_app_begin(t, &v.view, &a);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, a.paints);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PAINT));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 630, 10));
	v.viewer.overlay = true;
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, a.paints >= 1);
	DD_EXPECT_EQ_I64(t, 640, a.painted.right);
	DD_EXPECT_EQ_I64(t, 0, a.painted.top);
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 630, 10));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 610, 30));
	ui_test_end(fx);
}

/* What the application holds of a viewer - a navigator over its picture - is the view's: it hears the pointer over
   it, and the first move off it, and a press there with its drag and release wherever they go, in the viewer's own
   dips, and names the cursor shown there. The picture takes none of it: no inspect, no zoom on a double click.
   Elsewhere, and once the application lets it go, the pointer is the picture's as ever. */
static void viewer_hold(dd_test* t)
{
	pair_view v;
	viewer_app a;
	pair_view_init(&v);
	memset(&a, 0, sizeof a);
	a.hold_cursor = UI_CURSOR_LINK;
	ui_test_fixture* fx = viewer_app_begin(t, &v.view, &a);
	if (fx == NULL)
	{
		return;
	}
	v.b.texture = ui_test_texture(&fx->host, 40, 30, pic_green);
	v.b.hold = (ld_rectf){.x = 300.0f, .y = 100.0f, .width = 40.0f, .height = 40.0f};
	ui_show(&v.view, ID_PAIR_B, true);
	ui_update(&v.view, ID_PAIR_B);
	(void)ui_test_frame(&fx->window);
	/* B lies below A, so its own dips are not the view's; its picture, a pixel to a pixel, spans 120 to 520 across. */
	const ld_rectf rb = ui_test_rect(&v.view, ID_PAIR_B);
	DD_EXPECT_NEAR(t, 240.0, (double)rb.y, 1e-3);
	const ld_pointf held = {rb.x + 320.0f, rb.y + 120.0f};
	const ld_pointf picture = {rb.x + 200.0f, rb.y + 120.0f};

	(void)ui_test_move(&fx->window, held.x, held.y);
	(void)ui_test_move(&fx->window, held.x + 1.0f, held.y);
	DD_EXPECT_EQ_U64(t, 2, a.pointers);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_MOVE, a.pointer_kind);
	DD_EXPECT_NEAR(t, 321.0, (double)a.pointer_at.x, 1e-3);
	DD_EXPECT_NEAR(t, 120.0, (double)a.pointer_at.y, 1e-3);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_LINK, fx->host.cursor);

	const uint32_t views = ui_test_count(&fx->heard, UI_EV_VIEW);
	(void)ui_test_down(&fx->window, held.x, held.y, UI_POINTER_LEFT, 1);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_DOWN, a.pointer_kind);
	DD_EXPECT_NEAR(t, 320.0, (double)a.pointer_at.x, 1e-3);
	DD_EXPECT_NEAR(t, 120.0, (double)a.pointer_at.y, 1e-3);
	DD_EXPECT(t, !ui_viewer_inspecting(&v.view, ID_PAIR_B));
	DD_EXPECT_EQ_U64(t, ID_PAIR_B, v.view.capture);
	(void)ui_test_move(&fx->window, rb.x + 100.0f, rb.y + 20.0f);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_MOVE, a.pointer_kind);
	DD_EXPECT_NEAR(t, 100.0, (double)a.pointer_at.x, 1e-3);
	DD_EXPECT_NEAR(t, 20.0, (double)a.pointer_at.y, 1e-3);
	(void)ui_test_up(&fx->window, rb.x + 100.0f, rb.y + 20.0f, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_UP, a.pointer_kind);
	DD_EXPECT_EQ_U64(t, 0, v.view.capture);
	(void)ui_test_down(&fx->window, held.x, held.y, UI_POINTER_LEFT, 2);
	(void)ui_test_up(&fx->window, held.x, held.y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_UP, a.pointer_kind);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.b.fit);
	DD_EXPECT_EQ_U64(t, views, ui_test_count(&fx->heard, UI_EV_VIEW));

	/* Off it, the view hears the pointer go, once, and the picture has it. */
	(void)ui_test_move(&fx->window, held.x, held.y);
	const uint32_t hovered = a.pointers;
	(void)ui_test_move(&fx->window, picture.x, picture.y);
	DD_EXPECT_EQ_U64(t, hovered + 1, a.pointers);
	DD_EXPECT_NEAR(t, 200.0, (double)a.pointer_at.x, 1e-3);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_ZOOM_IN, fx->host.cursor);
	(void)ui_test_move(&fx->window, picture.x + 10.0f, picture.y);
	DD_EXPECT_EQ_U64(t, hovered + 1, a.pointers);
	/* Out of the window from over it, the view hears that too. */
	(void)ui_test_move(&fx->window, held.x, held.y);
	(void)ui_test_input(&fx->window, &(ui_input){.kind = UI_IN_POINTER_LEAVE});
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_LEAVE, a.pointer_kind);

	const uint32_t heard = a.pointers;
	(void)ui_test_click(&fx->window, picture.x, picture.y);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.b.fit);
	DD_EXPECT_NEAR(t, 2.0, (double)v.b.zoom, 1e-6);
	/* Let go, the picture takes the pointer there too. */
	v.b.hold = (ld_rectf){.width = 0.0f};
	(void)ui_test_move(&fx->window, held.x, held.y);
	(void)ui_test_click(&fx->window, held.x, held.y);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.b.fit);
	DD_EXPECT_EQ_U64(t, heard, a.pointers);
	ui_test_end(fx);
}

/* A drag carries the picture; its centre is held to what shows, so a drag back from an edge moves it at once. */
static void viewer_pan_held_to_edges(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	ld_pointf from = {320.0f, 240.0f};
	ld_pointf to = {220.0f, 140.0f};
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	v.viewer.fit = UI_VIEWER_ACTUAL;
	v.viewer.centre.x = 640.0f;
	v.viewer.centre.y = 480.0f;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, 740.0, (double)v.viewer.centre.x, 1e-3);
	DD_EXPECT_NEAR(t, 580.0, (double)v.viewer.centre.y, 1e-3);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_VIEW));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_PRESS));

	to.x = 2320.0f;
	to.y = 240.0f;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, 320.0, (double)v.viewer.centre.x, 1e-3);
	to.x = 310.0f;
	(void)ui_test_drag(&fx->window, from, to, 2);
	DD_EXPECT_NEAR(t, 330.0, (double)v.viewer.centre.x, 1e-3);
	ui_test_end(fx);
}

/* A picture stored turned is shown as its orientation says: stored on its side, turned a quarter clockwise. */
static void viewer_orientation(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	pic_node node;
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 960;
	v.viewer.size.height = 1280;
	v.viewer.orientation = DD_ORIENTATION_RIGHT_TOP;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = pic_quadrants(fx, 960, 1280, pic_red, pic_green, pic_blue, pic_white);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	/* Shown 1280 by 960 at half: the stored bottom left is now the top left. */
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 100, 100));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 540, 100));
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 540, 380));
	DD_EXPECT_EQ_U64(t, pic_white, ui_test_pixel(&fx->window, 0, 100, 380));
	node = pic_find(fx, &v.view, ID_VIEWER);
	DD_EXPECT_NEAR(t, 0.5, node.node.value, 1e-6);

	/* Mirrored: the stored top left shows at the top right. */
	v.viewer.orientation = DD_ORIENTATION_TOP_RIGHT;
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	v.viewer.texture = pic_quadrants(fx, 1280, 960, pic_red, pic_green, pic_blue, pic_white);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 100, 100));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 540, 100));
	DD_EXPECT_EQ_U64(t, pic_white, ui_test_pixel(&fx->window, 0, 100, 380));
	ui_test_end(fx);
}

/* Two pictures side by side, each fitted in its half; split, each on its side of a divider the pointer drags. */
static void viewer_compare(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	ld_pointf from = {320.0f, 100.0f};
	ld_pointf to = {480.0f, 100.0f};
	uint32_t ground;
	viewer_view_init(&v, viewer_click_zoom_def);
	v.viewer.size.width = 640;
	v.viewer.size.height = 480;
	v.viewer.other_size.width = 640;
	v.viewer.other_size.height = 480;
	v.viewer.compare = UI_COMPARE_SIDE;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	ground = ui_test_pixel(&fx->window, 0, 320, 240);
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	v.viewer.other = ui_test_texture(&fx->host, 64, 48, pic_blue);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 160, 240));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 480, 240));
	/* Each fitted into a half 319 wide, 239 tall: the ground above it. */
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 160, 60));

	v.viewer.compare = UI_COMPARE_SPLIT;
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 100, 240));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 540, 240));
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, 0.75, (double)v.viewer.split, 1e-3);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_VIEW));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 400, 100));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 560, 100));
	ui_test_end(fx);
}

/* An equirectangular picture seen from inside: the camera opens on its middle at 85 degrees, steps the field of view
   and leaves the projection past the widest, and a drag turns it a field of view across the pane. */
static void viewer_panorama(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	pic_node node;
	ld_pointf from = {320.0f, 240.0f};
	ld_pointf to = {384.0f, 240.0f};
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 512;
	v.viewer.size.height = 256;
	v.viewer.projection = UI_PROJECT_PANORAMA;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 85.0, (double)v.viewer.fov, 1e-4);
	DD_EXPECT_NEAR(t, 0.0, (double)v.viewer.yaw, 1e-4);
	DD_EXPECT_NEAR(t, 0.0, (double)v.viewer.pitch, 1e-4);
	v.viewer.texture = ui_test_texture(&fx->host, 512, 256, pic_orange);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_orange, ui_test_pixel(&fx->window, 0, 320, 240));
	node = pic_find(fx, &v.view, ID_VIEWER);
	DD_EXPECT_STR(t, "panorama", dd_string_cstr(node.text));
	DD_EXPECT_NEAR(t, 85.0, node.node.value, 1e-4);

	(void)pic_wheel(fx, 320.0f, 240.0f, -48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 70.0, (double)v.viewer.fov, 1e-4);
	(void)pic_wheel(fx, 320.0f, 240.0f, 48.0f * 3.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_NEAR(t, 120.0, (double)v.viewer.fov, 1e-4);
	DD_EXPECT_EQ_U64(t, UI_PROJECT_PANORAMA, v.viewer.projection);
	(void)pic_wheel(fx, 320.0f, 240.0f, 48.0f, (uint16_t)UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, UI_PROJECT_FLAT, v.viewer.projection);
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);

	v.viewer.projection = UI_PROJECT_PANORAMA;
	v.viewer.fov = 85.0f;
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, -8.5, (double)v.viewer.yaw, 1e-3);
	DD_EXPECT_NEAR(t, 0.0, (double)v.viewer.pitch, 1e-3);
	ui_test_end(fx);
}

/* A dd_image_view bound in place of a texture: uploaded through the host, again when it changes in place, and let go
   when unbound. */
static void viewer_bound_pixels(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	pic_pixels px = pic_pixels_make(t, 64, 32, pic_green);
	ui_pixels bound;
	viewer_view_init(&v, viewer_def);
	if (px.bytes.p == NULL)
	{
		return;
	}
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		pic_pixels_free(t, &px);
		return;
	}
	memset(&bound, 0, sizeof bound);
	bound.image = px.image;
	bound.generation = 1;
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_VIEWER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.viewer.uploads);
	DD_EXPECT(t, v.viewer.bound.generation != 0);
	DD_EXPECT(t, pic_host_holds(fx, (uint64_t)(uintptr_t)&v.viewer));
	/* 64 by 32 at a pixel to a pixel, in the middle. */
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 320, 240));

	pic_pixels_fill(&px, pic_blue);
	ui_changed(&v.view, ID_VIEWER, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.viewer.uploads);
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 320, 240));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.viewer.uploads);

	ui_unbind(&v.view, ID_VIEWER);
	DD_EXPECT_EQ_U64(t, 0, v.viewer.bound.generation);
	DD_EXPECT(t, !pic_host_holds(fx, (uint64_t)(uintptr_t)&v.viewer));
	ui_test_end(fx);
	pic_pixels_free(t, &px);
}

/* The agent sets the scale - 0 is Fit - pans by dips, and presses, through the events input makes; the snapshot gives
   the scale and its range. */
static void viewer_agent(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	pic_node node;
	const ui_test_heard* heard;
	viewer_view_init(&v, viewer_def);
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIEWER, UI_DO_SET_VALUE, 2.0, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.viewer.fit);
	DD_EXPECT_NEAR(t, 2.0, (double)v.viewer.zoom, 1e-6);
	heard = ui_test_last(&fx->heard, UI_EV_VIEW);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, UI_VIA_TEST, heard->via);
	}
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIEWER, UI_DO_SCROLL, 0.0, 50.0f, 0.0f));
	DD_EXPECT_NEAR(t, 665.0, (double)v.viewer.centre.x, 1e-3);
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIEWER, UI_DO_SET_VALUE, 100.0, 0.0f, 0.0f));
	DD_EXPECT_NEAR(t, 16.0, (double)v.viewer.zoom, 1e-6);
	node = pic_find(fx, &v.view, ID_VIEWER);
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_NEAR(t, 16.0, node.node.value, 1e-6);
		DD_EXPECT_NEAR(t, 0.05, node.node.min, 1e-6);
		DD_EXPECT_NEAR(t, 16.0, node.node.max, 1e-6);
		DD_EXPECT(t, (node.node.actions & UI_CAN_SET_VALUE) != 0 && (node.node.actions & UI_CAN_SCROLL) != 0);
		DD_EXPECT(t, (node.node.state & UI_STATE_SCROLLABLE) != 0);
	}
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIEWER, UI_DO_SET_VALUE, 0.0, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIEWER, UI_DO_PRESS, 0.0, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pic_act(fx, &v.view, ID_VIEWER, UI_DO_RENAME, 0.0, 0.0f, 0.0f));
	ui_test_end(fx);
}

/* With no picture there is no scale to set: it is refused, and the picture that comes next is fitted. */
static void viewer_agent_empty(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	viewer_view_init(&v, viewer_def);
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pic_act(fx, &v.view, ID_VIEWER, UI_DO_SET_VALUE, 2.0, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_VIEW));
	ui_test_end(fx);
}

/* With the keyboard: plus steps in, Escape returns to Fit, and ui's zoom commands run on it. */
static void viewer_keys_and_commands(dd_test* t)
{
	viewer_view v;
	ui_test_fixture* fx;
	viewer_view_init(&v, viewer_focusable_def);
	v.viewer.size.width = 1280;
	v.viewer.size.height = 960;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.viewer.texture = ui_test_texture(&fx->host, 64, 48, pic_red);
	ui_update(&v.view, ID_VIEWER);
	(void)ui_test_click(&fx->window, 320.0f, 240.0f);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_ADD, 0));
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_ESCAPE, 0));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	DD_EXPECT(t, !ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0));
	DD_EXPECT_OK(t, ui_command_run(fx->window.w, UI_CMD_ZOOM_IN, 0, (uint16_t)UI_VIA_TEST));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_ZOOM, v.viewer.fit);
	DD_EXPECT_NEAR(t, 0.67, (double)v.viewer.zoom, 1e-6);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0));
	DD_EXPECT_OK(t, ui_command_run(fx->window.w, UI_CMD_ZOOM_RESET, 0, (uint16_t)UI_VIA_TEST));
	DD_EXPECT_EQ_U64(t, UI_VIEWER_FIT, v.viewer.fit);
	ui_test_end(fx);
}

static const dd_test_case viewer_cases[] = {
	{"fit_and_actual", viewer_fit_and_actual},
	{"room_below_preview", viewer_leaves_room_below_preview},
	{"zoom_ladder", viewer_zoom_ladder},
	{"wheel_zoom", viewer_wheel_zoom},
	{"wheel_pass", viewer_wheel_pass},
	{"click_and_inspect", viewer_click_and_inspect},
	{"inspect_follows_pointer", viewer_inspect_follows_pointer},
	{"inspect_holds_when_view_moves", viewer_inspect_holds_when_view_moves},
	{"hands_over_inspect", viewer_hands_over_inspect},
	{"hand_over_refused", viewer_hand_over_refused},
	{"part", viewer_part},
	{"overlay", viewer_overlay},
	{"hold", viewer_hold},
	{"pan_held_to_edges", viewer_pan_held_to_edges},
	{"orientation", viewer_orientation},
	{"compare", viewer_compare},
	{"panorama", viewer_panorama},
	{"bound_pixels", viewer_bound_pixels},
	{"agent", viewer_agent},
	{"agent_empty", viewer_agent_empty},
	{"keys_and_commands", viewer_keys_and_commands},
};

const dd_test_suite ui_pictures_viewer_suite = {"pictures_viewer", viewer_cases,
                                                sizeof viewer_cases / sizeof viewer_cases[0]};

/* ---- The video surface and the framebuffer -------------------------------------------------------------------- */

enum
{
	ID_VIDEO = 1,
	ID_FRAMEBUFFER = 2
};

typedef struct media_view
{
	ui_view view;
	ui_picture_state video;
	ui_picture_state framebuffer;
} media_view;

static const ui_def video_def[] = {
	{.kind = UI_PICTURE, .id = ID_VIDEO, .style = UI_PICTURE_VIDEO, .state = offsetof(media_view, video)},
};

static const ui_def framebuffer_def[] = {
	{.kind = UI_PICTURE, .id = ID_FRAMEBUFFER, .state = offsetof(media_view, framebuffer)},
};

static void media_view_init(media_view* v, const ui_def* def)
{
	memset(v, 0, sizeof *v);
	v->view.def = def;
	v->view.count = 1;
	v->view.size = sizeof *v;
}

/* A frame fitted with its pixels' shape kept; the same texture's pixels replaced in place show once it is updated;
   a press and a double click are the view's. */
static void video_frames(dd_test* t)
{
	media_view v;
	ui_test_fixture* fx;
	pic_node node;
	pic_pixels next = pic_pixels_make(t, 320, 240, pic_blue);
	uint32_t ground;
	media_view_init(&v, video_def);
	if (next.bytes.p == NULL)
	{
		return;
	}
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		pic_pixels_free(t, &next);
		return;
	}
	ground = ui_test_pixel(&fx->window, 0, 320, 240);
	node = pic_find(fx, &v.view, ID_VIDEO);
	DD_EXPECT(t, (node.node.state & UI_STATE_BUSY) != 0);
	DD_EXPECT_EQ_U64(t, UI_ROLE_VIDEO, node.node.role);

	v.video.texture = ui_test_texture(&fx->host, 320, 240, pic_red);
	v.video.size.width = 320;
	v.video.size.height = 240;
	ui_update(&v.view, ID_VIDEO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.video.pending);
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 10, 10));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 630, 470));

	/* The decoder's next frame, in place under the same texture. */
	DD_EXPECT_OK(t, draw_textures_replace(fx->host.textures, v.video.texture, next.image));
	ui_update(&v.view, ID_VIDEO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 320, 240));

	/* Pixels twice as wide as tall: 640 by 240, the ground above and below. */
	v.video.aspect = 2.0f;
	ui_update(&v.view, ID_VIDEO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 320, 60));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 320, 240));

	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_click(&fx->window, 320.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	(void)ui_test_double_click(&fx->window, 320.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_OPEN));
	DD_EXPECT_OK(t, pic_act(fx, &v.view, ID_VIDEO, UI_DO_OPEN, 0.0, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_OPEN));
	ui_test_end(fx);
	pic_pixels_free(t, &next);
}

/* A frame of another shape lays the surface out again: a clip wider than tall, then one taller than wide. */
static void video_reshapes(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1},
		{.kind = UI_PICTURE, .id = ID_VIDEO, .style = UI_PICTURE_VIDEO, .state = offsetof(media_view, video)},
	};
	media_view v;
	ui_test_fixture* fx;
	media_view_init(&v, def);
	v.view.count = 2;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	v.video.texture = ui_test_texture(&fx->host, 200, 100, pic_red);
	v.video.size.width = 200;
	v.video.size.height = 100;
	ui_update(&v.view, ID_VIDEO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 100.0, (double)v.video.control.bounds.height, 0.5);

	v.video.size.width = 100;
	v.video.size.height = 200;
	ui_update(&v.view, ID_VIDEO);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 200.0, (double)v.video.control.bounds.height, 0.5);
	ui_test_end(fx);
}

/* Bound pixels uploaded once a generation, at whole multiples of the screen's pixels where asked, again when bound
   with a new generation or changed in place, and let go with the view. */
static void framebuffer_uploads(dd_test* t)
{
	media_view v;
	ui_test_fixture* fx;
	pic_pixels px = pic_pixels_make(t, 100, 75, pic_red);
	ui_pixels bound;
	uint32_t ground;
	const uint64_t key = (uint64_t)(uintptr_t)&v.framebuffer;
	media_view_init(&v, framebuffer_def);
	if (px.bytes.p == NULL)
	{
		return;
	}
	v.framebuffer.fit = UI_FIT_INTEGER;
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		pic_pixels_free(t, &px);
		return;
	}
	ground = ui_test_pixel(&fx->window, 0, 320, 240);
	memset(&bound, 0, sizeof bound);
	bound.image = px.image;
	bound.generation = 1;
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_FRAMEBUFFER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.framebuffer.frames);
	DD_EXPECT_EQ_U64(t, 1, v.framebuffer.uploaded);
	DD_EXPECT(t, pic_host_holds(fx, key));
	/* Six times: 600 by 450 from (20, 15). */
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 18, 240));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 22, 240));
	DD_EXPECT_EQ_U64(t, pic_red, ui_test_pixel(&fx->window, 0, 617, 240));
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 622, 240));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.framebuffer.frames);

	pic_pixels_fill(&px, pic_green);
	bound.generation = 2;
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_FRAMEBUFFER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 2, v.framebuffer.frames);
	DD_EXPECT_EQ_U64(t, pic_green, ui_test_pixel(&fx->window, 0, 320, 240));

	pic_pixels_fill(&px, pic_blue);
	ui_changed(&v.view, ID_FRAMEBUFFER, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, v.framebuffer.frames);
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 320, 240));

	/* Pixels twice as wide as tall: three times, 600 by 225. */
	bound.aspect = 2.0f;
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_FRAMEBUFFER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 320, 100));
	DD_EXPECT_EQ_U64(t, pic_blue, ui_test_pixel(&fx->window, 0, 320, 240));

	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_text(&v.view, ID_FRAMEBUFFER, dd_string_cstr("no"), 1));
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, NULL, NULL, NULL));
	DD_EXPECT(t, !pic_host_holds(fx, key));
	ui_test_end(fx);
	pic_pixels_free(t, &px);
}

static void framebuffer_zero_generation_drops(dd_test* t)
{
	media_view v;
	ui_test_fixture* fx;
	pic_pixels px = pic_pixels_make(t, 32, 24, pic_red);
	const uint64_t key = (uint64_t)(uintptr_t)&v.framebuffer;
	ui_pixels bound;
	media_view_init(&v, framebuffer_def);
	if (px.bytes.p == NULL)
	{
		return;
	}
	fx = pic_begin(t, &v.view);
	if (fx == NULL)
	{
		pic_pixels_free(t, &px);
		return;
	}
	memset(&bound, 0, sizeof bound);
	bound.image = px.image;
	bound.generation = 0;
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_FRAMEBUFFER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.framebuffer.frames);
	DD_EXPECT(t, v.framebuffer.texture.generation != 0);
	DD_EXPECT(t, pic_host_holds(fx, key));
	ui_unbind(&v.view, ID_FRAMEBUFFER);
	DD_EXPECT(t, !pic_host_holds(fx, key));
	DD_EXPECT_EQ_U64(t, 0, v.framebuffer.texture.generation);
	DD_EXPECT_OK(t, ui_bind_pixels(&v.view, ID_FRAMEBUFFER, bound));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, pic_host_holds(fx, key));
	DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, NULL, NULL, NULL));
	DD_EXPECT(t, !pic_host_holds(fx, key));
	ui_test_end(fx);
	pic_pixels_free(t, &px);
}

static const dd_test_case media_cases[] = {
	{"video_frames", video_frames},
	{"video_reshapes", video_reshapes},
	{"framebuffer_uploads", framebuffer_uploads},
	{"framebuffer_zero_generation_drops", framebuffer_zero_generation_drops},
};

const dd_test_suite ui_pictures_media_suite = {"pictures_media", media_cases,
                                               sizeof media_cases / sizeof media_cases[0]};

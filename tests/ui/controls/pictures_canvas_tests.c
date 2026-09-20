// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 4's canvas suite: the one low-level path heard by a view of the test's own. It paints into the
// pixels it is given and again when updated - its texture replaced in place too; it hears the pointer in its own dips,
// only what its wants ask, held while a press captures it; keys it takes and keys it leaves, typed text; the window's
// fixed step; and the parts it describes nested in the snapshot, where the agent presses them by key.

#include "ui_tests.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_pictures_canvas_suite;

enum
{
	ID_CANVAS = 1,
	ID_MENU = 2,
	CANVAS_TOP = 40, /* the spacer above the canvas, in dips */
	CANVAS_TEXT = 32
};

/* Colours as ui_test_pixel gives them: 0xAARRGGBB. */
static const uint32_t canvas_green = 0xFF00FF00u;
static const uint32_t canvas_red = 0xFFFF0000u;
static const uint32_t canvas_blue = 0xFF0000FFu;

typedef struct canvas_view
{
	ui_view view;
	ui_canvas_state canvas;
	ui_menu_bar_state menu;
	ui_canvas_state overlay;
} canvas_view;

static const ui_def canvas_def[] = {
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_SPACER, .height = CANVAS_TOP},
	{.kind = UI_CANVAS, .id = ID_CANVAS, .grow = 1, .state = offsetof(canvas_view, canvas)},
};

static const ui_def canvas_focusable_def[] = {
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_SPACER, .height = CANVAS_TOP},
	{.kind = UI_CANVAS, .id = ID_CANVAS, .grow = 1, .state = offsetof(canvas_view, canvas), .flags = UI_FOCUSABLE},
};

static const ui_def canvas_menu_def[] = {
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_MENU_BAR, .id = ID_MENU, .state = offsetof(canvas_view, menu), .group = 1},
	{.kind = UI_CANVAS, .id = ID_CANVAS, .grow = 1, .state = offsetof(canvas_view, canvas)},
};

static const ui_slot canvas_slots[] = {{.slot = 0, .dock = (uint16_t)UI_FILL}};

/* The parts the view describes: a board with a piece on it, and a score beside it - in the canvas's dips. */
static const ui_access_node canvas_parts[] = {
	{.key = 7,
     .name = DD_STR("Board"),
     .bounds = {.x = 10.0f, .y = 10.0f, .width = 100.0f, .height = 50.0f},
     .role = UI_ROLE_GROUP,
     .parent = UINT32_MAX},
	{.key = 8,
     .name = DD_STR("Piece"),
     .value = DD_STR("white"),
     .bounds = {.x = 20.0f, .y = 20.0f, .width = 10.0f, .height = 10.0f},
     .role = UI_ROLE_BUTTON,
     .parent = 0},
	{.key = 9,
     .name = DD_STR("Score"),
     .value = DD_STR("12"),
     .bounds = {.x = 200.0f, .y = 10.0f, .width = 60.0f, .height = 20.0f},
     .role = UI_ROLE_TEXT,
     .parent = UINT32_MAX},
};

/* What the test's view heard, and how it answers. */
typedef struct canvas_app
{
	uint32_t paints;
	ld_rect painted; /* the pixels the last paint was given */
	float scale;
	draw_texture_ref texture; /* painted over the canvas where set; else green with a red corner */
	uint32_t pointers;
	ui_input pointer; /* the last pointer event: its at in the canvas's dips */
	uint32_t key_downs;
	uint16_t key;
	uint32_t key_answer; /* UI_DONE takes a key; UI_DEFAULT leaves it */
	uint32_t wheel_answer;
	uint32_t right_answer; /* the answer to a right press or release */
	uint32_t contexts;
	bool painted_text; /* the paint was given the window's text cache and a scratch arena */
	uint32_t texts;
	char text[CANVAS_TEXT];
	uint32_t steps;
	ui_step step;
	bool describe; /* answers UI_Q_SNAPSHOT with canvas_parts */
	int32_t corner_size;
} canvas_app;

static uint32_t canvas_app_paint(canvas_app* a, const ui_event* e)
{
	const ld_rect px = e->in.paint.pixels;
	a->paints += 1;
	a->painted = px;
	a->scale = e->in.paint.scale;
	a->painted_text = e->in.paint.text != NULL && e->in.paint.scratch != NULL;
	if (a->texture.generation != 0)
	{
		const ld_rect src = {0, 0, 8, 8};
		draw_list_image(e->in.paint.rec, a->texture, px, src, 0, 1.0f, DRAW_SAMPLER_POINT);
	}
	else
	{
		const int32_t side = a->corner_size > 0 ? a->corner_size : 10;
		const ld_rect corner = {px.left, px.top, px.left + side, px.top + side};
		draw_list_fill_rect(e->in.paint.rec, px, draw_color_rgba8(0, 255, 0, 255));
		if (a->corner_size != 0)
		{
			ui_canvas_part(&e->in.paint, 1, corner);
		}
		draw_list_fill_rect(e->in.paint.rec, corner, draw_color_rgba8(255, 0, 0, 255));
	}
	return UI_DONE;
}

static uint32_t canvas_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	canvas_app* a = (canvas_app*)app;
	(void)view;
	switch (e->type)
	{
	case UI_EV_PAINT: return canvas_app_paint(a, e);
	case UI_EV_POINTER:
		a->pointers += 1;
		a->pointer = e->in.input;
		a->pointer.text = dd_string_make(NULL, 0);
		if (e->in.input.kind == (uint16_t)UI_IN_WHEEL)
		{
			return a->wheel_answer;
		}
		return e->in.input.button == (uint16_t)UI_POINTER_RIGHT ? a->right_answer : (uint32_t)UI_DONE;
	case UI_EV_CONTEXT: a->contexts += 1; return UI_DONE;
	case UI_EV_KEY:
		if (e->in.input.kind == (uint16_t)UI_IN_KEY_DOWN)
		{
			a->key_downs += 1;
			a->key = e->in.input.key;
		}
		return a->key_answer;
	case UI_EV_TEXT:
	{
		const size_t n = e->in.text.len < sizeof a->text - 1 ? e->in.text.len : sizeof a->text - 1;
		a->texts += 1;
		if (n != 0)
		{
			memcpy(a->text, e->in.text.p, n);
		}
		a->text[n] = 0;
		return UI_DONE;
	}
	case UI_EV_STEP:
		a->steps += 1;
		a->step = e->in.step;
		return UI_DONE;
	case UI_Q_SNAPSHOT:
	{
		size_t i;
		if (!a->describe)
		{
			return UI_DEFAULT;
		}
		for (i = 0; i < sizeof canvas_parts / sizeof canvas_parts[0]; ++i)
		{
			(void)ui_reply_node(reply, &canvas_parts[i]);
		}
		return UI_ANSWERED;
	}
	default: return UI_DEFAULT;
	}
}

/* The canvas below a spacer of CANVAS_TOP dips, filling the rest of a window of 640 by 480 at scale 1, its view's
   callback the test's, the window's commands those of tables where given; null with the test failed. */
static ui_test_fixture* canvas_begin_with(dd_test* t, canvas_view* v, canvas_app* a, uint32_t wants, bool focusable,
                                          const ui_app_def* tables)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx;
	memset(v, 0, sizeof *v);
	memset(a, 0, sizeof *a);
	a->key_answer = UI_DONE;
	a->wheel_answer = UI_DONE;
	a->right_answer = UI_DONE;
	v->view.def = tables != NULL && tables->menu_count != 0 ? canvas_menu_def
	              : focusable                               ? canvas_focusable_def
	                                                        : canvas_def;
	v->view.count = (uint32_t)(sizeof canvas_def / sizeof canvas_def[0]);
	v->view.size = sizeof *v;
	v->canvas.wants = wants;
	fx = ui_test_begin(t, tables, size, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	ui_test_activate(&fx->window, true);
	ui_window_set_slots(fx->window.w, (ui_slot_list){canvas_slots, 1});
	if (!DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v->view, canvas_view_fn, a)))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

static ui_test_fixture* canvas_begin(dd_test* t, canvas_view* v, canvas_app* a, uint32_t wants, bool focusable)
{
	return canvas_begin_with(t, v, a, wants, focusable, NULL);
}

static dd_status canvas_act(ui_test_fixture* fx, const canvas_view* v, uint32_t kind, uint64_t key, float dx, float dy)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = (uint32_t)UI_VIA_TEST;
	a.view = v->view.index;
	a.id = ID_CANVAS;
	a.key = key;
	a.delta.x = dx;
	a.delta.y = dy;
	return ui_window_act(fx->window.w, &a);
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

static void canvas_fits_width(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .pad_x = 10},
		{.kind = UI_CANVAS,
	     .id = ID_CANVAS,
	     .max_width = 200,
	     .align = UI_ALIGN_CENTRE,
	     .state = offsetof(canvas_view, canvas)},
	};
	canvas_view v = {.view = {.def = def, .count = 2, .size = sizeof v},
	                 .canvas = {.height_per_width = 0.75f, .height_extra = 2.0f}};
	ui_test_fixture* fx = ui_test_begin(t, NULL, (ld_size){300, 260}, 1.0f);
	if (fx == NULL)
	{
		return;
	}
	ui_window_set_slots(fx->window.w, (ui_slot_list){canvas_slots, 1});
	if (DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, NULL, NULL)))
	{
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, v.canvas.control.bounds.width == 200.0f && v.canvas.control.bounds.height == 152.0f);
		ui_test_resize(&fx->window, (ld_size){140, 260}, 1.0f);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, v.canvas.control.bounds.width == 120.0f && v.canvas.control.bounds.height == 92.0f);
	}
	ui_test_end(fx);
}

/* The view paints into the canvas's pixels - below the spacer, across the window - and again when it is updated. */
static void canvas_part_damage(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, 0, false);
	if (fx == NULL)
	{
		return;
	}
	a.corner_size = 20;
	ui_update(&v.view, ID_CANVAS);
	(void)ui_test_frame(&fx->window);
	a.corner_size = 5;
	ui_update(&v.view, ID_CANVAS);
	(void)ui_test_frame(&fx->window);
	const ld_rect r = fx->window.last.damage;
	DD_EXPECT(t, r.left == 0 && r.top == CANVAS_TOP && r.right == 20 && r.bottom == CANVAS_TOP + 20);
	DD_EXPECT_EQ_U64(t, canvas_green, ui_test_pixel(&fx->window, 0, 10, CANVAS_TOP + 10));
	ui_update(&v.view, ID_CANVAS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ld_rect_is_empty(fx->window.last.damage));
	ui_test_end(fx);
}

static void canvas_paints(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, 0, false);
	uint32_t before;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, a.paints >= 1);
	DD_EXPECT_EQ_U64(t, a.paints, v.canvas.paints);
	DD_EXPECT_EQ_I64(t, 0, a.painted.left);
	DD_EXPECT_EQ_I64(t, CANVAS_TOP, a.painted.top);
	DD_EXPECT_EQ_I64(t, 640, a.painted.right);
	DD_EXPECT_EQ_I64(t, 480, a.painted.bottom);
	DD_EXPECT_NEAR(t, 1.0, (double)a.scale, 0.0);
	DD_EXPECT(t, a.painted_text);
	DD_EXPECT_EQ_U64(t, canvas_green, ui_test_pixel(&fx->window, 0, 320, 240));
	DD_EXPECT_EQ_U64(t, canvas_green, ui_test_pixel(&fx->window, 0, 639, 479));
	DD_EXPECT_EQ_U64(t, canvas_red, ui_test_pixel(&fx->window, 0, 5, CANVAS_TOP + 5));
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, 320, CANVAS_TOP / 2) != canvas_green);

	before = a.paints;
	ui_update(&v.view, ID_CANVAS);
	DD_EXPECT_EQ_U64(t, 1, v.canvas.updates);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, a.paints > before);
	ui_test_end(fx);
}

/* What the commands do not show - a texture whose pixels were replaced in place - shows once the canvas is updated. */
static void canvas_texture_in_place(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, 0, false);
	uint8_t blue[8 * 8 * 4];
	dd_image_view next;
	size_t i;
	if (fx == NULL)
	{
		return;
	}
	a.texture = ui_test_texture(&fx->host, 8, 8, canvas_red);
	ui_update(&v.view, ID_CANVAS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, canvas_red, ui_test_pixel(&fx->window, 0, 320, 240));

	for (i = 0; i < sizeof blue; i += 4)
	{
		blue[i] = 0xFF;
		blue[i + 1] = 0;
		blue[i + 2] = 0;
		blue[i + 3] = 0xFF;
	}
	memset(&next, 0, sizeof next);
	next.pixels = blue;
	next.stride = 8 * 4;
	next.width = 8;
	next.height = 8;
	next.format = DD_PIXEL_BGRA8;
	DD_EXPECT_OK(t, draw_textures_replace(fx->host.textures, a.texture, next));
	ui_update(&v.view, ID_CANVAS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, canvas_blue, ui_test_pixel(&fx->window, 0, 320, 240));
	DD_EXPECT_EQ_U64(t, canvas_blue, ui_test_pixel(&fx->window, 0, 5, CANVAS_TOP + 5));
	ui_test_end(fx);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

/* Presses and their moves in the canvas's dips; moves with no press only where it wants them; a press holds the
   pointer outside it; the wheel as the view answers it; the canvas's own cursor. */
static void canvas_decorative_hit_through(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_DOCK, .children = 2},
		{.kind = UI_CANVAS, .id = ID_CANVAS, .state = offsetof(canvas_view, canvas)},
		{.kind = UI_CANVAS, .id = 3, .dock = UI_OVER, .flags = UI_DECORATIVE, .state = offsetof(canvas_view, overlay)},
	};
	canvas_view v = {.view = {.def = def, .count = 3, .size = sizeof v}, .canvas = {.wants = UI_CANVAS_POINTER}};
	canvas_app app = {0};
	ui_test_fixture* fx = ui_test_begin(t, NULL, (ld_size){320, 240}, 1.0f);
	if (fx == NULL) return;
	ui_window_set_slots(fx->window.w, (ui_slot_list){canvas_slots, 1});
	if (DD_EXPECT_OK(t, ui_window_set_view(fx->window.w, 0, &v.view, canvas_view_fn, &app)))
	{
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, v.overlay.paints > 0);
		(void)ui_test_down(&fx->window, 100.0f, 100.0f, UI_POINTER_LEFT, 1);
		DD_EXPECT_EQ_U64(t, 1, v.canvas.captured);
		(void)ui_test_up(&fx->window, 100.0f, 100.0f, UI_POINTER_LEFT);
		v.overlay.wants = UI_CANVAS_POINTER;
		(void)ui_test_down(&fx->window, 100.0f, 100.0f, UI_POINTER_LEFT, 1);
		DD_EXPECT_EQ_U64(t, 0, v.canvas.captured);
		DD_EXPECT_EQ_U64(t, 1, v.overlay.captured);
		(void)ui_test_up(&fx->window, 100.0f, 100.0f, UI_POINTER_LEFT);
	}
	ui_test_end(fx);
}

static void canvas_pointer(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, (uint32_t)UI_CANVAS_POINTER, false);
	if (fx == NULL)
	{
		return;
	}
	v.canvas.cursor = (uint32_t)UI_CURSOR_CROSS;
	(void)ui_test_click(&fx->window, 100.0f, 140.0f);
	DD_EXPECT_EQ_U64(t, 2, a.pointers);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_UP, a.pointer.kind);
	DD_EXPECT_NEAR(t, 100.0, (double)a.pointer.at.x, 1e-3);
	DD_EXPECT_NEAR(t, 100.0, (double)a.pointer.at.y, 1e-3);

	/* No hover asked: a move is not heard, though the canvas knows where the pointer is, and shows its cursor. */
	(void)ui_test_move(&fx->window, 200.0f, 200.0f);
	DD_EXPECT_EQ_U64(t, 2, a.pointers);
	DD_EXPECT_NEAR(t, 200.0, (double)v.canvas.pointer.x, 1e-3);
	DD_EXPECT_NEAR(t, 160.0, (double)v.canvas.pointer.y, 1e-3);
	DD_EXPECT_EQ_U64(t, 1, v.canvas.inside);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_CROSS, fx->host.cursor);
	v.canvas.wants |= (uint32_t)UI_CANVAS_HOVER;
	(void)ui_test_move(&fx->window, 210.0f, 200.0f);
	DD_EXPECT_EQ_U64(t, 3, a.pointers);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_MOVE, a.pointer.kind);
	DD_EXPECT_NEAR(t, 210.0, (double)a.pointer.at.x, 1e-3);

	/* A press captures the pointer: its moves over the spacer above are the canvas's, above its top. */
	(void)ui_test_down(&fx->window, 100.0f, 140.0f, (uint16_t)UI_POINTER_LEFT, 1);
	DD_EXPECT_EQ_U64(t, 1, v.canvas.captured);
	(void)ui_test_move(&fx->window, 100.0f, 20.0f);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_MOVE, a.pointer.kind);
	DD_EXPECT_NEAR(t, -20.0, (double)a.pointer.at.y, 1e-3);
	(void)ui_test_up(&fx->window, 100.0f, 20.0f, (uint16_t)UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_UP, a.pointer.kind);
	DD_EXPECT_EQ_U64(t, 0, v.canvas.captured);

	/* A right click the view takes is its own; one it leaves to its default brings the context menu. */
	(void)ui_test_down(&fx->window, 100.0f, 140.0f, (uint16_t)UI_POINTER_RIGHT, 1);
	(void)ui_test_up(&fx->window, 100.0f, 140.0f, (uint16_t)UI_POINTER_RIGHT);
	DD_EXPECT_EQ_U64(t, 0, a.contexts);
	a.right_answer = UI_DEFAULT;
	(void)ui_test_down(&fx->window, 100.0f, 140.0f, (uint16_t)UI_POINTER_RIGHT, 1);
	DD_EXPECT_EQ_U64(t, 0, v.canvas.captured);
	(void)ui_test_up(&fx->window, 100.0f, 140.0f, (uint16_t)UI_POINTER_RIGHT);
	DD_EXPECT_EQ_U64(t, 1, a.contexts);

	/* The wheel only where it is wanted, and taken only where the view takes it. */
	a.pointers = 0;
	DD_EXPECT(t, !ui_test_wheel(&fx->window, 100.0f, 140.0f, 0.0f, 48.0f));
	DD_EXPECT_EQ_U64(t, 0, a.pointers);
	v.canvas.wants |= (uint32_t)UI_CANVAS_WHEEL;
	DD_EXPECT(t, ui_test_wheel(&fx->window, 100.0f, 140.0f, 0.0f, 48.0f));
	DD_EXPECT_EQ_U64(t, UI_IN_WHEEL, a.pointer.kind);
	DD_EXPECT_NEAR(t, 48.0, (double)a.pointer.delta.y, 1e-3);
	DD_EXPECT_NEAR(t, 100.0, (double)a.pointer.at.y, 1e-3);
	a.wheel_answer = UI_DEFAULT;
	DD_EXPECT(t, !ui_test_wheel(&fx->window, 100.0f, 140.0f, 0.0f, 48.0f));
	ui_test_end(fx);
}

/* A press gives a canvas that wants keys the keyboard, and then every key is its view's, each heard once - Tab too,
   which moves no focus; a key the view leaves is not taken; text is typed to it. */
static void canvas_keys_and_text(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, (uint32_t)(UI_CANVAS_POINTER | UI_CANVAS_KEYS | UI_CANVAS_TEXT),
	                                   false);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click(&fx->window, 320.0f, 240.0f);
	DD_EXPECT(t, ui_window_focus(fx->window.w) == &v.view);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)'A', 0));
	DD_EXPECT_EQ_U64(t, 1, a.key_downs);
	DD_EXPECT_EQ_U64(t, 'A', a.key);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_LEFT, 0));
	DD_EXPECT_EQ_U64(t, 2, a.key_downs);
	DD_EXPECT_EQ_U64(t, UI_KEY_LEFT, a.key);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_TAB, 0));
	DD_EXPECT_EQ_U64(t, 3, a.key_downs);
	DD_EXPECT_EQ_U64(t, UI_KEY_TAB, a.key);
	/* The keyboard stayed: what is typed is still the canvas's. */
	DD_EXPECT(t, ui_test_type(&fx->window, "hi"));
	DD_EXPECT_EQ_U64(t, 1, a.texts);
	DD_EXPECT_STR(t, "hi", dd_string_cstr(a.text));
	a.key_answer = UI_DEFAULT;
	DD_EXPECT(t, !ui_test_key(&fx->window, (uint16_t)'B', 0));
	DD_EXPECT_EQ_U64(t, 4, a.key_downs);
	DD_EXPECT_EQ_U64(t, 'B', a.key);

	/* Without text in its wants, it is typed nothing. */
	v.canvas.wants = (uint32_t)UI_CANVAS_POINTER;
	a.texts = 0;
	(void)ui_test_type(&fx->window, "x");
	DD_EXPECT_EQ_U64(t, 0, a.texts);
	ui_test_end(fx);
}

/* A key the canvas's view leaves goes on to the window's commands, as from any other control; one it takes is its
   own, though a command has that key too. */
static void canvas_leaves_keys_to_commands(dd_test* t)
{
	static const ui_command commands[] = {
		{.id = 1, .text = DD_STR("&Refresh"), .name = DD_STR("refresh"), .keys = {UI_KEY_F1 + 4}},
	};
	static const ui_menu_entry bar[] = {{.kind = UI_MENU_SUBMENU, .menu = 2}};
	static const ui_menu_entry view[] = {{.kind = UI_MENU_COMMAND, .command = 1}};
	static const ui_menu menus[] = {
		{.id = 1, .entries = bar, .entry_count = 1},
		{.id = 2, .text = DD_STR("&View"), .entries = view, .entry_count = 1},
	};
	uint8_t states[1] = {0};
	ui_app_def tables;
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	memset(&tables, 0, sizeof tables);
	tables.name = dd_string_cstr("canvas keys");
	tables.commands = commands;
	tables.command_count = 1;
	tables.command_states = states;
	tables.menus = menus;
	tables.menu_count = 2;
	fx = canvas_begin_with(t, &v, &a, (uint32_t)(UI_CANVAS_POINTER | UI_CANVAS_KEYS), false, &tables);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click(&fx->window, 320.0f, 240.0f);
	ui_test_recorder_clear(&fx->window_heard);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 4), 0));
	DD_EXPECT_EQ_U64(t, 1, a.key_downs);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->window_heard, UI_EV_COMMAND));
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 9), 0));
	DD_EXPECT_EQ_U64(t, 0, v.menu.keyboard);
	a.key_answer = UI_DEFAULT;
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 4), 0));
	DD_EXPECT_EQ_U64(t, 3, a.key_downs);
	h = ui_test_last(&fx->window_heard, UI_EV_COMMAND);
	DD_EXPECT(t, h != NULL && h->id == 1 && h->via == UI_VIA_KEY);
	DD_EXPECT(t, ui_test_key(&fx->window, 'V', UI_MOD_ALT));
	DD_EXPECT_EQ_U64(t, 1, v.menu.open);
	ui_test_end(fx);
}

/* The window's fixed step reaches a canvas that wants it, with the time since the last, and draws it again. */
static void canvas_step(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, (uint32_t)UI_CANVAS_STEP, false);
	uint32_t before;
	if (fx == NULL)
	{
		return;
	}
	before = a.paints;
	ui_window_step(fx->window.w, 10.0);
	DD_EXPECT_EQ_U64(t, 1, a.steps);
	DD_EXPECT_NEAR(t, 10.0, a.step.now, 0.0);
	ui_window_step(fx->window.w, 10.5);
	DD_EXPECT_EQ_U64(t, 2, a.steps);
	DD_EXPECT_NEAR(t, 0.5, a.step.dt, 1e-9);
	DD_EXPECT_EQ_U64(t, 2, a.step.count);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, a.paints > before);

	v.canvas.wants = 0;
	ui_window_step(fx->window.w, 11.0);
	DD_EXPECT_EQ_U64(t, 2, a.steps);
	ui_test_end(fx);
}

/* ---- The snapshot and the agent ------------------------------------------------------------------------------- */

/* The parts the view describes, nested as their parents say, at their places in the window; the agent presses a part
   by its key at its middle, and the canvas by none at its own; it scrolls only a canvas that takes the wheel. */
static void canvas_snapshot_and_agent(dd_test* t)
{
	canvas_view v;
	canvas_app a;
	ui_test_fixture* fx = canvas_begin(t, &v, &a, (uint32_t)(UI_CANVAS_POINTER | UI_CANVAS_SNAPSHOT), true);
	const ui_snapshot* s;
	if (fx == NULL)
	{
		return;
	}
	a.describe = true;
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
		const ui_snapshot_node* node = ui_test_node_of(s, v.view.index, ID_CANVAS);
		if (DD_EXPECT(t, node != NULL && nodes.p != NULL))
		{
			const size_t at = (size_t)(node - nodes.p);
			DD_EXPECT_EQ_U64(t, UI_ROLE_CANVAS, node->role);
			DD_EXPECT(t, (node->actions & UI_CAN_PRESS) != 0);
			DD_EXPECT(t, (node->actions & UI_CAN_SCROLL) == 0);
			DD_EXPECT_EQ_U64(t, 3, node->children);
			if (DD_EXPECT(t, at + 3 < nodes.len))
			{
				const ui_snapshot_node* board = &nodes.p[at + 1];
				const ui_snapshot_node* piece = &nodes.p[at + 2];
				const ui_snapshot_node* score = &nodes.p[at + 3];
				DD_EXPECT_EQ_U64(t, 7, board->key);
				DD_EXPECT_EQ_U64(t, at, board->parent);
				DD_EXPECT_EQ_U64(t, 1, board->children);
				DD_EXPECT_STR(t, "Board", ui_snapshot_string(s, board->name));
				DD_EXPECT_EQ_I64(t, 10, board->x);
				DD_EXPECT_EQ_I64(t, CANVAS_TOP + 10, board->y);
				DD_EXPECT_EQ_I64(t, 100, board->width);
				DD_EXPECT_EQ_U64(t, UI_ROLE_GROUP, board->role);
				DD_EXPECT_EQ_U64(t, 8, piece->key);
				DD_EXPECT_EQ_U64(t, at + 1, piece->parent);
				DD_EXPECT_STR(t, "white", ui_snapshot_string(s, piece->text));
				DD_EXPECT_EQ_U64(t, 9, score->key);
				DD_EXPECT_EQ_U64(t, at, score->parent);
				DD_EXPECT_STR(t, "12", ui_snapshot_string(s, score->text));
			}
		}
		dd_block_free(&s->block, t->alloc);
	}

	a.pointers = 0;
	DD_EXPECT_OK(t, canvas_act(fx, &v, UI_DO_PRESS, 8, 0.0f, 0.0f));
	DD_EXPECT_EQ_U64(t, 2, a.pointers);
	DD_EXPECT_EQ_U64(t, UI_IN_POINTER_UP, a.pointer.kind);
	DD_EXPECT_EQ_U64(t, UI_VIA_TEST, a.pointer.via);
	DD_EXPECT_NEAR(t, 25.0, (double)a.pointer.at.x, 1e-3);
	DD_EXPECT_NEAR(t, 25.0, (double)a.pointer.at.y, 1e-3);
	DD_EXPECT_OK(t, canvas_act(fx, &v, UI_DO_PRESS, 0, 0.0f, 0.0f));
	DD_EXPECT_NEAR(t, 320.0, (double)a.pointer.at.x, 1e-3);
	DD_EXPECT_NEAR(t, 220.0, (double)a.pointer.at.y, 1e-3);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, canvas_act(fx, &v, UI_DO_PRESS, 99, 0.0f, 0.0f));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, canvas_act(fx, &v, UI_DO_SCROLL, 0, 0.0f, 30.0f));
	v.canvas.wants |= (uint32_t)UI_CANVAS_WHEEL;
	DD_EXPECT_OK(t, canvas_act(fx, &v, UI_DO_SCROLL, 9, 0.0f, 30.0f));
	DD_EXPECT_EQ_U64(t, UI_IN_WHEEL, a.pointer.kind);
	DD_EXPECT_NEAR(t, 30.0, (double)a.pointer.delta.y, 1e-3);
	DD_EXPECT_NEAR(t, 230.0, (double)a.pointer.at.x, 1e-3);
	DD_EXPECT_NEAR(t, 20.0, (double)a.pointer.at.y, 1e-3);

	/* A view that describes nothing leaves the canvas a node alone, and no part to press. */
	a.describe = false;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, canvas_act(fx, &v, UI_DO_PRESS, 8, 0.0f, 0.0f));
	s = ui_test_snapshot(&fx->window);
	if (s != NULL)
	{
		const ui_snapshot_node* node = ui_test_node_of(s, v.view.index, ID_CANVAS);
		if (DD_EXPECT(t, node != NULL))
		{
			DD_EXPECT_EQ_U64(t, 0, node->children);
			DD_EXPECT(t, (node->actions & UI_CAN_SCROLL) != 0);
		}
		dd_block_free(&s->block, t->alloc);
	}
	ui_test_end(fx);
}

static const dd_test_case canvas_cases[] = {
	{"fits_width", canvas_fits_width},
	{"paints", canvas_paints},
	{"part_damage", canvas_part_damage},
	{"decorative_hit_through", canvas_decorative_hit_through},
	{"texture_in_place", canvas_texture_in_place},
	{"pointer", canvas_pointer},
	{"keys_and_text", canvas_keys_and_text},
	{"leaves_keys_to_commands", canvas_leaves_keys_to_commands},
	{"step", canvas_step},
	{"snapshot_and_agent", canvas_snapshot_and_agent},
};

const dd_test_suite ui_pictures_canvas_suite = {"pictures_canvas", canvas_cases,
                                                sizeof canvas_cases / sizeof canvas_cases[0]};

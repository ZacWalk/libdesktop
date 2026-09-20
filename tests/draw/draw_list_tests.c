// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of the draw list and the texture table: what each command records and copies, the spans and
// their comparison, the nesting of clips and layers and its limits, recording into an arena that refuses, and the
// table's copies, borrows, replacements and generations.

#include "draw_tests.h"

#include <math.h>
#include <string.h>

static draw_color red(void)
{
	return draw_color_rgba8(255, 0, 0, 255);
}

static draw_color blue(void)
{
	return draw_color_rgba8(0, 0, 255, 255);
}

static bool same_rect(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool same_colour(draw_color a, draw_color b)
{
	return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static bool same_point(ld_pointf a, ld_pointf b)
{
	return a.x == b.x && a.y == b.y;
}

static draw_pointf_view points_of(const ld_pointf* p, size_t n)
{
	draw_pointf_view v;
	v.p = p;
	v.len = n;
	return v;
}

static draw_highlight_view highlights_of(const draw_text_highlight* p, size_t n)
{
	draw_highlight_view v;
	v.p = p;
	v.len = n;
	return v;
}

static draw_texture_ref texture_ref(uint32_t index, uint32_t generation)
{
	draw_texture_ref r;
	r.index = index;
	r.generation = generation;
	return r;
}

/* A text cache over the fixed test host, with one font. */
typedef struct test_text
{
	draw_text_host host;
	draw_text_cache* cache;
	draw_font font;
} test_text;

static bool test_text_make(dd_test* t, test_text* text)
{
	draw_text_cache_config config;
	draw_font_desc desc;
	memset(text, 0, sizeof *text);
	memset(&config, 0, sizeof config);
	memset(&desc, 0, sizeof desc);
	text->host = draw_test_host();
	config.fonts = 4;
	config.entries = 64;
	config.arena_bytes = 64 * 1024;
	config.scratch_glyphs = 256;
	config.scratch_lines = 16;
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 16.0f;
	desc.weight = 400;
	if (!DD_EXPECT_OK(t, draw_text_cache_create(&text->host, &config, t->alloc, &text->cache)))
	{
		return false;
	}
	return DD_EXPECT_OK(t, draw_font_make(text->cache, &desc, &text->font));
}

static void test_text_free(dd_test* t, test_text* text)
{
	draw_text_cache_destroy(text->cache, t->alloc);
	text->cache = NULL;
}

/* ---- Commands --------------------------------------------------------------------------------------------------- */

static void records_rect_and_shape_commands_with_their_payloads(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	const ld_rect box = {1, 2, 30, 40};
	const draw_color r = red();
	const draw_color b = draw_color_rgba8(0, 0, 255, 128);
	const ld_pointf pa = {0.0f, 0.0f};
	const ld_pointf pb = {4.0f, 0.0f};
	const ld_pointf pc = {0.0f, 4.0f};
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 7);
	draw_list_clear(&rec, box, r);
	draw_list_fill_rect(&rec, box, b);
	draw_list_fill_rounded_rect(&rec, box, 4, r);
	draw_list_fill_rect_gradient(&rec, box, r, b);
	draw_list_stroke_rect(&rec, box, 2, r);
	draw_list_fill_shadow(&rec, box, 3, 0.5f);
	draw_list_fill_ellipse(&rec, box, b);
	draw_list_ellipse(&rec, box, 1.5f, r);
	draw_list_fill_triangle(&rec, pa, pb, pc, b);
	draw_list_line(&rec, pa, pb, 2.0f, r);
	draw_list_stroke_rounded_rect(&rec, box, 6, 1.5f, b);
	DD_EXPECT_OK(t, draw_list_end(&rec));

	cmds = draw_list_commands(&list);
	if (!DD_EXPECT_EQ_U64(t, 11, cmds.len))
	{
		dd_arena_free(&arena);
		return;
	}
	for (size_t i = 0; i < cmds.len; ++i)
	{
		DD_EXPECT_EQ_U64(t, 7, cmds.p[i].owner);
	}
	DD_EXPECT_EQ_U64(t, DRAW_OP_CLEAR, cmds.p[0].op);
	DD_EXPECT(t, same_rect(box, cmds.p[0].p.rect.rect) && same_colour(r, cmds.p[0].p.rect.colour));
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_RECT, cmds.p[1].op);
	DD_EXPECT(t, same_colour(b, cmds.p[1].p.rect.colour));
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_ROUNDED_RECT, cmds.p[2].op);
	DD_EXPECT_EQ_I64(t, 4, cmds.p[2].p.rect.radius);
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_RECT_GRADIENT, cmds.p[3].op);
	DD_EXPECT(t, same_colour(r, cmds.p[3].p.gradient.centre) && same_colour(b, cmds.p[3].p.gradient.corner));
	/* A stroke is a border of its width inside the rect, in one colour. */
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_BORDER, cmds.p[4].op);
	DD_EXPECT(t, same_rect(draw_test_rect(3, 4, 28, 38), cmds.p[4].p.border.inside));
	DD_EXPECT(t, same_rect(box, cmds.p[4].p.border.outside));
	DD_EXPECT(t, same_colour(r, cmds.p[4].p.border.inner) && same_colour(r, cmds.p[4].p.border.outer));
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_SHADOW, cmds.p[5].op);
	DD_EXPECT_EQ_I64(t, 3, cmds.p[5].p.shadow.width);
	DD_EXPECT(t, cmds.p[5].p.shadow.alpha == 0.5f);
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_ELLIPSE, cmds.p[6].op);
	DD_EXPECT(t, same_rect(box, cmds.p[6].p.rect.rect));
	DD_EXPECT_EQ_U64(t, DRAW_OP_ELLIPSE, cmds.p[7].op);
	DD_EXPECT(t, same_rect(box, cmds.p[7].p.stroke.rect) && cmds.p[7].p.stroke.width == 1.5f);
	DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_TRIANGLE, cmds.p[8].op);
	DD_EXPECT(t, same_point(pc, cmds.p[8].p.triangle.c));
	DD_EXPECT_EQ_U64(t, DRAW_OP_LINE, cmds.p[9].op);
	DD_EXPECT(t, same_point(pb, cmds.p[9].p.line.b) && same_colour(r, cmds.p[9].p.line.colour));
	DD_EXPECT(t, cmds.p[9].p.line.width == 2.0f);
	DD_EXPECT_EQ_U64(t, DRAW_OP_STROKE_ROUNDED_RECT, cmds.p[10].op);
	DD_EXPECT(t, same_rect(box, cmds.p[10].p.rounded.rect) && same_colour(b, cmds.p[10].p.rounded.colour));
	DD_EXPECT_EQ_I64(t, 6, cmds.p[10].p.rounded.radius);
	DD_EXPECT(t, cmds.p[10].p.rounded.width == 1.5f);
	dd_arena_free(&arena);
}

/* A list that has never recorded may hold anything: beginning one reads none of it. */
static void begins_a_list_that_was_never_initialised(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	memset(&list, 0xa5, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_fill_rect(&rec, (ld_rect){0, 0, 4, 4}, red());
	DD_EXPECT_OK(t, draw_list_end(&rec));
	DD_EXPECT_EQ_U64(t, 1, draw_list_commands(&list).len);
	DD_EXPECT(t, !arena.failed);
	dd_arena_free(&arena);
}

static void records_text_polygon_and_image_commands_with_copies_of_their_side_arrays(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	test_text text;
	const draw_text_layout* layout = NULL;
	ld_pointf outline[4] = {{0.0f, 0.0f}, {4.0f, 0.0f}, {4.0f, 4.0f}, {0.0f, 4.0f}};
	const ld_pointf polyline[3] = {{0.0f, 0.0f}, {1.0f, 1.0f}, {2.0f, 0.0f}};
	draw_polygon_style style;
	draw_text_highlight highlights[2];
	draw_quad quad = {{0.0f, 0.0f}, {8.0f, 0.0f}, {8.0f, 8.0f}, {0.0f, 8.0f}};
	draw_transform transform;
	const draw_texture_ref texture = texture_ref(2, 1);
	const ld_rect whole = {0, 0, 0, 0};
	if (!test_text_make(t, &text))
	{
		return;
	}
	memset(&list, 0, sizeof list);
	memset(&style, 0, sizeof style);
	style.fill = draw_paint_solid(red());
	style.border = blue();
	style.border_width = 1.0f;
	highlights[0].offset = 0;
	highlights[0].length = 2;
	highlights[0].colour = blue();
	highlights[1].offset = 2;
	highlights[1].length = 3;
	highlights[1].colour = red();
	draw_transform_identity(&transform);
	transform.saturation = 0.5f;
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, draw_text_layout_build(text.cache, &arena, text.font, DRAW_TEXT_SINGLE_LINE,
	                                       dd_string_cstr("hello"), INT32_MAX, 0, &layout));

	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 9);
	draw_list_polyline(&rec, points_of(polyline, 3), 1.0f, red());
	draw_list_polygon(&rec, points_of(outline, 4), &style);
	draw_list_text(&rec, layout, draw_test_point(10, 20), red(), highlights_of(highlights, 2));
	draw_list_image(&rec, texture, draw_test_rect(0, 0, 8, 8), whole, 0, 1.0f, DRAW_SAMPLER_BILINEAR);
	draw_list_image_quad(&rec, texture, &quad, whole, 0.25f, DRAW_SAMPLER_POINT);
	draw_list_image_graded(&rec, texture, &quad, whole, 1.0f, DRAW_SAMPLER_BICUBIC, &transform);
	DD_EXPECT_OK(t, draw_list_end(&rec));

	/* The caller's memory changes after recording: the list keeps what it copied. */
	outline[0].x = 99.0f;
	style.border_width = 9.0f;
	highlights[0].length = 99;
	quad.a.x = 99.0f;
	transform.saturation = 9.0f;

	cmds = draw_list_commands(&list);
	if (DD_EXPECT_EQ_U64(t, 6, cmds.len))
	{
		const draw_pointf_view line_points = draw_list_points(&list, &cmds.p[0]);
		const draw_pointf_view shape_points = draw_list_points(&list, &cmds.p[1]);
		const draw_highlight_view kept = draw_list_highlights(&list, &cmds.p[2]);
		DD_EXPECT_EQ_U64(t, DRAW_OP_POLYLINE, cmds.p[0].op);
		DD_EXPECT_EQ_U64(t, 0, cmds.p[0].first);
		DD_EXPECT_EQ_U64(t, 3, cmds.p[0].count);
		DD_EXPECT(t, line_points.len == 3 && same_point(polyline[1], line_points.p[1]));
		DD_EXPECT_EQ_U64(t, DRAW_OP_POLYGON, cmds.p[1].op);
		DD_EXPECT_EQ_U64(t, 3, cmds.p[1].first);
		DD_EXPECT_EQ_U64(t, 4, cmds.p[1].count);
		DD_EXPECT_EQ_U64(t, 0, cmds.p[1].p.polygon.style);
		DD_EXPECT_EQ_U64(t, 1, list.polygons.len);
		DD_EXPECT(t, draw_list_polygon_style(&list, &cmds.p[1])->border_width == 1.0f);
		DD_EXPECT(t, shape_points.len == 4 && shape_points.p[0].x == 0.0f && list.points.p[3].x == 0.0f);
		DD_EXPECT_EQ_U64(t, DRAW_OP_TEXT, cmds.p[2].op);
		DD_EXPECT_EQ_U64(t, 0, cmds.p[2].first);
		DD_EXPECT_EQ_U64(t, 2, cmds.p[2].count);
		/* The layout is in the list's own table, under the recording's generation. */
		DD_EXPECT_EQ_U64(t, 0, cmds.p[2].p.text.layout.index);
		DD_EXPECT_EQ_U64(t, list.texts.generation, cmds.p[2].p.text.layout.generation);
		DD_EXPECT(t, draw_list_layout(&list, &cmds.p[2]) == layout);
		DD_EXPECT_EQ_I64(t, 10, cmds.p[2].p.text.origin.x);
		DD_EXPECT_EQ_I64(t, 20, cmds.p[2].p.text.origin.y);
		DD_EXPECT(t, kept.len == 2 && kept.p[0].length == 2 && same_colour(red(), kept.p[1].colour));
		DD_EXPECT_EQ_U64(t, DRAW_OP_IMAGE, cmds.p[3].op);
		DD_EXPECT_EQ_U64(t, DRAW_SAMPLER_BILINEAR, cmds.p[3].sampler);
		DD_EXPECT_EQ_U64(t, 2, cmds.p[3].p.image.texture.index);
		DD_EXPECT_EQ_U64(t, DRAW_OP_IMAGE_QUAD, cmds.p[4].op);
		DD_EXPECT_EQ_U64(t, 0, cmds.p[4].first);
		DD_EXPECT(t, cmds.p[4].p.quad.alpha == 0.25f);
		DD_EXPECT(t, draw_list_quad(&list, &cmds.p[4])->a.x == 0.0f);
		DD_EXPECT_EQ_U64(t, DRAW_OP_IMAGE_GRADED, cmds.p[5].op);
		DD_EXPECT_EQ_U64(t, 1, cmds.p[5].first);
		DD_EXPECT_EQ_U64(t, 0, cmds.p[5].p.quad.transform);
		DD_EXPECT(t, draw_list_transform(&list, &cmds.p[5])->saturation == 0.5f);
	}
	dd_arena_free(&arena);
	test_text_free(t, &text);
}

static void opens_one_span_per_owner_call_and_stamps_its_commands(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	draw_span_view spans;
	const ld_rect box = {0, 0, 10, 10};
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_fill_rect(&rec, box, red());
	draw_list_owner(&rec, 1);
	draw_list_fill_rect(&rec, box, red());
	draw_list_fill_rect(&rec, box, blue());
	draw_list_owner(&rec, 2);
	draw_list_owner(&rec, 1);
	draw_list_fill_rect(&rec, box, red());
	DD_EXPECT_OK(t, draw_list_end(&rec));
	cmds = draw_list_commands(&list);
	spans = draw_list_spans(&list);
	if (DD_EXPECT_EQ_U64(t, 4, cmds.len) && DD_EXPECT_EQ_U64(t, 3, spans.len))
	{
		DD_EXPECT_EQ_U64(t, 0, cmds.p[0].owner);
		DD_EXPECT_EQ_U64(t, 1, cmds.p[1].owner);
		DD_EXPECT_EQ_U64(t, 1, cmds.p[3].owner);
		DD_EXPECT(t, spans.p[0].owner == 1 && spans.p[0].first == 1 && spans.p[0].count == 2);
		/* An owner with no commands has an empty span. */
		DD_EXPECT(t, spans.p[1].owner == 2 && spans.p[1].first == 3 && spans.p[1].count == 0);
		DD_EXPECT(t, spans.p[2].owner == 1 && spans.p[2].first == 3 && spans.p[2].count == 1);
	}
	dd_arena_free(&arena);
}

static void end_reports_a_refused_append_and_begin_starts_again(dd_test* t)
{
	static uint8_t block[512];
	dd_arena small;
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	const ld_rect box = {0, 0, 1, 1};
	memset(&list, 0, sizeof list);
	dd_arena_init(&small, dd_slice_u8_make(block, sizeof block));
	rec = draw_list_begin(&list, &small);
	draw_list_owner(&rec, 1);
	for (int i = 0; i < 20; ++i)
	{
		draw_list_fill_rect(&rec, box, red());
	}
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, draw_list_end(&rec));
	DD_EXPECT(t, list.failed);

	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	for (int i = 0; i < 20; ++i)
	{
		draw_list_fill_rect(&rec, box, red());
	}
	DD_EXPECT_OK(t, draw_list_end(&rec));
	DD_EXPECT(t, !list.failed);
	DD_EXPECT_EQ_U64(t, 20, draw_list_commands(&list).len);
	dd_arena_free(&arena);
}

/* An array that is the arena's newest piece grows in place: a recording of one array leaves its final room used, not
   the room of every size it passed through on the way. */
static void an_array_at_the_arenas_end_grows_in_place(dd_test* t)
{
	static uint8_t block[256 * 1024];
	dd_arena arena;
	draw_list list;
	size_t room = 16; // the fewest entries an array grows to
	memset(&list, 0, sizeof list);
	dd_arena_init(&arena, dd_slice_u8_make(block, sizeof block));
	draw_recorder rec = draw_list_begin(&list, &arena);
	for (int i = 0; i < 600; ++i)
	{
		draw_list_fill_rect(&rec, draw_test_rect(0, 0, i, i), red());
	}
	DD_EXPECT_OK(t, draw_list_end(&rec));
	while (room < 600)
	{
		room *= 2;
	}
	DD_EXPECT(t, arena.used <= room * sizeof(draw_cmd) + 256);
	DD_EXPECT_EQ_U64(t, 600, draw_list_commands(&list).len);
}

/* A recording into a growable arena: each chunk refused fails the list, and freeing the arena leaves nothing. */
static dd_status record_a_frame(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static const ld_pointf zigzag[6] = {{0, 0}, {4, 8}, {8, 0}, {12, 8}, {16, 0}, {20, 8}};
	const draw_text_layout* layout = (const draw_text_layout*)ctx;
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_polygon_style style;
	draw_quad quad = {{0.0f, 0.0f}, {8.0f, 0.0f}, {8.0f, 8.0f}, {0.0f, 8.0f}};
	draw_text_highlight highlight;
	draw_panorama_params camera;
	dd_status s;
	(void)t;
	memset(&list, 0, sizeof list);
	memset(&camera, 0, sizeof camera);
	camera.tan_half_fov = 0.5f;
	camera.aspect = 2.0f;
	memset(&style, 0, sizeof style);
	style.fill = draw_paint_solid(red());
	highlight.offset = 0;
	highlight.length = 1;
	highlight.colour = blue();
	dd_arena_init_growable(&arena, alloc, 256);
	rec = draw_list_begin(&list, &arena);
	for (uint64_t owner = 1; owner <= 40; ++owner)
	{
		draw_list_owner(&rec, owner);
		draw_list_clip_push(&rec, draw_test_rect(0, 0, 100, 100));
		draw_list_fill_rect(&rec, draw_test_rect(0, 0, 10, 10), red());
		draw_list_polyline(&rec, points_of(zigzag, 6), 1.0f, blue());
		draw_list_polygon(&rec, points_of(zigzag, 6), &style);
		draw_list_image_quad(&rec, texture_ref(1, 1), &quad, draw_test_rect(0, 0, 0, 0), 1.0f, DRAW_SAMPLER_POINT);
		draw_list_text(&rec, layout, draw_test_point(0, 0), red(), highlights_of(&highlight, 1));
		draw_list_panorama(&rec, texture_ref(1, 1), draw_test_rect(0, 0, 64, 32), &camera, 1.0f);
		draw_list_clip_pop(&rec);
	}
	s = draw_list_end(&rec);
	dd_arena_free(&arena);
	return s;
}

static void recording_fails_cleanly_when_the_arena_is_refused(dd_test* t)
{
	static draw_text_layout layout;
	memset(&layout, 0, sizeof layout);
	dd_test_refuse_each(t, record_a_frame, &layout);
}

/* ---- Clips and layers ------------------------------------------------------------------------------------------- */

static void clip_push_count_is_the_index_of_its_pop_and_clips_nest(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	const ld_rect outer = {0, 0, 100, 100};
	const ld_rect inner = {10, 10, 50, 50};
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	draw_list_clip_push(&rec, outer);
	draw_list_fill_rect(&rec, outer, red());
	draw_list_clip_push(&rec, inner);
	draw_list_fill_rect(&rec, inner, blue());
	draw_list_clip_pop(&rec);
	draw_list_fill_rect(&rec, outer, blue());
	draw_list_clip_pop(&rec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	cmds = draw_list_commands(&list);
	if (DD_EXPECT_EQ_U64(t, 7, cmds.len))
	{
		DD_EXPECT_EQ_U64(t, DRAW_OP_CLIP_PUSH, cmds.p[0].op);
		DD_EXPECT(t, same_rect(outer, cmds.p[0].p.clip.rect));
		DD_EXPECT_EQ_U64(t, 6, cmds.p[0].count);
		DD_EXPECT_EQ_U64(t, DRAW_OP_CLIP_PUSH, cmds.p[2].op);
		DD_EXPECT(t, same_rect(inner, cmds.p[2].p.clip.rect));
		DD_EXPECT_EQ_U64(t, 4, cmds.p[2].count);
		DD_EXPECT_EQ_U64(t, DRAW_OP_CLIP_POP, cmds.p[4].op);
		DD_EXPECT_EQ_U64(t, DRAW_OP_CLIP_POP, cmds.p[6].op);
	}
	dd_arena_free(&arena);
}

static void refuses_clips_nested_past_their_depth_and_fails_the_list(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	const ld_rect box = {0, 0, 10, 10};
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	for (int i = 0; i < DRAW_CLIP_DEPTH; ++i)
	{
		draw_list_clip_push(&rec, box);
	}
	for (int i = 0; i < DRAW_CLIP_DEPTH; ++i)
	{
		draw_list_clip_pop(&rec);
	}
	DD_EXPECT_OK(t, draw_list_end(&rec));
	DD_EXPECT_EQ_U64(t, 2 * DRAW_CLIP_DEPTH, draw_list_commands(&list).len);
	DD_EXPECT_EQ_U64(t, 2 * DRAW_CLIP_DEPTH - 1, draw_list_commands(&list).p[0].count);

	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	for (int i = 0; i <= DRAW_CLIP_DEPTH; ++i)
	{
		draw_list_clip_push(&rec, box);
	}
	for (int i = 0; i <= DRAW_CLIP_DEPTH; ++i)
	{
		draw_list_clip_pop(&rec);
	}
	DD_EXPECT_STATUS(t, DD_LIMIT, draw_list_end(&rec));
	/* The refused clip and its pop are not kept. */
	DD_EXPECT_EQ_U64(t, 2 * DRAW_CLIP_DEPTH, draw_list_commands(&list).len);
	dd_arena_free(&arena);
}

static void layers_record_their_pop_and_nest_to_their_depth(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	draw_layer_transform moved = draw_layer_identity();
	memset(&list, 0, sizeof list);
	moved.scale_x = 2.0f;
	moved.offset_y = 5.0f;
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	draw_list_layer_push(&rec, 0.5f, moved, DRAW_SAMPLER_BILINEAR);
	draw_list_clip_push(&rec, draw_test_rect(0, 0, 10, 10));
	draw_list_fill_rect(&rec, draw_test_rect(0, 0, 10, 10), red());
	draw_list_clip_pop(&rec);
	draw_list_layer_pop(&rec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	cmds = draw_list_commands(&list);
	if (DD_EXPECT_EQ_U64(t, 5, cmds.len))
	{
		DD_EXPECT_EQ_U64(t, DRAW_OP_LAYER_PUSH, cmds.p[0].op);
		DD_EXPECT_EQ_U64(t, 4, cmds.p[0].count);
		DD_EXPECT_EQ_U64(t, DRAW_SAMPLER_BILINEAR, cmds.p[0].sampler);
		DD_EXPECT(t, cmds.p[0].p.layer.opacity == 0.5f && cmds.p[0].p.layer.transform.scale_x == 2.0f &&
		                 cmds.p[0].p.layer.transform.offset_y == 5.0f);
		DD_EXPECT_EQ_U64(t, DRAW_OP_LAYER_POP, cmds.p[4].op);
	}

	/* Opacity is held to zero to one, a NaN zero. */
	rec = draw_list_begin(&list, &arena);
	draw_list_layer_push(&rec, 2.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_layer_push(&rec, NAN, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_layer_pop(&rec);
	draw_list_layer_pop(&rec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	cmds = draw_list_commands(&list);
	if (DD_EXPECT_EQ_U64(t, 4, cmds.len))
	{
		DD_EXPECT(t, cmds.p[0].p.layer.opacity == 1.0f && cmds.p[1].p.layer.opacity == 0.0f);
	}

	/* Past the depth, the list fails, and the refused layer and its pop are not kept. */
	rec = draw_list_begin(&list, &arena);
	for (int i = 0; i <= DRAW_LAYER_DEPTH; ++i)
	{
		draw_list_layer_push(&rec, 1.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	}
	for (int i = 0; i <= DRAW_LAYER_DEPTH; ++i)
	{
		draw_list_layer_pop(&rec);
	}
	DD_EXPECT_STATUS(t, DD_LIMIT, draw_list_end(&rec));
	DD_EXPECT_EQ_U64(t, 2 * DRAW_LAYER_DEPTH, draw_list_commands(&list).len);
	dd_arena_free(&arena);
}

static void begin_clears_the_list_and_stales_its_text_refs(dd_test* t)
{
	static draw_text_layout layout;
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_text_layout_ref ref;
	uint32_t generation;
	memset(&list, 0, sizeof list);
	memset(&layout, 0, sizeof layout);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_text(&rec, &layout, draw_test_point(0, 0), red(), highlights_of(NULL, 0));
	DD_EXPECT_OK(t, draw_list_end(&rec));
	ref = draw_list_commands(&list).p[0].p.text.layout;
	DD_EXPECT(t, draw_text_layouts_get(&list.texts, ref) == &layout);
	generation = list.texts.generation;

	rec = draw_list_begin(&list, &arena);
	DD_EXPECT(t, list.texts.generation > generation);
	DD_EXPECT(t, draw_text_layouts_get(&list.texts, ref) == NULL);
	DD_EXPECT_EQ_U64(t, 0, list.texts.count);
	DD_EXPECT_EQ_U64(t, 0, draw_list_commands(&list).len);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	dd_arena_free(&arena);
}

/* ---- Span comparison -------------------------------------------------------------------------------------------- */

typedef enum run_kind
{
	RUN_FILLS = 0,
	RUN_ONE_FILL = 1,
	RUN_CLEAR_THEN_FILL = 2,
	RUN_POLYLINE = 3,
	RUN_POLYGON = 4,
	RUN_QUAD = 5,
	RUN_GRADED = 6,
	RUN_PANORAMA = 7,
	RUN_TEXT = 8,
	RUN_CLIP = 9,
	RUN_CLIP_NEARER = 10,
	RUN_STROKE_ROUNDED = 11
} run_kind;

/* What one recorded run varies by. */
typedef struct run_spec
{
	run_kind kind;
	float value;
	bool flag;
	draw_color colour;
	const char* words;
	test_text* text;
} run_spec;

/* One owner's run, recorded into a list of its own. */
typedef struct recorded_run
{
	draw_list list;
	draw_span span;
} recorded_run;

static void emit_run(dd_test* t, draw_recorder* rec, dd_arena* arena, const run_spec* spec)
{
	const ld_rect box = {0, 0, 10, 10};
	switch (spec->kind)
	{
	case RUN_FILLS:
		draw_list_fill_rect(rec, box, red());
		draw_list_fill_rect(rec, box, blue());
		break;
	case RUN_ONE_FILL: draw_list_fill_rect(rec, box, red()); break;
	case RUN_CLEAR_THEN_FILL:
		draw_list_clear(rec, box, red());
		draw_list_fill_rect(rec, box, blue());
		break;
	case RUN_POLYLINE:
	{
		const ld_pointf points[3] = {{0.0f, 0.0f}, {spec->value, 1.0f}, {2.0f, 0.0f}};
		draw_list_polyline(rec, points_of(points, 3), 1.0f, red());
		break;
	}
	case RUN_POLYGON:
	{
		const ld_pointf points[3] = {{0.0f, 0.0f}, {4.0f, 0.0f}, {4.0f, 4.0f}};
		draw_polygon_style style;
		memset(&style, 0, sizeof style);
		style.fill = draw_paint_solid(spec->colour);
		style.border = red();
		style.border_width = 1.0f;
		draw_list_polygon(rec, points_of(points, 3), &style);
		break;
	}
	case RUN_QUAD:
	{
		const draw_quad quad = {{spec->value, 0.0f}, {8.0f, 0.0f}, {8.0f, 8.0f}, {0.0f, 8.0f}};
		draw_list_image_quad(rec, texture_ref(1, 1), &quad, draw_test_rect(0, 0, 0, 0), 1.0f, DRAW_SAMPLER_POINT);
		break;
	}
	case RUN_GRADED:
	{
		static draw_transform transform;
		const draw_quad quad = {{0.0f, 0.0f}, {8.0f, 0.0f}, {8.0f, 8.0f}, {0.0f, 8.0f}};
		draw_transform_identity(&transform);
		transform.saturation = spec->value;
		draw_list_image_graded(rec, texture_ref(1, 1), &quad, draw_test_rect(0, 0, 0, 0), 1.0f, DRAW_SAMPLER_POINT,
		                       &transform);
		break;
	}
	case RUN_PANORAMA:
	{
		draw_panorama_params camera;
		memset(&camera, 0, sizeof camera);
		camera.yaw = spec->value;
		camera.tan_half_fov = 0.5f;
		camera.aspect = 2.0f;
		camera.u_scale = 1.0f;
		camera.v_scale = 1.0f;
		camera.wraps = spec->flag;
		draw_list_panorama(rec, texture_ref(1, 1), draw_test_rect(0, 0, 64, 32), &camera, 1.0f);
		break;
	}
	case RUN_TEXT:
	{
		const draw_text_layout* layout = NULL;
		draw_text_highlight hl;
		hl.offset = 0;
		hl.length = 2;
		hl.colour = spec->colour;
		DD_EXPECT_OK(t, draw_text_layout_build(spec->text->cache, arena, spec->text->font, DRAW_TEXT_SINGLE_LINE,
		                                       dd_string_cstr(spec->words), INT32_MAX, 0, &layout));
		if (layout != NULL)
		{
			draw_list_text(rec, layout, draw_test_point(0, 0), red(), highlights_of(&hl, 1));
		}
		break;
	}
	case RUN_CLIP:
		draw_list_clip_push(rec, box);
		draw_list_fill_rect(rec, box, red());
		draw_list_clip_pop(rec);
		break;
	case RUN_CLIP_NEARER:
		draw_list_clip_push(rec, box);
		draw_list_clip_pop(rec);
		draw_list_fill_rect(rec, box, red());
		break;
	case RUN_STROKE_ROUNDED: draw_list_stroke_rounded_rect(rec, box, 3, spec->value, red()); break;
	}
}

static recorded_run record_run(dd_test* t, dd_arena* arena, uint64_t owner, run_spec spec)
{
	recorded_run run;
	draw_recorder rec;
	draw_span_view spans;
	memset(&run, 0, sizeof run);
	rec = draw_list_begin(&run.list, arena);
	draw_list_owner(&rec, owner);
	emit_run(t, &rec, arena, &spec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	spans = draw_list_spans(&run.list);
	if (DD_EXPECT_EQ_U64(t, 1, spans.len))
	{
		run.span = spans.p[0];
	}
	return run;
}

static run_spec spec_of(run_kind kind, float value)
{
	run_spec s;
	memset(&s, 0, sizeof s);
	s.kind = kind;
	s.value = value;
	s.colour = red();
	return s;
}

static bool same_run(const recorded_run* a, const recorded_run* b)
{
	return draw_list_span_equal(&a->list, a->span, &b->list, b->span);
}

static void span_equal_ignores_owners_and_compares_counts_and_operations(dd_test* t)
{
	dd_arena arena;
	recorded_run first;
	recorded_run other_owner;
	recorded_run shorter;
	recorded_run other_op;
	dd_arena_init_growable(&arena, t->alloc, 0);
	first = record_run(t, &arena, 1, spec_of(RUN_FILLS, 0.0f));
	other_owner = record_run(t, &arena, 2, spec_of(RUN_FILLS, 0.0f));
	shorter = record_run(t, &arena, 3, spec_of(RUN_ONE_FILL, 0.0f));
	other_op = record_run(t, &arena, 4, spec_of(RUN_CLEAR_THEN_FILL, 0.0f));
	DD_EXPECT(t, same_run(&first, &other_owner));
	DD_EXPECT(t, !same_run(&first, &shorter));
	DD_EXPECT(t, !same_run(&first, &other_op));
	dd_arena_free(&arena);
}

static void span_equal_compares_side_arrays_and_styles_by_value(dd_test* t)
{
	dd_arena arena;
	run_spec blue_polygon = spec_of(RUN_POLYGON, 0.0f);
	recorded_run a;
	recorded_run b;
	blue_polygon.colour = blue();
	dd_arena_init_growable(&arena, t->alloc, 0);
	a = record_run(t, &arena, 1, spec_of(RUN_POLYLINE, 1.0f));
	b = record_run(t, &arena, 1, spec_of(RUN_POLYLINE, 1.0f));
	DD_EXPECT(t, same_run(&a, &b));
	b = record_run(t, &arena, 1, spec_of(RUN_POLYLINE, 1.5f));
	DD_EXPECT(t, !same_run(&a, &b));
	a = record_run(t, &arena, 1, spec_of(RUN_POLYGON, 0.0f));
	b = record_run(t, &arena, 1, spec_of(RUN_POLYGON, 0.0f));
	DD_EXPECT(t, same_run(&a, &b));
	b = record_run(t, &arena, 1, blue_polygon);
	DD_EXPECT(t, !same_run(&a, &b));
	a = record_run(t, &arena, 1, spec_of(RUN_QUAD, 0.0f));
	b = record_run(t, &arena, 1, spec_of(RUN_QUAD, 0.0f));
	DD_EXPECT(t, same_run(&a, &b));
	b = record_run(t, &arena, 1, spec_of(RUN_QUAD, 1.0f));
	DD_EXPECT(t, !same_run(&a, &b));
	a = record_run(t, &arena, 1, spec_of(RUN_GRADED, 1.0f));
	b = record_run(t, &arena, 1, spec_of(RUN_GRADED, 1.0f));
	DD_EXPECT(t, same_run(&a, &b));
	b = record_run(t, &arena, 1, spec_of(RUN_GRADED, 0.5f));
	DD_EXPECT(t, !same_run(&a, &b));
	a = record_run(t, &arena, 1, spec_of(RUN_STROKE_ROUNDED, 1.0f));
	b = record_run(t, &arena, 1, spec_of(RUN_STROKE_ROUNDED, 1.0f));
	DD_EXPECT(t, same_run(&a, &b));
	b = record_run(t, &arena, 1, spec_of(RUN_STROKE_ROUNDED, 2.0f));
	DD_EXPECT(t, !same_run(&a, &b));
	dd_arena_free(&arena);
}

static void records_flat_rects_and_raised_bars(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_cmd_view cmds;
	const draw_color plain = draw_color_rgba8(200, 100, 50, 255);
	const draw_color faint = draw_color_rgba8(200, 100, 50, 128);
	draw_coloured_rect bars[2];
	draw_coloured_rect_view view;
	bars[0].rect = draw_test_rect(0, 0, 10, 20);
	bars[0].colour = plain;
	bars[1].rect = draw_test_rect(12, 5, 20, 6);
	bars[1].colour = faint;
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 9);
	view.p = bars;
	view.len = 2;
	draw_list_bars(&rec, view);
	view.len = 1;
	draw_list_fill_rects(&rec, view);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	/* Only the tall bar is two rows or more, so only it casts a shadow; the shadows come before the bars. */
	cmds = draw_list_commands(&list);
	if (DD_EXPECT_EQ_U64(t, 4, cmds.len))
	{
		DD_EXPECT_EQ_U64(t, DRAW_OP_BAR_SHADOW, cmds.p[0].op);
		DD_EXPECT(t, same_rect(bars[0].rect, cmds.p[0].p.rect.rect) && same_colour(plain, cmds.p[0].p.rect.colour));
		DD_EXPECT_EQ_U64(t, DRAW_OP_BAR_FACE, cmds.p[1].op);
		DD_EXPECT(t, same_rect(bars[0].rect, cmds.p[1].p.rect.rect) && same_colour(plain, cmds.p[1].p.rect.colour));
		DD_EXPECT_EQ_U64(t, DRAW_OP_BAR_FACE, cmds.p[2].op);
		DD_EXPECT(t, same_colour(faint, cmds.p[2].p.rect.colour));
		DD_EXPECT_EQ_U64(t, DRAW_OP_FILL_RECT, cmds.p[3].op);
		DD_EXPECT(t, same_colour(plain, cmds.p[3].p.rect.colour));
	}
	dd_arena_free(&arena);
}

static void panorama_compares_its_camera_by_value(dd_test* t)
{
	dd_arena arena;
	run_spec spec = spec_of(RUN_PANORAMA, 0.25f);
	recorded_run turned;
	recorded_run other;
	dd_arena_init_growable(&arena, t->alloc, 0);
	spec.flag = true;
	turned = record_run(t, &arena, 1, spec);
	if (DD_EXPECT_EQ_U64(t, 1, turned.list.commands.len))
	{
		DD_EXPECT_EQ_U64(t, DRAW_OP_PANORAMA, turned.list.commands.p[0].op);
		DD_EXPECT(t, draw_list_panorama_params(&turned.list, &turned.list.commands.p[0])->yaw == 0.25f);
	}
	other = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, same_run(&turned, &other));
	spec.value = 0.5f;
	other = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, !same_run(&turned, &other));
	spec.value = 0.25f;
	spec.flag = false;
	other = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, !same_run(&turned, &other));
	dd_arena_free(&arena);
}

/* Each panorama's camera is copied to the list's panoramas, apart from its command, and found again from it. */
static void panorama_keeps_its_camera_in_a_side_array(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	draw_panorama_params camera;
	draw_cmd_view cmds;
	memset(&list, 0, sizeof list);
	memset(&camera, 0, sizeof camera);
	camera.tan_half_fov = 0.5f;
	camera.aspect = 2.0f;
	dd_arena_init_growable(&arena, t->alloc, 0);
	rec = draw_list_begin(&list, &arena);
	draw_list_owner(&rec, 1);
	for (int i = 0; i < 3; ++i)
	{
		camera.yaw = (float)i;
		camera.wraps = i == 1;
		draw_list_panorama(&rec, texture_ref(1, 1), draw_test_rect(0, 0, 64, 32), &camera, 1.0f);
		draw_list_fill_rect(&rec, draw_test_rect(0, 0, 4, 4), red());
	}
	camera.yaw = 9.0f; // the list holds a copy
	DD_EXPECT_OK(t, draw_list_end(&rec));
	cmds = draw_list_commands(&list);
	DD_EXPECT_EQ_U64(t, 3, list.panoramas.len);
	if (DD_EXPECT_EQ_U64(t, 6, cmds.len))
	{
		for (size_t i = 0; i < 3; ++i)
		{
			const draw_panorama_params* kept = draw_list_panorama_params(&list, &cmds.p[i * 2]);
			DD_EXPECT(t, kept->yaw == (float)i);
			DD_EXPECT(t, kept->wraps == (i == 1));
			DD_EXPECT(t, kept->aspect == 2.0f);
		}
	}
	dd_arena_free(&arena);
}

static void span_equal_compares_texts_by_their_content(dd_test* t)
{
	dd_arena arena;
	test_text text;
	run_spec spec = spec_of(RUN_TEXT, 0.0f);
	recorded_run a;
	recorded_run b;
	if (!test_text_make(t, &text))
	{
		return;
	}
	dd_arena_init_growable(&arena, t->alloc, 0);
	spec.text = &text;
	spec.words = "hello";
	a = record_run(t, &arena, 1, spec);
	b = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, same_run(&a, &b));
	spec.words = "world";
	b = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, !same_run(&a, &b));
	spec.words = "hello";
	spec.colour = blue();
	b = record_run(t, &arena, 1, spec);
	DD_EXPECT(t, !same_run(&a, &b));
	dd_arena_free(&arena);
	test_text_free(t, &text);
}

static void span_equal_compares_a_clip_by_the_distance_to_its_pop(dd_test* t)
{
	dd_arena arena;
	draw_list shifted;
	draw_recorder rec;
	draw_span_view spans;
	recorded_run plain;
	recorded_run nearer;
	const ld_rect box = {0, 0, 10, 10};
	memset(&shifted, 0, sizeof shifted);
	dd_arena_init_growable(&arena, t->alloc, 0);
	plain = record_run(t, &arena, 1, spec_of(RUN_CLIP, 0.0f));
	/* The same run after another owner's commands, so its push sits at a later index. */
	rec = draw_list_begin(&shifted, &arena);
	draw_list_owner(&rec, 2);
	draw_list_fill_rect(&rec, box, red());
	draw_list_fill_rect(&rec, box, red());
	draw_list_owner(&rec, 1);
	draw_list_clip_push(&rec, box);
	draw_list_fill_rect(&rec, box, red());
	draw_list_clip_pop(&rec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
	spans = draw_list_spans(&shifted);
	if (DD_EXPECT_EQ_U64(t, 2, spans.len))
	{
		DD_EXPECT(t, draw_list_span_equal(&plain.list, plain.span, &shifted, spans.p[1]));
	}
	nearer = record_run(t, &arena, 1, spec_of(RUN_CLIP_NEARER, 0.0f));
	DD_EXPECT(t, !same_run(&plain, &nearer));
	dd_arena_free(&arena);
}

/* A box pushes its clip in one owner's span and pops it in the next, as ui's boxes do. */
static void record_split_clip(dd_test* t, dd_arena* arena, draw_list* list, ld_rect clip)
{
	draw_recorder rec;
	memset(list, 0, sizeof *list);
	rec = draw_list_begin(list, arena);
	draw_list_owner(&rec, 1);
	draw_list_clip_push(&rec, clip);
	draw_list_owner(&rec, 2);
	draw_list_fill_rect(&rec, clip, red());
	draw_list_clip_pop(&rec);
	DD_EXPECT_OK(t, draw_list_end(&rec));
}

static void span_equal_compares_a_clip_whose_pop_lies_outside_its_span_by_its_rect(dd_test* t)
{
	dd_arena arena;
	draw_list list;
	draw_list same;
	draw_list other;
	dd_arena_init_growable(&arena, t->alloc, 0);
	record_split_clip(t, &arena, &list, draw_test_rect(0, 0, 10, 10));
	record_split_clip(t, &arena, &same, draw_test_rect(0, 0, 10, 10));
	record_split_clip(t, &arena, &other, draw_test_rect(0, 0, 11, 10));
	if (DD_EXPECT_EQ_U64(t, 2, draw_list_spans(&list).len))
	{
		DD_EXPECT(t, draw_list_span_equal(&list, draw_list_spans(&list).p[0], &same, draw_list_spans(&same).p[0]));
		DD_EXPECT(t, !draw_list_span_equal(&list, draw_list_spans(&list).p[0], &other, draw_list_spans(&other).p[0]));
	}
	dd_arena_free(&arena);
}

/* ---- The texture table ------------------------------------------------------------------------------------------ */

static dd_image_view bgra_view(const uint8_t* pixels, ptrdiff_t stride, int32_t width, int32_t height)
{
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = stride;
	view.width = width;
	view.height = height;
	view.format = DD_PIXEL_BGRA8;
	return view;
}

static draw_textures* make_textures(dd_test* t, uint32_t slots, bool copies)
{
	draw_textures_config config;
	draw_textures* textures = NULL;
	config.slots = slots;
	config.alloc = copies ? t->alloc : NULL;
	if (!DD_EXPECT_OK(t, draw_textures_create(&config, t->alloc, &textures)))
	{
		return NULL;
	}
	return textures;
}

static void textures_copy_the_pixels_they_are_given(dd_test* t)
{
	uint8_t pixels[2 * 12];
	draw_textures* textures = make_textures(t, 4, true);
	draw_texture_ref ref;
	const dd_image_view* copy;
	bool same = true;
	if (textures == NULL)
	{
		return;
	}
	/* Two rows of two BGRA8 pixels, each row followed by four bytes of padding. */
	memset(pixels, 0xee, sizeof pixels);
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 8; ++x)
		{
			pixels[y * 12 + x] = (uint8_t)(y * 16 + x + 1);
		}
	}
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 12, 2, 2), &ref));
	memset(pixels, 0, sizeof pixels);
	copy = draw_textures_get(textures, ref);
	if (DD_EXPECT(t, copy != NULL))
	{
		DD_EXPECT(t, copy->pixels != pixels);
		DD_EXPECT(t, copy->width == 2 && copy->height == 2 && copy->format == DD_PIXEL_BGRA8);
		DD_EXPECT_EQ_I64(t, 8, copy->stride);
		for (int32_t y = 0; y < 2; ++y)
		{
			for (int32_t x = 0; x < 8; ++x)
			{
				same = same && copy->pixels[y * 8 + x] == (uint8_t)(y * 16 + x + 1);
			}
		}
		DD_EXPECT(t, same);
	}
	DD_EXPECT_EQ_U64(t, 1, draw_textures_count(textures));
	draw_textures_destroy(textures, t->alloc);
}

static void removal_stales_a_ref_and_reuses_the_slot_under_a_newer_generation(dd_test* t)
{
	const uint8_t pixels[4] = {1, 1, 1, 1};
	draw_textures* textures = make_textures(t, 4, true);
	draw_texture_ref first;
	draw_texture_ref second;
	if (textures == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 4, 1, 1), &first));
	draw_textures_remove(textures, first);
	DD_EXPECT(t, draw_textures_get(textures, first) == NULL);
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 4, 1, 1), &second));
	DD_EXPECT_EQ_U64(t, first.index, second.index);
	DD_EXPECT(t, second.generation > first.generation);
	DD_EXPECT(t, draw_textures_get(textures, second) != NULL && draw_textures_get(textures, first) == NULL);
	/* Removing through a stale ref leaves the texture. */
	draw_textures_remove(textures, first);
	DD_EXPECT(t, draw_textures_get(textures, second) != NULL);
	/* A zeroed ref names nothing. */
	DD_EXPECT(t, draw_textures_get(textures, texture_ref(0, 0)) == NULL);
	draw_textures_destroy(textures, t->alloc);
}

static void clear_stales_every_ref_and_gives_the_copies_back(dd_test* t)
{
	const uint8_t pixels[4] = {1, 1, 1, 1};
	draw_textures* textures = make_textures(t, 4, true);
	draw_texture_ref a;
	draw_texture_ref b;
	draw_texture_ref c;
	uint64_t live;
	if (textures == NULL)
	{
		return;
	}
	live = t->tally.live_count;
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 4, 1, 1), &a));
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 4, 1, 1), &b));
	DD_EXPECT_EQ_U64(t, live + 2, t->tally.live_count);
	draw_textures_clear(textures);
	DD_EXPECT(t, draw_textures_get(textures, a) == NULL && draw_textures_get(textures, b) == NULL);
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	DD_EXPECT_EQ_U64(t, 0, draw_textures_count(textures));
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(pixels, 4, 1, 1), &c));
	DD_EXPECT(t, c.generation > a.generation && draw_textures_get(textures, c) != NULL);
	draw_textures_destroy(textures, t->alloc);
}

static void textures_copy_both_planes_of_an_nv12_picture(dd_test* t)
{
	uint8_t luma[3 * 8];
	uint8_t chroma[2 * 10];
	draw_textures* textures = make_textures(t, 4, true);
	dd_image_view view;
	draw_texture_ref ref;
	const dd_image_view* copy;
	bool luma_same = true;
	bool chroma_same = true;
	if (textures == NULL)
	{
		return;
	}
	/* Five by three: luma rows of eight bytes with five samples, and chroma rows of ten bytes with three pairs. */
	memset(luma, 0xee, sizeof luma);
	memset(chroma, 0xee, sizeof chroma);
	for (int32_t y = 0; y < 3; ++y)
	{
		for (int32_t x = 0; x < 5; ++x)
		{
			luma[y * 8 + x] = (uint8_t)(y * 10 + x + 1);
		}
	}
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 6; ++x)
		{
			chroma[y * 10 + x] = (uint8_t)(100 + y * 10 + x);
		}
	}
	memset(&view, 0, sizeof view);
	view.pixels = luma;
	view.stride = 8;
	view.width = 5;
	view.height = 3;
	view.format = DD_PIXEL_NV12;
	view.chroma = chroma;
	view.chroma_stride = 10;
	view.matrix = DD_YUV_BT709;
	view.limited_range = true;
	DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	memset(luma, 0, sizeof luma);
	memset(chroma, 0, sizeof chroma);
	copy = draw_textures_get(textures, ref);
	if (DD_EXPECT(t, copy != NULL))
	{
		DD_EXPECT(t, copy->format == DD_PIXEL_NV12 && copy->width == 5 && copy->height == 3);
		DD_EXPECT_EQ_I64(t, 5, copy->stride);
		DD_EXPECT(t, copy->chroma != NULL && copy->chroma != chroma);
		DD_EXPECT_EQ_I64(t, 6, copy->chroma_stride);
		/* The view's matrix and range are kept. */
		DD_EXPECT(t, copy->matrix == DD_YUV_BT709 && copy->limited_range);
		for (int32_t y = 0; y < 3; ++y)
		{
			for (int32_t x = 0; x < 5; ++x)
			{
				luma_same = luma_same && copy->pixels[y * 5 + x] == (uint8_t)(y * 10 + x + 1);
			}
		}
		for (int32_t y = 0; y < 2; ++y)
		{
			for (int32_t x = 0; x < 6; ++x)
			{
				chroma_same = chroma_same && copy->chroma[y * 6 + x] == (uint8_t)(100 + y * 10 + x);
			}
		}
		DD_EXPECT(t, luma_same && chroma_same);
	}
	draw_textures_destroy(textures, t->alloc);
}

/* A chroma plane the view does not name follows its luma at the same stride, as dd.h says. */
static void textures_find_a_chroma_plane_after_the_luma(dd_test* t)
{
	uint8_t frame[4 * 4 + 2 * 4];
	draw_textures* textures = make_textures(t, 4, true);
	dd_image_view view;
	draw_texture_ref ref;
	const dd_image_view* copy;
	if (textures == NULL)
	{
		return;
	}
	for (size_t i = 0; i < sizeof frame; ++i)
	{
		frame[i] = (uint8_t)i;
	}
	memset(&view, 0, sizeof view);
	view.pixels = frame;
	view.stride = 4;
	view.width = 4;
	view.height = 4;
	view.format = DD_PIXEL_NV12;
	DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	copy = draw_textures_get(textures, ref);
	if (DD_EXPECT(t, copy != NULL && copy->chroma != NULL))
	{
		DD_EXPECT_EQ_U64(t, 16, copy->chroma[0]);
		DD_EXPECT_EQ_U64(t, 23, copy->chroma[copy->chroma_stride + 3]);
	}
	draw_textures_destroy(textures, t->alloc);
}

static void textures_size_the_rows_of_a_p010_picture_in_sixteen_bit_samples(dd_test* t)
{
	uint8_t luma[2 * 8];
	uint8_t chroma[10];
	draw_textures* textures = make_textures(t, 4, true);
	dd_image_view view;
	draw_texture_ref ref;
	const dd_image_view* copy;
	bool same = true;
	if (textures == NULL)
	{
		return;
	}
	memset(luma, 0xee, sizeof luma);
	memset(chroma, 0xee, sizeof chroma);
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 6; ++x)
		{
			luma[y * 8 + x] = (uint8_t)(y * 16 + x + 1);
		}
	}
	for (int32_t x = 0; x < 8; ++x)
	{
		chroma[x] = (uint8_t)(200 + x);
	}
	memset(&view, 0, sizeof view);
	view.pixels = luma;
	view.stride = 8;
	view.width = 3;
	view.height = 2;
	view.format = DD_PIXEL_P010;
	view.chroma = chroma;
	view.chroma_stride = 10;
	DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	memset(luma, 0, sizeof luma);
	memset(chroma, 0, sizeof chroma);
	copy = draw_textures_get(textures, ref);
	if (DD_EXPECT(t, copy != NULL))
	{
		DD_EXPECT_EQ_I64(t, 6, copy->stride);
		DD_EXPECT_EQ_I64(t, 8, copy->chroma_stride);
		for (int32_t y = 0; y < 2; ++y)
		{
			for (int32_t x = 0; x < 6; ++x)
			{
				same = same && copy->pixels[y * 6 + x] == (uint8_t)(y * 16 + x + 1);
			}
		}
		for (int32_t x = 0; x < 8; ++x)
		{
			same = same && copy->chroma[x] == (uint8_t)(200 + x);
		}
		DD_EXPECT(t, same);
	}
	draw_textures_destroy(textures, t->alloc);
}

static void textures_refuse_a_view_they_cannot_copy(dd_test* t)
{
	static uint8_t pixels[64];
	static uint8_t chroma[32];
	draw_textures* textures = make_textures(t, 4, true);
	draw_texture_ref ref = texture_ref(9, 9);
	const dd_image_view good = bgra_view(pixels, 8, 2, 2);
	dd_image_view view;
	if (textures == NULL)
	{
		return;
	}
	view = good;
	view.pixels = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_put(textures, view, &ref));
	view = good;
	view.width = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_put(textures, view, &ref));
	view = good;
	view.height = -1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_put(textures, view, &ref));
	view = good;
	view.stride = 7;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_put(textures, view, &ref));
	view = good;
	view.format = DD_PIXEL_NV12;
	view.chroma = chroma;
	view.chroma_stride = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_put(textures, view, &ref));
	DD_EXPECT(t, ref.index == 9 && ref.generation == 9);
	DD_EXPECT_EQ_U64(t, 0, draw_textures_count(textures));
	draw_textures_destroy(textures, t->alloc);
}

/* A table holds as many textures as it has slots; one without an allocator only borrows. */
static void textures_hold_their_slots_and_borrow_without_an_allocator(dd_test* t)
{
	static uint8_t pixels[16];
	draw_textures* full = make_textures(t, 2, true);
	draw_textures* borrowing = make_textures(t, 2, false);
	draw_texture_ref a;
	draw_texture_ref b;
	draw_texture_ref c = texture_ref(7, 7);
	if (full == NULL || borrowing == NULL)
	{
		draw_textures_destroy(full, t->alloc);
		draw_textures_destroy(borrowing, t->alloc);
		return;
	}
	DD_EXPECT_OK(t, draw_textures_put(full, bgra_view(pixels, 4, 1, 1), &a));
	DD_EXPECT_OK(t, draw_textures_put(full, bgra_view(pixels, 4, 1, 1), &b));
	DD_EXPECT_STATUS(t, DD_LIMIT, draw_textures_put(full, bgra_view(pixels, 4, 1, 1), &c));
	DD_EXPECT(t, c.index == 7);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, draw_textures_put(borrowing, bgra_view(pixels, 4, 1, 1), &c));
	DD_EXPECT_OK(t, draw_textures_borrow(borrowing, bgra_view(pixels, 8, 2, 2), &c));
	DD_EXPECT(t, draw_textures_get(borrowing, c)->pixels == pixels);
	draw_textures_destroy(borrowing, t->alloc);
	draw_textures_destroy(full, t->alloc);
}

/* A video surface's frames: each replacement keeps the texture's ref and raises its version. */
static void replace_keeps_the_ref_and_raises_the_version(dd_test* t)
{
	uint8_t first[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t second[8] = {9, 9, 9, 9, 8, 8, 8, 8};
	uint8_t wider[12] = {0};
	draw_textures* textures = make_textures(t, 2, true);
	draw_textures* borrowing = make_textures(t, 2, false);
	draw_texture_ref copied;
	draw_texture_ref borrowed;
	uint64_t live;
	if (textures == NULL || borrowing == NULL)
	{
		draw_textures_destroy(textures, t->alloc);
		draw_textures_destroy(borrowing, t->alloc);
		return;
	}
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 8, 2, 1), &copied));
	DD_EXPECT_EQ_U64(t, 0, draw_textures_version(textures, copied));
	live = t->tally.live_count;
	DD_EXPECT_OK(t, draw_textures_replace(textures, copied, bgra_view(second, 8, 2, 1)));
	DD_EXPECT_EQ_U64(t, 1, draw_textures_version(textures, copied));
	DD_EXPECT_EQ_U64(t, 9, draw_textures_get(textures, copied)->pixels[0]);
	/* The copy takes the new pixels in place: no allocation. */
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_replace(textures, copied, bgra_view(wider, 12, 3, 1)));
	DD_EXPECT_EQ_U64(t, 1, draw_textures_version(textures, copied));
	draw_textures_remove(textures, copied);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, draw_textures_replace(textures, copied, bgra_view(second, 8, 2, 1)));
	DD_EXPECT_EQ_U64(t, 0, draw_textures_version(textures, copied));

	DD_EXPECT_OK(t, draw_textures_borrow(borrowing, bgra_view(first, 8, 2, 1), &borrowed));
	DD_EXPECT_OK(t, draw_textures_replace(borrowing, borrowed, bgra_view(second, 8, 2, 1)));
	DD_EXPECT(t, draw_textures_get(borrowing, borrowed)->pixels == second);
	DD_EXPECT_EQ_U64(t, 1, draw_textures_version(borrowing, borrowed));
	draw_textures_destroy(borrowing, t->alloc);
	draw_textures_destroy(textures, t->alloc);
}

/* A table in the caller's block: its size from the configuration, refused for a short block. */
static void textures_live_in_a_block_their_size_gives(dd_test* t)
{
	static uint8_t pixels[4];
	draw_textures_config config;
	draw_textures* textures = NULL;
	size_t size;
	uint8_t* block;
	draw_texture_ref ref;
	config.slots = 3;
	config.alloc = NULL;
	size = draw_textures_size(&config);
	DD_EXPECT(t, size > 0);
	config.slots = 0;
	DD_EXPECT_EQ_U64(t, 0, draw_textures_size(&config));
	config.slots = 1048577;
	DD_EXPECT_EQ_U64(t, 0, draw_textures_size(&config));
	config.slots = 3;
	block = (uint8_t*)dd_alloc(t->alloc, size);
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_textures_init(dd_slice_u8_make(block, size - 1), &config, &textures));
	DD_EXPECT_OK(t, draw_textures_init(dd_slice_u8_make(block, size), &config, &textures));
	DD_EXPECT_OK(t, draw_textures_borrow(textures, bgra_view(pixels, 4, 1, 1), &ref));
	DD_EXPECT(t, draw_textures_get(textures, ref) != NULL);
	draw_textures_clear(textures);
	dd_free(t->alloc, block, size);
}

/* create, and each copy, refused: nothing is left live. */
static dd_status textures_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static uint8_t pixels[64];
	draw_textures_config config;
	draw_textures* textures = NULL;
	draw_texture_ref ref;
	dd_status s;
	(void)t;
	(void)ctx;
	config.slots = 8;
	config.alloc = alloc;
	s = draw_textures_create(&config, alloc, &textures);
	if (s != DD_OK)
	{
		return s;
	}
	for (int i = 0; i < 4 && s == DD_OK; ++i)
	{
		s = draw_textures_put(textures, bgra_view(pixels, 16, 4, 4), &ref);
	}
	draw_textures_destroy(textures, alloc);
	return s;
}

static void textures_fail_cleanly_when_the_allocator_refuses(dd_test* t)
{
	dd_test_refuse_each(t, textures_with, NULL);
}

/* Partial dirty tracking across replace_rect, full replace invalidation, self-alias replace, and free-list reuse. */
static void replace_rect_tracks_dirty_region_and_reuses_slots(dd_test* t)
{
	uint8_t first[64];
	uint8_t second[64];
	draw_textures* textures = make_textures(t, 4, true);
	draw_texture_ref ref;
	draw_texture_ref extra[3];
	ld_rect dirty = {0, 0, 0, 0};
	if (textures == NULL)
	{
		return;
	}
	memset(first, 0x11, sizeof first);
	memset(second, 0x22, sizeof second);
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 16, 4, 4), &ref));
	DD_EXPECT(t, !draw_textures_dirty(textures, ref, 0, &dirty));

	/* Dirty rect is clamped to the texture bounds and reported only for version - 1. */
	DD_EXPECT_OK(t,
	             draw_textures_replace_rect(textures, ref, bgra_view(second, 16, 4, 4), draw_test_rect(-2, 1, 3, 10)));
	DD_EXPECT_EQ_U64(t, 1, draw_textures_version(textures, ref));
	DD_EXPECT(t, draw_textures_dirty(textures, ref, 0, &dirty));
	DD_EXPECT(t, dirty.left == 0 && dirty.top == 1 && dirty.right == 3 && dirty.bottom == 4);
	DD_EXPECT(t, !draw_textures_dirty(textures, ref, 1, &dirty));

	/* A second replace_rect invalidates callers that missed the intermediate version. */
	DD_EXPECT_OK(t, draw_textures_replace_rect(textures, ref, bgra_view(first, 16, 4, 4), draw_test_rect(1, 0, 4, 2)));
	DD_EXPECT_EQ_U64(t, 2, draw_textures_version(textures, ref));
	DD_EXPECT(t, !draw_textures_dirty(textures, ref, 0, &dirty));
	DD_EXPECT(t, draw_textures_dirty(textures, ref, 1, &dirty));
	DD_EXPECT(t, dirty.left == 1 && dirty.top == 0 && dirty.right == 4 && dirty.bottom == 2);

	/* Full replace clears partial dirty tracking; self-alias replace preserves pixels. */
	DD_EXPECT_OK(t, draw_textures_replace(textures, ref, bgra_view(second, 16, 4, 4)));
	DD_EXPECT_EQ_U64(t, 3, draw_textures_version(textures, ref));
	DD_EXPECT(t, !draw_textures_dirty(textures, ref, 2, &dirty));
	DD_EXPECT_OK(t, draw_textures_replace(textures, ref, *draw_textures_get(textures, ref)));
	DD_EXPECT_EQ_U64(t, 4, draw_textures_version(textures, ref));
	DD_EXPECT_EQ_U64(t, 0x22, draw_textures_get(textures, ref)->pixels[0]);

	/* Free-list slot reuse across remove and clear. */
	for (size_t i = 0; i < 3; ++i)
	{
		DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 16, 4, 4), &extra[i]));
	}
	DD_EXPECT_EQ_U64(t, 4, draw_textures_count(textures));
	draw_textures_remove(textures, extra[0]);
	draw_textures_remove(textures, extra[2]);
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 16, 4, 4), &extra[0]));
	DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 16, 4, 4), &extra[2]));
	DD_EXPECT_EQ_U64(t, 4, draw_textures_count(textures));
	draw_textures_clear(textures);
	for (size_t i = 0; i < 4; ++i)
	{
		draw_texture_ref slot;
		DD_EXPECT_OK(t, draw_textures_put(textures, bgra_view(first, 16, 4, 4), &slot));
	}
	DD_EXPECT_EQ_U64(t, 4, draw_textures_count(textures));
	draw_textures_destroy(textures, t->alloc);
}

static const dd_test_case list_cases[] = {
	{"records_rect_and_shape_commands_with_their_payloads", records_rect_and_shape_commands_with_their_payloads},
	{"begins_a_list_that_was_never_initialised", begins_a_list_that_was_never_initialised},
	{"records_text_polygon_and_image_commands_with_copies_of_their_side_arrays",
     records_text_polygon_and_image_commands_with_copies_of_their_side_arrays},
	{"opens_one_span_per_owner_call_and_stamps_its_commands", opens_one_span_per_owner_call_and_stamps_its_commands},
	{"end_reports_a_refused_append_and_begin_starts_again", end_reports_a_refused_append_and_begin_starts_again},
	{"an_array_at_the_arenas_end_grows_in_place", an_array_at_the_arenas_end_grows_in_place},
	{"recording_fails_cleanly_when_the_arena_is_refused", recording_fails_cleanly_when_the_arena_is_refused},
	{"clip_push_count_is_the_index_of_its_pop_and_clips_nest", clip_push_count_is_the_index_of_its_pop_and_clips_nest},
	{"refuses_clips_nested_past_their_depth_and_fails_the_list",
     refuses_clips_nested_past_their_depth_and_fails_the_list},
	{"layers_record_their_pop_and_nest_to_their_depth", layers_record_their_pop_and_nest_to_their_depth},
	{"begin_clears_the_list_and_stales_its_text_refs", begin_clears_the_list_and_stales_its_text_refs},
	{"span_equal_ignores_owners_and_compares_counts_and_operations",
     span_equal_ignores_owners_and_compares_counts_and_operations},
	{"span_equal_compares_side_arrays_and_styles_by_value", span_equal_compares_side_arrays_and_styles_by_value},
	{"records_flat_rects_and_raised_bars", records_flat_rects_and_raised_bars},
	{"panorama_compares_its_camera_by_value", panorama_compares_its_camera_by_value},
	{"panorama_keeps_its_camera_in_a_side_array", panorama_keeps_its_camera_in_a_side_array},
	{"span_equal_compares_texts_by_their_content", span_equal_compares_texts_by_their_content},
	{"span_equal_compares_a_clip_by_the_distance_to_its_pop", span_equal_compares_a_clip_by_the_distance_to_its_pop},
	{"span_equal_compares_a_clip_whose_pop_lies_outside_its_span_by_its_rect",
     span_equal_compares_a_clip_whose_pop_lies_outside_its_span_by_its_rect},
};

const dd_test_suite draw_list_suite = {"draw.list", list_cases, sizeof list_cases / sizeof list_cases[0]};

static void count_frame_release(const void* owner)
{
	int32_t* const* count = owner;
	++**count;
}

static void textures_hold_frames_until_replaced(dd_test* t)
{
	draw_textures* table = make_textures(t, 1, false);
	if (table == NULL)
	{
		return;
	}
	int32_t count = 0;
	int32_t* counter = &count;
	uint8_t pixels[12] = {0};
	draw_texture_ref ref = {0};
	dd_image_view view = bgra_view(pixels, 4, 1, 1);
	DD_EXPECT_OK(t, draw_textures_set_frame(table, view, &counter, count_frame_release, &ref));
	const draw_texture_ref first = ref;
	view.pixels = pixels + 4;
	DD_EXPECT_OK(t, draw_textures_set_frame(table, view, &counter, count_frame_release, &ref));
	const dd_image_view* held = draw_textures_get(table, first);
	DD_EXPECT(t, count == 1 && held != NULL && held->pixels == pixels + 4);
	view.width = 2;
	DD_EXPECT(t, draw_textures_set_frame(table, view, &counter, count_frame_release, &ref) == DD_INVALID_ARGUMENT);
	DD_EXPECT(t, count == 1 && draw_textures_get(table, first) == held);
	view.stride = 8;
	DD_EXPECT_OK(t, draw_textures_set_frame(table, view, &counter, count_frame_release, &ref));
	DD_EXPECT(t, count == 2 && draw_textures_get(table, first) == NULL);
	draw_textures_clear(table);
	draw_textures_destroy(table, t->alloc);
	DD_EXPECT(t, count == 3);
}

static const dd_test_case textures_cases[] = {
	{"hold_frames_until_replaced", textures_hold_frames_until_replaced},
	{"copy_the_pixels_they_are_given", textures_copy_the_pixels_they_are_given},
	{"removal_stales_a_ref_and_reuses_the_slot_under_a_newer_generation",
     removal_stales_a_ref_and_reuses_the_slot_under_a_newer_generation},
	{"clear_stales_every_ref_and_gives_the_copies_back", clear_stales_every_ref_and_gives_the_copies_back},
	{"copy_both_planes_of_an_nv12_picture", textures_copy_both_planes_of_an_nv12_picture},
	{"find_a_chroma_plane_after_the_luma", textures_find_a_chroma_plane_after_the_luma},
	{"size_the_rows_of_a_p010_picture_in_sixteen_bit_samples",
     textures_size_the_rows_of_a_p010_picture_in_sixteen_bit_samples},
	{"refuse_a_view_they_cannot_copy", textures_refuse_a_view_they_cannot_copy},
	{"hold_their_slots_and_borrow_without_an_allocator", textures_hold_their_slots_and_borrow_without_an_allocator},
	{"replace_keeps_the_ref_and_raises_the_version", replace_keeps_the_ref_and_raises_the_version},
	{"replace_rect_tracks_dirty_region_and_reuses_slots", replace_rect_tracks_dirty_region_and_reuses_slots},
	{"live_in_a_block_their_size_gives", textures_live_in_a_block_their_size_gives},
	{"fail_cleanly_when_the_allocator_refuses", textures_fail_cleanly_when_the_allocator_refuses},
};

const dd_test_suite draw_textures_suite = {"draw.textures", textures_cases,
                                           sizeof textures_cases / sizeof textures_cases[0]};

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system text engine held to the seam. A system's fonts differ from machine to machine, so the suite holds
// what any of them must do: measurements that grow with the text and the size and wrap within their width, glyphs
// placed in order inside their box, carets that rise and hit tests that find them, a cluster for every character, the
// families CSS names, a monospace cell, text through the rasteriser drawn as its quads, frames that repeat to the byte,
// and a teardown that gives back all the host took - from an allocator that refuses, too.

#include "draw_text_native.h"

#include "canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The system host, a cache and an atlas over it, and an arena for layouts. */
typedef struct native
{
	dd_test* t;
	draw_text_host host;
	draw_text_cache* cache;
	draw_atlas* atlas;
	dd_arena arena;
	bool host_made;
	bool ok;
} native;

static void native_make(dd_test* t, native* n)
{
	draw_text_cache_config config;
	draw_atlas_config atlas_config;
	dd_status s;
	memset(n, 0, sizeof *n);
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	n->t = t;
	dd_arena_init_growable(&n->arena, t->alloc, 65536);
	s = draw_test_native_host_create(t->alloc, &n->host);
	if (s == DD_UNSUPPORTED)
	{
		dd_test_skip(t, "the system has no text engine here");
		return;
	}
	if (!DD_EXPECT_OK(t, s))
	{
		return;
	}
	n->host_made = true;
	config.fonts = 64;
	config.entries = 512;
	config.arena_bytes = 1 << 20;
	config.scratch_glyphs = 8192;
	config.scratch_lines = 1024;
	atlas_config.initial_side = 512;
	atlas_config.max_side = 2048;
	atlas_config.colour_max_side = 0;
	atlas_config.max_glyph_side = 256;
	atlas_config.entries = 4096;
	n->ok = DD_EXPECT_OK(t, draw_text_cache_create(&n->host, &config, t->alloc, &n->cache)) &&
	        DD_EXPECT_OK(t, draw_atlas_create(&n->host, &atlas_config, t->alloc, &n->atlas));
}

static void native_free(native* n)
{
	dd_arena_free(&n->arena);
	draw_atlas_destroy(n->atlas, n->t->alloc);
	draw_text_cache_destroy(n->cache, n->t->alloc);
	if (n->host_made)
	{
		draw_test_native_host_destroy(&n->host, n->t->alloc);
	}
}

/* The font of a CSS family list, as the cache resolves it. */
static draw_font native_resolved(native* n, const char* families, float size)
{
	uint8_t name[256];
	size_t len = 0;
	draw_font_desc desc;
	draw_font font = 0;
	if (!DD_EXPECT_OK(n->t, draw_font_family_resolve(n->cache, dd_string_cstr(families),
	                                                 dd_slice_u8_make(name, sizeof name), &len)))
	{
		return 0;
	}
	memset(&desc, 0, sizeof desc);
	desc.family = ld_string_make(name, len);
	desc.size = size;
	desc.weight = 400;
	(void)DD_EXPECT_OK(n->t, draw_font_make(n->cache, &desc, &font));
	return font;
}

static ld_size native_measure(native* n, draw_font font, draw_text_style style, const char* text, int32_t width)
{
	ld_size s = {0, 0};
	(void)DD_EXPECT_OK(n->t, draw_text_measure(n->cache, font, style, dd_string_cstr(text), width, 0, &s));
	return s;
}

static const draw_text_layout* native_build(native* n, draw_font font, draw_text_style style, const char* text,
                                            int32_t width, int32_t height)
{
	static const draw_text_layout none = {0, {0, 0}, {NULL, 0}, {NULL, 0}};
	const draw_text_layout* layout = NULL;
	if (!DD_EXPECT_OK(n->t, draw_text_layout_build(n->cache, &n->arena, font, style, dd_string_cstr(text), width,
	                                               height, &layout)) ||
	    layout == NULL)
	{
		return &none;
	}
	return layout;
}

static draw_highlight_view no_highlights(void)
{
	draw_highlight_view v;
	v.p = NULL;
	v.len = 0;
	return v;
}

/* The family the tests ask for by name: a sans face every system has under one of these, resolved by the cache. */
static const char* const sans = "Calibri, Segoe UI, Helvetica, DejaVu Sans, sans-serif";

/* ---- Measuring -------------------------------------------------------------------------------------------------- */

static void measurements_grow_with_the_text_and_the_size_and_wrap_within_their_width(dd_test* t)
{
	static const char* const quick = "The quick brown fox jumps over the lazy dog";
	native n;
	draw_font small;
	draw_font large;
	draw_font_info info;
	ld_size hello;
	ld_size world;
	ld_size two;
	ld_size three;
	ld_size wrapped;
	ld_size empty;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	small = native_resolved(&n, sans, 12.0f);
	large = native_resolved(&n, sans, 20.0f);
	DD_EXPECT_OK(t, draw_font_metrics(n.cache, small, &info));
	DD_EXPECT(t, info.height > 0 && info.ascent > 0 && info.ascent <= info.height);
	hello = native_measure(&n, small, DRAW_TEXT_SINGLE_LINE, "Hello", 100000);
	world = native_measure(&n, small, DRAW_TEXT_SINGLE_LINE, "Hello world", 100000);
	DD_EXPECT(t, hello.width > 0 && world.width > hello.width);
	/* A line is as high whatever it holds, and no higher than the font's line height: an engine rounds its extent up
	   where the metrics round to the nearest pixel, and may leave a lone line's gap out of it. */
	DD_EXPECT_EQ_I64(t, hello.height, world.height);
	DD_EXPECT(t, hello.height > 0 && hello.height <= info.height + 1);
	/* Each line more adds the font's line height, baseline to baseline, within that pixel of rounding. */
	two = native_measure(&n, small, DRAW_TEXT_MULTILINE, "Hello\nworld", 100000);
	three = native_measure(&n, small, DRAW_TEXT_MULTILINE, "Hello\nworld\nagain", 100000);
	DD_EXPECT(t, abs(two.height - hello.height - info.height) <= 1);
	DD_EXPECT(t, abs(three.height - two.height - info.height) <= 1);
	DD_EXPECT(t, native_measure(&n, large, DRAW_TEXT_SINGLE_LINE, "Hello", 100000).width > hello.width);
	empty = native_measure(&n, small, DRAW_TEXT_SINGLE_LINE, "", 100000);
	DD_EXPECT(t, empty.width == 0);
	/* Wrapped within 120 pixels: several lines, none wider than the limit, for words narrower than it. */
	wrapped = native_measure(&n, small, DRAW_TEXT_MULTILINE, quick, 120);
	DD_EXPECT(t, wrapped.width <= 120 && wrapped.width > 0);
	DD_EXPECT(t, wrapped.height >= two.height);
	/* Measured twice, the same. */
	DD_EXPECT_EQ_I64(t, wrapped.height, native_measure(&n, small, DRAW_TEXT_MULTILINE, quick, 120).height);
	native_free(&n);
}

/* The inked glyph quads of a layout at origin, in order, into quads; their number. */
static size_t native_quads(native* n, const draw_text_layout* layout, ld_point origin, draw_glyph_quad* quads,
                           size_t cap)
{
	size_t count = 0;
	if (!DD_EXPECT_OK(n->t, draw_text_resolve(n->atlas, layout)))
	{
		return 0;
	}
	if (!DD_EXPECT_OK(n->t, draw_text_glyph_quads(layout, n->atlas, origin, draw_test_color(0, 0, 0, 1),
	                                              no_highlights(), (draw_glyph_quad_slice){quads, cap}, &count)))
	{
		return 0;
	}
	return count;
}

static void glyphs_lie_in_order_inside_their_box(dd_test* t)
{
	static draw_glyph_quad quads[256];
	native n;
	const draw_text_layout* layout;
	const ld_rect bounds = {10, 5, 210, 45};
	size_t count;
	bool inside = true;
	bool ordered = true;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	layout = native_build(&n, native_resolved(&n, sans, 16.0f), DRAW_TEXT_SINGLE_LINE, "Hello world",
	                      bounds.right - bounds.left, bounds.bottom - bounds.top);
	count = native_quads(&n, layout, draw_test_point(bounds.left, bounds.top), quads, 256);
	DD_EXPECT(t, count >= 10);
	for (size_t i = 0; i < count; ++i)
	{
		/* A glyph's ink may overhang its pen by a pixel or two, no more. */
		inside = inside && quads[i].dst.left >= bounds.left - 3 && quads[i].dst.right <= bounds.right + 3 &&
		         quads[i].dst.top >= bounds.top - 3 && quads[i].dst.bottom <= bounds.bottom + 3;
		ordered = ordered && (i == 0 || quads[i].dst.left >= quads[i - 1].dst.left);
	}
	DD_EXPECT(t, inside);
	DD_EXPECT(t, ordered);
	native_free(&n);
}

static void alignment_moves_a_line_along_its_width(dd_test* t)
{
	native n;
	draw_font font;
	const draw_text_layout* left;
	const draw_text_layout* centre;
	const draw_text_layout* far;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	font = native_resolved(&n, sans, 20.0f);
	left = native_build(&n, font, DRAW_TEXT_SINGLE_LINE, "Iiii 0123", 200, 0);
	centre = native_build(&n, font, DRAW_TEXT_SINGLE_LINE_CENTRE, "Iiii 0123", 200, 0);
	far = native_build(&n, font, DRAW_TEXT_SINGLE_LINE_FAR, "Iiii 0123", 200, 0);
	if (DD_EXPECT(t, left->glyphs.len > 0 && centre->glyphs.len > 0 && far->glyphs.len > 0))
	{
		DD_EXPECT(t, left->glyphs.p[0].x < centre->glyphs.p[0].x && centre->glyphs.p[0].x < far->glyphs.p[0].x);
	}
	native_free(&n);
}

static void carets_rise_and_hit_tests_find_them(dd_test* t)
{
	static const uint32_t offsets[5] = {0, 1, 4, 6, 11};
	native n;
	const draw_text_layout* layout;
	int32_t xs[5] = {-1, -1, -1, -1, -1};
	bool rising = true;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	layout = native_build(&n, native_resolved(&n, sans, 16.0f), DRAW_TEXT_SINGLE_LINE, "Hello world", 100000, 0);
	DD_EXPECT_OK(t, draw_text_caret_xs(layout, ld_view_u32_make(offsets, 5), ld_slice_i32_make(xs, 5)));
	DD_EXPECT(t, abs(xs[0]) <= 1);
	for (size_t i = 1; i < 5; ++i)
	{
		rising = rising && xs[i] > xs[i - 1];
	}
	DD_EXPECT(t, rising);
	DD_EXPECT(t, abs(xs[4] - layout->extent.width) <= 1);
	for (size_t i = 0; i < 5; ++i)
	{
		uint32_t hit = 99;
		DD_EXPECT_OK(t,
		             draw_text_hit(layout, draw_test_pointf((float)xs[i] + 0.25f, (float)layout->extent.height * 0.5f),
		                           &hit));
		DD_EXPECT_EQ_U64(t, offsets[i], hit);
	}
	native_free(&n);
}

/* Ideographs the face lacks are drawn in the system's fallback, or its missing glyph; every character has a cluster.
   An engine may draw a character in more than one glyph, so each glyph's cluster is a character's first byte, each
   character begins one, and the clusters run with the pen, which moves on at each character. */
static void every_character_has_a_cluster(dd_test* t)
{
	static const uint32_t starts[4] = {0, 1, 4, 7};
	native n;
	const draw_text_layout* layout;
	bool begun[4] = {false, false, false, false};
	bool at_starts = true;
	bool in_order = true;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	layout = native_build(&n, native_resolved(&n, sans, 16.0f), DRAW_TEXT_SINGLE_LINE,
	                      "a\xE4\xB8\xAD\xE6\x96\x87"
	                      "b",
	                      100000, 0);
	DD_EXPECT(t, layout->glyphs.len >= 4);
	for (size_t i = 0; i < layout->glyphs.len; ++i)
	{
		const draw_glyph* g = &layout->glyphs.p[i];
		bool start = false;
		for (size_t k = 0; k < 4; ++k)
		{
			if (g->cluster == starts[k])
			{
				begun[k] = true;
				start = true;
			}
		}
		at_starts = at_starts && start;
		if (i > 0)
		{
			const draw_glyph* before = &layout->glyphs.p[i - 1];
			in_order = in_order && g->cluster >= before->cluster &&
			           (g->cluster > before->cluster ? g->x > before->x : g->x >= before->x);
		}
	}
	DD_EXPECT(t, at_starts);
	DD_EXPECT(t, begun[0] && begun[1] && begun[2] && begun[3]);
	DD_EXPECT(t, in_order);
	native_free(&n);
}

static void css_families_resolve_to_installed_ones(dd_test* t)
{
	static const char* const generics[4] = {"sans-serif", "serif", "monospace", "system-ui"};
	native n;
	uint8_t name[256];
	size_t len = 0;
	bool installed = false;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		char words[128];
		DD_EXPECT_OK(t, draw_font_family_resolve(n.cache, dd_string_cstr(generics[i]),
		                                         dd_slice_u8_make(name, sizeof name), &len));
		(void)snprintf(words, sizeof words, "%s resolves to a name", generics[i]);
		dd_test_expect(t, len > 0, words, __FILE__, __LINE__);
		DD_EXPECT_OK(t, draw_font_family_installed(n.cache, ld_string_make(name, len), &installed));
		DD_EXPECT(t, installed);
	}
	DD_EXPECT_OK(t, draw_font_family_installed(n.cache, dd_string_cstr("No Such Family 9f3e"), &installed));
	DD_EXPECT(t, !installed);
	native_free(&n);
}

/* The document's code face, resolved as the scenes resolve it: a monospace cell, and lines of its line height. */
static void the_code_face_is_monospace(dd_test* t)
{
	native n;
	draw_font font;
	draw_font_info info;
	const draw_text_layout* cells;
	ld_size one;
	ld_size four;
	ld_size lines;
	bool same = true;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	font = native_resolved(&n, "Consolas, Monospace", 13.0f);
	one = native_measure(&n, font, DRAW_TEXT_SINGLE_LINE, "0", INT32_MAX);
	four = native_measure(&n, font, DRAW_TEXT_SINGLE_LINE, "il0W", INT32_MAX);
	DD_EXPECT(t, one.width > 0);
	/* Each character moves the pen one cell, the narrowest and the widest alike; measured, each width rounded up. */
	cells = native_build(&n, font, DRAW_TEXT_SINGLE_LINE, "il0W", INT32_MAX, 0);
	if (DD_EXPECT_EQ_U64(t, 4, cells->glyphs.len))
	{
		for (size_t i = 1; i < 4; ++i)
		{
			same = same && fabsf(cells->glyphs.p[i].advance - cells->glyphs.p[0].advance) < 1.0f / 64.0f;
		}
		DD_EXPECT(t, same && cells->glyphs.p[0].advance > 0.0f);
	}
	DD_EXPECT(t, abs(four.width - 4 * one.width) <= 3);
	/* Its lines are its line height apart, and a line is no higher than that and a pixel of rounding. */
	DD_EXPECT_OK(t, draw_font_metrics(n.cache, font, &info));
	lines = native_measure(&n, font, DRAW_TEXT_MULTILINE, "0\n0", INT32_MAX);
	DD_EXPECT(t, one.height > 0 && one.height <= info.height + 1);
	DD_EXPECT(t, abs(lines.height - one.height - info.height) <= 1);
	native_free(&n);
}

/* ---- Pixels ----------------------------------------------------------------------------------------------------- */

/* A text drawn by the rasteriser is its quads drawn by hand, and changes the canvas. */
static void text_through_the_raster_is_its_quads(dd_test* t)
{
	static draw_glyph_quad quads[256];
	native n;
	const draw_text_layout* layout;
	draw_test_picture actual;
	draw_test_picture expected;
	draw_test_picture base;
	dd_arena list_arena;
	dd_arena scratch;
	draw_list list;
	draw_recorder rec;
	draw_frame frame;
	draw_painter painter;
	const draw_color colour = draw_test_color(0.9f, 0.6f, 0.2f, 0.5f);
	size_t count;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	layout = native_build(&n, native_resolved(&n, sans, 16.0f), DRAW_TEXT_MULTILINE,
	                      "The quick brown fox jumps over the lazy dog", 200, 40);
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 256, 64, &actual))
	{
		native_free(&n);
		return;
	}
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 256, 64, &expected) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 256, 64, &base))
	{
		draw_test_picture_free(&expected);
		draw_test_picture_free(&actual);
		native_free(&n);
		return;
	}
	draw_test_fill_random(actual.slice, 71);
	draw_test_fill_random(expected.slice, 71);
	draw_test_fill_random(base.slice, 71);
	memset(&list, 0, sizeof list);
	dd_arena_init_growable(&list_arena, t->alloc, 0);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	rec = draw_list_begin(&list, &list_arena);
	draw_list_text(&rec, layout, draw_test_point(10, 5), colour, no_highlights());
	DD_EXPECT_OK(t, draw_list_end(&rec));
	memset(&frame, 0, sizeof frame);
	frame.target = actual.slice;
	frame.damage = draw_test_rect(0, 0, 256, 64);
	frame.list = &list;
	frame.atlas = n.atlas;
	frame.cpu = draw_test_cpu();
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, NULL));

	count = native_quads(&n, layout, draw_test_point(10, 5), quads, 256);
	memset(&painter, 0, sizeof painter);
	painter.canvas = draw_canvas_of(expected.slice);
	painter.clip = draw_test_rect(0, 0, 256, 64);
	painter.k = draw_kernels_plain();
	painter.scratch = &scratch;
	for (size_t i = 0; i < count; ++i)
	{
		dd_image_view page;
		if (DD_EXPECT_OK(t, draw_atlas_page(n.atlas, quads[i].format, quads[i].page, &page)))
		{
			draw_paint_glyph_coverage(&painter, &page, quads[i].src, quads[i].dst, colour);
		}
	}
	draw_test_expect_same_pixels(t, draw_test_picture_view(&expected), draw_test_picture_view(&actual),
	                             "text through the raster");
	DD_EXPECT(t, !draw_test_same_pixels(draw_test_picture_view(&actual), draw_test_picture_view(&base)));
	dd_arena_free(&scratch);
	dd_arena_free(&list_arena);
	draw_test_picture_free(&base);
	draw_test_picture_free(&expected);
	draw_test_picture_free(&actual);
	native_free(&n);
}

/* The code face is moved to whole-pixel advances; asked for at its exact size, it keeps the advance the size gives,
   which for Consolas at 13 under DirectWrite is a fraction of a pixel. */
static void an_exact_size_font_keeps_its_size(dd_test* t)
{
	native n;
	uint8_t name[256];
	size_t len = 0;
	draw_font_desc desc;
	draw_font whole;
	draw_font exact = 0;
	const draw_text_layout* layout;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	whole = native_resolved(&n, "Consolas, Monospace", 13.0f);
	if (!DD_EXPECT_OK(t, draw_font_family_resolve(n.cache, dd_string_cstr("Consolas, Monospace"),
	                                              dd_slice_u8_make(name, sizeof name), &len)))
	{
		native_free(&n);
		return;
	}
	memset(&desc, 0, sizeof desc);
	desc.family = ld_string_make(name, len);
	desc.size = 13.0f;
	desc.weight = 400;
	desc.exact_size = true;
	DD_EXPECT_OK(t, draw_font_make(n.cache, &desc, &exact));
	DD_EXPECT(t, exact != 0 && exact != whole);
#if defined(_WIN32)
	if (dd_string_eq(desc.family, dd_string_cstr("Consolas")))
	{
		layout = native_build(&n, whole, DRAW_TEXT_SINGLE_LINE, "0", INT32_MAX, 0);
		if (DD_EXPECT_EQ_U64(t, 1, layout->glyphs.len))
		{
			DD_EXPECT(t, fabsf(layout->glyphs.p[0].advance - roundf(layout->glyphs.p[0].advance)) < 0.01f);
		}
		layout = native_build(&n, exact, DRAW_TEXT_SINGLE_LINE, "0", INT32_MAX, 0);
		if (DD_EXPECT_EQ_U64(t, 1, layout->glyphs.len))
		{
			DD_EXPECT(t, fabsf(layout->glyphs.p[0].advance - roundf(layout->glyphs.p[0].advance)) > 0.05f);
		}
	}
#else
	(void)layout;
#endif
	native_free(&n);
}

/* The document's code panel, its line numbers and runs of code, drawn twice through one cache and atlas: the same
   bytes each time, though the second finds every glyph resident. */
static void frames_repeat_to_the_byte(dd_test* t)
{
	static const char* const words[8] = {"int", "value", "=", "compute(alpha,", "beta)", "+", "gamma;", "return"};
	native n;
	draw_font code;
	draw_font_info info;
	draw_test_picture frames[2];
	int32_t cell;
	native_make(t, &n);
	if (!n.ok)
	{
		native_free(&n);
		return;
	}
	code = native_resolved(&n, "Consolas, Monospace", 13.0f);
	DD_EXPECT_OK(t, draw_font_metrics(n.cache, code, &info));
	cell = native_measure(&n, code, DRAW_TEXT_SINGLE_LINE, "0", INT32_MAX).width;
	memset(frames, 0, sizeof frames);
	for (int f = 0; f < 2; ++f)
	{
		dd_arena list_arena;
		dd_arena scratch;
		draw_list list;
		draw_recorder rec;
		draw_frame frame;
		if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 480, 270, &frames[f]))
		{
			continue;
		}
		memset(&list, 0, sizeof list);
		dd_arena_init_growable(&list_arena, t->alloc, 0);
		dd_arena_init_growable(&scratch, t->alloc, 0);
		rec = draw_list_begin(&list, &list_arena);
		draw_list_clear(&rec, draw_test_rect(0, 0, 480, 270), draw_test_color(1, 1, 1, 1));
		draw_list_fill_rect(&rec, draw_test_rect(0, 0, cell * 6, 270), draw_color_from_color32(0xfff3f3f3u));
		for (int line = 0; line * info.height < 270 && info.height > 0; ++line)
		{
			char number[16];
			int32_t x = cell * 7;
			(void)snprintf(number, sizeof number, "%d", line + 1);
			draw_list_text(&rec,
			               native_build(&n, code, DRAW_TEXT_SINGLE_LINE_FAR, number, cell * 6 - cell / 2, info.height),
			               draw_test_point(0, line * info.height), draw_color_from_color32(0xffaf912bu),
			               no_highlights());
			for (int w = 0; w < 4; ++w)
			{
				const char* word = words[(line * 3 + w) % 8];
				const int32_t width = (int32_t)strlen(word) * cell;
				draw_list_text(&rec, native_build(&n, code, DRAW_TEXT_SINGLE_LINE, word, width, info.height),
				               draw_test_point(x, line * info.height), draw_color_from_color32(0xffc00000u),
				               no_highlights());
				x += width + cell;
			}
		}
		DD_EXPECT_OK(t, draw_list_end(&rec));
		memset(&frame, 0, sizeof frame);
		frame.target = frames[f].slice;
		frame.damage = draw_test_rect(0, 0, 480, 270);
		frame.list = &list;
		frame.atlas = n.atlas;
		frame.cpu = draw_test_cpu();
		draw_atlas_frame_begin(n.atlas);
		DD_EXPECT_OK(t, draw_raster(&frame, &scratch, NULL));
		dd_arena_free(&scratch);
		dd_arena_free(&list_arena);
	}
	draw_test_expect_same_pixels(t, draw_test_picture_view(&frames[0]), draw_test_picture_view(&frames[1]),
	                             "the second frame of the code panel");
	draw_test_picture_free(&frames[1]);
	draw_test_picture_free(&frames[0]);
	native_free(&n);
}

/* ---- Teardown and refusals -------------------------------------------------------------------------------------- */

/* Lays out and rasterises text on the system host, then gives back the arena, atlas, cache and host in turn: the
   test's tally holds nothing afterwards. */
static dd_status native_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	draw_text_host host;
	draw_text_cache_config config;
	draw_atlas_config atlas_config;
	draw_text_cache* cache = NULL;
	draw_atlas* atlas = NULL;
	draw_font_desc desc;
	draw_font font = 0;
	dd_arena arena;
	const draw_text_layout* layout = NULL;
	dd_status s;
	(void)t;
	(void)ctx;
	memset(&host, 0, sizeof host);
	s = draw_test_native_host_create(alloc, &host);
	if (s != DD_OK)
	{
		return s;
	}
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	config.fonts = 8;
	config.entries = 64;
	config.arena_bytes = 1 << 18;
	config.scratch_glyphs = 1024;
	config.scratch_lines = 128;
	atlas_config.initial_side = 256;
	atlas_config.max_side = 1024;
	atlas_config.max_glyph_side = 256;
	atlas_config.entries = 1024;
	dd_arena_init_growable(&arena, alloc, 65536);
	s = draw_text_cache_create(&host, &config, alloc, &cache);
	if (s == DD_OK)
	{
		s = draw_atlas_create(&host, &atlas_config, alloc, &atlas);
	}
	if (s == DD_OK)
	{
		memset(&desc, 0, sizeof desc);
		desc.family = dd_string_cstr("Calibri");
		desc.size = 16.0f;
		desc.weight = 400;
		s = draw_font_make(cache, &desc, &font);
	}
	if (s == DD_OK)
	{
		s = draw_text_layout_build(cache, &arena, font, DRAW_TEXT_MULTILINE,
		                           dd_string_cstr("Teardown lays out and rasterises this text."), 200, 0, &layout);
	}
	if (s == DD_OK)
	{
		s = draw_text_resolve(atlas, layout);
	}
	dd_arena_free(&arena);
	draw_atlas_destroy(atlas, alloc);
	draw_text_cache_destroy(cache, alloc);
	draw_test_native_host_destroy(&host, alloc);
	return s;
}

static void teardown_gives_back_all_the_host_took(dd_test* t)
{
	draw_text_host probe;
	dd_status s = draw_test_native_host_create(t->alloc, &probe);
	if (s == DD_UNSUPPORTED)
	{
		dd_test_skip(t, "the system has no text engine here");
		return;
	}
	if (!DD_EXPECT_OK(t, s))
	{
		return;
	}
	draw_test_native_host_destroy(&probe, t->alloc);
	DD_EXPECT_OK(t, native_with(t, t->alloc, NULL));
	dd_test_note(t, draw_test_native_host_name());
}

static void fails_cleanly_when_the_allocator_refuses(dd_test* t)
{
	draw_text_host probe;
	dd_status s = draw_test_native_host_create(t->alloc, &probe);
	if (s == DD_UNSUPPORTED)
	{
		dd_test_skip(t, "the system has no text engine here");
		return;
	}
	if (!DD_EXPECT_OK(t, s))
	{
		return;
	}
	draw_test_native_host_destroy(&probe, t->alloc);
	dd_test_refuse_each(t, native_with, NULL);
}

static const dd_test_case native_cases[] = {
	{"measurements_grow_with_the_text_and_the_size_and_wrap_within_their_width",
     measurements_grow_with_the_text_and_the_size_and_wrap_within_their_width},
	{"glyphs_lie_in_order_inside_their_box", glyphs_lie_in_order_inside_their_box},
	{"alignment_moves_a_line_along_its_width", alignment_moves_a_line_along_its_width},
	{"carets_rise_and_hit_tests_find_them", carets_rise_and_hit_tests_find_them},
	{"every_character_has_a_cluster", every_character_has_a_cluster},
	{"css_families_resolve_to_installed_ones", css_families_resolve_to_installed_ones},
	{"the_code_face_is_monospace", the_code_face_is_monospace},
	{"an_exact_size_font_keeps_its_size", an_exact_size_font_keeps_its_size},
	{"text_through_the_raster_is_its_quads", text_through_the_raster_is_its_quads},
	{"frames_repeat_to_the_byte", frames_repeat_to_the_byte},
	{"teardown_gives_back_all_the_host_took", teardown_gives_back_all_the_host_took},
	{"fails_cleanly_when_the_allocator_refuses", fails_cleanly_when_the_allocator_refuses},
};

const dd_test_suite draw_text_native_suite = {"draw.text_native", native_cases,
                                              sizeof native_cases / sizeof native_cases[0]};

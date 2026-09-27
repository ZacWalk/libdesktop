// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suite of draw's text layer, on the fixed test host: measuring, wrapping, minimum widths, carets, hit
// tests, layouts that outlive the cache's generations, glyph quads, highlights, the layouts table, families, the icon
// font, and the atlas's packing, generations and refusals; the cache and the atlas in the caller's block and from an
// allocator that refuses. The system engines are held in draw_text_native_tests.c.

#include "draw_tests.h"

#include <stdio.h>
#include <string.h>

/* The cache, its host, an atlas when made, and an arena for layouts. */
typedef struct text_fixture
{
	dd_test* t;
	draw_text_host host;
	draw_text_cache* cache;
	draw_atlas* atlas;
	dd_arena arena;
} text_fixture;

static bool fixture_make(dd_test* t, text_fixture* f, uint32_t entries, uint32_t fonts)
{
	draw_text_cache_config config;
	memset(f, 0, sizeof *f);
	memset(&config, 0, sizeof config);
	f->t = t;
	f->host = draw_test_host();
	config.fonts = fonts;
	config.entries = entries;
	config.arena_bytes = 262144;
	config.scratch_glyphs = 4096;
	config.scratch_lines = 512;
	dd_arena_init_growable(&f->arena, t->alloc, 65536);
	return DD_EXPECT_OK(t, draw_text_cache_create(&f->host, &config, t->alloc, &f->cache));
}

static bool fixture_atlas(text_fixture* f, uint32_t initial, uint32_t max_side, uint32_t entries, uint32_t glyph)
{
	draw_atlas_config config;
	memset(&config, 0, sizeof config);
	config.initial_side = initial;
	config.max_side = max_side;
	config.colour_max_side = 0;
	config.max_glyph_side = glyph;
	config.entries = entries;
	return DD_EXPECT_OK(f->t, draw_atlas_create(&f->host, &config, f->t->alloc, &f->atlas));
}

static void fixture_free(text_fixture* f)
{
	draw_atlas_destroy(f->atlas, f->t->alloc);
	draw_text_cache_destroy(f->cache, f->t->alloc);
	dd_arena_free(&f->arena);
}

static draw_font fixture_font(text_fixture* f, float size, const char* family)
{
	draw_font_desc desc;
	draw_font out = 0;
	memset(&desc, 0, sizeof desc);
	desc.family = dd_string_cstr(family);
	desc.size = size;
	desc.weight = 400;
	(void)DD_EXPECT_OK(f->t, draw_font_make(f->cache, &desc, &out));
	return out;
}

static ld_size fixture_measure(text_fixture* f, draw_font font, draw_text_style style, const char* s, int32_t width,
                               int32_t height)
{
	ld_size size = {0, 0};
	(void)DD_EXPECT_OK(f->t, draw_text_measure(f->cache, font, style, dd_string_cstr(s), width, height, &size));
	return size;
}

/* A layout, or a stand-in with no glyphs when it cannot be built, so a test reads nothing past its end. */
static const draw_text_layout* fixture_build(text_fixture* f, draw_font font, draw_text_style style, const char* s,
                                             int32_t width, int32_t height)
{
	static const draw_text_layout none = {0, {0, 0}, {NULL, 0}, {NULL, 0}};
	const draw_text_layout* layout = NULL;
	if (!DD_EXPECT_OK(f->t, draw_text_layout_build(f->cache, &f->arena, font, style, dd_string_cstr(s), width, height,
	                                               &layout)) ||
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

static draw_color black(void)
{
	return draw_test_color(0, 0, 0, 1);
}

static bool expect_string(dd_test* t, const char* expected, const char* out, size_t len)
{
	return DD_EXPECT_STR(t, expected, ld_string_make((const uint8_t*)out, len));
}

/* ---- Measuring and layouts -------------------------------------------------------------------------------------- */

static void measures_a_single_line_and_reports_the_fonts_metrics(dd_test* t)
{
	text_fixture f;
	draw_font font;
	draw_font_info info;
	ld_size abc;
	ld_size none;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	memset(&info, 0, sizeof info);
	DD_EXPECT_OK(t, draw_font_metrics(f.cache, font, &info));
	DD_EXPECT_EQ_U64(t, font, fixture_font(&f, 16.0f, "Test Sans"));
	DD_EXPECT_EQ_I64(t, 16, info.height);
	DD_EXPECT_EQ_I64(t, 13, info.ascent);
	DD_EXPECT_EQ_I64(t, 3, info.descent);
	DD_EXPECT_EQ_I64(t, 8, info.avg_char_width);
	abc = fixture_measure(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	DD_EXPECT_EQ_I64(t, 24, abc.width);
	DD_EXPECT_EQ_I64(t, 16, abc.height);
	none = fixture_measure(&f, font, DRAW_TEXT_SINGLE_LINE, "", INT32_MAX, 0);
	DD_EXPECT_EQ_I64(t, 0, none.width);
	DD_EXPECT_EQ_I64(t, 0, none.height);
	fixture_free(&f);
}

static void wraps_at_spaces_within_the_width(dd_test* t)
{
	text_fixture f;
	draw_font font;
	ld_size s;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	s = fixture_measure(&f, font, DRAW_TEXT_MULTILINE, "aaa bbb", 24, 0);
	DD_EXPECT(t, s.width == 24 && s.height == 32);
	s = fixture_measure(&f, font, DRAW_TEXT_MULTILINE, "aaa bbb", 100, 0);
	DD_EXPECT(t, s.width == 56 && s.height == 16);
	/* A width of zero is one line. */
	s = fixture_measure(&f, font, DRAW_TEXT_MULTILINE, "aaa bbb", 0, 0);
	DD_EXPECT(t, s.width == 56 && s.height == 16);
	fixture_free(&f);
}

static void minimum_width_is_the_widest_unbreakable_run(dd_test* t)
{
	text_fixture f;
	draw_font font;
	int32_t min = 0;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	DD_EXPECT_OK(t, draw_text_min_width(f.cache, font, DRAW_TEXT_MULTILINE, dd_string_cstr("aaa bbbbb"), &min));
	DD_EXPECT_EQ_I64(t, 40, min);
	DD_EXPECT_OK(t, draw_text_min_width(f.cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("aaa bbbbb"), &min));
	DD_EXPECT_EQ_I64(t, 72, min);
	fixture_free(&f);
}

static void carets_and_hit_tests_match_the_glyphs(dd_test* t)
{
	static const uint32_t offsets[4] = {0, 1, 2, 3};
	text_fixture f;
	const draw_text_layout* layout;
	int32_t xs[4] = {-1, -1, -1, -1};
	uint32_t offset = 99;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_caret_xs(layout, ld_view_u32_make(offsets, 4), ld_slice_i32_make(xs, 4)));
	DD_EXPECT(t, xs[0] == 0 && xs[1] == 8 && xs[2] == 16 && xs[3] == 24);
	DD_EXPECT_OK(t, draw_text_hit(layout, draw_test_pointf(9.0f, 8.0f), &offset));
	DD_EXPECT_EQ_U64(t, 1, offset);
	DD_EXPECT_OK(t, draw_text_hit(layout, draw_test_pointf(100.0f, 8.0f), &offset));
	DD_EXPECT_EQ_U64(t, 3, offset);
	fixture_free(&f);
}

static void aligns_within_a_width_and_centres_in_a_height(dd_test* t)
{
	text_fixture f;
	draw_font font;
	const draw_text_layout* centred;
	const draw_text_layout* far;
	const draw_text_layout* tall;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	centred = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE_CENTRE, "abc", 40, 0);
	far = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE_FAR, "abc", 40, 0);
	tall = fixture_build(&f, font, DRAW_TEXT_MULTILINE, "abc", 100, 40);
	if (DD_EXPECT(t, centred->glyphs.len > 0 && far->glyphs.len > 0 && tall->glyphs.len > 0))
	{
		/* (40 - 24) / 2 in; 40 - 24 in; one line centred in 40 sits 12 down, its baseline 13 below that. */
		DD_EXPECT_EQ_I64(t, 8, (int32_t)centred->glyphs.p[0].x);
		DD_EXPECT_EQ_I64(t, 16, (int32_t)far->glyphs.p[0].x);
		DD_EXPECT_EQ_I64(t, 25, (int32_t)tall->glyphs.p[0].y);
	}
	fixture_free(&f);
}

static void layouts_outlive_the_caches_generations(dd_test* t)
{
	text_fixture f;
	draw_font font;
	const draw_text_layout* held;
	uint64_t hash;
	size_t glyphs;
	if (!fixture_make(t, &f, 16, 16))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	held = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	hash = held->hash;
	glyphs = held->glyphs.len;
	for (int i = 0; i < 40; ++i)
	{
		char s[16];
		(void)snprintf(s, sizeof s, "s%d", i);
		(void)fixture_measure(&f, font, DRAW_TEXT_MULTILINE, s, 100, 0);
	}
	DD_EXPECT_EQ_U64(t, hash, held->hash);
	DD_EXPECT_EQ_U64(t, glyphs, held->glyphs.len);
	if (DD_EXPECT(t, held->glyphs.len > 1))
	{
		DD_EXPECT_EQ_I64(t, 8, (int32_t)held->glyphs.p[1].x);
	}
	DD_EXPECT_EQ_U64(t, hash, fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0)->hash);
	fixture_free(&f);
}

static void layouts_table_refs_and_equality(dd_test* t)
{
	text_fixture f;
	draw_font font;
	draw_text_layouts table;
	draw_text_layout_ref a;
	draw_text_layout_ref b;
	draw_text_layout_ref c;
	const draw_text_layout* abc;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	memset(&table, 0, sizeof table);
	font = fixture_font(&f, 16.0f, "Test Sans");
	abc = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_layouts_add(&table, &f.arena, abc, &a));
	DD_EXPECT_OK(t, draw_text_layouts_add(&table, &f.arena,
	                                      fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0), &b));
	DD_EXPECT_OK(t, draw_text_layouts_add(&table, &f.arena,
	                                      fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abd", INT32_MAX, 0), &c));
	DD_EXPECT_EQ_U64(t, 3, table.count);
	DD_EXPECT(t, draw_text_layouts_get(&table, a) == abc);
	DD_EXPECT(t, draw_text_layouts_equal(&table, a, &table, b));
	DD_EXPECT(t, !draw_text_layouts_equal(&table, a, &table, c));
	draw_text_layouts_clear(&table);
	DD_EXPECT(t, draw_text_layouts_get(&table, a) == NULL);
	DD_EXPECT(t, !draw_text_layouts_equal(&table, a, &table, b));
	fixture_free(&f);
}

static void glyph_quads_place_each_glyph_at_its_pen(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* layout;
	draw_glyph_quad quads[3];
	draw_glyph_quad short_quads[1];
	size_t count = 0;
	size_t needed = 0;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 32, 64, 64, 32))
	{
		fixture_free(&f);
		return;
	}
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, layout));
	DD_EXPECT_OK(t, draw_text_glyph_quads(layout, f.atlas, draw_test_point(10, 20), black(), no_highlights(),
	                                      (draw_glyph_quad_slice){quads, 3}, &count));
	if (DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT(t, quads[0].dst.left == 10 && quads[0].dst.top == 20);
		DD_EXPECT(t, quads[1].dst.left == 18 && quads[2].dst.left == 26);
		DD_EXPECT(t, quads[0].dst.right == 18 && quads[0].dst.bottom == 36);
	}
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 draw_text_glyph_quads(layout, f.atlas, draw_test_point(0, 0), black(), no_highlights(),
	                                       (draw_glyph_quad_slice){short_quads, 1}, &needed));
	DD_EXPECT_EQ_U64(t, 3, needed);
	fixture_free(&f);
}

static void highlights_recolour_the_glyphs_they_cover(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* layout;
	draw_text_highlight highlight;
	draw_highlight_view highlights;
	draw_glyph_quad quads[3];
	size_t count = 0;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 32, 64, 64, 32))
	{
		fixture_free(&f);
		return;
	}
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, layout));
	highlight.offset = 1;
	highlight.length = 1;
	highlight.colour = draw_test_color(1, 0, 0, 1);
	highlights.p = &highlight;
	highlights.len = 1;
	DD_EXPECT_OK(t, draw_text_glyph_quads(layout, f.atlas, draw_test_point(0, 0), draw_test_color(0, 0, 1, 1),
	                                      highlights, (draw_glyph_quad_slice){quads, 3}, &count));
	if (DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT_NEAR(t, 1.0, (double)quads[0].colour.b, 1e-6);
		DD_EXPECT_NEAR(t, 1.0, (double)quads[1].colour.r, 1e-6);
		DD_EXPECT_NEAR(t, 0.0, (double)quads[1].colour.b, 1e-6);
	}
	fixture_free(&f);
}

static void falls_back_to_a_face_for_what_the_base_lacks(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* layout;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE,
	                       "a\xE4\xB8\xAD"
	                       "b",
	                       INT32_MAX, 0);
	if (DD_EXPECT_EQ_U64(t, 3, layout->glyphs.len))
	{
		DD_EXPECT(t, layout->glyphs.p[0].face != layout->glyphs.p[1].face);
		DD_EXPECT(t, layout->glyphs.p[2].face == layout->glyphs.p[0].face);
		/* The fallback glyph advances one em. */
		DD_EXPECT_EQ_I64(t, 24, (int32_t)layout->glyphs.p[2].x);
	}
	fixture_free(&f);
}

static void lays_out_spans_in_two_fonts_in_order(dd_test* t)
{
	text_fixture f;
	draw_text_run runs[2];
	draw_text_run_view view;
	const draw_text_layout* layout = NULL;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	runs[0].begin = 0;
	runs[0].end = 1;
	runs[0].font = fixture_font(&f, 16.0f, "Test Sans");
	runs[1].begin = 1;
	runs[1].end = 3;
	runs[1].font = fixture_font(&f, 8.0f, "Test Sans");
	view.p = runs;
	view.len = 2;
	DD_EXPECT_OK(t, draw_text_layout_build_runs(f.cache, &f.arena, view, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("abc"),
	                                            INT32_MAX, 0, &layout));
	if (DD_EXPECT(t, layout != NULL && layout->glyphs.len == 3))
	{
		DD_EXPECT_EQ_I64(t, 8, (int32_t)layout->glyphs.p[1].x);
		DD_EXPECT_EQ_I64(t, 12, (int32_t)layout->glyphs.p[2].x);
	}
	fixture_free(&f);
}

static void resolves_css_family_lists(dd_test* t)
{
	text_fixture f;
	char out[64];
	size_t len = 0;
	bool installed = false;
	dd_slice_u8 room = dd_slice_u8_make((uint8_t*)out, sizeof out);
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("Nope, monospace"), room, &len));
	expect_string(t, "Test Mono", out, len);
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("'Test Sans', serif"), room, &len));
	expect_string(t, "Test Sans", out, len);
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("Missing"), room, &len));
	expect_string(t, "Test Sans", out, len);
	DD_EXPECT_OK(t, draw_font_family_installed(f.cache, dd_string_cstr("test mono"), &installed));
	DD_EXPECT(t, installed);
	DD_EXPECT_OK(t, draw_font_family_installed(f.cache, dd_string_cstr("Missing"), &installed));
	DD_EXPECT(t, !installed);
	/* A short out is refused with the length needed, and nothing written. */
	memset(out, '#', sizeof out);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 draw_font_family_resolve(f.cache, dd_string_cstr("monospace"), dd_slice_u8_make((uint8_t*)out, 4),
	                                          &len));
	DD_EXPECT_EQ_U64(t, 9, len);
	DD_EXPECT(t, out[0] == '#');
	fixture_free(&f);
}

/* CSS generic names are keywords, so they match whatever their case. */
static void generic_families_ignore_case(dd_test* t)
{
	text_fixture f;
	char out[64];
	size_t len = 0;
	dd_slice_u8 room = dd_slice_u8_make((uint8_t*)out, sizeof out);
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("Monospace"), room, &len));
	expect_string(t, "Test Mono", out, len);
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("Consolas, Monospace"), room, &len));
	expect_string(t, "Test Mono", out, len);
	DD_EXPECT_OK(t, draw_font_family_resolve(f.cache, dd_string_cstr("SANS-SERIF"), room, &len));
	expect_string(t, "Test Sans", out, len);
	fixture_free(&f);
}

static void cache_refuses_past_its_font_limit(dd_test* t)
{
	text_fixture f;
	draw_font_desc desc;
	draw_font out = 0;
	if (!fixture_make(t, &f, 16, 1))
	{
		fixture_free(&f);
		return;
	}
	(void)fixture_font(&f, 16.0f, "Test Sans");
	memset(&desc, 0, sizeof desc);
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 20.0f;
	desc.weight = 400;
	DD_EXPECT_STATUS(t, DD_LIMIT, draw_font_make(f.cache, &desc, &out));
	/* A family past 255 bytes and a size not above zero are refused. */
	desc.size = 0.0f;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_font_make(f.cache, &desc, &out));
	fixture_free(&f);
}

/* ---- The icon font, through a host that counts its calls --------------------------------------------------------- */

typedef struct counting_host
{
	draw_text_host host;
	draw_text_host inner;
	int faces;
	int layouts;
	int icons;
	int glyphs;
} counting_host;

static draw_face counting_face_open(void* ctx, const draw_face_desc* desc)
{
	counting_host* c = (counting_host*)ctx;
	c->faces += 1;
	return c->inner.face_open(c->inner.ctx, desc);
}

static dd_status counting_face_metrics(void* ctx, draw_face face, draw_face_metrics* out)
{
	counting_host* c = (counting_host*)ctx;
	return c->inner.face_metrics(c->inner.ctx, face, out);
}

static dd_status counting_layout(void* ctx, const draw_text_request* request, draw_layout_out* out)
{
	counting_host* c = (counting_host*)ctx;
	c->layouts += 1;
	return c->inner.layout(c->inner.ctx, request, out);
}

static dd_status counting_breaks(void* ctx, dd_string text, dd_slice_u32 out, size_t* count)
{
	counting_host* c = (counting_host*)ctx;
	return c->inner.breaks(c->inner.ctx, text, out, count);
}

static dd_status counting_glyph(void* ctx, draw_face face, uint32_t glyph, draw_glyph_raster* out)
{
	counting_host* c = (counting_host*)ctx;
	c->glyphs += 1;
	return c->inner.glyph(c->inner.ctx, face, glyph, out);
}

static dd_status counting_installed(void* ctx, dd_string name, dd_slice_u8 out, size_t* len)
{
	counting_host* c = (counting_host*)ctx;
	return c->inner.installed_family(c->inner.ctx, name, out, len);
}

static dd_status counting_generic(void* ctx, dd_string generic, dd_slice_u8 out, size_t* len)
{
	counting_host* c = (counting_host*)ctx;
	return c->inner.generic_family(c->inner.ctx, generic, out, len);
}

static dd_status counting_icon_font(void* ctx, dd_view_u8 bytes, dd_string family)
{
	counting_host* c = (counting_host*)ctx;
	(void)bytes;
	(void)family;
	c->icons += 1;
	return DD_OK;
}

static void counting_host_init(counting_host* c)
{
	memset(c, 0, sizeof *c);
	c->inner = draw_test_host();
	c->host.ctx = c;
	c->host.face_open = counting_face_open;
	c->host.face_metrics = counting_face_metrics;
	c->host.layout = counting_layout;
	c->host.breaks = counting_breaks;
	c->host.glyph = counting_glyph;
	c->host.installed_family = counting_installed;
	c->host.generic_family = counting_generic;
	c->host.icon_font = counting_icon_font;
}

static void icon_font_reopens_faces_and_forgets_layouts(dd_test* t)
{
	counting_host counting;
	draw_text_cache_config config;
	draw_text_cache* cache = NULL;
	draw_font_desc desc;
	draw_font font = 0;
	ld_size first;
	ld_size again;
	ld_size after;
	int layouts;
	counting_host_init(&counting);
	memset(&config, 0, sizeof config);
	config.fonts = 4;
	config.entries = 64;
	config.arena_bytes = 65536;
	config.scratch_glyphs = 1024;
	config.scratch_lines = 64;
	if (!DD_EXPECT_OK(t, draw_text_cache_create(&counting.host, &config, t->alloc, &cache)))
	{
		return;
	}
	memset(&desc, 0, sizeof desc);
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 16.0f;
	desc.weight = 400;
	DD_EXPECT_OK(t, draw_font_make(cache, &desc, &font));
	DD_EXPECT_OK(t,
	             draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("icons"), INT32_MAX, 0, &first));
	DD_EXPECT_EQ_I64(t, 1, counting.faces);
	layouts = counting.layouts;
	DD_EXPECT(t, layouts > 0);
	DD_EXPECT_OK(t,
	             draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("icons"), INT32_MAX, 0, &again));
	DD_EXPECT_EQ_I64(t, layouts, counting.layouts);
	DD_EXPECT_OK(t, draw_text_icon_font(cache, dd_view_u8_make(NULL, 0), dd_string_cstr("Test Icons")));
	DD_EXPECT_EQ_I64(t, 1, counting.icons);
	DD_EXPECT_OK(t,
	             draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("icons"), INT32_MAX, 0, &after));
	DD_EXPECT_EQ_I64(t, 2, counting.faces);
	DD_EXPECT(t, counting.layouts > layouts);
	DD_EXPECT_EQ_I64(t, first.width, after.width);
	draw_text_cache_destroy(cache, t->alloc);
}

/* The fixed host has no icon font: the cache says so. */
static void icon_font_is_unsupported_without_one(dd_test* t)
{
	text_fixture f;
	if (!fixture_make(t, &f, 64, 4))
	{
		fixture_free(&f);
		return;
	}
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 draw_text_icon_font(f.cache, dd_view_u8_make(NULL, 0), dd_string_cstr("Icons")));
	fixture_free(&f);
}

/* ---- The atlas -------------------------------------------------------------------------------------------------- */

static bool same_place(draw_atlas_slot a, draw_atlas_slot b)
{
	return a.page == b.page && a.rect.left == b.rect.left && a.rect.top == b.rect.top && a.rect.right == b.rect.right &&
	       a.rect.bottom == b.rect.bottom;
}

static void atlas_packs_glyphs_on_shelves_and_grows_its_page(dd_test* t)
{
	enum
	{
		MAX_RECTS = 32
	};
	text_fixture f;
	const draw_text_layout* layout;
	dd_image_view page;
	ld_rect rects[MAX_RECTS];
	size_t n = 0;
	uint64_t epoch;
	bool disjoint = true;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 32, 256, 256, 32))
	{
		fixture_free(&f);
		return;
	}
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE,
	                       "abcdefghijklmnopqrstuvwxyz", INT32_MAX, 0);
	epoch = draw_atlas_epoch(f.atlas);
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, layout));
	DD_EXPECT(t, draw_atlas_epoch(f.atlas) > epoch);
	DD_EXPECT_OK(t, draw_atlas_page(f.atlas, DRAW_GLYPH_COVERAGE, 0, &page));
	/* The page grew to hold 26 glyphs of 8 by 16; pages are upright grey. */
	DD_EXPECT(t, page.width >= 128 && page.format == DD_PIXEL_GRAY8 && page.orientation == DD_ORIENTATION_TOP_LEFT);
	/* No colour pages where the atlas keeps none. */
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, draw_atlas_page(f.atlas, DRAW_GLYPH_COLOUR, 0, &page));
	for (size_t i = 0; i < layout->glyphs.len && n < MAX_RECTS; ++i)
	{
		draw_atlas_slot slot;
		if (DD_EXPECT_OK(t, draw_atlas_find(f.atlas, layout->glyphs.p[i].face, layout->glyphs.p[i].glyph, &slot)))
		{
			rects[n++] = slot.rect;
		}
	}
	for (size_t i = 0; i < n; ++i)
	{
		for (size_t j = i + 1; j < n; ++j)
		{
			disjoint = disjoint && !ld_rect_intersects(rects[i], rects[j]);
		}
	}
	DD_EXPECT(t, disjoint);
	/* What was written is dirty until taken. */
	DD_EXPECT(t, !ld_rect_is_empty(draw_atlas_take_dirty(f.atlas, DRAW_GLYPH_COVERAGE, 0)));
	DD_EXPECT(t, ld_rect_is_empty(draw_atlas_take_dirty(f.atlas, DRAW_GLYPH_COVERAGE, 0)));
	fixture_free(&f);
}

/* The bytes an allocator has out, and the largest request it grants. */
typedef struct counting_alloc
{
	dd_allocator base;
	const dd_allocator* to;
	size_t live;
	size_t largest;
} counting_alloc;

static void* counting_take(void* ctx, size_t size)
{
	counting_alloc* c = (counting_alloc*)ctx;
	void* p = size <= c->largest ? dd_alloc(c->to, size) : NULL;
	c->live += p != NULL ? size : 0;
	return p;
}

static void counting_give(void* ctx, void* p, size_t size)
{
	counting_alloc* c = (counting_alloc*)ctx;
	c->live -= p != NULL ? size : 0;
	dd_free(c->to, p, size);
}

/* Whether each glyph of layout has the host's pixels, so a page that moved kept what was packed in it. */
static bool atlas_pixels_match(text_fixture* f, const draw_atlas* atlas, const draw_text_layout* layout)
{
	uint8_t pixels[32 * 32 * 4];
	bool same = true;
	for (size_t i = 0; i < layout->glyphs.len; ++i)
	{
		draw_atlas_slot slot;
		dd_image_view page;
		draw_glyph_raster raster;
		memset(&raster, 0, sizeof raster);
		raster.pixels = dd_slice_u8_make(pixels, sizeof pixels);
		if (draw_atlas_find(atlas, layout->glyphs.p[i].face, layout->glyphs.p[i].glyph, &slot) != DD_OK ||
		    f->host.glyph(f->host.ctx, layout->glyphs.p[i].face, layout->glyphs.p[i].glyph, &raster) != DD_OK ||
		    draw_atlas_page(atlas, slot.format, slot.page, &page) != DD_OK)
		{
			return false;
		}
		for (int32_t y = 0; y < raster.height; ++y)
		{
			same = same && memcmp(page.pixels + (slot.rect.top + y) * page.stride + slot.rect.left,
			                      pixels + (size_t)y * (size_t)raster.width, (size_t)raster.width) == 0;
		}
	}
	return same;
}

/* An atlas from an allocator holds each page at the side it has reached, keeps the glyphs of a page it moves, and gives
   everything back. */
static void atlas_takes_memory_as_its_pages_grow(dd_test* t)
{
	text_fixture f;
	draw_atlas_config config;
	draw_atlas* atlas = NULL;
	const draw_text_layout* layout;
	counting_alloc counting;
	dd_image_view page;
	size_t start;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	counting.base = (dd_allocator){counting_take, counting_give, &counting};
	counting.to = t->alloc;
	counting.live = 0;
	counting.largest = SIZE_MAX;
	memset(&config, 0, sizeof config);
	config.initial_side = 32;
	config.max_side = 1024;
	config.max_glyph_side = 32;
	config.entries = 64;
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE,
	                       "abcdefghijklmnopqrstuvwxyz", INT32_MAX, 0);
	if (DD_EXPECT_OK(t, draw_atlas_create(&f.host, &config, &counting.base, &atlas)))
	{
		start = counting.live;
		DD_EXPECT(t, start < draw_atlas_size(&config) / 8);
		DD_EXPECT_OK(t, draw_text_resolve(atlas, layout));
		DD_EXPECT_OK(t, draw_atlas_page(atlas, DRAW_GLYPH_COVERAGE, 0, &page));
		DD_EXPECT(t, page.width > 32 && page.width < 1024);
		DD_EXPECT_EQ_U64(t, start - (size_t)32 * 32 + (size_t)page.width * (size_t)page.height, counting.live);
		DD_EXPECT(t, atlas_pixels_match(&f, atlas, layout));
	}
	draw_atlas_destroy(atlas, &counting.base);
	DD_EXPECT_EQ_U64(t, 0, counting.live);
	fixture_free(&f);
}

/* A page the allocator will not grow is full at the side it has: its generation is retired and glyphs go on drawing. */
static void atlas_goes_on_when_a_page_cannot_grow(dd_test* t)
{
	text_fixture f;
	draw_atlas_config config;
	draw_atlas* atlas = NULL;
	const draw_text_layout* first;
	const draw_text_layout* second;
	counting_alloc counting;
	draw_font font;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	counting.base = (dd_allocator){counting_take, counting_give, &counting};
	counting.to = t->alloc;
	counting.live = 0;
	counting.largest = SIZE_MAX;
	memset(&config, 0, sizeof config);
	config.initial_side = 32;
	config.max_side = 64;
	config.max_glyph_side = 32;
	config.entries = 64;
	font = fixture_font(&f, 16.0f, "Test Sans");
	first = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abcdefghijkl", INT32_MAX, 0);
	second = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "mnop", INT32_MAX, 0);
	if (DD_EXPECT_OK(t, draw_atlas_create(&f.host, &config, &counting.base, &atlas)))
	{
		counting.largest = 0;
		DD_EXPECT_STATUS(t, DD_LIMIT, draw_text_resolve(atlas, first));
		draw_atlas_frame_begin(atlas);
		DD_EXPECT_OK(t, draw_text_resolve(atlas, second));
		DD_EXPECT(t, atlas_pixels_match(&f, atlas, second));
		counting.largest = SIZE_MAX;
	}
	draw_atlas_destroy(atlas, &counting.base);
	fixture_free(&f);
}

static void atlas_keeps_a_frame_and_retires_the_older_generation_whole(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* first;
	const draw_text_layout* second;
	draw_font font;
	draw_atlas_slot slot;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 64, 64, 16, 32))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	first = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abcdefghijkl", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, first));
	draw_atlas_frame_begin(f.atlas);
	second = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "mnopqrstuvwx", INT32_MAX, 0);
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, second));
	if (DD_EXPECT(t, first->glyphs.len > 0 && second->glyphs.len > 0))
	{
		DD_EXPECT_OK(t, draw_atlas_find(f.atlas, first->glyphs.p[0].face, first->glyphs.p[0].glyph, &slot));
		DD_EXPECT_EQ_U64(t, 0, slot.page);
		draw_atlas_frame_begin(f.atlas);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND,
		                 draw_atlas_find(f.atlas, first->glyphs.p[0].face, first->glyphs.p[0].glyph, &slot));
		DD_EXPECT_OK(t, draw_atlas_find(f.atlas, second->glyphs.p[0].face, second->glyphs.p[0].glyph, &slot));
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_atlas_find(f.atlas, 0, 1, &slot));
	fixture_free(&f);
}

static void atlas_refuses_a_glyph_past_its_largest_size(dd_test* t)
{
	text_fixture f;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 32, 64, 64, 32))
	{
		fixture_free(&f);
		return;
	}
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 draw_text_resolve(f.atlas, fixture_build(&f, fixture_font(&f, 400.0f, "Test Sans"),
	                                                          DRAW_TEXT_SINGLE_LINE, "W", INT32_MAX, 0)));
	fixture_free(&f);
}

/* A glyph past the largest size is remembered: the host is not asked again, in this frame or the next, and find
   answers it as a glyph that draws nothing, so a text holding it can be culled. */
static void atlas_remembers_a_glyph_it_refuses(dd_test* t)
{
	text_fixture f;
	counting_host counting;
	draw_atlas_config config;
	draw_atlas* atlas = NULL;
	const draw_text_layout* layout;
	draw_atlas_slot slot;
	int asked;
	if (!fixture_make(t, &f, 256, 16))
	{
		fixture_free(&f);
		return;
	}
	counting_host_init(&counting);
	memset(&config, 0, sizeof config);
	config.initial_side = 32;
	config.max_side = 64;
	config.max_glyph_side = 32;
	config.entries = 64;
	layout = fixture_build(&f, fixture_font(&f, 400.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE, "WW", INT32_MAX, 0);
	if (DD_EXPECT_OK(t, draw_atlas_create(&counting.host, &config, t->alloc, &atlas)) &&
	    DD_EXPECT(t, layout->glyphs.len == 2))
	{
		DD_EXPECT_STATUS(t, DD_LIMIT, draw_text_resolve(atlas, layout));
		asked = counting.glyphs;
		DD_EXPECT(t, asked <= 1);
		draw_atlas_frame_begin(atlas);
		DD_EXPECT_STATUS(t, DD_LIMIT, draw_text_resolve(atlas, layout));
		DD_EXPECT_EQ_U64(t, (uint64_t)asked, (uint64_t)counting.glyphs);
		DD_EXPECT_OK(t, draw_atlas_find(atlas, layout->glyphs.p[0].face, layout->glyphs.p[0].glyph, &slot));
		DD_EXPECT(t, ld_rect_is_empty(slot.rect));
	}
	draw_atlas_destroy(atlas, t->alloc);
	fixture_free(&f);
}

/* A frame whose glyphs need more than one generation does not retire a generation on every frame: the one that filled
   in the frame it began is held, so its glyphs stay where they are rather than being copied forward and dropped. */
static void atlas_holds_a_generation_a_frame_overfills(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* layout;
	uint64_t start;
	uint32_t rotations = 0;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 64, 64, 16, 32))
	{
		fixture_free(&f);
		return;
	}
	/* Twenty distinct glyphs against twelve entries a generation. */
	layout = fixture_build(&f, fixture_font(&f, 16.0f, "Test Sans"), DRAW_TEXT_SINGLE_LINE, "abcdefghijklmnopqrst",
	                       INT32_MAX, 0);
	(void)draw_text_resolve(f.atlas, layout);
	for (int i = 0; i < 32; ++i)
	{
		start = draw_atlas_epoch(f.atlas);
		draw_atlas_frame_begin(f.atlas);
		rotations += draw_atlas_epoch(f.atlas) != start ? 1u : 0u;
		(void)draw_text_resolve(f.atlas, layout);
	}
	DD_EXPECT(t, rotations >= 1 && rotations <= 8);
	fixture_free(&f);
}

static void atlas_forgets_its_glyphs_and_packs_again_from_the_start(dd_test* t)
{
	text_fixture f;
	draw_font font;
	const draw_text_layout* first;
	const draw_text_layout* second;
	draw_atlas_slot first_slot;
	draw_atlas_slot gone;
	draw_atlas_slot restarted;
	uint64_t epoch;
	if (!fixture_make(t, &f, 256, 16) || !fixture_atlas(&f, 64, 128, 64, 32))
	{
		fixture_free(&f);
		return;
	}
	font = fixture_font(&f, 16.0f, "Test Sans");
	first = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "abc", INT32_MAX, 0);
	second = fixture_build(&f, font, DRAW_TEXT_SINGLE_LINE, "xyz", INT32_MAX, 0);
	if (!DD_EXPECT(t, first->glyphs.len > 0 && second->glyphs.len > 0))
	{
		fixture_free(&f);
		return;
	}
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, first));
	DD_EXPECT_OK(t, draw_atlas_find(f.atlas, first->glyphs.p[0].face, first->glyphs.p[0].glyph, &first_slot));
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, second));
	epoch = draw_atlas_epoch(f.atlas);
	draw_atlas_forget(f.atlas);
	DD_EXPECT(t, draw_atlas_epoch(f.atlas) > epoch);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 draw_atlas_find(f.atlas, first->glyphs.p[0].face, first->glyphs.p[0].glyph, &gone));
	/* The next glyphs are packed from the start of the page, so the first takes the slot the first glyph had. */
	DD_EXPECT_OK(t, draw_text_resolve(f.atlas, second));
	DD_EXPECT_OK(t, draw_atlas_find(f.atlas, second->glyphs.p[0].face, second->glyphs.p[0].glyph, &restarted));
	DD_EXPECT(t, same_place(restarted, first_slot));
	fixture_free(&f);
}

/* ---- Blocks and allocators -------------------------------------------------------------------------------------- */

/* A cache and an atlas in blocks the caller owns, sized by their configurations; a short block and a refused
   configuration are refused. */
static void cache_and_atlas_live_in_blocks_their_size_gives(dd_test* t)
{
	draw_text_host host = draw_test_host();
	draw_text_cache_config config;
	draw_atlas_config atlas_config;
	draw_text_cache* cache = NULL;
	draw_atlas* atlas = NULL;
	size_t cache_size;
	size_t atlas_size;
	uint8_t* cache_block;
	uint8_t* atlas_block;
	draw_font font = 0;
	draw_font_desc desc;
	ld_size size;
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	config.fonts = 2;
	config.entries = 16;
	config.arena_bytes = 4096;
	config.scratch_glyphs = 64;
	config.scratch_lines = 8;
	atlas_config.max_side = 64;
	atlas_config.max_glyph_side = 32;
	atlas_config.entries = 16;
	cache_size = draw_text_cache_size(&config);
	atlas_size = draw_atlas_size(&atlas_config);
	DD_EXPECT(t, cache_size > 0 && atlas_size > 0);
	config.entries = 17;
	DD_EXPECT_EQ_U64(t, 0, draw_text_cache_size(&config));
	config.entries = 16;
	atlas_config.max_side = 5000;
	DD_EXPECT_EQ_U64(t, 0, draw_atlas_size(&atlas_config));
	atlas_config.max_side = 64;
	cache_block = (uint8_t*)dd_alloc(t->alloc, cache_size);
	atlas_block = (uint8_t*)dd_alloc(t->alloc, atlas_size);
	if (DD_EXPECT(t, cache_block != NULL && atlas_block != NULL))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 draw_text_cache_init(dd_slice_u8_make(cache_block, cache_size - 1), &host, &config, &cache));
		DD_EXPECT_OK(t, draw_text_cache_init(dd_slice_u8_make(cache_block, cache_size), &host, &config, &cache));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 draw_atlas_init(dd_slice_u8_make(atlas_block, atlas_size - 1), &host, &atlas_config, &atlas));
		DD_EXPECT_OK(t, draw_atlas_init(dd_slice_u8_make(atlas_block, atlas_size), &host, &atlas_config, &atlas));
		memset(&desc, 0, sizeof desc);
		desc.family = dd_string_cstr("Test Sans");
		desc.size = 16.0f;
		DD_EXPECT_OK(t, draw_font_make(cache, &desc, &font));
		DD_EXPECT_OK(t,
		             draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, dd_string_cstr("abc"), INT32_MAX, 0, &size));
		DD_EXPECT_EQ_I64(t, 24, size.width);
	}
	dd_free(t->alloc, atlas_block, atlas_size);
	dd_free(t->alloc, cache_block, cache_size);
}

/* A cache, an atlas and a layout in an arena from an allocator that refuses: each refusal fails, leaving nothing. */
static dd_status text_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	draw_text_host host = draw_test_host();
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
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	config.fonts = 2;
	config.entries = 16;
	config.arena_bytes = 4096;
	config.scratch_glyphs = 64;
	config.scratch_lines = 8;
	atlas_config.max_side = 64;
	atlas_config.max_glyph_side = 16;
	atlas_config.initial_side = 16; /* so the text's glyphs make the page grow */
	/* Three quarters of the entries per generation: 24, for the text's 13 glyphs, the space among them. */
	atlas_config.entries = 32;
	s = draw_text_cache_create(&host, &config, alloc, &cache);
	if (s != DD_OK)
	{
		return s;
	}
	s = draw_atlas_create(&host, &atlas_config, alloc, &atlas);
	if (s != DD_OK)
	{
		draw_text_cache_destroy(cache, alloc);
		return s;
	}
	memset(&desc, 0, sizeof desc);
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 16.0f;
	dd_arena_init_growable(&arena, alloc, 64);
	s = draw_font_make(cache, &desc, &font);
	if (s == DD_OK)
	{
		s = draw_text_layout_build(cache, &arena, font, DRAW_TEXT_MULTILINE, dd_string_cstr("some words to lay out"),
		                           64, 0, &layout);
	}
	if (s == DD_OK)
	{
		s = draw_text_resolve(atlas, layout);
	}
	dd_arena_free(&arena);
	draw_atlas_destroy(atlas, alloc);
	draw_text_cache_destroy(cache, alloc);
	return s;
}

static void text_fails_cleanly_when_the_allocator_refuses(dd_test* t)
{
	dd_test_refuse_each(t, text_with, NULL);
}

static const dd_test_case text_cases[] = {
	{"measures_a_single_line_and_reports_the_fonts_metrics", measures_a_single_line_and_reports_the_fonts_metrics},
	{"wraps_at_spaces_within_the_width", wraps_at_spaces_within_the_width},
	{"minimum_width_is_the_widest_unbreakable_run", minimum_width_is_the_widest_unbreakable_run},
	{"carets_and_hit_tests_match_the_glyphs", carets_and_hit_tests_match_the_glyphs},
	{"aligns_within_a_width_and_centres_in_a_height", aligns_within_a_width_and_centres_in_a_height},
	{"layouts_outlive_the_caches_generations", layouts_outlive_the_caches_generations},
	{"layouts_table_refs_and_equality", layouts_table_refs_and_equality},
	{"glyph_quads_place_each_glyph_at_its_pen", glyph_quads_place_each_glyph_at_its_pen},
	{"highlights_recolour_the_glyphs_they_cover", highlights_recolour_the_glyphs_they_cover},
	{"falls_back_to_a_face_for_what_the_base_lacks", falls_back_to_a_face_for_what_the_base_lacks},
	{"lays_out_spans_in_two_fonts_in_order", lays_out_spans_in_two_fonts_in_order},
	{"resolves_css_family_lists", resolves_css_family_lists},
	{"generic_families_ignore_case", generic_families_ignore_case},
	{"cache_refuses_past_its_font_limit", cache_refuses_past_its_font_limit},
	{"icon_font_reopens_faces_and_forgets_layouts", icon_font_reopens_faces_and_forgets_layouts},
	{"icon_font_is_unsupported_without_one", icon_font_is_unsupported_without_one},
	{"atlas_packs_glyphs_on_shelves_and_grows_its_page", atlas_packs_glyphs_on_shelves_and_grows_its_page},
	{"atlas_takes_memory_as_its_pages_grow", atlas_takes_memory_as_its_pages_grow},
	{"atlas_goes_on_when_a_page_cannot_grow", atlas_goes_on_when_a_page_cannot_grow},
	{"atlas_keeps_a_frame_and_retires_the_older_generation_whole",
     atlas_keeps_a_frame_and_retires_the_older_generation_whole},
	{"atlas_refuses_a_glyph_past_its_largest_size", atlas_refuses_a_glyph_past_its_largest_size},
	{"atlas_remembers_a_glyph_it_refuses", atlas_remembers_a_glyph_it_refuses},
	{"atlas_holds_a_generation_a_frame_overfills", atlas_holds_a_generation_a_frame_overfills},
	{"atlas_forgets_its_glyphs_and_packs_again_from_the_start",
     atlas_forgets_its_glyphs_and_packs_again_from_the_start},
	{"cache_and_atlas_live_in_blocks_their_size_gives", cache_and_atlas_live_in_blocks_their_size_gives},
	{"text_fails_cleanly_when_the_allocator_refuses", text_fails_cleanly_when_the_allocator_refuses},
};

const dd_test_suite draw_text_suite = {"draw.text", text_cases, sizeof text_cases / sizeof text_cases[0]};

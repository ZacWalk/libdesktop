// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the benchmark's scenes as a smoke suite: an application's chrome, a file table, a document, photographs,
// charts, translucent overlays, a video frame and a small repaint, each recorded once and drawn small through the
// rasteriser, which must draw it, and draw the same pixels spread over a dispatch as on one worker. The timings the
// benchmark took belong to a profiling build, not to the tests.

#include "draw_tests.h"

#include <stdio.h>
#include <string.h>

enum
{
	BENCH_W = 320,
	BENCH_H = 180
};

static const char* const bench_words[12] = {"lorem", "ipsum",  "dolor", "sit",    "amet",   "consectetur",
                                            "elit",  "tempor", "magna", "aliqua", "veniam", "nostrud"};

/* The deterministic inputs the scenes vary by. */
typedef struct bench_rng
{
	uint32_t state;
} bench_rng;

static uint32_t bench_next(bench_rng* r)
{
	r->state ^= r->state << 13;
	r->state ^= r->state >> 17;
	r->state ^= r->state << 5;
	return r->state;
}

static int32_t bench_range(bench_rng* r, int32_t lo, int32_t hi)
{
	return lo + (int32_t)(bench_next(r) % (uint32_t)(hi - lo));
}

static draw_color rgb(uint32_t value, float a)
{
	return draw_test_color((float)(value >> 16 & 0xffu) / 255.0f, (float)(value >> 8 & 0xffu) / 255.0f,
	                       (float)(value & 0xffu) / 255.0f, a);
}

/* What a scene draws with: the recorder, the text cache and font, the textures, and the arena layouts live in. */
typedef struct bench
{
	dd_test* t;
	draw_text_host host;
	draw_text_cache* cache;
	draw_atlas* atlas;
	draw_textures* textures;
	draw_font font;
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
	bool ok;
} bench;

static void bench_make(dd_test* t, bench* b)
{
	draw_text_cache_config config;
	draw_atlas_config atlas_config;
	draw_textures_config textures_config;
	draw_font_desc desc;
	memset(b, 0, sizeof *b);
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	memset(&desc, 0, sizeof desc);
	b->t = t;
	b->host = draw_test_host();
	config.fonts = 8;
	config.entries = 256;
	config.arena_bytes = 1 << 18;
	config.scratch_glyphs = 2048;
	config.scratch_lines = 256;
	atlas_config.max_side = 512;
	atlas_config.max_glyph_side = 64;
	atlas_config.entries = 1024;
	textures_config.slots = 8;
	textures_config.alloc = t->alloc;
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 11.0f;
	dd_arena_init_growable(&b->arena, t->alloc, 0);
	b->ok = DD_EXPECT_OK(t, draw_text_cache_create(&b->host, &config, t->alloc, &b->cache)) &&
	        DD_EXPECT_OK(t, draw_atlas_create(&b->host, &atlas_config, t->alloc, &b->atlas)) &&
	        DD_EXPECT_OK(t, draw_textures_create(&textures_config, t->alloc, &b->textures)) &&
	        DD_EXPECT_OK(t, draw_font_make(b->cache, &desc, &b->font));
	b->rec = draw_list_begin(&b->list, &b->arena);
}

static void bench_free(bench* b)
{
	dd_arena_free(&b->arena);
	draw_textures_destroy(b->textures, b->t->alloc);
	draw_atlas_destroy(b->atlas, b->t->alloc);
	draw_text_cache_destroy(b->cache, b->t->alloc);
}

static void bench_text(bench* b, const char* text, ld_rect box, draw_text_style style, draw_color colour)
{
	const draw_text_layout* layout = NULL;
	draw_highlight_view none;
	none.p = NULL;
	none.len = 0;
	if (DD_EXPECT_OK(b->t, draw_text_layout_build(b->cache, &b->arena, b->font, style, dd_string_cstr(text),
	                                              box.right - box.left, box.bottom - box.top, &layout)))
	{
		draw_list_text(&b->rec, layout, draw_test_point(box.left, box.top), colour, none);
	}
}

/* A picture of a ramp and rings, as a photograph stands in for one. */
static draw_texture_ref bench_picture(bench* b, uint8_t* pixels, int32_t w, int32_t h)
{
	dd_image_view view;
	draw_texture_ref ref;
	memset(&ref, 0, sizeof ref);
	for (int32_t y = 0; y < h; ++y)
	{
		for (int32_t x = 0; x < w; ++x)
		{
			uint8_t* p = pixels + ((size_t)y * (size_t)w + (size_t)x) * 4;
			const int32_t d = (x - w / 2) * (x - w / 2) + (y - h / 2) * (y - h / 2);
			p[0] = (uint8_t)(x * 255 / w);
			p[1] = (uint8_t)(y * 255 / h);
			p[2] = (uint8_t)((d / 16) & 0xff);
			p[3] = 255;
		}
	}
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = (ptrdiff_t)w * 4;
	view.width = w;
	view.height = h;
	view.format = DD_PIXEL_BGRA8;
	(void)DD_EXPECT_OK(b->t, draw_textures_put(b->textures, view, &ref));
	return ref;
}

/* ---- The scenes ------------------------------------------------------------------------------------------------- */

static void scene_chrome(bench* b)
{
	static const char* const menus[6] = {"File", "Edit", "View", "Go", "Tools", "Help"};
	int32_t x = 6;
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0xf3f3f3, 1.0f));
	draw_list_fill_rect(&b->rec, draw_test_rect(0, 0, BENCH_W, 20), rgb(0xffffff, 1.0f));
	for (size_t i = 0; i < 6; ++i)
	{
		bench_text(b, menus[i], draw_test_rect(x, 3, x + 40, 17), DRAW_TEXT_SINGLE_LINE, rgb(0x1e1e1e, 1.0f));
		x += 44;
	}
	for (int32_t i = 0; i < 8; ++i)
	{
		const ld_rect button = draw_test_rect(6 + i * 30, 24, 32 + i * 30, 46);
		draw_list_fill_rounded_rect(&b->rec, button, 4, rgb(i == 2 ? 0xcce4f7 : 0xfbfbfb, 1.0f));
		draw_list_stroke_rounded_rect(&b->rec, button, 4, 1.0f, rgb(0xd0d0d0, 1.0f));
	}
	draw_list_fill_rect(&b->rec, draw_test_rect(0, 50, 80, BENCH_H - 18), rgb(0xeaeaea, 1.0f));
	draw_list_fill_shadow(&b->rec, draw_test_rect(84, 54, BENCH_W - 4, BENCH_H - 22), 4, 0.25f);
	draw_list_fill_rect(&b->rec, draw_test_rect(0, BENCH_H - 18, BENCH_W, BENCH_H), rgb(0x007acc, 1.0f));
	bench_text(b, "Ready", draw_test_rect(6, BENCH_H - 16, 120, BENCH_H - 2), DRAW_TEXT_SINGLE_LINE,
	           rgb(0xffffff, 1.0f));
}

static void scene_table(bench* b)
{
	static const char* const headings[4] = {"Name", "Size", "Modified", "Type"};
	bench_rng r = {7};
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0xffffff, 1.0f));
	draw_list_fill_rect_gradient(&b->rec, draw_test_rect(0, 0, BENCH_W, 18), rgb(0xf8f8f8, 1.0f), rgb(0xe8e8e8, 1.0f));
	for (int32_t c = 0; c < 4; ++c)
	{
		bench_text(b, headings[c], draw_test_rect(4 + c * 80, 2, 80 + c * 80, 16), DRAW_TEXT_SINGLE_LINE,
		           rgb(0x333333, 1.0f));
	}
	draw_list_clip_push(&b->rec, draw_test_rect(0, 18, BENCH_W, BENCH_H));
	for (int32_t row = 0; row < 12; ++row)
	{
		const int32_t y = 18 + row * 14;
		if (row % 2 == 1)
		{
			draw_list_fill_rect(&b->rec, draw_test_rect(0, y, BENCH_W, y + 14), rgb(0xf5f5f5, 1.0f));
		}
		if (row == 4)
		{
			draw_list_fill_rect(&b->rec, draw_test_rect(0, y, BENCH_W, y + 14), rgb(0x0078d7, 0.25f));
		}
		for (int32_t c = 0; c < 4; ++c)
		{
			bench_text(b, bench_words[(uint32_t)bench_range(&r, 0, 12)],
			           draw_test_rect(4 + c * 80, y + 1, 78 + c * 80, y + 13),
			           c == 1 ? DRAW_TEXT_SINGLE_LINE_FAR : DRAW_TEXT_SINGLE_LINE, rgb(0x1e1e1e, 1.0f));
		}
	}
	draw_list_clip_pop(&b->rec);
}

static void scene_document(bench* b)
{
	char paragraph[512];
	bench_rng r = {11};
	int32_t y = 8;
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0xffffff, 1.0f));
	for (int32_t p = 0; p < 3; ++p)
	{
		size_t len = 0;
		paragraph[0] = '\0';
		for (int32_t w = 0; w < 24; ++w)
		{
			const char* word = bench_words[(uint32_t)bench_range(&r, 0, 12)];
			const int n = snprintf(paragraph + len, sizeof paragraph - len, "%s ", word);
			if (n < 0 || (size_t)n >= sizeof paragraph - len)
			{
				break;
			}
			len += (size_t)n;
		}
		bench_text(b, paragraph, draw_test_rect(8, y, BENCH_W - 8, y + 48), DRAW_TEXT_MULTILINE, rgb(0x202020, 1.0f));
		y += 52;
	}
	draw_list_fill_rect(&b->rec, draw_test_rect(8, 140, BENCH_W - 8, BENCH_H - 4), rgb(0xf3f3f3, 1.0f));
	bench_text(b, "int value = compute(alpha, beta);", draw_test_rect(12, 144, BENCH_W - 12, 158),
	           DRAW_TEXT_SINGLE_LINE, rgb(0x0000c0, 1.0f));
}

static void scene_photographs(bench* b)
{
	static uint8_t pixels[64 * 48 * 4];
	static draw_transform grade;
	const draw_texture_ref ref = bench_picture(b, pixels, 64, 48);
	const draw_quad turned = {{170, 20}, {300, 40}, {290, 150}, {160, 130}};
	draw_transform_identity(&grade);
	grade.saturation = 1.3f;
	grade.has_color_changes = true;
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0x202020, 1.0f));
	draw_list_image(&b->rec, ref, draw_test_rect(10, 10, 150, 115), draw_test_rect(0, 0, 0, 0), 0, 1.0f,
	                DRAW_SAMPLER_BICUBIC);
	draw_list_image(&b->rec, ref, draw_test_rect(10, 120, 50, 150), draw_test_rect(0, 0, 0, 0), 0, 1.0f,
	                DRAW_SAMPLER_BILINEAR);
	draw_list_image(&b->rec, ref, draw_test_rect(60, 120, 70, 128), draw_test_rect(8, 8, 40, 32), 0, 0.8f,
	                DRAW_SAMPLER_POINT);
	draw_list_image_graded(&b->rec, ref, &turned, draw_test_rect(0, 0, 64, 48), 1.0f, DRAW_SAMPLER_BILINEAR, &grade);
}

static void scene_charts(bench* b)
{
	ld_pointf series[40];
	ld_pointf area[42];
	draw_coloured_rect bars[10];
	draw_coloured_rect_view view;
	draw_polygon_style style;
	bench_rng r = {13};
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0xffffff, 1.0f));
	for (int32_t i = 0; i < 40; ++i)
	{
		series[i] = draw_test_pointf(10.0f + (float)i * 7.5f, 60.0f + (float)bench_range(&r, -30, 30));
		area[i] = series[i];
	}
	area[40] = draw_test_pointf(10.0f + 39.0f * 7.5f, 100.0f);
	area[41] = draw_test_pointf(10.0f, 100.0f);
	memset(&style, 0, sizeof style);
	style.fill = draw_paint_linear(draw_test_pointf(0, 20), rgb(0x2b91af, 0.6f), draw_test_pointf(0, 100),
	                               rgb(0x2b91af, 0.0f));
	draw_list_polygon(&b->rec, (draw_pointf_view){area, 42}, &style);
	draw_list_polyline(&b->rec, (draw_pointf_view){series, 40}, 2.0f, rgb(0x2b91af, 1.0f));
	for (int32_t i = 0; i < 10; ++i)
	{
		const int32_t h = bench_range(&r, 10, 60);
		bars[i].rect = draw_test_rect(14 + i * 30, BENCH_H - 8 - h, 36 + i * 30, BENCH_H - 8);
		bars[i].colour = rgb(i % 2 == 0 ? 0xd16969 : 0x6a9955, 1.0f);
	}
	view.p = bars;
	view.len = 10;
	draw_list_bars(&b->rec, view);
	draw_list_fill_ellipse(&b->rec, draw_test_rect(260, 8, 310, 58), rgb(0xffc000, 0.7f));
	draw_list_ellipse(&b->rec, draw_test_rect(260, 8, 310, 58), 2.0f, rgb(0x806000, 1.0f));
}

static void scene_overlays(bench* b)
{
	draw_layer_transform moved = draw_layer_identity();
	moved.offset_x = 12.0f;
	moved.offset_y = 8.0f;
	scene_chrome(b);
	draw_list_layer_push(&b->rec, 0.85f, moved, DRAW_SAMPLER_POINT);
	draw_list_fill_shadow(&b->rec, draw_test_rect(60, 30, 240, 140), 8, 0.4f);
	draw_list_fill_rounded_rect(&b->rec, draw_test_rect(68, 38, 232, 132), 8, rgb(0xffffff, 0.92f));
	bench_text(b, "A translucent dialog over the window", draw_test_rect(78, 48, 222, 100), DRAW_TEXT_MULTILINE,
	           rgb(0x1e1e1e, 1.0f));
	draw_list_layer_pop(&b->rec);
	draw_list_fill_rect(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0x000000, 0.1f));
}

static void scene_video(bench* b)
{
	static uint8_t frame[64 * 36 + 64 * 18];
	dd_image_view view;
	draw_texture_ref ref;
	memset(&ref, 0, sizeof ref);
	for (size_t i = 0; i < 64 * 36; ++i)
	{
		frame[i] = (uint8_t)(16 + (i % 64) * 3);
	}
	for (size_t i = 64 * 36; i < sizeof frame; ++i)
	{
		frame[i] = (uint8_t)(i % 2 == 0 ? 90 : 200);
	}
	memset(&view, 0, sizeof view);
	view.pixels = frame;
	view.stride = 64;
	view.width = 64;
	view.height = 36;
	view.format = DD_PIXEL_NV12;
	view.matrix = DD_YUV_BT709;
	view.limited_range = true;
	(void)DD_EXPECT_OK(b->t, draw_textures_put(b->textures, view, &ref));
	draw_list_clear(&b->rec, draw_test_rect(0, 0, BENCH_W, BENCH_H), rgb(0x000000, 1.0f));
	draw_list_image(&b->rec, ref, draw_test_rect(0, 0, BENCH_W, BENCH_H), draw_test_rect(0, 0, 0, 0), 0, 1.0f,
	                DRAW_SAMPLER_BILINEAR);
	draw_list_fill_rect(&b->rec, draw_test_rect(0, BENCH_H - 20, BENCH_W, BENCH_H), rgb(0x000000, 0.5f));
	draw_list_fill_rect(&b->rec, draw_test_rect(10, BENCH_H - 12, 160, BENCH_H - 8), rgb(0xff0000, 1.0f));
}

typedef void bench_scene_fn(bench* b);

/* Records a scene, draws it once on one worker and once spread over a dispatch four wide, over damage, and checks it
   drew and drew the same both ways. */
static void bench_run(dd_test* t, bench_scene_fn* scene, ld_rect damage)
{
	bench b;
	draw_test_picture one;
	draw_test_picture spread;
	draw_test_picture blank;
	draw_test_dispatch dispatch;
	dd_arena scratch;
	dd_arena workers[4];
	draw_frame frame;
	draw_stats stats;
	bench_make(t, &b);
	if (!b.ok)
	{
		(void)draw_list_end(&b.rec);
		bench_free(&b);
		return;
	}
	scene(&b);
	DD_EXPECT_OK(t, draw_list_end(&b.rec));
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, BENCH_W, BENCH_H, &one) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, BENCH_W, BENCH_H, &spread) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, BENCH_W, BENCH_H, &blank))
	{
		draw_test_picture_free(&spread);
		draw_test_picture_free(&one);
		bench_free(&b);
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	for (size_t i = 0; i < 4; ++i)
	{
		dd_arena_init_growable(&workers[i], t->alloc, 0);
	}
	memset(&frame, 0, sizeof frame);
	frame.target = one.slice;
	frame.damage = damage;
	frame.list = &b.list;
	frame.textures = b.textures;
	frame.atlas = b.atlas;
	frame.cpu = draw_test_cpu();
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, &stats));
	DD_EXPECT(t, stats.commands_replayed > 0);
	DD_EXPECT(t, !draw_test_same_pixels(draw_test_picture_view(&one), draw_test_picture_view(&blank)));
	draw_test_dispatch_init(&dispatch, 4, DRAW_TEST_SCRAMBLED);
	frame.target = spread.slice;
	frame.dispatch = &dispatch.dispatch;
	frame.workers.p = workers;
	frame.workers.len = 4;
	frame.shared_pixels = 1;
	frame.band_rows = 16;
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, &stats));
	DD_EXPECT_EQ_U64(t, 4, stats.workers_used);
	draw_test_expect_same_pixels(t, draw_test_picture_view(&one), draw_test_picture_view(&spread),
	                             "spread over four workers");
	for (size_t i = 0; i < 4; ++i)
	{
		dd_arena_free(&workers[i]);
	}
	dd_arena_free(&scratch);
	draw_test_picture_free(&blank);
	draw_test_picture_free(&spread);
	draw_test_picture_free(&one);
	bench_free(&b);
}

static ld_rect bench_whole(void)
{
	return draw_test_rect(0, 0, BENCH_W, BENCH_H);
}

static void chrome(dd_test* t)
{
	bench_run(t, scene_chrome, bench_whole());
}

static void file_table(dd_test* t)
{
	bench_run(t, scene_table, bench_whole());
}

static void document(dd_test* t)
{
	bench_run(t, scene_document, bench_whole());
}

static void photographs(dd_test* t)
{
	bench_run(t, scene_photographs, bench_whole());
}

static void charts(dd_test* t)
{
	bench_run(t, scene_charts, bench_whole());
}

static void overlays(dd_test* t)
{
	bench_run(t, scene_overlays, bench_whole());
}

static void video_frame(dd_test* t)
{
	bench_run(t, scene_video, bench_whole());
}

/* A small repaint: the chrome's toolbar, its damage alone. */
static void small_repaint(dd_test* t)
{
	bench_run(t, scene_chrome, draw_test_rect(60, 20, 140, 50));
}

static const dd_test_case bench_cases[] = {
	{"chrome", chrome}, {"file_table", file_table}, {"document", document},       {"photographs", photographs},
	{"charts", charts}, {"overlays", overlays},     {"video_frame", video_frame}, {"small_repaint", small_repaint},
};

const dd_test_suite draw_bench_suite = {"draw.bench", bench_cases, sizeof bench_cases / sizeof bench_cases[0]};

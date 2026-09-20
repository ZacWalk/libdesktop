// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the offscreen ui ui's tests run over: the fake host, the window and its pictures, simulated input, the
// recorder, golden pictures and the snapshot (ui_test_support.h).

#include "ui_test_support.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- The fake host -------------------------------------------------------------------------------------------- */

/* Each face's em in pixels at scale 1, by ui_face. */
static const float face_sizes[UI_FACE_COUNT] = {16.0f, 12.0f, 20.0f, 32.0f, 16.0f, 16.0f, 12.0f, 28.0f, 24.0f, 20.0f};

static dd_status host_font(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	ui_test_host* h = (ui_test_host*)ctx;
	draw_font_desc desc;
	float s = scale > 0.0f ? scale : 1.0f;
	float z = zoom != 0 ? (float)zoom / 100.0f : 1.0f;
	if (face >= (uint32_t)UI_FACE_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(&desc, 0, sizeof desc);
	desc.family = face == (uint32_t)UI_FACE_CODE ? dd_string_cstr("Test Mono") : dd_string_cstr("Test Sans");
	desc.size = face_sizes[face] * s * z;
	desc.weight = face == (uint32_t)UI_FACE_TITLE || face >= (uint32_t)UI_FACE_HEADING_1 ? 700 : 400;
	return draw_font_make(h->text, &desc, out);
}

static double host_now(void* ctx)
{
	return ((const ui_test_host*)ctx)->now;
}

static void host_invalidate(void* ctx, ui_window* w)
{
	(void)w;
	((ui_test_host*)ctx)->invalidated += 1;
}

static void host_wake(void* ctx, ui_window* w, double at)
{
	ui_test_host* h = (ui_test_host*)ctx;
	(void)w;
	h->wakes += 1;
	h->wake_at = at;
}

static ui_test_popup* host_popup(ui_test_host* h, uint32_t popup, bool make)
{
	size_t i;
	for (i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (h->popups[i].popup == popup)
		{
			return &h->popups[i];
		}
	}
	if (!make)
	{
		return NULL;
	}
	for (i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (h->popups[i].popup == 0 || !h->popups[i].open)
		{
			memset(&h->popups[i], 0, sizeof h->popups[i]);
			h->popups[i].popup = popup;
			return &h->popups[i];
		}
	}
	return NULL;
}

static dd_status host_popup_open(void* ctx, ui_window* w, uint32_t popup, const ui_popup_desc* desc)
{
	ui_test_host* h = (ui_test_host*)ctx;
	ui_test_popup* p;
	size_t n;
	(void)w;
	if (h->refuse_popups)
	{
		return DD_REFUSED;
	}
	p = host_popup(h, popup, true);
	if (p == NULL)
	{
		return DD_LIMIT;
	}
	p->kind = desc->kind;
	p->flags = desc->flags;
	p->bounds = desc->bounds;
	p->open = true;
	n = desc->title.len < sizeof p->title - 1 ? desc->title.len : sizeof p->title - 1;
	if (n != 0)
	{
		memcpy(p->title, desc->title.p, n);
	}
	p->title[n] = '\0';
	h->popup_opens += 1;
	return DD_OK;
}

static void host_popup_move(void* ctx, ui_window* w, uint32_t popup, ld_rect bounds)
{
	ui_test_popup* p = host_popup((ui_test_host*)ctx, popup, false);
	(void)w;
	if (p != NULL)
	{
		p->bounds = bounds;
	}
}

static void host_popup_close(void* ctx, ui_window* w, uint32_t popup)
{
	ui_test_host* h = (ui_test_host*)ctx;
	ui_test_popup* p = host_popup(h, popup, false);
	(void)w;
	if (p != NULL && p->open)
	{
		p->open = false;
		h->popup_closes += 1;
	}
}

static ld_rect host_work_area(void* ctx, ui_window* w)
{
	ld_rect r;
	(void)ctx;
	(void)w;
	r.left = -10000;
	r.top = -10000;
	r.right = 10000;
	r.bottom = 10000;
	return r;
}

static dd_status host_clipboard_set(void* ctx, dd_string text)
{
	ui_test_host* h = (ui_test_host*)ctx;
	size_t n = text.len < UI_TEST_CLIPBOARD ? text.len : UI_TEST_CLIPBOARD;
	if (n != 0)
	{
		memcpy(h->clipboard, text.p, n);
	}
	h->clipboard_len = n;
	h->clipboard_has = true;
	return DD_OK;
}

static dd_status host_clipboard_get(void* ctx, dd_slice_u8 out, size_t* len)
{
	const ui_test_host* h = (const ui_test_host*)ctx;
	if (!h->clipboard_has)
	{
		*len = 0;
		return DD_NOT_FOUND;
	}
	*len = h->clipboard_len;
	if (out.len < h->clipboard_len)
	{
		return DD_TOO_SMALL;
	}
	if (h->clipboard_len != 0)
	{
		memcpy(out.p, h->clipboard, h->clipboard_len);
	}
	return DD_OK;
}

static void host_cursor(void* ctx, ui_window* w, uint32_t cursor)
{
	(void)w;
	((ui_test_host*)ctx)->cursor = cursor;
}

static void host_ime(void* ctx, ui_window* w, uint32_t surface, ld_rect caret, bool on)
{
	ui_test_host* h = (ui_test_host*)ctx;
	(void)w;
	(void)surface;
	h->ime = caret;
	h->ime_on = on;
}

static dd_status host_drag_out(void* ctx, ui_window* w, dd_string text, dd_view_string paths, uint32_t effects)
{
	(void)w;
	(void)text;
	(void)paths;
	(void)effects;
	((ui_test_host*)ctx)->drags += 1;
	return DD_OK;
}

static void host_access(void* ctx, ui_window* w, uint32_t change, uint32_t view, uint32_t id, uint64_t item)
{
	ui_test_host* h = (ui_test_host*)ctx;
	(void)w;
	h->access_count += 1;
	h->access_change = change;
	h->access_view = view;
	h->access_id = id;
	h->access_item = item;
}

/* A time as "@" and its seconds, whatever the style: what a test can expect on any machine. */
static dd_status host_format_time(void* ctx, int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	char text[32];
	int n;
	(void)ctx;
	(void)style;
	n = snprintf(text, sizeof text, "@%" PRId64, seconds);
	if (n < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	*len = (size_t)n;
	if (out.len < (size_t)n)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, text, (size_t)n);
	return DD_OK;
}

static dd_status host_texture_put(void* ctx, ui_window* w, uint64_t key, const dd_image_view* image,
                                  draw_texture_ref* out)
{
	ui_test_host* h = (ui_test_host*)ctx;
	size_t i;
	size_t free_at = UI_TEST_TEXTURES;
	(void)w;
	for (i = 0; i < UI_TEST_TEXTURES; ++i)
	{
		if (h->texture_keys[i] == key && h->texture_refs[i].generation != 0)
		{
			if (draw_textures_replace(h->textures, h->texture_refs[i], *image) == DD_OK)
			{
				*out = h->texture_refs[i];
				return DD_OK;
			}
			draw_textures_remove(h->textures, h->texture_refs[i]);
			h->texture_refs[i].generation = 0;
			free_at = i;
			break;
		}
		if (h->texture_refs[i].generation == 0 && free_at == UI_TEST_TEXTURES)
		{
			free_at = i;
		}
	}
	if (free_at == UI_TEST_TEXTURES)
	{
		return DD_LIMIT;
	}
	{
		dd_status status = draw_textures_put(h->textures, *image, &h->texture_refs[free_at]);
		if (status != DD_OK)
		{
			return status;
		}
	}
	h->texture_keys[free_at] = key;
	*out = h->texture_refs[free_at];
	return DD_OK;
}

static void host_texture_drop(void* ctx, ui_window* w, uint64_t key)
{
	ui_test_host* h = (ui_test_host*)ctx;
	size_t i;
	(void)w;
	for (i = 0; i < UI_TEST_TEXTURES; ++i)
	{
		if (h->texture_keys[i] == key && h->texture_refs[i].generation != 0)
		{
			draw_textures_remove(h->textures, h->texture_refs[i]);
			h->texture_refs[i].generation = 0;
			h->texture_keys[i] = 0;
		}
	}
}

/* Every word is known but "teh", whose one suggestion is "the". */
static bool host_spelled(void* ctx, dd_string word)
{
	(void)ctx;
	return !(word.len == 3 && memcmp(word.p, "teh", 3) == 0);
}

static dd_status host_suggest(void* ctx, dd_string word, dd_slice_u8 out, size_t* count)
{
	(void)ctx;
	*count = 0;
	if (word.len == 3 && memcmp(word.p, "teh", 3) == 0 && out.len >= 4)
	{
		memcpy(out.p, "the", 4);
		*count = 1;
	}
	return DD_OK;
}

static void host_window_command(void* ctx, ui_window* w, uint32_t command)
{
	ui_test_host* h = (ui_test_host*)ctx;
	(void)w;
	if (h->window_command_count < UI_TEST_COMMANDS)
	{
		h->window_commands[h->window_command_count] = command;
		h->window_command_count += 1;
	}
}

static uint32_t host_window_state(void* ctx, ui_window* w)
{
	(void)w;
	return ((const ui_test_host*)ctx)->window_state;
}

static dd_slice_u8 take_block(dd_test* t, size_t size)
{
	void* p = size != 0 ? dd_alloc(t->alloc, size) : NULL;
	return p != NULL ? dd_slice_u8_make((uint8_t*)p, size) : dd_slice_u8_make(NULL, 0);
}

static void give_block(dd_test* t, dd_slice_u8* block)
{
	if (block->p != NULL)
	{
		dd_free(t->alloc, block->p, block->len);
	}
	*block = dd_slice_u8_make(NULL, 0);
}

dd_status ui_test_host_init(ui_test_host* h, dd_test* t)
{
	draw_text_cache_config tc;
	draw_atlas_config ac;
	draw_textures_config xc;
	dd_status status;
	memset(h, 0, sizeof *h);
	h->t = t;
	h->now = 1.0;
	h->engine = draw_test_host();

	memset(&tc, 0, sizeof tc);
	tc.fonts = 64;
	tc.entries = 1024;
	tc.arena_bytes = (size_t)1 << 20;
	tc.scratch_glyphs = 4096;
	tc.scratch_lines = 512;
	h->text_block = take_block(t, draw_text_cache_size(&tc));
	if (h->text_block.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = draw_text_cache_init(h->text_block, &h->engine, &tc, &h->text);
	if (status != DD_OK)
	{
		ui_test_host_fini(h);
		return status;
	}

	memset(&ac, 0, sizeof ac);
	ac.initial_side = 256;
	ac.max_side = 1024;
	ac.colour_max_side = 0;
	ac.max_glyph_side = 256;
	ac.entries = 1024;
	h->atlas_block = take_block(t, draw_atlas_size(&ac));
	if (h->atlas_block.p == NULL)
	{
		ui_test_host_fini(h);
		return DD_NO_MEMORY;
	}
	status = draw_atlas_init(h->atlas_block, &h->engine, &ac, &h->atlas);
	if (status != DD_OK)
	{
		ui_test_host_fini(h);
		return status;
	}

	memset(&xc, 0, sizeof xc);
	xc.slots = UI_TEST_TEXTURES * 2;
	xc.alloc = t->alloc;
	h->textures_block = take_block(t, draw_textures_size(&xc));
	if (h->textures_block.p == NULL)
	{
		ui_test_host_fini(h);
		return DD_NO_MEMORY;
	}
	status = draw_textures_init(h->textures_block, &xc, &h->textures);
	if (status != DD_OK)
	{
		ui_test_host_fini(h);
		return status;
	}

	h->host.ctx = h;
	h->host.text = h->text;
	h->host.font = host_font;
	h->host.now = host_now;
	h->host.invalidate = host_invalidate;
	h->host.wake = host_wake;
	h->host.popup_open = host_popup_open;
	h->host.popup_move = host_popup_move;
	h->host.popup_close = host_popup_close;
	h->host.work_area = host_work_area;
	h->host.clipboard_set = host_clipboard_set;
	h->host.clipboard_get = host_clipboard_get;
	h->host.cursor = host_cursor;
	h->host.ime = host_ime;
	h->host.drag_out = host_drag_out;
	h->host.access = host_access;
	h->host.format_time = host_format_time;
	h->host.texture_put = host_texture_put;
	h->host.texture_drop = host_texture_drop;
	h->host.spelled = host_spelled;
	h->host.suggest = host_suggest;
	h->host.window_command = host_window_command;
	h->host.window_state = host_window_state;
	return DD_OK;
}

void ui_test_host_fini(ui_test_host* h)
{
	if (h->textures != NULL)
	{
		draw_textures_clear(h->textures);
		h->textures = NULL;
	}
	give_block(h->t, &h->textures_block);
	h->atlas = NULL;
	give_block(h->t, &h->atlas_block);
	h->text = NULL;
	give_block(h->t, &h->text_block);
}

draw_texture_ref ui_test_texture(ui_test_host* h, int32_t width, int32_t height, uint32_t colour)
{
	draw_texture_ref ref;
	dd_image_view view;
	dd_slice_u8 pixels;
	size_t i;
	size_t count;
	memset(&ref, 0, sizeof ref);
	if (width <= 0 || height <= 0)
	{
		DD_EXPECT(h->t, width > 0 && height > 0);
		return ref;
	}
	count = (size_t)width * (size_t)height;
	pixels = take_block(h->t, count * 4);
	if (!DD_EXPECT(h->t, pixels.p != NULL))
	{
		return ref;
	}
	for (i = 0; i < count; ++i)
	{
		pixels.p[i * 4 + 0] = (uint8_t)(colour & 0xFFu);
		pixels.p[i * 4 + 1] = (uint8_t)((colour >> 8) & 0xFFu);
		pixels.p[i * 4 + 2] = (uint8_t)((colour >> 16) & 0xFFu);
		pixels.p[i * 4 + 3] = (uint8_t)(colour >> 24);
	}
	memset(&view, 0, sizeof view);
	view.pixels = pixels.p;
	view.stride = (ptrdiff_t)width * 4;
	view.width = width;
	view.height = height;
	view.format = DD_PIXEL_BGRA8;
	DD_EXPECT_OK(h->t, draw_textures_put(h->textures, view, &ref));
	give_block(h->t, &pixels);
	return ref;
}

/* ---- A window ------------------------------------------------------------------------------------------------- */

dd_status ui_test_window_open(ui_test_window* tw, ui_test_host* h, const ui_app_def* tables, ld_size size, float scale,
                              ui_window_fn* fn, void* app)
{
	ui_window_config c;
	size_t n;
	dd_status status;
	memset(tw, 0, sizeof *tw);
	tw->t = h->t;
	tw->host = h;
	tw->size = size;
	tw->scale = scale > 0.0f ? scale : 1.0f;
	dd_arena_init_growable(&tw->scratch, h->t->alloc, (size_t)256 * 1024);
	dd_arena_init_growable(&tw->frame, h->t->alloc, (size_t)1024 * 1024);
	dd_arena_init_growable(&tw->raster, h->t->alloc, (size_t)1024 * 1024);
	/* Each arena takes its first chunk now, so that the marks the window and every frame restore to keep it, as the
	   platform's arenas keep theirs: a frame is not a chunk taken and given back. */
	if (!dd_arena_reserve(&tw->scratch, (size_t)128 * 1024) || !dd_arena_reserve(&tw->frame, (size_t)512 * 1024) ||
	    !dd_arena_reserve(&tw->raster, (size_t)512 * 1024))
	{
		return DD_NO_MEMORY;
	}
	tw->frame_start = dd_arena_save(&tw->frame);
	if (tables == NULL)
	{
		tw->tables.name = dd_string_cstr("Test");
		tables = &tw->tables;
	}
	memset(&c, 0, sizeof c);
	c.host = &h->host;
	c.tables = tables;
	c.fn = fn;
	c.app = app;
	c.scratch = &tw->scratch;
	c.key = 1;
	c.size = size;
	c.scale = tw->scale;
	n = ui_window_size(&c);
	tw->block = take_block(h->t, n);
	if (tw->block.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = ui_window_init(tw->block, &c, &tw->w);
	if (status != DD_OK)
	{
		give_block(h->t, &tw->block);
		tw->w = NULL;
	}
	return status;
}

static void layer_free(ui_test_window* tw, ui_test_layer* l)
{
	give_block(tw->t, &l->pixels);
	memset(l, 0, sizeof *l);
}

static void surface_free(ui_test_window* tw, ui_test_surface* s)
{
	give_block(tw->t, &s->pixels);
	memset(s, 0, sizeof *s);
}

void ui_test_window_close(ui_test_window* tw)
{
	size_t i;
	if (tw->w != NULL)
	{
		ui_window_close(tw->w);
		tw->w = NULL;
	}
	give_block(tw->t, &tw->block);
	for (i = 0; i < UI_TEST_LAYERS; ++i)
	{
		layer_free(tw, &tw->layers[i]);
	}
	for (i = 0; i < UI_TEST_SURFACES; ++i)
	{
		surface_free(tw, &tw->surfaces[i]);
	}
	dd_arena_free(&tw->scratch);
	dd_arena_free(&tw->frame);
	dd_arena_free(&tw->raster);
}

/* A picture of width by height BGRA8 pixels, zeroed, in pixels; false where the tally refused it. */
static bool picture_make(dd_test* t, int32_t width, int32_t height, dd_slice_u8* pixels, dd_image_slice* image)
{
	size_t bytes;
	memset(image, 0, sizeof *image);
	*pixels = dd_slice_u8_make(NULL, 0);
	if (width <= 0 || height <= 0)
	{
		return true;
	}
	bytes = (size_t)width * (size_t)height * 4;
	*pixels = take_block(t, bytes);
	if (pixels->p == NULL)
	{
		return false;
	}
	memset(pixels->p, 0, bytes);
	image->pixels = pixels->p;
	image->stride = (ptrdiff_t)width * 4;
	image->width = width;
	image->height = height;
	image->format = DD_PIXEL_BGRA8;
	return true;
}

static ui_test_layer* layer_find(ui_test_window* tw, uint32_t key, bool make)
{
	size_t i;
	for (i = 0; i < UI_TEST_LAYERS; ++i)
	{
		if (tw->layers[i].key == key)
		{
			return &tw->layers[i];
		}
	}
	if (!make)
	{
		return NULL;
	}
	for (i = 0; i < UI_TEST_LAYERS; ++i)
	{
		if (tw->layers[i].key == 0)
		{
			tw->layers[i].key = key;
			return &tw->layers[i];
		}
	}
	return NULL;
}

static ui_test_surface* surface_find(ui_test_window* tw, uint32_t surface, bool make)
{
	size_t i;
	for (i = 0; i < UI_TEST_SURFACES; ++i)
	{
		if (tw->surfaces[i].used && tw->surfaces[i].surface == surface)
		{
			return &tw->surfaces[i];
		}
	}
	if (!make)
	{
		return NULL;
	}
	for (i = 0; i < UI_TEST_SURFACES; ++i)
	{
		if (!tw->surfaces[i].used)
		{
			tw->surfaces[i].used = true;
			tw->surfaces[i].surface = surface;
			return &tw->surfaces[i];
		}
	}
	return NULL;
}

/* Fills a picture with a colour of 0xAABBGGRR, as a ui_color packs it. */
static void picture_fill(dd_image_slice image, ui_color colour)
{
	int32_t x;
	int32_t y;
	uint8_t b = (uint8_t)((colour >> 16) & 0xFFu);
	uint8_t g = (uint8_t)((colour >> 8) & 0xFFu);
	uint8_t r = (uint8_t)(colour & 0xFFu);
	uint8_t a = (uint8_t)(colour >> 24);
	for (y = 0; y < image.height; ++y)
	{
		uint8_t* row = image.pixels + (ptrdiff_t)y * image.stride;
		for (x = 0; x < image.width; ++x)
		{
			row[x * 4 + 0] = b;
			row[x * 4 + 1] = g;
			row[x * 4 + 2] = r;
			row[x * 4 + 3] = a;
		}
	}
}

/* Blends a layer's straight-alpha picture over a surface's at the layer's place, at its opacity. */
static void picture_blend(dd_image_slice dst, const ui_test_layer* l)
{
	int32_t x;
	int32_t y;
	int32_t left = l->bounds.left + (int32_t)floorf(l->transform.offset_x + 0.5f);
	int32_t top = l->bounds.top + (int32_t)floorf(l->transform.offset_y + 0.5f);
	float opacity = l->opacity < 0.0f ? 0.0f : (l->opacity > 1.0f ? 1.0f : l->opacity);
	for (y = 0; y < l->image.height; ++y)
	{
		int32_t dy = top + y;
		const uint8_t* src;
		uint8_t* out;
		if (dy < 0 || dy >= dst.height)
		{
			continue;
		}
		src = l->image.pixels + (ptrdiff_t)y * l->image.stride;
		out = dst.pixels + (ptrdiff_t)dy * dst.stride;
		for (x = 0; x < l->image.width; ++x)
		{
			int32_t dx = left + x;
			float a;
			int c;
			if (dx < 0 || dx >= dst.width)
			{
				continue;
			}
			a = (float)src[x * 4 + 3] / 255.0f * opacity;
			for (c = 0; c < 3; ++c)
			{
				float v = (float)src[x * 4 + c] * a + (float)out[dx * 4 + c] * (1.0f - a);
				out[dx * 4 + c] = (uint8_t)floorf((v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v)) + 0.5f);
			}
			{
				float da = (float)out[dx * 4 + 3] / 255.0f;
				float v = (a + da * (1.0f - a)) * 255.0f;
				out[dx * 4 + 3] = (uint8_t)floorf((v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v)) + 0.5f);
			}
		}
	}
}

bool ui_test_frame(ui_test_window* tw)
{
	dd_test* t = tw->t;
	size_t i;
	bool drew;
	dd_arena_restore(&tw->frame, tw->frame_start);
	memset(&tw->last, 0, sizeof tw->last);
	drew = ui_window_frame(tw->w, &tw->frame, &tw->last);
	tw->drew = drew;
	tw->frames += 1;
	if (drew && tw->last.serial != 0)
	{
		/* As the platform does: a layer the frame no longer lists has gone with its view. */
		for (i = 0; i < UI_TEST_LAYERS; ++i)
		{
			size_t k;
			bool listed = false;
			for (k = 0; k < tw->last.layer_count && !listed; ++k)
			{
				listed = tw->last.layers[k].key == tw->layers[i].key;
			}
			if (tw->layers[i].key != 0 && !listed)
			{
				layer_free(tw, &tw->layers[i]);
			}
		}
	}
	draw_atlas_frame_begin(tw->host->atlas);
	for (i = 0; i < tw->last.layer_count; ++i)
	{
		const ui_layer* ul = &tw->last.layers[i];
		ui_test_layer* l = layer_find(tw, ul->key, true);
		int32_t width = ul->bounds.right - ul->bounds.left;
		int32_t height = ul->bounds.bottom - ul->bounds.top;
		bool fresh;
		if (!DD_EXPECT(t, l != NULL))
		{
			return drew;
		}
		fresh = (ul->flags & UI_LAYER_NEW) != 0 || l->image.width != width || l->image.height != height;
		if (fresh)
		{
			give_block(t, &l->pixels);
			if (!DD_EXPECT(t, picture_make(t, width, height, &l->pixels, &l->image)))
			{
				return drew;
			}
		}
		l->surface = ul->surface;
		l->bounds = ul->bounds;
		l->opacity = ul->opacity;
		l->transform = ul->transform;
		if (ul->list != NULL && l->image.pixels != NULL)
		{
			draw_frame f;
			memset(&f, 0, sizeof f);
			f.target = l->image;
			if (fresh)
			{
				f.damage.left = 0;
				f.damage.top = 0;
				f.damage.right = width;
				f.damage.bottom = height;
			}
			else
			{
				f.damage = ul->damage;
			}
			f.list = ul->list;
			f.textures = tw->host->textures;
			f.atlas = tw->host->atlas;
			f.kernels = DRAW_KERNELS_PLAIN;
			DD_EXPECT_OK(t, draw_raster(&f, &tw->raster, NULL));
		}
	}
	/* The surfaces: the window's, then each popup's, each its layers composited over its ground. */
	for (i = 0; i < UI_TEST_SURFACES; ++i)
	{
		bool listed = tw->surfaces[i].surface == 0;
		size_t k;
		if (!tw->surfaces[i].used)
		{
			continue;
		}
		for (k = 0; k < tw->last.surface_count && !listed; ++k)
		{
			listed = tw->last.surfaces[k].surface == tw->surfaces[i].surface;
		}
		if (!listed)
		{
			surface_free(tw, &tw->surfaces[i]);
		}
	}
	for (i = 0; i <= tw->last.surface_count; ++i)
	{
		uint32_t number = i == 0 ? 0 : tw->last.surfaces[i - 1].surface;
		ld_rect bounds;
		ui_color ground = tw->last.ground;
		ui_test_surface* s = surface_find(tw, number, true);
		size_t k;
		int32_t width;
		int32_t height;
		if (!DD_EXPECT(t, s != NULL))
		{
			return drew;
		}
		if (i == 0)
		{
			bounds.left = 0;
			bounds.top = 0;
			bounds.right = tw->size.width;
			bounds.bottom = tw->size.height;
		}
		else
		{
			bounds = tw->last.surfaces[i - 1].bounds;
			ground = tw->last.surfaces[i - 1].ground;
		}
		width = bounds.right - bounds.left;
		height = bounds.bottom - bounds.top;
		if (s->image.width != width || s->image.height != height)
		{
			give_block(t, &s->pixels);
			if (!DD_EXPECT(t, picture_make(t, width, height, &s->pixels, &s->image)))
			{
				return drew;
			}
		}
		s->bounds = bounds;
		if (s->image.pixels == NULL)
		{
			continue;
		}
		picture_fill(s->image, ground);
		for (k = 0; k < tw->last.layer_count; ++k)
		{
			const ui_test_layer* l = layer_find(tw, tw->last.layers[k].key, false);
			if (l != NULL && l->surface == number && l->image.pixels != NULL)
			{
				picture_blend(s->image, l);
			}
		}
	}
	return drew;
}

dd_image_view ui_test_pixels(const ui_test_window* tw, uint32_t surface)
{
	size_t i;
	dd_image_slice empty;
	memset(&empty, 0, sizeof empty);
	for (i = 0; i < UI_TEST_SURFACES; ++i)
	{
		if (tw->surfaces[i].used && tw->surfaces[i].surface == surface)
		{
			return dd_image_slice_view(tw->surfaces[i].image);
		}
	}
	return dd_image_slice_view(empty);
}

uint32_t ui_test_pixel(const ui_test_window* tw, uint32_t surface, int32_t x, int32_t y)
{
	dd_image_view v = ui_test_pixels(tw, surface);
	const uint8_t* p;
	if (v.pixels == NULL || x < 0 || y < 0 || x >= v.width || y >= v.height)
	{
		return 0;
	}
	p = v.pixels + (ptrdiff_t)y * v.stride + (ptrdiff_t)x * 4;
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void ui_test_advance(ui_test_window* tw, double seconds)
{
	tw->host->now += seconds;
	ui_window_tick(tw->w, tw->host->now);
}

void ui_test_resize(ui_test_window* tw, ld_size size, float scale)
{
	tw->size = size;
	tw->scale = scale > 0.0f ? scale : 1.0f;
	ui_window_resize(tw->w, size, tw->scale);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

bool ui_test_input(ui_test_window* tw, const ui_input* in)
{
	ui_input copy = *in;
	copy.time = tw->host->now;
	return ui_window_input(tw->w, &copy);
}

static ui_input pointer_input(uint16_t kind, uint32_t surface, float x, float y)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.surface = surface;
	in.at.x = x;
	in.at.y = y;
	in.clicks = 1;
	return in;
}

bool ui_test_move_on(ui_test_window* tw, uint32_t surface, float x, float y)
{
	ui_input in = pointer_input((uint16_t)UI_IN_POINTER_MOVE, surface, x, y);
	return ui_test_input(tw, &in);
}

bool ui_test_move(ui_test_window* tw, float x, float y)
{
	return ui_test_move_on(tw, 0, x, y);
}

bool ui_test_down(ui_test_window* tw, float x, float y, uint16_t button, uint16_t clicks)
{
	ui_input in = pointer_input((uint16_t)UI_IN_POINTER_DOWN, 0, x, y);
	in.button = button;
	in.clicks = clicks != 0 ? clicks : 1;
	return ui_test_input(tw, &in);
}

bool ui_test_up(ui_test_window* tw, float x, float y, uint16_t button)
{
	ui_input in = pointer_input((uint16_t)UI_IN_POINTER_UP, 0, x, y);
	in.button = button;
	return ui_test_input(tw, &in);
}

bool ui_test_click_on(ui_test_window* tw, uint32_t surface, float x, float y)
{
	ui_input in = pointer_input((uint16_t)UI_IN_POINTER_MOVE, surface, x, y);
	bool took;
	(void)ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_DOWN;
	took = ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_UP;
	took = ui_test_input(tw, &in) || took;
	return took;
}

bool ui_test_click(ui_test_window* tw, float x, float y)
{
	return ui_test_click_on(tw, 0, x, y);
}

bool ui_test_double_click(ui_test_window* tw, float x, float y)
{
	bool took = ui_test_click(tw, x, y);
	took = ui_test_down(tw, x, y, (uint16_t)UI_POINTER_LEFT, 2) || took;
	took = ui_test_up(tw, x, y, (uint16_t)UI_POINTER_LEFT) || took;
	return took;
}

bool ui_test_right_click(ui_test_window* tw, float x, float y)
{
	bool took;
	(void)ui_test_move(tw, x, y);
	took = ui_test_down(tw, x, y, (uint16_t)UI_POINTER_RIGHT, 1);
	took = ui_test_up(tw, x, y, (uint16_t)UI_POINTER_RIGHT) || took;
	return took;
}

bool ui_test_drag(ui_test_window* tw, ld_pointf from, ld_pointf to, uint32_t steps)
{
	uint32_t i;
	bool took;
	uint32_t n = steps != 0 ? steps : 1;
	(void)ui_test_move(tw, from.x, from.y);
	took = ui_test_down(tw, from.x, from.y, (uint16_t)UI_POINTER_LEFT, 1);
	for (i = 1; i <= n; ++i)
	{
		float f = (float)i / (float)n;
		(void)ui_test_move(tw, from.x + (to.x - from.x) * f, from.y + (to.y - from.y) * f);
	}
	took = ui_test_up(tw, to.x, to.y, (uint16_t)UI_POINTER_LEFT) || took;
	return took;
}

bool ui_test_wheel(ui_test_window* tw, float x, float y, float dx, float dy)
{
	ui_input in = pointer_input((uint16_t)UI_IN_WHEEL, 0, x, y);
	in.delta.x = dx;
	in.delta.y = dy;
	return ui_test_input(tw, &in);
}

bool ui_test_key(ui_test_window* tw, uint16_t key, uint16_t mods)
{
	ui_input in;
	bool took;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_KEY_DOWN;
	in.via = (uint16_t)UI_VIA_KEY;
	in.key = key;
	in.mods = mods;
	took = ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_KEY_UP;
	(void)ui_test_input(tw, &in);
	return took;
}

bool ui_test_type(ui_test_window* tw, const char* text)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_TEXT;
	in.via = (uint16_t)UI_VIA_KEY;
	in.text = dd_string_cstr(text);
	return ui_test_input(tw, &in);
}

bool ui_test_chord(ui_test_window* tw, const char* chord)
{
	uint16_t key = 0;
	uint16_t mods = 0;
	if (!DD_EXPECT(tw->t, ui_agent_parse_key_chord(dd_string_cstr(chord), &key, &mods)))
	{
		return false;
	}
	return ui_test_key(tw, key, mods);
}

void ui_test_activate(ui_test_window* tw, bool active)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_FOCUS;
	in.value = active ? 1 : 0;
	(void)ui_test_input(tw, &in);
}

ld_rectf ui_test_rect(const ui_view* view, uint32_t id)
{
	ld_rectf r;
	const ui_def* d = ui_def_find(view, id);
	memset(&r, 0, sizeof r);
	if (d == NULL || d->state == 0 || view->window == NULL)
	{
		return r;
	}
	{
		ui_control control;
		memcpy(&control, (const uint8_t*)view + d->state, sizeof control);
		r.x = (view->bounds.x + control.bounds.x) * view->scale;
		r.y = (view->bounds.y + control.bounds.y) * view->scale;
		r.width = control.bounds.width * view->scale;
		r.height = control.bounds.height * view->scale;
	}
	return r;
}

ld_pointf ui_test_centre(const ui_view* view, uint32_t id)
{
	ld_rectf r = ui_test_rect(view, id);
	ld_pointf p;
	p.x = r.x + r.width * 0.5f;
	p.y = r.y + r.height * 0.5f;
	return p;
}

bool ui_test_click_control(ui_test_window* tw, const ui_view* view, uint32_t id)
{
	ld_pointf p = ui_test_centre(view, id);
	return ui_test_click_on(tw, view->surface, p.x, p.y);
}

bool ui_test_hover_control(ui_test_window* tw, const ui_view* view, uint32_t id)
{
	ld_pointf p = ui_test_centre(view, id);
	return ui_test_move_on(tw, view->surface, p.x, p.y);
}

bool ui_test_right_click_control(ui_test_window* tw, const ui_view* view, uint32_t id)
{
	ld_pointf p = ui_test_centre(view, id);
	ui_input in = pointer_input((uint16_t)UI_IN_POINTER_MOVE, view->surface, p.x, p.y);
	bool took;
	(void)ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_DOWN;
	in.button = (uint16_t)UI_POINTER_RIGHT;
	took = ui_test_input(tw, &in);
	in.kind = (uint16_t)UI_IN_POINTER_UP;
	took = ui_test_input(tw, &in) || took;
	return took;
}

/* ---- What a view hears ---------------------------------------------------------------------------------------- */

static dd_string keep_text(ui_test_recorder* r, dd_string s)
{
	uint8_t* at;
	if (s.len == 0 || s.len > UI_TEST_EVENT_TEXT - r->text_used)
	{
		if (s.len != 0)
		{
			r->dropped += 1;
		}
		return dd_string_make(NULL, 0);
	}
	at = r->text + r->text_used;
	memcpy(at, s.p, s.len);
	r->text_used += s.len;
	return dd_string_make(at, s.len);
}

/* Whether e carries a text in in.text: what an entry changes and commits, a rename, a link, typing, and the queries
   about a text. */
static bool event_has_text(const ui_view* view, const ui_event* e)
{
	switch (e->type)
	{
	case UI_EV_RENAME:
	case UI_EV_LINK:
	case UI_EV_TEXT:
	case UI_Q_COMPLETIONS:
	case UI_Q_VALIDATE: return true;
	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
	{
		const ui_def* d = view != NULL ? ui_def_find(view, e->id) : NULL;
		return d != NULL && (d->kind == (uint16_t)UI_EDIT || d->kind == (uint16_t)UI_TEXT_AREA ||
		                     d->kind == (uint16_t)UI_BREADCRUMB);
	}
	default: return false;
	}
}

static void record(ui_test_recorder* r, const ui_view* view, const ui_event* e)
{
	ui_test_heard* h;
	if (r->count >= UI_TEST_EVENTS)
	{
		r->dropped += 1;
		return;
	}
	h = &r->heard[r->count];
	r->count += 1;
	memset(h, 0, sizeof *h);
	h->type = e->type;
	h->via = e->via;
	h->id = e->id;
	h->item = e->item;
	memcpy(&h->value, &e->in, sizeof h->value);
	memcpy(&h->number, &e->in, sizeof h->number);
	if (event_has_text(view, e))
	{
		h->text = keep_text(r, e->in.text);
		h->value = 0;
		h->number = 0.0;
	}
}

static bool is_query(uint16_t type)
{
	return (type >= (uint16_t)UI_Q_PICTURE && type <= (uint16_t)UI_Q_CELL) || type == (uint16_t)UI_Q_CODE_LINK;
}

static uint32_t answer(ui_test_recorder* r, ui_view* view, const ui_event* e, ui_reply* reply)
{
	size_t i;
	/* A drop is answered too: the effect it had. */
	if (r->answer != NULL && (is_query(e->type) || (e->type == (uint16_t)UI_EV_DROP && reply != NULL)))
	{
		uint32_t a = r->answer(r->answer_ctx, view, e, reply);
		if (a != UI_DEFAULT)
		{
			return a;
		}
	}
	switch (e->type)
	{
	case UI_Q_TOOLTIP:
		if (r->tooltip.len == 0)
		{
			return UI_DEFAULT;
		}
		(void)ui_reply_text(reply, r->tooltip);
		return UI_ANSWERED;
	case UI_Q_WHY:
		if (r->why.len == 0)
		{
			return UI_DEFAULT;
		}
		(void)ui_reply_text(reply, r->why);
		return UI_ANSWERED;
	case UI_Q_PICTURE:
		if (r->pending)
		{
			ui_reply_pending(reply);
			return UI_ANSWERED;
		}
		if (r->picture.generation == 0)
		{
			return UI_DEFAULT;
		}
		ui_reply_picture(reply, r->picture, r->picture_size);
		return UI_ANSWERED;
	case UI_Q_MENU:
	case UI_Q_COMPLETIONS:
		if (r->choice_count == 0)
		{
			return UI_DEFAULT;
		}
		for (i = 0; i < r->choice_count; ++i)
		{
			(void)ui_reply_choice(reply, &r->choices[i]);
		}
		return UI_ANSWERED;
	case UI_Q_CLOSE:
		if (!r->refuse_close)
		{
			return UI_DEFAULT;
		}
		ui_reply_bool(reply, false);
		return UI_ANSWERED;
	case UI_Q_VALIDATE:
		if (!r->refuse_text)
		{
			return UI_DEFAULT;
		}
		ui_reply_bool(reply, false);
		(void)ui_reply_text(reply, dd_string_cstr("refused"));
		return UI_ANSWERED;
	default: return is_query(e->type) ? UI_DEFAULT : r->notify;
	}
}

uint32_t ui_test_record(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	ui_test_recorder* r = (ui_test_recorder*)app;
	record(r, view, e);
	return answer(r, view, e, reply);
}

uint32_t ui_test_record_window(void* app, ui_window* w, const ui_event* e, ui_reply* reply)
{
	ui_test_recorder* r = (ui_test_recorder*)app;
	(void)w;
	record(r, NULL, e);
	return answer(r, NULL, e, reply);
}

void ui_test_recorder_clear(ui_test_recorder* r)
{
	r->count = 0;
	r->dropped = 0;
	r->text_used = 0;
}

const ui_test_heard* ui_test_last(const ui_test_recorder* r, uint16_t type)
{
	uint32_t i = r->count;
	while (i > 0)
	{
		i -= 1;
		if (type == 0 || r->heard[i].type == type)
		{
			return &r->heard[i];
		}
	}
	return NULL;
}

uint32_t ui_test_count(const ui_test_recorder* r, uint16_t type)
{
	uint32_t i;
	uint32_t n = 0;
	for (i = 0; i < r->count; ++i)
	{
		if (r->heard[i].type == type)
		{
			n += 1;
		}
	}
	return n;
}

/* ---- A fixture ------------------------------------------------------------------------------------------------ */

ui_test_fixture* ui_test_begin(dd_test* t, const ui_app_def* tables, ld_size size, float scale)
{
	ui_test_fixture* fx = (ui_test_fixture*)dd_alloc(t->alloc, sizeof(ui_test_fixture));
	if (!DD_EXPECT(t, fx != NULL))
	{
		return NULL;
	}
	memset(fx, 0, sizeof *fx);
	fx->t = t;
	if (!DD_EXPECT_OK(t, ui_test_host_init(&fx->host, t)))
	{
		ui_test_host_fini(&fx->host);
		dd_free(t->alloc, fx, sizeof *fx);
		return NULL;
	}
	if (!DD_EXPECT_OK(t, ui_test_window_open(&fx->window, &fx->host, tables, size, scale, ui_test_record_window,
	                                         &fx->window_heard)))
	{
		ui_test_window_close(&fx->window);
		ui_test_host_fini(&fx->host);
		dd_free(t->alloc, fx, sizeof *fx);
		return NULL;
	}
	return fx;
}

void ui_test_end(ui_test_fixture* fx)
{
	dd_test* t;
	if (fx == NULL)
	{
		return;
	}
	t = fx->t;
	ui_test_window_close(&fx->window);
	ui_test_host_fini(&fx->host);
	dd_free(t->alloc, fx, sizeof *fx);
}

/* The one slot ui_test_show fills. */
static const ui_slot fill_slot[] = {{0, (uint16_t)UI_FILL, {0, 0, 0, 0}, 0, 0, 0}};

dd_status ui_test_show(ui_test_fixture* fx, ui_view* view)
{
	dd_status status;
	ui_window_set_slots(fx->window.w, (ui_slot_list){fill_slot, 1});
	status = ui_window_set_view(fx->window.w, 0, view, ui_test_record, &fx->heard);
	(void)ui_test_frame(&fx->window);
	return status;
}

/* ---- Pictures ------------------------------------------------------------------------------------------------- */

/* The picture as a PAM file, RGB_ALPHA, in a block of the tally: empty where it refused. */
static dd_slice_u8 pam_encode(dd_test* t, dd_image_view image)
{
	char header[128];
	int n = snprintf(header, sizeof header,
	                 "P7\nWIDTH %" PRId32 "\nHEIGHT %" PRId32 "\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
	                 image.width, image.height);
	size_t pixels;
	dd_slice_u8 out;
	int32_t x;
	int32_t y;
	if (n < 0 || image.width <= 0 || image.height <= 0)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	pixels = (size_t)image.width * (size_t)image.height * 4;
	out = take_block(t, (size_t)n + pixels);
	if (out.p == NULL)
	{
		return out;
	}
	memcpy(out.p, header, (size_t)n);
	for (y = 0; y < image.height; ++y)
	{
		const uint8_t* row = image.pixels + (ptrdiff_t)y * image.stride;
		uint8_t* o = out.p + (size_t)n + (size_t)y * (size_t)image.width * 4;
		for (x = 0; x < image.width; ++x)
		{
			o[x * 4 + 0] = row[x * 4 + 2];
			o[x * 4 + 1] = row[x * 4 + 1];
			o[x * 4 + 2] = row[x * 4 + 0];
			o[x * 4 + 3] = row[x * 4 + 3];
		}
	}
	return out;
}

bool ui_test_write_image(dd_test* t, const char* name, dd_image_view image)
{
	dd_slice_u8 bytes = pam_encode(t, image);
	bool ok;
	char file[256];
	if (bytes.p == NULL)
	{
		return false;
	}
	(void)snprintf(file, sizeof file, "%s.pam", name);
	ok = dd_test_write_output(t, file, dd_slice_u8_view(bytes));
	give_block(t, &bytes);
	return ok;
}

/* A pixel format's word in a digest's line. */
static const char* format_word(dd_pixel_format format)
{
	switch (format)
	{
	case DD_PIXEL_BGRX8: return "bgrx8";
	case DD_PIXEL_NV12: return "nv12";
	case DD_PIXEL_BGRA8: return "bgra8";
	case DD_PIXEL_RGBX16: return "rgbx16";
	case DD_PIXEL_RGBA16: return "rgba16";
	case DD_PIXEL_GRAY8: return "gray8";
	case DD_PIXEL_P010: return "p010";
	}
	return "unknown";
}

/* The line of a digest file that starts with name and a space, its line break left out; empty where there is none. */
static dd_string digest_line(dd_view_u8 bytes, dd_string name)
{
	size_t line = 0;
	while (line < bytes.len)
	{
		size_t end = line;
		size_t stop;
		while (end < bytes.len && bytes.p[end] != '\n')
		{
			end += 1;
		}
		stop = end > line && bytes.p[end - 1] == '\r' ? end - 1 : end;
		if (stop - line > name.len && memcmp(bytes.p + line, name.p, name.len) == 0 && bytes.p[line + name.len] == ' ')
		{
			return dd_string_make(bytes.p + line, stop - line);
		}
		line = end + 1;
	}
	return dd_string_make(NULL, 0);
}

bool ui_test_golden(dd_test* t, const char* name, dd_image_view image)
{
	static const char digests[] = "golden/ui/ui.digest";
	char line[256];
	char what[768];
	const int n = snprintf(line, sizeof line, "%s %" PRId32 "x%" PRId32 " %s %016" PRIx64, name, image.width,
	                       image.height, format_word(image.format), ui_test_image_hash(image));
	const dd_string got = dd_string_make((const uint8_t*)line, n > 0 && (size_t)n < sizeof line ? (size_t)n : 0);
	const dd_view_u8 bytes = dd_test_fixture(t, digests);
	const dd_string want = digest_line(bytes, dd_string_cstr(name));
	if (got.len != 0 && dd_string_eq(want, got))
	{
		return dd_test_expect(t, true, name, __FILE__, __LINE__);
	}
	/* A picture whose digest is missing or differs fails: it is looked at, and its line - printed as the test runs -
	   recorded by hand only where it is right. */
	(void)ui_test_write_image(t, name, image);
	dd_test_note(t, line);
	if (want.len == 0)
	{
		(void)snprintf(what, sizeof what,
		               "no line for %s in %s: the picture, written to the --out folder as %s.pam, is: %s", name,
		               digests, name, line);
	}
	else
	{
		(void)snprintf(what, sizeof what,
		               "%s: the picture, written to the --out folder as %s.pam, is: %s; %s has: %.*s", name, name, line,
		               digests, (int)want.len, (const char*)want.p);
	}
	return dd_test_failed_at(t, __FILE__, __LINE__, what);
}

uint64_t ui_test_image_hash(dd_image_view image)
{
	uint64_t h = UINT64_C(0xCBF29CE484222325);
	int32_t y;
	for (y = 0; y < image.height; ++y)
	{
		const uint8_t* row = image.pixels + (ptrdiff_t)y * image.stride;
		size_t n = (size_t)image.width * 4;
		size_t i;
		for (i = 0; i < n; ++i)
		{
			h ^= row[i];
			h *= UINT64_C(0x100000001B3);
		}
	}
	return h;
}

/* ---- The snapshot --------------------------------------------------------------------------------------------- */

const ui_snapshot* ui_test_snapshot(ui_test_window* tw)
{
	dd_pack pack = dd_pack_alloc(tw->t->alloc);
	const ui_snapshot* s = NULL;
	if (!DD_EXPECT_OK(tw->t, ui_window_snapshot(tw->w, &pack, &s)))
	{
		return NULL;
	}
	return s;
}

const ui_snapshot_node* ui_test_node(const ui_snapshot* s, uint32_t role, const char* name)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
	dd_string want = dd_string_cstr(name);
	size_t i;
	for (i = 0; i < nodes.len; ++i)
	{
		if ((role == 0 || nodes.p[i].role == role) && dd_string_eq(ui_snapshot_string(s, nodes.p[i].name), want))
		{
			return &nodes.p[i];
		}
	}
	return NULL;
}

const ui_snapshot_node* ui_test_node_of(const ui_snapshot* s, uint32_t view, uint32_t id)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
	size_t i;
	for (i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].view == view && nodes.p[i].id == id && nodes.p[i].key == 0)
		{
			return &nodes.p[i];
		}
	}
	return NULL;
}

void ui_test_keep(const ui_snapshot* s, dd_ref ref, ui_test_chars out)
{
	const dd_string text = ui_snapshot_string(s, ref);
	size_t n;
	if (out.p == NULL || out.len == 0)
	{
		return;
	}
	n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text engine the windows share. The system's text host - DirectWrite, Pango, CoreText, through draw's
// adapters - is wrapped in one draw text cache and one glyph atlas for the run, each one block from the run's allocator
// with its budget fixed here; every window's ui measures and lays out its text through them (ui_host's text engine),
// and the rasteriser and the GPU draw its glyphs from the atlas. The families the application named, or the platform's
// own, are resolved to ones the system has once, at begin.

#include "pf_internal.h"

#include <math.h>
#include <string.h>

/* A CSS list of families resolved to the first the system has, kept in the run's arena; the list itself where it cannot
   be resolved, and nothing for an empty one. */
static dd_string resolve(dd_string list)
{
	if (list.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	uint8_t buf[256];
	size_t len = 0;
	if (draw_font_family_resolve(pf.cache, list, dd_slice_u8_make(buf, sizeof buf), &len) != DD_OK || len == 0 ||
	    len > sizeof buf)
	{
		return list;
	}
	return dd_arena_string(&pf.arena, dd_string_make(buf, len));
}

dd_status pf_text_begin(void)
{
	dd_status status = pf_native_text_host(&pf.host);
	if (status != DD_OK)
	{
		return status;
	}
	pf.host_open = true;

	draw_text_cache_config cache_config;
	memset(&cache_config, 0, sizeof cache_config);
	/* The faces of each scale a window has had - several, with screens of different densities - and the fonts an
	   application makes of its own; identical fonts are one entry, and none is given back. */
	cache_config.fonts = 256;
	cache_config.entries = 4096;
	cache_config.arena_bytes = (size_t)4 * 1024 * 1024;
	cache_config.scratch_glyphs = 16384;
	cache_config.scratch_lines = 2048;
	status = draw_text_cache_create(&pf.host, &cache_config, pf_alloc(), &pf.cache);
	if (status != DD_OK)
	{
		pf.cache = NULL;
		return status;
	}

	draw_atlas_config atlas_config;
	memset(&atlas_config, 0, sizeof atlas_config);
	atlas_config.initial_side = 512;
	atlas_config.max_side = 2048;
	atlas_config.colour_max_side = 0;
	atlas_config.max_glyph_side = 256;
	atlas_config.entries = 8192;
	status = draw_atlas_create(&pf.host, &atlas_config, pf_alloc(), &pf.atlas);
	if (status != DD_OK)
	{
		pf.atlas = NULL;
		return status;
	}

	pf.family_text = resolve(pf.fonts.text);
	pf.family_code = resolve(pf.fonts.code);
	/* The icon font's file names its own family, so a list is resolved only for an installed one. */
	pf.family_icons = pf.fonts.icon_font.len != 0 ? pf.fonts.icons : resolve(pf.fonts.icons);
	/* The icon font before any face is made, so each reads it. A host without one answers DD_UNSUPPORTED, and the icon
	   faces then draw as its fallback does. */
	if (pf.fonts.icon_font.len != 0 || pf.family_icons.len != 0)
	{
		if (draw_text_icon_font(pf.cache, pf.fonts.icon_font, pf.family_icons) == DD_OK)
		{
			draw_atlas_forget(pf.atlas);
		}
	}
	return DD_OK;
}

void pf_text_end(void)
{
	draw_atlas_destroy(pf.atlas, pf_alloc());
	draw_text_cache_destroy(pf.cache, pf_alloc());
	pf.atlas = NULL;
	pf.cache = NULL;
	if (pf.host_open)
	{
		pf_native_text_host_free(&pf.host);
	}
	pf.host_open = false;
}

static int32_t mul_div(int32_t value, int32_t mul, int32_t div)
{
	return (int32_t)(((int64_t)value * mul + div / 2) / div);
}

static int32_t scaled(double scale, double units)
{
	return (int32_t)floor(scale * units + 0.5);
}

draw_text_cache* pf_text_cache(void)
{
	return pf.cache;
}

/* The faces: the body the application's size, the dialog's, at the window's scale; the title half as large again; the
   code face four fifths of the body; the Markdown headings the code face larger by 12, 8 and 4 units. */
dd_status pf_text_font(uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	if (pf.cache == NULL)
	{
		return DD_UNSUPPORTED;
	}
	if (face >= UI_FACE_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	const double s = scale > 0.0f ? (double)scale : 1.0;
	const int32_t base = scaled(s, (double)pf.fonts.size);
	const int32_t body = base < 1 ? 1 : base;
	const int32_t code = body * 4 / 5;
	dd_string family = pf.family_text;
	int32_t size = body;
	switch ((ui_face)face)
	{
	case UI_FACE_BODY: break;
	case UI_FACE_SMALL: size = mul_div(body, 5, 6); break;
	case UI_FACE_TITLE: size = body * 3 / 2; break;
	case UI_FACE_MEGA: size = body * 9 / 4; break;
	case UI_FACE_CODE:
		size = code;
		family = pf.family_code;
		break;
	case UI_FACE_ICONS:
		size = mul_div(body, 11, 10);
		family = pf.family_icons;
		break;
	case UI_FACE_SMALL_ICONS:
		size = mul_div(body, 110, 160);
		family = pf.family_icons;
		break;
	case UI_FACE_HEADING_1:
		size = code + scaled(s, 12.0);
		family = pf.family_code;
		break;
	case UI_FACE_HEADING_2:
		size = code + scaled(s, 8.0);
		family = pf.family_code;
		break;
	case UI_FACE_HEADING_3:
		size = code + scaled(s, 4.0);
		family = pf.family_code;
		break;
	}
	if (family.len == 0)
	{
		family = pf.family_text;
	}
	double pixels = (double)(size < 1 ? 1 : size);
	if (zoom != 0 && zoom != 100)
	{
		pixels = pixels * (double)zoom / 100.0;
	}
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = family;
	desc.size = (float)(pixels < 1.0 ? 1.0 : pixels);
	desc.weight = 400;
	return draw_font_make(pf.cache, &desc, out);
}

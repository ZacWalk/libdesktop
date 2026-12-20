// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Pango host with three original one-glyph fonts, no machine fonts, and unsuppressed leak detection.

#define _POSIX_C_SOURCE 200809L

#include "libdesktop/draw/text_pango.h"
#include "sys/sys_test_temp.h"

#include <fontconfig/fontconfig.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char ordinary_family[] = "nativeAa";
static const char first_family[] = "nativeAb";
static const char second_family[] = "nativeAc";
static const char ordinary_alias[] = "sans-serif";

static FcConfig* test_config(dd_test* t, const dd_view_u8 ordinary)
{
	static const char defaults[] = "<fontconfig><cachedir prefix=\"xdg\">fontconfig</cachedir></fontconfig>";
	static const char settings[] =
		"<fontconfig><dir>%s</dir><cachedir prefix=\"xdg\">fontconfig</cachedir>"
		"<alias><family>sans-serif</family><prefer><family>nativeAa</family></prefer></alias></fontconfig>";
	uint8_t defaults_path[4096];
	uint8_t fonts_path[4096];
	uint8_t path[4096];
	const dd_slice_u8 storage = dd_slice_u8_make(path, sizeof path);
	const dd_string folder = sys_test_temp_folder(t);
	const dd_string fonts = sys_test_temp_path(t, "fonts", dd_slice_u8_make(fonts_path, sizeof fonts_path));
	if (folder.len == 0 || fonts.len == 0 || !DD_EXPECT_OK(t, sys_dir_create(fonts, NULL)))
	{
		return NULL;
	}
	const dd_string font = sys_test_temp_path(t, "fonts/ordinary.ttf", storage);
	const dd_string base = sys_test_temp_path(t, "default.conf", dd_slice_u8_make(defaults_path, sizeof defaults_path));
	if (font.len == 0 || base.len == 0 || !sys_test_temp_write(t, font, ordinary) ||
	    !sys_test_temp_write(t, base, dd_view_u8_make((const uint8_t*)defaults, sizeof defaults - 1)))
	{
		return NULL;
	}
	const dd_string caller = sys_test_temp_path(t, "caller.conf", storage);
	if (caller.len == 0)
	{
		return NULL;
	}
	char* xml = g_markup_printf_escaped(settings, (const char*)fonts.p);
	const bool written = sys_test_temp_write(t, caller, dd_view_u8_make((const uint8_t*)xml, strlen(xml)));
	g_free(xml);
	if (!written)
	{
		return NULL;
	}
	const char* const home = (const char*)folder.p;
	if (!DD_EXPECT(t,
	               chmod(home, 0700) == 0 && setenv("HOME", home, 1) == 0 && setenv("XDG_CONFIG_HOME", home, 1) == 0 &&
	                   setenv("XDG_DATA_HOME", home, 1) == 0 && setenv("XDG_CACHE_HOME", home, 1) == 0 &&
	                   setenv("XDG_RUNTIME_DIR", home, 1) == 0 && setenv("FONTCONFIG_PATH", home, 1) == 0 &&
	                   setenv("FONTCONFIG_FILE", (const char*)base.p, 1) == 0 && unsetenv("FONTCONFIG_SYSROOT") == 0))
	{
		return NULL;
	}

	FcConfig* config = FcConfigCreate();
	if (!DD_EXPECT(t, config != NULL))
	{
		return NULL;
	}
	if (!DD_EXPECT(t, FcConfigParseAndLoad(config, caller.p, FcTrue) && FcConfigBuildFonts(config) &&
	                      FcConfigSetCurrent(config)))
	{
		FcConfigDestroy(config);
		return NULL;
	}
	return config;
}

static bool test_raster(dd_test* t, const draw_text_host* host, const draw_glyph glyph, uint64_t* hash)
{
	uint8_t pixels[1024];
	draw_glyph_raster bitmap = {.pixels = {pixels, sizeof pixels}};
	if (!DD_EXPECT_OK(t, host->glyph(host->ctx, glyph.face, glyph.glyph, &bitmap)) ||
	    !DD_EXPECT(t, bitmap.format == DRAW_GLYPH_COVERAGE && bitmap.width > 0 && bitmap.width <= 32 &&
	                      bitmap.height > 0 && bitmap.height <= 32))
	{
		return false;
	}
	uint64_t value = UINT64_C(14695981039346656037) ^ (uint64_t)bitmap.width;
	const size_t count = (size_t)bitmap.width * (size_t)bitmap.height;
	for (size_t i = 0; i < count; ++i)
	{
		value = (value ^ pixels[i]) * UINT64_C(1099511628211);
	}
	*hash = value;
	return true;
}

static bool test_layout(dd_test* t, const draw_text_host* host, const char* family, draw_glyph* glyph, uint64_t* hash)
{
	const draw_face_desc desc = {.family = dd_string_cstr(family), .size = 16, .weight = 400};
	const draw_face face = host->face_open(host->ctx, &desc);
	if (!DD_EXPECT(t, face != 0))
	{
		return false;
	}
	const draw_text_span span = {0, 1, face};
	const draw_text_request request = {.text = dd_string_cstr("X"), .spans = {&span, 1}};
	draw_line line;
	draw_layout_out out = {.glyphs = {glyph, 1}, .lines = {&line, 1}};
	return DD_EXPECT_OK(t, host->layout(host->ctx, &request, &out)) &&
	       DD_EXPECT(t, out.glyph_count == 1 && glyph->face == face && glyph->glyph != 0) &&
	       test_raster(t, host, *glyph, hash);
}

static void test_hidden_from_other_host(dd_test* t, const draw_text_host* other, const char* family)
{
	uint8_t name[256];
	size_t count = 0;
	(void)DD_EXPECT_OK(t, other->installed_family(other->ctx, dd_string_cstr(family),
	                                              dd_slice_u8_make(name, sizeof name), &count));
	(void)DD_EXPECT_EQ_U64(t, 0, count);
}

static void icon_snapshot_keeps_caller_fonts_and_retires_its_old_map(dd_test* t)
{
	const dd_view_u8 ordinary = dd_test_fixture(t, "ordinary.ttf");
	const dd_view_u8 first = dd_test_fixture(t, "first.ttf");
	const dd_view_u8 second = dd_test_fixture(t, "second.ttf");
	if (ordinary.len == 0 || first.len == 0 || second.len == 0)
	{
		return;
	}
	FcConfig* config = test_config(t, ordinary);
	if (config == NULL)
	{
		return;
	}
	draw_text_host a = {0};
	draw_text_host b = {0};
	draw_glyph old;
	draw_glyph glyph;
	uint64_t body = 0;
	uint64_t icon_a = 0;
	uint64_t icon_b = 0;
	uint64_t now = 0;
	if (DD_EXPECT_OK(t, draw_pango_host_create(t->alloc, &a)) &&
	    DD_EXPECT_OK(t, draw_pango_host_create(t->alloc, &b)) && test_layout(t, &a, ordinary_family, &glyph, &body) &&
	    test_layout(t, &a, ordinary_alias, &glyph, &now) && DD_EXPECT_EQ_U64(t, body, now) &&
	    DD_EXPECT_OK(t, a.icon_font(a.ctx, first, dd_string_cstr(first_family))) &&
	    test_layout(t, &a, first_family, &old, &icon_a))
	{
		test_hidden_from_other_host(t, &b, first_family);
		(void)DD_EXPECT(t, icon_a != body);
		if (DD_EXPECT_OK(t, a.icon_font(a.ctx, second, dd_string_cstr(second_family))) &&
		    test_layout(t, &a, second_family, &glyph, &icon_b))
		{
			(void)DD_EXPECT(t, icon_b != body && icon_b != icon_a);
			if (test_layout(t, &a, first_family, &glyph, &now))
			{
				(void)DD_EXPECT_EQ_U64(t, icon_a, now);
			}
			if (test_raster(t, &a, old, &now))
			{
				(void)DD_EXPECT_EQ_U64(t, icon_a, now);
			}
			if (test_layout(t, &a, ordinary_alias, &glyph, &now))
			{
				(void)DD_EXPECT_EQ_U64(t, body, now);
			}
			test_hidden_from_other_host(t, &b, first_family);
			test_hidden_from_other_host(t, &b, second_family);
		}
	}
	const FcFontSet* global_fonts = FcConfigGetFonts(config, FcSetApplication);
	(void)DD_EXPECT(t, FcConfigGetCurrent() == config && (global_fonts == NULL || global_fonts->nfont == 0));
	draw_pango_host_destroy(&b, t->alloc);
	draw_pango_host_destroy(&a, t->alloc);
	FcConfigDestroy(config);
}

int main(int argc, char** argv)
{
	static const dd_test_case cases[] = {
		{"icon_snapshot_keeps_caller_fonts_and_retires_its_old_map",
	     icon_snapshot_keeps_caller_fonts_and_retires_its_old_map},
	};
	static const dd_test_suite suite = {"draw_pango", cases, sizeof cases / sizeof cases[0]};
	static const dd_test_suite* const suites[] = {&suite};
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-pango-icons");
}

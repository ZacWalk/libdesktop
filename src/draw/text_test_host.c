// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The deterministic text host for tests: fixed advances, line breaks at spaces and a fixed raster pattern.
// Its faces encode their descriptors, so it keeps no state.

#include "libdesktop/draw/test_host.h"

#include <string.h>

// Metrics, in em: ascent 0.8 and descent 0.2, so a face's line height is its size, rounded. Base glyphs advance 0.5 em
// (0.6 in the monospace face); code points from U+3000 up are missing from the base faces and draw in the fallback
// face, one em wide. Control characters draw nothing; the newline ends its line.

static const uint32_t test_fallback_bit = 0x80000000u;
static const uint32_t test_mono_bit = 1u;
static const uint32_t test_italic_bit = 2u;
static const uint32_t test_size_mask = 0x7FFFFF00u;
static const uint32_t test_ideograph_from = 0x3000u;
static const float test_size_units = 16.0f;

static bool test_is_fallback(const draw_face face)
{
	return (face & test_fallback_bit) != 0;
}

static bool test_is_mono(const draw_face face)
{
	return !test_is_fallback(face) && (face & test_mono_bit) != 0;
}

static float test_size(const draw_face face)
{
	return (float)((face & test_size_mask) >> 8) / test_size_units;
}

// The integer nearest v, halves towards +infinity, without the maths library.
static int32_t test_round(const float v)
{
	int32_t i = (int32_t)(v + 0.5f);
	if ((float)i > v + 0.5f)
	{
		--i;
	}
	return i;
}

// The least integer not below v, for v >= 0.
static int32_t test_ceil(const float v)
{
	int32_t i = (int32_t)v;
	if ((float)i < v)
	{
		++i;
	}
	return i;
}

static int32_t test_ascent(const float size)
{
	return test_round(size * 0.8f);
}

static int32_t test_descent(const float size)
{
	return test_round(size * 0.2f);
}

static draw_face test_fallback_of(const draw_face face)
{
	return test_fallback_bit | (face & test_size_mask);
}

static float test_advance(const draw_face face, const uint32_t cp)
{
	const float em = test_size(face);
	if (cp < 0x20u)
	{
		return 0.0f;
	}
	if (cp == 0x20u)
	{
		return 0.5f * em;
	}
	if (test_is_fallback(face) || cp >= test_ideograph_from)
	{
		return em;
	}
	return test_is_mono(face) ? 0.6f * em : 0.5f * em;
}

// The UTF-8 code point at byte at, and the byte after it. An invalid sequence is U+FFFD and one byte long.
static uint32_t test_decode(const dd_string text, const size_t at, size_t* next)
{
	const uint8_t c = text.p[at];
	*next = at + 1;
	if (c < 0x80u)
	{
		return c;
	}
	if ((c & 0xE0u) == 0xC0u && at + 2 <= text.len)
	{
		*next = at + 2;
		return ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(text.p[at + 1] & 0x3Fu);
	}
	if ((c & 0xF0u) == 0xE0u && at + 3 <= text.len)
	{
		*next = at + 3;
		return ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(text.p[at + 1] & 0x3Fu) << 6) |
		       (uint32_t)(text.p[at + 2] & 0x3Fu);
	}
	if ((c & 0xF8u) == 0xF0u && at + 4 <= text.len)
	{
		*next = at + 4;
		return ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(text.p[at + 1] & 0x3Fu) << 12) |
		       ((uint32_t)(text.p[at + 2] & 0x3Fu) << 6) | (uint32_t)(text.p[at + 3] & 0x3Fu);
	}
	return 0xFFFDu;
}

// The face of the span covering byte at. A code point from U+3000 up in a base face is drawn in the fallback face of
// that size.
static draw_face test_face_at(const draw_text_span_view spans, const size_t at, const uint32_t cp)
{
	draw_face face = 0;
	for (size_t i = 0; i < spans.len; ++i)
	{
		if (at >= spans.p[i].begin && at < spans.p[i].end)
		{
			face = spans.p[i].face;
			break;
		}
	}
	if (face != 0 && cp >= test_ideograph_from && !test_is_fallback(face))
	{
		face = test_fallback_of(face);
	}
	return face;
}

static bool test_spans_valid(const draw_text_request* request)
{
	size_t at = 0;
	if (request->text.len != 0 && request->text.p == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < request->spans.len; ++i)
	{
		const draw_text_span* span = &request->spans.p[i];
		if (span->begin != at || span->end < span->begin || span->face == 0)
		{
			return false;
		}
		at = span->end;
	}
	return at == request->text.len;
}

// Whether a break is allowed before the character at byte at: after a space, or before an ideograph.
static bool test_break_before(const dd_string text, const size_t at, const uint32_t cp)
{
	return at > 0 && (text.p[at - 1] == ' ' || cp >= test_ideograph_from);
}

// The byte where the line starting at start ends, and its width with trailing spaces left out. A line ends after a
// newline, at the last break opportunity that fits the width when wrapping, at the first opportunity when none fits, or
// at the end of the text.
static size_t test_line_end(const draw_text_request* request, const size_t start, float* trimmed)
{
	const dd_string text = request->text;
	const bool wrap = request->wrap && request->width > 0;
	const float limit = (float)request->width;
	size_t best = 0;
	float best_trim = 0.0f;
	size_t first = 0;
	float first_trim = 0.0f;
	size_t at = start;
	float sum_all = 0.0f;
	float sum_trim = 0.0f;
	while (at < text.len)
	{
		size_t next = at;
		const uint32_t cp = test_decode(text, at, &next);
		if (wrap && at > start && test_break_before(text, at, cp))
		{
			if (first == 0)
			{
				first = at;
				first_trim = sum_trim;
			}
			if (sum_trim > limit)
			{
				*trimmed = best != 0 ? best_trim : first_trim;
				return best != 0 ? best : first;
			}
			best = at;
			best_trim = sum_trim;
		}
		if (cp == '\n')
		{
			*trimmed = sum_trim;
			return next;
		}
		const draw_face face = test_face_at(request->spans, at, cp);
		sum_all += test_advance(face, cp);
		if (cp != ' ')
		{
			sum_trim = sum_all;
		}
		at = next;
	}
	if (wrap && best != 0 && sum_trim > limit)
	{
		*trimmed = best_trim;
		return best;
	}
	*trimmed = sum_trim;
	return text.len;
}

// The ascent and the descent of the tallest face in [start, end): the line's box.
static void test_line_box(const draw_text_request* request, const size_t start, const size_t end, int32_t* ascent,
                          int32_t* descent)
{
	size_t at = start;
	*ascent = 0;
	*descent = 0;
	while (at < end)
	{
		size_t next = at;
		const uint32_t cp = test_decode(request->text, at, &next);
		const float size = test_size(test_face_at(request->spans, at, cp));
		if (test_ascent(size) > *ascent)
		{
			*ascent = test_ascent(size);
		}
		if (test_descent(size) > *descent)
		{
			*descent = test_descent(size);
		}
		at = next;
	}
}

static dd_status test_layout(void* ctx, const draw_text_request* request, draw_layout_out* out)
{
	size_t lines = 0;
	size_t glyphs = 0;
	int32_t widest = 0;
	int32_t height = 0;
	size_t start = 0;
	size_t glyph_at = 0;
	size_t line_at = 0;
	float line_top = 0.0f;
	float top_offset = 0.0f;
	bool aligned = false;
	float box_w = 0.0f;
	(void)ctx;
	if (!test_spans_valid(request))
	{
		return DD_INVALID_ARGUMENT;
	}

	// Pass one counts the lines, the glyphs and the extent, and writes nothing.
	while (start < request->text.len)
	{
		float trimmed = 0.0f;
		const size_t end = test_line_end(request, start, &trimmed);
		size_t at = start;
		int32_t ascent = 0;
		int32_t descent = 0;
		while (at < end)
		{
			size_t next = at;
			(void)test_decode(request->text, at, &next);
			++glyphs;
			at = next;
		}
		test_line_box(request, start, end, &ascent, &descent);
		height += ascent + descent;
		if (test_ceil(trimmed) > widest)
		{
			widest = test_ceil(trimmed);
		}
		++lines;
		start = end;
	}
	out->glyph_count = glyphs;
	out->line_count = lines;
	out->extent.width = widest;
	out->extent.height = height;
	if (glyphs > out->glyphs.len || lines > out->lines.len)
	{
		return DD_TOO_SMALL;
	}

	// Pass two places them. The lines sit centred in a taller box; within a finite width they are aligned, and a line
	// that does not wrap drops the glyphs past its trailing edge, as the paint path does.
	if (request->height > height && request->height != INT32_MAX)
	{
		top_offset = ((float)request->height - (float)height) * 0.5f;
	}
	aligned = request->width > 0 && request->width != INT32_MAX;
	box_w = aligned ? (float)request->width : 0.0f;
	line_top = top_offset;
	start = 0;
	while (start < request->text.len)
	{
		float trimmed = 0.0f;
		const size_t end = test_line_end(request, start, &trimmed);
		int32_t ascent = 0;
		int32_t descent = 0;
		float line_x = 0.0f;
		const bool trims = aligned && !request->wrap && trimmed > box_w;
		const size_t first_glyph = glyph_at;
		float pen = 0.0f;
		size_t at = start;
		test_line_box(request, start, end, &ascent, &descent);
		if (aligned && request->align == DRAW_ALIGN_CENTRE)
		{
			line_x = (box_w - trimmed) * 0.5f;
		}
		if (aligned && request->align == DRAW_ALIGN_RIGHT)
		{
			line_x = box_w - trimmed;
		}
		while (at < end)
		{
			size_t next = at;
			const uint32_t cp = test_decode(request->text, at, &next);
			const draw_face face = test_face_at(request->spans, at, cp);
			const float adv = test_advance(face, cp);
			if (!(trims && pen + adv > box_w))
			{
				draw_glyph* g = &out->glyphs.p[glyph_at++];
				g->face = face;
				g->glyph = cp;
				g->cluster = (uint32_t)at;
				g->x = line_x + pen;
				g->y = line_top + (float)ascent;
				g->advance = adv;
			}
			pen += adv;
			at = next;
		}
		draw_line* line = &out->lines.p[line_at++];
		line->glyph_first = (uint32_t)first_glyph;
		line->glyph_count = (uint32_t)(glyph_at - first_glyph);
		line->begin = (uint32_t)start;
		line->end = (uint32_t)end;
		line->top = line_top;
		line->height = (float)(ascent + descent);
		line->width = trimmed;
		line->paragraph_end = end == request->text.len || request->text.p[end - 1] == '\n' ? 1u : 0u;
		line_top += (float)(ascent + descent);
		start = end;
	}
	out->glyph_count = glyph_at;
	return DD_OK;
}

static dd_status test_breaks(void* ctx, const dd_string text, const dd_slice_u32 out, size_t* count)
{
	size_t n = 0;
	size_t at = 0;
	(void)ctx;
	while (at < text.len)
	{
		size_t next = at;
		const uint32_t cp = test_decode(text, at, &next);
		if (test_break_before(text, at, cp))
		{
			++n;
		}
		at = next;
	}
	*count = n;
	if (n > out.len)
	{
		return DD_TOO_SMALL;
	}
	n = 0;
	at = 0;
	while (at < text.len)
	{
		size_t next = at;
		const uint32_t cp = test_decode(text, at, &next);
		if (test_break_before(text, at, cp))
		{
			out.p[n++] = (uint32_t)at;
		}
		at = next;
	}
	return DD_OK;
}

static draw_face test_face_open(void* ctx, const draw_face_desc* desc)
{
	uint32_t face = 0;
	(void)ctx;
	if (desc == NULL || !(desc->size > 0.0f) || desc->size * test_size_units >= 8388607.0f)
	{
		return 0;
	}
	face = (uint32_t)(desc->size * test_size_units) << 8;
	if ((face & test_size_mask) == 0)
	{
		return 0;
	}
	if (desc->weight > 0)
	{
		face |= ((uint32_t)(desc->weight / 100) & 0xFu) << 2;
	}
	if (desc->italic)
	{
		face |= test_italic_bit;
	}
	if (desc->family.len == 9 && memcmp(desc->family.p, "Test Mono", 9) == 0)
	{
		face |= test_mono_bit;
	}
	return face;
}

static dd_status test_face_metrics(void* ctx, const draw_face face, draw_face_metrics* out)
{
	float size = 0.0f;
	(void)ctx;
	if (face == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	size = test_size(face);
	out->baseline = test_ascent(size);
	out->line_height = test_ascent(size) + test_descent(size);
	return DD_OK;
}

static dd_status test_glyph(void* ctx, const draw_face face, const uint32_t glyph, draw_glyph_raster* out)
{
	const float size = test_size(face);
	(void)ctx;
	out->left = 0;
	out->top = test_ascent(size);
	out->height = test_ascent(size) + test_descent(size);
	out->format = DRAW_GLYPH_COVERAGE;
	out->width = 0;
	if (face == 0 || glyph < 0x21u)
	{
		return DD_OK;
	}
	out->width = test_ceil(test_advance(face, glyph));
	if (out->width <= 0 || out->height <= 0)
	{
		return DD_OK;
	}
	if (out->pixels.len < (size_t)out->width * (size_t)out->height)
	{
		return DD_TOO_SMALL;
	}
	for (int32_t y = 0; y < out->height; ++y)
	{
		for (int32_t x = 0; x < out->width; ++x)
		{
			const uint32_t v = (uint32_t)x * 7u + (uint32_t)y * 11u + glyph * 3u;
			out->pixels.p[(size_t)y * (size_t)out->width + (size_t)x] = (uint8_t)(v & 0xFFu);
		}
	}
	return DD_OK;
}

// Families are matched without regard to case: the test sans and the test mono.
static bool test_name_is(const dd_string name, const char* want)
{
	const size_t len = strlen(want);
	if (name.len != len)
	{
		return false;
	}
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t a = name.p[i];
		const uint8_t b = (uint8_t)want[i];
		const uint8_t la = a >= 'A' && a <= 'Z' ? (uint8_t)(a - 'A' + 'a') : a;
		const uint8_t lb = b >= 'A' && b <= 'Z' ? (uint8_t)(b - 'A' + 'a') : b;
		if (la != lb)
		{
			return false;
		}
	}
	return true;
}

static dd_status test_write_name(const char* name, const dd_slice_u8 out, size_t* len)
{
	const size_t n = strlen(name);
	*len = n;
	if (out.len < n)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, name, n);
	return DD_OK;
}

static dd_status test_installed_family(void* ctx, const dd_string name, const dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	if (test_name_is(name, "Test Sans"))
	{
		return test_write_name("Test Sans", out, len);
	}
	if (test_name_is(name, "Test Mono"))
	{
		return test_write_name("Test Mono", out, len);
	}
	*len = 0;
	return DD_OK;
}

// A generic name arrives in lower case, as the host's contract says, and is matched exactly, as the platform hosts
// match it.
static bool test_generic_is(const dd_string name, const char* want)
{
	const size_t len = strlen(want);
	return name.len == len && (len == 0 || memcmp(name.p, want, len) == 0);
}

static dd_status test_generic_family(void* ctx, const dd_string generic, const dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	if (test_generic_is(generic, "serif") || test_generic_is(generic, "sans-serif") ||
	    test_generic_is(generic, "system-ui"))
	{
		return test_write_name("Test Sans", out, len);
	}
	if (test_generic_is(generic, "monospace"))
	{
		return test_write_name("Test Mono", out, len);
	}
	*len = 0;
	return DD_OK;
}

static dd_status test_icon_font(void* ctx, const dd_view_u8 bytes, const dd_string family)
{
	(void)ctx;
	(void)bytes;
	(void)family;
	return DD_UNSUPPORTED;
}

draw_text_host draw_test_host(void)
{
	draw_text_host host;
	host.ctx = NULL;
	host.face_open = test_face_open;
	host.face_metrics = test_face_metrics;
	host.layout = test_layout;
	host.breaks = test_breaks;
	host.glyph = test_glyph;
	host.installed_family = test_installed_family;
	host.generic_family = test_generic_family;
	host.icon_font = test_icon_font;
	return host;
}

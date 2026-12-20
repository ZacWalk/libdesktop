// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text through the host - fonts at a view's scale, measuring, layouts, hits and carets - and values as a
// person reads them: sizes, durations, numbers and times.

#include "core.h"

#include <inttypes.h>
#include <stdio.h>

/* ---- Fonts ---------------------------------------------------------------------------------------------------- */

static draw_font ask_font(const ui_ctx* c, ui_face face, float scale, uint32_t zoom)
{
	draw_font f = 0;
	if (c->host == NULL || c->host->font == NULL)
	{
		return 0;
	}
	if (c->host->font(c->host->ctx, (uint32_t)face, scale, zoom, &f) != DD_OK)
	{
		return 0;
	}
	return f;
}

draw_font ui_font(ui_ctx* c, ui_face face)
{
	ui_window* w = c->window;
	if ((uint32_t)face >= (uint32_t)UI_FACE_COUNT)
	{
		return 0;
	}
	if (w == NULL || c->scale != w->scale)
	{
		return ask_font(c, face, c->scale, 100);
	}
	if (w->font_scale != w->scale)
	{
		memset(w->fonts, 0, sizeof w->fonts);
		w->font_scale = w->scale;
	}
	if (w->fonts[face] == 0)
	{
		w->fonts[face] = ask_font(c, face, c->scale, 100);
	}
	return w->fonts[face];
}

draw_font ui_font_zoomed(ui_ctx* c, ui_face face, uint32_t zoom)
{
	if (zoom == 0 || zoom == 100)
	{
		return ui_font(c, face);
	}
	return ask_font(c, face, c->scale, zoom);
}

static float scale_of(const ui_ctx* c)
{
	return c->scale > 0.0f ? c->scale : 1.0f;
}

static int32_t pixels_of(const ui_ctx* c, float dips)
{
	float v = dips * scale_of(c);
	if (!(v < 2.0e9f))
	{
		return INT32_MAX;
	}
	if (v < 0.0f)
	{
		return 0;
	}
	return (int32_t)floorf(v + 0.5f);
}

float ui_text_line_height(ui_ctx* c, ui_face face)
{
	draw_font_info info;
	draw_font font = ui_font(c, face);
	if (font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return 0.0f;
	}
	if (draw_font_metrics(c->host->text, font, &info) != DD_OK)
	{
		return 0.0f;
	}
	return (float)info.height / scale_of(c);
}

bool ui_text_cell_metrics(ui_ctx* c, ui_face face, uint32_t zoom, ui_cell_metrics* out)
{
	static const uint8_t sample[] = {'0', '0'};
	draw_font_info info;
	const draw_text_layout* layout = NULL;
	draw_font font = ui_font_zoomed(c, face, zoom);
	float s = scale_of(c);
	memset(out, 0, sizeof *out);
	if (font == 0 || c->host == NULL || c->host->text == NULL || draw_font_metrics(c->host->text, font, &info) != DD_OK)
	{
		return false;
	}
	/* A glyph's advance in a line, not the measured width, which engines round up to whole pixels: a grid at the
	   rounded width drifts from its glyphs a fraction of a pixel a column. */
	if (c->scratch != NULL)
	{
		dd_arena_mark mark = dd_arena_save(c->scratch);
		if (draw_text_layout_build(c->host->text, c->scratch, font, DRAW_TEXT_SINGLE_LINE,
		                           dd_string_make(sample, sizeof sample), INT32_MAX, 0, &layout) == DD_OK &&
		    layout != NULL && layout->glyphs.len != 0 && layout->glyphs.p[0].advance > 0.0f)
		{
			out->width = layout->glyphs.p[0].advance / s;
		}
		dd_arena_restore(c->scratch, mark);
	}
	if (out->width <= 0.0f)
	{
		out->width = (float)info.avg_char_width / s;
	}
	out->height = (float)info.height / s;
	out->baseline = (float)info.ascent / s;
	return true;
}

ld_sizef ui_text_size(ui_ctx* c, ui_face face, dd_string text, float width, bool wrap)
{
	ld_sizef out = {0.0f, 0.0f};
	ld_size px;
	draw_font font = ui_font(c, face);
	int32_t limit = wrap && width < 1.0e9f ? pixels_of(c, width) : INT32_MAX;
	if (font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return out;
	}
	if (limit < 1)
	{
		limit = 1;
	}
	if (draw_text_measure(c->host->text, font, wrap ? DRAW_TEXT_MULTILINE : DRAW_TEXT_SINGLE_LINE, text, limit, 0,
	                      &px) != DD_OK)
	{
		return out;
	}
	out.width = (float)px.width / scale_of(c);
	out.height = (float)px.height / scale_of(c);
	return out;
}

float ui_text_min_width(ui_ctx* c, ui_face face, dd_string text)
{
	int32_t px = 0;
	draw_font font = ui_font(c, face);
	if (font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return 0.0f;
	}
	if (draw_text_min_width(c->host->text, font, DRAW_TEXT_MULTILINE, text, &px) != DD_OK)
	{
		return 0.0f;
	}
	return (float)px / scale_of(c);
}

const draw_text_layout* ui_text_layout(ui_ctx* c, ui_face face, dd_string text, float width, float height,
                                       uint32_t justify, bool wrap)
{
	const draw_text_layout* layout = NULL;
	draw_font font = ui_font(c, face);
	draw_text_style style;
	int32_t w = width > 0.0f && width < 1.0e9f ? pixels_of(c, width) : INT32_MAX;
	int32_t h = height > 0.0f && height < 1.0e9f ? pixels_of(c, height) : 0;
	uint32_t j = justify & UI_JUSTIFY_MASK;
	if (font == 0 || c->host == NULL || c->host->text == NULL || c->scratch == NULL)
	{
		return NULL;
	}
	if (wrap)
	{
		style = j == (uint32_t)UI_JUSTIFY_CENTRE ? DRAW_TEXT_MULTILINE_CENTRE : DRAW_TEXT_MULTILINE;
	}
	else if (j == (uint32_t)UI_JUSTIFY_CENTRE)
	{
		style = DRAW_TEXT_SINGLE_LINE_CENTRE;
	}
	else if (j == (uint32_t)UI_JUSTIFY_END)
	{
		style = DRAW_TEXT_SINGLE_LINE_FAR;
	}
	else
	{
		style = DRAW_TEXT_SINGLE_LINE;
	}
	if (w < 1)
	{
		w = 1;
	}
	if (draw_text_layout_build(c->host->text, c->scratch, font, style, text, w, h, &layout) != DD_OK)
	{
		return NULL;
	}
	return layout;
}

uint32_t ui_text_hit(const draw_text_layout* layout, ld_pointf pixels)
{
	uint32_t offset = 0;
	if (layout == NULL || draw_text_hit(layout, pixels, &offset) != DD_OK)
	{
		return 0;
	}
	return offset;
}

bool ui_text_caret(const draw_text_layout* layout, uint32_t offset, float* x, float* top, float* height)
{
	size_t i;
	size_t line = 0;
	int32_t xs[1] = {0};
	uint32_t offsets[1];
	if (layout == NULL || layout->lines.len == 0)
	{
		return false;
	}
	if (offset > layout->lines.p[layout->lines.len - 1].end)
	{
		return false;
	}
	for (i = 0; i < layout->lines.len; ++i)
	{
		const draw_line* l = &layout->lines.p[i];
		line = i;
		if (offset < l->end || (offset == l->end && l->paragraph_end != 0))
		{
			break;
		}
	}
	offsets[0] = offset;
	if (draw_text_caret_xs(layout, ld_view_u32_make(offsets, 1), ld_slice_i32_make(xs, 1)) != DD_OK)
	{
		return false;
	}
	*x = (float)xs[0];
	*top = layout->lines.p[line].top;
	*height = layout->lines.p[line].height;
	return true;
}

/* ---- Values as a person reads them ---------------------------------------------------------------------------- */

void ui_format_bytes(uint64_t bytes, ld_string_buf* out)
{
	static const char* const units[] = {"KB", "MB", "GB", "TB", "PB"};
	char text[48];
	int n;
	double v;
	size_t unit = 0;
	if (bytes < 1024)
	{
		n = snprintf(text, sizeof text, "%" PRIu64 " %s", bytes, bytes == 1 ? "byte" : "bytes");
		ld_string_buf_add(out, dd_string_make((const uint8_t*)text, n > 0 ? (size_t)n : 0));
		return;
	}
	v = (double)bytes / 1024.0;
	while (v >= 1024.0 && unit + 1 < sizeof units / sizeof units[0])
	{
		v /= 1024.0;
		unit += 1;
	}
	n = v < 10.0 ? snprintf(text, sizeof text, "%.1f %s", v, units[unit])
	             : snprintf(text, sizeof text, "%.0f %s", v, units[unit]);
	ld_string_buf_add(out, dd_string_make((const uint8_t*)text, n > 0 ? (size_t)n : 0));
}

void ui_format_duration(int64_t ms, ld_string_buf* out)
{
	char text[48];
	int n;
	uint64_t total;
	bool negative = ms < 0;
	uint64_t magnitude = negative ? (uint64_t)0 - (uint64_t)ms : (uint64_t)ms;
	uint64_t h;
	uint64_t m;
	uint64_t s;
	total = magnitude / 1000;
	h = total / 3600;
	m = (total / 60) % 60;
	s = total % 60;
	if (h != 0)
	{
		n = snprintf(text, sizeof text, "%s%" PRIu64 ":%02" PRIu64 ":%02" PRIu64, negative ? "-" : "", h, m, s);
	}
	else
	{
		n = snprintf(text, sizeof text, "%s%" PRIu64 ":%02" PRIu64, negative ? "-" : "", m, s);
	}
	ld_string_buf_add(out, dd_string_make((const uint8_t*)text, n > 0 ? (size_t)n : 0));
}

void ui_format_number(double value, uint32_t digits, ld_string_buf* out)
{
	char text[64];
	int n = snprintf(text, sizeof text, "%.*f", (int)(digits > 12 ? 12 : digits), value);
	ld_string_buf_add(out, dd_string_make((const uint8_t*)text, n > 0 ? (size_t)n : 0));
}

void ui_format_time(ui_ctx* c, int64_t seconds, uint32_t style, ld_string_buf* out)
{
	uint8_t text[96];
	size_t len = 0;
	if (c->host == NULL || c->host->format_time == NULL ||
	    c->host->format_time(c->host->ctx, seconds, style, dd_slice_u8_make(text, sizeof text), &len) != DD_OK)
	{
		char plain[32];
		int n = snprintf(plain, sizeof plain, "%" PRId64, seconds);
		ld_string_buf_add(out, dd_string_make((const uint8_t*)plain, n > 0 ? (size_t)n : 0));
		return;
	}
	ld_string_buf_add(out, dd_string_make(text, len));
}

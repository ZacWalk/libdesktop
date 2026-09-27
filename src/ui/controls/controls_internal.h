// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: small C17 helpers shared across src/ui/controls/*.c without crossing into src/ui/core.

#ifndef LIBDESKTOP_UI_CONTROLS_INTERNAL_H
#define LIBDESKTOP_UI_CONTROLS_INTERNAL_H

#include "ui_internal.h"

#include <math.h>

/* ---- Colours -------------------------------------------------------------------------------------------------- */

ui_color ui_button_ink(const ui_ctx* c, ui_color ground, ui_color ink, bool disabled);

/* Scales a colour's alpha channel by f, clamped to [0, 255]. */
static inline ui_color ui_ctrl_color_fade(ui_color c, float f)
{
	const float a = (float)(c >> 24) * f;
	const uint32_t alpha = a <= 0.0f ? 0u : (a >= 255.0f ? 255u : (uint32_t)(a + 0.5f));
	return (c & 0x00FFFFFFu) | (alpha << 24);
}

/* Parses one ASCII hexadecimal digit, returning 0..15 or -1. */
static inline int32_t ui_ctrl_hex_digit(uint8_t ch)
{
	if (ch >= '0' && ch <= '9')
	{
		return (int32_t)(ch - '0');
	}
	if (ch >= 'a' && ch <= 'f')
	{
		return (int32_t)(ch - 'a') + 10;
	}
	if (ch >= 'A' && ch <= 'F')
	{
		return (int32_t)(ch - 'A') + 10;
	}
	return -1;
}

/* Parses #RRGGBB (opaque) or #RRGGBBAA (leading # and surrounding ASCII whitespace optional). */
static inline bool ui_ctrl_hex_color_parse(dd_string text, ui_color* out)
{
	uint32_t bytes[4] = {0u, 0u, 0u, 255u};
	size_t start = 0;
	size_t end = text.len;
	while (start < end &&
	       (text.p[start] == ' ' || text.p[start] == '\t' || text.p[start] == '\r' || text.p[start] == '\n'))
	{
		++start;
	}
	while (end > start &&
	       (text.p[end - 1] == ' ' || text.p[end - 1] == '\t' || text.p[end - 1] == '\r' || text.p[end - 1] == '\n'))
	{
		--end;
	}
	if (start < end && text.p[start] == '#')
	{
		++start;
	}
	const size_t n = end - start;
	if (n != 6 && n != 8)
	{
		return false;
	}
	for (size_t i = 0; i < n / 2; ++i)
	{
		const int32_t hi = ui_ctrl_hex_digit(text.p[start + i * 2]);
		const int32_t lo = ui_ctrl_hex_digit(text.p[start + i * 2 + 1]);
		if (hi < 0 || lo < 0)
		{
			return false;
		}
		bytes[i] = (uint32_t)(hi * 16 + lo);
	}
	*out = bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (bytes[3] << 24);
	return true;
}

/* Formats colour as #RRGGBB (when alpha is 255 and with_alpha is false) or #RRGGBBAA into storage. */
static inline dd_string ui_ctrl_hex_color_format(ui_color color, bool with_alpha, dd_slice_u8 storage)
{
	static const char digits[] = "0123456789ABCDEF";
	const uint32_t bytes[4] = {color & 0xFFu, (color >> 8) & 0xFFu, (color >> 16) & 0xFFu, color >> 24};
	const size_t count = (with_alpha || bytes[3] != 255u) ? 4u : 3u;
	if (storage.len < 1u + count * 2u)
	{
		return dd_string_make(NULL, 0);
	}
	storage.p[0] = '#';
	for (size_t i = 0; i < count; ++i)
	{
		storage.p[1u + i * 2u] = (uint8_t)digits[bytes[i] >> 4];
		storage.p[2u + i * 2u] = (uint8_t)digits[bytes[i] & 0x0Fu];
	}
	return dd_string_make(storage.p, 1u + count * 2u);
}

/* ---- Input & Caret -------------------------------------------------------------------------------------------- */

/* True when either Control or Command/Meta is held. */
static inline bool ui_ctrl_has_primary_mod(uint16_t mods)
{
	return (mods & (uint16_t)(UI_MOD_CTRL | UI_MOD_META)) != 0;
}

/* Matches key and modifiers (ignoring UI_MOD_REPEAT), accepting Meta in place of Ctrl on macOS. */
static inline bool ui_ctrl_chord(const ui_input* in, uint16_t key, uint16_t mods)
{
	const uint16_t m = (uint16_t)(in->mods & ~(uint16_t)UI_MOD_REPEAT);
	if (in->key != key)
	{
		return false;
	}
	if (m == mods)
	{
		return true;
	}
	return (mods & (uint16_t)UI_MOD_CTRL) != 0 &&
	       m == (uint16_t)((mods & ~(uint16_t)UI_MOD_CTRL) | (uint16_t)UI_MOD_META);
}

/* Whether a blinking caret is currently lit, writing the next toggle clock time to *next_at when non-null and blink
   is active (returns true and leaves *next_at untouched when blink period is 0). */
static inline bool ui_ctrl_caret_blink(const ui_ctx* c, double since, double* next_at)
{
	const double period = (double)c->theme->metrics.blink / 1000.0;
	if (period <= 0.0)
	{
		return true;
	}
	const double t = c->now - since;
	const double phase = t > 0.0 ? fmod(t, 2.0 * period) : 0.0;
	const bool on = phase < period;
	if (next_at != NULL)
	{
		*next_at = c->now + (on ? period - phase : 2.0 * period - phase);
	}
	return on;
}

/* ---- Documents & Tabs ----------------------------------------------------------------------------------------- */

/* Resolves a document's tab stop width (default 4, capped to 16). */
static inline uint32_t ui_ctrl_tab_width(uint32_t tab_width)
{
	if (tab_width == 0)
	{
		return 4u;
	}
	return tab_width > 16u ? 16u : tab_width;
}

/* Columns a tab at column col advances to reach the next tab stop. */
static inline uint32_t ui_ctrl_tab_advance(uint32_t col, uint32_t tab_width)
{
	return tab_width - (col % tab_width);
}

/* A document's minimap gives its room to the text where the document is narrow. */
static inline float ui_ctrl_document_map(const ui_theme* theme, float width)
{
	const float map = (float)theme->metrics.minimap;
	return width >= 8.0f * map ? map : 0.0f;
}

/* Decimal digits needed to format n (at least 1). */
static inline uint32_t ui_ctrl_u64_digits(uint64_t n)
{
	uint32_t d = 1u;
	while (n >= 10u)
	{
		n /= 10u;
		++d;
	}
	return d;
}

/* ---- Common Control Helpers ----------------------------------------------------------------------------------- */

static inline dd_string ui_ctrl_empty(void)
{
	return dd_string_make(NULL, 0);
}

static inline void ui_ctrl_live(ui_control* control, uint32_t bits, bool on)
{
	uint32_t live = control->live;
	live = on ? (live | bits) : (live & ~bits);
	control->live = (uint16_t)live;
}

static inline float ui_ctrl_text_width(ui_ctx* c, dd_string text)
{
	return text.len != 0 ? ui_text_size(c, UI_FACE_BODY, text, INFINITY, false).width : 0.0f;
}

static inline const draw_text_layout* ui_ctrl_paint_line_text(ui_paint* p, ld_rectf box, dd_string text, ui_color color,
                                                              uint32_t justify)
{
	ui_ctx* c = ui_paint_base(p);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	if (text.len == 0 || box.width <= 0.0f)
	{
		return NULL;
	}
	return ui_paint_text(p, ui_rectf(box.x, box.y + (box.height - line) * 0.5f, box.width, line), UI_FACE_BODY, text,
	                     color, justify, false);
}

/* Paints a checkbox square (unchecked, checked tick, or mixed dash) shared by UI_CHECK, UI_FORM, and templates. */
static inline void ui_ctrl_paint_check_box(ui_paint* p, ld_rectf box, uint8_t value, bool disabled, bool hot)
{
	const ui_theme* t = ui_paint_base(p)->theme;
	const float radius = ui_minf((float)t->metrics.radius, box.width * 0.25f);
	const float stroke = (float)t->metrics.border;
	if (value == UI_CHECK_OFF)
	{
		const ui_color border = disabled ? t->text_disabled : (hot ? t->border_hover : t->border);
		ui_paint_round(p, box, radius, disabled ? ui_ctrl_color_fade(t->edit, 0.5f) : t->edit);
		ui_paint_border(p, box, stroke, radius, border);
		return;
	}
	const ui_color ground = disabled ? ui_ctrl_color_fade(t->accent, 0.4f) : (hot ? t->accent_hover : t->accent);
	const ui_color mark = disabled ? t->text_disabled : t->check;
	const ld_rectf inner = ui_rectf_inset(box, box.width * 0.2f);
	ui_paint_round(p, box, radius, ground);
	if (value == UI_CHECK_MIXED)
	{
		const float y = box.y + box.height * 0.5f;
		ui_paint_line(p, ui_pointf(inner.x, y), ui_pointf(inner.x + inner.width, y), ui_maxf(1.5f, box.height / 8.0f),
		              mark);
	}
	else
	{
		ui_paint_tick(p, inner, mark);
	}
}

/* Paints a single-line entry or dropdown frame: ground, border, focus/invalid/hot accent, and optional bottom bar. */
static inline void ui_ctrl_paint_entry_frame(ui_paint* p, const ui_theme* t, ld_rectf b, bool ground_of_button,
                                             bool disabled, bool focused, bool hot, bool invalid, bool bottom_accent)
{
	const float radius = (float)t->metrics.radius;
	const float stroke = (float)t->metrics.border;
	const ui_color ground = ground_of_button ? (hot && !disabled ? t->button_hover : t->button) : t->edit;
	ui_color border = t->border;
	if (invalid)
	{
		border = t->error;
	}
	else if (focused)
	{
		border = t->accent;
	}
	else if (hot && !disabled)
	{
		border = t->border_hover;
	}
	ui_paint_round(p, b, radius, disabled ? ui_ctrl_color_fade(ground, 0.5f) : ground);
	ui_paint_border(p, b, stroke, radius, disabled ? ui_ctrl_color_fade(border, 0.5f) : border);
	if (bottom_accent && (focused || invalid) && !disabled)
	{
		const float line = 2.0f * stroke;
		ui_paint_rect(p, ui_rectf(b.x + radius, b.y + b.height - line, ui_maxf(0.0f, b.width - 2.0f * radius), line),
		              border);
	}
}

/* Paints a horizontal pill track and filled portion [0, 1], shared by progress bars, sliders, and templates. */
static inline void ui_ctrl_paint_bar(ui_paint* p, ld_rectf track, float share, ui_color fill)
{
	const ui_theme* t = ui_paint_base(p)->theme;
	const float radius = track.height * 0.5f;
	ui_paint_round(p, track, radius, t->track);
	if (share > 0.0f)
	{
		const float w = track.width * ui_clampf(share, 0.0f, 1.0f);
		if (w > 0.0f)
		{
			ui_paint_round(p, ui_rectf(track.x, track.y, w, track.height), radius, fill);
		}
	}
}

/* Paints a rounded badge pill fitted to text inside bounds, shared by UI_LABEL_BADGE and template badges. */
static inline void ui_ctrl_paint_badge(ui_paint* p, ld_rectf bounds, ui_face face, dd_string text, uint32_t justify,
                                       float pad_x, ui_color fill, ui_color border, ui_color ink)
{
	ui_ctx* c = ui_paint_base(p);
	const float line = ui_text_line_height(c, face);
	const float text_w = text.len != 0 ? ui_text_size(c, face, text, INFINITY, false).width : 0.0f;
	const float pill_w = ui_minf(bounds.width, text_w + 2.0f * pad_x);
	const float pill_h = ui_minf(bounds.height, line + 2.0f);
	float pill_x = bounds.x;
	if (justify == (uint32_t)UI_JUSTIFY_CENTRE)
	{
		pill_x += (bounds.width - pill_w) * 0.5f;
	}
	else if (justify == (uint32_t)UI_JUSTIFY_END)
	{
		pill_x += bounds.width - pill_w;
	}
	const ld_rectf pill = ui_rectf(pill_x, bounds.y + (bounds.height - pill_h) * 0.5f, pill_w, pill_h);
	const float radius = pill.height * 0.5f;
	ui_paint_round(p, pill, radius, fill);
	if (border != 0)
	{
		ui_paint_border(p, pill, 1.0f, radius, border);
	}
	(void)ui_paint_text(p, pill, face, text, ink, UI_JUSTIFY_CENTRE, false);
}

/* ---- Pixels --------------------------------------------------------------------------------------------------- */

/* True when p holds a non-empty pixel buffer. */
static inline bool ui_ctrl_pixels_has(const ui_pixels* p)
{
	return p != NULL && p->image.pixels != NULL && p->image.width > 0 && p->image.height > 0;
}

/* True when p holds a non-empty, non-planar pixel buffer valid for texture upload. */
static inline bool ui_ctrl_pixels_valid(const ui_pixels* p)
{
	return ui_ctrl_pixels_has(p) && !dd_pixel_is_planar(p->image.format);
}

/* Uploads pixels to the host when dirty, unuploaded, or generation moved, avoiding generation+1 collisions.
   Returns true when a new texture was uploaded to the host. */
static inline bool ui_ctrl_pixels_upload(ui_ctx* c, uint64_t key, const ui_pixels* pixels, draw_texture_ref* texture,
                                         uint32_t* uploaded, uint32_t* uploads, uint8_t* dirty)
{
	draw_texture_ref ref;
	if (!ui_ctrl_pixels_has(pixels) || c->host == NULL || c->host->texture_put == NULL)
	{
		return false;
	}
	if (texture->generation != 0 && *dirty == 0 && *uploaded == pixels->generation)
	{
		return false;
	}
	memset(&ref, 0, sizeof ref);
	if (c->host->texture_put(c->host->ctx, c->window, key, &pixels->image, &ref) != DD_OK)
	{
		return false;
	}
	*texture = ref;
	*uploaded = pixels->generation;
	*uploads += 1u;
	*dirty = 0;
	return true;
}

#endif
